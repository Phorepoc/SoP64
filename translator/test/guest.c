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
