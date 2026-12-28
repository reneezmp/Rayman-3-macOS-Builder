/* What the two halves of Direct3D 9 share: d3d9.c keeps the game's objects and state, metal9.m draws. */
#ifndef PK_D3D9_H
#define PK_D3D9_H
#include "win.h"
#include "com.h"
#include "display.h"

enum {      /* render states */
  RS_ZENABLE = 7, RS_FILLMODE = 8, RS_ZWRITE = 14, RS_ALPHATEST = 15, RS_SRCBLEND = 19, RS_DESTBLEND = 20, RS_CULL = 22, RS_ZFUNC = 23, RS_ALPHAREF = 24, RS_ALPHAFUNC = 25,
  RS_BLEND = 27, RS_FOG = 28, RS_FOGCOLOR = 34, RS_FOGTABLE = 35, RS_FOGSTART = 36, RS_FOGEND = 37, RS_FOGDENSITY = 38, RS_STENCIL = 52, RS_SFAIL = 53, RS_SZFAIL = 54,
  RS_SPASS = 55, RS_SFUNC = 56, RS_SREF = 57, RS_SMASK = 58, RS_SWRITEMASK = 59, RS_TFACTOR = 60, RS_CLIPPLANES = 152, RS_POINTSIZE = 154, RS_POINTSPRITE = 156, RS_POINTSCALE = 157,
  RS_WRITEMASK = 168, RS_BLENDOP = 171, RS_SCISSOR = 174, RS_SLOPEBIAS = 175, RS_TWOSIDED = 185, RS_CCW_SFAIL = 186, RS_CCW_SZFAIL = 187, RS_CCW_SPASS = 188, RS_CCW_SFUNC = 189,
  RS_WRITEMASK1 = 190, RS_BLENDFACTOR = 193, RS_SRGBWRITE = 194, RS_DEPTHBIAS = 195, RS_SEPARATE = 206, RS_SRCBLENDA = 207, RS_DESTBLENDA = 208, RS_BLENDOPA = 209 };
enum { SS_U = 1, SS_V, SS_W, SS_BORDER, SS_MAG, SS_MIN, SS_MIP, SS_BIAS, SS_MAXMIP, SS_ANISO, SS_SRGB };      /* sampler states */
enum { TSS_COLOROP = 1, TSS_COLORARG1, TSS_COLORARG2, TSS_ALPHAOP, TSS_ALPHAARG1, TSS_ALPHAARG2, TSS_COORD = 11, TSS_TRANSFORM = 24 };
#define SAMPLERS 20     /* 16 of the pixel shader, 4 of the vertex shader (Direct3D's numbers 257 to 260) */

/* All that SetXxx can change, in words, so that a state block can note which of them it holds. */
typedef struct {
  u32 render[210], sampler[SAMPLERS][14], stage[8][33];
  u32 vconst[256][4], pconst[224][4], vint[16][4], pint[16][4], vbool, pbool;
  u32 viewport[6], scissor[4], material[17], transform[9][16];      /* transforms: world, view, projection, texture 0 to 5 */
  u32 clip[6][4], offset[16], stride[16], freq[16], fvf;
  u32 objects[0];                    /* from here on: objects of the game, held by the state */
  u32 texture[SAMPLERS], stream[16], indices, vshader, pshader, decl;
} State;
#define WORDS (sizeof(State) / 4)
#define FIRST_OBJECT (offsetof(State, objects) / 4)

typedef struct { ComHeader h; u32 device, owner; u32 kind;       /* owner: the texture that it is a level of. kind: 1 surface, 2 volume */
  u32 face, level, w, hh, d, format, usage, pool, pitch, size, data, slot, locked, lock_flags, multisample; } Surface;
typedef struct { ComHeader h; u32 device, type;                  /* type: 3 plain, 4 volume, 5 cube */
  u32 w, hh, d, levels, usage, format, pool, slot, dirty[6], autogen, lod; u32 level[6 * 13]; } Texture;
typedef struct { ComHeader h; u32 device, size, usage, fvf, format, pool, data, slot, lock_offset, lock_size, lock_flags, locked; } Buffer;
typedef struct { ComHeader h; u32 device, code, words, slot; } Shader;
typedef struct { ComHeader h; u32 device, n, slot, fvf; struct { u16 stream, offset; u8 type, method, usage, index; } e[65]; } Decl;
typedef struct { ComHeader h; u32 device, type, issued, slot, serial; } Query;
#define OBJ(t, o) ((t *)(M + (o)))

/* What a format is made of: blocks of bw x bh pixels with so many bytes. 0 bytes: unknown. */
typedef struct { u8 bw, bh, bytes, depth; } Fmt;
Fmt fmt9(u32 f);
#define FOURCC(a, b, c, d) ((u32)(a) | (u32)(b) << 8 | (u32)(c) << 16 | (u32)(d) << 24)

/* metal9.m. A slot is the Metal side of an object; 0 = none yet */
void gfx9_init(void);
void gfx9_free(u32 slot);
void gfx9_target(u32 i, u32 surface);          /* 0 to 3 the colours, 4 the depth; surface 0 = none */
typedef struct { u32 prim, start, count, index_size; int base; u32 vertices, vertex_stride, indices, vertex_count; } Draw;      /* vertices, indices: guest memory of DrawPrimitiveUP, else 0 */
void gfx9_draw(const State *s, const Draw *d);
void gfx9_clear(const State *s, u32 n, u32 rects, u32 flags, u32 colour, float z, u32 stencil);
void gfx9_copy(u32 from, u32 from_rect, u32 to, u32 to_rect, u32 filter);
void gfx9_fill(u32 surface, u32 rect, u32 colour);
void gfx9_read(u32 surface, u32 out, u32 pitch);           /* the surface's pixels, into guest memory */
void gfx9_buffer(u32 buffer, u32 offset, u32 size, u32 flags);      /* this part of its data changed */
void gfx9_present(u32 surface);
void gfx9_ramp(const u16 *table);           /* 256 steps each for red, green and blue */
void gfx9_query(u32 query, int end);
int gfx9_answer(u32 query, u32 *value, int flush);         /* 1 when it is known */
u32 gfx9_width(u32 surface);
#endif
