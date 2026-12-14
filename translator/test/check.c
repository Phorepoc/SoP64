/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
 * The same calls, either straight (REF, the A32 build) or through the translator (the AArch64 build). */
#include <stdio.h>
#include <string.h>
#ifdef REF
unsigned f_sum(), f_max(), f_sgn(), f_mix(), f_strlen(), f_copy(), f_bits(), f_hsum(), f_sumsq(), f_fib(), f_sw(), f_div(), f_mul64(), f_smul64(), f_mac64(), f_ll(), f_vsh(), f_clz(), f_tstpc(), f_addpc(), f_shc(), f_v7(), f_fp(), f_fsum(), f_dsum(), f_atomic(), f_dsp(), f_vmov2(), f_par(), f_sel(), f_ldmb0(), f_ldmb2(), f_ldmb3(), f_stmb();
typedef unsigned (*U3)(unsigned, unsigned, unsigned);
#define CALL(f, a, b, c) (((U3)(void*)f)((unsigned)(a), (unsigned)(b), (unsigned)(c)))
static char* low(unsigned n) { static char m[1 << 16]; (void)n; return m; }
#else
#include <sys/mman.h>
#include <signal.h>
#include <ucontext.h>
#include <stdlib.h>
static void OnTrap(int, siginfo_t*, void* uc)
	{
	const unsigned long pc = ((ucontext_t*)uc)->uc_mcontext.pc;
	fprintf(stderr, "trap at host %#lx: guest word %u\n", pc, (*(unsigned*)pc >> 5) & 0xFFFF);
	exit(2);
	}
#include <vector>
#include "xlate.h"
#include "guest_fns.h"
static char* arena;
static char* low(unsigned n) { (void)n; return arena + 0x10000; }
// The section is translated both ways (A32 and, for a Thumb guest, Thumb): a translation that leaves its section (a
// call between A32 and Thumb code) comes back here with w16 = the guest target and is re-entered through these tables
// of host addresses (the kernel's dispatch miss does the same).
static sop64::XlateResult xa, xt;
static unsigned long* tabA;			// guest word i -> its A32 translation
static unsigned long* tabT;			// guest halfword i -> its Thumb translation
static unsigned Mov32(unsigned*& p, unsigned r, unsigned long v)
	{
	*p++ = 0x52800000u | ((v & 0xFFFF) << 5) | r; *p++ = 0x72A00000u | (((v >> 16) & 0xFFFF) << 5) | r;
	return 0;
	}
// enter guest offset aOff (Thumb code for a Thumb guest): r0-r2 = w0-w2, sp = a low stack, lr = 0xFFFFFFFC (= done)
static unsigned Enter(unsigned aOff, unsigned a, unsigned b, unsigned c)
	{
	unsigned* t = (unsigned*)(arena + 0x80000);
#ifdef GUEST_THUMB
	const unsigned long target = tabT[aOff / 2];
#else
	const unsigned long target = tabA[aOff / 4];
#endif
	const unsigned sp = (unsigned)(unsigned long)arena + 0xF000;
	unsigned* p = t;
	*p++ = 0xF81F0FFEu;					// str x30, [sp, #-16]!
	Mov32(p, 13, sp);
	*p++ = 0x12800000u | (3u << 5) | 14;			// movn w14, #3 (0xFFFFFFFC)
	Mov32(p, 16, target);
	unsigned* loop = p;
	*p++ = 0xD63F0200u;					// blr x16 (back with w16 = the guest target)
	*p++ = 0x12800000u | (3u << 5) | 17;			// movn w17, #3
	*p++ = 0x6B000000u | (17u << 16) | (16u << 5) | 31;	// cmp w16, w17
	unsigned* done = p; *p++ = 0x54000000u;			// b.eq done
	Mov32(p, 17, TEXT_BASE);
	*p++ = 0x4B000000u | (17u << 16) | (16u << 5) | 16;	// sub w16, w16, w17
	unsigned* thumb = p; *p++ = 0x37000000u | 16;		// tbnz w16, #0, thumb
	Mov32(p, 17, (unsigned long)tabA);
	*p++ = 0x8B000000u | (16u << 16) | (1u << 10) | (17u << 5) | 17;	// add x17, x17, x16, lsl #1 (8 bytes a word)
	*p++ = 0xF9400000u | (17u << 5) | 16;			// ldr x16, [x17]
	*p = 0x14000000u | ((unsigned)(loop - p) & 0x3FFFFFF); p++;	// b loop
	*thumb |= ((unsigned)(p - thumb) & 0x3FFF) << 5;
	*p++ = 0x51000400u | (16u << 5) | 16;			// sub w16, w16, #1
	Mov32(p, 17, (unsigned long)tabT);
	*p++ = 0x8B000000u | (16u << 16) | (2u << 10) | (17u << 5) | 17;	// add x17, x17, x16, lsl #2 (8 bytes a halfword)
	*p++ = 0xF9400000u | (17u << 5) | 16;			// ldr x16, [x17]
	*p = 0x14000000u | ((unsigned)(loop - p) & 0x3FFFFFF); p++;	// b loop
	*done |= ((unsigned)(p - done) & 0x7FFFF) << 5;
	*p++ = 0xF84107FEu;					// ldr x30, [sp], #16
	*p++ = 0xD65F03C0u;					// ret
	__builtin___clear_cache((char*)t, (char*)p);
	return ((unsigned (*)(unsigned, unsigned, unsigned))(void*)t)(a, b, c);
	}
#define CALL(f, a, b, c) Enter(OFF_##f, (unsigned)(unsigned long)(a), (unsigned)(unsigned long)(b), (unsigned)(unsigned long)(c))
#endif
int main()
	{
#ifndef REF
	struct sigaction sa = {}; sa.sa_sigaction = OnTrap; sa.sa_flags = SA_SIGINFO; sigaction(SIGTRAP, &sa, 0);
	arena = (char*)mmap((void*)0x10000000, 1 << 20, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	char* g = (char*)mmap((void*)(unsigned long)TEXT_BASE, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	memcpy(g, TEXT, sizeof TEXT);				// the guest section at its own address (literal pools)
	// the layout: data 0x10000, A32 code 0x20000, Thumb code 0x40000, the stub 0x80000, the tables 0x90000 / 0xA0000
	xa = sop64::TranslateA32(TEXT, sizeof TEXT / 4, TEXT_BASE);
	fprintf(stderr, "translated %zu words -> %zu, %zu traps (first: %s at %#x)\n", sizeof TEXT / 4, xa.code.size(), xa.untranslated, xa.error.c_str(), xa.errorAt);
	unsigned* ca = (unsigned*)(arena + 0x20000); memcpy(ca, xa.code.data(), xa.code.size() * 4);
	tabA = (unsigned long*)(arena + 0x90000);
	for (size_t i = 0; i < xa.entry.size(); i++) tabA[i] = (unsigned long)ca + xa.entry[i];
	__builtin___clear_cache((char*)ca, (char*)(ca + xa.code.size()));
#ifdef GUEST_THUMB
	xt = sop64::TranslateT32((const uint16_t*)TEXT, sizeof TEXT / 2, TEXT_BASE);
	fprintf(stderr, "Thumb: %zu halfwords -> %zu, %zu traps (first: %s at %#x)\n", sizeof TEXT / 2, xt.code.size(), xt.untranslated, xt.error.c_str(), xt.errorAt);
	unsigned* ct = (unsigned*)(arena + 0x40000); memcpy(ct, xt.code.data(), xt.code.size() * 4);
	tabT = (unsigned long*)(arena + 0xA0000);
	for (size_t i = 0; i < xt.entry.size(); i++) tabT[i] = (unsigned long)ct + xt.entry[i];
	__builtin___clear_cache((char*)ct, (char*)(ct + xt.code.size()));
#endif
#endif
	unsigned* v = (unsigned*)low(0); for (unsigned i = 0; i < 64; i++) v[i] = i * 2654435761u;
	char* s = (char*)(v + 64); strcpy(s, "SoP64 translates A32");
	short* h = (short*)(s + 32); for (int i = 0; i < 16; i++) h[i] = (short)(i * 3000 - 20000);
	unsigned* d = (unsigned*)(s + 128);
	unsigned xs[] = {0, 1, 7, 0x80000000u, 0xFFFFFFFFu, 12345, 0x7FFFFFFFu};
	for (unsigned i = 0; i < 7; i++) for (unsigned j = 0; j < 7; j++)
		{
		printf("max %u %u = %u\n", i, j, CALL(f_max, xs[i], xs[j], xs[(i + j) % 7]));
		printf("mix %u %u = %u\n", i, j, CALL(f_mix, xs[i], xs[j], 0));
		}
	for (unsigned i = 0; i < 7; i++) printf("sgn %u = %u bits %u\n", i, CALL(f_sgn, xs[i], 0, 0), CALL(f_bits, xs[i], 0, 0));
	printf("sum = %u\n", CALL(f_sum, v, 64, 0));
	printf("ldmb0 = %u\n", CALL(f_ldmb0, v, 1, 2));
	printf("ldmb2 = %u\n", CALL(f_ldmb2, 1, 2, v));
	printf("ldmb3 = %u\n", CALL(f_ldmb3, 1, 2, v));
	printf("stmb = %u\n", CALL(f_stmb, d + 40, 5, 6));
	printf("strlen = %u\n", CALL(f_strlen, s, 0, 0));
	CALL(f_copy, d, v, 20); printf("copy = %u %u\n", d[0], d[19]);
	printf("hsum = %u\n", CALL(f_hsum, h, 16, 0));
	for (unsigned i = 0; i < 7; i++) printf("sumsq %u = %u\n", i, CALL(f_sumsq, xs[i], i, 300));
	for (unsigned i = 0; i < 20; i++) printf("fib %u = %u\n", i, CALL(f_fib, i, 0, 0));
	for (unsigned k = 0; k < 9; k++) for (unsigned i = 0; i < 7; i++) printf("sw %u %u = %u\n", k, i, CALL(f_sw, k, xs[i], 0));
	for (unsigned i = 0; i < 7; i++) printf("div %u = %u\n", i, CALL(f_div, 1000000 + i * 77777, i + 3, 0));
	for (unsigned i = 0; i < 7; i++) for (unsigned j = 0; j < 7; j++)
		printf("m64 %u %u = %u %u %u %u\n", i, j, CALL(f_mul64, xs[i], xs[j], 0), CALL(f_smul64, xs[i], xs[j], 0), CALL(f_mac64, xs[i], xs[j], xs[(i * j) % 7]), CALL(f_vsh, xs[i], j * 9, xs[j]));
	for (unsigned i = 0; i < 7; i++) printf("clz %u = %u\n", i, CALL(f_clz, xs[i], 0, 0));
	for (unsigned i = 0; i < 7; i++) printf("tstpc %u = %u\n", i, CALL(f_tstpc, xs[i], 0, 0));
	for (unsigned i = 0; i < 12; i++) printf("addpc %u = %u\n", i, CALL(f_addpc, i, 0, 0));
	for (unsigned k = 0; k < 7; k++) for (unsigned i = 0; i < 7; i++) for (unsigned s = 0; s < 70; s += 7) printf("shc %u %u %u = %u\n", k, i, s, CALL(f_shc, xs[i], s + (s > 60 ? 190 : 0), k));
	printf("ll = %u\n", CALL(f_ll, v, 16, 0));
	for (unsigned i = 0; i < 7; i++) for (unsigned j = 0; j < 7; j++) printf("v7 %u %u = %u\n", i, j, CALL(f_v7, xs[i], xs[j], 0));
	{ float* fp = (float*)(d + 64); double* dp = (double*)(d + 128); for (int i = 0; i < 16; i++) { fp[i] = i * 1.5f - 7.25f; dp[i] = i * i * 0.125 - 3.0; }
	for (unsigned i = 0; i < 7; i++) for (unsigned j = 0; j < 7; j++) printf("fp %u %u = %u\n", i, j, CALL(f_fp, xs[i] % 100000, xs[j] % 77777, 0));
	printf("fsum = %u dsum = %u\n", CALL(f_fsum, fp, 16, 0), CALL(f_dsum, dp, 16, 0)); }
	{ unsigned* ap = (unsigned*)(s + 2048); for (unsigned i = 0; i < 7; i++) for (unsigned j = 0; j < 7; j++) { *ap = xs[i]; unsigned r = CALL(f_atomic, ap, xs[j], i * 77 + j); printf("atomic %u %u = %u %u\n", i, j, r, *ap); } }
	for (unsigned i = 0; i < 7; i++) for (unsigned j = 0; j < 7; j++) printf("dsp %u %u = %u\n", i, j, CALL(f_dsp, xs[i], xs[j], xs[(i + 3 * j) % 7] ^ 0x8001u));
	{ static const unsigned fx[7] = { 0x3F800000u, 0x40490FDBu, 0xC1200000u, 0x7F7FFFFFu, 0u, 0x3EAAAAABu, 0x42C80000u }; for (unsigned i = 0; i < 7; i++) for (unsigned j = 0; j < 7; j++) printf("vmov2 %u %u = %u\n", i, j, CALL(f_vmov2, fx[i], fx[j], fx[(i + j) % 7])); }
	for (unsigned k = 0; k < 18; k++) for (unsigned i = 0; i < 7; i++) for (unsigned j = 0; j < 7; j++) printf("par %u %u %u = %u\n", k, i, j, CALL(f_par, xs[i] ^ (j * 0x8001A5u), xs[j] + 0x7F80FF7Fu * i, k));
	for (unsigned k = 0; k < 12; k++) for (unsigned i = 0; i < 7; i++) for (unsigned j = 0; j < 7; j++) printf("sel %u %u %u = %u\n", k, i, j, CALL(f_sel, xs[i] ^ (j * 0x80017Fu), xs[j] + 0x7F80FF7Fu * i, k));
	return 0;
	}
