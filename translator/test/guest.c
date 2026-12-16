/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
 * Guest functions: compiled to A32 (-marm), run under qemu-arm for the reference and translated for the check. */
unsigned f_sum(const unsigned* a, unsigned n) { unsigned s = 0; while (n--) s += *a++; return s; }
unsigned f_max(unsigned a, unsigned b, unsigned c) { unsigned m = a > b ? a : b; return m > c ? m : c; }
int f_sgn(int a) { return a < 0 ? -1 : a > 0; }
unsigned f_mix(unsigned a, unsigned b) { return (a << 3) ^ (b >> 5) ^ (a & ~b) ^ (a * b + 7); }
unsigned f_strlen(const char* s) { const char* p = s; while (*p) p++; return p - s; }
void f_copy(unsigned* d, const unsigned* s, unsigned n) { while (n--) *d++ = *s++; }
unsigned f_bits(unsigned v) { unsigned c = 0; while (v) { c += v & 1; v >>= 1; } return c; }
int f_hsum(const short* a, unsigned n) { int s = 0; for (unsigned i = 0; i < n; i++) s += a[i]; return s; }
/* rung 2: calls (bl, bx lr / pop {pc}), recursion, a jump table (ldrls pc, [pc, rN, lsl #2]), literal pools */
static __attribute__((noinline)) unsigned sq(unsigned x) { return x * x; }
unsigned f_sumsq(unsigned a, unsigned b, unsigned c) { return sq(a) + sq(b) + sq(c); }
unsigned f_fib(unsigned n) { return n < 2 ? n : f_fib(n - 1) + f_fib(n - 2); }
unsigned f_sw(unsigned k, unsigned x)
	{
	switch (k) { case 0: return x + 0x12345678u; case 1: return x ^ 0xCAFEBABEu; case 2: return x * 3; case 3: return x >> 2;
	case 4: return ~x; case 5: return x - 0x0BADF00Du; case 6: return x | 0x80000001u; default: return 0xDEADBEEFu; }
	}
unsigned f_div(unsigned a, unsigned b) { unsigned q = 0; while (a >= b && b) { a -= b; q++; } return q; }
/* rung 3: long multiplies, LDRD/STRD, register-shifted operands, CLZ */
unsigned f_mul64(unsigned a, unsigned b) { unsigned long long p = (unsigned long long)a * b; return (unsigned)(p >> 32) ^ (unsigned)p; }
int f_smul64(int a, int b) { long long p = (long long)a * b; return (int)(p >> 32) + (int)p; }
unsigned f_mac64(unsigned a, unsigned b, unsigned c) { unsigned long long s = 0x123456789ull; s += (unsigned long long)a * b; s += (unsigned long long)c * c; return (unsigned)(s >> 7); }
unsigned f_ll(const unsigned long long* p, unsigned n) { unsigned long long s = 0; for (unsigned i = 0; i < n; i++) s += p[i] ^ (s << 1); return (unsigned)s ^ (unsigned)(s >> 32); }
unsigned f_vsh(unsigned a, unsigned s, unsigned b) { return (a << (s & 31)) + (b >> (s & 31)) + ((int)a >> (s & 31)) + (a << s); }
unsigned f_clz(unsigned a) { return a ? __builtin_clz(a) : 32; }
/* a Symbian EXE's first instruction ("tst pc, #0": Z set) after a compare: the logical S keeps its carry */
unsigned f_tstpc(unsigned a)
	{
#ifdef __thumb__
	return 1 | (a >= 5 ? 2 : 0);	/* (A32 only: the same result in C) */
#else
	unsigned r;
	__asm__ volatile("cmp %1, #5\n\ttst pc, #0\n\tmov %0, #0\n\torreq %0, %0, #1\n\torrcs %0, %0, #2" : "=&r"(r) : "r"(a) : "cc");
	return r;
#endif
	}
/* a computed branch: Thumb "add pc, rm" (GCC's Thumb-1 jump tables); the A32 build gives the same result in C */
unsigned f_addpc(unsigned a)
	{
#ifdef __thumb__
	unsigned r;
	__asm__ volatile(".syntax unified\n\tmovs %0, #3\n\tands %0, %1\n\tlsls %0, %0, #2\n\tadd pc, %0\n\tnop\n"
		"\tmovs %0, #10\n\tb 2f\n\tmovs %0, #20\n\tb 2f\n\tmovs %0, #30\n\tb 2f\n\tmovs %0, #40\n\tb 2f\n2:\n\t.syntax divided"
		: "=&l"(r) : "l"(a) : "cc");
	return r + (a >> 2);
#else
	return 10 * ((a & 3) + 1) + (a >> 2);
#endif
	}
/* (C = 1 before each: a zero amount keeps it) the shifter's carry of a register-shifted MOVS (k 0-3: LSL LSR ASR ROR) and of RRXS (k 4): value + carry */
unsigned f_shc(unsigned a, unsigned s, unsigned k)
	{
#ifdef __thumb__
	(void)s; (void)k; return a;
#else
	unsigned r, c;
	switch (k)
		{
	case 0: __asm__ volatile("cmp %3, %3\n\tmovs %0, %2, lsl %3\n\tmov %1, #0\n\tadc %1, %1, #0" : "=&r"(r), "=&r"(c) : "r"(a), "r"(s) : "cc"); break;
	case 1: __asm__ volatile("cmp %3, %3\n\tmovs %0, %2, lsr %3\n\tmov %1, #0\n\tadc %1, %1, #0" : "=&r"(r), "=&r"(c) : "r"(a), "r"(s) : "cc"); break;
	case 2: __asm__ volatile("cmp %3, %3\n\tmovs %0, %2, asr %3\n\tmov %1, #0\n\tadc %1, %1, #0" : "=&r"(r), "=&r"(c) : "r"(a), "r"(s) : "cc"); break;
	case 3: __asm__ volatile("cmp %3, %3\n\tmovs %0, %2, ror %3\n\tmov %1, #0\n\tadc %1, %1, #0" : "=&r"(r), "=&r"(c) : "r"(a), "r"(s) : "cc"); break;
	/* flag liveness: C read after a branch (kept); C overwritten on every path (N and Z only) */
	case 5: __asm__ volatile("cmp %3, %3\n\tmovs %0, %2, lsl #1\n\tbne 1f\n\tadd %0, %0, #1\n1:\tmov %1, #0\n\tadc %1, %1, #0" : "=&r"(r), "=&r"(c) : "r"(a), "r"(s) : "cc"); break;
	case 6: __asm__ volatile("movs %0, %2, lsl #1\n\tbne 1f\n\tadd %0, %0, #1\n1:\tcmp %0, %3\n\tmov %1, #0\n\tadc %1, %1, #0" : "=&r"(r), "=&r"(c) : "r"(a), "r"(s) : "cc"); break;
	default: __asm__ volatile("cmp %3, #1\n\tmovs %0, %2, rrx\n\tmov %1, #0\n\tadc %1, %1, #0" : "=&r"(r), "=&r"(c) : "r"(a), "r"(s) : "cc"); break;
		}
	return r * 2 + c;
#endif
	}
/* ARMv6/v7 integer forms (built with -march=armv7-a in the v7 pass): movw/movt, bit fields, extends, rev */
unsigned f_v7(unsigned a, unsigned b)
	{
	unsigned r = 0x12345678u + a;
	r ^= (a >> 7) & 0x1FF;					/* ubfx */
	r += (unsigned short)b + (signed char)a + (short)(b >> 8);	/* uxth, sxtb, sxth (rotated) */
	b = (b & ~0x3F0u) | ((a & 0x3F) << 4);			/* bfi */
	r += __builtin_bswap32(b) + ((int)(a << 3) >> 20);		/* rev, sbfx */
	return r ^ 0xDEADBEEFu;
	}
/* VFP (softfp: integer arguments, VFP inside) */
unsigned f_fp(unsigned a, unsigned b)
	{
	double x = (double)(int)a * 0.5 + (double)b / 3.0, y = x * x - (double)(int)b;
	float f = (float)x * 1.25f - (float)(int)a / 7.0f, g = f > 0 ? f : -f;
	if (y < x) y = -y;
	return (unsigned)(int)(y / 1024.0) ^ (unsigned)(int)g ^ (unsigned)(x > 1000.0) ^ ((unsigned)(int)(g * 3.0f) << 8);
	}
unsigned f_fsum(const float* p, unsigned n) { float s = 0; for (unsigned i = 0; i < n; i++) s += p[i] * p[i]; return (unsigned)(int)(s * 16.0f); }
unsigned f_dsum(const double* p, unsigned n) { double s = 0, m = 0; for (unsigned i = 0; i < n; i++) { s += p[i]; if (p[i] > m) m = p[i]; } return (unsigned)(int)(s * 8.0 + m); }
/* ARMv6K+ exclusives and barriers (ldrex / strex / dmb; the fallback elsewhere): an atomic add, a compare-and-swap */
unsigned f_atomic(unsigned* p, unsigned a, unsigned b)
	{
#if defined(__ARM_ARCH) && __ARM_ARCH >= 7 && !defined(__thumb__)
	unsigned old = __atomic_fetch_add(p, a, __ATOMIC_SEQ_CST);
	unsigned e = old + a;
	const int ok = __atomic_compare_exchange_n(p, &e, e ^ b, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	const int bad = __atomic_compare_exchange_n(p, &old, 7, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	unsigned char* c = (unsigned char*)p; __atomic_fetch_add(c, 3, __ATOMIC_SEQ_CST);
	unsigned short* h = (unsigned short*)p; __atomic_fetch_xor(h + 1, 0x5A5A, __ATOMIC_SEQ_CST);
	return *p ^ (ok << 1) ^ bad ^ old;
#else
	unsigned old = *p, e = old + a; *p = e ^ b;
	((unsigned char*)p)[0] += 3; ((unsigned short*)p)[1] ^= 0x5A5A;
	return *p ^ 2 ^ (e == old ? 1 : 0) ^ old;
#endif
	}
/* the ARMv5TE halfword multiplies (smulbb / smultb / smlabt / smulwb / smlawt / smlalbb) */
unsigned f_dsp(unsigned a, unsigned b, unsigned c)
	{
#if defined(__ARM_ARCH) && __ARM_ARCH >= 5 && !defined(__thumb__)
	int r, t, u, v, w;
	long long acc = ((long long)c << 32) | b;
	__asm__("smulbb %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
	__asm__("smultb %0, %1, %2" : "=r"(t) : "r"(a), "r"(c));
	__asm__("smlabt %0, %1, %2, %3" : "=r"(u) : "r"(b), "r"(c), "r"(a));
	__asm__("smulwb %0, %1, %2" : "=r"(v) : "r"(a), "r"(b));
	__asm__("smlawt %0, %1, %2, %3" : "=r"(w) : "r"(c), "r"(a), "r"(b));
	__asm__("smlaltb %Q0, %R0, %1, %2" : "+r"(acc) : "r"(a), "r"(c));
	return (unsigned)(r ^ (t << 1) ^ (u << 2) ^ (v << 3) ^ (w << 4)) ^ (unsigned)acc ^ (unsigned)(acc >> 32);
#else
	int r = (short)a * (short)b, t = (short)(a >> 16) * (short)c, u = (short)b * (short)(c >> 16) + (int)a;
	int v = (int)(((long long)(int)a * (short)b) >> 16), w = (int)(((long long)(int)c * (short)(a >> 16)) >> 16) + (int)b;
	long long acc = (long long)(((unsigned long long)c << 32) | b) + (long long)((short)(a >> 16) * (short)c);
	return (unsigned)(r ^ (t << 1) ^ (u << 2) ^ (v << 3) ^ (w << 4)) ^ (unsigned)acc ^ (unsigned)(acc >> 32);
#endif
	}
/* VMOV between two core registers and two singles (an even and an odd pair) */
unsigned f_vmov2(unsigned a, unsigned b, unsigned c)
	{
#if !defined(__thumb__)
	unsigned r, t, u, v;
	__asm__ volatile("vmov s2, s3, %4, %5\n\tvmov s5, s6, %6, %4\n\tvadd.f32 s2, s2, s6\n\tvmov %0, %1, s2, s3\n\tvmov %2, %3, s5, s6"
		: "=&r"(r), "=&r"(t), "=&r"(u), "=&r"(v) : "r"(a), "r"(b), "r"(c) : "s2", "s3", "s5", "s6");
	return r ^ (t << 1) ^ (u << 2) ^ (v << 3);
#else
	(void)c; return a ^ b;
#endif
	}
/* the ARMv6 parallel add / subtract: k selects one of 18 */
unsigned f_par(unsigned a, unsigned b, unsigned k)
	{
#if defined(__ARM_ARCH) && __ARM_ARCH >= 6 && !defined(__thumb__)
	unsigned r;
#define P(i, ins) case i: __asm__(ins " %0, %1, %2" : "=r"(r) : "r"(a), "r"(b)); break;
	switch (k)
		{
		P(0, "sadd16") P(1, "ssub16") P(2, "sasx") P(3, "ssax") P(4, "sadd8") P(5, "ssub8")
		P(6, "qadd16") P(7, "qsub8") P(8, "qasx") P(9, "uqadd8") P(10, "uqsub16") P(11, "uqsax")
		P(12, "shadd16") P(13, "shsub8") P(14, "shsax") P(15, "uhadd16") P(16, "uhsub8") P(17, "uhasx")
		default: r = 0;
		}
#undef P
	return r;
#else
	return a ^ b ^ k;
#endif
	}

/* GE: each modular parallel op sets the APSR GE bits; SEL picks bytes by them */
unsigned f_sel(unsigned a, unsigned b, unsigned k)
	{
#if defined(__ARM_ARCH) && __ARM_ARCH >= 6 && !defined(__thumb__)
	unsigned r, s;
#define P(i, ins) case i: __asm__(ins " %0, %2, %3; sel %1, %2, %3" : "=&r"(r), "=&r"(s) : "r"(a), "r"(b)); break;
	switch (k)
		{
		P(0, "sadd16") P(1, "ssub16") P(2, "sasx") P(3, "ssax") P(4, "sadd8") P(5, "ssub8")
		P(6, "uadd16") P(7, "usub16") P(8, "uasx") P(9, "usax") P(10, "uadd8") P(11, "usub8")
		default: r = s = 0;
		}
#undef P
	return r ^ (s * 3u);
#else
	return a ^ b ^ k;
#endif
	}

/* LDM with its base in the register list (no writeback: the base loads its memory word, every load uses the old base),
   first, in the middle and last; STM storing its own base (the value before the store). GCC's struct copies emit these. */
#if !defined(__thumb__)
__attribute__((naked)) unsigned f_ldmb0(const unsigned* p, unsigned x, unsigned y)
{ __asm__("ldm r0, {r0, r1, r2, r3}\n add r0, r0, r1\n eor r0, r0, r2, lsl #3\n add r0, r0, r3, lsl #7\n bx lr"); }
__attribute__((naked)) unsigned f_ldmb2(unsigned x, unsigned y, const unsigned* p)
{ __asm__("ldm r2, {r0, r1, r2, r3}\n add r0, r0, r1\n eor r0, r0, r2, lsl #3\n add r0, r0, r3, lsl #7\n bx lr"); }
__attribute__((naked)) unsigned f_ldmb3(unsigned x, unsigned y, const unsigned* p)
{ __asm__("mov r3, r2\n ldmib r3, {r0, r1, r2, r3}\n add r0, r0, r1\n eor r0, r0, r2, lsl #3\n add r0, r0, r3, lsl #7\n bx lr"); }
__attribute__((naked)) unsigned f_stmb(unsigned* p, unsigned x, unsigned y)
{ __asm__("push {r4}\n mov r4, r0\n mov r3, #77\n stm r0, {r0, r1, r2, r3}\n ldr r0, [r4]\n sub r0, r0, r4\n ldr r1, [r4, #4]\n add r0, r0, r1\n ldr r1, [r4, #12]\n add r0, r0, r1\n pop {r4}\n bx lr"); }
#else	/* Thumb-1 has no LDMIB and no shifted operands: the same results in C (the Thumb guest still runs them) */
unsigned f_ldmb0(const unsigned* p, unsigned x, unsigned y)
{ return ((p[0] + p[1]) ^ (p[2] << 3)) + (p[3] << 7); }
unsigned f_ldmb2(unsigned x, unsigned y, const unsigned* p)
{ return ((p[0] + p[1]) ^ (p[2] << 3)) + (p[3] << 7); }
unsigned f_ldmb3(unsigned x, unsigned y, const unsigned* p)
{ return ((p[1] + p[2]) ^ (p[3] << 3)) + (p[4] << 7); }
unsigned f_stmb(unsigned* p, unsigned x, unsigned y)
{ p[0] = (unsigned)p; p[1] = x; p[2] = y; p[3] = 77; return p[0] - (unsigned)p + p[1] + p[3]; }
#endif
