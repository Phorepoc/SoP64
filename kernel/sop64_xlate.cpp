// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// sop64_xlate.cpp -- the kernel half of translated execution (docs/design.md "Translated execution").
//
// Compiled into an arm64 kernel as an addon (adaptation-arm64 recipes/kernel.sh PHOREPOC_KERNEL_ADDONS); the kernel
// reaches it only through two weak hooks (adaptation-arm64 backend/xa_exec.cpp):
//   Sop64XlateThreadEntry  a 32-bit process's thread is about to enter user mode: decide (once per process) whether it
//                          runs translated; if so, translate the code segment of its entry point and hand back where
//                          to enter (the translation) and x30 (the process's trampoline);
//   Sop64XlateMiss         translated code left its section ("ret" to the trampoline: "svc #0x5A65", w16 = the guest
//                          target): translate the target's code segment if needed, resume at its translation.
// Every process that runs translated gets one code chunk (user, executable): page 0 = the trampoline, then each
// translated section (the translator's position-independent code + its dispatch table) as it is first reached.
#include <kernel/kern_priv.h>
#include <kernel/cache.h>

#include "../translator/xlate_core.h"

// the frame el0_sync passes: adaptation-arm64 backend/xa_exec.cpp SA64UserFrame (vectors.S SAVE_EL0, 288 bytes)
struct SA64UserFrame
	{
	TUint64 iX[31];
	TUint64 iElr;
	TUint64 iSpsr;
	TUint64 iSpEl0;
	TUint64 iTpidrEl0;
	TUint64 iPad;
	};

namespace {

const TInt KSop64CapsKey = 0xE7015A64;		// = adaptation-arm64 backend/xa_sop64.cpp, the loader's p64ldr.inl
const TInt KSop64ModeKey = 0xE7015A65;
const TInt KSop64CapNative = 1;
const TInt KSop64ModeAuto = 0, KSop64ModeTranslate = 2;
const TInt KChunkMax = 256 << 20;			// address space for one process's translations (committed as used)
const TInt KFirstSections = 64;				// code segments per process: the table doubles from here
const TInt KMaxProcesses = 32;
const TInt KPageSize = 4096;			// the arm64 kernel's page (4 KB granule)
// the in-process lookup (page 0's trampoline): a guest -> host cache behind page 0, one 64-bit word per entry =
// (host offset in the chunk << 32) | (guest + 1) -- zeroed memory never matches -- indexed by (guest >> 1) & mask
const TInt KCacheEntries = 16384;
const TInt KCacheOffset = KPageSize;

struct TSection
	{
	TUint32 iGuest;			// the guest text's run address
	TUint32 iUnits;			// its words (A32) or halfwords (Thumb)
	TBool iThumb;			// a code segment can have both: its A32 and its Thumb translation
	TLinAddr iHost;			// the translation in the chunk
	TLinAddr iTable;		// the dispatch table (a host byte offset per unit) in the chunk
	TUint32 iHash;			// FNV-1a of the guest text it was made from
	TBool iDead;			// its code segment was unmapped: kept (not looked up) until the same text maps there again
	TBool iGenerated;		// made from generated code (in no code segment): may be written again after translation
	TUint32 Unit() const { return iThumb ? 2 : 4; }
	};

struct TProcessXlate
	{
	TUint iProcessId;		// 0 = free
	TBool iTranslated;		// the per-process decision (made at its first thread)
	TInt iTrace;			// cross-section transfers still to log (the mode value's bits 8+; 0 = none)
	DChunk* iChunk;
	TLinAddr iBase;			// the chunk's user address
	TInt iUsed;				// bytes in use (page 0 = the trampoline)
	TInt iSections;
	TInt iCapacity;
	TSection* iSection;		// (kernel heap; an app's closure is ~ 100 DLLs, each with its A32 and maybe a Thumb section)
	// code segments unmapped since the last lookup (TheDeadLock): their sections go at the next Section() call
	TInt iDead;				// entries used; > KMaxDead = overflowed: drop every section
	TUint32 iDeadBase[8];
	TUint32 iDeadSize[8];
	};
const TInt KMaxDead = 8;
NFastMutex TheDeadLock;

TProcessXlate TheTable[KMaxProcesses];
TInt TheNextVictim;
DMutex* TheLock;

TInt ReadMode(TInt aKey, TInt aDefault)
	{
	RPropertyRef p;
	TInt v = aDefault;
	const TUid cat = { KUidSystemCategoryValue };
	if (p.Attach(cat, aKey) == KErrNone)
		{
		if (p.Get(v) != KErrNone)
			v = aDefault;
		p.Close();
		}
	return v;
	}

TProcessXlate* Find(DProcess* aP, TBool aCreate)
	{
	for (TInt i = 0; i < KMaxProcesses; i++)
		if (TheTable[i].iProcessId == aP->iId)
			return &TheTable[i];
	if (!aCreate)
		return NULL;
	for (TInt i = 0; i < KMaxProcesses; i++)
		if (!TheTable[i].iProcessId)
			{ Kern::Free(TheTable[i].iSection); memclr(&TheTable[i], sizeof(TProcessXlate)); TheTable[i].iProcessId = aP->iId; return &TheTable[i]; }
	// full: reuse an entry (its process has most likely exited: its chunk went with it)
	TProcessXlate* x = &TheTable[TheNextVictim];
	TheNextVictim = (TheNextVictim + 1) % KMaxProcesses;
	Kern::Free(x->iSection);
	memclr(x, sizeof(TProcessXlate));
	x->iProcessId = aP->iId;
	return x;
	}

// commits aBytes more in the chunk (page multiples); the user address of the new space
TLinAddr Grow(TProcessXlate& aX, TInt aBytes)
	{
	aBytes = (aBytes + KPageSize - 1) & ~(KPageSize - 1);
	const TInt r = (aX.iUsed + aBytes > KChunkMax) ? KErrOverflow : aX.iChunk->Adjust(aX.iUsed + aBytes);
	if (r != KErrNone)
		{
		Kern::Printf("[sop64] translation chunk: %d bytes more (of %d used) failed: %d", aBytes, aX.iUsed, r);
		return 0;
		}
	const TLinAddr a = aX.iBase + aX.iUsed;
	aX.iUsed += aBytes;
	return a;
	}

TInt CreateChunk(TProcessXlate& aX, DProcess* aP)
	{
	SChunkCreateInfo info;
	info.iGlobal = EFalse;
	info.iAtt = TChunkCreate::ENormal;
	info.iForceFixed = EFalse;
	info.iOperations = SChunkCreateInfo::EAdjust | SChunkCreateInfo::EAdd;
	info.iRunAddress = 0;
	info.iType = EUserSelfModCode;
	info.iMaxSize = KChunkMax;
	info.iInitialBottom = 0;
	info.iInitialTop = 0;
	info.iPreallocated = 0;
	info.iClearByte = 0;
	_LIT(KName, "Sop64Xlate");
	info.iName.Set(KName);
	info.iOwner = aP;
	DChunk* c = NULL;
	TLinAddr run = 0;
	TInt r = aP->NewChunk(c, info, run);
	if (r != KErrNone)
		{
		if (c)
			c->Close(NULL);
		return r;
		}
	aX.iChunk = c;
	aX.iBase = (TLinAddr)c->Base(aP);
	aX.iUsed = 0;
	// page 0: the trampoline every translated section returns to (x30 = the chunk base, w16 = the guest target): the
	// cache lookup -- a hit branches straight to the host code, in the process; a miss traps (svc #0x5A65) and the
	// kernel translates / looks up, fills the entry and returns to the host code. x15 and x17 are free at an exit.
	const TLinAddr t = Grow(aX, KCacheOffset + KCacheEntries * 8);
	if (!t)
		return KErrNoMemory;
	const TUint32 tramp[] =
		{
		0xD3400000u | (1u << 16) | (14u << 10) | (16u << 5) | 17,			// ubfx x17, x16, #1, #14
		0x8B000000u | (17u << 16) | (3u << 10) | (30u << 5) | 17,			// add x17, x30, x17, lsl #3
		0xF9400000u | ((KCacheOffset / 8) << 10) | (17u << 5) | 15,			// ldr x15, [x17, #KCacheOffset]
		0x51000400u | (15u << 5) | 17,							// sub w17, w15, #1 (= the guest)
		// no flags: the guest NZCV is live across an exit (RVCT's 64-bit compares and the VFP compare helpers return
		// their result in the flags; "cmp" here turned a "blt" after such a call around)
		0x4A000000u | (16u << 16) | (17u << 5) | 17,					// eor w17, w17, w16
		0x35000000u | (3u << 5) | 17,							// cbnz w17, miss
		0x8B400000u | (15u << 16) | (32u << 10) | (30u << 5) | 17,			// add x17, x30, x15, lsr #32
		0xD61F0000u | (17u << 5),							// br x17
		0xD4000001u | (0x5A65u << 5),							// miss: svc #0x5A65
		0xD4200000u,									// brk
		};
	kumemput((TAny*)t, tramp, sizeof(tramp));
	Cache::IMB_Range(t, sizeof(tramp));
	return KErrNone;
	}

void Trap(void*, uint32_t aPc, const char* aWhy)
	{
	(void)aPc; (void)aWhy;	// counted in XlateOut; one line per section is printed instead
	}

// the translator's working buffer: the kernel heap, or past 1 MB (a big DLL wants tens of MB in one piece) a
// kernel-mapped chunk of its own, committed for this translation and closed after it
TUint8* BufAlloc(TInt aBytes, DChunk*& aChunk)
	{
	aChunk = NULL;
	if (aBytes <= (1 << 20))
		return (TUint8*)Kern::Alloc(aBytes);
	const TInt size = (aBytes + KPageSize - 1) & ~(KPageSize - 1);
	TChunkCreateInfo info;
	info.iType = TChunkCreateInfo::ESharedKernelSingle;
	info.iMaxSize = size;
	info.iMapAttr = EMapAttrCachedMax;
	info.iOwnsMemory = ETrue;
	TLinAddr lin = 0;
	TUint32 attr = 0;
	if (Kern::ChunkCreate(info, aChunk, lin, attr) != KErrNone)
		{
		aChunk = NULL;
		return NULL;
		}
	if (Kern::ChunkCommit(aChunk, 0, size) != KErrNone)
		{
		Kern::ChunkClose(aChunk);
		aChunk = NULL;
		return NULL;
		}
	return (TUint8*)lin;
	}

void BufFree(TUint8* aBuf, DChunk*& aChunk)
	{
	if (aChunk)
		Kern::ChunkClose(aChunk);
	else
		Kern::Free(aBuf);
	aChunk = NULL;
	}

// the section of aGuest (aThumb: its Thumb translation): found, or translated now (its code segment's text)
const TSection* Section(TProcessXlate& aX, DProcess* aP, TUint32 aGuest, TBool aThumb)
	{
	if (aX.iDead)
		{
		// drop the sections of unmapped code segments (Sop64XlateCodeUnmapped queued them); their host code stays in
		// the chunk, unreachable (the cache entries went at the unmap)
		TUint32 base[KMaxDead], size[KMaxDead];
		NKern::FMWait(&TheDeadLock);
		const TInt dead = aX.iDead;
		for (TInt i = 0; i < dead && i < KMaxDead; i++) { base[i] = aX.iDeadBase[i]; size[i] = aX.iDeadSize[i]; }
		aX.iDead = 0;
		NKern::FMSignal(&TheDeadLock);
		// a dropped section stays in the table, dead: a DLL that is unloaded and loaded again (an MMF controller
		// plug-in per sound, ECom plug-ins) maps the same text at the same address, and its translation is reused --
		// re-translating it each time grew the chunk until it overflowed (Lines Deluxe: 175 MB, then phgl's 119 MB
		// failed and the next transfer had no translation)
		for (TInt i = 0; i < aX.iSections; i++)
			{
			TSection& s = aX.iSection[i];
			TBool gone = dead > KMaxDead;
			for (TInt j = 0; !gone && j < dead; j++)
				gone = s.iGuest < base[j] + size[j] && base[j] < s.iGuest + s.Unit() * s.iUnits;
			if (gone && !s.iDead)
				{
				s.iDead = ETrue;
				Kern::Printf("[sop64] dropped the translation of %08x+%x (its code segment was unmapped; kept for reuse)",
					s.iGuest, s.Unit() * s.iUnits);
				}
			}
		}
	for (TInt i = 0; i < aX.iSections; i++)
		{
		const TSection& s = aX.iSection[i];
		if (!s.iDead && !s.iThumb == !aThumb && aGuest - s.iGuest < s.Unit() * s.iUnits)
			return &s;
		}
	if (aX.iSections == aX.iCapacity)
		{
		const TInt cap = aX.iCapacity ? 2 * aX.iCapacity : KFirstSections;
		TSection* s = (TSection*)Kern::ReAlloc(aX.iSection, cap * sizeof(TSection));
		if (!s)
			{
			Kern::Printf("[sop64] no memory for %d sections", cap);
			return NULL;
			}
		aX.iSection = s;
		aX.iCapacity = cap;
		}
	DCodeSeg::Wait();
	// the kernel sees a 32-bit process's memory at KSop64AliasBase + x (kern_priv.h): code segments, user copies
	DCodeSeg* cs = Kern::CodeSegFromAddress(KSop64AliasBase + aGuest, aP);
	TUint32 base = cs ? (TUint32)cs->iRunAddress : 0, size = cs ? cs->iSize : 0;
	// only 32-bit code: KSop64AliasBase + x is also where 64-bit ROM code lives (0x180000000+), so a truncated 64-bit
	// function pointer that reached 32-bit code lands in a 64-bit module -- never A32 or Thumb
	TBool guestCode = cs && (cs->iAttr & KCodeSegAttSop64);
	TBuf8<64> name;
	if (cs)
		name.Copy(cs->iRootName.Left(64));
	DCodeSeg::Signal();
	TBool generated = EFalse;
	if (!cs && aGuest < 0x80000000u)
		{
		// generated code: a launcher that unpacks its program into its own data and jumps there (Lonely Cat Games'
		// MauMau_3.exe inflates app.bin to 0x402000, past its 8 KB code). The section = the run of readable pages
		// from the target's page on (up to 2 MB); it is translated like a code segment. (Not yet dropped when the
		// guest rewrites it: the launchers seen write once, then run.)
		const TUint32 start = aGuest & ~0xFFFu;
		TUint32 end = start;
		// a page is taken when the guest can read it: AT S1E0R + PAR_EL1.F (a kernel read of an unmapped user page is a
		// FATAL exception on this port -- Kern::KUSafeRead faulted at the first page past the data, boot 4665)
		while (end - start < 0x200000u)
			{
			TUint64 par;
			__asm__ __volatile__("at s1e0r, %1; isb; mrs %0, par_el1" : "=r"(par) : "r"((TUint64)KSop64AliasBase + end));
			if (par & 1)
				break;
			end += 0x1000;
			}
		if (end != start)
			{
			base = start;
			size = end - start;
			guestCode = ETrue;
			generated = ETrue;
			name.Copy(_L8("generated code"));
			Kern::Printf("[sop64] %08x is in no code segment: translating the generated code at %08x+%x", aGuest, base, size);
			}
		}
	if (!size)
		{
		Kern::Printf("[sop64] no code segment at %08x", aGuest);
		return NULL;
		}
	if (!guestCode)
		{
		Kern::Printf("[sop64] %08x is in %S, a 64-bit module (+%x): a truncated 64-bit pointer reached 32-bit code", aGuest,
			&name, aGuest - base);
		return NULL;
		}
	const TUint32 words = size / 4, units = aThumb ? 2 * words : words;
	// the guest text (read in this process: the current one), then the translator's arena (Thumb: ~ 2x the A32 code
	// per byte, an entry per halfword)
	// (-1 = the arena was too small: again with twice the arena, up to 4 times)
	TInt arenaBytes = (TInt)words * (aThumb ? 128 : 64) + 65536;
	TUint8* buf = NULL;
	DChunk* bufChunk = NULL;
	sop64::XlateOut out;
	TUint32 hash = 0;
	TInt r = -1;
	for (TInt attempt = 0; attempt < 4 && r == -1; attempt++, arenaBytes *= 2)
		{
		if (buf)
			BufFree(buf, bufChunk);
		buf = BufAlloc(4 * words + arenaBytes, bufChunk);
		if (!buf)
			{
			Kern::Printf("[sop64] no memory to translate %08x+%x (%d bytes)", base, size, 4 * words + arenaBytes);
			return NULL;
			}
		kumemget(buf, (const TAny*)(KSop64AliasBase + base), 4 * words);
		if (attempt == 0)
			{
			hash = 2166136261u;
			for (TUint32 k = 0; k < 4 * words; k++)
				hash = (hash ^ buf[k]) * 16777619u;
			for (TInt i = 0; i < aX.iSections; i++)
				{
				TSection& d = aX.iSection[i];
				if (d.iDead && d.iGuest == base && d.iUnits == units && !d.iThumb == !aThumb && d.iHash == hash)
					{
					d.iDead = EFalse;
					BufFree(buf, bufChunk);
					Kern::Printf("[sop64] reused the translation of %08x+%x %s (the same text mapped again)", base, size,
						aThumb ? "Thumb" : "A32");
					return &d;
					}
				}
			}
		out = sop64::XlateOut();
		out.trap = &Trap;
		r = aThumb
			? sop64::TranslateT32Raw((const uint16_t*)buf, units, base, buf + 4 * words, arenaBytes, out)
			: sop64::TranslateA32Raw((const uint32_t*)buf, units, base, buf + 4 * words, arenaBytes, out);
		}
	const TSection* res = NULL;
	if (r == 0)
		{
		const TInt bytes = (TInt)out.codeWords * 4;
		const TLinAddr host = Grow(aX, bytes);
		if (host)
			{
			kumemput((TAny*)host, out.code, bytes);
			Cache::IMB_Range(host, bytes);
			TSection& s = aX.iSection[aX.iSections++];
			s.iGuest = base;
			s.iUnits = units;
			s.iThumb = aThumb;
			s.iHost = host;
			s.iTable = host + bytes - 4 * units;
			s.iHash = hash;
			s.iGenerated = generated;
			s.iDead = EFalse;
			res = &s;
			Kern::Printf("[sop64] translated %08x+%x %s -> %lx (%d host bytes, %d traps%s%s)", base, size,
				aThumb ? "Thumb" : "A32", (unsigned long)host,
				bytes, (TInt)out.untranslated, out.error ? ": first " : "", out.error ? out.error : "");
			}
		}
	else
		Kern::Printf("[sop64] translation of %08x+%x failed: %d", base, size, r);
	BufFree(buf, bufChunk);
	return res;
	}

// the host address of guest aGuest's translation (0 = none)
TLinAddr HostOf(TProcessXlate& aX, DProcess* aP, TUint32 aGuest)
	{
	// bit 0 = Thumb (a halfword address); else an A32 word address
	const TBool thumb = aGuest & 1;
	const TUint32 g = aGuest & ~1u;
	if (!thumb && (g & 3))
		return 0;
	const TSection* s = Section(aX, aP, g, thumb);
	if (!s)
		return 0;
	TUint32 off = 0;
	kumemget(&off, (const TAny*)(s->iTable + 4 * ((g - s->iGuest) / s->Unit())), 4);
	return s->iHost + off;
	}

void Lock()
	{
	if (!TheLock)
		{
		DMutex* m = NULL;
		_LIT(KLock, "Sop64Xlate");
		if (Kern::MutexCreate(m, KLock, KMutexOrdGeneral0) == KErrNone)
			{
			if (__sync_val_compare_and_swap(&TheLock, (DMutex*)NULL, m) != NULL)
				m->Close(NULL);
			}
		}
	Kern::MutexWait(*TheLock);
	}

void Unlock()
	{
	Kern::MutexSignal(*TheLock);
	}

} // namespace

extern "C" TInt Sop64XlateThreadEntry(DThread* aT, TUint32 aGuestPc, TUint32 /*aGuestSp*/, TUint64* aHostPc, TUint64* aLr)
	{
	DProcess* p = aT->iOwningProcess;
	NKern::ThreadEnterCS();
	Lock();
	TProcessXlate* x = Find(p, EFalse);
	if (!x)
		{
		// the decision, once per process: Translate, or Auto on a SoC without native AArch32
		// bits 8+ of the mode value = a trace budget: that many cross-section transfers (calls and returns between
		// translated sections) are logged with r0-r3 and lr, and bypass the trampoline's cache meanwhile
		const TInt modeValue = ReadMode(KSop64ModeKey, KSop64ModeAuto), mode = modeValue & 0xFF;
		const TInt caps = ReadMode(KSop64CapsKey, KSop64CapNative);
		x = Find(p, ETrue);
		x->iTranslated = mode == KSop64ModeTranslate || (mode == KSop64ModeAuto && !(caps & KSop64CapNative));
		x->iTrace = x->iTranslated ? (modeValue >> 8) : 0;
		Kern::Printf("[sop64] %O: mode %d caps %d -> %s", p, mode, caps, x->iTranslated ? "translated" : "native AArch32");
		if (x->iTranslated && CreateChunk(*x, p) != KErrNone)
			{
			Kern::Printf("[sop64] no translation chunk: native AArch32");
			x->iTranslated = EFalse;
			}
		}
	TInt r = KErrNotSupported;
	if (x->iTranslated)
		{
		const TLinAddr h = HostOf(*x, p, aGuestPc);
		if (!h)
			Kern::Printf("[sop64] no translation for the entry point %08x", aGuestPc);
		if (h)
			{
			*aHostPc = h;
			*aLr = x->iBase;		// the trampoline
			r = KErrNone;
			}
		}
	Unlock();
	NKern::ThreadLeaveCS();
	return r;
	}

// reads (guest addresses, seen at KSop64AliasBase + x) only inside [sp, the stack's top): the committed part of the
// guest stack (an exception in the miss handler cannot be trapped here: XTRAP kills the thread on this port)
TUint32 TheTraceSp, TheTraceTop;
TInt SafeGet(TAny* aDst, TUint32 aSrc, TInt aLen)
	{
	if (aSrc < TheTraceSp || aSrc + (TUint32)aLen > TheTraceTop || aSrc + (TUint32)aLen < aSrc)
		return KErrArgument;
	kumemget(aDst, (const TAny*)(KSop64AliasBase + aSrc), aLen);
	return KErrNone;
	}

// the trace's view of a guest pointer (on the stack) that may be a 16-bit descriptor (TBufC, TPtrC, TPtr, TBuf, TPtr to an HBufC):
// up to 60 characters as ASCII in aOut, or an empty string when it does not look like one
void TraceDes(TUint32 aAddr, char* aOut)
	{
	aOut[0] = 0;
	if (aAddr < 0x1000 || (aAddr & 3))
		return;
	TUint32 h[3];
	if (SafeGet(h, aAddr, 12) != KErrNone)
		return;
	const TUint32 type = h[0] >> 28, len = h[0] & 0x0FFFFFFFu;
	if (len == 0 || len > 256 || type > 4)
		return;
	TUint32 data = type == 0 ? aAddr + 4 : type == 1 ? h[1] : type == 3 ? aAddr + 8 : h[2];
	if (type == 4)
		data += 4;
	TUint16 c[60];
	const TUint32 n = len < 60 ? len : 60;
	if (SafeGet(c, data, 2 * n) != KErrNone)
		return;
	TUint32 i = 0;
	for (; i < n; i++)
		{
		if (c[i] < 0x20 || c[i] > 0x7E)
			{
			aOut[0] = 0;
			return;
			}
		aOut[i] = (char)c[i];
		}
	aOut[i] = 0;
	}

extern "C" TInt Sop64XlateMiss(SA64UserFrame* aF)
	{
	DProcess* p = TheCurrentThread->iOwningProcess;
	const TUint32 target = (TUint32)aF->iX[16];
	NKern::ThreadEnterCS();
	Lock();
	TInt r = KErrNotFound;
	TProcessXlate* x = Find(p, EFalse);
	if (x && x->iTranslated)
		{
		const TLinAddr h = HostOf(*x, p, target);
		if (h && x->iTrace > 0)
			{
			// only the EXE's own transfers are logged (calls out of it: lr in it; returns into it: the target in it;
			// EXEs link below the DLL area); the rest still bypass the cache, so no call of the EXE's is missed
			const TUint32 lr = (TUint32)aF->iX[14];
			if (target < 0x70000000u || lr < 0x70000000u)
				{
				x->iTrace--;
				char d1[64], d2[64];
				TheTraceSp = (TUint32)aF->iX[13];
				const DThread* t = TheCurrentThread;
				TUint64 top = (TUint64)t->iUserStackRunAddress + (TUint64)t->iUserStackSize;
				if (top >= (TUint64)KSop64AliasBase)
					top -= (TUint64)KSop64AliasBase;
				TheTraceTop = (top > TheTraceSp && top - TheTraceSp <= 0x100000u) ? (TUint32)top : TheTraceSp;	// unknown: none
				TraceDes((TUint32)aF->iX[1], d1);
				TraceDes((TUint32)aF->iX[2], d2);
				Kern::Printf("[sop64tr] %08x r0 %08x r1 %08x r2 %08x r3 %08x lr %08x sp %08x%s%s%s%s", target, (TUint32)aF->iX[0],
				(TUint32)aF->iX[1], (TUint32)aF->iX[2], (TUint32)aF->iX[3], (TUint32)aF->iX[14], (TUint32)aF->iX[13],
				d1[0] ? " r1=" : "", d1, d2[0] ? " r2=" : "", d2);
				}
			aF->iElr = h;
			aF->iX[30] = x->iBase;
			r = KErrNone;
			}
		else if (h)
			{
			// the trampoline's cache: the key last (a racing reader of the same entry sees the old or no key)
			const TLinAddr e = x->iBase + KCacheOffset + 8 * ((target >> 1) & (KCacheEntries - 1));
			const TUint32 none = 0, key = target + 1, off = (TUint32)(h - x->iBase);
			kumemput((TAny*)e, &none, 4);
			kumemput((TAny*)(e + 4), &off, 4);
			__asm__ __volatile__("dmb ish" : : : "memory");
			kumemput((TAny*)e, &key, 4);
			aF->iElr = h;
			aF->iX[30] = x->iBase;
			r = KErrNone;
			}
		}
	Unlock();
	NKern::ThreadLeaveCS();
	if (r != KErrNone)
		Kern::Printf("[sop64] translated code went to %08x: no translation (r0 %08x r1 %08x r2 %08x r3 %08x r12 %08x lr %08x)",
			target, (TUint32)aF->iX[0], (TUint32)aF->iX[1], (TUint32)aF->iX[2], (TUint32)aF->iX[3], (TUint32)aF->iX[12],
			(TUint32)aF->iX[14]);
	return r;
	}

// the guest address whose translation holds host address aHostPc in the current process (0 = none): for the
// exception dump (xa_exec.cpp DumpExcInfo), so a fault in translated code names its guest instruction. A section's host
// code runs from iHost to its dispatch table; the table's offsets grow with the guest address, so a binary search finds
// the last unit that starts at or before aHostPc. No lock: a diagnostic read in the faulting thread.
extern "C" TUint32 Sop64XlateGuestOf(TUint64 aHostPc)
	{
	TProcessXlate* x = Find(TheCurrentThread->iOwningProcess, EFalse);
	if (!x)
		return 0;
	for (TInt i = 0; i < x->iSections; i++)
		{
		const TSection& s = x->iSection[i];
		if (aHostPc < s.iHost || aHostPc >= s.iTable)
			continue;
		const TUint32 off = (TUint32)(aHostPc - s.iHost);
		TUint32 lo = 0, hi = s.iUnits;		// the answer is in [lo, hi)
		while (hi - lo > 1)
			{
			const TUint32 mid = (lo + hi) / 2;
			TUint32 v = 0;
			if (Kern::SafeRead((const TAny*)(s.iTable + 4 * mid), &v, 4))
				return 0;
			if (v <= off)
				lo = mid;
			else
				hi = mid;
			}
		return s.iGuest + lo * s.Unit() + (s.iThumb ? 1 : 0);
		}
	return 0;
	}

// the memory model unmapped a code segment from a 32-bit process (a DLL unloaded): a DLL loaded later can reuse its
// addresses, so its translation must go. Called with the code segment lock held, so no DMutex here (Section() takes
// that lock under ours): the cache entries are cleared now (plain user memory, a cache hit never reaches the kernel)
// and the range is queued for Section(), which drops the sections under our lock.
extern "C" void Sop64XlateCodeUnmapped(DProcess* aP, TUint32 aBase, TUint32 aSize)
	{
	TProcessXlate* x = NULL;
	for (TInt i = 0; i < KMaxProcesses && !x; i++)
		if (TheTable[i].iProcessId == aP->iId)
			x = &TheTable[i];
	if (!x || !x->iTranslated || !aSize)
		return;
	NKern::FMWait(&TheDeadLock);
	if (x->iDead < KMaxDead)
		{
		x->iDeadBase[x->iDead] = aBase;
		x->iDeadSize[x->iDead] = aSize;
		}
	x->iDead++;
	NKern::FMSignal(&TheDeadLock);
	if (TheCurrentThread->iOwningProcess != aP)
		{
		// another process unmapping it (the process is dying: nothing runs its code any more)
		Kern::Printf("[sop64] %08x+%x unmapped from another process: its cache entries stay", aBase, aSize);
		return;
		}
	TUint32 block[128];			// 64 entries: (key, offset) pairs
	const TUint32 none = 0;
	for (TInt i = 0; i < KCacheEntries; i += 64)
		{
		const TLinAddr e = x->iBase + KCacheOffset + 8 * i;
		kumemget(block, (const TAny*)e, sizeof block);
		for (TInt j = 0; j < 64; j++)
			if (block[2 * j] && block[2 * j] - 1 - aBase < aSize)
				kumemput((TAny*)(e + 8 * j), &none, 4);
		}
	}

// FNV-1a of guest text, as Translate hashes it (read through the alias in 4 KB pieces)
static TUint32 GuestHash(TUint32 aBase, TUint32 aBytes)
	{
	TUint8 buf[1024];
	TUint32 hash = 2166136261u;
	for (TUint32 o = 0; o < aBytes; o += sizeof(buf))
		{
		const TUint32 n = aBytes - o < sizeof(buf) ? aBytes - o : sizeof(buf);
		kumemget(buf, (const TAny*)(KSop64AliasBase + aBase + o), n);
		for (TUint32 k = 0; k < n; k++)
			hash = (hash ^ buf[k]) * 16777619u;
		}
	return hash;
	}

// ETrue = the thread goes on: the trap was in generated code (outside every code segment) that was written again
// after it was translated without an IMB_Range for the new part -- Mau Mau's launcher translates its unpacked
// program while still writing it. The section is dropped and the thread resumes at the new translation of the word.
extern "C" TBool Sop64XlateTrap(SA64UserFrame* aF, TUint64 aEsr)
	{
	DProcess* p = TheCurrentThread->iOwningProcess;
	const TLinAddr pc = (TLinAddr)aF->iElr;
	const TUint32 idx = (TUint32)aEsr & 0xffffu;		// brk #<guest word index> (low 16 bits)
	TBool resumed = EFalse;
	TUint32 staleBase = 0, staleSize = 0, staleGuest = 0;
	NKern::ThreadEnterCS();
	Lock();
	TProcessXlate* x = Find(p, EFalse);
	for (TInt i = 0; x && i < x->iSections && !staleSize; i++)
		{
		const TSection& s = x->iSection[i];
		if (pc < s.iHost || pc >= s.iTable)
			continue;
		// the word whose host offset is the largest one <= pc among those with this index (mod 64 K)
		for (TUint32 w = idx; w < s.iUnits; w += 0x10000)
			{
			TUint32 off = 0, next = 0;
			kumemget(&off, (const TAny*)(s.iTable + 4 * w), 4);
			if (w + 1 < s.iUnits)
				kumemget(&next, (const TAny*)(s.iTable + 4 * (w + 1)), 4);
			else
				next = (TUint32)(s.iTable - s.iHost);
			if (pc >= s.iHost + off && pc < s.iHost + next)
				{
				TUint32 word = 0;
				const TUint32 g = s.iGuest + s.Unit() * w;
				kumemget(&word, (const TAny*)(KSop64AliasBase + g), 4);
				Kern::Printf("[sop64] untranslated %s %08x at guest %08x (section %08x +%x)", s.iThumb ? "Thumb" : "A32",
					s.iThumb ? (word & 0xffff) << 16 | word >> 16 : word, g | (s.iThumb ? 1 : 0), s.iGuest, g - s.iGuest);
				const TUint32 bytes = s.Unit() * s.iUnits;
				if (s.iGenerated && GuestHash(s.iGuest, bytes) != s.iHash)
					{
					staleBase = s.iGuest; staleSize = bytes; staleGuest = g | (s.iThumb ? 1 : 0);
					}
				break;
				}
			}
		}
	Unlock();
	if (staleSize)
		{
		// dropped at the next lookup (the queue also clears the trampoline cache entries over it); the lookup below
		// makes the new translation from the text as it is now (a dead section with the same hash would be revived)
		Sop64XlateCodeUnmapped(p, staleBase, staleSize);
		Lock();
		const TLinAddr h = HostOf(*x, p, staleGuest);
		Unlock();
		if (h)
			{
			Kern::Printf("[sop64] generated code %08x+%x changed after its translation: translated again, resuming at %08x",
				staleBase, staleSize, staleGuest);
			aF->iElr = h;
			resumed = ETrue;
			}
		}
	NKern::ThreadLeaveCS();
	return resumed;
	}
