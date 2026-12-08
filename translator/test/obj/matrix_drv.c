/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
 * Guest side of the Mesa matrix check (objdiff.sh with math_m_matrix.c.o + u_math.c.o): f_run applies one seeded
 * sequence of matrix operations (load, multiply, rotate, translate, scale, frustum, ortho, viewport, analyse = the
 * inverse, transform_vector) and returns a hash of the raw matrix bytes (elements, inverse, flags, type). */
typedef unsigned u32;
typedef struct { _Alignas(16) float m[16]; _Alignas(16) float inv[16]; u32 flags; u32 type; u32 pad[2]; } GLmatrix;
void _math_matrix_ctr(GLmatrix*); void _math_matrix_mul_matrix(GLmatrix*, const GLmatrix*, const GLmatrix*);
void _math_matrix_mul_floats(GLmatrix*, const float*); void _math_matrix_loadf(GLmatrix*, const float*);
void _math_matrix_translate(GLmatrix*, float, float, float); void _math_matrix_rotate(GLmatrix*, float, float, float, float);
void _math_matrix_scale(GLmatrix*, float, float, float);
void _math_matrix_ortho(GLmatrix*, float, float, float, float, float, float);
void _math_matrix_frustum(GLmatrix*, float, float, float, float, float, float);
void _math_matrix_viewport(GLmatrix*, const float*, const float*, double); void _math_matrix_analyse(GLmatrix*);
void _math_matrix_copy(GLmatrix*, const GLmatrix*); void _mesa_transform_vector(float*, const float*, const float*);
/* the objects' imports: deterministic stand-ins (both runs use these, so they only have to be the same) */
float sinf(float x) { float x2 = x * x; return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42))); }
float cosf(float x) { float x2 = x * x; return 1 - x2 / 2 * (1 - x2 / 12 * (1 - x2 / 30)); }
void* memset(void* d, int c, u32 n) { unsigned char* p = d; while (n--) *p++ = (unsigned char)c; return d; }
double log2(double x) { return x; }
void call_once(void* f, void (*g)(void)) { (void)f; g(); }
void _util_cpu_detect_once(void) {}
char _util_cpu_caps_state[256];
static GLmatrix a, b, c;
static u32 rng;
static float F(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (float)(int)(rng % 2001u - 1000u) / 128.0f; }
static u32 hash;
static void H(const void* p, u32 n) { const unsigned char* q = p; while (n--) hash = hash * 33 + *q++; }
u32 f_run(u32 aOps, u32 aSeed, u32 aUnused)
	{
	(void)aUnused;
	rng = aSeed * 2654435761u + 7; hash = 0;
	_math_matrix_ctr(&a); _math_matrix_ctr(&b); _math_matrix_ctr(&c);
	float m[16], v[4], out[4];
	for (u32 i = 0; i < 16; i++) m[i] = F();
	/* aUnused = a stage to stop after (bisecting): 1 ctr, 2 the random floats, 3 loadf, 4 loadf + analyse */
	if (aUnused == 1) { H(&a, sizeof a); return hash; }
	if (aUnused == 2) { H(m, sizeof m); return hash; }
	if (aUnused >= 3) { _math_matrix_loadf(&a, m); if (aUnused == 4) _math_matrix_analyse(&a); H(&a, sizeof a); return hash; }
	for (u32 k = 0; k < 8; k++)
		{
		switch ((aOps >> (3 * k)) & 7)
			{
		case 0: _math_matrix_rotate(&a, F() * 10, F(), F(), F()); break;
		case 1: _math_matrix_translate(&a, F(), F(), F()); break;
		case 2: _math_matrix_scale(&a, F(), F(), F()); break;
		case 3: { float l = F(), t = F(); _math_matrix_frustum(&a, l, l + 2 + (rng & 7), t, t + 1 + (rng & 3), 1, 100); break; }
		case 4: { float l = F(), t = F(); _math_matrix_ortho(&a, l, l + 3, t, t + 5, -1, 1); break; }
		case 5: _math_matrix_loadf(&b, m); _math_matrix_mul_matrix(&c, &a, &b); _math_matrix_copy(&a, &c); break;
		case 6: _math_matrix_mul_floats(&a, m); break;
		default: { const float s[3] = {F(), F(), F()}, t[3] = {F(), F(), F()}; _math_matrix_viewport(&b, s, t, 65535.0); H(&b, sizeof b); break; }
			}
		_math_matrix_analyse(&a);
		H(&a, sizeof a);
		}
	for (u32 i = 0; i < 4; i++) v[i] = F();
	_mesa_transform_vector(out, v, a.m); H(out, sizeof out);
	return hash;
	}
