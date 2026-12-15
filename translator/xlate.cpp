// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xlate.cpp -- the rung-1 A32 -> AArch64 translator (see xlate.h for the register and flag model).
// Basis: the Arm Architecture Reference Manual (A32 encodings, ARMv5/v6; the AArch64 encodings of the instructions
// emitted). New code (Phorepoc).
#include "xlate_core.h"

inline void* operator new(size_t, void* p) noexcept { return p; }

namespace sop64 {
namespace {

// the AArch64 svc immediate of a translated A32 svc (its exec number in w16): the kernel hands it to the 32-bit exec path
const uint32_t KSvcMarker = 0x5A64;
const unsigned XS0 = 16, XS1 = 17, XS2 = 15, ZR = 31;	// scratch registers (x15: guest r15 is never in a register); the zero register

// a bump arena: every buffer the translator needs comes from the caller's memory (the runtime has no heap of its own)
struct Arena
	{
	unsigned char* p; size_t left;
	void* Take(size_t n) { n = (n + 15) & ~(size_t)15; if (n > left) return 0; void* r = p; p += n; left -= n; return r; }
	};

// a fixed-capacity vector from the arena: on overflow it stops growing and remembers that (the result is then refused)
template <class T> struct Vec
	{
	T* d = 0; size_t n = 0, cap = 0; bool over = false; T dummy{};
	void Init(Arena& a, size_t c) { d = (T*)a.Take(c * sizeof(T)); cap = d ? c : 0; over = !d; }
	void push_back(const T& v) { if (n < cap) d[n++] = v; else over = true; }
	size_t size() const { return n; }
	void resize(size_t k) { if (k <= cap) n = k; }
	T& operator[](size_t i) { return i < n ? d[i] : dummy; }
	T* begin() { return d; }
	T* end() { return d + n; }
	};

inline uint32_t Ror32(uint32_t v, unsigned n) { n &= 31; return n ? (v >> n) | (v << (32 - n)) : v; }

class Emitter
	{
public:
	Vec<uint32_t> c;
	void Put(uint32_t w) { c.push_back(w); }
	size_t Here() const { return c.size(); }
	// 32-bit constant into wd (movz + movk)
	void Const(unsigned d, uint32_t v)
		{
		Put(0x52800000u | ((v & 0xFFFF) << 5) | d);			// movz wd, #lo
		if (v >> 16)
			Put(0x72A00000u | ((v >> 16) << 5) | d);			// movk wd, #hi, lsl 16
		}
	void AddSubReg(bool sub, bool s, unsigned d, unsigned n, unsigned m, unsigned sh, unsigned amt)
		{ Put(0x0B000000u | (sub ? 0x40000000u : 0) | (s ? 0x20000000u : 0) | (sh << 22) | (m << 16) | (amt << 10) | (n << 5) | d); }
	void AddSubImm(bool sub, bool s, unsigned d, unsigned n, uint32_t imm12)
		{ Put(0x11000000u | (sub ? 0x40000000u : 0) | (s ? 0x20000000u : 0) | (imm12 << 10) | (n << 5) | d); }
	// opc 0 AND, 1 ORR, 2 EOR, 3 ANDS; inv = BIC/ORN/EON/BICS
	void Logical(unsigned opc, bool inv, unsigned d, unsigned n, unsigned m, unsigned sh, unsigned amt)
		{ Put(0x0A000000u | (opc << 29) | (sh << 22) | (inv ? 1u << 21 : 0) | (m << 16) | (amt << 10) | (n << 5) | d); }
	void AdcSbc(bool sbc, bool s, unsigned d, unsigned n, unsigned m)
		{ Put(0x1A000000u | (sbc ? 0x40000000u : 0) | (s ? 0x20000000u : 0) | (m << 16) | (n << 5) | d); }
	void Madd(unsigned d, unsigned n, unsigned m, unsigned a) { Put(0x1B000000u | (m << 16) | (a << 10) | (n << 5) | d); }
	void MrsNzcv(unsigned t) { Put(0xD53B4200u | t); }
	void MsrNzcv(unsigned t) { Put(0xD51B4200u | t); }
	void Br(unsigned n) { Put(0xD61F0000u | (n << 5)); }
	// loads/stores through [xN] (no offset): kind = the AArch64 opcode with offset 0
	void Mem(uint32_t kind, unsigned t, unsigned n) { Put(kind | (n << 5) | t); }
	void MemOff(uint32_t kind, unsigned t, unsigned n, uint32_t scaled) { Put(kind | (scaled << 10) | (n << 5) | t); }
	};

const uint32_t AA64_LDR = 0xB9400000u, AA64_STR = 0xB9000000u, AA64_LDRB = 0x39400000u, AA64_STRB = 0x39000000u,
	AA64_LDRH = 0x79400000u, AA64_STRH = 0x79000000u, AA64_LDRSB = 0x39C00000u, AA64_LDRSH = 0x79C00000u;

class Translator
	{
public:
	// aThumb: a Thumb section (aN halfwords at aW); else A32 (aN words)
	Translator(const uint32_t* aW, size_t aN, uint32_t aBase, bool aThumb)
		: iW(aW), iH((const uint16_t*)aW), iN(aN), iBase(aBase), iThumb(aThumb), iUnit(aThumb ? 2 : 4) {}
	int Run(Arena& aArena, XlateOut& aOut);
private:
	const uint32_t* iW; const uint16_t* iH; size_t iN; uint32_t iBase;
	bool iThumb; uint32_t iUnit;			// a Thumb section: one entry per halfword
	Emitter e;
	Vec<size_t> iHostAt;				// guest instruction index -> host instruction index
	struct Fix { uint32_t at; uint32_t target; bool cond; };	// 12 bytes: a Thumb section reserves two per halfword
	Vec<Fix> iFix;
	uint32_t iPc = 0;					// the current instruction's guest address
	// an instruction that cannot be translated: back to Run's per-word handler (no exceptions in the runtime)
	intptr_t iJmp[5];
	const char* iWhy = 0;

	[[noreturn]] void Bad(const char* why) { iWhy = why; __builtin_longjmp(iJmp, 1); }
	unsigned R(unsigned r) { if (r == 15) Bad("pc as an operand here"); return r; }
	void One(uint32_t w);
	void DataProc(uint32_t w);
	void DataProcTo(uint32_t w, unsigned op, bool s, unsigned d, unsigned rn, unsigned m);
	unsigned Op2(uint32_t w, bool flagsLogical, bool& carryDone);
	void LoadStore(uint32_t w);
	void LoadStoreExtra(uint32_t w);
	void ParallelAddSub(uint32_t w);
	void Ge(bool sub, unsigned rd, unsigned rn, unsigned rm, bool u, bool bytes);
	void GeStore(unsigned from);
	void Sel(uint32_t w);
	void BlockTransfer(uint32_t w);
	void FixLogicalFlags(unsigned res);
	// true when no path from the A32 instruction after aPc reads the guest C or V flags before an instruction writes both
	// (a flag-setting logical instruction then needs only N and Z)
	bool CVDeadAfter(uint32_t aPc, int& aBudget) const;
	// Thumb: one instruction at iPc (h2 = the next halfword); most map onto their A32 equivalent (A32), translated with
	// pc reading as iPc + 4. Returns its length in halfwords.
	unsigned ThumbOne(uint32_t h, uint32_t h2);
	void A32(uint32_t w) { const uint32_t pc = iPc; iPc -= 4; One(w); iPc = pc; }
	bool Inside(uint32_t g) const { return g >= iBase && g - iBase < iUnit * (uint32_t)iN; }
	void ThumbBranch(uint32_t target, unsigned cond, bool link, bool toArm);
	// the section's fixed stubs (see Run): the dispatcher (w16 = a guest address) and the exit to the host (ret, w16 =
	// the guest address the guest went to)
	size_t iDispatch = 0, iExit = 0, iTableAdr = 0;
	void BranchTo(size_t aHostIdx) { e.Put(0x14000000u | ((uint32_t)((int32_t)aHostIdx - (int32_t)e.Here()) & 0x3FFFFFF)); }
	void ToDispatch() { BranchTo(iDispatch); }			// w16 = the guest target
	// a conditional branch to guest aTarget in this section (op = b.cond, or cbz / cbnz wN, imm19 = 0): b.cond and cbz
	// reach +-1 MB; in a section whose code may be bigger (iFar), the inverse over a b (+-128 MB) instead
	bool iFar = false;
	void CondFix(uint32_t aOp, uint32_t aInvOp, uint32_t aTarget)
		{
		if (!iFar) { iFix.push_back({(uint32_t)e.Here(), aTarget, true}); e.Put(aOp); return; }
		e.Put(aInvOp | (2u << 5));						// the inverse, past the b
		iFix.push_back({(uint32_t)e.Here(), aTarget, false});
		e.Put(0x14000000u);
		}
	void IndirectTo(unsigned r) { e.Logical(1, false, XS0, ZR, r, 0, 0); ToDispatch(); }
	void Stubs();
	// VFP (VFPv2/v3-D16): guest d0-d15 in host v0-v15 (the low 64 bits); single s2n = lane 0, s2n+1 = lane 1 of v n.
	// v27-v30 scratch; v31.s[0] = the FPSCR flags of the last compare (VMRS APSR_nzcv reads them); v31.s[1] = the
	// APSR GE flags as a byte mask (0xFF per set GE bit), written by the modular parallel add / subtract, read by SEL.
	void Vfp(uint32_t w);
	unsigned VReadS(unsigned s, unsigned tmp);		// a guest single as a host scalar register (s<k> view)
	void VWriteS(unsigned s, unsigned from);		// host s<from> -> guest single s
	void VAddr(uint32_t w, unsigned n, bool u, uint32_t off);	// x17 = the VLDR/VSTR address
	};

// The flags of an A32 logical S instruction: N, Z from the result, C from the shifter (already in x17 when it
// changes), V unchanged. x17 holds the old NZCV (+ the shifter's C); the result's N, Z are put into it.
void Translator::FixLogicalFlags(unsigned res)
	{
	e.Logical(3, false, ZR, res, res, 0, 0);			// ands wzr, wres, wres: N, Z
	e.MrsNzcv(XS0);
	e.Put(0xD3400000u | (30u << 16) | (63u << 10) | (XS0 << 5) | XS0);	// lsr x16, x16, #30
	e.Put(0xB3400000u | (34u << 16) | (1u << 10) | (XS0 << 5) | XS1);	// bfi x17, x16, #30, #2
	e.MsrNzcv(XS1);
	}

// A short forward scan of the A32 code after aPc (both ways at a conditional branch, aBudget instructions in all).
// Conservative: anything not known to leave C and V alone ends the scan as "live". BL kills them (the AAPCS does not
// keep the flags across a call, and no callee reads them on entry).
bool Translator::CVDeadAfter(uint32_t aPc, int& aBudget) const
	{
	for (uint32_t a = aPc + 4;; a += 4)
		{
		if (--aBudget < 0 || !Inside(a)) return false;
		const uint32_t w = iW[(a - iBase) / 4];
		const unsigned cond = w >> 28;
		if (cond == 0xF) return false;
		if (cond == 2 || cond == 3 || cond == 6 || cond == 7 || (cond >= 8 && cond <= 13)) return false;	// reads C or V
		const unsigned kind = (w >> 25) & 7;
		if (kind == 5)
			{
			if ((w >> 24) & 1) return true;						// BL
			const uint32_t target = a + 8 + (uint32_t)((int32_t)(w << 8) >> 6);
			if (!CVDeadAfter(target - 4, aBudget)) return false;
			if (cond == 14) return true;
			continue;
			}
		if (kind == 4)									// LDM/STM: no pc load
			{
			if (((w >> 20) & 1) && (w & 0x8000)) return false;
			continue;
			}
		if (kind == 2 || (kind == 3 && !(w & 0x10)))					// LDR/STR
			{
			if (((w >> 12) & 0xF) == 15) return false;
			if (kind == 3 && ((w >> 5) & 3) == 3 && ((w >> 7) & 0x1F) == 0) return false;	// RRX offset
			continue;
			}
		if (kind == 0 && (w & 0x90) == 0x90)
			{
			if ((w & 0x60) == 0 || ((w >> 12) & 0xF) == 15) return false;		// multiplies, swaps; a pc load
			continue;								// LDRH/STRH/LDRSB/LDRSH/LDRD/STRD
			}
		if (kind == 0 || kind == 1)
			{
			const unsigned op = (w >> 21) & 0xF;
			const bool sf = (w >> 20) & 1;
			if (op >= 8 && op <= 11 && !sf) return false;				// MRS/MSR/BX/CLZ/...
			if (((w >> 12) & 0xF) == 15) return false;
			if (kind == 0 && !(w & 0x10) && ((w >> 5) & 3) == 3 && ((w >> 7) & 0x1F) == 0) return false;	// RRX
			if (op >= 5 && op <= 7) return false;					// ADC/SBC/RSC
			const bool arith = op == 2 || op == 3 || op == 4 || op == 10 || op == 11;
			if (sf && arith) { if (cond == 14) return true; continue; }		// writes C and V
			if (sf) return false;							// a logical S: C maybe, V kept
			continue;
			}
		return false;
		}
	}

// Operand 2 of a data-processing instruction as a plain register (w16 when it needs computing). For a logical S
// instruction (flagsLogical) x17 already holds the old NZCV and the shifter's carry is merged into it here.
unsigned Translator::Op2(uint32_t w, bool flagsLogical, bool& carryDone)
	{
	carryDone = false;
	if (w & (1u << 25))
		{
		const unsigned rot = ((w >> 8) & 0xF) * 2;
		const uint32_t v = Ror32(w & 0xFF, rot);
		if (flagsLogical && rot)
			{
			if (v >> 31) e.Put(0xB2400000u | (35u << 16) | (0u << 10) | (XS1 << 5) | XS1);	// orr x17, x17, #1<<29
			else e.Put(0x92400000u | (34u << 16) | (62u << 10) | (XS1 << 5) | XS1);		// and x17, x17, #~(1<<29)
			carryDone = true;
			}
		if (v == 0) return ZR;
		e.Const(XS0, v);
		return XS0;
		}
	if (w & (1u << 4))
		{
		// shift by Rs[7:0]: LSL/LSR by 32 or more = 0, ASR = the sign, ROR = by Rs[4:0]. The amount is clamped
		// without flags: Rs[7:5] != 0 -> 63 (the 64-bit shift of the zero- or sign-extended value then gives A32's result)
		const unsigned m = R(w & 0xF), rs = R((w >> 8) & 0xF), type = (w >> 5) & 3;
		if (flagsLogical)
			{
			// the shifter's carry (x17 holds the guest NZCV, so the host flags are free here): amount a = Rs[7:0];
			// a == 0 keeps C. LSL: bit 32 of (Rm << min(a, 33)); LSR / ASR: bit 0 of ((Rm << 1) >> min(a, 33)) on the
			// zero- / sign-extended value; ROR: bit ((a - 1) & 31)
			e.Put(0x12001C00u | (rs << 5) | XS2);					// and w15, ws, #0xff
			const size_t skip = e.Here(); e.Put(0x34000000u | XS2);			// cbz w15, keep C
			if (type == 3)
				{
				e.Put(0x51000400u | (XS2 << 5) | XS2);				// sub w15, w15, #1
				e.Put(0x12001000u | (XS2 << 5) | XS2);				// and w15, w15, #31
				e.Put(0x1AC02400u | (XS2 << 16) | (m << 5) | XS0);		// lsrv w16, wm, w15
				}
			else
				{
				e.Put(0x52800000u | (33u << 5) | XS0);				// mov w16, #33
				e.Put(0x6B000000u | (XS0 << 16) | (XS2 << 5) | ZR);		// cmp w15, w16
				e.Put(0x1A800000u | (XS0 << 16) | (3u << 12) | (XS2 << 5) | XS2);	// csel w15, w15, w16, lo
				if (type == 0)
					{
					e.Put(0x9AC02000u | (XS2 << 16) | (m << 5) | XS0);		// lslv x16, xm, x15
					e.Put(0xD3400000u | (32u << 16) | (32u << 10) | (XS0 << 5) | XS0);	// ubfx x16, x16, #32, #1
					}
				else
					{
					if (type == 2) e.Put(0x93407C00u | (m << 5) | XS0);		// sxtw x16, wm
					else e.Logical(1, false, XS0, ZR, m, 0, 0);			// mov w16, wm
					e.Put(0xD3400000u | (63u << 16) | (62u << 10) | (XS0 << 5) | XS0);	// lsl x16, x16, #1
					e.Put((type == 2 ? 0x9AC02800u : 0x9AC02400u) | (XS2 << 16) | (XS0 << 5) | XS0);	// asrv / lsrv
					}
				}
			e.Put(0xB3400000u | (35u << 16) | (0u << 10) | (XS0 << 5) | XS1);	// bfi x17, x16, #29, #1 (bit 0)
			e.c[skip] |= ((uint32_t)(e.Here() - skip) & 0x7FFFF) << 5;
			carryDone = true;
			}
		if (type == 3) { e.Put(0x1AC02C00u | (rs << 16) | (m << 5) | XS0); return XS0; }		// rorv w16, wm, ws
		e.Put(0x12001C00u | (rs << 5) | XS2);					// and w15, ws, #0xff
		e.Put(0x53000000u | (5u << 16) | (31u << 10) | (XS2 << 5) | XS0);	// lsr w16, w15, #5
		e.AddSubReg(true, false, XS0, ZR, XS0, 0, 0);				// neg w16, w16
		e.Put(0x53000000u | (26u << 16) | (31u << 10) | (XS0 << 5) | XS0);	// lsr w16, w16, #26 (0 or 63)
		e.Put(0x12001000u | (XS2 << 5) | XS2);					// and w15, w15, #31
		e.Logical(1, false, XS2, XS2, XS0, 0, 0);				// orr w15, w15, w16
		if (type == 2) { e.Put(0x93407C00u | (m << 5) | XS0); e.Put(0x9AC02800u | (XS2 << 16) | (XS0 << 5) | XS0); }	// sxtw; asrv
		else e.Put((type == 0 ? 0x9AC02000u : 0x9AC02400u) | (XS2 << 16) | (m << 5) | XS0);	// lslv / lsrv x16, xm, x15
		e.Logical(1, false, XS0, ZR, XS0, 0, 0);				// w16 = the low half (upper cleared)
		return XS0;
		}
	const unsigned m = w & 0xF, type = (w >> 5) & 3;
	unsigned amt = (w >> 7) & 0x1F;
	if (m == 15)
		{
		if (type != 0 || amt) Bad("shifted pc operand");
		e.Const(XS0, iPc + 8);
		return XS0;
		}
	if (type == 3 && amt == 0)
		{
		// RRX: C:Rm >> 1
		if (flagsLogical)
			{
			// RRXS: the old C (x17 bit 29) in, Rm bit 0 out as the new C
			e.Put(0x53000000u | (29u << 16) | (29u << 10) | (XS1 << 5) | XS0);	// ubfx w16, w17, #29, #1
			e.Put(0x13800000u | (m << 16) | (1u << 10) | (XS0 << 5) | XS0);		// extr w16, w16, wm, #1
			e.Put(0x12000000u | (m << 5) | XS2);					// and w15, wm, #1
			e.Put(0xB3400000u | (35u << 16) | (0u << 10) | (XS2 << 5) | XS1);	// bfi x17, x15, #29, #1
			carryDone = true;
			return XS0;
			}
		e.MrsNzcv(XS0);
		e.Put(0x53000000u | (29u << 16) | (29u << 10) | (XS0 << 5) | XS0);	// ubfx w16, w16, #29, #1
		e.Put(0x13800000u | (m << 16) | (1u << 10) | (XS0 << 5) | XS0);		// extr w16, w16, wm, #1
		return XS0;
		}
	if ((type == 1 || type == 2) && amt == 0) amt = 32;			// LSR/ASR #32
	if (flagsLogical && !(type == 0 && amt == 0))
		{
		// the shifter's carry out: LSL #n -> bit 32-n; LSR/ASR/ROR #n -> bit n-1
		const unsigned bit = type == 0 ? 32 - amt : amt - 1;
		e.Put(0x53000000u | (bit << 16) | (bit << 10) | (m << 5) | XS0);	// ubfx w16, wm, #bit, #1
		e.Put(0xB3400000u | (35u << 16) | (0u << 10) | (XS0 << 5) | XS1);	// bfi x17, x16, #29, #1
		carryDone = true;
		}
	if (type == 0 && amt == 0) return m;
	if (amt == 32)
		{
		if (type == 1) return ZR;					// LSR #32 = 0
		amt = 31;						// ASR #32 = ASR #31 (the sign everywhere)
		}
	e.Logical(1, false, XS0, ZR, m, type, amt);			// orr w16, wzr, wm, <shift> #amt
	return XS0;
	}

void Translator::DataProcTo(uint32_t w, unsigned op, bool s, unsigned d, unsigned rn, unsigned m)
	{
	(void)w; (void)s;
	switch (op)
		{
	case 0: e.Logical(0, false, d, rn, m, 0, 0); break;
	case 1: e.Logical(2, false, d, rn, m, 0, 0); break;
	case 2: e.AddSubReg(true, false, d, rn, m, 0, 0); break;
	case 3: e.AddSubReg(true, false, d, m, rn, 0, 0); break;
	case 4: e.AddSubReg(false, false, d, rn, m, 0, 0); break;
	case 12: e.Logical(1, false, d, rn, m, 0, 0); break;
	case 13: e.Logical(1, false, d, ZR, m, 0, 0); break;
	case 14: e.Logical(0, true, d, rn, m, 0, 0); break;
	case 15: e.Logical(1, true, d, ZR, m, 0, 0); break;
	default: Bad("carry-using data processing into pc");
		}
	}

void Translator::DataProc(uint32_t w)
	{
	// bits 7 and 4 both set (register form) = the multiply / extra load-store space: what One did not handle before
	// this must trap, not read as a register-shifted data-processing instruction (MLS and UMAAL once did, silently)
	if (!(w & (1u << 25)) && (w & 0x90u) == 0x90u) Bad("multiply / extra load-store (other)");
	const unsigned op = (w >> 21) & 0xF, d = (w >> 12) & 0xF, n = (w >> 16) & 0xF;
	const bool s = (w >> 20) & 1;
	const bool logical = op == 0 || op == 1 || op == 8 || op == 9 || op == 12 || op == 13 || op == 14 || op == 15;
	const bool test = op >= 8 && op <= 11;
	if (test && !s && (w & 0x0F9000F0u) == 0x01000050u)		// QADD / QSUB / QDADD / QDSUB rd, rm, rn (Q is not kept)
		{
		const unsigned qop = (w >> 21) & 3, qd = R(d), qm = R(w & 0xF), qn = R(n);
		// saturate the 64-bit x<r> to 32 bits in w<r> (tmp = a scratch); the guest flags are kept in x15
		auto sat = [&](unsigned r, unsigned tmp)
			{
			e.MrsNzcv(XS2);
			e.Put(0xEB20C000u | (r << 16) | (r << 5) | 31);					// cmp xr, wr, sxtw
			e.Put(0x9340FC00u | (63u << 16) | (r << 5) | tmp);				// asr xtmp, xr, #63
			e.Put(0x52007800u | (tmp << 5) | tmp);							// eor wtmp, wtmp, #0x7fffffff
			e.Put(0x1A800000u | (tmp << 16) | (r << 5) | r);				// csel wr, wr, wtmp, eq
			e.MsrNzcv(XS2);
			};
		e.Put(0x93407C00u | (qn << 5) | XS1);								// sxtw x17, wn
		if (qop & 2)														// the doubling forms: sat(2 * Rn) first
			{
			e.Put(0x8B000000u | (XS1 << 16) | (XS1 << 5) | XS1);			// add x17, x17, x17
			sat(XS1, XS0);
			e.Put(0x93407C00u | (XS1 << 5) | XS1);							// sxtw x17, w17
			}
		e.Put(0x93407C00u | (qm << 5) | XS0);								// sxtw x16, wm
		e.Put(((qop & 1) ? 0xCB000000u : 0x8B000000u) | (XS1 << 16) | (XS0 << 5) | XS0);	// add/sub x16, x16, x17
		sat(XS0, XS1);
		e.Logical(1, false, qd, ZR, XS0, 0, 0);							// mov wd, w16
		return;
		}
	if (test && !s) Bad("miscellaneous instruction (MRS/MSR/...)");
	if (d == 15 && !test)
		{
		// mov pc, rm = an indirect branch (a return)
		if (op == 13 && !s && !(w & (1u << 25)) && ((w >> 4) & 0xFF) == 0 && (w & 0xF) != 15) { IndirectTo(w & 0xF); return; }
		if (s) Bad("data processing into pc with S (an exception return)");
		}
	int budget = 24;
	const bool nzOnly = s && logical && !iThumb && d != 15 && CVDeadAfter(iPc, budget);	// C and V dead: N, Z only
	const bool fl = s && logical && !nzOnly;
	if (fl) e.MrsNzcv(XS1);
	unsigned rn = ZR;
	if (op != 13 && op != 15)
		{
		if (n == 15)
			{
			// pc reads as a constant; a logical S keeps the guest NZCV in x17 (MrsNzcv), so pc goes to x15 there -- unless
			// the operand is register-shifted (Op2 uses x15): "tst pc, #0" is every Symbian EXE's first instruction
			const bool regShift = !(w & (1u << 25)) && (w & 0x10);
			if (fl && regShift) Bad("pc as Rn of a logical S instruction");
			rn = fl ? XS2 : XS1;
			e.Const(rn, iPc + 8);
			}
		else rn = n;
		}
	bool carry;
	// add/sub with a small immediate: the immediate form
	if ((w & (1u << 25)) && (op == 2 || op == 4 || op == 10 || op == 11))
		{
		const uint32_t v = Ror32(w & 0xFF, ((w >> 8) & 0xF) * 2);
		const bool sub = op == 2 || op == 10;
		const unsigned dd = test ? ZR : d;
		if (v < 4096) { e.AddSubImm(sub, s, dd, rn, v); return; }
		if ((-v) < 4096 && v) { e.AddSubImm(!sub, s, dd, rn, -v); if (s) Bad("negated immediate with flags"); return; }
		}
	if (!(w & (1u << 25)) && !(w & 0x10) && !fl && d != 15 && op != 3 && op != 5 && op != 6 && op != 7)
		{
		// a register shifted by an immediate (1..31): AArch64's shifted-register operand (ROR only for the logical ones)
		const unsigned type = (w >> 5) & 3, amt = (w >> 7) & 0x1F, m = w & 0xF;
		const bool arith = op == 2 || op == 4 || op == 10 || op == 11;
		if (amt && m != 15 && !(arith && type == 3))
			{
			switch (op)
				{
			case 0: e.Logical(0, false, d, rn, m, type, amt); break;
			case 1: e.Logical(2, false, d, rn, m, type, amt); break;
			case 2: e.AddSubReg(true, s, d, rn, m, type, amt); break;
			case 4: e.AddSubReg(false, s, d, rn, m, type, amt); break;
			case 8: e.Logical(3, false, ZR, rn, m, type, amt); return;		// TST (nzOnly here)
			case 9: e.Logical(2, false, XS0, rn, m, type, amt); e.Logical(3, false, ZR, XS0, XS0, 0, 0); return;
			case 10: e.AddSubReg(true, true, ZR, rn, m, type, amt); return;
			case 11: e.AddSubReg(false, true, ZR, rn, m, type, amt); return;
			case 12: e.Logical(1, false, d, rn, m, type, amt); break;
			case 13: e.Logical(1, false, d, ZR, m, type, amt); break;
			case 14: e.Logical(0, true, d, rn, m, type, amt); break;
			case 15: e.Logical(1, true, d, ZR, m, type, amt); break;
				}
			if (nzOnly) e.Logical(3, false, ZR, d, d, 0, 0);
			return;
			}
		}
	if ((op == 13 || op == 15) && (w & (1u << 25)) && !s && d != 15)		// MOV/MVN #imm: the constant into rd
		{
		const uint32_t v = Ror32(w & 0xFF, ((w >> 8) & 0xF) * 2);
		e.Const(d, op == 13 ? v : ~v);
		return;
		}
	const unsigned m = Op2(w, fl, carry);
	const unsigned d0 = d;
	if (d == 15 && !test) { DataProcTo(w, op, s, XS0, rn, m); ToDispatch(); return; }	// add pc, pc, rN, lsl #2 ...
	(void)d0;
	switch (op)
		{
	case 0: e.Logical(0, false, d, rn, m, 0, 0); break;			// AND
	case 1: e.Logical(2, false, d, rn, m, 0, 0); break;			// EOR
	case 2: e.AddSubReg(true, s, d, rn, m, 0, 0); break;		// SUB
	case 3: e.AddSubReg(true, s, d, m, rn, 0, 0); break;		// RSB
	case 4: e.AddSubReg(false, s, d, rn, m, 0, 0); break;		// ADD
	case 5: e.AdcSbc(false, s, d, rn, m); break;			// ADC
	case 6: e.AdcSbc(true, s, d, rn, m); break;			// SBC
	case 7: e.AdcSbc(true, s, d, m, rn); break;			// RSC
	case 8: e.Logical(0, false, XS0, rn, m, 0, 0); if (nzOnly) e.Logical(3, false, ZR, XS0, XS0, 0, 0); else FixLogicalFlags(XS0); return;	// TST
	case 9: e.Logical(2, false, XS0, rn, m, 0, 0); if (nzOnly) e.Logical(3, false, ZR, XS0, XS0, 0, 0); else FixLogicalFlags(XS0); return;	// TEQ
	case 10: e.AddSubReg(true, true, ZR, rn, m, 0, 0); return;	// CMP
	case 11: e.AddSubReg(false, true, ZR, rn, m, 0, 0); return;	// CMN
	case 12: e.Logical(1, false, d, rn, m, 0, 0); break;		// ORR
	case 13: e.Logical(1, false, d, ZR, m, 0, 0); break;		// MOV
	case 14: e.Logical(0, true, d, rn, m, 0, 0); break;		// BIC
	case 15: e.Logical(1, true, d, ZR, m, 0, 0); break;		// MVN
		}
	if (fl) FixLogicalFlags(d);
	if (nzOnly) e.Logical(3, false, ZR, d, d, 0, 0);			// tst wd, wd
	}

// LDR/STR/LDRB/STRB: the effective address in w17, the access through x17
void Translator::LoadStore(uint32_t w)
	{
	const bool reg = (w >> 25) & 1, p = (w >> 24) & 1, u = (w >> 23) & 1, b = (w >> 22) & 1, wb = (w >> 21) & 1, l = (w >> 20) & 1;
	const unsigned n = (w >> 16) & 0xF, t = (w >> 12) & 0xF;
	if (reg && (w & (1u << 4))) Bad("media instruction");
	if (!p && wb) Bad("LDRT/STRT");
	const bool writeback = !p || wb;
	if (n == 15 && !reg)
		{
		if (writeback) Bad("pc-relative with writeback");
		const uint32_t off = w & 0xFFF;
		e.Const(XS1, iPc + 8 + (u ? off : -off));
		}
	else
		{
		if (n == 15 && writeback) Bad("pc-relative with writeback");
		unsigned offReg = ZR; uint32_t imm = 0;
		if (reg)
			{
			const unsigned m = R(w & 0xF), type = (w >> 5) & 3; unsigned amt = (w >> 7) & 0x1F;
			if (type == 3 && amt == 0) Bad("RRX offset");
			if ((type == 1 || type == 2) && amt == 0) amt = 32;
			if (type == 0 && amt == 0) offReg = m;
			else if (amt == 32) { if (type == 1) offReg = ZR; else { e.Logical(1, false, XS0, ZR, m, 2, 31); offReg = XS0; } }
			else { e.Logical(1, false, XS0, ZR, m, type, amt); offReg = XS0; }
			}
		else imm = w & 0xFFF;
		unsigned base = n;
		if (n == 15) { e.Const(XS1, iPc + 8); base = XS1; }		// ldr pc, [pc, rm, lsl #2] (a jump table)
		if (reg) e.AddSubReg(!u, false, XS1, base, offReg, 0, 0);
		else if (imm == 0 && !writeback) { e.Mem(l ? (b ? AA64_LDRB : AA64_LDR) : (b ? AA64_STRB : AA64_STR), t == 15 ? XS0 : t, base);
			if (t == 15) { if (!l || b) Bad("store of pc / byte load of pc"); ToDispatch(); } return; }	// [Rn]
		else if (u && !writeback && t != 15 && (b || !(imm & 3)))
			{
			// [Rn, #+imm]: the AArch64 scaled offset. Rn + imm passes 4 GB only for Rn in the top 4 KB (never user memory)
			e.MemOff(l ? (b ? AA64_LDRB : AA64_LDR) : (b ? AA64_STRB : AA64_STR), t, base, b ? imm : imm / 4);
			return;
			}
		else e.AddSubImm(!u, false, XS1, base, imm);			// w17 = Rn +/- offset
		if (!p) { e.Logical(1, false, XS0, ZR, n, 0, 0); }		// post-indexed: the access is at Rn (w16)
		}
	const unsigned at = (n != 15 && !p) ? XS0 : XS1;
	if (t == 15)
		{
		if (!l || b) Bad("store of pc / byte load of pc");
		e.Mem(AA64_LDR, XS0, at);					// w16 = [addr]
		if (writeback) e.Logical(1, false, n, ZR, XS1, 0, 0);
		ToDispatch();
		return;
		}
	e.Mem(l ? (b ? AA64_LDRB : AA64_LDR) : (b ? AA64_STRB : AA64_STR), t, at);
	if (writeback && !(l && t == n)) e.Logical(1, false, n, ZR, XS1, 0, 0);	// Rn = w17
	}

// LDRH/STRH/LDRSB/LDRSH
void Translator::LoadStoreExtra(uint32_t w)
	{
	const bool p = (w >> 24) & 1, u = (w >> 23) & 1, i = (w >> 22) & 1, wb = (w >> 21) & 1, l = (w >> 20) & 1;
	const unsigned n = (w >> 16) & 0xF, t = R((w >> 12) & 0xF), sh = (w >> 5) & 3;
	uint32_t kind;
	bool dual = false;
	if (l) kind = sh == 1 ? AA64_LDRH : sh == 2 ? AA64_LDRSB : AA64_LDRSH;
	else if (sh == 1) kind = AA64_STRH;
	else
		{
		// LDRD (sh 2) / STRD (sh 3): Rt, Rt+1 -> ldp / stp
		if (t & 1 || t == 14) Bad("LDRD/STRD with an odd or lr pair");
		dual = true; kind = sh == 2 ? 0x29400000u : 0x29000000u;
		kind |= (t + 1) << 10;
		if (sh == 2 && (n == t || n == t + 1) && (!p || wb)) Bad("LDRD writing back its own base");
		}
	if (!p && wb) Bad("unprivileged halfword access");
	const bool writeback = !p || wb;
	if (n == 15)
		{
		if (writeback || !i) Bad("pc-relative halfword with writeback or register offset");
		const uint32_t off = ((w >> 4) & 0xF0) | (w & 0xF);
		e.Const(XS1, iPc + 8 + (u ? off : -off));
		e.Mem(kind, t, XS1);
		return;
		}
	(void)dual;
	if (i && p && !wb && !(((w >> 4) & 0xF0) | (w & 0xF))) { e.Mem(kind, t, n); return; }	// [Rn]
	if (i && p && !wb && u && !dual)						// [Rn, #+imm]: scaled (halfwords by 2)
		{
		const uint32_t off = ((w >> 4) & 0xF0) | (w & 0xF);
		const bool half = kind != AA64_LDRSB;
		if (!half || !(off & 1)) { e.MemOff(kind, t, n, half ? off / 2 : off); return; }
		}
	if (i) e.AddSubImm(!u, false, XS1, n, ((w >> 4) & 0xF0) | (w & 0xF));
	else e.AddSubReg(!u, false, XS1, n, R(w & 0xF), 0, 0);
	if (!p) e.Logical(1, false, XS0, ZR, n, 0, 0);
	e.Mem(kind, t, p ? XS1 : XS0);
	if (writeback && !(l && t == n)) e.Logical(1, false, n, ZR, XS1, 0, 0);
	}

// LDM/STM: the lowest address in w17, the registers in ascending order at +4 each
void Translator::BlockTransfer(uint32_t w)
	{
	const bool p = (w >> 24) & 1, u = (w >> 23) & 1, s = (w >> 22) & 1, wb = (w >> 21) & 1, l = (w >> 20) & 1;
	const unsigned n = R((w >> 16) & 0xF), list = w & 0xFFFF;
	if (s) Bad("LDM/STM with the S bit");
	if (!list) Bad("empty register list");
	unsigned cnt = 0;
	for (unsigned r = 0; r < 16; r++) cnt += (list >> r) & 1;
	if (!l && (list & 0x8000)) e.Const(XS0, iPc + 8);		// STM of pc stores pc + 8 (ARMv5 and later)
	// start = IA: Rn, IB: Rn + 4, DA: Rn - 4n + 4, DB: Rn - 4n
	int32_t start = u ? (p ? 4 : 0) : (p ? -(int32_t)(4 * cnt) : -(int32_t)(4 * cnt) + 4);
	if (start >= 0) e.AddSubImm(false, false, XS1, n, (uint32_t)start);
	else e.AddSubImm(true, false, XS1, n, (uint32_t)-start);
	unsigned k = 0;
	for (unsigned r = 0; r < 16; r++)
		{
		if (!((list >> r) & 1)) continue;
		const unsigned reg = r == 15 ? XS0 : r;
		e.MemOff(l ? AA64_LDR : AA64_STR, reg, XS1, k);			// [x17, #4k]
		k++;
		}
	if (wb && !(l && ((list >> n) & 1)))
		{
		if (u) e.AddSubImm(false, false, n, n, 4 * cnt);
		else e.AddSubImm(true, false, n, n, 4 * cnt);
		}
	if (l && (list & 0x8000)) ToDispatch();
	}

void Translator::One(uint32_t w)
	{
	const unsigned cond = w >> 28;
	if (cond == 0xF)
		{
		if ((w & 0xFD70F000u) == 0xF550F000u) return;			// PLD: a hint, nothing to do
		if ((w & 0xFE000000u) == 0xFA000000u)				// BLX #imm: a call into Thumb code
			{
			const uint32_t target = iPc + 8 + (uint32_t)((int32_t)(w << 8) >> 6) + ((w >> 23) & 2);
			e.Const(14, iPc + 4);
			e.Const(XS0, target | 1);
			BranchTo(iExit);
			return;
			}
		if (w == 0xF57FF01Fu) { e.Put(0xD503305Fu); return; }			// CLREX
		if ((w & 0xFFFFFFF0u) == 0xF57FF040u) { e.Put(0xD5033B9Fu); return; }	// DSB -> dsb ish
		if ((w & 0xFFFFFFF0u) == 0xF57FF050u) { e.Put(0xD5033BBFu); return; }	// DMB -> dmb ish
		if ((w & 0xFFFFFFF0u) == 0xF57FF060u) { e.Put(0xD5033FDFu); return; }	// ISB
		if ((w & 0xFD70F000u) == 0xF550F000u || (w & 0xFD70F010u) == 0xF650F000u) return;	// PLD / PLDW / PLI: hints
		Bad("unconditional instruction space");
		}
	// B / BL
	if (((w >> 25) & 7) == 5)
		{
		const int32_t off = (int32_t)(w << 8) >> 6;
		const uint32_t target = iPc + 8 + (uint32_t)off;
		const bool link = (w >> 24) & 1, inside = !iThumb && Inside(target);
		if (!link && inside)
			{
			if (cond != 14) CondFix(0x54000000u | cond, 0x54000000u | (cond ^ 1), target);
			else { iFix.push_back({(uint32_t)e.Here(), target, false}); e.Put(0x14000000u); }
			return;
			}
		// BL (lr = the guest return address), or a branch out of the section (to the host, w16 = the target)
		size_t skip = 0;
		if (cond != 14) { skip = e.Here(); e.Put(0x54000000u | (cond ^ 1)); }
		if (link) e.Const(14, iPc + 4);
		if (inside) { iFix.push_back({(uint32_t)e.Here(), target, false}); e.Put(0x14000000u); }
		else { e.Const(XS0, target); BranchTo(iExit); }
		if (cond != 14) e.c[skip] |= ((uint32_t)(e.Here() - skip) & 0x7FFFF) << 5;
		return;
		}
	size_t skip = 0;
	if (cond != 14) { skip = e.Here(); e.Put(0x54000000u | (cond ^ 1)); }	// b.<not cond> past it
	if ((w & 0x0FFFFFF0u) == 0x012FFF10u) IndirectTo(w & 0xF);		// BX Rm
	else if ((w & 0x0FFFFFF0u) == 0x012FFF30u)				// BLX Rm
		{
		e.Logical(1, false, XS0, ZR, R(w & 0xF), 0, 0);
		e.Const(14, iPc + 4);
		ToDispatch();
		}
	else if ((w & 0x0FC000F0u) == 0x00000090u)				// MUL / MLA
		{
		const unsigned d = R((w >> 16) & 0xF), a = R((w >> 12) & 0xF), sreg = R((w >> 8) & 0xF), m = R(w & 0xF);
		const bool acc = (w >> 21) & 1, s = (w >> 20) & 1;
		if (s) e.MrsNzcv(XS1);
		e.Madd(d, m, sreg, acc ? a : ZR);
		if (s) FixLogicalFlags(d);
		}
	else if ((w & 0x0FF000F0u) == 0x00600090u)				// MLS: rd = ra - rn * rm
		{
		const unsigned d = R((w >> 16) & 0xF), a = R((w >> 12) & 0xF), sreg = R((w >> 8) & 0xF), m = R(w & 0xF);
		e.Put(0x1B008000u | (sreg << 16) | (a << 10) | (m << 5) | d);		// msub wd, wm, ws, wa
		}
	else if ((w & 0x0FF000F0u) == 0x00400090u)				// UMAAL: hi:lo = rn * rm + lo + hi
		{
		const unsigned hi = R((w >> 16) & 0xF), lo = R((w >> 12) & 0xF), sreg = R((w >> 8) & 0xF), m = R(w & 0xF);
		e.Put(0x9BA00000u | (sreg << 16) | (ZR << 10) | (m << 5) | XS0);	// umull x16, wm, ws
		e.Put(0x8B204000u | (lo << 16) | (XS0 << 5) | XS0);			// add x16, x16, wlo, uxtw
		e.Put(0x8B204000u | (hi << 16) | (XS0 << 5) | XS0);			// add x16, x16, whi, uxtw
		e.Logical(1, false, lo, ZR, XS0, 0, 0);					// lo = w16
		e.Put(0xD3400000u | (32u << 16) | (63u << 10) | (XS0 << 5) | hi);	// lsr xhi, x16, #32
		}
	else if ((w & 0x0F8000F0u) == 0x00800090u)				// UMULL / UMLAL / SMULL / SMLAL
		{
		const unsigned hi = R((w >> 16) & 0xF), lo = R((w >> 12) & 0xF), sreg = R((w >> 8) & 0xF), m = R(w & 0xF);
		const bool sgn = (w >> 22) & 1, acc = (w >> 21) & 1;
		if ((w >> 20) & 1) Bad("long multiply with S");
		e.Put((sgn ? 0x9B200000u : 0x9BA00000u) | (sreg << 16) | (ZR << 10) | (m << 5) | XS0);	// [su]mull x16, wm, ws
		if (acc)
			{
			e.Logical(1, false, XS2, ZR, lo, 0, 0);					// w15 = lo (upper cleared)
			e.Put(0xB3400000u | (32u << 16) | (31u << 10) | (hi << 5) | XS2);	// bfi x15, xhi, #32, #32
			e.Put(0x8B000000u | (XS2 << 16) | (XS0 << 5) | XS0);			// add x16, x16, x15
			}
		e.Logical(1, false, lo, ZR, XS0, 0, 0);					// lo = w16
		e.Put(0xD3400000u | (32u << 16) | (63u << 10) | (XS0 << 5) | hi);	// lsr xhi, x16, #32
		}
	else if ((w & 0x0FFF0FF0u) == 0x016F0F10u)				// CLZ
		e.Put(0x5AC01000u | (R(w & 0xF) << 5) | R((w >> 12) & 0xF));
	else if ((w & 0x0FBF0FFFu) == 0x010F0000u)				// MRS rd, cpsr (NZCV + user mode)
		{
		if (w & (1u << 22)) Bad("MRS of SPSR");
		e.MrsNzcv(XS0);
		e.Put(0x32000000u | (28u << 16) | (0u << 10) | (XS0 << 5) | R((w >> 12) & 0xF));	// orr wd, w16, #0x10
		}
	else if ((w & 0x0FFFFFF0u) == 0x0128F000u)				// MSR cpsr_f, rm
		{
		e.Put(0x12040C00u | (R(w & 0xF) << 5) | XS0);				// and w16, wm, #0xF0000000
		e.MsrNzcv(XS0);
		}
	else if ((w & 0x0E000090u) == 0x00000090u && ((w >> 5) & 3)) LoadStoreExtra(w);
	else if ((w & 0x0FFFFF00u) == 0x0320F000u) {}					// NOP / YIELD / WFE / WFI / SEV hints: nothing
	else if ((w & 0x0FB00000u) == 0x03000000u)				// MOVW / MOVT
		{
		const unsigned d = R((w >> 12) & 0xF); const uint32_t imm = ((w >> 4) & 0xF000) | (w & 0xFFF);
		if (w & (1u << 22)) e.Put(0x72A00000u | (imm << 5) | d);		// movk wd, #imm, lsl 16
		else e.Put(0x52800000u | (imm << 5) | d);				// movz wd, #imm
		}
	else if ((w & 0x0FA00030u) == 0x06A00010u)				// SSAT / USAT rd, #sat, rn {, lsl #imm | asr #imm}
		{
		// the operand (LSL #0-31, or ASR #1-32: #32 = #31 for a saturation), then a clamp with signed compares; the
		// guest NZCV is kept in x15 around them (SSAT/USAT set only Q, which nothing translated reads)
		const unsigned d = R((w >> 12) & 0xF), n = w & 0xF, sat = (w >> 16) & 0x1F, imm = (w >> 7) & 0x1F;
		const bool asr = (w >> 6) & 1, u = (w >> 22) & 1;
		if (n == 15) Bad("SSAT/USAT of pc");
		e.MrsNzcv(XS2);
		if (asr) e.Put(0x13007C00u | ((imm ? imm : 31) << 16) | (R(n) << 5) | XS0);		// asr w16, wn, #imm
		else e.Put(0x53000000u | (((32 - imm) & 31) << 16) | ((31 - imm) << 10) | (R(n) << 5) | XS0);	// lsl w16, wn, #imm
		const uint32_t hi = u ? (sat == 31 ? 0x7FFFFFFFu : (1u << sat) - 1) : (1u << sat) - 1;
		e.Const(XS1, hi);
		e.Put(0x6B000000u | (XS1 << 16) | (XS0 << 5) | 31);				// cmp w16, w17
		e.Put(0x1A800000u | (XS0 << 16) | (12u << 12) | (XS1 << 5) | XS0);	// csel w16, w17, w16, gt
		if (u)
			{
			e.Put(0x7100001Fu | (XS0 << 5));						// cmp w16, #0
			e.Put(0x1A800000u | (XS0 << 16) | (11u << 12) | (ZR << 5) | d);	// csel wd, wzr, w16, lt
			}
		else
			{
			e.Const(XS1, ~((1u << sat) - 1));							// -2^sat
			e.Put(0x6B000000u | (XS1 << 16) | (XS0 << 5) | 31);			// cmp w16, w17
			e.Put(0x1A800000u | (XS0 << 16) | (11u << 12) | (XS1 << 5) | d);	// csel wd, w17, w16, lt
			}
		e.MsrNzcv(XS2);
		}
	else if ((w & 0x0F8003F0u) == 0x06800070u)				// SXT[AB]B/H, UXT[AB]B/H (rotated; Rn != pc = add)
		{
		const unsigned op = (w >> 20) & 7, n = (w >> 16) & 0xF, m = R(w & 0xF), rot = ((w >> 10) & 3) * 8;
		const unsigned d = n == 15 ? R((w >> 12) & 0xF) : XS0, dd = R((w >> 12) & 0xF);
		unsigned src = m; bool pair = false;
		if (rot) { e.Put(0x13800000u | (m << 16) | (rot << 10) | (m << 5) | XS0); src = XS0; }	// ror w16, wm, #rot
		switch (op)
			{
		case 2: e.Put(0x13001C00u | (src << 5) | d); break;			// sxtb
		case 3: e.Put(0x13003C00u | (src << 5) | d); break;			// sxth
		case 6: e.Put(0x53001C00u | (src << 5) | d); break;			// uxtb
		case 7: e.Put(0x53003C00u | (src << 5) | d); break;			// uxth
		case 0: case 4:												// SXTB16 / UXTB16: bytes 0 and 2 -> two halfwords
			{
			// w17 = the low half (bits 31:16 zero), w16 = the high half (bits 15:0 zero); src may be w16
			if (op == 4)
				{
				e.Put(0x12001C00u | (src << 5) | XS1);					// and w17, wsrc, #0xff
				e.Put(0x12101C00u | (src << 5) | XS0);					// and w16, wsrc, #0x00ff0000
				}
			else
				{
				e.Put(0x13001C00u | (src << 5) | XS1);					// sxtb w17, wsrc
				e.Put(0x12003C00u | (XS1 << 5) | XS1);					// and w17, w17, #0xffff
				e.Put(0x13005C00u | (16u << 16) | (src << 5) | XS0);		// sbfx w16, wsrc, #16, #8
				e.Put(0x53003C00u | (16u << 16) | (XS0 << 5) | XS0);		// lsl w16, w16, #16
				}
			if (n != 15)												// SXTAB16 / UXTAB16: halfword adds, no carry between them
				{
				e.AddSubReg(false, false, XS1, n, XS1, 0, 0);				// w17 = Rn + low (bits 15:0 right)
				e.Put(0x12103C00u | (n << 5) | XS2);						// and w15, wn, #0xffff0000
				e.AddSubReg(false, false, XS0, XS2, XS0, 0, 0);			// w16 = Rn.hi + high (bits 15:0 zero)
				e.Put(0x33003C00u | (XS1 << 5) | XS0);					// bfxil w16, w17, #0, #16
				e.Logical(1, false, dd, ZR, XS0, 0, 0);					// mov wd, w16
				}
			else
				e.Logical(1, false, dd, XS0, XS1, 0, 0);					// orr wd, w16, w17
			pair = true;
			break;
			}
		default: Bad("extend (reserved op)");
			}
		if (n != 15 && !pair) e.AddSubReg(false, false, dd, n, XS0, 0, 0);		// the A forms: + Rn
		}
	else if ((w & 0x0FF00030u) == 0x06800010u)				// PKHBT rd, rn, rm, lsl #imm / PKHTB rd, rn, rm, asr #imm
		{
		const unsigned d = R((w >> 12) & 0xF), n = R((w >> 16) & 0xF), m = R(w & 0xF), imm = (w >> 7) & 0x1F;
		if (!((w >> 6) & 1))
			{
			if (imm) e.Put(0x53000000u | (((32 - imm) & 31) << 16) | ((31 - imm) << 10) | (m << 5) | XS0);	// lsl w16, wm, #imm
			else e.Logical(1, false, XS0, ZR, m, 0, 0);					// mov w16, wm
			e.Put(0x33003C00u | (n << 5) | XS0);							// bfxil w16, wn, #0, #16
			}
		else
			{
			e.Put(0x13007C00u | ((imm ? imm : 31) << 16) | (m << 5) | XS1);	// asr w17, wm, #imm (#0 = #32: the same low half as #31)
			e.Put(0x12103C00u | (n << 5) | XS0);							// and w16, wn, #0xffff0000
			e.Put(0x33003C00u | (XS1 << 5) | XS0);							// bfxil w16, w17, #0, #16
			}
		e.Logical(1, false, d, ZR, XS0, 0, 0);								// mov wd, w16
		}
	else if ((w & 0x0FF00010u) == 0x07500010u && ((w >> 6) & 3) != 1 && ((w >> 6) & 3) != 2)	// SMMUL / SMMLA / SMMLS {R}
		{
		// the top word of a signed 32x32 product: SMMLA adds it to Ra:0, SMMLS subtracts it from Ra:0, R rounds (+2^31)
		const unsigned d = R((w >> 16) & 0xF), a = (w >> 12) & 0xF, m = R((w >> 8) & 0xF), n = R(w & 0xF);
		const bool sub = ((w >> 6) & 3) == 3, round = (w >> 5) & 1;
		if (sub && a == 15) Bad("SMMLS with Ra = pc");
		e.Put(0x9B207C00u | (m << 16) | (n << 5) | XS0);				// smull x16, wn, wm
		if (a != 15)
			{
			e.Put(0xD3607C00u | (R(a) << 5) | XS1);					// lsl x17, xa, #32
			e.Put((sub ? 0xCB000000u : 0x8B000000u) | (XS0 << 16) | (XS1 << 5) | XS0);	// add/sub x16, x17, x16
			}
		if (round)
			{
			e.Put(0x52B00000u | XS2);								// mov w15, #0x80000000
			e.Put(0x8B000000u | (XS2 << 16) | (XS0 << 5) | XS0);		// add x16, x16, x15
			}
		e.Put(0xD360FC00u | (XS0 << 5) | d);							// lsr xd, x16, #32
		}
	else if ((w & 0x0FA00070u) == 0x07A00050u)				// SBFX / UBFX
		{
		const unsigned d = R((w >> 12) & 0xF), n = R(w & 0xF), lsb = (w >> 7) & 0x1F, wm1 = (w >> 16) & 0x1F;
		const unsigned msb = lsb + wm1; if (msb > 31) Bad("bit field past bit 31");
		e.Put(((w >> 22) & 1 ? 0x53000000u : 0x13000000u) | (lsb << 16) | (msb << 10) | (n << 5) | d);	// ubfm/sbfm wd, wn, #lsb, #msb
		}
	else if ((w & 0x0FE00070u) == 0x07C00010u)				// BFI / BFC
		{
		const unsigned d = R((w >> 12) & 0xF), n = w & 0xF, lsb = (w >> 7) & 0x1F, msb = (w >> 16) & 0x1F;
		if (msb < lsb) Bad("BFI with msb < lsb");
		const unsigned width = msb - lsb + 1;
		e.Put(0x33000000u | (((32 - lsb) & 31) << 16) | ((width - 1) << 10) | ((n == 15 ? ZR : n) << 5) | d);	// bfi wd, wn|wzr
		}
	else if ((w & 0x0F800F10u) == 0x06000F10u && ((w >> 20) & 3) && ((w >> 5) & 7) != 5 && ((w >> 5) & 7) != 6)
		ParallelAddSub(w);
	else if ((w & 0x0FF00FF0u) == 0x06800FB0u)
		Sel(w);
	else if ((w & 0x0FFF0FF0u) == 0x06BF0F30u) e.Put(0x5AC00800u | (R(w & 0xF) << 5) | R((w >> 12) & 0xF));	// REV
	else if ((w & 0x0FFF0FF0u) == 0x06BF0FB0u) e.Put(0x5AC00400u | (R(w & 0xF) << 5) | R((w >> 12) & 0xF));	// REV16
	else if ((w & 0x0FFF0FF0u) == 0x06FF0F30u) e.Put(0x5AC00000u | (R(w & 0xF) << 5) | R((w >> 12) & 0xF));	// RBIT
	else if ((w & 0x0F900090u) == 0x01000080u)				// the ARMv5TE halfword multiplies (Q is not modelled)
		{
		const unsigned op = (w >> 21) & 3, hi = R((w >> 16) & 0xF), lo = R((w >> 12) & 0xF), s = R((w >> 8) & 0xF), m = R(w & 0xF);
		const bool x = w & 0x20, y = w & 0x40;
		// w16 = Rm's half (x), w17 = Rs's half (y), sign-extended: sxth or asr #16
		auto half = [&](unsigned dst, unsigned src, bool top) { e.Put((top ? 0x13107C00u : 0x13003C00u) | (src << 5) | dst); };
		if (op == 1)							// SMLAWy / SMULWy: (Rm * Rs.y) >> 16 (+ Rn)
			{
			half(XS1, s, y);
			e.Put(0x9B207C00u | (XS1 << 16) | (m << 5) | XS0);		// smull x16, wm, w17
			e.Put(0x9350FC00u | (XS0 << 5) | XS0);				// asr x16, x16, #16
			e.Put(0x0B000000u | ((x ? ZR : lo) << 16) | (XS0 << 5) | hi);	// add wd, w16, wn|wzr (x set = SMULW)
			}
		else
			{
			half(XS0, m, x);
			half(XS1, s, y);
			if (op == 2)						// SMLALxy: RdHi:RdLo += the 64-bit product
				{
				e.Put(0x9B207C00u | (XS1 << 16) | (XS0 << 5) | XS0);	// smull x16, w16, w17
				e.Put(0x2A0003E0u | (lo << 16) | XS1);			// mov w17, wlo
				e.Put(0xAA008000u | (hi << 16) | (XS1 << 5) | XS1);	// orr x17, x17, xhi, lsl #32
				e.Put(0x8B000000u | (XS1 << 16) | (XS0 << 5) | XS0);	// add x16, x16, x17
				e.Put(0x2A0003E0u | (XS0 << 16) | lo);			// mov wlo, w16
				e.Put(0xD360FC00u | (XS0 << 5) | hi);			// lsr xhi, x16, #32
				}
			else								// SMLAxy (Rd = hi, Rn = lo) / SMULxy
				e.Put(0x1B000000u | (XS1 << 16) | ((op == 0 ? lo : ZR) << 10) | (XS0 << 5) | hi);	// madd wd, w16, w17, wn|wzr
			}
		}
	else if ((w & 0x0F8000F0u) == 0x01800090u && ((w >> 8) & 0xF) == 0xF)	// LDREX / STREX (B, H, D): the AArch64 exclusives
		{
		const unsigned op = (w >> 21) & 3, n = R((w >> 16) & 0xF), d = R((w >> 12) & 0xF), m = w & 0xF;
		static const uint32_t kLd[4] = { 0x885F7C00u, 0x887F0000u, 0x085F7C00u, 0x485F7C00u };	// ldxr / ldxp / ldxrb / ldxrh
		static const uint32_t kSt[4] = { 0x88007C00u, 0x88200000u, 0x08007C00u, 0x48007C00u };	// stxr / stxp / stxrb / stxrh
		e.Logical(1, false, XS1, ZR, n, 0, 0);					// w17 = Rn (the address, zero-extended)
		if (w & 0x00100000u)							// LDREX: Rt = bits 15-12 (D: Rt, Rt+1)
			e.Put(kLd[op] | (op == 1 ? (R(d + 1) << 10) : 0) | (XS1 << 5) | d);
		else									// STREX Rd, Rt, [Rn]: Rd = the status
			e.Put(kSt[op] | (d << 16) | (op == 1 ? (R(m + 1) << 10) : 0) | (XS1 << 5) | R(m));
		}
	else if (((w >> 26) & 3) == 0) DataProc(w);
	else if (((w >> 26) & 3) == 1) LoadStore(w);
	else if (((w >> 25) & 7) == 4) BlockTransfer(w);
	else if (((w >> 24) & 0xF) == 0xF)					// SVC #imm24: the exec bridge (docs/design.md)
		{
		e.Const(XS0, w & 0xFFFFFFu);
		e.Put(0xD4000001u | (KSvcMarker << 5));				// svc #KSvcMarker
		}
	else
		{
		const unsigned cp = (w >> 8) & 0xF;
		const unsigned rd = (w >> 12) & 0xF, opc2 = (w >> 5) & 7;
		// the thread ID registers (c13, c0, opc1 0, CRm 0): TPIDRURW = TPIDR_EL0[31:0], TPIDRURO = TPIDRRO_EL0 -- the
		// same registers an AArch32 thread sees, so a translated and a native thread share one value
		const bool tid = cp == 15 && (w & 0x0FEF0F1Fu) == 0x0E0D0F10u && rd != 15 && (opc2 == 2 || opc2 == 3);
		if (tid && (w & 0x00100000u))						// MRC: mrs xd, tpidr(ro)_el0; mov wd, wd
			{
			e.Put((opc2 == 2 ? 0xD53BD040u : 0xD53BD060u) | rd);
			e.Put(0x2A0003E0u | (rd << 16) | rd);
			}
		else if (tid && opc2 == 2)						// MCR TPIDRURW: mov w16, wd; msr tpidr_el0, x16
			{
			e.Put(0x2A0003E0u | (rd << 16) | XS0);
			e.Put(0xD51BD040u | XS0);
			}
		else if (cp == 15 && (w & 0x0FFF0FFFu) == 0x0E070FBAu) e.Put(0xD5033BBFu);	// the ARMv6 cp15 barriers: DMB
		else if (cp == 15 && (w & 0x0FFF0FFFu) == 0x0E070F9Au) e.Put(0xD5033B9Fu);	// DSB
		else if (cp == 15 && (w & 0x0FFF0FFFu) == 0x0E070F95u) e.Put(0xD5033FDFu);	// ISB (the prefetch flush)
		else if (cp == 15) Bad((w & 0x0F100010u) == 0x0E100010u ? "cp15 read (MRC p15)" : "cp15 other");
		else if (cp == 10 || cp == 11) Vfp(w);
		else
		Bad("coprocessor (other)");
		}
	if (cond != 14)
		{
		const int32_t rel = (int32_t)(e.Here() - skip);
		e.c[skip] |= ((uint32_t)rel & 0x7FFFF) << 5;
		}
	}

// The section's stubs, at its start. Dispatch: w16 = a guest address; inside the section and word-aligned -> the
// host code of that word (the table after the code holds each word's host offset); else the exit. Neither touches
// the guest's NZCV (no compares: the range check is the sign of a 64-bit subtraction). Exit: back to the host
// (x30 = the host's return address, which guest code never touches), w16 = the guest address.
void Translator::Stubs()
	{
	iDispatch = e.Here();
	const uint32_t base = iBase + (iThumb ? 1 : 0);				// a Thumb address has bit 0 set
	e.Const(XS1, base);
	e.AddSubReg(true, false, XS0, XS0, XS1, 0, 0);				// w16 -= base
	e.Const(XS1, iUnit * (uint32_t)iN);
	e.Put(0xCB000000u | (XS1 << 16) | (XS0 << 5) | XS1);			// sub x17, x16, x17 (< 0 = inside)
	const size_t t1 = e.Here(); e.Put(0x36000000u | (1u << 31) | (31u << 19) | XS1);		// tbz x17, #63, out
	const size_t t2 = e.Here(); e.Put(0x37000000u | (0u << 19) | XS0);			// tbnz w16, #0, out
	size_t t3 = 0;
	if (iThumb)
		e.AddSubReg(false, false, XS0, XS0, XS0, 0, 0);				// w16 += w16: halfword index * 4
	else
		{ t3 = e.Here(); e.Put(0x37000000u | (1u << 19) | XS0); }			// tbnz w16, #1, out
	// the table's offset from the section start (patched; x15 = guest r15 is never live): adr reaches only 1 MB
	iTableAdr = e.Here(); e.Put(0x52800000u | XS2); e.Put(0x72A00000u | XS2);	// movz / movk w15, #table offset
	e.Put(0x10000000u | (((uint32_t)(-(int32_t)e.Here() * 4) >> 2 & 0x7FFFF) << 5) | (((uint32_t)(-(int32_t)e.Here() * 4)) & 3) << 29 | XS1);	// adr x17, start
	e.Put(0x8B000000u | (XS2 << 16) | (XS1 << 5) | XS1);			// add x17, x17, x15
	e.Put(0xB8604800u | (XS0 << 16) | (XS1 << 5) | XS0);			// ldr w16, [x17, w16, uxtw]
	e.Put(0xCB000000u | (XS2 << 16) | (XS1 << 5) | XS1);			// sub x17, x17, x15 (= start)
	e.Put(0x8B000000u | (XS0 << 16) | (XS1 << 5) | XS0);			// add x16, x17, x16
	e.Br(XS0);
	const size_t out = e.Here();
	const size_t ts[3] = {t1, t2, t3};
	for (size_t t : ts) if (t) e.c[t] |= ((uint32_t)(out - t) & 0x3FFF) << 5;
	e.Const(XS1, base);
	e.AddSubReg(false, false, XS0, XS0, XS1, 0, 0);				// w16 += base
	iExit = e.Here();
	e.Put(0xD65F03C0u);							// ret
	}

unsigned Translator::VReadS(unsigned s, unsigned tmp)
	{
	if (!(s & 1)) return s >> 1;
	e.Put(0x6E000400u | ((0u << 3 | 4u) << 16) | ((1u << 2) << 11) | ((s >> 1) << 5) | tmp);	// ins vtmp.s[0], vn.s[1]
	return tmp;
	}

void Translator::VWriteS(unsigned s, unsigned from)
	{
	e.Put(0x6E000400u | ((((s & 1) << 3) | 4u) << 16) | (0u << 11) | (from << 5) | (s >> 1));	// ins vn.s[lane], vfrom.s[0]
	}

void Translator::VAddr(uint32_t w, unsigned n, bool u, uint32_t off)
	{
	(void)w;
	if (n == 15) { e.Const(XS1, ((iPc + 8) & ~3u) + (u ? off : -off)); return; }
	if (off >= 4096) Bad("VFP offset");
	e.AddSubImm(!u, false, XS1, n, off);
	}

// the ARMv6 parallel add / subtract (SADD16 ... UHSUB8) through the NEON unit on v28-v31 (guest VFP lives in v0-v15):
// op1 = the kind (S modular, Q / UQ saturating, SH / UH halving), op2 = ADD16 ASX SAX SUB16 ADD8 SUB8. The modular
// kind also sets GE (v31.s[1], a byte mask): per lane, signed = the full result >= 0, unsigned add = the carry out,
// unsigned subtract = no borrow -- each the sign of the halving form, which is exact at full precision.
void Translator::ParallelAddSub(uint32_t w)
	{
	const unsigned op1 = (w >> 20) & 7, op2 = (w >> 5) & 7;
	const unsigned n = R((w >> 16) & 0xF), d = R((w >> 12) & 0xF), m = R(w & 0xF);
	const bool u = op1 & 4, bytes = op2 >= 4;
	const unsigned kind = op1 & 3;					// 1 modular, 2 saturating, 3 halving
	const unsigned V28 = 28, V29 = 29, V30 = 30, V31 = 27;	// v31 itself holds the flags
	// three-same (64-bit): add / sub (modular), sqadd / uqadd / sqsub / uqsub, shadd / uhadd / shsub / uhsub
	auto op = [&](bool sub, unsigned rd, unsigned rn, unsigned rm)
		{
		unsigned opc, uu = u;
		if (kind == 1) { opc = 0x10; uu = sub; }
		else if (kind == 2) opc = sub ? 0x05 : 0x01;
		else opc = sub ? 0x04 : 0x00;
		e.Put(0x0E200400u | (uu << 29) | ((bytes ? 0u : 1u) << 22) | (rm << 16) | (opc << 11) | (rn << 5) | rd);
		};
	e.Put(0x1E270000u | (n << 5) | V30);				// fmov s30, wn
	e.Put(0x1E270000u | (m << 5) | V31);				// fmov s31, wm
	if (op2 == 1 || op2 == 2)						// ASX / SAX: Rm's halves exchanged; one lane adds, one subtracts
		{
		e.Put(0x2E600800u | (V31 << 5) | V31);			// rev32 v31.4h, v31.4h
		op(false, V28, V30, V31);
		op(true, V29, V30, V31);
		// ASX: hi = add, lo = sub; SAX: hi = sub, lo = add -> v28 takes lane 0 from the other
		const unsigned lo = op2 == 1 ? V29 : V28, hi = op2 == 1 ? V28 : V29;
		e.Put(0x6E000400u | (2u << 16) | (0u << 11) | (lo << 5) | hi);	// ins vhi.h[0], vlo.h[0]
		e.Put(0x1E260000u | (hi << 5) | d);				// fmov wd, s(hi)
		if (kind == 1)
			{
			Ge(false, V28, V30, V31, u, bytes);
			Ge(true, V29, V30, V31, u, bytes);
			e.Put(0x6E000400u | (2u << 16) | (0u << 11) | (lo << 5) | hi);	// ins vhi.h[0], vlo.h[0]
			GeStore(hi);
			}
		return;
		}
	const bool sub = op2 == 3 || op2 == 7;
	op(sub, V28, V30, V31);
	e.Put(0x1E260000u | (V28 << 5) | d);				// fmov wd, s28
	if (kind == 1)
		{
		Ge(sub, V28, V30, V31, u, bytes);
		GeStore(V28);
		}
	}

// GE of one modular parallel op into vrd (a byte mask per lane): the halving form, then its sign
void Translator::Ge(bool sub, unsigned rd, unsigned rn, unsigned rm, bool u, bool bytes)
	{
	const unsigned sz = bytes ? 0u : 1u;
	e.Put(0x0E200400u | ((unsigned)u << 29) | (sz << 22) | (rm << 16) | ((sub ? 0x04u : 0x00u) << 11) | (rn << 5) | rd);	// [su]h(add|sub)
	if (u && !sub)
		e.Put(0x0E20A800u | (sz << 22) | (rd << 5) | rd);			// cmlt vrd, vrd, #0 (the carry)
	else
		e.Put(0x2E208800u | (sz << 22) | (rd << 5) | rd);			// cmge vrd, vrd, #0
	}

void Translator::GeStore(unsigned from)
	{
	e.Put(0x6E000400u | ((1u << 3 | 4u) << 16) | (0u << 11) | (from << 5) | 31);	// ins v31.s[1], vfrom.s[0]
	}

// SEL rd, rn, rm: each byte from rn where its GE bit is set, else from rm
void Translator::Sel(uint32_t w)
	{
	const unsigned n = R((w >> 16) & 0xF), d = R((w >> 12) & 0xF), m = R(w & 0xF);
	e.Put(0x1E270000u | (n << 5) | 30);					// fmov s30, wn
	e.Put(0x1E270000u | (m << 5) | 27);					// fmov s27, wm
	e.Put(0x6E000400u | (4u << 16) | ((1u << 2) << 11) | (31u << 5) | 28);	// ins v28.s[0], v31.s[1]
	e.Put(0x2E601C00u | (27u << 16) | (30u << 5) | 28);			// bsl v28.8b, v30.8b, v27.8b
	e.Put(0x1E260000u | (28u << 5) | d);					// fmov wd, s28
	}

void Translator::Vfp(uint32_t w)
	{
	const bool dbl = (w >> 8) & 1;
	const unsigned Vd = (w >> 12) & 0xF, D = (w >> 22) & 1, Vn = (w >> 16) & 0xF, N = (w >> 7) & 1, Vm = w & 0xF, M = (w >> 5) & 1;
	const unsigned sd = Vd << 1 | D, sn = Vn << 1 | N, sm = Vm << 1 | M;		// single numbers
	const unsigned dd = D << 4 | Vd, dn = N << 4 | Vn, dm = M << 4 | Vm;		// double numbers
	const uint32_t T = dbl ? 0x400000u : 0;					// the AArch64 type bit (double)
	const unsigned V30 = 30, V31 = 31;
	// ---- register transfers
	if ((w & 0x0FE00F7Fu) == 0x0E000A10u)						// VMOV core <-> single
		{
		const unsigned rt = R((w >> 12) & 0xF);
		if ((w >> 20) & 1) { const unsigned h = VReadS(sn, V30); e.Put(0x1E260000u | (h << 5) | rt); }	// fmov wt, s
		else { e.Put(0x1E270000u | (rt << 5) | V30); VWriteS(sn, V30); }
		return;
		}
	if ((w & 0x0FE00FD0u) == 0x0C400A10u)						// VMOV two core <-> two singles (Sm, Sm+1)
		{
		const unsigned rt = R((w >> 12) & 0xF), rt2 = R((w >> 16) & 0xF);
		if (sm == 31) Bad("VMOV s31, s32");
		if ((w >> 20) & 1)
			{
			e.Put(0x1E260000u | (VReadS(sm, V30) << 5) | rt);			// fmov wt, sm
			e.Put(0x1E260000u | (VReadS(sm + 1, 29) << 5) | rt2);		// fmov wt2, sm+1 (v29: v31 holds flags)
			}
		else
			{
			e.Put(0x1E270000u | (rt << 5) | V30); VWriteS(sm, V30);		// fmov s30, wt; sm = s30
			e.Put(0x1E270000u | (rt2 << 5) | V30); VWriteS(sm + 1, V30);
			}
		return;
		}
	if ((w & 0x0FE00FD0u) == 0x0C400B10u)						// VMOV two core <-> double
		{
		const unsigned rt = R((w >> 12) & 0xF), rt2 = R((w >> 16) & 0xF);
		if (dm > 15) Bad("VFP d16-d31");
		if ((w >> 20) & 1)
			{
			e.Put(0x9E660000u | (dm << 5) | XS0);					// fmov x16, dm
			e.Logical(1, false, rt, ZR, XS0, 0, 0);				// rt = low
			e.Put(0xD3400000u | (32u << 16) | (63u << 10) | (XS0 << 5) | rt2);	// rt2 = high
			}
		else
			{
			e.Logical(1, false, XS0, ZR, rt, 0, 0);
			e.Put(0xB3400000u | (32u << 16) | (31u << 10) | (rt2 << 5) | XS0);	// bfi x16, xrt2, #32, #32
			e.Put(0x9E670000u | (XS0 << 5) | dm);					// fmov dm, x16
			}
		return;
		}
	if ((w & 0x0FFFFFFFu) == 0x0EF1FA10u)						// VMRS APSR_nzcv, FPSCR (Rt = 15)
		{
		e.Put(0x0E003C00u | (4u << 16) | (V31 << 5) | XS0);			// umov w16, v31.s[0]
		e.MsrNzcv(XS0);
		return;
		}
	if ((w & 0x0FFF0F1Fu) == 0x0EF10A10u)						// VMRS rt, FPSCR: the flags only
		{
		e.Put(0x0E003C00u | (4u << 16) | (V31 << 5) | R((w >> 12) & 0xF));
		return;
		}
	if ((w & 0x0FFF0F1Fu) == 0x0EE10A10u) return;				// VMSR FPSCR: rounding mode/traps not modelled
	// ---- loads and stores
	if (((w >> 25) & 7) == 6)
		{
		const bool p = (w >> 24) & 1, u = (w >> 23) & 1, wb = (w >> 21) & 1, l = (w >> 20) & 1;
		const unsigned n = (w >> 16) & 0xF, imm8 = w & 0xFF;
		if (p && !wb)							// VLDR / VSTR
			{
			VAddr(w, n, u, imm8 * 4);
			if (dbl) { if (dd > 15) Bad("VFP d16-d31"); e.Mem(l ? 0xFD400000u : 0xFD000000u, dd, XS1); }
			else if (l) { e.Mem(0xBD400000u, V30, XS1); VWriteS(sd, V30); }
			else e.Mem(0xBD000000u, VReadS(sd, V30), XS1);
			return;
			}
		// VLDM / VSTM: IA (P=0 U=1), DB with writeback (P=1 U=0 W=1)
		if (n == 15) Bad("VLDM/VSTM on pc");
		if (p == u) Bad("VLDM/VSTM mode");
		const unsigned words = imm8, regs = dbl ? imm8 / 2 : imm8;
		if (u) e.AddSubImm(false, false, XS1, n, 0); else e.AddSubImm(true, false, XS1, n, 4 * words);
		for (unsigned k = 0; k < regs; k++)
			{
			if (dbl) { const unsigned r = dd + k; if (r > 15) Bad("VFP d16-d31"); e.MemOff(l ? 0xFD400000u : 0xFD000000u, r, XS1, k); }
			else
				{
				const unsigned s = sd + k;
				if (l) { e.MemOff(0xBD400000u, V30, XS1, k); VWriteS(s, V30); }
				else e.MemOff(0xBD000000u, VReadS(s, V30), XS1, k);
				}
			}
		if (wb) e.AddSubImm(!u, false, n, n, 4 * words);
		return;
		}
	if (((w >> 24) & 0xF) != 0xE || (w & 0x10)) Bad("VFP register transfer (other)");
	// ---- data processing
	const unsigned opc1 = ((w >> 21) & 4) | ((w >> 20) & 3), b6 = (w >> 6) & 1;
	auto D16 = [&](unsigned r) { if (r > 15) Bad("VFP d16-d31"); return r; };
	auto rd = [&](unsigned tmp) { return dbl ? D16(dd) : VReadS(sd, tmp); };
	auto rn = [&]() { return dbl ? D16(dn) : VReadS(sn, 28); };
	auto rm = [&]() { return dbl ? D16(dm) : VReadS(sm, 29); };
	const unsigned out = dbl ? dd : V30;					// where the result is computed					// where the result is computed
	auto done = [&]() { if (!dbl) VWriteS(sd, V30); };
	auto op3 = [&](uint32_t base, unsigned d, unsigned n, unsigned m) { e.Put(base | T | (m << 16) | (n << 5) | d); };
	auto op2 = [&](uint32_t base, unsigned d, unsigned n) { e.Put(base | T | (n << 5) | d); };
	if (opc1 != 7)
		{
		if (dbl) D16(dd);
		const unsigned n = rn(), m = rm();
		switch (opc1)
			{
		case 0: case 1:							// VMLA/VMLS, VNMLS/VNMLA: separate multiply and add (A32 rounds twice)
			{
			const unsigned acc = rd(27);
			op3(0x1E200800u, V30 == out ? 29 : 30, n, m);			// tmp = n * m (v29 for singles: the result goes through v30)
			const unsigned tmp = V30 == out ? 29 : 30;
			// A32 negates with FPNeg (a NaN's sign flips too) and then adds: VMLS = d + -tmp, VNMLS = -d + tmp,
			// VNMLA = -d + -tmp (not -(d + tmp): the signs of zeros and NaNs differ)
			if (b6) op2(0x1E214000u, tmp, tmp);					// VMLS / VNMLA: -tmp
			if (opc1 == 1) { op2(0x1E214000u, out, acc); op3(0x1E202800u, out, out, tmp); }
			else op3(0x1E202800u, out, acc, tmp);
			break;
			}
		case 2: op3(b6 ? 0x1E208800u : 0x1E200800u, out, n, m); break;	// VMUL / VNMUL
		case 3: op3(b6 ? 0x1E203800u : 0x1E202800u, out, n, m); break;	// VADD / VSUB
		case 4: if (b6) Bad("VFP data processing (opc1 4)"); op3(0x1E201800u, out, n, m); break;	// VDIV
		default: Bad("VFP data processing (VFMA, ...)");
			}
		done();
		return;
		}
	{
	const unsigned o2 = (w >> 16) & 0xF;
	const bool singleDest = !b6 ? false : ((o2 == 7 && dbl) || o2 == 12 || o2 == 13);
	if (dbl && !singleDest) D16(dd);
	}
	if (!b6)								// VMOV immediate: AArch64 FMOV takes the same 8-bit form
		{
		const uint32_t imm8 = ((w >> 12) & 0xF0) | (w & 0xF);
		e.Put(0x1E201000u | T | (imm8 << 13) | out);
		done();
		return;
		}
	const unsigned opc2 = (w >> 16) & 0xF, b7 = (w >> 7) & 1;
	switch (opc2)
		{
	case 0: op2(b7 ? 0x1E20C000u : 0x1E204000u, out, rm()); done(); return;	// VABS / VMOV
	case 1: op2(b7 ? 0x1E21C000u : 0x1E214000u, out, rm()); done(); return;	// VSQRT / VNEG
	case 4: case 5:							// VCMP(E) [with zero]
		{
		const unsigned a = rd(27);
		e.MrsNzcv(XS1);
		if (opc2 == 5) e.Put(0x1E202008u | T | (b7 ? 0x10u : 0) | (a << 5));
		else e.Put(0x1E202000u | T | (b7 ? 0x10u : 0) | (rm() << 16) | (a << 5));
		e.MrsNzcv(XS0);
		e.MsrNzcv(XS1);
		e.Put(0x4E001C00u | (4u << 16) | (XS0 << 5) | V31);		// mov v31.s[0], w16
		return;
		}
	case 7:								// VCVT between single and double
		if (!b7) Bad("VFP opc2 7");
		if (dbl) { e.Put(0x1E624000u | (D16(dm) << 5) | V30); VWriteS(sd, V30); }	// d -> s
		else { const unsigned src = VReadS(sm, 29); const unsigned d2 = D << 4 | Vd; if (d2 > 15) Bad("VFP d16-d31"); e.Put(0x1E22C000u | (src << 5) | d2); }
		return;
	case 8:								// VCVT int (a single register) -> float
		{
		const unsigned src = VReadS(sm, 29);
		e.Put(0x1E260000u | (src << 5) | XS0);					// fmov w16, s
		e.Put((b7 ? 0x1E220000u : 0x1E230000u) | T | (XS0 << 5) | out);	// scvtf / ucvtf
		done();
		return;
		}
	case 10: case 11: case 14: case 15:					// VCVT float <-> 32-bit fixed point, in place
		{
		if (!b7) Bad("VCVT to 16-bit fixed point");
		const unsigned fbits = 32 - (((w & 0xF) << 1) | ((w >> 5) & 1));
		const bool toFixed = opc2 & 4, uns = opc2 & 1;
		if (toFixed)
			{
			e.Put((uns ? 0x1E190000u : 0x1E180000u) | T | ((64 - fbits) << 10) | (rd(27) << 5) | XS0);	// fcvtz[su] w16, src, #fbits
			e.Put(0x1E270000u | (XS0 << 5) | V30);				// the integer back into the register
			if (dbl) { e.Put(0x1E260000u | (V30 << 5) | XS0); e.Put(0x9E670000u | (XS0 << 5) | out); }	// (low 32 bits of d)
			else VWriteS(sd, V30);
			}
		else
			{
			if (dbl) e.Put(0x9E660000u | (out << 5) | XS0); else e.Put(0x1E260000u | (VReadS(sd, 27) << 5) | XS0);
			e.Put((uns ? 0x1E030000u : 0x1E020000u) | T | ((64 - fbits) << 10) | (XS0 << 5) | out);	// [su]cvtf (fixed)
			done();
			}
		return;
		}
	case 12: case 13:							// VCVT float -> int (into a single register)
		{
		const unsigned src = dbl ? D16(dm) : VReadS(sm, 29);
		const bool sgn = opc2 & 1;
		const uint32_t op = b7 ? (sgn ? 0x1E380000u : 0x1E390000u) : (sgn ? 0x1E200000u : 0x1E210000u);	// fcvtz[su] / fcvtn[su]
		e.Put(op | T | (src << 5) | XS0);
		e.Put(0x1E270000u | (XS0 << 5) | V30);					// fmov s30, w16
		VWriteS(sd, V30);
		return;
		}
	default: Bad("VFP data processing (other)");
		}
	}

// A Thumb branch to a guest address: inside this section a direct branch (conditional: b.cond), else (or to A32 code)
// out through the exit with w16 = the target (bit 0 set for Thumb). link: lr = the next instruction (Thumb, bit 0).
void Translator::ThumbBranch(uint32_t target, unsigned cond, bool link, bool toArm)
	{
	const bool inside = !toArm && Inside(target);
	if (!link && inside)
		{
		if (cond != 14) CondFix(0x54000000u | cond, 0x54000000u | (cond ^ 1), target);
		else { iFix.push_back({(uint32_t)e.Here(), target, false}); e.Put(0x14000000u); }
		return;
		}
	size_t skip = 0;
	if (cond != 14) { skip = e.Here(); e.Put(0x54000000u | (cond ^ 1)); }
	if (link) e.Const(14, (iPc + 4) | 1);
	if (inside) { iFix.push_back({(uint32_t)e.Here(), target, false}); e.Put(0x14000000u); }
	else { e.Const(XS0, toArm ? target : target | 1); BranchTo(iExit); }
	if (cond != 14) e.c[skip] |= ((uint32_t)(e.Here() - skip) & 0x7FFFF) << 5;
	}

// Thumb (ARMv4T-v6: the 16-bit set, BL/BLX). Basis: the Arm Architecture Reference Manual, the Thumb encodings and
// their A32 equivalents (the same operation: an A32 word is synthesised and translated as A32, pc reading as iPc + 4).
unsigned Translator::ThumbOne(uint32_t h, uint32_t h2)
	{
	const unsigned top5 = h >> 11;
	if (top5 >= 0x1D)							// 32-bit
		{
		if (top5 == 0x1E && (h2 & 0xC000) == 0xC000)			// BL / BLX #imm
			{
			const uint32_t s = (h >> 10) & 1, j1 = (h2 >> 13) & 1, j2 = (h2 >> 11) & 1;
			const uint32_t i1 = !(j1 ^ s), i2 = !(j2 ^ s);
			int32_t off = (int32_t)((s << 24) | (i1 << 23) | (i2 << 22) | ((h & 0x3FF) << 12) | ((h2 & 0x7FF) << 1));
			off = (off << 7) >> 7;
			if (h2 & 0x1000) ThumbBranch(iPc + 4 + (uint32_t)off, 14, true, false);		// BL
			else { e.Const(14, (iPc + 4) | 1); e.Const(XS0, ((iPc + 4) & ~3u) + (uint32_t)off); BranchTo(iExit); }	// BLX
			return 2;
			}
		Bad("Thumb-2 instruction");
		}
	const unsigned d = h & 7, n = (h >> 3) & 7, m = (h >> 6) & 7;
	switch (h >> 13)
		{
	case 0:
		if (((h >> 11) & 3) != 3)					// LSL / LSR / ASR #imm = MOVS rd, rm, <shift> #imm
			{ A32(0xE1B00000u | (d << 12) | (((h >> 6) & 0x1F) << 7) | (((h >> 11) & 3) << 5) | n); return 1; }
		{
		const bool imm = (h >> 10) & 1, sub = (h >> 9) & 1;		// ADDS / SUBS rd, rn, rm | #imm3
		A32((imm ? 0xE2000000u : 0xE0000000u) | (sub ? 0x00500000u : 0x00900000u) | (n << 16) | (d << 12) | m);
		return 1;
		}
	case 1:
		{
		const unsigned r = (h >> 8) & 7, imm = h & 0xFF;
		switch ((h >> 11) & 3)
			{
		case 0: A32(0xE3B00000u | (r << 12) | imm); break;		// MOVS
		case 1: A32(0xE3500000u | (r << 16) | imm); break;		// CMP
		case 2: A32(0xE2900000u | (r << 16) | (r << 12) | imm); break;	// ADDS
		default: A32(0xE2500000u | (r << 16) | (r << 12) | imm); break;	// SUBS
			}
		return 1;
		}
	case 2:
		if ((h >> 10) == 0x10)						// data processing
			{
			const unsigned rm = n;
			static const uint32_t kOp[16] = { 0xE0100000u, 0xE0300000u, 0, 0, 0, 0xE0B00000u, 0xE0D00000u, 0,
				0xE1100000u, 0, 0xE1500000u, 0xE1700000u, 0xE1900000u, 0, 0xE1D00000u, 0xE1F00000u };
			const unsigned op = (h >> 6) & 0xF;
			switch (op)
				{
			case 2: case 3: case 4: case 7:				// LSLS / LSRS / ASRS / RORS rd, rd, rm
				{
				static const unsigned kType[8] = { 0, 0, 0, 1, 2, 0, 0, 3 };
				A32(0xE1B00010u | (d << 12) | (rm << 8) | (kType[op] << 5) | d);	// MOVS rd, rd, <shift> rm
				break;
				}
			case 9: A32(0xE2700000u | (rm << 16) | (d << 12)); break;	// NEGS = RSBS rd, rm, #0
			case 13: A32(0xE0100090u | (d << 16) | (d << 8) | rm); break;	// MULS rd, rm, rd
			case 8: case 10: case 11: A32(kOp[op] | (d << 16) | rm); break;	// TST / CMP / CMN
			case 15: A32(kOp[op] | (d << 12) | rm); break;			// MVNS
			default: A32(kOp[op] | (d << 16) | (d << 12) | rm); break;	// ANDS EORS ADCS SBCS ORRS BICS
				}
			return 1;
			}
		if ((h >> 10) == 0x11)						// high registers, BX / BLX
			{
			const unsigned rd = d | ((h >> 4) & 8), rm = (h >> 3) & 0xF;
			switch ((h >> 8) & 3)
				{
			case 0:
				if (rd == 15)
					{
					// ADD pc, rm: a computed branch (GCC's Thumb-1 jump tables) that stays in Thumb: pc reads as iPc + 4
					if (rm == 15) Bad("Thumb ADD pc, pc");
					e.Const(XS0, iPc + 4);
					e.AddSubReg(false, false, XS0, XS0, R(rm), 0, 0);		// w16 = pc + rm
					e.Put(0x32000000u | (XS0 << 5) | XS0);			// orr w16, w16, #1 (Thumb)
					ToDispatch();
					break;
					}
				A32(0xE0800000u | (rd << 16) | (rd << 12) | rm); break;
			case 1: A32(0xE1500000u | (rd << 16) | rm); break;		// CMP
			case 2:
				if (rd != 15) { A32(0xE1A00000u | (rd << 12) | rm); break; }
				// MOV pc, rm: a branch that stays in Thumb (bit 0 of the target ignored)
				if (rm == 15) Bad("Thumb MOV pc, pc");
				e.Put(0x32000000u | (R(rm) << 5) | XS0);			// orr w16, wm, #1
				ToDispatch();
				break;
			default:
				if (rm == 15)
					{
					// BX pc: A32 at the next word (the Thumb -> A32 veneer): out of this section
					if (h & 0x80) Bad("Thumb BLX pc");
					e.Const(XS0, (iPc + 4) & ~3u);
					BranchTo(iExit);
					break;
					}
				e.Logical(1, false, XS0, ZR, rm, 0, 0);			// w16 = rm (bit 0 = the state)
				if (h & 0x80) e.Const(14, (iPc + 2) | 1);		// BLX rm
				ToDispatch();
				}
			return 1;
			}
		if ((h >> 11) == 9)						// LDR rt, [pc, #imm8 * 4]
			{
			const unsigned rt = (h >> 8) & 7;
			e.Const(XS1, ((iPc + 4) & ~3u) + (h & 0xFF) * 4);
			e.Mem(AA64_LDR, rt, XS1);
			return 1;
			}
		{
		static const uint32_t kLs[8] = { 0xE7800000u, 0xE18000B0u, 0xE7C00000u, 0xE19000D0u,
			0xE7900000u, 0xE19000B0u, 0xE7D00000u, 0xE19000F0u };	// STR STRH STRB LDRSB LDR LDRH LDRB LDRSH, [rn, rm]
		A32(kLs[(h >> 9) & 7] | (n << 16) | (d << 12) | m);
		return 1;
		}
	case 3:
		{
		const bool byte = (h >> 12) & 1, load = (h >> 11) & 1;
		const uint32_t off = ((h >> 6) & 0x1F) * (byte ? 1 : 4);
		A32(0xE5800000u | (load ? 1u << 20 : 0) | (byte ? 1u << 22 : 0) | (n << 16) | (d << 12) | off);
		return 1;
		}
	case 4:
		if (!((h >> 12) & 1))						// STRH / LDRH rt, [rn, #imm5 * 2]
			{
			const uint32_t off = ((h >> 6) & 0x1F) * 2;
			A32(0xE1C000B0u | (((h >> 11) & 1) << 20) | (n << 16) | (d << 12) | ((off >> 4) << 8) | (off & 0xF));
			}
		else								// STR / LDR rt, [sp, #imm8 * 4]
			A32(0xE58D0000u | (((h >> 11) & 1) << 20) | (((h >> 8) & 7) << 12) | ((h & 0xFF) * 4));
		return 1;
	case 5:
		if (!((h >> 12) & 1))
			{
			const unsigned rd = (h >> 8) & 7;
			if ((h >> 11) & 1) A32(0xE28D0F00u | (rd << 12) | (h & 0xFF));	// ADD rd, sp, #imm8 * 4
			else e.Const(rd, ((iPc + 4) & ~3u) + (h & 0xFF) * 4);		// ADR
			return 1;
			}
		// miscellaneous
		if ((h & 0xFF00) == 0xB000)					// ADD / SUB sp, #imm7 * 4
			{ A32(((h & 0x80) ? 0xE24DDF00u : 0xE28DDF00u) | (h & 0x7F)); return 1; }
		if ((h & 0xF500) == 0xB100)					// CBZ / CBNZ
			{
			const uint32_t target = iPc + 4 + ((((h >> 9) & 1) << 6) | (((h >> 3) & 0x1F) << 1));
			const uint32_t op = (h & 0x800) ? 0x35000000u : 0x34000000u;
			if (Inside(target)) CondFix(op | d, (op ^ 0x01000000u) | d, target);
			else
				{
				const size_t skip = e.Here(); e.Put((op ^ 0x01000000u) | d);	// the opposite: past the exit
				e.Const(XS0, target | 1); BranchTo(iExit);
				e.c[skip] |= ((uint32_t)(e.Here() - skip) & 0x7FFFF) << 5;
				}
			return 1;
			}
		if ((h & 0xFF00) == 0xB200)					// SXTH SXTB UXTH UXTB
			{
			static const uint32_t kX[4] = { 0xE6BF0070u, 0xE6AF0070u, 0xE6FF0070u, 0xE6EF0070u };
			A32(kX[(h >> 6) & 3] | (d << 12) | n);
			return 1;
			}
		if ((h & 0xFE00) == 0xB400)					// PUSH {list, lr}
			{ A32(0xE92D0000u | (h & 0xFF) | ((h & 0x100) << 6)); return 1; }
		if ((h & 0xFE00) == 0xBC00)					// POP {list, pc}
			{ A32(0xE8BD0000u | (h & 0xFF) | ((h & 0x100) << 7)); return 1; }
		if ((h & 0xFFC0) == 0xBA00) { A32(0xE6BF0F30u | (d << 12) | n); return 1; }	// REV
		if ((h & 0xFFC0) == 0xBA40) { A32(0xE6BF0FB0u | (d << 12) | n); return 1; }	// REV16
		if ((h & 0xFF0F) == 0xBF00) return 1;				// NOP, YIELD, WFE, WFI, SEV: hints
		if ((h & 0xFF00) == 0xBF00) Bad("Thumb IT (Thumb-2)");
		Bad("Thumb miscellaneous (other)");
	case 6:
		if (!((h >> 12) & 1))						// STMIA / LDMIA rn!, {list}
			{
			const bool load = (h >> 11) & 1;
			const unsigned rn = (h >> 8) & 7;
			const bool wb = !(load && (h & (1u << rn)));
			A32(0xE8800000u | (load ? 1u << 20 : 0) | (wb ? 1u << 21 : 0) | (rn << 16) | (h & 0xFF));
			return 1;
			}
		{
		const unsigned cond = (h >> 8) & 0xF;
		if (cond == 0xF) { A32(0xEF000000u | (h & 0xFF)); return 1; }	// SVC #imm8
		if (cond == 0xE) Bad("Thumb UDF");
		ThumbBranch(iPc + 4 + (uint32_t)((int32_t)(h << 24) >> 23), cond, false, false);
		return 1;
		}
	default:
		if (top5 == 0x1C) { ThumbBranch(iPc + 4 + (uint32_t)((int32_t)(h << 21) >> 20), 14, false, false); return 1; }
		Bad("Thumb (other)");
		}
	}

int Translator::Run(Arena& aArena, XlateOut& aOut)
	{
	// the bookkeeping first, then the code gets the rest of the arena (typical code is ~3 host words per guest word,
	// the worst single instruction ~40): a small arena fails cleanly (-1) and the caller retries with a bigger one
	iHostAt.Init(aArena, iN);
	iFix.Init(aArena, iThumb ? 2 * iN : iN);	// Thumb: a BL and its step-over
	e.c.Init(aArena, aArena.left / sizeof(uint32_t) - 4);
	aOut.untranslated = 0; aOut.error = 0; aOut.errorAt = 0;
	iFar = iN > (iThumb ? 24 * 1024 : 40 * 1024);
#ifdef SOP64_TEST_FAR
	iFar = true;		// (the test: the large-section branch form on a small guest)
#endif
	Stubs();
	for (size_t i = 0; i < iN; i++)
		{
		iPc = iBase + iUnit * (uint32_t)i;
		iHostAt.push_back(e.Here());
		const size_t mark = e.Here(), fixes = iFix.size();
		if (__builtin_setjmp(iJmp) == 0)
			{
			if (!iThumb)
				One(iW[i]);
			else if (ThumbOne(iH[i], i + 1 < iN ? iH[i + 1] : 0) == 2)
				{
				// a 32-bit instruction: its second halfword has an entry of its own (decoded alone): step over it
				iFix.push_back({(uint32_t)e.Here(), iPc + 4, false});
				e.Put(0x14000000u);
				}
			}
		else
			{
			// not translatable (a literal pool word, or an instruction of a later rung): a trap, should it run
			const uint32_t pc = iBase + iUnit * (uint32_t)(iHostAt.size() - 1);
			e.c.resize(mark); iFix.resize(fixes);
			e.Put(0xD4200000u | ((uint32_t)((pc - iBase) / iUnit & 0xFFFF) << 5));	// brk #<unit index>
			if (!aOut.error) { aOut.error = iWhy; aOut.errorAt = pc; }
			aOut.untranslated++;
			if (aOut.trap) aOut.trap(aOut.trapArg, pc, iWhy);
			}
		}
	for (Fix& f : iFix)
		{
		if (!Inside(f.target)) { e.c[f.at] = 0xD4200000u; continue; }	// (a 32-bit instruction ending the section)
		const int32_t rel = (int32_t)iHostAt[(f.target - iBase) / iUnit] - (int32_t)f.at;
		if (f.cond && (rel >= (1 << 18) || rel < -(1 << 18))) { e.c[f.at] = 0xD4200000u; continue; }
		e.c[f.at] |= f.cond ? (((uint32_t)rel & 0x7FFFF) << 5) : ((uint32_t)rel & 0x3FFFFFF);
		}
	// the dispatch table: each guest word's host byte offset
	const uint32_t tableOff = (uint32_t)e.Here() * 4;			// (the stubs start the section)
	e.c[iTableAdr] |= (tableOff & 0xFFFF) << 5;
	e.c[iTableAdr + 1] |= (tableOff >> 16) << 5;
	for (size_t i = 0; i < iN; i++) e.Put((uint32_t)iHostAt[i] * 4);
	if (e.c.over || iHostAt.over || iFix.over) return -1;		// the arena was too small
	aOut.code = e.c.d; aOut.codeWords = e.c.size();
	aOut.entry = iHostAt.d;
	return 0;
	}

} // namespace

int TranslateA32Raw(const uint32_t* aWords, size_t aCount, uint32_t aBase, void* aArena, size_t aArenaBytes, XlateOut& aOut)
	{
	Arena a{(unsigned char*)aArena, aArenaBytes};
	Translator* x = (Translator*)a.Take(sizeof(Translator));
	if (!x) return -1;
	new (x) Translator(aWords, aCount, aBase, false);
	return x->Run(a, aOut);
	}

int TranslateT32Raw(const uint16_t* aHalves, size_t aCount, uint32_t aBase, void* aArena, size_t aArenaBytes, XlateOut& aOut)
	{
	Arena a{(unsigned char*)aArena, aArenaBytes};
	Translator* x = (Translator*)a.Take(sizeof(Translator));
	if (!x) return -1;
	new (x) Translator((const uint32_t*)aHalves, aCount, aBase, true);
	return x->Run(a, aOut);
	}

} // namespace sop64
