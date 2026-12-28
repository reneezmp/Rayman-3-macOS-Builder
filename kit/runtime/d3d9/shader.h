/* Direct3D 9 shader bytecode to Metal Shading Language.
 *
 * Models: vs_1_1, vs_2_0, vs_2_x, vs_3_0, ps_1_1 to ps_1_4, ps_2_0, ps_2_x, ps_3_0. What cannot be translated returns an
 * error that names it; nothing is ever silently dropped.
 *
 * Compile the source with: languageVersion 2.3, fastMathEnabled NO, preserveInvariance YES (without it [[invariant]] is
 * ignored). Make every function with newFunctionWithName:constantValues:error: (an empty MTLFunctionConstantValues is fine).
 *
 * The entry function is called entry_name; the shader itself is  static void <entry_name>_body(thread PkRegs &R, constant
 * float4 *c, constant int4 *ic, constant PkDraw &u, textures...), so that it can also be called from a compute kernel. A
 * caller that defines PK_TEST in front of the source supplies its own PK_SAMPLE..., PK_DFDX/Y, PK_TEXPARAM and PK_TEXARG.
 *
 * Bindings, the same in vertex and pixel functions (each stage has its own):
 *   buffer 16  float4 c[info.max_const]   bind at least 16 bytes even when max_const is 0
 *   buffer 17  int4   i[16]               read only when info.uses_int
 *   buffer 18  PkDraw
 *   texture n, sampler n                  s# of the shader (ps_1_x: the stage). A depth sampler (options.shadow) is a
 *                                         depth2d or depthcube, and its MTLSamplerState needs compareFunction LessEqual.
 * Vertex attribute i is info.in[i]. It is declared float4 (uint4 or int4 for the int_inputs and sint_inputs of the
 * options); a D3DCOLOR is bound as UChar4Normalized_BGRA. An input in options.absent has no attribute at all.
 * The vertex-to-pixel link is by name, [[user(uU_I)]] with U the D3DDECLUSAGE and I its index. Vertex models before 3
 * always put out FOG 0 (1 when the shader does not write it).
 *
 * Function constants of the pixel function (unset means off):
 *   0  int  alpha test, a D3DCMPFUNC (0 or 8: off) against PkDraw.alpha_ref, on the alpha of colour 0
 *   1  int  fog, pixel models before 3 only: 0 off, 1 vertex fog (factor from FOG 0), 2 exp, 3 exp2, 4 linear table fog
 *           by the pixel's z/w
 * Index 2 is free. 3 is left for flat shading, which is not done: Metal fixes interpolation in the source, so D3DSHADE_FLAT
 * would need a second translation and is not offered.
 *
 * Other differences from a real Direct3D 9 card: 0 * infinity is NaN (rcp, rsq and log give +-FLT_MAX, not infinity, so it
 * takes an overflow first); relative constant addressing is clamped to the array; D3DTSS projection of ps_1_x stages is
 * not applied; texldd on a depth sampler ignores the gradients. */
#ifndef PK_D3D9_SHADER_H
#define PK_D3D9_SHADER_H
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint32_t u32;

typedef struct { u8 usage, index; } PkSem;   /* D3DDECLUSAGE and its index */

typedef struct {
  int pixel, major, minor;
  /* Vertex inputs, or pixel inputs. For pixel models before 3, COLOR n is v<n> and TEXCOORD n is t<n> (the same reg
   * numbers in two files). mask: the components declared (1 x, 2 y, 4 z, 8 w). Pixel model 3 may have several entries
   * for one register. */
  int n_in; struct { PkSem sem; u8 reg, mask, centroid; } in[16];
  /* Vertex outputs, position left out. reg: the place in PkRegs.o; before model 3 that is oD0-1 0-1, oT0-7 2-9, oFog 10,
   * oPts 11. */
  int n_out; struct { PkSem sem; u8 reg, mask; } out[16];
  u32 samplers; u8 sampler_type[16];  /* used samplers, and 2 = 2D, 3 = cube, 4 = volume; ps_1_x: 2 unless options say */
  int max_const;   /* float constants to hand over: highest used + 1; 256 (vertex) / 224 or 32 (pixel) when relative */
  int uses_int, uses_bool, kills, writes_depth, n_colours, uses_vpos, uses_vface, instructions;
} PkShaderInfo;

typedef struct {
  u32 int_inputs, sint_inputs;  /* bit = place in info.in: the vertex data are unsigned / signed integers */
  u32 absent;                   /* inputs without data: they read (0,0,0,1) */
  int n_want; PkSem want[16];   /* what the pixel shader reads: put out even when not written (0; COLOR 0: 1,1,1,1) */
  u32 shadow;                   /* samplers holding depth textures: sampling returns the comparison with z */
  u32 sampler_type1x[8];        /* ps_1_x: type of each stage, 0 or 2 = 2D, 3 = cube, 4 = volume */
  int point_size;               /* also put out [[point_size]] (oPts, else 1) */
} PkShaderOptions;

/* Buffer 18. pos.xy = pos.xy * half_pixel.zw + half_pixel.xy * pos.w: Direct3D 9 has pixel centres at whole numbers,
 * Metal at halves. zw is normally 1. bools: bit n is b<n>. bump and bump_lum are for ps_1_x texbem, texbeml and bem: per
 * stage D3DTSS_BUMPENVMAT00, 01, 10, 11, and BUMPENVLSCALE, BUMPENVLOFFSET. */
typedef struct {
  float half_pixel[4], fog_colour[4];
  float alpha_ref, fog_start, fog_end, fog_density;
  u32 bools, pad[3];
  float bump[6][4], bump_lum[6][4];
} PkDraw;
_Static_assert(sizeof(PkDraw) == 256, "PkDraw as MSL sees it");

/* The registers the body works on (MSL, declared in the source): float4 v[16], t[8], pos, o[16], col[4]; float face;
 * float2 vpos; float depth; int killed. v and t go in (by register number), vpos and face too; the rest comes out. */

int pk_shader_scan(const u32 *code, size_t max_words, PkShaderInfo *out);   /* 0, or -1 with pk_shader_error() */
/* info must come from pk_shader_scan of the same code; opt may be 0. Returns malloc'ed MSL, or 0 with pk_shader_error(). */
char *pk_shader_msl(const u32 *code, const PkShaderInfo *info, const PkShaderOptions *opt, const char *entry_name);
const char *pk_shader_error(void);   /* per thread */
#endif
