/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
 * objdiff.sh's two runners of a linked guest image: REF calls f_run natively (an A32 static executable); otherwise
 * the flat image (objdiff.sh: blob.h, at TEXT_BASE) is translated whole and f_run entered through the translation. */
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
typedef unsigned u32;
#ifdef REF
u32 f_run(u32, u32, u32);
#define RUN(a, b, c) f_run(a, b, c)
#else
#include "xlate.h"
#include "blob.h"
#include <signal.h>
#include <ucontext.h>
#include <stdlib.h>
static unsigned long* tab;
static unsigned* gCode;
static const sop64::XlateResult* gX;
static void OnFault(int, siginfo_t* aI, void* aC)
	{
	const ucontext_t* u = (const ucontext_t*)aC;
	const unsigned long pc = u->uc_mcontext.pc;
	fprintf(stderr, "fault at %p, host pc %#lx (translation +%#lx), w13 %#x w14 %#x w16 %#x\n", aI->si_addr, pc,
		pc - (unsigned long)gCode, (unsigned)u->uc_mcontext.regs[13], (unsigned)u->uc_mcontext.regs[14], (unsigned)u->uc_mcontext.regs[16]);
	const size_t off = (pc - (unsigned long)gCode) / 4;
	FILE* f = fopen("/tmp/xo/fault.bin", "wb");				/* the host code around the fault, for objdump */
	if (f && off >= 24) { fwrite(gCode + off - 24, 4, 32, f); fclose(f); }
	size_t best = 0;
	for (size_t i = 0; i < gX->entry.size(); i++) if (gX->entry[i] <= off && gX->entry[i] >= gX->entry[best]) best = i;
	fprintf(stderr, "guest %#x (word %08x); r0-r3 %#x %#x %#x %#x\n", TEXT_BASE + 4 * (unsigned)best, BLOB[best],
		(unsigned)u->uc_mcontext.regs[0], (unsigned)u->uc_mcontext.regs[1], (unsigned)u->uc_mcontext.regs[2], (unsigned)u->uc_mcontext.regs[3]);
	exit(3);
	}
static char* arena;
static void Mov32(unsigned*& p, unsigned r, unsigned long v)
	{ *p++ = 0x52800000u | ((v & 0xFFFF) << 5) | r; *p++ = 0x72A00000u | (((v >> 16) & 0xFFFF) << 5) | r; }
/* enter guest offset aOff: r0-r2 = the arguments, sp = a stack in the arena, lr = 0xFFFFFFFC (= done); a jump out of
   the translation (w16 = the target, all inside the image) is re-entered through the table */
static u32 Run(u32 aOff, u32 a, u32 b, u32 c)
	{
	unsigned* t = (unsigned*)(arena + 0x80000);
	unsigned* p = t;
	*p++ = 0xF81F0FFEu;						/* str x30, [sp, #-16]! */
	*p++ = 0x6DBF27E8u; *p++ = 0x6DBF2FEAu; *p++ = 0x6DBF37ECu; *p++ = 0x6DBF3FEEu;	/* d8-d15 */
	Mov32(p, 13, (unsigned long)arena + 0x7F000);
	*p++ = 0x12800000u | (3u << 5) | 14;				/* movn w14, #3 */
	Mov32(p, 16, tab[aOff / 4]);
	unsigned* loop = p;
	*p++ = 0xD63F0200u;						/* blr x16 */
	*p++ = 0x12800000u | (3u << 5) | 17;				/* movn w17, #3 */
	*p++ = 0x6B000000u | (17u << 16) | (16u << 5) | 31;		/* cmp w16, w17 */
	unsigned* done = p; *p++ = 0x54000000u;				/* b.eq done */
	Mov32(p, 17, TEXT_BASE);
	*p++ = 0x4B000000u | (17u << 16) | (16u << 5) | 16;		/* sub w16, w16, w17 */
	Mov32(p, 17, (unsigned long)tab);
	*p++ = 0x8B000000u | (16u << 16) | (1u << 10) | (17u << 5) | 17;	/* add x17, x17, x16, lsl #1 */
	*p++ = 0xF9400000u | (17u << 5) | 16;				/* ldr x16, [x17] */
	*p = 0x14000000u | ((unsigned)(loop - p) & 0x3FFFFFF); p++;	/* b loop */
	*done |= ((unsigned)(p - done) & 0x7FFFF) << 5;
	*p++ = 0x6CC13FEEu; *p++ = 0x6CC137ECu; *p++ = 0x6CC12FEAu; *p++ = 0x6CC127E8u;
	*p++ = 0xF84107FEu; *p++ = 0xD65F03C0u;				/* ldr x30, [sp], #16; ret */
	__builtin___clear_cache((char*)t, (char*)p);
	return ((u32 (*)(u32, u32, u32))(void*)t)(a, b, c);
	}
#define RUN(a, b, c) Run(OFF_RUN, a, b, c)
#endif
int main()
	{
#ifndef REF
	char* g = (char*)mmap((void*)(unsigned long)TEXT_BASE, IMAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	memcpy(g, BLOB, sizeof BLOB);					/* the rest (.bss) stays zero */
	arena = (char*)mmap((void*)0x10000000, 1 << 20, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	const sop64::XlateResult x = sop64::TranslateA32((const unsigned*)BLOB, sizeof BLOB / 4, TEXT_BASE);
	fprintf(stderr, "translated %zu words -> %zu, %zu traps (first: %s at %#x)\n", sizeof BLOB / 4, x.code.size(), x.untranslated,
		x.error.c_str(), x.errorAt);
	unsigned* code = (unsigned*)mmap((void*)0x11000000, x.code.size() * 4, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);	/* below 4 GB: Run loads 32-bit addresses */
	memcpy(code, x.code.data(), x.code.size() * 4);
	gCode = code; gX = &x;
	struct sigaction sa = {}; sa.sa_sigaction = OnFault; sa.sa_flags = SA_SIGINFO; sigaction(SIGSEGV, &sa, 0);
	__builtin___clear_cache((char*)code, (char*)(code + x.code.size()));
	tab = (unsigned long*)mmap((void*)0x18000000, x.entry.size() * 8, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	for (size_t i = 0; i < x.entry.size(); i++) tab[i] = (unsigned long)code + x.entry[i];
#endif
#ifdef CASES	/* the driver's own case list: CASES(RUN) expands to its loop */
	CASES(RUN)
#else
	static const u32 sizes[] = {0x00010001, 0x00020002, 0x00030005, 0x00080008, 0x00100010, 0x00070020, 0x00400040, 0x00210011};
	for (u32 f = 0x8B90; f <= 0x8B99; f++)
		for (u32 s = 0; s < 8; s++)
			for (u32 seed = 0; seed < 4; seed++)
				printf("%04x %08x %u = %08x\n", f, sizes[s], seed, RUN(f, sizes[s], seed));
#endif
	return 0;
	}
