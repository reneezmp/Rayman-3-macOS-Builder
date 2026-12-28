/* SSE and SSE2 for generated code. a = destination as it was, b = source; the result is the whole new destination.
 * The arithmetic is the Mac's own, single and double precision: the same bits on both chips, except the sign of a NaN.
 * Not modelled: the rounding modes of + - * / (only conversions to whole numbers obey them), flushing of tiny numbers to zero, traps. */
#ifndef PK_SSE_H
#define PK_SSE_H
typedef float V4F __attribute__((vector_size(16))); typedef double V2D __attribute__((vector_size(16)));
typedef i32 V4I __attribute__((vector_size(16))); typedef i64 V2Q __attribute__((vector_size(16)));
typedef union { float f[4]; double d[2]; u32 u[4]; i32 i[4]; u64 q[2]; u16 W[8]; i16 w[8]; u8 B[16]; i8 b[16]; V4F vf; V2D vd; V4I vi; V2Q vq; } XM;

/* where a source comes from: only as many bytes as the instruction reads. The rest is zero */
static inline XM pk_x32(u32 v) { XM x = {.q = {v, 0}}; return x; }
static inline XM pk_x64(u64 v) { XM x = {.q = {v, 0}}; return x; }

#define XOP(name, ...) static inline XM xm_##name(XM a, XM b) { XM o = a; __VA_ARGS__; return o; }
/* one operation in its four shapes: all four floats, both doubles, only the lowest float, only the lowest double */
#define XARITH(name, op) XOP(name##ps, o.vf = a.vf op b.vf) XOP(name##pd, o.vd = a.vd op b.vd) XOP(name##ss, o.f[0] = a.f[0] op b.f[0]) XOP(name##sd, o.d[0] = a.d[0] op b.d[0])
XARITH(add, +) XARITH(sub, -) XARITH(mul, *) XARITH(div, /)
/* min and max take the source when the two are equal or one is not a number */
#define XPICK(name, op) \
  XOP(name##ps, V4I m = a.vf op b.vf; o.vi = (m & a.vi) | (~m & b.vi)) XOP(name##pd, V2Q m = a.vd op b.vd; o.vq = (m & a.vq) | (~m & b.vq)) \
  XOP(name##ss, o.f[0] = a.f[0] op b.f[0] ? a.f[0] : b.f[0]) XOP(name##sd, o.d[0] = a.d[0] op b.d[0] ? a.d[0] : b.d[0])
XPICK(min, <) XPICK(max, >)
#define XCMP(name, F) \
  XOP(cmp##name##ps, for (int i = 0; i < 4; i++) { float x = a.f[i], y = b.f[i]; o.i[i] = -(F); }) XOP(cmp##name##ss, float x = a.f[0], y = b.f[0]; o.i[0] = -(F)) \
  XOP(cmp##name##pd, for (int i = 0; i < 2; i++) { double x = a.d[i], y = b.d[i]; o.q[i] = -(u64)(F); }) XOP(cmp##name##sd, double x = a.d[0], y = b.d[0]; o.q[0] = -(u64)(F))
XCMP(eq, x == y) XCMP(lt, x < y) XCMP(le, x <= y) XCMP(unord, x != x || y != y) XCMP(neq, x != y) XCMP(nlt, !(x < y)) XCMP(nle, !(x <= y)) XCMP(ord, x == x && y == y)
XOP(sqrtps, for (int i = 0; i < 4; i++) o.f[i] = sqrtf(b.f[i])) XOP(sqrtss, o.f[0] = sqrtf(b.f[0])) XOP(sqrtpd, for (int i = 0; i < 2; i++) o.d[i] = sqrt(b.d[i])) XOP(sqrtsd, o.d[0] = sqrt(b.d[0]))
/* the CPU gives about 12 bits here, and every maker other ones: ours are exact, so both chips agree. Tiny numbers count as zero, as on the CPU */
static inline float pk_tiny(float x) { return fabsf(x) < 1.17549435e-38f ? copysignf(0, x) : x; }
static inline float pk_rcp(float x) { return pk_tiny(1 / pk_tiny(x)); }
static inline float pk_rsqrt(float x) { x = pk_tiny(x); return 1 / sqrtf(x); }
XOP(rcpps, for (int i = 0; i < 4; i++) o.f[i] = pk_rcp(b.f[i])) XOP(rcpss, o.f[0] = pk_rcp(b.f[0])) XOP(rsqrtps, for (int i = 0; i < 4; i++) o.f[i] = pk_rsqrt(b.f[i])) XOP(rsqrtss, o.f[0] = pk_rsqrt(b.f[0]))
XOP(and, o.vq = a.vq & b.vq) XOP(andn, o.vq = ~a.vq & b.vq) XOP(or, o.vq = a.vq | b.vq) XOP(xor, o.vq = a.vq ^ b.vq)

XOP(movss, o.u[0] = b.u[0]) XOP(movlow, o.q[0] = b.q[0]) XOP(movhigh, o.q[1] = b.q[0]) XOP(movhlps, o.q[0] = b.q[1])
XOP(unpcklps, o.u[0] = a.u[0]; o.u[1] = b.u[0]; o.u[2] = a.u[1]; o.u[3] = b.u[1]) XOP(unpckhps, o.u[0] = a.u[2]; o.u[1] = b.u[2]; o.u[2] = a.u[3]; o.u[3] = b.u[3])
XOP(unpcklpd, o.q[1] = b.q[0]) XOP(unpckhpd, o.q[0] = a.q[1]; o.q[1] = b.q[1])
#define XIMM(name, ...) static inline XM xm_##name(XM a, XM b, u32 k) { XM o = a; __VA_ARGS__; return o; }
XIMM(shufps, o.u[0] = a.u[k & 3]; o.u[1] = a.u[k >> 2 & 3]; o.u[2] = b.u[k >> 4 & 3]; o.u[3] = b.u[k >> 6 & 3])
XIMM(shufpd, o.q[0] = a.q[k & 1]; o.q[1] = b.q[k >> 1 & 1])
XIMM(pshufd, for (int i = 0; i < 4; i++) o.u[i] = b.u[k >> 2 * i & 3])
XIMM(pshuflw, o = b; for (int i = 0; i < 4; i++) o.W[i] = b.W[k >> 2 * i & 3]) XIMM(pshufhw, o = b; for (int i = 0; i < 4; i++) o.W[4 + i] = b.W[4 + (k >> 2 * i & 3)])
XIMM(pinsrw, o.W[k & 7] = (u16)b.u[0])
static inline u64 mm_pshufw(u64 b_, u32 k) { u64 o = 0; for (int i = 0; i < 4; i++) o |= (b_ >> 16 * (k >> 2 * i & 3) & 0xffff) << 16 * i; return o; }
static inline XM xm_pslldq(XM a, u32 k) { u128 v; memcpy(&v, &a, 16); v = k < 16 ? v << 8 * k : 0; memcpy(&a, &v, 16); return a; }
static inline XM xm_psrldq(XM a, u32 k) { u128 v; memcpy(&v, &a, 16); v = k < 16 ? v >> 8 * k : 0; memcpy(&a, &v, 16); return a; }

/* conversions. The rounding mode is in bits 13 and 14 of mxcsr */
static inline i32 pk_cvt(u32 mxcsr, double v) {
  switch (mxcsr >> 13 & 3) { case 0: v = rint(v); break; case 1: v = floor(v); break; case 2: v = ceil(v); break; default: v = trunc(v); }
  return v >= -2147483648.0 && v <= 2147483647.0 ? (i32)v : INT32_MIN;
}
static inline i32 pk_cvtt(double v) { return v > -2147483649.0 && v < 2147483648.0 ? (i32)v : INT32_MIN; }
static inline i32 pk_cvtt16(double v) { return v > -32769.0 && v < 32768.0 ? (i32)v : -32768; }
static inline i64 pk_cvtt64(double v) { return v >= -9223372036854775808.0 && v < 9223372036854775808.0 ? (i64)v : INT64_MIN; }
XOP(cvtsi2ss, o.f[0] = (float)b.i[0]) XOP(cvtsi2sd, o.d[0] = b.i[0]) XOP(cvtss2sd, o.d[0] = b.f[0]) XOP(cvtsd2ss, o.f[0] = (float)b.d[0])
XOP(cvtps2pd, o.d[0] = b.f[0]; o.d[1] = b.f[1]) XOP(cvtpd2ps, o.f[0] = (float)b.d[0]; o.f[1] = (float)b.d[1]; o.q[1] = 0)
XOP(cvtdq2ps, for (int i = 0; i < 4; i++) o.f[i] = (float)b.i[i]) XOP(cvtdq2pd, o.d[0] = b.i[0]; o.d[1] = b.i[1]) XOP(cvtpi2ps, o.f[0] = (float)b.i[0]; o.f[1] = (float)b.i[1])
XOP(cvttps2dq, for (int i = 0; i < 4; i++) o.i[i] = pk_cvtt(b.f[i])) XOP(cvttpd2dq, o.i[0] = pk_cvtt(b.d[0]); o.i[1] = pk_cvtt(b.d[1]); o.q[1] = 0)
static inline XM xm_cvtps2dq(XM b, u32 m) { for (int i = 0; i < 4; i++) b.i[i] = pk_cvt(m, b.f[i]); return b; }
static inline XM xm_cvtpd2dq(XM b, u32 m) { XM o; o.i[0] = pk_cvt(m, b.d[0]); o.i[1] = pk_cvt(m, b.d[1]); o.q[1] = 0; return o; }
static inline u32 pk_movmskps(XM a) { return a.u[0] >> 31 | a.u[1] >> 31 << 1 | a.u[2] >> 31 << 2 | a.u[3] >> 31 << 3; }
static inline u32 pk_movmskpd(XM a) { return a.u[1] >> 31 | a.u[3] >> 31 << 1; }
static inline u32 pk_mask8(u64 v) { u32 o = 0; for (int i = 0; i < 8; i++) o |= (u32)(v >> (8 * i + 7) & 1) << i; return o; }
#define XCOMI(x, y) { double x_ = (x), y_ = (y); pf = isnan(x_) || isnan(y_); cf = pf || x_ < y_; zf = pf || x_ == y_; of = sf = 0; }
#endif
