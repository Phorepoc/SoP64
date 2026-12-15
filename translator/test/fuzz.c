/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
 * Random A32 instruction sequences, run natively (REF, the A32 build under qemu-arm) and translated (the AArch64
 * build under qemu-aarch64): every case loads r0-r11, NZCV and d0-d15 from a state block, runs a dozen random
 * instructions (data processing in every operand form and condition, multiplies, media and bit-field forms, loads
 * and stores into a scratch area, VFP arithmetic / compares / conversions, forward branches), and stores the state
 * back. Both builds print one line per case; fuzz_cmp.py compares them (a case the translator cannot translate is
 * printed as "skip" by the AArch64 build and not compared). FUZZ_CASES / FUZZ_SEED pick the run. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#ifndef REF
#include "xlate.h"
#endif

#define STATE 0x10000000u	/* the state block (both builds: the same address, so pointer values agree) */
#define TEXT 0x20000000u	/* the case's code */
#define BODY 12

static unsigned rng;
static unsigned R(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static unsigned Pick(unsigned n) { return R() % n; }
static unsigned Cond(void) { return Pick(10) < 7 ? 14 : Pick(14); }
static unsigned Reg(void) { return Pick(12); }		/* r0-r11: the destinations */
static unsigned Src(void) { return Pick(13); }		/* + r12 (the state pointer) as a source */

/* the state block: r0-r11 at 0, APSR at 0x30, d0-d15 at 0x40, scratch at 0x100-0x2ff (lr = state + 0x200) */
static unsigned Gen(unsigned* w)
	{
	unsigned n = 0;
	w[n++] = 0xE92D4FF0u;				/* push {r4-r11, lr} */
	w[n++] = 0xED2D8B10u;				/* vpush {d8-d15} (callee-saved) */
	w[n++] = 0xE1A0C000u;				/* mov r12, r0 */
	w[n++] = 0xE28CE040u;				/* add lr, r12, #0x40 */
	w[n++] = 0xEC9E0B20u;				/* vldmia lr, {d0-d15} */
	w[n++] = 0xE59CB030u;				/* ldr r11, [r12, #0x30] */
	w[n++] = 0xE128F00Bu;				/* msr APSR_nzcvq, r11 */
	w[n++] = 0xE89C0FFFu;				/* ldm r12, {r0-r11} */
	w[n++] = 0xE28CEC02u;				/* add lr, r12, #0x200 */
	w[n++] = 0xEEB40B41u;				/* vcmp.f64 d0, d1: FPSCR flags from this case (a VMRS may run before any compare) */
	const unsigned body = n;
	unsigned start[BODY + 1], bAt[BODY], bTo[BODY], nb = 0;	/* branches land on whole generated operations */
	for (unsigned i = 0; i < BODY; i++)
		{
		start[i] = n;
		const unsigned c = Cond() << 28;
		switch (Pick(18))
			{
		case 16: case 17:			/* register offsets and writeback: [lr, +-rx (lsl)], [lr, #imm]!, [lr], #imm */
			{
			const unsigned x = Reg(), t = (x + 1 + Pick(11)) % 12, l = Pick(2), u = Pick(2) << 23;
			w[n++] = 0xE200003Cu | (x << 16) | (x << 12);	/* and rx, rx, #0x3c: a small index */
			switch (Pick(5))
				{
			case 0: { const unsigned b = Pick(2), sh = Pick(6);			/* LDR/STR(B) [lr, +-rx, lsl #0-5] */
				if (sh >= 2) w[n++] = 0xE2000007u | (x << 16) | (x << 12);	/* and rx, rx, #7: (rx << 5) stays in the scratch */
				w[n++] = c | 0x07000000u | u | (b << 22) | (l << 20) | (14u << 16) | (t << 12) | (sh << 7) | x; break; }
			case 1: { const unsigned sh = l ? 1 + Pick(3) : 1;					/* LDRH/STRH/LDRSB/LDRSH [lr, +-rx] */
				w[n++] = c | 0x01000090u | u | (l << 20) | (14u << 16) | (t << 12) | (sh << 5) | x; break; }
			case 4: { const unsigned sh = l ? 1 + Pick(3) : 1, pw = Pick(3), off = 2 * Pick(32);	/* LDRH.. [lr, #+-imm8] / ]! / ], #imm */
				const unsigned pb = pw == 2 ? 0 : 1u << 24, wb = pw == 1 ? 1u << 21 : 0;
				w[n++] = c | 0x00400090u | pb | wb | u | (l << 20) | (14u << 16) | (t << 12) | ((off >> 4) << 8) | (sh << 5) | (off & 0xF); break; }
			case 2:											/* LDR/STR [lr, #+-imm]! (word) */
				w[n++] = c | 0x05200000u | u | (l << 20) | (14u << 16) | (t << 12) | (4 * Pick(16)); break;
			default:										/* LDR/STR(B) [lr], #+-imm */
				w[n++] = c | 0x04000000u | u | (Pick(2) << 22) | (l << 20) | (14u << 16) | (t << 12) | (4 * Pick(16)); break;
				}
			w[n++] = 0xE28CEC02u;				/* add lr, r12, #0x200: back to the middle of the scratch */
			break;
			}
		case 13:				/* LDM/STM from lr (no writeback), LDRD/STRD [lr, #+-imm8] */
			{
			const unsigned u = Pick(2);
			if (Pick(2))
				{
				const unsigned list = (R() & 0xFFFu) | (1u << Pick(12));
				w[n++] = c | 0x08000000u | (Pick(2) << 24) | (u << 23) | (Pick(2) << 21) | (Pick(2) << 20) | (14u << 16) | list;
				w[n++] = 0xE28CEC02u;			/* add lr, r12, #0x200: writeback moved it */
				}
			else
				{
				const unsigned off = 4 * Pick(63), t = 2 * Pick(6);	/* word aligned (LDRD faults otherwise), inside the scratch */
				w[n++] = c | 0x014000D0u | (u << 23) | (14u << 16) | (t << 12) | ((off >> 4) << 8) | (Pick(2) ? 0x20u : 0) | (off & 0xF);
				}
			break;
			}
		case 14:				/* VLDR/VSTR (f64 / f32), VLDM/VSTM IA from lr */
			{
			const unsigned l = Pick(2) << 20, u = Pick(2) << 23;
			switch (Pick(5))
				{
			case 3: case 4:			/* VLDM/VSTM of singles or doubles, IA with writeback / DB! (lr re-based after) */
				{
				const unsigned dbl = Pick(2), db = Pick(2), sd = Pick(dbl ? 16 : 32), k = 1 + Pick((dbl ? 16 : 32) - sd < 8 ? (dbl ? 16 : 32) - sd : 8);
				const unsigned v = dbl ? (sd << 12) | 0x100u | 2 * k : ((sd >> 1) << 12) | ((sd & 1) << 22) | k;
				w[n++] = c | (db ? 0x0D200A00u : 0x0CA00A00u) | l | (14u << 16) | v;
				w[n++] = 0xE28CEC02u;		/* add lr, r12, #0x200 */
				break;
				}
			case 0: w[n++] = c | 0x0D000B00u | l | u | (14u << 16) | (Pick(16) << 12) | Pick(63); break;
			case 1: { const unsigned sd = Pick(32); w[n++] = c | 0x0D000A00u | l | u | (14u << 16) | ((sd >> 1) << 12) | ((sd & 1) << 22) | Pick(64); break; }
			default: { const unsigned d = Pick(16), k = 1 + Pick(16 - d); w[n++] = c | 0x0C800B00u | l | (14u << 16) | (d << 12) | 2 * k; break; }
				}
			break;
			}
		case 15:				/* VMOV d <-> two core registers, VMOV.f64 #imm */
			{
			const unsigned t = Reg(), t2 = (t + 1 + Pick(11)) % 12;
			switch (Pick(3))
				{
			case 0: w[n++] = c | 0x0C400B10u | (t2 << 16) | (t << 12) | Pick(16); break;
			case 1: w[n++] = c | 0x0C500B10u | (t2 << 16) | (t << 12) | Pick(16); break;
			default: w[n++] = c | 0x0EB00B00u | (Pick(16) << 16) | (Pick(16) << 12) | Pick(16); break;
				}
			break;
			}
		case 0: case 1:				/* data processing, immediate */
			{
			unsigned op = Pick(16), s = Pick(2), d = Reg();
			if (op >= 8 && op <= 11) { s = 1; d = 0; }
			w[n++] = c | 0x02000000u | (op << 21) | (s << 20) | ((op == 13 || op == 15) ? 0 : Src() << 16) | (d << 12) | (Pick(16) << 8) | Pick(256);
			break;
			}
		case 2: case 3:				/* data processing, register shifted by an immediate (ROR #0 = RRX) */
			{
			unsigned op = Pick(16), s = Pick(2), d = Reg();
			if (op >= 8 && op <= 11) { s = 1; d = 0; }
			w[n++] = c | (op << 21) | (s << 20) | ((op == 13 || op == 15) ? 0 : Src() << 16) | (d << 12) | (Pick(32) << 7) | (Pick(4) << 5) | Src();
			break;
			}
		case 4:					/* data processing, register shifted by a register */
			{
			unsigned op = Pick(16), s = Pick(2), d = Reg();
			if (op >= 8 && op <= 11) { s = 1; d = 0; }
			w[n++] = c | (op << 21) | (s << 20) | ((op == 13 || op == 15) ? 0 : Reg() << 16) | (d << 12) | (Reg() << 8) | (Pick(4) << 5) | 0x10u | Reg();
			break;
			}
		case 5:					/* multiplies */
			{
			unsigned lo = Reg(), hi = Reg(); if (hi == lo) hi = (lo + 1) % 12;
			static const unsigned k[] = {0x00000090u, 0x00200090u, 0x00800090u, 0x00C00090u, 0x00A00090u, 0x00E00090u, 0x00100090u, 0x00600090u, 0x00400090u};
			const unsigned t = k[Pick(9)];							/* + MLS, UMAAL */
			if (t >= 0x00800090u || t == 0x00400090u) w[n++] = c | t | (hi << 16) | (lo << 12) | (Reg() << 8) | Reg();
			else w[n++] = c | t | (lo << 16) | (t == 0x00200090u || t == 0x00600090u ? Reg() << 12 : 0) | (Reg() << 8) | Reg();	/* MUL: Ra = 0 */
			break;
			}
		case 6:					/* media: extends (rotated), reverses, CLZ, MOVW/MOVT */
			{
			static const unsigned k[] = {0x06AF0070u, 0x06BF0070u, 0x06EF0070u, 0x06FF0070u, 0x06A00070u, 0x06B00070u,
				0x06E00070u, 0x06F00070u, 0x06BF0F30u, 0x06BF0FB0u, 0x06FF0FB0u, 0x016F0F10u, 0x03000000u, 0x03400000u,
				0x06A00010u, 0x06E00010u, 0x068F0070u, 0x06CF0070u, 0x06800070u, 0x06C00070u,
				0x0750F010u, 0x0750F030u, 0x07500010u, 0x07500030u, 0x075000D0u, 0x075000F0u,
				0x01000050u, 0x01200050u, 0x01400050u, 0x01600050u, 0x06800010u, 0x06800050u};
			const unsigned t = k[Pick(32)];
			if ((t & 0x0F9000F0u) == 0x01000050u)							/* QADD / QSUB / QDADD / QDSUB */
				w[n++] = c | t | (Reg() << 16) | (Reg() << 12) | Reg();
			else if (t == 0x06800010u || t == 0x06800050u)						/* PKHBT / PKHTB */
				w[n++] = c | t | (Reg() << 16) | (Reg() << 12) | (Pick(32) << 7) | Reg();
			else if ((t & 0x0FF00000u) == 0x07500000u)							/* SMMUL / SMMLA / SMMLS {R} */
				w[n++] = c | t | (Reg() << 16) | ((t & 0xF000u) ? 0 : Reg() << 12) | (Reg() << 8) | Reg();
			else if (t == 0x06A00010u || t == 0x06E00010u)						/* SSAT / USAT, LSL or ASR */
				w[n++] = c | t | (Pick(32) << 16) | (Reg() << 12) | (Pick(32) << 7) | (Pick(2) << 6) | Src();
			else if (t == 0x03000000u || t == 0x03400000u) w[n++] = c | t | (Pick(16) << 16) | (Reg() << 12) | Pick(4096);	/* MOVW / MOVT */
			else if ((t & 0xFFu) != 0x70u) w[n++] = c | t | (Reg() << 12) | Src();			/* REV, REV16, REVSH, CLZ */
			else if ((t & 0x000F0000u) == 0x000F0000u) w[n++] = c | t | (Reg() << 12) | (Pick(4) << 10) | Src();	/* extend */
			else w[n++] = c | t | (Src() << 16) | (Reg() << 12) | (Pick(4) << 10) | Src();			/* extend and add */
			break;
			}
		case 7:					/* bit fields */
			{
			const unsigned lsb = Pick(32), wid = 1 + Pick(32 - lsb);
			switch (Pick(3))
				{
			case 0: w[n++] = c | 0x07E00050u | ((wid - 1) << 16) | (Reg() << 12) | (lsb << 7) | Src(); break;	/* UBFX */
			case 1: w[n++] = c | 0x07A00050u | ((wid - 1) << 16) | (Reg() << 12) | (lsb << 7) | Src(); break;	/* SBFX */
			default: w[n++] = c | 0x07C00010u | ((lsb + wid - 1) << 16) | (Reg() << 12) | (lsb << 7) | (Pick(4) ? Src() : 15); break;	/* BFI / BFC */
				}
			break;
			}
		case 8:					/* loads / stores: [r12, #+0x100..] or [lr, #+-0..0xff] */
			{
			const unsigned half = Pick(2), useLr = half ? 1 : Pick(2), u = useLr ? Pick(2) : 1, base = useLr ? 14 : 12, l = Pick(2), t = Reg();
			if (!half)
				{
				const unsigned b = Pick(2);
				unsigned off = useLr ? Pick(256) : 0x100 + Pick(0x1FC);
				if (!b) off &= ~3u;
				w[n++] = c | 0x05000000u | (u << 23) | (b << 22) | (l << 20) | (base << 16) | (t << 12) | off;
				}
			else
				{
				unsigned sh = l ? 1 + Pick(3) : 1, off = Pick(256);		/* imm8: from lr only */
				if (sh != 2) off &= ~1u;
				w[n++] = c | 0x01400090u | (u << 23) | (l << 20) | (base << 16) | (t << 12) | ((off >> 4) << 8) | (sh << 5) | (off & 0xF);
				}
			break;
			}
		case 9: case 10:			/* VFP arithmetic (f32 on s0-s31, f64 on d0-d15) */
			{
			static const unsigned k[] = {0x0E300A00u, 0x0E300A40u, 0x0E200A00u, 0x0E200A40u, 0x0E800A00u, 0x0E000A00u,
				0x0E000A40u, 0x0E100A00u, 0x0E100A40u, 0x0EB00AC0u, 0x0EB10A40u, 0x0EB10AC0u, 0x0EB00A40u};
			const unsigned t = k[Pick(13)], dbl = Pick(2);
			unsigned x;
			if (dbl) x = 0x100u | (Pick(16) << 12) | (Pick(16) << 16) | Pick(16);
			else { const unsigned sd = Pick(32), sn = Pick(32), sm = Pick(32);
				x = ((sd >> 1) << 12) | ((sd & 1) << 22) | ((sn >> 1) << 16) | ((sn & 1) << 7) | (sm >> 1) | ((sm & 1) << 5); }
			if (t >= 0x0EB00A40u) x &= ~(0xFu << 16 | 1u << 7);		/* one-operand forms: Vn is part of the opcode */
			w[n++] = c | t | x;
			break;
			}
		case 11:				/* VFP compares (unconditional: FPSCR flags persist across cases) + VMRS, conversions */
			{
			const unsigned dbl = Pick(2), sd = Pick(32), sm = Pick(32), dd = Pick(16), dm = Pick(16);
			const unsigned S_d = ((sd >> 1) << 12) | ((sd & 1) << 22), S_m = (sm >> 1) | ((sm & 1) << 5);
			switch (Pick(7))
				{
			case 0: w[n++] = 0xE0000000u | 0x0EB40A40u | (Pick(2) << 7) | (dbl ? 0x100u | (dd << 12) | dm : S_d | S_m); w[n++] = (Cond() << 28) | 0x0EF1FA10u; break;
			case 1: w[n++] = 0xE0000000u | 0x0EB50A40u | (dbl ? 0x100u | (dd << 12) : S_d); w[n++] = (Cond() << 28) | 0x0EF1FA10u; break;
			case 2: w[n++] = c | (dbl ? 0x0EB70BC0u | S_d | dm : 0x0EB70AC0u | (dd << 12) | S_m); break;	/* f64 <-> f32 */
			case 3: w[n++] = c | 0x0EBC0A40u | (Pick(2) << 16) | (Pick(2) << 7) | S_d | (dbl ? 0x100u | dm : S_m); break;	/* to int */
			case 4: w[n++] = c | 0x0EB80A40u | (Pick(2) << 7) | (dbl ? 0x100u | (dd << 12) : S_d) | S_m; break;	/* from int */
			case 5: { const unsigned t = Reg(); w[n++] = c | 0x0EF10A10u | (t << 12);	/* VMRS rt, FPSCR */
				w[n++] = c | 0x020004F0u | (t << 16) | (t << 12); break; }		/* and rt, #0xF0000000: the flags only */
			default: w[n++] = c | (Pick(2) ? 0x0E000A10u : 0x0E100A10u) | ((sd >> 1) << 16) | ((sd & 1) << 7) | (Reg() << 12); break;	/* VMOV s <-> r */
				}
			break;
			}
		default:				/* a forward branch over 0-3 instructions */
			{
			const unsigned left = BODY - i;
			const unsigned k = Pick(left < 4 ? left : 4);
			bAt[nb] = n; bTo[nb++] = i + 1 + k;
			w[n++] = c | 0x0A000000u;
			break;
			}
			}
		}
	start[BODY] = n;
	for (unsigned j = 0; j < nb; j++) w[bAt[j]] |= (start[bTo[j]] - bAt[j] - 2) & 0xFFFFFFu;
	if (getenv("FUZZ_CUT"))					/* bisecting a case: the body from instruction FUZZ_CUT on = nops */
		for (unsigned i = body + (unsigned)atoi(getenv("FUZZ_CUT")); i < n; i++) w[i] = 0xE1A00000u;
	w[n++] = 0xE88C0FFFu;				/* stm r12, {r0-r11} */
	w[n++] = 0xE10F0000u;				/* mrs r0, APSR */
	w[n++] = 0xE58C0030u;				/* str r0, [r12, #0x30] */
	w[n++] = 0xE28CE040u;				/* add lr, r12, #0x40 */
	w[n++] = 0xEC8E0B20u;				/* vstmia lr, {d0-d15} */
	w[n++] = 0xECBD8B10u;				/* vpop {d8-d15} */
	w[n++] = 0xE8BD8FF0u;				/* pop {r4-r11, pc} */
	return n;
	}

static void Init(unsigned* s)
	{
	static const unsigned v[] = {0, 1, 2, 0x1F, 0x20, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0xFFFF, 0x10000, 0xFF};
	for (unsigned i = 0; i < 12; i++) s[i] = Pick(3) ? R() : v[Pick(11)];
	s[12] = Pick(16) << 28;
	static const unsigned long long f[] = {0x3FF0000000000000ull, 0xC000000000000000ull, 0x0000000000000000ull,
		0x8000000000000000ull, 0x7FF0000000000000ull, 0x41E0000000000000ull, 0x3FB999999999999Aull, 0xC1E0000000200000ull};
	unsigned long long* d = (unsigned long long*)(s + 16);
	for (unsigned i = 0; i < 16; i++)
		{
		switch (Pick(4))
			{
		case 0: d[i] = f[Pick(8)]; break;
		case 1: d[i] = ((unsigned long long)(0x3F800000u + Pick(0x1000000)) << 32) | (0x40000000u + Pick(0x800000)); break;	/* two singles */
		case 2: d[i] = 0x4000000000000000ull + ((unsigned long long)R() << 20); break;
		default: d[i] = ((unsigned long long)(0x3E000000u | (R() & 0x00FFFFFFu)) << 32) | (0x3E000000u | (R() & 0x01FFFFFFu)); break;
			}
		}
	for (unsigned i = 64; i < 192; i++) s[i] = R();
	}

#ifndef REF
static unsigned Run(const sop64::XlateResult& x, unsigned* aState)
	{
	static unsigned* host;
	if (!host) host = (unsigned*)mmap((void*)0x30000000, 1 << 20, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	memcpy(host + 64, x.code.data(), x.code.size() * 4);
	unsigned* p = host;
	const unsigned long target = (unsigned long)(host + 64) + x.entry[0];
	*p++ = 0xF81F0FFEu;					/* str x30, [sp, #-16]! */
	*p++ = 0x6DBF27E8u; *p++ = 0x6DBF2FEAu; *p++ = 0x6DBF37ECu; *p++ = 0x6DBF3FEEu;	/* stp d8..d15 (guest d8-d15) */
	*p++ = 0x52800000u | (((STATE + 0xF000) & 0xFFFF) << 5) | 13; *p++ = 0x72A00000u | (((STATE + 0xF000) >> 16) << 5) | 13;	/* w13 = a low stack */
	*p++ = 0x12800000u | (3u << 5) | 14;			/* movn w14, #3 (the return address: done) */
	*p++ = 0x52800000u | ((target & 0xFFFF) << 5) | 16; *p++ = 0x72A00000u | (((target >> 16) & 0xFFFF) << 5) | 16;
	*p++ = 0xD63F0200u;					/* blr x16 */
	*p++ = 0x6CC13FEEu; *p++ = 0x6CC137ECu; *p++ = 0x6CC12FEAu; *p++ = 0x6CC127E8u;
	*p++ = 0xF84107FEu;					/* ldr x30, [sp], #16 */
	*p++ = 0xD65F03C0u;					/* ret */
	__builtin___clear_cache((char*)host, (char*)(host + 64 + x.code.size()));
	((void (*)(unsigned))(void*)host)((unsigned)(unsigned long)aState);
	return 0;
	}
#endif

int main(void)
	{
	unsigned* st = (unsigned*)mmap((void*)(unsigned long)STATE, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	unsigned* code = (unsigned*)mmap((void*)(unsigned long)TEXT, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	const unsigned cases = getenv("FUZZ_CASES") ? (unsigned)atoi(getenv("FUZZ_CASES")) : 20000;
	const unsigned seed = getenv("FUZZ_SEED") ? (unsigned)atoi(getenv("FUZZ_SEED")) : 1;
	unsigned skipped = 0;
	for (unsigned k = 0; k < cases; k++)
		{
		rng = seed * 2654435761u + k * 40503u + 1;
		const unsigned n = Gen(code);
		if (getenv("FUZZ_DUMP") && (unsigned)atoi(getenv("FUZZ_DUMP")) == k)	/* the case's code, for objdump */
			{ FILE* f = fopen("case.bin", "wb"); fwrite(code, 4, n, f); fclose(f); }
		Init(st);
#ifdef REF
		__builtin___clear_cache((char*)code, (char*)(code + n));
		((void (*)(unsigned*))(void*)code)(st);
#else
		const sop64::XlateResult x = sop64::TranslateA32(code, n, TEXT);
		if (x.untranslated) { printf("c %u skip\n", k); skipped++; continue; }
		Run(x, st);
#endif
		printf("c %u", k);
		for (unsigned i = 0; i < 12; i++) printf(" %08x", st[i]);
		printf(" f%08x", st[12] & 0xF0000000u);
		for (unsigned i = 16; i < 48; i++) printf(" %08x", st[i]);
		unsigned h = 0;
		for (unsigned i = 64; i < 192; i++) h = h * 31 + st[i];
		printf(" m%08x\n", h);
		}
	fprintf(stderr, "fuzz: %u cases (%u skipped as untranslatable)\n", cases, skipped);
	return 0;
	}
