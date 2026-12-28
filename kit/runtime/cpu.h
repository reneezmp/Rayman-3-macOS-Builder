/* Guest CPU state and the macros that generated code uses. */
#ifndef PK_CPU_H
#define PK_CPU_H
#include <math.h>
#include <stdint.h>
#include <string.h>
typedef uint32_t u32; typedef int32_t i32; typedef uint64_t u64; typedef int64_t i64;
typedef uint16_t u16; typedef int16_t i16; typedef uint8_t u8; typedef int8_t i8;
typedef unsigned __int128 u128;

#include "sse.h"

typedef struct {
  u32 r[8];        /* eax ecx edx ebx esp ebp esi edi */
  double st[8];    /* x87 stack: st[d-1] is st(0) */
  int d;           /* number of values on the x87 stack */
  u16 cw;          /* x87 control word */
  u32 fs;          /* guest address of the thread block: %fs:X is at fs + X */
  u32 ef;          /* eflags bits that are not function locals: only ID (0x200000) */
  u64 mm[8];       /* MMX registers. The real ones share space with x87; games always run emms in between */
  long budget;     /* loop limit, used by the gate only */
  u32 ra;          /* return address that the last ret took off the stack */
  XM xm[8];        /* SSE registers */
  u32 mxcsr;       /* ... and their control word: 0x1f80 at the start of a thread */
} C;

enum { WHY_DIV = 1, WHY_POINTER, WHY_CODEWRITE, WHY_BIG, WHY_FPSTACK, WHY_LOOP, WHY_IMPORT, WHY_UNTRANSLATED, WHY_SEGMENT, WHY_STACK, WHY_N };
_Noreturn void pk_trap(int why, u32 addr);      /* never returns */
#define GET
#define PUT
#ifdef PK_GENERATED                            /* translated code: M never moves once the game runs, so the compiler need not look again after each write */
extern u8 *const M;
#else
extern u8 *M;                                   /* guest address a lives at M + a */
#endif

/* Interface between generated code and the runtime. The gate and the game each implement these. */
typedef void (*PkFn)(C *);
typedef struct { u32 addr; PkFn fn; int kind; int stub; } PkEntry;   /* kind: 0 entry 1 call 2 table 3 imm */
extern const PkEntry pk_table[]; extern const int pk_table_n;        /* generated, sorted by addr */
void pk_call(C *c, u32 target);     /* call or jump to a guest address known only at run time */
void pk_import(C *c, u32 slot);     /* call the Windows function whose pointer lives at guest address slot */

#ifdef PK_GATE                                  /* the gate checks every access */
void pk_read(u32 a, u32 n); void pk_write(u32 a, u32 n);
#define BUDGET if (--c->budget < 0) pk_trap(WHY_LOOP, 0);
static inline u32 pk_fs(C *c, u32 off) { (void)c; pk_trap(WHY_SEGMENT, off); }   /* the original would see real Windows data here */
static inline void pk_cpuid(C *c) { (void)c; pk_trap(WHY_SEGMENT, 1); }          /* ... and the real CPU here */
static inline void pk_rdtsc(C *c) { (void)c; pk_trap(WHY_SEGMENT, 2); }
#else
#define pk_read(a, n) ((void)0)
#define pk_write(a, n) ((void)0)
#define BUDGET
static inline u32 pk_fs(C *c, u32 off) { return c->fs + off; }
static inline void pk_cpuid(C *c) {             /* a Pentium II that says it has no MMX: the game then picks its plain versions.
                                                   Programs that need SSE (recomp.py --sse) see a Pentium III */
  u32 f = c->r[0]; c->r[0] = c->r[1] = c->r[2] = c->r[3] = 0;
  if (f == 0) { c->r[0] = 1; c->r[3] = 0x756e6547; c->r[2] = 0x49656e69; c->r[1] = 0x6c65746e; }        /* GenuineIntel */
#if defined PK_SSE
  if (f == 1) { c->r[0] = 0x673; c->r[2] = 0x03808111; }                                /* ... with MMX, fxsr and SSE, not SSE2 */
#elif defined PK_MMX
  if (f == 1) { c->r[0] = 0x633; c->r[2] = 0x00808111; }                                /* ... and MMX */
#else
  if (f == 1) { c->r[0] = 0x633; c->r[2] = 0x8111; }                                                   /* fpu tsc cx8 cmov */
#endif
}
void pk_rdtsc(C *c);                            /* edx:eax = a steadily growing counter */
#endif

#define LD(b, t) static inline t L##b(u32 a) { t v; pk_read(a, b / 8); memcpy(&v, M + a, b / 8); return v; }
LD(8, u8) LD(16, u16) LD(32, u32) LD(64, u64)
static inline void S8(u32 a, u32 v) { pk_write(a, 1); M[a] = (u8)v; }
static inline void S16(u32 a, u32 v) { u16 x = (u16)v; pk_write(a, 2); memcpy(M + a, &x, 2); }
static inline void S32(u32 a, u32 v) { pk_write(a, 4); memcpy(M + a, &v, 4); }
static inline void S64(u32 a, u64 v) { pk_write(a, 8); memcpy(M + a, &v, 8); }
static inline XM pk_x128(u32 a) { XM v; pk_read(a, 16); memcpy(&v, M + a, 16); return v; }
static inline void S128(u32 a, XM v) { pk_write(a, 16); memcpy(M + a, &v, 16); }
static inline double F32(u32 a) { float f; pk_read(a, 4); memcpy(&f, M + a, 4); return f; }
static inline double F64(u32 a) { double f; pk_read(a, 8); memcpy(&f, M + a, 8); return f; }
static inline void SF32(u32 a, double d) { float f = (float)d; pk_write(a, 4); memcpy(M + a, &f, 4); }
static inline void SF64(u32 a, double d) { pk_write(a, 8); memcpy(M + a, &d, 8); }
static inline double F80(u32 a) {
  u64 m = L64(a); u16 se = L16(a + 8);
  int s = se >> 15, e = se & 0x7fff; double d;
  if (e == 0x7fff) d = (m == 0x8000000000000000ull) ? INFINITY : NAN;
  else if (e == 0) d = ldexp((double)m, 1 - 16383 - 63);
  else d = ldexp((double)m, e - 16383 - 63);
  return s ? -d : d;
}
static inline void SF80(u32 a, double d) {
  u64 b; memcpy(&b, &d, 8);
  int s = (int)(b >> 63); u32 E = (u32)(b >> 52) & 0x7ff;
  u64 frac = b & 0x000fffffffffffffull, m; u32 e;
  if (E == 0x7ff) { e = 0x7fff; m = frac ? (0x8000000000000000ull | (frac << 11)) : 0x8000000000000000ull; }
  else if (E == 0) {
    if (!frac) { e = 0; m = 0; }
    else { int p = 63 - __builtin_clzll(frac); m = frac << (63 - p); e = (u32)(p + 15309); }
  } else { m = (0x0010000000000000ull | frac) << 11; e = E + 15360; }
  S64(a, m); S16(a + 8, (u32)((s << 15) | e));
}

#define TRAP pk_trap(WHY_DIV, 0)
#define BACK(x) if (__builtin_expect(c->ra != (x), 0)) pk_trap(WHY_STACK, x);   /* after a call: did the ret take our return address? If not, the stack is crooked */
static inline double *stp(C *c, int i) { if (i >= c->d) pk_trap(WHY_FPSTACK, 0); return &c->st[c->d - 1 - i]; }
#define ST(i) (*stp(c, i))
#define PUSH(v) do { double t_ = (v); if (c->d >= 8) pk_trap(WHY_FPSTACK, 0); c->st[c->d++] = t_; } while (0)
#define POP do { if (c->d < 1) pk_trap(WHY_FPSTACK, 0); c->d--; } while (0)
#define FCMP(a, b) do { double x_ = (a), y_ = (b); int n_ = isnan(x_) || isnan(y_); c1 = 0; c0 = n_ || x_ < y_; c2 = n_; c3 = n_ || x_ == y_; } while (0)
#define FSW ((u32)(c0 << 8 | c1 << 9 | c2 << 10 | c3 << 14 | (((8 - c->d) & 7) << 11)))
/* x87 FSIN/FCOS reduce modulo a 66-bit pi/2 before the polynomial. */
static inline double pk_trig(double x, int cs) {
  if (isnan(x) || isinf(x)) return NAN;
  int neg = signbit(x); double ax = fabs(x), s, c;
  if (ax < 0.7853981633974483) { s = sin(ax); c = cos(ax); }
  else {
    int ex; double fr = frexp(ax, &ex);
    u64 X = (u64)(fr * 9007199254740992.0);
    u128 num = ((u128)X) << (ex + 12);
    const u128 M = ((u128)0x3243F6A8885A308Dull << 4) | 3u;
    u128 q = (num + (M >> 1)) / M, prod = q * M;
    int nr = prod > num; u128 rem = nr ? prod - num : num - prod;
    double r = ldexp((double)rem, -65); if (nr) r = -r;
    double sr = sin(r), cr = cos(r); int qm = (int)(q & 3);
    if (qm == 0) { s = sr; c = cr; }
    else if (qm == 1) { s = cr; c = -sr; }
    else if (qm == 2) { s = -sr; c = -cr; }
    else { s = -cr; c = sr; }
  }
  return cs ? c : (neg ? -s : s);
}
#define pk_sin(x) pk_trig((x), 0)
#define pk_cos(x) pk_trig((x), 1)
/* beyond 2^63 the x87 gives up: c2 = 1 and the stack stays as it is */
#define TRIG(code) { double x = ST(0); if (fabs(x) >= 9223372036854775808.0 && !isinf(x)) c2 = 1; else { c2 = 0; code } }
static inline double pk_scale(double x, double n) {
  if (isnan(x) || isnan(n)) return NAN;
  if (isinf(n)) return n > 0 ? (x == 0 ? NAN : x * INFINITY) : (isinf(x) ? NAN : x * 0.0);
  return scalbn(x, n > 5000 ? 5000 : n < -5000 ? -5000 : (int)n);
}
static inline int pk_quo(double x, double y) {  /* low three bits of the quotient's magnitude, exact */
  y = fabs(y); x = fmod(fabs(x), 8 * y); int q = 0;
  for (int b = 4; b; b >>= 1) if (x >= b * y) { x -= b * y; q |= b; }
  return q;
}
static inline double pk_round(C *c, double v) { switch ((c->cw >> 10) & 3) { case 0: return rint(v); case 1: return floor(v); case 2: return ceil(v); default: return trunc(v); } }
/* Single precision in the CPU's rounding mode. A double keeps 52 bits after the point, single precision 23: round away the last 29.
 * The exponent keeps its wide range, as on the x87. */
static inline double pk_cut(C *c, double v) {
  u64 u; memcpy(&u, &v, 8); if ((u >> 52 & 0x7ff) == 0x7ff) return v;
  int rc = (c->cw >> 10) & 3;
  if (!rc) u += 0x0fffffffu + (u >> 29 & 1); else if (rc == (u >> 63 ? 1 : 2)) u += 0x1fffffffu;
  u &= ~0x1fffffffull; memcpy(&v, &u, 8); return v;
}
/* Precision control: Direct3D 8 puts the main thread in single precision. Only + - * / and sqrt obey it. */
static inline double pk_fp(C *c, double v) { return c->cw & 0x300 ? v : pk_cut(c, v); }
/* A value on its way to a 32-bit variable. The plain (float) conversion rounds to nearest; only the other modes need help. */
static inline double pk_f32(C *c, double v) { return c->cw & 0xc00 ? pk_cut(c, v) : v; }
static inline i32 toi32(C *c, double v) { v = pk_round(c, v); return v >= -2147483648.0 && v <= 2147483647.0 ? (i32)v : INT32_MIN; }
static inline i32 toi16(C *c, double v) { v = pk_round(c, v); return v >= -32768.0 && v <= 32767.0 ? (i32)v : -32768; }
static inline i64 toi64(C *c, double v) { v = pk_round(c, v); return v >= -9223372036854775808.0 && v < 9223372036854775808.0 ? (i64)v : INT64_MIN; }
#define TOI32(v) toi32(c, v)
#define TOI64(v) toi64(c, v)

/* Flags are plain local ints in each generated function; the C compiler removes the unused ones. */
/* The real x87 keeps a hole here. Compilers free the registers deepest first, so closing the gap gives the same result */
#define FFREE(i) do { int k_ = c->d - 1 - (i); if (k_ < 0) pk_trap(WHY_FPSTACK, 0); for (c->d--; k_ < c->d; k_++) c->st[k_] = c->st[k_ + 1]; } while (0)
#define FTST do { double x_ = ST(0); int n_ = isnan(x_); c1 = 0; c0 = n_ || x_ < 0; c2 = n_; c3 = n_ || x_ == 0; } while (0)
#define FXAM do { c1 = 0; if (c->d < 1) { c0 = c3 = 1; c2 = 0; } else { double x_ = ST(0); c1 = signbit(x_) != 0; c0 = isnan(x_) || isinf(x_); c3 = x_ == 0; c2 = !isnan(x_) && x_ != 0; } } while (0)
#define PUSHF (0x202u | c->ef | (u32)(cf | pf << 2 | zf << 6 | sf << 7 | of << 11 | (df < 0) << 10))
#define POPF(v) do { u32 v_ = (v); cf = v_ & 1; pf = v_ >> 2 & 1; zf = v_ >> 6 & 1; sf = v_ >> 7 & 1; of = v_ >> 11 & 1; df = v_ & 0x400 ? -1 : 1; c->ef = v_ & 0x200000; } while (0)

/* fnsave/frstor: the 108-byte layout, with the parts we model */
static inline void pk_env(C *c, u32 a, u32 sw) {
  u32 tags = 0xffff; for (int i = 0; i < c->d; i++) tags &= ~(3u << 2 * (8 - c->d + i));
  S32(a, 0xffff0000u | c->cw); S32(a + 4, 0xffff0000u | sw); S32(a + 8, 0xffff0000u | tags); for (u32 i = 12; i < 28; i += 4) S32(a + i, 0);
}
static inline void pk_fnstenv(C *c, u32 a, u32 sw) { pk_env(c, a, sw); c->cw |= 0x3f; }
static inline void pk_fnsave(C *c, u32 a, u32 sw) {
  pk_env(c, a, sw);
  for (int i = 0; i < 8; i++) SF80(a + 28 + 10 * (u32)i, i < c->d ? c->st[c->d - 1 - i] : 0); c->d = 0; c->cw = 0x37f;
}
static inline void pk_frstor(C *c, u32 a) {
  u32 tags = L16(a + 8); int d = 0; for (int i = 0; i < 8; i++) d += (tags >> 2 * i & 3) != 3;
  c->cw = L16(a); c->d = d; for (int i = 0; i < d; i++) c->st[d - 1 - i] = F80(a + 28 + 10 * (u32)i);
}

/* MMX. a = destination, b = source */
typedef union { u64 q; i8 b[8]; u8 B[8]; i16 w[4]; u16 W[4]; i32 d[2]; u32 D[2]; } MM;
#define MMOP(name, n, f, expr) static inline u64 mm_##name(u64 a_, u64 b_) { MM a, b, o; a.q = a_; b.q = b_; for (int i = 0; i < n; i++) o.f[i] = expr; return o.q; }
#define SATB(v) ((i8)((v) > 127 ? 127 : (v) < -128 ? -128 : (v)))
#define SATW(v) ((i16)((v) > 32767 ? 32767 : (v) < -32768 ? -32768 : (v)))
MMOP(paddb, 8, B, (u8)(a.B[i] + b.B[i])) MMOP(paddw, 4, W, (u16)(a.W[i] + b.W[i])) MMOP(paddd, 2, D, a.D[i] + b.D[i])
MMOP(psubb, 8, B, (u8)(a.B[i] - b.B[i])) MMOP(psubw, 4, W, (u16)(a.W[i] - b.W[i])) MMOP(psubd, 2, D, a.D[i] - b.D[i])
MMOP(paddsb, 8, b, SATB(a.b[i] + b.b[i])) MMOP(paddsw, 4, w, SATW(a.w[i] + b.w[i])) MMOP(psubsb, 8, b, SATB(a.b[i] - b.b[i])) MMOP(psubsw, 4, w, SATW(a.w[i] - b.w[i]))
MMOP(paddusw, 4, W, (u16)(a.W[i] + b.W[i] > 65535 ? 65535 : a.W[i] + b.W[i]))
MMOP(psubusw, 4, W, (u16)(a.W[i] > b.W[i] ? a.W[i] - b.W[i] : 0))
MMOP(pmullw, 4, w, (i16)(a.w[i] * b.w[i])) MMOP(pmulhw, 4, w, (i16)((a.w[i] * b.w[i]) >> 16)) MMOP(pmaddwd, 2, D, (u32)(a.w[2 * i] * b.w[2 * i]) + (u32)(a.w[2 * i + 1] * b.w[2 * i + 1]))
MMOP(pcmpgtw, 4, w, a.w[i] > b.w[i] ? -1 : 0) MMOP(pcmpgtd, 2, d, a.d[i] > b.d[i] ? -1 : 0)
MMOP(pcmpeqb, 8, b, a.b[i] == b.b[i] ? -1 : 0) MMOP(pcmpeqw, 4, w, a.w[i] == b.w[i] ? -1 : 0) MMOP(pcmpeqd, 2, d, a.d[i] == b.d[i] ? -1 : 0)
MMOP(packssdw, 4, w, i < 2 ? SATW(a.d[i]) : SATW(b.d[i - 2])) MMOP(packsswb, 8, b, i < 4 ? SATB(a.w[i]) : SATB(b.w[i - 4]))
MMOP(packuswb, 8, B, (u8)(i < 4 ? (a.w[i] < 0 ? 0 : a.w[i] > 255 ? 255 : a.w[i]) : (b.w[i - 4] < 0 ? 0 : b.w[i - 4] > 255 ? 255 : b.w[i - 4])))
MMOP(punpcklbw, 8, B, i & 1 ? b.B[i / 2] : a.B[i / 2]) MMOP(punpckhbw, 8, B, i & 1 ? b.B[4 + i / 2] : a.B[4 + i / 2])
MMOP(punpcklwd, 4, W, i & 1 ? b.W[i / 2] : a.W[i / 2]) MMOP(punpckhwd, 4, W, i & 1 ? b.W[2 + i / 2] : a.W[2 + i / 2])
MMOP(punpckldq, 2, D, i ? b.D[0] : a.D[0]) MMOP(punpckhdq, 2, D, i ? b.D[1] : a.D[1])
static inline u64 mm_pand(u64 a, u64 b) { return a & b; } static inline u64 mm_por(u64 a, u64 b) { return a | b; }
static inline u64 mm_pxor(u64 a, u64 b) { return a ^ b; } static inline u64 mm_pandn(u64 a, u64 b) { return ~a & b; }
MMOP(pcmpgtb, 8, b, a.b[i] > b.b[i] ? -1 : 0) MMOP(paddusb, 8, B, (u8)(a.B[i] + b.B[i] > 255 ? 255 : a.B[i] + b.B[i])) MMOP(psubusb, 8, B, (u8)(a.B[i] > b.B[i] ? a.B[i] - b.B[i] : 0))
MMOP(pminub, 8, B, a.B[i] < b.B[i] ? a.B[i] : b.B[i]) MMOP(pmaxub, 8, B, a.B[i] > b.B[i] ? a.B[i] : b.B[i]) MMOP(pminsw, 4, w, a.w[i] < b.w[i] ? a.w[i] : b.w[i]) MMOP(pmaxsw, 4, w, a.w[i] > b.w[i] ? a.w[i] : b.w[i])
MMOP(pavgb, 8, B, (u8)((a.B[i] + b.B[i] + 1) >> 1)) MMOP(pavgw, 4, W, (u16)((a.W[i] + b.W[i] + 1) >> 1)) MMOP(pmulhuw, 4, W, (u16)((u32)a.W[i] * b.W[i] >> 16))
static inline u64 mm_paddq(u64 a, u64 b) { return a + b; } static inline u64 mm_psubq(u64 a, u64 b) { return a - b; } static inline u64 mm_pmuludq(u64 a, u64 b) { return (a & 0xffffffffu) * (b & 0xffffffffu); }
static inline u64 mm_psadbw(u64 a_, u64 b_) { MM a, b; a.q = a_; b.q = b_; u64 o = 0; for (int i = 0; i < 8; i++) o += (u64)(a.B[i] > b.B[i] ? a.B[i] - b.B[i] : b.B[i] - a.B[i]); return o; }
#define MMSH(name, n, f, w, expr, over) static inline u64 mm_##name(u64 a_, u64 k) { MM a, o; a.q = a_; for (int i = 0; i < n; i++) o.f[i] = k < w ? expr : over; return o.q; }
MMSH(psllw, 4, W, 16, (u16)(a.W[i] << k), 0) MMSH(pslld, 2, D, 32, a.D[i] << k, 0) MMSH(psrlw, 4, W, 16, (u16)(a.W[i] >> k), 0) MMSH(psrld, 2, D, 32, a.D[i] >> k, 0)
MMSH(psraw, 4, w, 16, (i16)(a.w[i] >> k), (i16)(a.w[i] >> 15)) MMSH(psrad, 2, d, 32, a.d[i] >> k, a.d[i] >> 31)
static inline u64 mm_psllq(u64 a, u64 k) { return k < 64 ? a << k : 0; } static inline u64 mm_psrlq(u64 a, u64 k) { return k < 64 ? a >> k : 0; }

#define MSK(b) ((b) == 32 ? 0xffffffffu : ((1u << ((b) & 31)) - 1u))
#define ZSP(v, b) zf = (v) == 0; sf = ((v) >> ((b) - 1)) & 1; pf = !__builtin_parity((v) & 255u);
#define LOGIC(v, b) v &= MSK(b); ZSP(v, b) cf = of = 0;
#define ADDF(x, y, ci, v, b) { u64 t_ = (u64)(x) + (y) + (ci); v = (u32)t_ & MSK(b); cf = (int)((t_ >> (b)) & 1); of = ((~((x) ^ (y)) & ((x) ^ v)) >> ((b) - 1)) & 1; ZSP(v, b) }
#define SUBF(x, y, ci, v, b) { u64 t_ = (u64)(x) - (y) - (ci); v = (u32)t_ & MSK(b); cf = (int)((t_ >> (b)) & 1); of = ((((x) ^ (y)) & ((x) ^ v)) >> ((b) - 1)) & 1; ZSP(v, b) }
#define SHLF(x, n, v, b) { u64 t_ = (u64)(x) << (n); v = (u32)t_ & MSK(b); cf = (int)((t_ >> (b)) & 1); of = ((v >> ((b) - 1)) & 1) ^ cf; ZSP(v, b) }
#define SHRF(x, n, v, b) { v = (x) >> (n); cf = ((x) >> ((n) - 1)) & 1; of = ((x) >> ((b) - 1)) & 1; ZSP(v, b) }
#define SARF(x, n, v, b) { i32 s_ = (i32)((x) << (32 - (b))) >> (32 - (b)); v = (u32)(s_ >> (n)) & MSK(b); cf = (s_ >> ((n) - 1)) & 1; of = 0; ZSP(v, b) }
#endif
