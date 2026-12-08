/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
 * Guest side of the Mesa paletted-texture check (objdiff.sh): stubs for what main_texcompress_cpal.c.o imports
 * (malloc / free / memcpy, the GL context, glPixelStorei, glTexImage2D) and f_run, which decodes one paletted image
 * and returns a hash of every level glTexImage2D received. Built -fno-builtin: no library calls of its own. */
typedef unsigned u32;
void _mesa_cpal_compressed_teximage2d(u32 target, int level, u32 internalFormat, int width, int height, const void* palette);
static unsigned char heap[1 << 20];
static u32 heapUsed;
static u32 ctx[131072];				/* every int field = 4: ctx->Unpack.Alignment (+0x71458) = 4 */
static u32* ctxSlot = ctx;
static unsigned char src[65536];
static u32 hash;
void* malloc(u32 n) { void* p = heap + heapUsed; heapUsed = (heapUsed + n + 7) & ~7u; return p; }
void free(void* p) { (void)p; }
void* memcpy(void* d, const void* s, u32 n) { unsigned char* a = d; const unsigned char* b = s; while (n--) *a++ = *b++; return d; }
int raise(int sig) { (void)sig; return 0; }			/* libgcc's division by zero */
void* sym_glapi_context(void) { return &ctxSlot; }	/* GET_CURRENT_CONTEXT: the slot holding the context */
void _mesa_PixelStorei(u32 pname, int param) { hash = hash * 31 + pname * 7 + (u32)param; }
void _mesa_TexImage2D(u32 target, int level, int ifmt, int w, int h, int border, u32 fmt, u32 type, const void* pixels)
	{
	const u32 bpp = type == 0x1401 ? (fmt == 0x1907 ? 3 : 4) : 2;
	const unsigned char* p = pixels;
	hash = hash * 31 + target + (u32)level * 3 + (u32)ifmt * 5 + (u32)w * 7 + (u32)h * 11 + (u32)border + fmt * 13 + type * 17;
	for (u32 i = 0; i < (u32)w * (u32)h * bpp; i++) hash = hash * 33 + p[i];
	}
u32 f_run(u32 aFormat, u32 aSize, u32 aSeed)
	{
	const int w = (int)(aSize & 0xFFFF), h = (int)(aSize >> 16), level = (int)(aSeed & 3) ? -(int)(aSeed & 3) : 0;
	u32 x = aSeed * 2654435761u + 1;
	for (u32 i = 0; i < sizeof src; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; src[i] = (unsigned char)x; }
	for (u32 i = 0; i < 131072; i++) ctx[i] = 4;
	heapUsed = 0; hash = 0;
	_mesa_cpal_compressed_teximage2d(0x0DE1, level, aFormat, w, h, src);
	return hash;
	}
