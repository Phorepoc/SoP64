/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
 * The same calls, either straight (REF, the A32 build) or through the translator (the AArch64 build). */
#include <stdio.h>
#include <string.h>
#ifdef REF
unsigned f_sum(), f_max(), f_sgn(), f_mix(), f_strlen(), f_copy(), f_bits(), f_hsum();
typedef unsigned (*U3)(unsigned, unsigned, unsigned);
#define CALL(f, a, b, c) (((U3)(void*)f)((unsigned)(a), (unsigned)(b), (unsigned)(c)))
static char* low(unsigned n) { static char m[1 << 16]; (void)n; return m; }
#else
#include <sys/mman.h>
#include <vector>
#include "xlate.h"
#include "guest_fns.h"
static char* arena;
static char* low(unsigned n) { (void)n; return arena + 0x10000; }
// enter: guest r0-r2 = w0-w2, sp = a low stack, lr = the way back; the guest returns with bx lr
typedef unsigned (*Entry)(unsigned, unsigned, unsigned);
static Entry Xl(const unsigned* w, size_t n)
	{
	static unsigned at = 0x100;
	sop64::XlateResult r = sop64::TranslateA32(w, n, 0x8000);
	if (!r.error.empty()) { printf("xlate error at %#x: %s\n", r.errorAt, r.error.c_str()); return 0; }
	unsigned* c = (unsigned*)(arena + at * 4); unsigned* e = c;
	*c++ = 0xF81F0FFEu;			// str x30, [sp, #-16]!
	*c++ = 0x52800000u | (0xF000u << 5) | 13;	// movz w13, #0xF000 (the guest stack, in the arena)
	*c++ = 0x72A00000u | (((unsigned)(unsigned long)arena >> 16) << 5) | 13;	// movk w13, #arena>>16, lsl 16
	*c++ = 0x10000000u | ((3u >> 2) << 5 | 14) + 0;	/* placeholder, patched below */
	unsigned* adr = c - 1;
	*c++ = 0x14000000u | 3;			// b code (3 ahead)
	unsigned* back = c;
	*c++ = 0xF84107FEu;			// ldr x30, [sp], #16
	*c++ = 0xD65F03C0u;			// ret
	unsigned* code = c;
	*adr = 0x10000000u | (((unsigned)(back - adr)) << 5) | 14;	// adr x14, back
	memcpy(code, r.code.data(), r.code.size() * 4);
	at += 8 + r.code.size();
	__builtin___clear_cache((char*)e, (char*)(code + r.code.size()));
	return (Entry)e;
	}
#define CALL(f, a, b, c) (Xl(A32_##f, sizeof A32_##f / 4) ? Xl(A32_##f, sizeof A32_##f / 4)((unsigned)(unsigned long)(a), (unsigned)(unsigned long)(b), (unsigned)(unsigned long)(c)) : 0xDEAD)
#endif
int main()
	{
#ifndef REF
	arena = (char*)mmap((void*)0x10000000, 1 << 20, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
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
	return 0;
	}
