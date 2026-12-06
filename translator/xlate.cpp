// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xlate.cpp -- the rung-1 A32 -> AArch64 translator (see xlate.h for the register and flag model).
// Basis: the Arm Architecture Reference Manual (A32 encodings, ARMv5/v6; the AArch64 encodings of the instructions
// emitted). New code (Phorepoc).
#include "xlate.h"

#include <map>

namespace sop64 {
namespace {

// the AArch64 svc immediate of a translated A32 svc (its exec number in w16): the kernel hands it to the 32-bit exec path
const uint32_t KSvcMarker = 0x5A64;
const unsigned XS0 = 16, XS1 = 17, XS2 = 15, ZR = 31;	// scratch registers (x15: guest r15 is never in a register); the zero register

struct Fail { std::string why; };

inline uint32_t Ror32(uint32_t v, unsigned n) { n &= 31; return n ? (v >> n) | (v << (32 - n)) : v; }

class Emitter
	{
public:
	std::vector<uint32_t> c;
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
	Translator(const uint32_t* aW, size_t aN, uint32_t aBase) : iW(aW), iN(aN), iBase(aBase) {}
	XlateResult Run();
private:
	const uint32_t* iW; size_t iN; uint32_t iBase;
	Emitter e;
	std::vector<size_t> iHostAt;			// guest instruction index -> host instruction index
	struct Fix { size_t at; uint32_t target; bool cond; };
	std::vector<Fix> iFix;
	uint32_t iPc = 0;					// the current instruction's guest address

	[[noreturn]] void Bad(const char* why) { throw Fail{why}; }
	unsigned R(unsigned r) { if (r == 15) Bad("pc as an operand here"); return r; }
	void One(uint32_t w);
	void DataProc(uint32_t w);
	void DataProcTo(uint32_t w, unsigned op, bool s, unsigned d, unsigned rn, unsigned m);
	unsigned Op2(uint32_t w, bool flagsLogical, bool& carryDone);
	void LoadStore(uint32_t w);
	void LoadStoreExtra(uint32_t w);
	void BlockTransfer(uint32_t w);
	void FixLogicalFlags(unsigned res);
	// the section's fixed stubs (see Run): the dispatcher (w16 = a guest address) and the exit to the host (ret, w16 =
	// the guest address the guest went to)
	size_t iDispatch = 0, iExit = 0, iTableAdr = 0;
	void BranchTo(size_t aHostIdx) { e.Put(0x14000000u | ((uint32_t)((int32_t)aHostIdx - (int32_t)e.Here()) & 0x3FFFFFF)); }
	void ToDispatch() { BranchTo(iDispatch); }			// w16 = the guest target
	void IndirectTo(unsigned r) { e.Logical(1, false, XS0, ZR, r, 0, 0); ToDispatch(); }
	void Stubs();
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
		if (flagsLogical) Bad("register-shifted register operand with S (logical)");
		const unsigned m = R(w & 0xF), rs = R((w >> 8) & 0xF), type = (w >> 5) & 3;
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
		if (flagsLogical) Bad("RRX with S (logical)");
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
	const unsigned op = (w >> 21) & 0xF, d = (w >> 12) & 0xF, n = (w >> 16) & 0xF;
	const bool s = (w >> 20) & 1;
	const bool logical = op == 0 || op == 1 || op == 8 || op == 9 || op == 12 || op == 13 || op == 14 || op == 15;
	const bool test = op >= 8 && op <= 11;
	if (test && !s) Bad("miscellaneous instruction (MRS/MSR/...)");
	if (d == 15 && !test)
		{
		// mov pc, rm = an indirect branch (a return)
		if (op == 13 && !s && !(w & (1u << 25)) && ((w >> 4) & 0xFF) == 0 && (w & 0xF) != 15) { IndirectTo(w & 0xF); return; }
		if (s) Bad("data processing into pc with S (an exception return)");
		}
	const bool fl = s && logical;
	if (fl) e.MrsNzcv(XS1);
	unsigned rn = ZR;
	if (op != 13 && op != 15)
		{
		if (n == 15)
			{
			if (fl) Bad("pc as Rn of a logical S instruction");
			e.Const(XS1, iPc + 8);
			rn = XS1;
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
	case 8: e.Logical(0, false, XS0, rn, m, 0, 0); FixLogicalFlags(XS0); return;	// TST
	case 9: e.Logical(2, false, XS0, rn, m, 0, 0); FixLogicalFlags(XS0); return;	// TEQ
	case 10: e.AddSubReg(true, true, ZR, rn, m, 0, 0); return;	// CMP
	case 11: e.AddSubReg(false, true, ZR, rn, m, 0, 0); return;	// CMN
	case 12: e.Logical(1, false, d, rn, m, 0, 0); break;		// ORR
	case 13: e.Logical(1, false, d, ZR, m, 0, 0); break;		// MOV
	case 14: e.Logical(0, true, d, rn, m, 0, 0); break;		// BIC
	case 15: e.Logical(1, true, d, ZR, m, 0, 0); break;		// MVN
		}
	if (fl) FixLogicalFlags(d);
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
		Bad("unconditional instruction space");
		}
	// B / BL
	if (((w >> 25) & 7) == 5)
		{
		const int32_t off = (int32_t)(w << 8) >> 6;
		const uint32_t target = iPc + 8 + (uint32_t)off;
		const bool link = (w >> 24) & 1, inside = target >= iBase && target < iBase + 4 * iN;
		if (!link && inside)
			{
			iFix.push_back({e.Here(), target, cond != 14});
			e.Put(cond != 14 ? (0x54000000u | cond) : 0x14000000u);
			return;
			}
		// BL (lr = the guest return address), or a branch out of the section (to the host, w16 = the target)
		size_t skip = 0;
		if (cond != 14) { skip = e.Here(); e.Put(0x54000000u | (cond ^ 1)); }
		if (link) e.Const(14, iPc + 4);
		if (inside) { iFix.push_back({e.Here(), target, false}); e.Put(0x14000000u); }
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
	else if ((w & 0x0F8003F0u) == 0x06800070u)				// SXT[AB]B/H, UXT[AB]B/H (rotated; Rn != pc = add)
		{
		const unsigned op = (w >> 20) & 7, n = (w >> 16) & 0xF, m = R(w & 0xF), rot = ((w >> 10) & 3) * 8;
		const unsigned d = n == 15 ? R((w >> 12) & 0xF) : XS0, dd = R((w >> 12) & 0xF);
		unsigned src = m;
		if (rot) { e.Put(0x13800000u | (m << 16) | (rot << 10) | (m << 5) | XS0); src = XS0; }	// ror w16, wm, #rot
		switch (op)
			{
		case 2: e.Put(0x13001C00u | (src << 5) | d); break;			// sxtb
		case 3: e.Put(0x13003C00u | (src << 5) | d); break;			// sxth
		case 6: e.Put(0x53001C00u | (src << 5) | d); break;			// uxtb
		case 7: e.Put(0x53003C00u | (src << 5) | d); break;			// uxth
		default: Bad("extend of a pair (SXTB16/UXTB16)");
			}
		if (n != 15) e.AddSubReg(false, false, dd, n, XS0, 0, 0);		// the A forms: + Rn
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
	else if ((w & 0x0FFF0FF0u) == 0x06BF0F30u) e.Put(0x5AC00800u | (R(w & 0xF) << 5) | R((w >> 12) & 0xF));	// REV
	else if ((w & 0x0FFF0FF0u) == 0x06BF0FB0u) e.Put(0x5AC00400u | (R(w & 0xF) << 5) | R((w >> 12) & 0xF));	// REV16
	else if ((w & 0x0FFF0FF0u) == 0x06FF0F30u) e.Put(0x5AC00000u | (R(w & 0xF) << 5) | R((w >> 12) & 0xF));	// RBIT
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
		if (cp == 15) Bad((w & 0x0F100010u) == 0x0E100010u ? "cp15 read (MRC p15)" : "cp15 other");
		if (cp == 10 || cp == 11)
			{
			if (((w >> 24) & 0xF) == 0xE && !(w & 0x10)) Bad("VFP data processing");
			if (((w >> 25) & 7) == 6) Bad("VFP load/store");
			Bad("VFP register transfer");
			}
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
	e.Const(XS1, iBase);
	e.AddSubReg(true, false, XS0, XS0, XS1, 0, 0);				// w16 -= base
	e.Const(XS1, 4 * (uint32_t)iN);
	e.Put(0xCB000000u | (XS1 << 16) | (XS0 << 5) | XS1);			// sub x17, x16, x17 (< 0 = inside)
	const size_t t1 = e.Here(); e.Put(0x36000000u | (1u << 31) | (31u << 19) | XS1);		// tbz x17, #63, out
	const size_t t2 = e.Here(); e.Put(0x37000000u | (0u << 19) | XS0);			// tbnz w16, #0, out
	const size_t t3 = e.Here(); e.Put(0x37000000u | (1u << 19) | XS0);			// tbnz w16, #1, out
	iTableAdr = e.Here(); e.Put(0x10000000u | XS1);				// adr x17, table (patched)
	e.Put(0xB8604800u | (XS0 << 16) | (XS1 << 5) | XS0);			// ldr w16, [x17, w16, uxtw]
	e.Put(0x10000000u | (((uint32_t)(-(int32_t)e.Here() * 4) >> 2 & 0x7FFFF) << 5) | (((uint32_t)(-(int32_t)e.Here() * 4)) & 3) << 29 | XS1);	// adr x17, start
	e.Put(0x8B000000u | (XS0 << 16) | (XS1 << 5) | XS0);			// add x16, x17, x16
	e.Br(XS0);
	const size_t out = e.Here();
	for (size_t t : {t1, t2, t3}) e.c[t] |= ((uint32_t)(out - t) & 0x3FFF) << 5;
	e.Const(XS1, iBase);
	e.AddSubReg(false, false, XS0, XS0, XS1, 0, 0);				// w16 += base
	iExit = e.Here();
	e.Put(0xD65F03C0u);							// ret
	}

XlateResult Translator::Run()
	{
	XlateResult res;
	Stubs();
	const size_t start = e.Here();
	for (size_t i = 0; i < iN; i++)
		{
		iPc = iBase + 4 * (uint32_t)i;
		iHostAt.push_back(e.Here());
		const size_t mark = e.Here(), fixes = iFix.size();
		try { One(iW[i]); }
		catch (const Fail& f)
			{
			// not translatable (a literal pool word, or an instruction of a later rung): a trap, should it run
			e.c.resize(mark); iFix.resize(fixes);
			e.Put(0xD4200000u | ((i & 0xFFFF) << 5));			// brk #<word index>
			if (res.error.empty()) { res.error = f.why; res.errorAt = iPc; }
			res.untranslated++;
			res.traps.push_back({iPc, f.why});
			}
		}
	(void)start;
	for (const Fix& f : iFix)
		{
		const int32_t rel = (int32_t)iHostAt[(f.target - iBase) / 4] - (int32_t)f.at;
		e.c[f.at] |= f.cond ? (((uint32_t)rel & 0x7FFFF) << 5) : ((uint32_t)rel & 0x3FFFFFF);
		}
	// the dispatch table: each guest word's host byte offset
	const uint32_t tableBytes = (uint32_t)(e.Here() - iTableAdr) * 4;
	e.c[iTableAdr] |= ((tableBytes >> 2) & 0x7FFFF) << 5;
	for (size_t i = 0; i < iN; i++) e.Put((uint32_t)iHostAt[i] * 4);
	res.code = e.c;
	for (size_t i = 0; i < iN; i++) res.entry.push_back((uint32_t)iHostAt[i] * 4);
	return res;
	}

} // namespace

XlateResult TranslateA32(const uint32_t* aWords, size_t aCount, uint32_t aBase)
	{
	return Translator(aWords, aCount, aBase).Run();
	}

} // namespace sop64
