/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
 * The same calls, either straight (REF, the A32 build) or through the translator (the AArch64 build). */
#include <stdio.h>
#include <string.h>
#ifdef REF
unsigned f_sum(), f_max(), f_sgn(), f_mix(), f_strlen(), f_copy(), f_bits(), f_hsum(), f_sumsq(), f_fib(), f_sw(), f_div(), f_mul64(), f_smul64(), f_mac64(), f_ll(), f_vsh(), f_clz(), f_tstpc(), f_v7(), f_fp(), f_fsum(), f_dsum();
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
static unsigned* xcode;
static sop64::XlateResult xr;
// enter guest word aOff: r0-r2 = w0-w2, sp = a low stack, lr = an address outside the section (= back to the host)
static unsigned Enter(unsigned aOff, unsigned a, unsigned b, unsigned c)
	{
	unsigned* t = (unsigned*)(arena + 0x80000);
	const unsigned long target = (unsigned long)xcode + xr.entry[aOff / 4];
	const unsigned sp = (unsigned)(unsigned long)arena + 0xF000;
	unsigned* p = t;
	*p++ = 0xF81F0FFEu;					// str x30, [sp, #-16]!
	*p++ = 0x52800000u | ((sp & 0xFFFF) << 5) | 13; *p++ = 0x72A00000u | ((sp >> 16) << 5) | 13;
	*p++ = 0x12800000u | (3u << 5) | 14;			// movn w14, #3 (0xFFFFFFFC)
	*p++ = 0x52800000u | ((target & 0xFFFF) << 5) | 16; *p++ = 0x72A00000u | (((target >> 16) & 0xFFFF) << 5) | 16;
	*p++ = 0xD63F0200u;					// blr x16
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
	xr = sop64::TranslateA32(TEXT, sizeof TEXT / 4, TEXT_BASE);
	fprintf(stderr, "translated %zu words -> %zu, %zu traps (first: %s at %#x)\n", sizeof TEXT / 4, xr.code.size(), xr.untranslated, xr.error.c_str(), xr.errorAt);
	xcode = (unsigned*)(arena + 0x40000); memcpy(xcode, xr.code.data(), xr.code.size() * 4);
	__builtin___clear_cache((char*)xcode, (char*)(xcode + xr.code.size()));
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
	printf("ll = %u\n", CALL(f_ll, v, 16, 0));
	for (unsigned i = 0; i < 7; i++) for (unsigned j = 0; j < 7; j++) printf("v7 %u %u = %u\n", i, j, CALL(f_v7, xs[i], xs[j], 0));
	{ float* fp = (float*)(d + 64); double* dp = (double*)(d + 128); for (int i = 0; i < 16; i++) { fp[i] = i * 1.5f - 7.25f; dp[i] = i * i * 0.125 - 3.0; }
	for (unsigned i = 0; i < 7; i++) for (unsigned j = 0; j < 7; j++) printf("fp %u %u = %u\n", i, j, CALL(f_fp, xs[i] % 100000, xs[j] % 77777, 0));
	printf("fsum = %u dsum = %u\n", CALL(f_fsum, fp, 16, 0), CALL(f_dsum, dp, 16, 0)); }
	return 0;
	}
