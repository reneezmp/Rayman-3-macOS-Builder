/* Direct3D 9 shader bytecode to Metal Shading Language: see shader.h.
 * The bytes are first cut into instructions (parse), then looked over for what they use (scan), then written out, one
 * small block per instruction: sources into q0, q1..., the result into d, and only then the destination. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "shader.h"

/* register files */
enum { TEMP, INPUT, CONST, ADDR, RASTOUT, ATTROUT, OUTPUT, CONSTINT, COLOROUT, DEPTHOUT, SAMPLER, CONST2, CONST3, CONST4,
       CONSTBOOL, LOOPREG, TEMPF16, MISC, LABEL, PREDICATE, NFILES };
/* opcodes that are looked at by name */
enum { NOP, MOV, ADD, SUB, MAD, MUL, RCP, RSQ, DP3, DP4, MIN, MAX, SLT, SGE, EXP, LOG, LIT, DST, LRP, FRC, M4X4, M4X3,
       M3X4, M3X3, M3X2, CALL, CALLNZ, LOOP, RET, ENDLOOP, LABELOP, DCL, POW, CRS, SGN, ABS, NRM, SINCOS, REP, ENDREP, IF,
       IFC, ELSE, ENDIF, BREAK, BREAKC, MOVA, DEFB, DEFI, TEXCOORD = 64, TEXKILL, TEX, TEXBEM, TEXBEML, TEXREG2AR,
       TEXREG2GB, TEXM3X2PAD, TEXM3X2TEX, TEXM3X3PAD, TEXM3X3TEX, RESERVED0, TEXM3X3SPEC, TEXM3X3VSPEC, EXPP, LOGP, CND,
       DEF, TEXREG2RGB, TEXDP3TEX, TEXM3X2DEPTH, TEXDP3, TEXM3X3, TEXDEPTH, CMP, BEM, DP2ADD, DSX, DSY, TEXLDD, SETP,
       TEXLDL, BREAKP, PHASE = 0xfffd };

/* name, destinations, sources (-1: depends on the model) */
static const struct { const char *name; signed char nd, ns; } OPS[] = {
  {"nop",0,0},{"mov",1,1},{"add",1,2},{"sub",1,2},{"mad",1,3},{"mul",1,2},{"rcp",1,1},{"rsq",1,1},{"dp3",1,2},{"dp4",1,2},
  {"min",1,2},{"max",1,2},{"slt",1,2},{"sge",1,2},{"exp",1,1},{"log",1,1},{"lit",1,1},{"dst",1,2},{"lrp",1,3},{"frc",1,1},
  {"m4x4",1,2},{"m4x3",1,2},{"m3x4",1,2},{"m3x3",1,2},{"m3x2",1,2},{"call",0,1},{"callnz",0,2},{"loop",0,2},{"ret",0,0},
  {"endloop",0,0},{"label",0,1},{"dcl",0,0},{"pow",1,2},{"crs",1,2},{"sgn",1,-1},{"abs",1,1},{"nrm",1,1},{"sincos",1,-1},
  {"rep",0,1},{"endrep",0,0},{"if",0,1},{"ifc",0,2},{"else",0,0},{"endif",0,0},{"break",0,0},{"breakc",0,2},{"mova",1,1},
  {"defb",0,0},{"defi",0,0},
  [64] = {"texcoord",1,-1},{"texkill",1,0},{"texld",1,-1},{"texbem",1,1},{"texbeml",1,1},{"texreg2ar",1,1},
  {"texreg2gb",1,1},{"texm3x2pad",1,1},{"texm3x2tex",1,1},{"texm3x3pad",1,1},{"texm3x3tex",1,1},{"reserved0",0,0},
  {"texm3x3spec",1,2},{"texm3x3vspec",1,1},{"expp",1,1},{"logp",1,1},{"cnd",1,3},{"def",0,0},{"texreg2rgb",1,1},
  {"texdp3tex",1,1},{"texm3x2depth",1,1},{"texdp3",1,1},{"texm3x3",1,1},{"texdepth",1,0},{"cmp",1,3},{"bem",1,2},
  {"dp2add",1,3},{"dsx",1,1},{"dsy",1,1},{"texldd",1,4},{"setp",1,2},{"texldl",1,2},{"breakp",0,1},
};
#define NOPS ((int)(sizeof OPS / sizeof *OPS))

typedef struct { int type, num, mod, swz, mask, rmod, shift, rel, rel_loop, rel_comp; } Arg;
typedef struct { int op, ctrl, co, predicated, nsrc, has_dst; Arg dst, pred, src[4]; const u32 *raw; } Ins;
typedef struct { Ins *ins; int n; int pixel, major, minor; } Prog;

static _Thread_local char err[256];
const char *pk_shader_error(void) { return err; }
static int fail(const char *fmt, ...) { va_list a; va_start(a, fmt); vsnprintf(err, sizeof err, fmt, a); va_end(a); return -1; }
static const char *opname(int op) { return op == PHASE ? "phase" : op < NOPS && OPS[op].name ? OPS[op].name : "an unknown opcode"; }

/* ---- parsing ---- */
static Arg arg_of(u32 t, int is_dst) {
  Arg a = {0};
  a.type = ((t >> 28) & 7) | ((t >> 8) & 0x18); a.num = t & 0x7ff; a.rel = (t >> 13) & 1;
  if (is_dst) { a.mask = (t >> 16) & 15; a.rmod = (t >> 20) & 15; a.shift = (t >> 24) & 15; if (a.shift > 7) a.shift -= 16; a.swz = 0xe4; }
  else { a.swz = (t >> 16) & 255; a.mod = (t >> 24) & 15; a.mask = 15; }
  return a;
}

static int parse(const u32 *code, size_t max, Prog *p) {
  memset(p, 0, sizeof *p);
  if (!code || max < 2) return fail("no shader");
  u32 v = code[0];
  if ((v >> 16) != 0xfffe && (v >> 16) != 0xffff) return fail("not a shader version token: %08x", v);
  p->pixel = (v >> 16) == 0xffff; p->major = (v >> 8) & 255; p->minor = v & 255;
  if (p->major < 1 || p->major > 3 || (!p->pixel && p->major == 1 && p->minor != 1) || (p->pixel && p->major == 1 && (p->minor < 1 || p->minor > 4)))
    return fail("unsupported shader model %d.%d", p->major, p->minor);
  int cap = 64; p->ins = malloc(cap * sizeof(Ins));
  size_t at = 1;
  for (;;) {
    if (at >= max) return fail("shader without an end token");
    u32 t = code[at];
    if (t == 0xffff) return 0;
    if ((t & 0xffff) == 0xfffe && !(t >> 31)) { at += 1 + ((t >> 16) & 0x7fff); continue; }   /* comment */
    int op = t & 0xffff;
    if (t >> 31) return fail("a parameter where an instruction is expected (word %zu)", at);
    if (op != PHASE && (op >= NOPS || !OPS[op].name || op == RESERVED0)) return fail("unknown opcode %d", op);
    size_t len = 0;
    if (p->major >= 2) len = (t >> 24) & 15;
    else if (op == DEF) len = 5;
    else while (at + 1 + len < max && (code[at + 1 + len] >> 31)) len++;
    if (at + 1 + len > max) return fail("%s runs past the end", opname(op));
    if (p->n == cap) p->ins = realloc(p->ins, (cap *= 2) * sizeof(Ins));
    Ins *in = &p->ins[p->n++]; memset(in, 0, sizeof *in);
    in->op = op; in->ctrl = (t >> 16) & 255; in->predicated = (t >> 28) & 1; in->co = (t >> 30) & 1; in->raw = code + at + 1;
    const u32 *w = code + at + 1, *end = w + len;
    at += 1 + len;
    if (op == DCL || op == DEF || op == DEFI || op == DEFB) {
      size_t need = op == DCL ? 2 : op == DEFB ? 2 : 5;
      if (len < need) return fail("short %s", opname(op));
      in->dst = arg_of(w[op == DCL ? 1 : 0], 1); in->has_dst = 1;
      continue;
    }
    if (op == PHASE) continue;
    int nd = OPS[op].nd, count = 0;
    Arg args[8];
    while (w < end) {
      if (count == 8) return fail("%s has too many operands", opname(op));
      Arg a = arg_of(*w++, count < nd);
      if (a.rel) {
        if (p->major >= 2) {
          if (w >= end) return fail("%s: relative address missing", opname(op));
          Arg r = arg_of(*w++, 0);
          if (r.type != ADDR && r.type != LOOPREG) return fail("%s: relative to an unsupported register", opname(op));
          a.rel_loop = r.type == LOOPREG; a.rel_comp = r.swz & 3;
        }
      }
      args[count++] = a;
    }
    int i = 0;
    if (nd) { if (!count) return fail("%s without a destination", opname(op)); in->dst = args[i++]; in->has_dst = 1; }
    if (in->predicated) { if (i >= count) return fail("%s: predicate missing", opname(op)); in->pred = args[i++]; }
    if (count - i > 4) return fail("%s has too many sources", opname(op));
    while (i < count) in->src[in->nsrc++] = args[i++];
    int want = OPS[op].ns;
    if (op == SINCOS) want = p->major < 3 ? 3 : 1;
    if (op == SGN) want = in->nsrc == 1 ? 1 : 3;
    if (op == TEXCOORD) want = p->major == 1 && p->minor == 4;
    if (op == TEX) want = p->major >= 2 ? 2 : p->minor == 4;
    if (in->nsrc != want) return fail("%s with %d sources", opname(op), in->nsrc);
  }
}

/* ---- scanning ---- */
typedef struct {
  u8 fdef[256]; const u32 *fval[256]; u8 idef[16]; const u32 *ival[16]; int bdef[16];  /* -1: not defined here */
  u32 temps, v_used, t_used, written[NFILES]; int rel_const, pos_reg;
} Uses;

static int rows_of(int op) { return op == M4X4 || op == M3X4 ? 4 : op == M4X3 || op == M3X3 ? 3 : op == M3X2 ? 2 : 1; }
static int is_ps1(const Prog *p) { return p->pixel && p->major == 1; }
static int is_ps13(const Prog *p) { return p->pixel && p->major == 1 && p->minor < 4; }

static int add_in(PkShaderInfo *o, int usage, int index, int reg, int mask, int centroid) {
  for (int i = 0; i < o->n_in; i++)
    if (o->in[i].sem.usage == usage && o->in[i].sem.index == index && o->in[i].reg == reg) { o->in[i].mask |= mask; return 0; }
  if (o->n_in == 16) return fail("more than 16 inputs");
  o->in[o->n_in].sem.usage = usage; o->in[o->n_in].sem.index = index; o->in[o->n_in].reg = reg;
  o->in[o->n_in].mask = mask; o->in[o->n_in].centroid = centroid; o->n_in++;
  return 0;
}
static int add_out(PkShaderInfo *o, int usage, int index, int reg, int mask) {
  for (int i = 0; i < o->n_out; i++)
    if (o->out[i].sem.usage == usage && o->out[i].sem.index == index && o->out[i].reg == reg) { o->out[i].mask |= mask; return 0; }
  if (o->n_out == 16) return fail("more than 16 outputs");
  o->out[o->n_out].sem.usage = usage; o->out[o->n_out].sem.index = index; o->out[o->n_out].reg = reg; o->out[o->n_out].mask = mask; o->n_out++;
  return 0;
}
static void add_sampler(PkShaderInfo *o, int n, int type) { o->samplers |= 1u << n; if (type || !o->sampler_type[n]) o->sampler_type[n] = type ? type : 2; }

static int scan(const Prog *p, PkShaderInfo *o, Uses *u) {
  memset(o, 0, sizeof *o); memset(u, 0, sizeof *u);
  for (int i = 0; i < 16; i++) u->bdef[i] = -1;
  o->pixel = p->pixel; o->major = p->major; o->minor = p->minor; u->pos_reg = -1;
  for (int i = 0; i < p->n; i++) {
    const Ins *in = &p->ins[i];
    if (in->op == DEF) { if (in->dst.num > 255 || in->dst.type != CONST) return fail("def of an unsupported register"); u->fdef[in->dst.num] = 1; u->fval[in->dst.num] = in->raw + 1; }
    else if (in->op == DEFI) { if (in->dst.num > 15) return fail("defi out of range"); u->idef[in->dst.num] = 1; u->ival[in->dst.num] = in->raw + 1; }
    else if (in->op == DEFB) { if (in->dst.num > 15) return fail("defb out of range"); u->bdef[in->dst.num] = in->raw[1] != 0; }
  }
  static const u8 sampler_types[16] = {0, 0, 2, 3, 4};
  for (int i = 0; i < p->n; i++) {
    const Ins *in = &p->ins[i]; int op = in->op, n = in->dst.num;
    if (op == DEF || op == DEFI || op == DEFB || op == PHASE || op == NOP) continue;
    if (op == DCL) {
      u32 d = in->raw[0]; int usage = d & 31, index = (d >> 16) & 15, mask = in->dst.mask;
      switch (in->dst.type) {
        case SAMPLER: if (n > 15) return fail("sampler out of range"); o->sampler_type[n] = sampler_types[(d >> 27) & 15]; if (!o->sampler_type[n]) return fail("unsupported sampler type"); break;
        case INPUT:
          if (n > 15) return fail("input register out of range");
          if (!p->pixel) { if (add_in(o, usage, index, n, mask, 0)) return -1; }
          else if (p->major == 3) { if (add_in(o, usage, index, n, mask, (in->dst.rmod >> 2) & 1)) return -1; }
          else { if (n > 1) return fail("colour register out of range"); if (add_in(o, 10, n, n, mask, (in->dst.rmod >> 2) & 1)) return -1; }
          break;
        case ADDR: if (!p->pixel || n > 7) return fail("dcl of an unsupported register"); if (add_in(o, 5, n, n, mask, (in->dst.rmod >> 2) & 1)) return -1; break;
        case OUTPUT:
          if (p->pixel || n > 15) return fail("dcl of an unsupported output");
          if ((usage == 0 || usage == 9) && index == 0) u->pos_reg = n; else if (add_out(o, usage, index, n, mask)) return -1;
          break;
        case MISC: if (n == 0) o->uses_vpos = 1; else o->uses_vface = 1; break;
        default: return fail("dcl of an unsupported register file %d", in->dst.type);
      }
      continue;
    }
    if (op != LABELOP && op != RET) o->instructions++;
    for (int s = 0; s < in->nsrc; s++) {
      const Arg *a = &in->src[s];
      int rows = s == 1 ? rows_of(op) : 1;
      if (a->rel && a->type != CONST && a->type != INPUT) return fail("%s: relative addressing of register file %d", opname(op), a->type);
      switch (a->type) {
        case TEMP: if (a->num + rows > 32) return fail("temporary out of range"); for (int k = 0; k < rows; k++) u->temps |= 1u << (a->num + k); break;
        case CONST:
          if (a->num + rows > 256) return fail("constant out of range");
          if (a->rel) u->rel_const = 1;
          else for (int k = 0; k < rows; k++) if (!u->fdef[a->num + k] && a->num + k + 1 > o->max_const) o->max_const = a->num + k + 1;
          break;
        case CONSTINT: if (a->num > 15) return fail("i# out of range"); if (!u->idef[a->num]) o->uses_int = 1; break;
        case CONSTBOOL: if (a->num > 15) return fail("b# out of range"); if (u->bdef[a->num] < 0) o->uses_bool = 1; break;
        case INPUT:
          if (a->num + rows > 16) return fail("input out of range");
          for (int k = 0; k < rows; k++) u->v_used |= 1u << (a->num + k);
          break;
        case ADDR: if (p->pixel) { if (a->num > 7) return fail("t# out of range"); u->t_used |= 1u << a->num; } break;
        case MISC: if (a->num == 0) o->uses_vpos = 1; else o->uses_vface = 1; break;
        case SAMPLER: if (a->num > 15) return fail("sampler out of range"); add_sampler(o, a->num, 0); break;
        case LABEL: case PREDICATE: case LOOPREG: break;
        default: return fail("%s reads an unsupported register file %d", opname(op), a->type);
      }
    }
    if (in->has_dst) {
      const Arg *a = &in->dst;
      if (op == TEXKILL) o->kills = 1;
      if (a->rel && a->type != OUTPUT) return fail("%s: relative destination", opname(op));
      switch (a->type) {
        case TEMP: if (n > 31) return fail("temporary out of range"); u->temps |= 1u << n; break;
        case ADDR:
          if (p->pixel) { if (n > 7) return fail("t# out of range"); u->t_used |= 1u << n; if (!is_ps13(p) && op != TEXKILL) return fail("%s writes t#", opname(op)); }
          break;
        case RASTOUT:
          if (p->pixel || p->major == 3 || n > 2) return fail("bad rasteriser output");
          if (n && add_out(o, n == 1 ? 11 : 4, 0, n == 1 ? 10 : 11, a->mask)) return -1;
          break;
        case ATTROUT: if (p->pixel || p->major == 3 || n > 1) return fail("bad colour output"); if (add_out(o, 10, n, n, a->mask)) return -1; break;
        case OUTPUT:
          if (p->pixel || n > 15) return fail("bad output register");
          if (p->major < 3) { if (n > 7) return fail("oT out of range"); if (add_out(o, 5, n, 2 + n, a->mask)) return -1; }
          break;
        case COLOROUT: if (!p->pixel || n > 3) return fail("bad colour output"); if (n + 1 > o->n_colours) o->n_colours = n + 1; break;
        case DEPTHOUT: o->writes_depth = 1; break;
        case PREDICATE: break;
        case INPUT: if (op != TEXKILL) return fail("%s writes an input", opname(op)); u->v_used |= 1u << n; break;
        default: return fail("%s writes an unsupported register file %d", opname(op), a->type);
      }
      u->written[a->type] |= 1u << (n & 31);
    }
    /* stages that the ps_1_x texture instructions touch */
    if (is_ps1(p)) switch (op) {
      case TEX: case TEXBEM: case TEXBEML: case TEXREG2AR: case TEXREG2GB: case TEXREG2RGB: case TEXDP3TEX:
      case TEXM3X2TEX: case TEXM3X3TEX: case TEXM3X3SPEC: case TEXM3X3VSPEC:
        if (n > (p->minor == 4 ? 5 : 3)) return fail("%s: stage out of range", opname(op));
        add_sampler(o, n, 0); break;
      default: break;
    }
    if (is_ps13(p) && in->has_dst && in->dst.type == ADDR) {
      int first = n, last = n;
      if (op == TEXM3X2TEX || op == TEXM3X2DEPTH) first = n - 1;
      if (op == TEXM3X3TEX || op == TEXM3X3SPEC || op == TEXM3X3VSPEC || op == TEXM3X3) first = n - 2;
      if (first < 0) return fail("%s: stage out of range", opname(op));
      for (int k = first; k <= last; k++) u->t_used |= 1u << k;
    }
    if (op == TEXDEPTH || op == TEXM3X2DEPTH) o->writes_depth = 1;
  }
  if (is_ps1(p)) { o->n_colours = 1; u->temps |= 1; }
  if (p->pixel && p->major < 3) {
    for (int i = 0; i < 2; i++) if (u->v_used & (1u << i)) if (add_in(o, 10, i, i, 15, 0)) return -1;
    for (int i = 0; i < 8; i++) if (u->t_used & (1u << i)) if (add_in(o, 5, i, i, 15, 0)) return -1;
    if (u->v_used & ~3u) return fail("colour register out of range");
  }
  if (!p->pixel) {
    for (int i = 0; i < 16; i++) if (u->v_used & (1u << i)) {
      int found = 0; for (int k = 0; k < o->n_in; k++) if (o->in[k].reg == i) found = 1;
      if (!found) return fail("input v%d is read without a dcl", i);
    }
    /* attributes go by register number */
    for (int i = 1; i < o->n_in; i++) for (int k = i; k > 0 && o->in[k].reg < o->in[k - 1].reg; k--) {
      __typeof__(o->in[0]) t = o->in[k]; o->in[k] = o->in[k - 1]; o->in[k - 1] = t; }
    if (p->major == 3 && u->pos_reg < 0) return fail("vertex shader without a position output");
  }
  if (u->rel_const) {
    if (p->pixel) return fail("relative constant addressing in a pixel shader");
    o->max_const = 256;
  }
  return 0;
}

int pk_shader_scan(const u32 *code, size_t max_words, PkShaderInfo *out) {
  Prog p; Uses u;
  int r = parse(code, max_words, &p);
  if (!r) r = scan(&p, out, &u);
  free(p.ins);
  return r;
}

/* ---- the common part of every source ---- */
static const char *PRELUDE =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct PkDraw { float4 half_pixel, fog_colour; float alpha_ref, fog_start, fog_end, fog_density; uint bools, pad0, pad1, pad2; float4 bump[6], bump_lum[6]; };\n"
"struct PkRegs { float4 v[16]; float4 t[8]; float4 pos; float4 o[16]; float4 col[4]; float face; float2 vpos; float depth; int killed; };\n"
"#define PK_BIG as_type<float>(0x7f7fffffu)\n"
/* Direct3D 9 arithmetic: no infinities out of the reciprocals and logarithms, saturate turns NaN into 0 */
"static inline float4 pk_sat(float4 x) { return fmin(fmax(x, float4(0.0)), float4(1.0)); }\n"
"static inline float pk_rcp(float x) { return x == 0.0 ? copysign(PK_BIG, x) : 1.0 / x; }\n"
"static inline float pk_rsq(float x) { float a = fabs(x); return a == 0.0 ? PK_BIG : rsqrt(a); }\n"
"static inline float pk_log(float x) { float a = fabs(x); return a == 0.0 ? -PK_BIG : log2(a); }\n"
"static inline float pk_exp(float x) { return fmin(exp2(x), PK_BIG); }\n"
"static inline float pk_pow(float x, float y) { float a = fabs(x); if (y == 0.0) return 1.0; if (a == 0.0) return y > 0.0 ? 0.0 : PK_BIG; return fmin(pow(a, y), PK_BIG); }\n"
"static inline float4 pk_nrm(float4 v) { float n = dot(v.xyz, v.xyz); return n == 0.0 ? float4(0.0) : v * rsqrt(n); }\n"
"static inline float4 pk_lit(float4 s) { float p = fmin(fmax(s.w, -127.9961), 127.9961); float4 d = float4(1.0, 0.0, 0.0, 1.0); if (s.x > 0.0) { d.y = s.x; if (s.y > 0.0) d.z = pk_pow(s.y, p); } return d; }\n"
"static inline int4 pk_int(float4 x) { return int4(fmin(fmax(x, float4(-32768.0)), float4(32767.0))); }\n"
"static inline float4 pk_dz(float4 s) { if (s.z == 0.0) s.xy = float2(1.0); else s.xy /= s.z; return s; }\n"
"static inline float4 pk_dw(float4 s) { if (s.w == 0.0) s.xy = float2(1.0); else s.xy /= s.w; return s; }\n"
"#ifndef PK_TEST\n"
"#define PK_DFDX(x) dfdx(x)\n"
"#define PK_DFDY(x) dfdy(x)\n"   /* window y grows downwards in Metal and in Direct3D 9 alike, so dsy needs no change of sign */
"#define PK_SAMPLE(n, type, c) pk_##type(tx##n, sm##n, c)\n"
"#define PK_SAMPLE_BIAS(n, type, c, b) pk_##type##_bias(tx##n, sm##n, c, b)\n"
"#define PK_SAMPLE_LOD(n, type, c, l) pk_##type##_lod(tx##n, sm##n, c, l)\n"
"#define PK_SAMPLE_GRAD(n, type, c, x, y) pk_##type##_grad(tx##n, sm##n, c, x, y)\n"
"#define PK_TEXPARAM(n, type) , type<float> tx##n, sampler sm##n\n"
"#define PK_DEPTHPARAM(n, type) , type<float> tx##n, sampler sm##n\n"
"#define PK_TEXARG(n) , tx##n, sm##n\n"
"#endif\n";

/* the sampling functions for one kind of sampler; only those a shader uses are written */
static const char *sampler_funcs(int type, int depth) {
  if (depth) return type == 3 ?
    "static inline float4 pk_zcube(depthcube<float> t, sampler s, float4 c) { return float4(t.sample_compare(s, c.xyz, saturate(c.w))); }\n" :
    "static inline float4 pk_z2d(depth2d<float> t, sampler s, float4 c) { return float4(t.sample_compare(s, c.xy, saturate(c.z))); }\n";
  if (type == 2) return "static inline float4 pk_2d(texture2d<float> t, sampler s, float4 c) { return t.sample(s, c.xy); }\n";
  if (type == 3) return "static inline float4 pk_cube(texturecube<float> t, sampler s, float4 c) { return t.sample(s, c.xyz); }\n";
  return "static inline float4 pk_3d(texture3d<float> t, sampler s, float4 c) { return t.sample(s, c.xyz); }\n";
}

/* ---- writing ---- */
typedef struct { char *s; size_t n, cap; } Str;
static void put(Str *s, const char *fmt, ...) {
  va_list a; va_start(a, fmt); int need = vsnprintf(0, 0, fmt, a); va_end(a);
  if (s->n + need + 1 > s->cap) { s->cap = (s->n + need + 1) * 2 + 4096; s->s = realloc(s->s, s->cap); }
  va_start(a, fmt); vsnprintf(s->s + s->n, need + 1, fmt, a); va_end(a); s->n += need;
}
typedef struct { const Prog *p; const PkShaderInfo *info; const PkShaderOptions *opt; const Uses *u; const char *name; Str *s; int depth_call, loop_n; } Gen;

static const char XYZW[] = "xyzw";
static void mask_str(int mask, char *out) { int n = 0; for (int i = 0; i < 4; i++) if (mask & (1 << i)) out[n++] = XYZW[i]; out[n] = 0; }

/* what a sampler is, for the names in the source */
static int sampler_type(const Gen *g, int n) {
  int t = g->info->sampler_type[n];
  if (is_ps1(g->p) && n < 8 && g->opt->sampler_type1x[n]) t = g->opt->sampler_type1x[n];
  return t;
}
static int sampler_depth(const Gen *g, int n) { return (g->opt->shadow >> n) & 1; }
static const char *type_tag(const Gen *g, int n) {
  int t = sampler_type(g, n);
  if (sampler_depth(g, n)) return t == 3 ? "zcube" : "z2d";
  return t == 3 ? "cube" : t == 4 ? "3d" : "2d";
}
static const char *metal_type(const Gen *g, int n) {
  int t = sampler_type(g, n);
  if (sampler_depth(g, n)) return t == 3 ? "depthcube" : "depth2d";
  return t == 3 ? "texturecube" : t == 4 ? "texture3d" : "texture2d";
}

/* the bare register that a source names, k rows further for the matrix instructions */
static int base_expr(Gen *g, const Arg *a, int k, char *out, size_t cap) {
  int n = a->num + k; const Prog *p = g->p;
  switch (a->type) {
    case TEMP: snprintf(out, cap, "r%d", n); return 0;
    case INPUT:
      if (a->rel) {
        if (p->major >= 3 && !a->rel_loop && p->pixel) return fail("input relative to a0 in a pixel shader");
        if (a->rel_loop) snprintf(out, cap, "R.v[clamp(aL + %d, 0, 15)]", n);
        else snprintf(out, cap, "R.v[clamp(a0.%c + %d, 0, 15)]", XYZW[a->rel_comp], n);
      } else snprintf(out, cap, "R.v[%d]", n);
      return 0;
    case CONST: {
      if (a->rel) {
        char idx[64];
        if (a->rel_loop) snprintf(idx, sizeof idx, "aL + %d", n); else snprintf(idx, sizeof idx, "a0.%c + %d", XYZW[a->rel_comp], n);
        int defs = 0; for (int i = 0; i < 256; i++) defs |= g->u->fdef[i];
        if (defs) snprintf(out, cap, "%s_c(c, %s)", g->name, idx); else snprintf(out, cap, "c[clamp(%s, 0, 255)]", idx);
        return 0;
      }
      if (g->u->fdef[n]) {
        const u32 *v = g->u->fval[n];
        snprintf(out, cap, "as_type<float4>(uint4(0x%08xu, 0x%08xu, 0x%08xu, 0x%08xu))", v[0], v[1], v[2], v[3]);
      } else snprintf(out, cap, "c[%d]", n);
      if (is_ps1(p)) { char t[200]; snprintf(t, sizeof t, "clamp(%s, -1.0, 1.0)", out); snprintf(out, cap, "%s", t); }
      return 0;
    }
    case ADDR:
      if (!p->pixel) return fail("a0 read as a value");
      if (is_ps13(p)) snprintf(out, cap, "tr%d", n); else snprintf(out, cap, "R.t[%d]", n);
      return 0;
    case MISC: if (a->num == 0) snprintf(out, cap, "float4(R.vpos, 0.0, 1.0)"); else snprintf(out, cap, "float4(R.face)"); return 0;
    case PREDICATE: snprintf(out, cap, "float4(p0)"); return 0;
  }
  return fail("unsupported source register file %d", a->type);
}

/* a float4 source: register, swizzle, then modifier */
static int src_expr(Gen *g, const Arg *a, int k, char *out, size_t cap) {
  char base[240], sw[8] = "", x[256];
  if (base_expr(g, a, k, base, sizeof base)) return -1;
  if (a->swz != 0xe4) { sw[0] = '.'; for (int i = 0; i < 4; i++) sw[1 + i] = XYZW[(a->swz >> (2 * i)) & 3]; sw[5] = 0; }
  snprintf(x, sizeof x, "%s%s", base, sw);
  static const char *MOD[14] = {"%s", "(-%s)", "(%s - 0.5)", "(0.5 - %s)", "((%s - 0.5) * 2.0)", "((0.5 - %s) * 2.0)",
    "(1.0 - %s)", "(%s * 2.0)", "(%s * -2.0)", "pk_dz(%s)", "pk_dw(%s)", "fabs(%s)", "(-fabs(%s))", "%s"};
  if (a->mod >= 13) return fail("unsupported source modifier %d", a->mod);
  snprintf(out, cap, MOD[a->mod], x);
  return 0;
}

/* a boolean source (b# or p0.c), with "not" */
static int bool_expr(Gen *g, const Arg *a, char *out, size_t cap) {
  const char *no = a->mod == 13 ? "!" : "";
  if (a->type == CONSTBOOL) {
    if (g->u->bdef[a->num] >= 0) snprintf(out, cap, "%s%s", no, g->u->bdef[a->num] ? "true" : "false");
    else snprintf(out, cap, "%s(((u.bools >> %d) & 1u) != 0u)", no, a->num);
    return 0;
  }
  if (a->type == PREDICATE) { snprintf(out, cap, "%sp0.%c", no, XYZW[a->swz & 3]); return 0; }
  return fail("a condition from register file %d", a->type);
}

static int int_expr(Gen *g, const Arg *a, char *out, size_t cap) {
  if (a->type != CONSTINT) return fail("a loop count from register file %d", a->type);
  if (g->u->idef[a->num]) { const u32 *v = g->u->ival[a->num]; snprintf(out, cap, "int4(%d, %d, %d, %d)", (int)v[0], (int)v[1], (int)v[2], (int)v[3]); }
  else snprintf(out, cap, "ic[%d]", a->num);
  return 0;
}

/* where the destination lives */
static int dst_name(Gen *g, const Arg *a, char *out, size_t cap) {
  int n = a->num; const Prog *p = g->p;
  switch (a->type) {
    case TEMP: snprintf(out, cap, "r%d", n); return 0;
    case ADDR: if (p->pixel) snprintf(out, cap, "tr%d", n); else snprintf(out, cap, "a0"); return 0;
    case RASTOUT: if (n == 0) snprintf(out, cap, "R.pos"); else snprintf(out, cap, "R.o[%d]", n == 1 ? 10 : 11); return 0;
    case ATTROUT: snprintf(out, cap, "R.o[%d]", n); return 0;
    case OUTPUT:
      if (p->major < 3) snprintf(out, cap, "R.o[%d]", 2 + n);
      else if (a->rel) {
        if (a->rel_loop) snprintf(out, cap, "R.o[clamp(aL + %d, 0, 15)]", n); else snprintf(out, cap, "R.o[clamp(a0.%c + %d, 0, 15)]", XYZW[a->rel_comp], n);
      } else if (n == g->u->pos_reg) snprintf(out, cap, "R.pos"); else snprintf(out, cap, "R.o[%d]", n);
      return 0;
    case COLOROUT: snprintf(out, cap, "R.col[%d]", n); return 0;
    case PREDICATE: snprintf(out, cap, "p0"); return 0;
  }
  return fail("unsupported destination register file %d", a->type);
}

/* store the float4 expression val: shift, saturate, write mask, predicate */
static int store(Gen *g, const Ins *in, const char *val) {
  Str *s = g->s; const Arg *a = &in->dst; char name[64], m[8];
  put(s, "{ float4 w = %s;", val);
  if (a->shift) { if (a->shift > 0) put(s, " w *= %d.0;", 1 << a->shift); else put(s, " w *= %.6f;", 1.0 / (1 << -a->shift)); }
  if (a->rmod & 1) put(s, " w = pk_sat(w);");
  int mask = a->mask;
  if (a->type == DEPTHOUT) { if (in->predicated) return fail("predicated depth write"); put(s, " R.depth = w.x; }\n"); return 0; }
  if (dst_name(g, a, name, sizeof name)) return -1;
  int is_int = a->type == ADDR && !g->p->pixel;
  if (in->predicated) {
    const Arg *pr = &in->pred;
    for (int i = 0; i < 4; i++) if (mask & (1 << i)) {
      put(s, " if (%sp0.%c) %s.%c = ", pr->mod == 13 ? "!" : "", XYZW[(pr->swz >> (2 * i)) & 3], name, XYZW[i]);
      if (a->type == PREDICATE) put(s, "w.%c != 0.0;", XYZW[i]);
      else if (is_int) put(s, "pk_int(w).%c;", XYZW[i]); else put(s, "w.%c;", XYZW[i]);
    }
  } else if (mask) {
    mask_str(mask, m);
    if (a->type == PREDICATE) put(s, " %s.%s = (w != 0.0).%s;", name, m, m);
    else if (is_int) put(s, " %s.%s = pk_int(w).%s;", name, m, m);
    else put(s, " %s.%s = w.%s;", name, m, m);
  }
  put(s, " }\n");
  return 0;
}

static const char *CMPOP[8] = {0, ">", "==", ">=", "<", "!=", "<=", 0};

/* sample stage/sampler n at coord; how: 0 plain, 1 bias, 2 lod, 3 gradients */
static int sample_expr(Gen *g, int n, const char *coord, int how, const char *x, const char *y, char *out, size_t cap) {
  int t = sampler_type(g, n), z = sampler_depth(g, n);
  if (t < 2 || t > 4) return fail("sampler %d of unknown type", n);
  if (z && t == 4) return fail("a depth sampler cannot be a volume");
  if (!g->p->pixel && how != 2) return fail("vertex texture fetch without texldl");
  if (z && how == 3) how = 0;                   /* Metal has no gradients with comparison everywhere */
  if (how == 0) snprintf(out, cap, "PK_SAMPLE(%d, %s, %s)", n, type_tag(g, n), coord);
  else if (how == 1) snprintf(out, cap, "PK_SAMPLE_BIAS(%d, %s, %s, %s)", n, type_tag(g, n), coord, x);
  else if (how == 2) snprintf(out, cap, "PK_SAMPLE_LOD(%d, %s, %s, %s)", n, type_tag(g, n), coord, x);
  else snprintf(out, cap, "PK_SAMPLE_GRAD(%d, %s, %s, %s, %s)", n, type_tag(g, n), coord, x, y);
  return 0;
}

static int block(Gen *g, int from, int sub);

/* one instruction. val: when not 0 the result is left there (co-issue) instead of being stored */
static int instruction(Gen *g, const Ins *in, const char *hold, const Ins *held) {
  Str *s = g->s; const Prog *p = g->p; int op = in->op, n = in->dst.num;
  char q[4][256], e[900], a[300];
  if (op == TEXKILL) {
    char reg[64], m[8]; int mask = in->dst.mask & 7;
    if (in->dst.type == TEMP) snprintf(reg, sizeof reg, "r%d", n);
    else if (in->dst.type == INPUT) snprintf(reg, sizeof reg, "R.v[%d]", n);
    else snprintf(reg, sizeof reg, "R.t[%d]", n);     /* ps_1_1 to 1.3 test the coordinates, not the register */
    if (p->major < 2) mask = 7;
    if (in->predicated) return fail("predicated texkill");
    mask_str(mask, m);
    if (mask) put(s, "if (%sany(%s.%s < 0.0)%s) R.killed = 1;\n", mask & (mask - 1) ? "" : "(", reg, m, mask & (mask - 1) ? "" : ")");
    goto flush;
  }
  int rows = rows_of(op);
  put(s, "{");
  for (int i = 0; i < in->nsrc; i++) {
    const Arg *x = &in->src[i];
    if (x->type == SAMPLER) continue;
    if (i == 1 && rows > 1) continue;
    if (op == SINCOS && i) continue;
    if (op == SGN && i) continue;
    if (src_expr(g, x, 0, q[i], sizeof q[i])) return -1;
    put(s, " float4 q%d = %s;", i, q[i]);
  }
  e[0] = 0;
  switch (op) {
    case MOV:
      if (!p->pixel && in->dst.type == ADDR) snprintf(e, sizeof e, "floor(q0)"); else snprintf(e, sizeof e, "q0");
      break;
    case MOVA: snprintf(e, sizeof e, "round(q0)"); break;
    case ADD: snprintf(e, sizeof e, "q0 + q1"); break;
    case SUB: snprintf(e, sizeof e, "q0 - q1"); break;
    case MUL: snprintf(e, sizeof e, "q0 * q1"); break;
    case MAD: snprintf(e, sizeof e, "q0 * q1 + q2"); break;
    case RCP: snprintf(e, sizeof e, "float4(pk_rcp(q0.w))"); break;
    case RSQ: snprintf(e, sizeof e, "float4(pk_rsq(q0.w))"); break;
    case EXP: snprintf(e, sizeof e, "float4(pk_exp(q0.w))"); break;
    case LOG: case LOGP: snprintf(e, sizeof e, "float4(pk_log(q0.w))"); break;
    case EXPP:
      if (!p->pixel && p->major == 1) snprintf(e, sizeof e, "float4(pk_exp(floor(q0.w)), q0.w - floor(q0.w), pk_exp(q0.w), 1.0)");
      else snprintf(e, sizeof e, "float4(pk_exp(q0.w))");
      break;
    case DP3: snprintf(e, sizeof e, "float4(dot(q0.xyz, q1.xyz))"); break;
    case DP4: snprintf(e, sizeof e, "float4(dot(q0, q1))"); break;
    case DP2ADD: snprintf(e, sizeof e, "float4(dot(q0.xy, q1.xy) + q2.x)"); break;
    case MIN: snprintf(e, sizeof e, "select(q1, q0, q0 < q1)"); break;
    case MAX: snprintf(e, sizeof e, "select(q1, q0, q0 >= q1)"); break;
    case SLT: snprintf(e, sizeof e, "float4(q0 < q1)"); break;
    case SGE: snprintf(e, sizeof e, "float4(q0 >= q1)"); break;
    case LIT: snprintf(e, sizeof e, "pk_lit(float4(q0.x, q0.y, 0.0, q0.w))"); break;
    case DST: snprintf(e, sizeof e, "float4(1.0, q0.y * q1.y, q0.z, q1.w)"); break;
    case LRP: snprintf(e, sizeof e, "q0 * (q1 - q2) + q2"); break;
    case FRC: snprintf(e, sizeof e, "q0 - floor(q0)"); break;
    case M4X4: case M4X3: case M3X4: case M3X3: case M3X2: {
      int four = op == M4X4 || op == M4X3;
      size_t len = (size_t)snprintf(e, sizeof e, "float4(");
      for (int r = 0; r < 4; r++) {
        if (r < rows) {
          if (src_expr(g, &in->src[1], r, q[1], sizeof q[1])) return -1;
          put(s, " float4 m%d = %s;", r, q[1]);
          len += snprintf(e + len, sizeof e - len, four ? "dot(q0, m%d)" : "dot(q0.xyz, m%d.xyz)", r);
        } else len += snprintf(e + len, sizeof e - len, "0.0");
        len += snprintf(e + len, sizeof e - len, r < 3 ? ", " : ")");
      }
      break;
    }
    case POW: snprintf(e, sizeof e, "float4(pk_pow(q0.w, q1.w))"); break;
    case CRS: snprintf(e, sizeof e, "float4(cross(q0.xyz, q1.xyz), 0.0)"); break;
    case SGN: snprintf(e, sizeof e, "float4(q0 > 0.0) - float4(q0 < 0.0)"); break;
    case ABS: snprintf(e, sizeof e, "fabs(q0)"); break;
    case NRM: snprintf(e, sizeof e, "pk_nrm(q0)"); break;
    case SINCOS: snprintf(e, sizeof e, "float4(cos(q0.w), sin(q0.w), 0.0, 0.0)"); break;
    case CMP: snprintf(e, sizeof e, "select(q2, q1, q0 >= 0.0)"); break;
    case CND: snprintf(e, sizeof e, "select(q2, q1, q0 > 0.5)"); break;
    case DSX: if (!p->pixel) return fail("dsx in a vertex shader"); snprintf(e, sizeof e, "PK_DFDX(q0)"); break;
    case DSY: if (!p->pixel) return fail("dsy in a vertex shader"); snprintf(e, sizeof e, "PK_DFDY(q0)"); break;
    case SETP:
      if ((in->ctrl & 7) < 1 || (in->ctrl & 7) > 6) return fail("setp with an unknown comparison");
      snprintf(e, sizeof e, "float4(q0 %s q1)", CMPOP[in->ctrl & 7]);
      break;
    case TEXCOORD:
      if (is_ps13(p)) snprintf(e, sizeof e, "float4(pk_sat(R.t[%d]).xyz, 1.0)", n); else snprintf(e, sizeof e, "q0");
      break;
    case TEX:
      if (p->major >= 2) {
        const Arg *sm = &in->src[1];
        if (sm->type != SAMPLER) return fail("texld without a sampler");
        char coord[64] = "q0";
        if (in->ctrl & 1) snprintf(coord, sizeof coord, "(q0 / q0.w)");
        if (sample_expr(g, sm->num, coord, in->ctrl & 2 ? 1 : 0, "q0.w", 0, a, sizeof a)) return -1;
      } else if (p->minor == 4) { if (sample_expr(g, n, "q0", 0, 0, 0, a, sizeof a)) return -1; }
      else { char c[32]; snprintf(c, sizeof c, "R.t[%d]", n); if (sample_expr(g, n, c, 0, 0, 0, a, sizeof a)) return -1; }
      goto swizzled;
    case TEXLDL: case TEXLDD: {
      const Arg *sm = &in->src[1];
      if (sm->type != SAMPLER) return fail("%s without a sampler", opname(op));
      if (sample_expr(g, sm->num, "q0", op == TEXLDL ? 2 : 3, op == TEXLDL ? "q0.w" : "q2", "q3", a, sizeof a)) return -1;
      goto swizzled;
    }
    case TEXREG2AR: case TEXREG2GB: case TEXREG2RGB:
      if (!is_ps13(p)) return fail("%s outside ps_1_1 to 1.3", opname(op));
      if (sample_expr(g, n, op == TEXREG2AR ? "q0.wxxx" : op == TEXREG2GB ? "q0.yzzz" : "q0", 0, 0, 0, e, sizeof e)) return -1;
      break;
    case TEXBEM: case TEXBEML: {
      if (!is_ps13(p)) return fail("%s outside ps_1_1 to 1.3", opname(op));
      put(s, " float4 b = u.bump[%d]; float4 t = R.t[%d]; t.x += b.x * q0.x + b.z * q0.y; t.y += b.y * q0.x + b.w * q0.y;", n, n);
      if (sample_expr(g, n, "t", 0, 0, 0, a, sizeof a)) return -1;
      if (op == TEXBEML) snprintf(e, sizeof e, "%s * saturate(q0.z * u.bump_lum[%d].x + u.bump_lum[%d].y)", a, n, n);
      else snprintf(e, sizeof e, "%s", a);
      break;
    }
    case BEM:
      if (!(p->pixel && p->major == 1 && p->minor == 4) || n > 5) return fail("bem outside ps_1_4");
      snprintf(e, sizeof e, "float4(q0.x + u.bump[%d].x * q1.x + u.bump[%d].z * q1.y, q0.y + u.bump[%d].y * q1.x + u.bump[%d].w * q1.y, 0.0, 0.0)", n, n, n, n);
      break;
    case TEXM3X2PAD: case TEXM3X3PAD: {
      /* the row this pad stands for follows from the instructions after it */
      if (!is_ps13(p)) return fail("%s outside ps_1_1 to 1.3", opname(op));
      int row = 0, i = (int)(in - p->ins);
      if (op == TEXM3X3PAD && i > 0 && p->ins[i - 1].op == TEXM3X3PAD) row = 1;
      put(s, " mx.%c = dot(R.t[%d].xyz, q0.xyz); }\n", XYZW[row], n);
      goto flush;
    }
    case TEXM3X2TEX:
      put(s, " mx.y = dot(R.t[%d].xyz, q0.xyz);", n);
      if (sample_expr(g, n, "float4(mx.xy, 0.0, 0.0)", 0, 0, 0, e, sizeof e)) return -1;
      break;
    case TEXM3X2DEPTH:
      put(s, " mx.y = dot(R.t[%d].xyz, q0.xyz); R.depth = mx.y == 0.0 ? 1.0 : mx.x / mx.y; }\n", n);
      goto flush;
    case TEXM3X3TEX: case TEXM3X3: case TEXM3X3SPEC: case TEXM3X3VSPEC:
      if (!is_ps13(p) || n < 2) return fail("%s needs two pads before it", opname(op));
      put(s, " mx.z = dot(R.t[%d].xyz, q0.xyz);", n);
      if (op == TEXM3X3) { snprintf(e, sizeof e, "float4(mx.xyz, 1.0)"); break; }
      if (op == TEXM3X3TEX) { if (sample_expr(g, n, "float4(mx.xyz, 0.0)", 0, 0, 0, e, sizeof e)) return -1; break; }
      if (op == TEXM3X3SPEC) put(s, " float3 eye = q1.xyz;"); else put(s, " float3 eye = float3(R.t[%d].w, R.t[%d].w, R.t[%d].w);", n - 2, n - 1, n);
      put(s, " float4 refl = float4(2.0 * dot(mx.xyz, eye) / dot(mx.xyz, mx.xyz) * mx.xyz - eye, 0.0);");
      if (sample_expr(g, n, "refl", 0, 0, 0, e, sizeof e)) return -1;
      break;
    case TEXDP3TEX:
      if (!is_ps13(p)) return fail("texdp3tex outside ps_1_2 and 1.3");
      put(s, " float4 t = float4(dot(R.t[%d].xyz, q0.xyz), 0.0, 0.0, 0.0);", n);
      if (sample_expr(g, n, "t", 0, 0, 0, e, sizeof e)) return -1;
      break;
    case TEXDP3: if (!is_ps13(p)) return fail("texdp3 outside ps_1_2 and 1.3"); snprintf(e, sizeof e, "float4(dot(R.t[%d].xyz, q0.xyz))", n); break;
    case TEXDEPTH:
      if (in->dst.type != TEMP) return fail("texdepth of an unsupported register");
      put(s, " R.depth = r%d.y == 0.0 ? 1.0 : min(r%d.x / r%d.y, 1.0); }\n", n, n, n);
      goto flush;
    default: return fail("unsupported instruction %s", opname(op));
  }
  goto done;
swizzled: {
    /* the sampler's swizzle applies to what was read */
    const Arg *sm = &in->src[1];
    if (p->major >= 2 && sm->swz != 0xe4) { char sw[5]; for (int i = 0; i < 4; i++) sw[i] = XYZW[(sm->swz >> (2 * i)) & 3]; sw[4] = 0; snprintf(e, sizeof e, "%s.%s", a, sw); }
    else snprintf(e, sizeof e, "%s", a);
  }
done:
  if (hold) {                                 /* co-issue: keep the result until the partner has read its sources */
    put(s, " %s = %s; }\n", hold, e);
    return 0;
  }
  put(s, " float4 d = %s;\n", e);
  if (held && store(g, held, "co")) return -1;
  if (store(g, in, "d")) return -1;
  put(s, "}\n");
  return 0;
flush:
  if (held && store(g, held, "co")) return -1;
  return 0;
}

static int find_label(const Prog *p, int l) {
  for (int i = 0; i < p->n; i++) if (p->ins[i].op == LABELOP && p->ins[i].nsrc && p->ins[i].src[0].num == l) return i;
  return -1;
}

/* a run of instructions: the main program (to its ret or the end), or a subroutine put in place where it is called (sm2+
 * has no recursion, so this ends; a ret inside flow control does not exist). */
static int block(Gen *g, int from, int sub) {
  Str *s = g->s; const Prog *p = g->p; int open = 0;
  char kinds[64]; int ids[64], nk = 0;
  for (int i = from; i < p->n; i++) {
    const Ins *in = &p->ins[i]; char x[300], y[300];
    switch (in->op) {
      case DCL: case DEF: case DEFI: case DEFB: case NOP: case PHASE: continue;
      case RET: if (open) return fail("ret inside flow control"); return 0;
      case LABELOP: return fail("label without a ret before it");
      case CALL: case CALLNZ: {
        int at = find_label(p, in->src[0].num);
        if (at < 0) return fail("call to a missing label");
        if (++g->depth_call > 16) return fail("calls nested too deeply");
        if (in->op == CALLNZ) { if (bool_expr(g, &in->src[1], x, sizeof x)) return -1; put(s, "if (%s) ", x); }
        put(s, "{\n");
        if (block(g, at + 1, 1)) return -1;
        put(s, "}\n"); g->depth_call--;
        continue;
      }
      case IF: if (bool_expr(g, &in->src[0], x, sizeof x)) return -1; put(s, "if (%s) {\n", x); if (nk == 64) return fail("too deeply nested"); kinds[nk++] = 'i'; open++; continue;
      case IFC: case BREAKC: {
        int c = in->ctrl & 7;
        if (c < 1 || c > 6) return fail("%s with an unknown comparison", opname(in->op));
        if (src_expr(g, &in->src[0], 0, x, sizeof x) || src_expr(g, &in->src[1], 0, y, sizeof y)) return -1;
        if (in->op == BREAKC) { put(s, "if ((%s).x %s (%s).x) break;\n", x, CMPOP[c], y); continue; }
        put(s, "if ((%s).x %s (%s).x) {\n", x, CMPOP[c], y); if (nk == 64) return fail("too deeply nested"); kinds[nk++] = 'i'; open++; continue;
      }
      case ELSE: if (!nk || kinds[nk - 1] != 'i') return fail("else without if"); put(s, "} else {\n"); continue;
      case ENDIF: if (!nk || kinds[nk - 1] != 'i') return fail("endif without if"); nk--; open--; put(s, "}\n"); continue;
      case REP: case LOOP: {
        if (int_expr(g, &in->src[in->op == LOOP], x, sizeof x)) return -1;
        int k = g->loop_n++;
        if (nk == 64) return fail("too deeply nested");
        if (in->op == LOOP) { put(s, "{ int4 it%d = %s; int was%d = aL; aL = it%d.y;\nfor (int n%d = 0; n%d < min(it%d.x, 255); n%d++, aL += it%d.z) {\n", k, x, k, k, k, k, k, k, k); ids[nk] = k; kinds[nk++] = 'l'; }
        else { put(s, "{ int4 it%d = %s;\nfor (int n%d = 0; n%d < min(it%d.x, 255); n%d++) {\n", k, x, k, k, k, k); kinds[nk++] = 'r'; }
        open++; continue;
      }
      case ENDREP: if (!nk || kinds[nk - 1] != 'r') return fail("endrep without rep"); nk--; open--; put(s, "} }\n"); continue;
      case ENDLOOP: {
        if (!nk || kinds[nk - 1] != 'l') return fail("endloop without loop");
        nk--; open--; put(s, "} aL = was%d; }\n", ids[nk]); continue;
      }
      case BREAK: put(s, "break;\n"); continue;
      case BREAKP: if (bool_expr(g, &in->src[0], x, sizeof x)) return -1; put(s, "if (%s) break;\n", x); continue;
      default: break;
    }
    /* co-issued pairs of ps_1_x run as one */
    if (is_ps1(p) && i + 1 < p->n && p->ins[i + 1].co && in->has_dst && in->op != TEXKILL) {
      put(s, "{ float4 co;\n");
      if (instruction(g, in, "co", 0) || instruction(g, &p->ins[i + 1], 0, in)) return -1;
      put(s, "}\n"); i++; continue;
    }
    if (instruction(g, in, 0, 0)) return -1;
  }
  if (sub) return fail("subroutine without a ret");
  if (open) return fail("flow control left open");
  return 0;
}

static const char *WRAP_PS =
"static inline bool pk_alpha(int f, float a, float ref) { return f == 1 ? false : f == 2 ? a < ref : f == 3 ? a == ref : f == 4 ? a <= ref : f == 5 ? a > ref : f == 6 ? a != ref : f == 7 ? a >= ref : true; }\n"
"static inline float pk_fogf(int mode, float z, constant PkDraw &u) { float f = mode == 2 ? exp(-z * u.fog_density) : mode == 3 ? exp(-(z * u.fog_density) * (z * u.fog_density)) : (u.fog_end - z) / (u.fog_end - u.fog_start); return fmin(fmax(f, 0.0), 1.0); }\n"
"constant int pk_afunc_ [[function_constant(0)]]; constant int pk_fog_ [[function_constant(1)]];\n"
"constant int pk_afunc = is_function_constant_defined(pk_afunc_) ? pk_afunc_ : 0;\n"
"constant int pk_fog = is_function_constant_defined(pk_fog_) ? pk_fog_ : 0;\n"
"constant bool pk_vfog = pk_fog == 1;\n";

static void sem_name(PkSem s, char *out) { sprintf(out, "u%d_%d", s.usage, s.index); }
static int sem_find(const PkSem *l, int n, PkSem s) { for (int i = 0; i < n; i++) if (l[i].usage == s.usage && l[i].index == s.index) return i; return -1; }

/* the textures, as parameters of the body (by macro, so that a test can leave them out) or of the entry */
static void texture_params(Gen *g, int entry) {
  for (int n = 0; n < 16; n++) if (g->info->samplers & (1u << n)) {
    if (entry) put(g->s, ", %s<float> tx%d [[texture(%d)]], sampler sm%d [[sampler(%d)]]", metal_type(g, n), n, n, n, n);
    else put(g->s, " %s(%d, %s)", sampler_depth(g, n) ? "PK_DEPTHPARAM" : "PK_TEXPARAM", n, metal_type(g, n));
  }
}

static int body(Gen *g) {
  Str *s = g->s; const Prog *p = g->p; const Uses *u = g->u;
  int defs = 0; for (int i = 0; i < 256; i++) defs |= u->fdef[i];
  if (u->rel_const && defs) {
    put(s, "static inline float4 %s_c(constant float4 *c, int i) { i = clamp(i, 0, 255); switch (i) {", g->name);
    for (int i = 0; i < 256; i++) if (u->fdef[i]) { const u32 *v = u->fval[i]; put(s, " case %d: return as_type<float4>(uint4(0x%08xu, 0x%08xu, 0x%08xu, 0x%08xu));", i, v[0], v[1], v[2], v[3]); }
    put(s, " } return c[i]; }\n");
  }
  put(s, "static void %s_body(thread PkRegs &R, constant float4 *c, constant int4 *ic, constant PkDraw &u", g->name);
  texture_params(g, 0);
  put(s, ") {\n");
  for (int i = 0; i < 32; i++) if (u->temps & (1u << i)) put(s, "float4 r%d = float4(0.0);\n", i);
  if (is_ps13(p)) { for (int i = 0; i < 4; i++) if (u->t_used & (1u << i)) put(s, "float4 tr%d = R.t[%d];\n", i, i); }
  put(s, "int4 a0 = int4(0); int aL = 0; bool4 p0 = bool4(false); float4 mx = float4(0.0);\n");
  put(s, "R.killed = 0; R.depth = 0.0;\n");
  if (p->pixel) put(s, "for (int i = 0; i < 4; i++) R.col[i] = float4(0.0);\n");
  else {
    put(s, "R.pos = float4(0.0); for (int i = 0; i < 16; i++) R.o[i] = float4(0.0);\n");
    if (p->major < 3) {
      if (!(u->written[ATTROUT] & 1)) put(s, "R.o[0] = float4(1.0);\n");
      if (!(u->written[RASTOUT] & 2)) put(s, "R.o[10] = float4(1.0, 0.0, 0.0, 0.0);\n");
    } else for (int i = 0; i < g->info->n_out; i++)
      if (g->info->out[i].sem.usage == 10 && !g->info->out[i].sem.index && !(u->written[OUTPUT] & (1u << g->info->out[i].reg)))
        put(s, "R.o[%d] = float4(1.0);\n", g->info->out[i].reg);
  }
  if (block(g, 0, 0)) return -1;
  if (!p->pixel && p->major < 3) put(s, "R.o[0] = pk_sat(R.o[0]); R.o[1] = pk_sat(R.o[1]);\n");
  if (is_ps1(p)) put(s, "R.col[0] = pk_sat(r0);\n");
  put(s, "}\n");
  return 0;
}

static void vertex_entry(Gen *g) {
  Str *s = g->s; const PkShaderInfo *f = g->info; const PkShaderOptions *o = g->opt; const char *nm = g->name; char m[8], sn[16];
  int present = 0;
  for (int i = 0; i < f->n_in; i++) if (!(o->absent & (1u << i))) present++;
  if (present) {
    put(s, "struct %s_in {", nm);
    for (int i = 0; i < f->n_in; i++) if (!(o->absent & (1u << i)))
      put(s, " %s a%d [[attribute(%d)]];", o->int_inputs & (1u << i) ? "uint4" : o->sint_inputs & (1u << i) ? "int4" : "float4", i, i);
    put(s, " };\n");
  }
  /* what goes out: the shader's own semantics, those the pixel shader wants, and the fog of the old models */
  PkSem out[40]; int n = 0;
  for (int i = 0; i < f->n_out; i++) if (f->out[i].sem.usage != 4 && sem_find(out, n, f->out[i].sem) < 0) out[n++] = f->out[i].sem;
  if (f->major < 3) { PkSem fog = {11, 0}; if (sem_find(out, n, fog) < 0) out[n++] = fog; }
  for (int i = 0; i < o->n_want && i < 16; i++) if (sem_find(out, n, o->want[i]) < 0) out[n++] = o->want[i];
  put(s, "struct %s_out { float4 pos [[position, invariant]];", nm);
  for (int i = 0; i < n; i++) { sem_name(out[i], sn); put(s, " float4 %s [[user(%s)]];", sn, sn); }
  if (o->point_size) put(s, " float psize [[point_size]];");
  put(s, " };\nvertex %s_out %s(", nm, nm);
  if (present) put(s, "%s_in in [[stage_in]], ", nm);
  put(s, "constant float4 *c [[buffer(16)]], constant int4 *ic [[buffer(17)]], constant PkDraw &u [[buffer(18)]]");
  texture_params(g, 1);
  put(s, ") {\nPkRegs R = {};\n");
  for (int i = 0; i < f->n_in; i++) {
    mask_str(f->in[i].mask, m);
    if (o->absent & (1u << i)) put(s, "R.v[%d] = float4(0.0, 0.0, 0.0, 1.0);\n", f->in[i].reg);
    else put(s, "R.v[%d] = float4(in.a%d);\n", f->in[i].reg, i);
  }
  put(s, "%s_body(R, c, ic, u", nm);
  for (int k = 0; k < 16; k++) if (f->samplers & (1u << k)) put(s, " PK_TEXARG(%d)", k);
  put(s, ");\n%s_out o = {};\no.pos = R.pos; o.pos.xy = o.pos.xy * u.half_pixel.zw + u.half_pixel.xy * o.pos.w;\n", nm);
  for (int i = 0; i < n; i++) {
    int found = 0; sem_name(out[i], sn);
    for (int k = 0; k < f->n_out; k++) if (f->out[k].sem.usage == out[i].usage && f->out[k].sem.index == out[i].index) {
      mask_str(f->major < 3 ? 15 : f->out[k].mask, m);
      put(s, "o.%s.%s = R.o[%d].%s;\n", sn, m, f->out[k].reg, m); found = 1;
    }
    if (found) continue;
    if (out[i].usage == 10 && !out[i].index) put(s, "o.%s = float4(1.0);\n", sn);
    else if (out[i].usage == 11 && !out[i].index && f->major < 3) put(s, "o.%s = R.o[10];\n", sn);
  }
  if (o->point_size) {
    int reg = -1; for (int k = 0; k < f->n_out; k++) if (f->out[k].sem.usage == 4) reg = f->out[k].reg;
    if (reg >= 0) put(s, "o.psize = R.o[%d].x;\n", reg); else put(s, "o.psize = 1.0;\n");
  }
  put(s, "return o; }\n");
}

static void pixel_entry(Gen *g) {
  Str *s = g->s; const PkShaderInfo *f = g->info; const char *nm = g->name; char m[8], sn[16];
  int old = f->major < 3, has_c0 = f->n_colours > 0, any = has_c0 || f->writes_depth;
  put(s, "%s", WRAP_PS);
  PkSem in[16]; int n = 0, centroid[16] = {0};
  for (int i = 0; i < f->n_in; i++) {
    int k = sem_find(in, n, f->in[i].sem);
    if (k < 0) { k = n; in[n++] = f->in[i].sem; }
    centroid[k] |= f->in[i].centroid;
  }
  put(s, "struct %s_in { float4 pos [[position]];", nm);
  for (int i = 0; i < n; i++) { sem_name(in[i], sn); put(s, " float4 %s [[user(%s)%s]];", sn, sn, centroid[i] ? ", centroid_perspective" : ""); }
  if (old) put(s, " float4 fogv [[user(u11_0), function_constant(pk_vfog)]];");
  put(s, " };\n");
  if (any) {
    put(s, "struct %s_out {", nm);
    for (int i = 0; i < f->n_colours; i++) put(s, " float4 c%d [[color(%d)]];", i, i);
    if (f->writes_depth) put(s, " float depth [[depth(any)]];");
    put(s, " };\nfragment %s_out %s(", nm, nm);
  } else put(s, "fragment void %s(", nm);
  put(s, "%s_in in [[stage_in]], bool front [[front_facing]], constant float4 *c [[buffer(16)]], constant int4 *ic [[buffer(17)]], constant PkDraw &u [[buffer(18)]]", nm);
  texture_params(g, 1);
  put(s, ") {\nPkRegs R = {};\nR.vpos = in.pos.xy - 0.5; R.face = front ? 1.0 : -1.0;\n");
  for (int i = 0; i < f->n_in; i++) {
    sem_name(f->in[i].sem, sn); mask_str(old ? 15 : f->in[i].mask, m);
    put(s, "R.%c[%d].%s = in.%s.%s;\n", old && f->in[i].sem.usage == 5 ? 't' : 'v', f->in[i].reg, m, sn, m);
  }
  put(s, "%s_body(R, c, ic, u", nm);
  for (int k = 0; k < 16; k++) if (f->samplers & (1u << k)) put(s, " PK_TEXARG(%d)", k);
  put(s, ");\n");
  if (f->kills) put(s, "if (R.killed) discard_fragment();\n");
  if (has_c0) {
    put(s, "if (pk_afunc != 0 && !pk_alpha(pk_afunc, R.col[0].w, u.alpha_ref)) discard_fragment();\n");
    if (old) put(s, "if (pk_vfog) R.col[0].rgb = mix(u.fog_colour.rgb, R.col[0].rgb, fmin(fmax(in.fogv.x, 0.0), 1.0));\n"
                    "else if (pk_fog >= 2) R.col[0].rgb = mix(u.fog_colour.rgb, R.col[0].rgb, pk_fogf(pk_fog, in.pos.z, u));\n");
  }
  if (any) {
    put(s, "%s_out o;\n", nm);
    for (int i = 0; i < f->n_colours; i++) put(s, "o.c%d = R.col[%d];\n", i, i);
    if (f->writes_depth) put(s, "o.depth = saturate(R.depth);\n");
    put(s, "return o;\n");
  }
  put(s, "}\n");
}

char *pk_shader_msl(const u32 *code, const PkShaderInfo *info, const PkShaderOptions *opt, const char *entry_name) {
  static const PkShaderOptions none;
  Prog p; PkShaderInfo scanned; Uses u; Str s = {0};
  if (!opt) opt = &none;
  if (!entry_name || !*entry_name || strlen(entry_name) > 64) { fail("bad entry name"); return 0; }
  if (parse(code, (size_t)1 << 24, &p) || scan(&p, &scanned, &u)) { free(p.ins); return 0; }
  Gen g = {&p, info, opt, &u, entry_name, &s, 0, 0};
  put(&s, "%s", PRELUDE);
  u32 done = 0;
  for (int n = 0; n < 16; n++) if (info->samplers & (1u << n)) {
    int t = sampler_type(&g, n), z = sampler_depth(&g, n), bit = 1 << (z * 8 + t);
    if (done & bit) continue;
    done |= bit;
    put(&s, "#ifndef PK_TEST\n%s", sampler_funcs(t, z));
    /* bias, level of detail and gradients */
    if (z) {
      const char *ty = t == 3 ? "depthcube" : "depth2d", *k = t == 3 ? "zcube" : "z2d", *co = t == 3 ? "c.xyz" : "c.xy", *ref = t == 3 ? "c.w" : "c.z";
      put(&s, "static inline float4 pk_%s_bias(%s<float> t, sampler s, float4 c, float b) { return float4(t.sample_compare(s, %s, saturate(%s), bias(b))); }\n", k, ty, co, ref);
      put(&s, "static inline float4 pk_%s_lod(%s<float> t, sampler s, float4 c, float l) { return float4(t.sample_compare(s, %s, saturate(%s), level(l))); }\n", k, ty, co, ref);
    } else {
      const char *ty = t == 3 ? "texturecube" : t == 4 ? "texture3d" : "texture2d", *k = t == 3 ? "cube" : t == 4 ? "3d" : "2d", *co = t == 2 ? "c.xy" : "c.xyz";
      const char *gr = t == 3 ? "gradientcube" : t == 4 ? "gradient3d" : "gradient2d", *gs = t == 2 ? ".xy" : ".xyz";
      put(&s, "static inline float4 pk_%s_bias(%s<float> t, sampler s, float4 c, float b) { return t.sample(s, %s, bias(b)); }\n", k, ty, co);
      put(&s, "static inline float4 pk_%s_lod(%s<float> t, sampler s, float4 c, float l) { return t.sample(s, %s, level(l)); }\n", k, ty, co);
      put(&s, "static inline float4 pk_%s_grad(%s<float> t, sampler s, float4 c, float4 x, float4 y) { return t.sample(s, %s, %s(x%s, y%s)); }\n", k, ty, co, gr, gs, gs);
    }
    put(&s, "#endif\n");
  }
  if (body(&g)) { free(s.s); free(p.ins); return 0; }
  if (p.pixel) pixel_entry(&g); else vertex_entry(&g);
  free(p.ins);
  return s.s;
}
