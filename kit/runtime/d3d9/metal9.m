/* The Metal half of Direct3D 9: draws with the state that d3d9.c keeps, and shows the picture in window.m's window. */
#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <dispatch/dispatch.h>
#include <stdatomic.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "gfx.h"
#include "game.h"
#include "d3d9.h"
#include "shader.h"
int (*pk_overlay)(unsigned w, unsigned h, PkOverlay *out);
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);

/* ---- small things ---- */
static id<MTLDevice> dev;
void *pk_metal_device(void) { return (__bridge void *)dev; }
static id<MTLCommandQueue> queue;
static id<MTLLibrary> own;                      /* our own small shaders, below */
static id<MTLCommandBuffer> cb; static id<MTLRenderCommandEncoder> enc;
static u64 serial = 1; static _Atomic u64 done; /* the number of the command buffer that is being filled, and of the last one that the chip has finished */
static dispatch_semaphore_t room;               /* pictures that may be on their way */
static int hidden, apple; static const char *shot_dir, *shot_at;
static u32 log_first = 1, log_last; static u32 dump_pic, step;
static void *pool; static u32 ndraw;
static int stats_on; static u64 waited_ns, last_ns; static u32 stat_n; static u32 stat_ms[100000]; static u32 made_pipes;
static u64 now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static const char *own_src =
"#include <metal_stdlib>\nusing namespace metal;\n"
"struct V { float4 pos [[position]]; float2 uv; };\n"
"constant float2 corner[4] = {float2(0, 0), float2(1, 0), float2(0, 1), float2(1, 1)};\n"
"vertex V copy_v(uint id [[vertex_id]], constant float4 *r [[buffer(0)]]) { float2 k = corner[id]; V o; o.pos = float4(mix(r[0].xy, r[0].zw, k), 0, 1); o.uv = mix(r[1].xy, r[1].zw, k); return o; }\n"      /* where, and from where */
"fragment float4 copy_f(V i [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return t.sample(s, i.uv); }\n"
"fragment float4 show_f(V i [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], constant float *ramp [[buffer(1)]]) {\n"
"  float3 at = saturate(t.sample(s, i.uv).rgb) * 255, low = floor(at), part = at - low; uint3 a = uint3(low), b = min(a + 1, 255); uint3 c = uint3(0, 256, 512);\n"
"  return float4(mix(float3(ramp[c.x + a.x], ramp[c.y + a.y], ramp[c.z + a.z]), float3(ramp[c.x + b.x], ramp[c.y + b.y], ramp[c.z + b.z]), part), 1); }\n"
"fragment float4 over_f(V i [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], constant float &alpha [[buffer(1)]]) { return t.sample(s, i.uv) * alpha; }\n"
"struct C { float4 pos [[position]]; };\n"
"vertex C fill_v(uint id [[vertex_id]], constant float4 *r [[buffer(0)]]) { C o; o.pos = float4(mix(r[0].xy, r[0].zw, corner[id]), r[1].x, 1); return o; }\n"
"struct F { float4 a [[color(0)]], b [[color(1)]], c [[color(2)]], d [[color(3)]]; };\n"
"fragment F fill_f(constant float4 *r [[buffer(0)]]) { return F{r[2], r[2], r[2], r[2]}; }\n"
"fragment float4 fill_1(constant float4 *r [[buffer(0)]]) { return r[2]; }\n"
"fragment void fill_0() {}\n";

/* The Metal side of an object of the game. */
@interface Gfx9 : NSObject { @public
  id<MTLTexture> tex, view, srgb, target_srgb; int stale;         /* view: for shaders, with the colours in their places. stale: the small levels must be made again */
  id<MTLBuffer> buf; u32 fresh_lo, fresh_hi;
  u64 used;                                                       /* the last command buffer that needs it */
  PkShaderInfo info; NSMutableDictionary *variants; u32 number; int bad;
  u32 slots[16]; int nslots; }
@end
@implementation Gfx9 @end
static Gfx9 *__strong *objects; static u32 *free_slots; static u32 nobjects, nfree, room_objects;
static u32 slot_new(void) {
  if (nfree) { u32 s = free_slots[--nfree]; objects[s] = [Gfx9 new]; return s; }
  if (nobjects + 1 >= room_objects) {
    u32 n = room_objects ? 2 * room_objects : 8192; Gfx9 *__strong *p = (Gfx9 *__strong *)calloc(n, sizeof *p); if (!p) pk_die("out of memory");
    if (objects) memcpy((void *)p, (void *)objects, room_objects * sizeof *p); free((void *)objects); objects = p; free_slots = realloc(free_slots, n * 4); room_objects = n;
  }
  objects[++nobjects] = [Gfx9 new]; return nobjects;
}
void gfx9_free(u32 s) { objects[s] = nil; free_slots[nfree++] = s; }
static Gfx9 *made_of(u32 *slot) { if (!*slot) *slot = slot_new(); return objects[*slot]; }
#define MADE(o) made_of(&(o)->slot)

/* A table from a few words to a Metal object. */
typedef struct { u32 words, cap, n; u32 *keys; __strong id *things; } Table;
static __strong id *table_find(Table *t, const void *key) {
  if (!t->cap || 2 * t->n >= t->cap) {
    Table o = *t; t->cap = o.cap ? 2 * o.cap : 256; t->keys = calloc(t->cap, (t->words + 1) * 4); t->things = (__strong id *)calloc(t->cap, sizeof(id)); if (!t->keys || !t->things) pk_die("out of memory"); t->n = 0;
    for (u32 i = 0; i < o.cap; i++) if (o.keys[i * (o.words + 1)]) { *table_find(t, o.keys + i * (o.words + 1) + 1) = o.things[i]; o.things[i] = nil; }
    free(o.keys); free((void *)o.things);
  }
  const u32 *k = key; u64 h = 14695981039346656037ull; for (u32 i = 0; i < t->words; i++) h = (h ^ k[i]) * 1099511628211ull;
  for (u32 i = (u32)(h >> 20) & (t->cap - 1);; i = (i + 1) & (t->cap - 1)) {
    u32 *q = t->keys + i * (t->words + 1);
    if (!q[0]) { q[0] = 1; memcpy(q + 1, k, t->words * 4); t->n++; return &t->things[i]; }
    if (!memcmp(q + 1, k, t->words * 4)) return &t->things[i];
  }
}

/* ---- command buffers ---- */
static id<MTLCommandBuffer> commands(void) { if (!cb) cb = [queue commandBuffer]; return cb; }
static void pass_end(void);
static void commit(void) {
  pass_end(); if (!cb) return;
  u64 n = serial++; [cb addCompletedHandler:^(id<MTLCommandBuffer> b) {
    if (b.status == MTLCommandBufferStatusError) fprintf(stderr, "Metal: %s\n", b.error.localizedDescription.UTF8String);
    atomic_store(&done, n); }];
  [cb commit]; cb = nil;
}
static void finish(void) { id<MTLCommandBuffer> b = commands(); commit(); u64 t = now_ns(); [b waitUntilCompleted]; waited_ns += now_ns() - t; }
/* Memory for things that one draw needs: constants, vertices that the game hands over directly. In pieces, each used again when the chip is done with it. */
#define PIECE (4u << 20)
static struct { __strong id<MTLBuffer> b; u64 used; } pieces[64]; static int npieces, piece = -1; static u32 piece_at;
static u8 *scratch(u32 n, id<MTLBuffer> __strong *b, u32 *off) {
  n = (n + 255) & ~255u;
  if (n > PIECE) { *b = [dev newBufferWithLength:n options:MTLResourceStorageModeShared]; if (!*b) pk_die("out of graphics memory"); *off = 0; return (*b).contents; }
  if (piece < 0 || piece_at + n > PIECE) {
    piece_at = 0; piece = -1; for (int i = 0; i < npieces; i++) if (pieces[i].used <= atomic_load(&done)) { piece = i; break; }
    if (piece < 0) { if (npieces == 64) { finish(); piece = 0; } else { pieces[npieces].b = [dev newBufferWithLength:PIECE options:MTLResourceStorageModeShared]; if (!pieces[npieces].b) pk_die("out of graphics memory"); piece = npieces++; } }
  }
  *b = pieces[piece].b; *off = piece_at; piece_at += n; pieces[piece].used = serial; return (u8 *)(*b).contents + *off;
}

/* ---- textures ---- */
enum { ID, ALPHA1, RRR1, RRRG, RG11, R111, CONVERT };
static MTLPixelFormat metal_format(u32 f, int *kind) {
  *kind = ID;
  switch (f) {
    case 21: return MTLPixelFormatBGRA8Unorm;
    case 22: *kind = ALPHA1; return MTLPixelFormatBGRA8Unorm;
    case 20: case 23: case 24: case 25: case 26: case 30: *kind = CONVERT; return MTLPixelFormatBGRA8Unorm;
    case 28: return MTLPixelFormatA8Unorm;
    case 31: return MTLPixelFormatRGB10A2Unorm;
    case 32: return MTLPixelFormatRGBA8Unorm;
    case 33: *kind = ALPHA1; return MTLPixelFormatRGBA8Unorm;
    case 34: *kind = RG11; return MTLPixelFormatRG16Unorm;
    case 35: return MTLPixelFormatBGR10A2Unorm;
    case 36: return MTLPixelFormatRGBA16Unorm;
    case 50: *kind = RRR1; return MTLPixelFormatR8Unorm;
    case 51: *kind = RRRG; return MTLPixelFormatRG8Unorm;
    case 60: *kind = RG11; return MTLPixelFormatRG8Snorm;
    case 63: return MTLPixelFormatRGBA8Snorm;
    case 64: *kind = RG11; return MTLPixelFormatRG16Snorm;
    case 81: *kind = RRR1; return MTLPixelFormatR16Unorm;
    case 110: return MTLPixelFormatRGBA16Snorm;
    case 111: *kind = R111; return MTLPixelFormatR16Float;
    case 112: *kind = RG11; return MTLPixelFormatRG16Float;
    case 113: return MTLPixelFormatRGBA16Float;
    case 114: *kind = R111; return MTLPixelFormatR32Float;
    case 115: *kind = RG11; return MTLPixelFormatRG32Float;
    case 116: return MTLPixelFormatRGBA32Float;
    case FOURCC('D', 'X', 'T', '1'): return MTLPixelFormatBC1_RGBA;
    case FOURCC('D', 'X', 'T', '2'): case FOURCC('D', 'X', 'T', '3'): return MTLPixelFormatBC2_RGBA;
    case FOURCC('D', 'X', 'T', '4'): case FOURCC('D', 'X', 'T', '5'): return MTLPixelFormatBC3_RGBA;
    case 75: return MTLPixelFormatDepth32Float_Stencil8;
    case 70: case 77: case 80: return MTLPixelFormatDepth32Float;
  }
  pk_die("the pixel format %u (%x) is not written yet", f, f); return 0;
}
static MTLPixelFormat with_srgb(MTLPixelFormat f) {
  switch (f) {
    case MTLPixelFormatBGRA8Unorm: return MTLPixelFormatBGRA8Unorm_sRGB; case MTLPixelFormatRGBA8Unorm: return MTLPixelFormatRGBA8Unorm_sRGB;
    case MTLPixelFormatBC1_RGBA: return MTLPixelFormatBC1_RGBA_sRGB; case MTLPixelFormatBC2_RGBA: return MTLPixelFormatBC2_RGBA_sRGB; case MTLPixelFormatBC3_RGBA: return MTLPixelFormatBC3_RGBA_sRGB;
    default: return f;
  }
}
static id<MTLTexture> with_view(id<MTLTexture> t, int kind, MTLPixelFormat f) {
  if ((kind == ID || kind == CONVERT) && f == t.pixelFormat) return t;
  MTLTextureSwizzleChannels z = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed, MTLTextureSwizzleGreen, MTLTextureSwizzleBlue, MTLTextureSwizzleAlpha);
  if (kind == ALPHA1) z.alpha = MTLTextureSwizzleOne;
  if (kind == RRR1 || kind == RRRG) { z.green = z.blue = MTLTextureSwizzleRed; z.alpha = kind == RRRG ? MTLTextureSwizzleGreen : MTLTextureSwizzleOne; }
  if (kind == RG11 || kind == R111) { z.blue = z.alpha = MTLTextureSwizzleOne; if (kind == R111) z.green = MTLTextureSwizzleOne; }
  id<MTLTexture> v = [t newTextureViewWithPixelFormat:f textureType:t.textureType levels:NSMakeRange(0, t.mipmapLevelCount) slices:NSMakeRange(0, t.textureType == MTLTextureTypeCube ? 6 : 1) swizzle:z];
  if (!v) pk_die("cannot make a view of a texture"); return v;
}
static id<MTLTexture> texture_make(u32 type, u32 w, u32 h, u32 d, u32 levels, u32 format, u32 usage) {
  int kind; MTLTextureDescriptor *t = [MTLTextureDescriptor new]; t.textureType = type == 5 ? MTLTextureTypeCube : type == 4 ? MTLTextureType3D : MTLTextureType2D;
  t.pixelFormat = metal_format(format, &kind); t.width = w; t.height = h; t.depth = type == 4 ? d : 1; t.mipmapLevelCount = levels; t.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
  if (usage & 3) { t.usage |= MTLTextureUsageRenderTarget; t.storageMode = MTLStorageModePrivate; } else t.storageMode = apple ? MTLStorageModeShared : MTLStorageModeManaged;
  if (fmt9(format).depth) t.usage &= ~(NSUInteger)MTLTextureUsagePixelFormatView;
  id<MTLTexture> m = [dev newTextureWithDescriptor:t]; if (!m) pk_die("out of graphics memory for a texture of %u x %u", w, h); return m;
}
static void convert(u32 f, const u8 *in, u32 pitch, u32 w, u32 h, u32 *out) {
  for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) {
    const u8 *p = in + y * pitch; u32 v, r, g, b, a = 255;
    if (f == 20) { p += 3 * x; b = p[0]; g = p[1]; r = p[2]; }
    else {
      v = p[2 * x] | (u32)p[2 * x + 1] << 8;
      if (f == 23) { r = v >> 11; g = v >> 5 & 63; b = v & 31; r = r << 3 | r >> 2; g = g << 2 | g >> 4; b = b << 3 | b >> 2; }
      else if (f == 24 || f == 25) { r = v >> 10 & 31; g = v >> 5 & 31; b = v & 31; r = r << 3 | r >> 2; g = g << 3 | g >> 2; b = b << 3 | b >> 2; if (f == 25) a = v >> 15 ? 255 : 0; }
      else { r = (v >> 8 & 15) * 17; g = (v >> 4 & 15) * 17; b = (v & 15) * 17; if (f == 26) a = (v >> 12) * 17; }
    }
    out[y * w + x] = a << 24 | r << 16 | g << 8 | b;
  }
}
static void upload(id<MTLTexture> m, const Surface *s) {
  if (!s->data) return;
  int kind; metal_format(s->format, &kind); const u8 *p = M + s->data; u32 pitch = s->pitch; u32 *made = 0;
  if (kind == CONVERT) { made = malloc((size_t)s->w * s->hh * 4); if (!made) pk_die("out of memory"); convert(s->format, p, pitch, s->w, s->hh, made); p = (u8 *)made; pitch = 4 * s->w; }
  MTLRegion r = MTLRegionMake3D(0, 0, 0, s->w, s->hh, s->d);
  [m replaceRegion:r mipmapLevel:s->level slice:s->face withBytes:p bytesPerRow:pitch bytesPerImage:s->d > 1 ? s->size / s->d : 0]; free(made);
}
static void small_levels(Gfx9 *g) {
  g->stale = 0; if (g->tex.mipmapLevelCount < 2) return;
  pass_end(); id<MTLBlitCommandEncoder> b = [commands() blitCommandEncoder]; [b generateMipmapsForTexture:g->tex]; [b endEncoding];
}
static Gfx9 *texture_ready(u32 o) {            /* with all that the game changed */
  Texture *t = OBJ(Texture, o); Gfx9 *g = MADE(t); u32 dirty = 0; for (int f = 0; f < 6; f++) dirty |= t->dirty[f];
  if (g->tex && !dirty) { if (g->stale) small_levels(g); g->used = serial; return g; }
  int whole = !g->tex || (g->used > atomic_load(&done) && !(t->usage & 3)), kind;      /* the chip may still read the old one: go on with a new one */
  if (whole) {
    g->tex = texture_make(t->type, t->w, t->hh, t->d, t->autogen ? t->autogen : t->levels, t->format, t->usage); MTLPixelFormat f = metal_format(t->format, &kind);
    int depth = fmt9(t->format).depth; g->view = depth ? g->tex : with_view(g->tex, kind, f); g->srgb = depth || with_srgb(f) == f ? g->view : with_view(g->tex, kind, with_srgb(f)); g->target_srgb = nil;
  }
  if (!(t->usage & 3)) for (u32 f = 0; f < (t->type == 5 ? 6u : 1u); f++) for (u32 i = 0; i < t->levels; i++) if (whole || t->dirty[f] >> i & 1) upload(g->tex, OBJ(Surface, t->level[13 * f + i]));
  memset(t->dirty, 0, sizeof t->dirty); if (t->autogen) small_levels(g);
  g->used = serial; return g;
}
/* A surface as Metal sees it: a texture, one of its levels and one of its sides. */
static Gfx9 *surface_ready(u32 o, u32 *level, u32 *face) {
  Surface *s = OBJ(Surface, o); *level = s->level; *face = s->face;
  if (s->owner) return texture_ready(s->owner);
  Gfx9 *g = MADE(s);
  if (!g->tex) { int kind; g->tex = texture_make(3, s->w, s->hh, 1, 1, s->format, s->usage); MTLPixelFormat f = metal_format(s->format, &kind); g->view = fmt9(s->format).depth ? g->tex : with_view(g->tex, kind, f); g->srgb = g->view; s->locked |= s->data && !(s->usage & 3) ? 0x80000000u : 0; }
  if (s->locked >> 31) { if (g->used > atomic_load(&done)) finish(); upload(g->tex, s); s->locked &= 0x7fffffffu; }
  g->used = serial; return g;
}

/* ---- vertices ---- */
static id<MTLBuffer> buffer_new9(u32 n) { id<MTLBuffer> b = [dev newBufferWithLength:(n + 15) & ~15u options:MTLResourceStorageModeShared]; if (!b) pk_die("out of graphics memory for %u bytes", n); return b; }
static id<MTLBuffer> buffer_ready(u32 o) {
  Buffer *b = OBJ(Buffer, o); Gfx9 *g = MADE(b);
  if (!g->buf) { g->buf = buffer_new9(b->size); memcpy(g->buf.contents, M + b->data, b->size); }
  g->used = serial; return g->buf;
}
void gfx9_buffer(u32 o, u32 off, u32 n, u32 flags) {
  Buffer *b = OBJ(Buffer, o); if (!b->slot) return; Gfx9 *g = objects[b->slot]; if (!g->buf) return;
  if (g->used > atomic_load(&done) && !(flags & 0x1000)) {      /* the chip may still read what was there. 0x1000: the game promises to change nothing that is in use */
    g->buf = buffer_new9(b->size); g->used = 0; if (!(flags & 0x2000)) { off = 0; n = b->size; }                    /* 0x2000: it no longer needs the rest */
  }
  memcpy((u8 *)g->buf.contents + off, M + b->data + off, n);
}

/* ---- the pass: what is drawn into ---- */
static u32 target[5];                           /* surfaces: 0 to 3 colours, 4 depth */
static struct { u32 flags, colour, stencil; float z; } wish;     /* a clearing that waits for the next pass */
static int pass_srgb, pass_draws; static u32 pass_w, pass_h; static MTLPixelFormat pass_format[4], pass_depth, pass_stencil;
static id<MTLBuffer> seen_buffer; static u32 seen_next, asking;     /* occlusion: how many pixels were seen. asking: the query that runs */
#define SEEN 8192
/* what the encoder has been told last */
static struct { __unsafe_unretained id pipe, depth, buf[2][20], tex[2][20], sampler[2][20]; u32 off[2][20], cull, fill, sref, blend, bias[2]; double view[6]; u32 scissor[4]; } last;
static void dump_target(void);
static void pass_end(void) { if (!enc) return; [enc endEncoding]; enc = nil; if (dump_pic && dump_pic == pk_clock_pictures() + 1) dump_target(); }
static void ask_begin(void) {
  Gfx9 *g = objects[OBJ(Query, asking)->slot]; if (g->nslots == 16) return;
  u32 s = seen_next; seen_next = (seen_next + 1) % SEEN; ((u64 *)seen_buffer.contents)[s] = 0; g->slots[g->nslots++] = s; g->used = serial;
  [enc setVisibilityResultMode:MTLVisibilityResultModeCounting offset:s * 8];
}
static float part(u32 c, int shift) { return (float)(c >> shift & 255) / 255.0f; }
static void pass_begin(int srgb) {
  MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor]; u32 level, face; pass_w = pass_h = ~0u; pass_srgb = srgb;
  for (u32 i = 0; i < 4; i++) {
    pass_format[i] = MTLPixelFormatInvalid; if (!target[i]) continue;
    Surface *s = OBJ(Surface, target[i]); Gfx9 *g = surface_ready(target[i], &level, &face); id<MTLTexture> t = g->tex;
    if (srgb && with_srgb(t.pixelFormat) != t.pixelFormat) { if (!g->target_srgb) g->target_srgb = [t newTextureViewWithPixelFormat:with_srgb(t.pixelFormat)]; t = g->target_srgb; }
    pass_format[i] = t.pixelFormat; if (s->w < pass_w) pass_w = s->w; if (s->hh < pass_h) pass_h = s->hh; if (t.mipmapLevelCount > 1 && s->owner && OBJ(Texture, s->owner)->autogen) g->stale = 1;
    p.colorAttachments[i].texture = t; p.colorAttachments[i].level = level; p.colorAttachments[i].slice = face; p.colorAttachments[i].storeAction = MTLStoreActionStore;
    p.colorAttachments[i].loadAction = wish.flags & 1 ? MTLLoadActionClear : MTLLoadActionLoad;
    p.colorAttachments[i].clearColor = MTLClearColorMake(part(wish.colour, 16), part(wish.colour, 8), part(wish.colour, 0), part(wish.colour, 24));
  }
  pass_depth = pass_stencil = MTLPixelFormatInvalid;
  if (target[4]) {
    Surface *s = OBJ(Surface, target[4]); Gfx9 *g = surface_ready(target[4], &level, &face); pass_depth = g->tex.pixelFormat; if (s->w < pass_w) pass_w = s->w; if (s->hh < pass_h) pass_h = s->hh;
    p.depthAttachment.texture = g->tex; p.depthAttachment.level = level; p.depthAttachment.slice = face; p.depthAttachment.storeAction = MTLStoreActionStore; p.depthAttachment.loadAction = wish.flags & 2 ? MTLLoadActionClear : MTLLoadActionLoad; p.depthAttachment.clearDepth = wish.z;
    if (pass_depth == MTLPixelFormatDepth32Float_Stencil8) {
      pass_stencil = pass_depth; p.stencilAttachment.texture = g->tex; p.stencilAttachment.level = level; p.stencilAttachment.slice = face; p.stencilAttachment.storeAction = MTLStoreActionStore;
      p.stencilAttachment.loadAction = wish.flags & 4 ? MTLLoadActionClear : MTLLoadActionLoad; p.stencilAttachment.clearStencil = wish.stencil & 255;
    }
  }
  p.visibilityResultBuffer = seen_buffer; wish.flags = 0; pass_draws = 0;
  enc = [commands() renderCommandEncoderWithDescriptor:p]; if (!enc) pk_die("cannot begin a Metal pass");
  [enc setFrontFacingWinding:MTLWindingClockwise]; memset((void *)&last, 0xff, sizeof last); memset((void *)&last, 0, offsetof(__typeof__(last), off));
  if (asking) ask_begin();
}
static void flush_wish(void) { if (wish.flags) { pass_end(); pass_begin(0); } }
void gfx9_target(u32 i, u32 s) { if (target[i] == s) return; if (target[0]) flush_wish(); pass_end(); target[i] = s; }
u32 gfx9_width(u32 s) { return OBJ(Surface, s)->w; }

/* ---- fixed states ---- */
static MTLStencilOperation stencil_op(u32 v) {
  static const MTLStencilOperation t[9] = {MTLStencilOperationKeep, MTLStencilOperationKeep, MTLStencilOperationZero, MTLStencilOperationReplace, MTLStencilOperationIncrementClamp, MTLStencilOperationDecrementClamp, MTLStencilOperationInvert, MTLStencilOperationIncrementWrap, MTLStencilOperationDecrementWrap};
  return t[v < 9 ? v : 0];
}
static MTLCompareFunction compare(u32 v) { return v >= 1 && v <= 8 ? (MTLCompareFunction)(v - 1) : MTLCompareFunctionAlways; }
static id<MTLDepthStencilState> depth_state(const u32 k[14]) {
  static Table t = {14}; __strong id *p = table_find(&t, k); if (*p) return *p;
  MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new]; d.depthCompareFunction = k[0] ? compare(k[1]) : MTLCompareFunctionAlways; d.depthWriteEnabled = k[0] && k[2];
  if (k[3]) for (int i = 0; i < 2; i++) {
    const u32 *q = k + 6 + 4 * i; MTLStencilDescriptor *s = [MTLStencilDescriptor new]; s.stencilFailureOperation = stencil_op(q[0]); s.depthFailureOperation = stencil_op(q[1]); s.depthStencilPassOperation = stencil_op(q[2]);
    s.stencilCompareFunction = compare(q[3]); s.readMask = k[4]; s.writeMask = k[5]; if (i) d.backFaceStencil = s; else d.frontFaceStencil = s;
  }
  return *p = [dev newDepthStencilStateWithDescriptor:d];
}
static id<MTLSamplerState> sampler_state(const u32 *s, int shadow) {
  static Table t = {10}; u32 k[10] = {s[SS_U], s[SS_V], s[SS_W], s[SS_MAG], s[SS_MIN], s[SS_MIP], s[SS_MAXMIP], s[SS_MIN] == 3 ? s[SS_ANISO] : 1, 0, (u32)shadow};
  if (s[SS_U] == 4 || s[SS_V] == 4 || s[SS_W] == 4) k[8] = s[SS_BORDER];
  __strong id *p = table_find(&t, k); if (*p) return *p;
  static const MTLSamplerAddressMode a[6] = {MTLSamplerAddressModeRepeat, MTLSamplerAddressModeRepeat, MTLSamplerAddressModeMirrorRepeat, MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeClampToBorderColor, MTLSamplerAddressModeMirrorClampToEdge};
  MTLSamplerDescriptor *d = [MTLSamplerDescriptor new]; d.sAddressMode = a[k[0] < 6 ? k[0] : 0]; d.tAddressMode = a[k[1] < 6 ? k[1] : 0]; d.rAddressMode = a[k[2] < 6 ? k[2] : 0];
  d.magFilter = k[3] >= 2 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest; d.minFilter = k[4] >= 2 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
  d.mipFilter = !k[5] ? MTLSamplerMipFilterNotMipmapped : k[5] == 1 ? MTLSamplerMipFilterNearest : MTLSamplerMipFilterLinear; d.lodMinClamp = (float)k[6]; d.maxAnisotropy = k[7] < 1 ? 1 : k[7] > 16 ? 16 : k[7];
  d.borderColor = k[8] >> 24 < 128 ? MTLSamplerBorderColorTransparentBlack : (k[8] >> 8 & 255) < 128 ? MTLSamplerBorderColorOpaqueBlack : MTLSamplerBorderColorOpaqueWhite;
  if (shadow) { d.compareFunction = MTLCompareFunctionLessEqual; d.minFilter = d.magFilter = MTLSamplerMinMagFilterLinear; }
  *p = [dev newSamplerStateWithDescriptor:d]; if (!*p) pk_die("cannot make a sampler"); return *p;
}
static MTLBlendFactor blend_factor(u32 v, int no_alpha, int dest) {
  switch (v) {
    case 1: return MTLBlendFactorZero; case 2: return MTLBlendFactorOne; case 3: return MTLBlendFactorSourceColor; case 4: return MTLBlendFactorOneMinusSourceColor;
    case 5: case 12: return MTLBlendFactorSourceAlpha; case 6: return MTLBlendFactorOneMinusSourceAlpha; case 7: return no_alpha ? MTLBlendFactorOne : MTLBlendFactorDestinationAlpha;
    case 8: return no_alpha ? MTLBlendFactorZero : MTLBlendFactorOneMinusDestinationAlpha; case 9: return MTLBlendFactorDestinationColor; case 10: return MTLBlendFactorOneMinusDestinationColor;
    case 11: return MTLBlendFactorSourceAlphaSaturated; case 13: return dest ? MTLBlendFactorSourceAlpha : MTLBlendFactorOneMinusSourceAlpha;      /* 12, 13: BOTHSRCALPHA, BOTHINVSRCALPHA */
    case 14: return MTLBlendFactorBlendColor; case 15: return MTLBlendFactorOneMinusBlendColor;
  }
  return MTLBlendFactorOne;
}
static MTLBlendOperation blend_operation(u32 v) { return v >= 1 && v <= 5 ? (MTLBlendOperation)(v - 1) : MTLBlendOperationAdd; }

/* ---- shaders ---- */
static id<MTLLibrary> compile(NSString *src, const char *what) {
  NSError *e = nil; MTLCompileOptions *o = [MTLCompileOptions new]; o.languageVersion = MTLLanguageVersion2_3; o.preserveInvariance = YES;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  o.fastMathEnabled = NO;
#pragma clang diagnostic pop
  id<MTLLibrary> l = [dev newLibraryWithSource:src options:o error:&e];
  if (!l) { if (getenv("PK_SHADERS")) fprintf(stderr, "%s\n", src.UTF8String); pk_die("a shader (%s) does not compile: %s", what, e.localizedDescription.UTF8String); }
  return l;
}
static Gfx9 *shader_ready(u32 o) {
  Shader *s = OBJ(Shader, o); Gfx9 *g = MADE(s);
  if (!g->variants) {
    static u32 count; g->number = ++count; g->variants = [NSMutableDictionary new];
    if (pk_shader_scan((const u32 *)(const void *)(M + s->code), s->words, &g->info)) pk_die("a shader of the game cannot be read: %s", pk_shader_error());
  }
  return g;
}
static id<MTLFunction> function_of(Gfx9 *g, u32 shader, const PkShaderOptions *o, int atest, int fog) {
  NSData *k = [NSData dataWithBytes:o length:sizeof *o]; id<MTLLibrary> l = g->variants[k];
  if (!l) {
    char *src = pk_shader_msl((const u32 *)(const void *)(M + OBJ(Shader, shader)->code), &g->info, o, "f"); if (!src) pk_die("a shader of the game cannot be translated: %s", pk_shader_error());
    l = compile([NSString stringWithUTF8String:src], g->info.pixel ? "pixel" : "vertex"); free(src); g->variants[k] = l;
  }
  MTLFunctionConstantValues *v = [MTLFunctionConstantValues new]; [v setConstantValue:&atest type:MTLDataTypeInt atIndex:0]; [v setConstantValue:&fog type:MTLDataTypeInt atIndex:1];
  NSError *e = nil; id<MTLFunction> f = [l newFunctionWithName:@"f" constantValues:v error:&e]; if (!f) pk_die("a shader has no function: %s", e.localizedDescription.UTF8String); return f;
}

/* ---- without shaders: the fixed functions, as far as flat pictures and films need them ---- */
typedef struct { u32 transformed, colour, specular, texcoords; } Flat;      /* what the vertices have */
static const PkSem flat_sem[12] = {{0, 0}, {10, 0}, {10, 1}, {5, 0}, {5, 1}, {5, 2}, {5, 3}, {5, 4}, {5, 5}, {5, 6}, {5, 7}, {9, 0}};      /* attribute n of the vertex function below */
static id<MTLFunction> flat_vertex(u32 have) {      /* have: bit n = attribute n of flat_sem is there */
  static NSMutableDictionary *made; if (!made) made = [NSMutableDictionary new]; id<MTLFunction> f = made[@(have)]; if (f) return f;
  NSMutableString *s = [NSMutableString stringWithString:@"#include <metal_stdlib>\nusing namespace metal;\nstruct I {\n"];
  for (int i = 0; i < 12; i++) if (have >> i & 1) [s appendFormat:@" float4 a%d [[attribute(%d)]];\n", i, i];
  [s appendString:@"};\nstruct O { float4 pos [[position, invariant]]; float4 c0 [[user(u10_0)]], c1 [[user(u10_1)]]; float4 fog [[user(u11_0)]];\n"];
  for (int i = 0; i < 8; i++) [s appendFormat:@" float4 t%d [[user(u5_%d)]];\n", i, i];
  [s appendString:@"};\nvertex O f(I i [[stage_in]], constant float4 *c [[buffer(16)]]) { O o;\n"];
  if (have >> 11 & 1) [s appendString:@" float w = i.a11.w == 0 ? 1 : 1 / i.a11.w; o.pos = float4((i.a11.x + 0.5 - c[4].x) / c[4].z * 2 - 1, 1 - (i.a11.y + 0.5 - c[4].y) / c[4].w * 2, i.a11.z, 1) * w;\n"];
  else [s appendString:@" float4 p = float4(i.a0.xyz, 1); o.pos = p.x * c[0] + p.y * c[1] + p.z * c[2] + p.w * c[3]; o.pos.x += o.pos.w / c[4].z; o.pos.y -= o.pos.w / c[4].w;\n"];
  [s appendString:have >> 1 & 1 ? @" o.c0 = i.a1;\n" : @" o.c0 = float4(1);\n"]; [s appendString:have >> 2 & 1 ? @" o.c1 = i.a2;\n" : @" o.c1 = float4(0);\n"];
  [s appendString:have >> 2 & 1 ? @" o.fog = float4(i.a2.w);\n" : @" o.fog = float4(1);\n"];
  for (int k = 0; k < 8; k++) if (have >> (3 + k) & 1) [s appendFormat:@" o.t%d = i.a%d;\n", k, 3 + k]; else [s appendFormat:@" o.t%d = float4(0);\n", k];
  [s appendString:@" return o; }\n"]; f = [compile(s, "flat vertex") newFunctionWithName:@"f"]; made[@(have)] = f; return f;
}
static NSString *flat_arg(u32 a) {
  static NSString *const n[6] = {@"d", @"r", @"t", @"c[0]", @"s", @"q"}; NSString *s = n[(a & 15) < 6 ? a & 15 : 1];
  if (a & 0x20) s = [NSString stringWithFormat:@"%@.wwww", s]; if (a & 0x10) s = [NSString stringWithFormat:@"(1 - %@)", s]; return s;
}
static NSString *flat_op(u32 op, NSString *a, NSString *b) {
  switch (op) {
    case 2: return a; case 3: return b; case 4: return [NSString stringWithFormat:@"%@ * %@", a, b]; case 5: return [NSString stringWithFormat:@"%@ * %@ * 2", a, b]; case 6: return [NSString stringWithFormat:@"%@ * %@ * 4", a, b];
    case 7: return [NSString stringWithFormat:@"%@ + %@", a, b]; case 8: return [NSString stringWithFormat:@"%@ + %@ - 0.5", a, b]; case 9: return [NSString stringWithFormat:@"(%@ + %@ - 0.5) * 2", a, b];
    case 10: return [NSString stringWithFormat:@"%@ - %@", a, b]; case 11: return [NSString stringWithFormat:@"%@ + %@ * (1 - %@)", a, b, a];
    case 12: return [NSString stringWithFormat:@"mix(%@, %@, d.w)", b, a]; case 13: return [NSString stringWithFormat:@"mix(%@, %@, t.w)", b, a]; case 14: return [NSString stringWithFormat:@"mix(%@, %@, c[0].w)", b, a]; case 16: return [NSString stringWithFormat:@"mix(%@, %@, r.w)", b, a];
  }
  pk_die("the texture operation %u is not written yet", op); return nil;
}
static u32 flat_samplers(const State *s) { u32 m = 0; for (u32 i = 0; i < 8 && s->stage[i][TSS_COLOROP] > 1; i++) if (s->texture[i]) m |= 1u << i; return m; }
static id<MTLFunction> flat_pixel(const State *s, int atest, int fog, u32 types) {      /* types: 2 bits for each stage's kind of texture */
  static Table t = {8 * 7 + 3}; u32 k[8 * 7 + 3] = {(u32)atest, (u32)fog, types}; u32 used = flat_samplers(s), n = 0;
  for (; n < 8 && s->stage[n][TSS_COLOROP] > 1; n++) { u32 *q = k + 3 + 7 * n; const u32 *a = s->stage[n]; for (int i = 0; i < 6; i++) q[i] = a[1 + i]; q[6] = (used >> n & 1) | (a[TSS_COORD] & 7) << 1 | 1u << 8; if (a[TSS_COORD] >> 16) pk_die("made-up texture coordinates (%x) are not written yet", a[TSS_COORD]); }
  __strong id *p = table_find(&t, k); if (*p) return *p;
  NSMutableString *m = [NSMutableString stringWithString:@"#include <metal_stdlib>\nusing namespace metal;\nstruct I { float4 d [[user(u10_0)]], s [[user(u10_1)]], fog [[user(u11_0)]];\n"];
  for (u32 i = 0; i < 8; i++) [m appendFormat:@" float4 t%u [[user(u5_%u)]];\n", i, i];
  [m appendString:@"};\nstruct PkDraw { float4 half_pixel, fog_colour; float alpha_ref; };\nfragment float4 f(I i [[stage_in]], constant float4 *c [[buffer(16)]], constant PkDraw &u [[buffer(18)]]"];
  for (u32 i = 0; i < n; i++) if (used >> i & 1) [m appendFormat:@", %@<float> x%u [[texture(%u)]], sampler y%u [[sampler(%u)]]", types >> 2 * i & 3 ? @"texturecube" : @"texture2d", i, i, i, i];
  [m appendString:@") {\n float4 d = i.d, s = i.s, r = d, q = float4(0), t = float4(0, 0, 0, 1);\n"];
  for (u32 i = 0; i < n; i++) {
    const u32 *a = s->stage[i];
    if (used >> i & 1) [m appendFormat:@" t = x%u.sample(y%u, i.t%u.%@);\n", i, i, a[TSS_COORD] & 7, types >> 2 * i & 3 ? @"xyz" : @"xy"]; else [m appendString:@" t = float4(0, 0, 0, 1);\n"];
    NSString *x = flat_op(a[TSS_COLOROP], flat_arg(a[TSS_COLORARG1]), flat_arg(a[TSS_COLORARG2])), *y = a[TSS_ALPHAOP] > 1 ? flat_op(a[TSS_ALPHAOP], flat_arg(a[TSS_ALPHAARG1]), flat_arg(a[TSS_ALPHAARG2])) : @"r";
    [m appendFormat:@" r = saturate(float4((%@).xyz, (%@).w));\n", x, y];
  }
  static NSString *const test[9] = {@"", @"true", @"!(r.w < u.alpha_ref)", @"r.w != u.alpha_ref", @"!(r.w <= u.alpha_ref)", @"!(r.w > u.alpha_ref)", @"r.w == u.alpha_ref", @"!(r.w >= u.alpha_ref)", @""};
  if (atest && atest < 8) [m appendFormat:@" if (%@) discard_fragment();\n", test[atest]];
  if (fog) [m appendString:@" r.xyz = mix(u.fog_colour.xyz, r.xyz, saturate(i.fog.x));\n"];
  [m appendString:@" return r; }\n"]; *p = [compile(m, "flat pixel") newFunctionWithName:@"f"]; return *p;
}

/* ---- pipelines ---- */
static const struct { u8 bytes, whole; MTLVertexFormat f; } vertex_types[17] = {      /* whole: 1 = whole numbers without a sign, 2 = with */
  {4, 0, MTLVertexFormatFloat}, {8, 0, MTLVertexFormatFloat2}, {12, 0, MTLVertexFormatFloat3}, {16, 0, MTLVertexFormatFloat4}, {4, 0, MTLVertexFormatUChar4Normalized_BGRA}, {4, 1, MTLVertexFormatUChar4},
  {4, 2, MTLVertexFormatShort2}, {8, 2, MTLVertexFormatShort4}, {4, 0, MTLVertexFormatUChar4Normalized}, {4, 0, MTLVertexFormatShort2Normalized}, {8, 0, MTLVertexFormatShort4Normalized},
  {4, 0, MTLVertexFormatUShort2Normalized}, {8, 0, MTLVertexFormatUShort4Normalized}, {0, 0, MTLVertexFormatInvalid}, {4, 0, MTLVertexFormatInt1010102Normalized}, {4, 0, MTLVertexFormatHalf2}, {8, 0, MTLVertexFormatHalf4} };
typedef struct {
  u32 vs, ps, atest, fog, shadow, types[3];              /* numbers of the shaders; 0 = fixed functions, whose own keys follow */
  u32 format[4], depth, stencil, blend[7], mask[4];
  u32 attribute[16];                                      /* for each input: 1 + type | stream << 8 | offset << 16; 0 = missing */
  u32 stride[16], step[16], flat[8 * 7]; } PipeKey;
#define PIPE_WORDS (sizeof(PipeKey) / 4)
static id<MTLRenderPipelineState> pipeline(const State *s, const PipeKey *k, Gfx9 *v, Gfx9 *f, u32 have) {
  static Table t = {PIPE_WORDS}; __strong id *p = table_find(&t, k); if (*p) return *p;
  u64 began = now_ns(); MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new]; MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor]; PkShaderOptions vo, fo; memset(&vo, 0, sizeof vo); memset(&fo, 0, sizeof fo);
  int n = v ? v->info.n_in : 12;
  for (int i = 0; i < n; i++) {
    u32 a = k->attribute[i]; if (!a) { vo.absent |= 1u << i; continue; }
    u32 type = (a & 255) - 1, stream = a >> 8 & 255; if (type > 16 || !vertex_types[type].bytes) pk_die("the vertex type %u is not written yet", type);
    vd.attributes[i].format = vertex_types[type].f; vd.attributes[i].offset = a >> 16; vd.attributes[i].bufferIndex = stream;
    if (vertex_types[type].whole == 1) vo.int_inputs |= 1u << i; else if (vertex_types[type].whole == 2) vo.sint_inputs |= 1u << i;
    if (k->stride[stream]) { vd.layouts[stream].stride = k->stride[stream]; vd.layouts[stream].stepFunction = k->step[stream] ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex; vd.layouts[stream].stepRate = k->step[stream] ? k->step[stream] : 1; }
    else { u32 end = (a >> 16) + vertex_types[type].bytes; if (vd.layouts[stream].stride < end || vd.layouts[stream].stepFunction != MTLVertexStepFunctionConstant) { vd.layouts[stream].stepRate = 0; vd.layouts[stream].stepFunction = MTLVertexStepFunctionConstant; vd.layouts[stream].stride = end; } }
  }
  if (f) { for (int i = 0; i < f->info.n_in; i++) { int j = 0; while (j < vo.n_want && memcmp(&vo.want[j], &f->info.in[i].sem, sizeof(PkSem))) j++; if (j == vo.n_want) vo.want[vo.n_want++] = f->info.in[i].sem; } }
  else { vo.want[vo.n_want++] = (PkSem){10, 0}; vo.want[vo.n_want++] = (PkSem){10, 1}; vo.want[vo.n_want++] = (PkSem){11, 0}; for (u8 i = 0; i < 8; i++) vo.want[vo.n_want++] = (PkSem){5, i}; }
  fo.shadow = k->shadow; for (int i = 0; i < 8; i++) { u32 y = k->types[0] >> 2 * i & 3; fo.sampler_type1x[i] = y == 1 ? 3 : y == 2 ? 4 : 2; }
  if (f && f->info.major > 1) memset(fo.sampler_type1x, 0, sizeof fo.sampler_type1x);
  d.vertexFunction = v ? function_of(v, s->vshader, &vo, 0, 0) : flat_vertex(have);
  d.fragmentFunction = f ? function_of(f, s->pshader, &fo, (int)k->atest, (int)k->fog) : flat_pixel(s, (int)k->atest, (int)k->fog, k->types[0]);
  d.vertexDescriptor = vd; d.depthAttachmentPixelFormat = (MTLPixelFormat)k->depth; d.stencilAttachmentPixelFormat = (MTLPixelFormat)k->stencil;
  for (int i = 0; i < 4; i++) {
    MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[i]; c.pixelFormat = (MTLPixelFormat)k->format[i]; if (!k->format[i]) continue;
    u32 m = k->mask[i]; c.writeMask = (m & 1 ? MTLColorWriteMaskRed : 0) | (m & 2 ? MTLColorWriteMaskGreen : 0) | (m & 4 ? MTLColorWriteMaskBlue : 0) | (m & 8 ? MTLColorWriteMaskAlpha : 0);
    if (!k->blend[0]) continue;
    int no_alpha = OBJ(Surface, target[i])->format == 22; c.blendingEnabled = YES; c.rgbBlendOperation = blend_operation(k->blend[3]); c.alphaBlendOperation = blend_operation(k->blend[6]);
    c.sourceRGBBlendFactor = blend_factor(k->blend[1], no_alpha, 0); c.destinationRGBBlendFactor = blend_factor(k->blend[1] >= 12 && k->blend[1] <= 13 ? (k->blend[1] == 12 ? 6 : 5) : k->blend[2], no_alpha, 1);
    c.sourceAlphaBlendFactor = blend_factor(k->blend[4], no_alpha, 0); c.destinationAlphaBlendFactor = blend_factor(k->blend[5], no_alpha, 1);
  }
  NSError *e = nil; *p = [dev newRenderPipelineStateWithDescriptor:d error:&e];
  if (!*p) pk_die("a pipeline (vertex shader %u, pixel shader %u) failed: %s", k->vs, k->ps, e.localizedDescription.UTF8String);
  made_pipes++; if (stats_on) fprintf(stderr, "pipeline %u at picture %u: %.1f ms\n", made_pipes, pk_clock_pictures() + 1, (double)(now_ns() - began) / 1e6); return *p;
}

/* ---- drawing ---- */
static id<MTLTexture> nothing[3];             /* what a shader sees where the game set no texture: black, alpha 1 */
static void bind_buffer(int stage, u32 i, id<MTLBuffer> b, u32 off) {
  if (last.buf[stage][i] == b) { if (last.off[stage][i] == off) return; if (stage) [enc setFragmentBufferOffset:off atIndex:i]; else [enc setVertexBufferOffset:off atIndex:i]; }
  else if (stage) [enc setFragmentBuffer:b offset:off atIndex:i]; else [enc setVertexBuffer:b offset:off atIndex:i];
  last.buf[stage][i] = b; last.off[stage][i] = off;
}
static void constants(int stage, u32 i, const void *p, u32 n) {
  static struct { u8 data[4096]; u32 n; u64 serial; __strong id<MTLBuffer> b; u32 off; } kept[2][3]; __typeof__(&kept[0][0]) q = &kept[stage][i - 16];
  if (n < 16) n = 16;
  if (q->serial != serial || n > q->n || memcmp(q->data, p, n)) { id<MTLBuffer> b; u32 off; memcpy(scratch(n, &b, &off), p, n); memcpy(q->data, p, n); q->n = n; q->serial = serial; q->b = b; q->off = off; }
  bind_buffer(stage, i, q->b, q->off);
}
static void bind_texture(const State *s, int stage, u32 sampler, u32 place, u32 type, u32 *shadow) {      /* type: 2 plain, 3 cube, 4 volume */
  u32 o = s->texture[sampler]; id<MTLTexture> t = nil; const u32 *q = s->sampler[sampler]; int depth = 0;
  if (o) { Texture *x = OBJ(Texture, o); u32 is = x->type == 5 ? 3 : x->type == 4 ? 4 : 2; if (is == type) { Gfx9 *g = texture_ready(o); depth = fmt9(x->format).depth; t = q[SS_SRGB] ? g->srgb : g->view; } }
  if (!t) t = nothing[type == 3 ? 1 : type == 4 ? 2 : 0];
  if (depth && shadow) *shadow |= 1u << place;
  if (!enc) return;
  id<MTLSamplerState> z = sampler_state(q, depth);
  if (last.tex[stage][place] != t) { if (stage) [enc setFragmentTexture:t atIndex:place]; else [enc setVertexTexture:t atIndex:place]; last.tex[stage][place] = t; }
  if (last.sampler[stage][place] != z) { if (stage) [enc setFragmentSamplerState:z atIndex:place]; else [enc setVertexSamplerState:z atIndex:place]; last.sampler[stage][place] = z; }
}
static void multiply(float *o, const float *a, const float *b) { float r[16]; for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { double x = 0; for (int k = 0; k < 4; k++) x += (double)a[4 * i + k] * b[4 * k + j]; r[4 * i + j] = (float)x; } memcpy(o, r, 64); }
static float as_float(u32 v) { float f; memcpy(&f, &v, 4); return f; }
static void picture_begin(void) { if (!pool) pool = objc_autoreleasePoolPush(); }
static void draw_log(const State *s, const Draw *d, Gfx9 *v, Gfx9 *f) {
  Surface *t = OBJ(Surface, target[0]);
  fprintf(stderr, "%u.%u %s prim %u x %u start %u base %d vs %u ps %u target %x %ux%u f%u%s view %u,%u %ux%u z%u%u%u cull %u blend %u:%u,%u test %u:%u mask %x fog %u", pk_clock_pictures() + 1, ndraw, d->vertices ? "UP" : d->index_size ? "indexed" : "plain", d->prim, d->count, d->start, d->base, v ? v->number : 0, f ? f->number : 0,
    target[0], t->w, t->hh, t->format, target[4] ? "+z" : "", s->viewport[0], s->viewport[1], s->viewport[2], s->viewport[3], s->render[RS_ZENABLE], s->render[RS_ZWRITE], s->render[RS_ZFUNC], s->render[RS_CULL], s->render[RS_BLEND], s->render[RS_SRCBLEND], s->render[RS_DESTBLEND], s->render[RS_ALPHATEST], s->render[RS_ALPHAFUNC], s->render[RS_WRITEMASK], s->render[RS_FOG]);
  for (int i = 0; i < SAMPLERS; i++) if (s->texture[i]) { Texture *x = OBJ(Texture, s->texture[i]); fprintf(stderr, " t%d=%x:%ux%u/%u f%x", i, s->texture[i], x->w, x->hh, x->levels, x->format); }
  if (d->index_size && !d->vertices && d->count == 2 && s->stream[0]) {        /* a letter or another small picture: its corners, floats or not */
    Buffer *b = OBJ(Buffer, s->stream[0]); u32 step = s->stride[0];
    for (u32 i = 0; i < 4; i++) { u32 at = s->offset[0] + ((u32)d->base + i) * step; fprintf(stderr, " |"); if (b->data && at + step <= b->size) for (u32 k = 0; k + 4 <= step; k += 4) { u32 w = L32(b->data + at + k); float x; memcpy(&x, &w, 4); if (w && (fabsf(x) < 1e-5f || fabsf(x) > 1e5f || x != x)) fprintf(stderr, " %08x", w); else fprintf(stderr, " %g", x); } }
  }
  fputc('\n', stderr);
}
void gfx9_draw(const State *s, const Draw *d) {
  if (!d->count || !target[0]) return;
  picture_begin(); ndraw++;
  Gfx9 *v = s->vshader ? shader_ready(s->vshader) : nil, *f = s->pshader ? shader_ready(s->pshader) : nil; if (!s->decl) { static int said; if (!said++) fprintf(stderr, "a draw without a vertex declaration was left out\n"); return; }
  u32 pic = pk_clock_pictures() + 1; if (pic >= log_first && pic <= log_last) draw_log(s, d, v, f);
  u32 srgb = s->render[RS_SRGBWRITE] != 0;
  /* Textures first: making one ready may need the encoder's place in the command buffer. */
  u32 used = f ? f->info.samplers : flat_samplers(s), vused = v ? v->info.samplers : 0; PipeKey k; memset(&k, 0, sizeof k);
#define TYPE(i) (f && f->info.major > 1 ? f->info.sampler_type[i] : s->texture[i] ? (OBJ(Texture, s->texture[i])->type == 5 ? 3 : OBJ(Texture, s->texture[i])->type) == 3 && OBJ(Texture, s->texture[i])->type == 3 ? 2 : OBJ(Texture, s->texture[i])->type == 5 ? 3 : 4 : 2)
  for (u32 i = 0; i < 16; i++) { if (used >> i & 1 && s->texture[i]) texture_ready(s->texture[i]); if (i < 4 && vused >> i & 1 && s->texture[16 + i]) texture_ready(s->texture[16 + i]); }
  if (!enc || pass_srgb != (int)srgb) { pass_end(); pass_begin((int)srgb); }
  pass_draws++;
  for (u32 i = 0; i < 16; i++) if (used >> i & 1) { u32 y = TYPE(i); bind_texture(s, 1, i, i, y, &k.shadow); if (!f || f->info.major < 2) k.types[0] |= (y - 2) << 2 * i; }
  for (u32 i = 0; i < 4; i++) if (vused >> i & 1) bind_texture(s, 0, 16 + i, i, v->info.sampler_type[i], 0);
  const u32 *r = s->render; const Decl *decl = OBJ(Decl, s->decl);
  /* vertices */
  int n = v ? v->info.n_in : 12; u32 have = 0, streams = 0;
  for (int i = 0; i < n; i++) {
    PkSem want = v ? v->info.in[i].sem : flat_sem[i];
    for (u32 e = 0; e < decl->n; e++) if (decl->e[e].usage == want.usage && decl->e[e].index == want.index) {
      u32 st = decl->e[e].stream; if (st > 15 || (d->vertices ? st != 0 : !s->stream[st])) break;
      k.attribute[i] = 1u + decl->e[e].type | st << 8 | (u32)decl->e[e].offset << 16; have |= 1u << i; streams |= 1u << st; break;
    }
  }
  if (!v && !(have & 0x801)) return;
  u32 instances = 1; if (s->freq[0] >> 30 == 1 && d->index_size && !d->vertices) instances = s->freq[0] & 0x3fffffff;
  for (u32 i = 0; i < 16; i++) if (streams >> i & 1) { k.stride[i] = d->vertices ? d->vertex_stride : s->stride[i]; if (s->freq[i] >> 31 && !d->vertices) k.step[i] = s->freq[i] & 0x3fffffff; }
  /* the pipeline */
  k.vs = v ? v->number : 0; k.ps = f ? f->number : 0; k.atest = r[RS_ALPHATEST] && r[RS_ALPHAFUNC] != 8 ? r[RS_ALPHAFUNC] : 0;
  if (r[RS_FOG] && (!f || f->info.major < 3)) k.fog = r[RS_FOGTABLE] ? 1 + r[RS_FOGTABLE] : 1;
  for (int i = 0; i < 4; i++) k.format[i] = (u32)pass_format[i]; k.depth = (u32)pass_depth; k.stencil = (u32)pass_stencil;
  if (r[RS_BLEND]) { int sep = r[RS_SEPARATE] != 0; u32 b[7] = {1, r[RS_SRCBLEND], r[RS_DESTBLEND], r[RS_BLENDOP], sep ? r[RS_SRCBLENDA] : r[RS_SRCBLEND], sep ? r[RS_DESTBLENDA] : r[RS_DESTBLEND], sep ? r[RS_BLENDOPA] : r[RS_BLENDOP]}; memcpy(k.blend, b, 28); }
  k.mask[0] = r[RS_WRITEMASK] & 15; for (int i = 1; i < 4; i++) k.mask[i] = r[RS_WRITEMASK1 + i - 1] & 15;
  if (!f) for (u32 i = 0; i < 8 && s->stage[i][TSS_COLOROP] > 1; i++) { u32 *q = k.flat + 7 * i; for (int j = 0; j < 6; j++) q[j] = s->stage[i][1 + j]; q[6] = (used >> i & 1) | (s->stage[i][TSS_COORD] & 0xffff) << 1; }
  id<MTLRenderPipelineState> pipe = pipeline(s, &k, v, f, have);
  if (last.pipe != pipe) { [enc setRenderPipelineState:pipe]; last.pipe = pipe; }
  u32 z[14] = {r[RS_ZENABLE] && target[4], r[RS_ZFUNC], r[RS_ZWRITE] != 0, r[RS_STENCIL] && pass_stencil}; if (!z[0]) z[1] = z[2] = 0;
  if (z[3]) { z[4] = r[RS_SMASK]; z[5] = r[RS_SWRITEMASK]; for (int i = 0; i < 4; i++) { z[6 + i] = r[RS_SFAIL + i]; z[10 + i] = r[r[RS_TWOSIDED] ? RS_CCW_SFAIL + i : RS_SFAIL + i]; } }
  id<MTLDepthStencilState> ds = depth_state(z); if (last.depth != ds) { [enc setDepthStencilState:ds]; last.depth = ds; }
  if (z[3] && last.sref != r[RS_SREF]) { [enc setStencilReferenceValue:r[RS_SREF] & 255]; last.sref = r[RS_SREF]; }
  if (last.cull != r[RS_CULL]) { [enc setCullMode:r[RS_CULL] == 2 ? MTLCullModeFront : r[RS_CULL] == 3 ? MTLCullModeBack : MTLCullModeNone]; last.cull = r[RS_CULL]; }
  if (last.fill != r[RS_FILLMODE]) { [enc setTriangleFillMode:r[RS_FILLMODE] == 2 ? MTLTriangleFillModeLines : MTLTriangleFillModeFill]; last.fill = r[RS_FILLMODE]; }
  if (r[RS_BLEND] && last.blend != r[RS_BLENDFACTOR]) { u32 q = last.blend = r[RS_BLENDFACTOR]; [enc setBlendColorRed:part(q, 16) green:part(q, 8) blue:part(q, 0) alpha:part(q, 24)]; }
  /* A bias of Direct3D 9 is a part of the depth's whole range; Metal counts in the smallest steps of a number near 1. */
  if (last.bias[0] != r[RS_DEPTHBIAS] || last.bias[1] != r[RS_SLOPEBIAS]) { last.bias[0] = r[RS_DEPTHBIAS]; last.bias[1] = r[RS_SLOPEBIAS]; [enc setDepthBias:as_float(r[RS_DEPTHBIAS]) * 16777216.0f slopeScale:as_float(r[RS_SLOPEBIAS]) clamp:0]; }
  const u32 *vp = s->viewport; double vw = vp[2] ? vp[2] : pass_w, vh = vp[3] ? vp[3] : pass_h, view[6] = {vp[0], vp[1], vw, vh, as_float(vp[4]), as_float(vp[5])};
  if (memcmp(last.view, view, sizeof view)) { memcpy(last.view, view, sizeof view); [enc setViewport:(MTLViewport){view[0], view[1], vw, vh, view[4], view[5]}]; }
  u32 cut[4] = {0, 0, pass_w, pass_h};
  if (r[RS_SCISSOR]) for (int i = 0; i < 4; i++) { u32 most = i & 1 ? pass_h : pass_w; cut[i] = (i32)s->scissor[i] < 0 ? 0 : s->scissor[i] < most ? s->scissor[i] : most; }
  if (cut[2] <= cut[0] || cut[3] <= cut[1]) return;
  if (memcmp(last.scissor, cut, 16)) { memcpy(last.scissor, cut, 16); [enc setScissorRect:(MTLScissorRect){cut[0], cut[1], cut[2] - cut[0], cut[3] - cut[1]}]; }
  /* constants */
  PkDraw u; memset(&u, 0, sizeof u); u.half_pixel[0] = (float)(1 / vw); u.half_pixel[1] = (float)(-1 / vh); u.half_pixel[2] = u.half_pixel[3] = 1; u.alpha_ref = (float)(r[RS_ALPHAREF] & 255) / 255.0f; u.bools = s->vbool;
  for (int i = 0; i < 3; i++) u.fog_colour[i] = part(r[RS_FOGCOLOR], 16 - 8 * i); u.fog_start = as_float(r[RS_FOGSTART]); u.fog_end = as_float(r[RS_FOGEND]); u.fog_density = as_float(r[RS_FOGDENSITY]);
  if (v) { constants(0, 16, s->vconst, 16u * (u32)v->info.max_const); if (v->info.uses_int) constants(0, 17, s->vint, 256); constants(0, 18, &u, sizeof u); }
  else {
    float m[20]; multiply(m, (const float *)s->transform[0], (const float *)s->transform[1]); multiply(m, m, (const float *)s->transform[2]); m[16] = (float)view[0]; m[17] = (float)view[1]; m[18] = (float)vw; m[19] = (float)vh; constants(0, 16, m, sizeof m);
  }
  if (f) { constants(1, 16, s->pconst, 16u * (u32)f->info.max_const); if (f->info.uses_int) constants(1, 17, s->pint, 256); u.bools = s->pbool;
    if (f->info.major < 2) for (int i = 0; i < 6; i++) { for (int j = 0; j < 4; j++) u.bump[i][j] = as_float(s->stage[i][7 + j]); u.bump_lum[i][0] = as_float(s->stage[i][22]); u.bump_lum[i][1] = as_float(s->stage[i][23]); } }
  else { float t[4] = {part(r[RS_TFACTOR], 16), part(r[RS_TFACTOR], 8), part(r[RS_TFACTOR], 0), part(r[RS_TFACTOR], 24)}; constants(1, 16, t, 16); }
  constants(1, 18, &u, sizeof u);
  /* and off */
  static const u8 per[7][2] = {{0, 0}, {1, 0}, {2, 0}, {1, 1}, {3, 0}, {1, 2}, {1, 2}}; static const MTLPrimitiveType types[7] = {0, MTLPrimitiveTypePoint, MTLPrimitiveTypeLine, MTLPrimitiveTypeLineStrip, MTLPrimitiveTypeTriangle, MTLPrimitiveTypeTriangleStrip, MTLPrimitiveTypeTriangle};
  if (d->prim < 1 || d->prim > 6) return; u32 count = d->count * per[d->prim][0] + per[d->prim][1];
  if (d->vertices) { u32 bytes = (d->index_size ? d->vertex_count : count) * d->vertex_stride, off; id<MTLBuffer> b; memcpy(scratch(bytes, &b, &off), M + d->vertices, bytes); bind_buffer(0, 0, b, off); }
  else for (u32 i = 0; i < 16; i++) if (streams >> i & 1) bind_buffer(0, i, buffer_ready(s->stream[i]), s->offset[i]);
  u32 isize = d->index_size, start = d->start; id<MTLBuffer> ib = nil; u32 ioff = 0; int base = d->base;
  if (d->indices) { u32 bytes = count * isize; memcpy(scratch(bytes, &ib, &ioff), M + d->indices, bytes); }
  else if (isize) { ib = buffer_ready(s->indices); ioff = start * isize; if ((u64)ioff + count * isize > OBJ(Buffer, s->indices)->size) { static int said; if (!said++) fprintf(stderr, "a draw reads past its index buffer\n"); return; } }
  if (d->prim == 6) {                         /* Metal has no fans */
    u32 off; id<MTLBuffer> b; u32 *q = (u32 *)scratch(d->count * 12, &b, &off); const u8 *in = isize ? (const u8 *)ib.contents + ioff : 0;
#define INDEX(i) (isize == 4 ? ((const u32 *)(const void *)in)[i] : isize ? ((const u16 *)(const void *)in)[i] : (i))
    for (u32 i = 0; i < d->count; i++) { q[3 * i] = INDEX(i + 1); q[3 * i + 1] = INDEX(i + 2); q[3 * i + 2] = INDEX(0); }
    if (!isize) { base = (int)start; } ib = b; ioff = off; isize = 4; count = d->count * 3;
  }
  if (isize) [enc drawIndexedPrimitives:types[d->prim] indexCount:count indexType:isize == 4 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16 indexBuffer:ib indexBufferOffset:ioff instanceCount:instances baseVertex:base baseInstance:0];
  else [enc drawPrimitives:types[d->prim] vertexStart:start vertexCount:count];
}

/* ---- clearing, copying, reading ---- */
static id<MTLRenderPipelineState> own_pipe(NSString *v, NSString *f, const MTLPixelFormat *format, MTLPixelFormat depth, MTLPixelFormat stencil, u32 mask, int blend) {
  static Table t = {10}; u32 k[10] = {(u32)v.hash, (u32)f.hash, (u32)format[0], (u32)format[1], (u32)format[2], (u32)format[3], (u32)depth, (u32)stencil, mask, (u32)blend}; __strong id *p = table_find(&t, k); if (*p) return *p;
  MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new]; d.vertexFunction = [own newFunctionWithName:v]; d.fragmentFunction = [own newFunctionWithName:f]; d.depthAttachmentPixelFormat = depth; d.stencilAttachmentPixelFormat = stencil;
  for (int i = 0; i < 4; i++) { d.colorAttachments[i].pixelFormat = format[i]; if (!format[i]) continue; d.colorAttachments[i].writeMask = mask;
    if (blend) { d.colorAttachments[i].blendingEnabled = YES; d.colorAttachments[i].destinationRGBBlendFactor = d.colorAttachments[i].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha; } }
  NSError *e = nil; *p = [dev newRenderPipelineStateWithDescriptor:d error:&e]; if (!*p) pk_die("a pipeline of our own failed: %s", e.localizedDescription.UTF8String); return *p;
}
static void clear_part(const i32 q[4], u32 flags, u32 colour, float z, u32 stencil) {
  if (!enc) pass_begin(0);
  float w = (float)pass_w, h = (float)pass_h, r[12] = {(float)q[0] / w * 2 - 1, 1 - (float)q[1] / h * 2, (float)q[2] / w * 2 - 1, 1 - (float)q[3] / h * 2, z, 0, 0, 0, part(colour, 16), part(colour, 8), part(colour, 0), part(colour, 24)};
  int colours = 0; for (int i = 0; i < 4; i++) colours += pass_format[i] != MTLPixelFormatInvalid;
  u32 k[14] = {1, 8, (flags & 2) != 0, (flags & 4) && pass_stencil, ~0u, 255, 3, 3, 3, 8, 3, 3, 3, 8}; if (!k[3]) memset(k + 4, 0, 40);
  [enc setRenderPipelineState:own_pipe(@"fill_v", colours > 1 ? @"fill_f" : @"fill_1", pass_format, pass_depth, pass_stencil, flags & 1 ? MTLColorWriteMaskAll : 0, 0)]; [enc setDepthStencilState:depth_state(k)]; [enc setStencilReferenceValue:stencil & 255];
  [enc setCullMode:MTLCullModeNone]; [enc setDepthBias:0 slopeScale:0 clamp:0]; [enc setTriangleFillMode:MTLTriangleFillModeFill]; [enc setViewport:(MTLViewport){0, 0, w, h, 0, 1}]; [enc setScissorRect:(MTLScissorRect){0, 0, pass_w, pass_h}];
  [enc setVertexBytes:r length:sizeof r atIndex:0]; [enc setFragmentBytes:r length:sizeof r atIndex:0]; [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
  memset((void *)&last, 0xff, sizeof last); memset((void *)&last, 0, offsetof(__typeof__(last), off)); pass_draws++;
}
void gfx9_clear(const State *s, u32 n, u32 rects, u32 flags, u32 colour, float z, u32 stencil) {
  picture_begin(); if (!target[4]) flags &= 1u; if (!flags || !target[0]) return;
  Surface *t = OBJ(Surface, target[0]); i32 w = (i32)t->w, h = (i32)t->hh; const u32 *vp = s->viewport; i32 a[4] = {(i32)vp[0], (i32)vp[1], (i32)(vp[0] + vp[2]), (i32)(vp[1] + vp[3])};
  u32 pic = pk_clock_pictures() + 1; if (pic >= log_first && pic <= log_last) fprintf(stderr, "%u.%u clear %x colour %08x z %g target %x %dx%d view %d,%d,%d,%d rects %u\n", pic, ndraw, flags, colour, z, target[0], w, h, a[0], a[1], a[2], a[3], n);
  if (s->render[RS_SCISSOR]) for (int i = 0; i < 2; i++) { if ((i32)s->scissor[i] > a[i]) a[i] = (i32)s->scissor[i]; if ((i32)s->scissor[2 + i] < a[2 + i]) a[2 + i] = (i32)s->scissor[2 + i]; }
  if (!rects) n = 0;
  if (!n && a[0] <= 0 && a[1] <= 0 && a[2] >= w && a[3] >= h) {
    if (enc && pass_draws) pass_end(); else if (enc) pass_end();
    if (flags & 1) wish.colour = colour; if (flags & 2) wish.z = z; if (flags & 4) wish.stencil = stencil; wish.flags |= flags; return;
  }
  for (u32 i = 0; i < (n ? n : 1); i++) {
    i32 q[4]; memcpy(q, a, 16); if (n) for (int j = 0; j < 2; j++) { i32 lo = (i32)L32(rects + 16 * i + 4 * (u32)j), hi = (i32)L32(rects + 16 * i + 8 + 4 * (u32)j); if (lo > q[j]) q[j] = lo; if (hi < q[2 + j]) q[2 + j] = hi; }
    if (q[0] < 0) q[0] = 0; if (q[1] < 0) q[1] = 0; if (q[2] > w) q[2] = w; if (q[3] > h) q[3] = h; if (q[2] > q[0] && q[3] > q[1]) clear_part(q, flags, colour, z, stencil);
  }
}
static void rect_of(u32 p, const Surface *s, u32 r[4]) { if (p) memcpy(r, M + p, 16); else { r[0] = r[1] = 0; r[2] = s->w; r[3] = s->hh; } }
void gfx9_copy(u32 from, u32 fr, u32 to, u32 tr, u32 filter) {
  picture_begin(); flush_wish(); pass_end();
  Surface *a = OBJ(Surface, from), *b = OBJ(Surface, to); u32 x[4], y[4], al, af, bl, bf; rect_of(fr, a, x); rect_of(tr, b, y); Gfx9 *g = surface_ready(from, &al, &af), *h = surface_ready(to, &bl, &bf);
  u32 pic = pk_clock_pictures() + 1; if (pic >= log_first && pic <= log_last) fprintf(stderr, "%u.%u copy %x %u,%u,%u,%u f%u to %x %u,%u,%u,%u f%u filter %u\n", pic, ndraw, from, x[0], x[1], x[2], x[3], a->format, to, y[0], y[1], y[2], y[3], b->format, filter);
  if (x[2] - x[0] == y[2] - y[0] && x[3] - x[1] == y[3] - y[1] && g->tex.pixelFormat == h->tex.pixelFormat) {
    id<MTLBlitCommandEncoder> e = [commands() blitCommandEncoder];
    [e copyFromTexture:g->tex sourceSlice:af sourceLevel:al sourceOrigin:MTLOriginMake(x[0], x[1], 0) sourceSize:MTLSizeMake(x[2] - x[0], x[3] - x[1], 1) toTexture:h->tex destinationSlice:bf destinationLevel:bl destinationOrigin:MTLOriginMake(y[0], y[1], 0)]; [e endEncoding];
  } else {
    if (fmt9(a->format).depth) pk_die("copying a depth picture to another size is not written yet"); if (!(b->usage & 1)) pk_die("a copy into a picture that nothing can be drawn into");
    MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor]; p.colorAttachments[0].texture = h->tex; p.colorAttachments[0].level = bl; p.colorAttachments[0].slice = bf; p.colorAttachments[0].loadAction = MTLLoadActionLoad; p.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> e = [commands() renderCommandEncoderWithDescriptor:p]; float aw = (float)a->w, ah = (float)a->hh, bw = (float)b->w, bh = (float)b->hh;
    float r[8] = {(float)y[0] / bw * 2 - 1, 1 - (float)y[1] / bh * 2, (float)y[2] / bw * 2 - 1, 1 - (float)y[3] / bh * 2, (float)x[0] / aw, (float)x[1] / ah, (float)x[2] / aw, (float)x[3] / ah};
    MTLPixelFormat pf[4] = {h->tex.pixelFormat, 0, 0, 0}; u32 ss[14] = {0, 3, 3, 3, 0, filter >= 2 ? 2 : 1, filter >= 2 ? 2 : 1, 0, 0, 0, 1};
    id<MTLTexture> src = al || af ? [g->tex newTextureViewWithPixelFormat:g->tex.pixelFormat textureType:MTLTextureType2D levels:NSMakeRange(al, 1) slices:NSMakeRange(af, 1)] : g->view;
    [e setRenderPipelineState:own_pipe(@"copy_v", @"copy_f", pf, 0, 0, MTLColorWriteMaskAll, 0)]; [e setVertexBytes:r length:sizeof r atIndex:0]; [e setFragmentTexture:src atIndex:0]; [e setFragmentSamplerState:sampler_state(ss, 0) atIndex:0]; [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4]; [e endEncoding];
  }
  if (b->owner && OBJ(Texture, b->owner)->autogen) h->stale = 1;
}
void gfx9_fill(u32 o, u32 rect, u32 colour) {
  picture_begin(); u32 keep[5]; memcpy(keep, target, sizeof keep); flush_wish(); pass_end(); memset(target, 0, sizeof target); target[0] = o; Surface *s = OBJ(Surface, o);
  if (!(s->usage & 1)) { if (rect) pk_die("ColorFill of a part of a plain surface is not written yet"); if (fmt9(s->format).bytes == 4) { if (!s->data) s->data = pk_guest_alloc(s->size, 1); for (u32 i = 0; i < s->size / 4; i++) S32(s->data + 4 * i, colour); s->locked |= 0x80000000u; } memcpy(target, keep, sizeof keep); return; }
  u32 r[4]; rect_of(rect, s, r); i32 q[4] = {(i32)r[0], (i32)r[1], (i32)r[2], (i32)r[3]};
  if (rect) clear_part(q, 1, colour, 0, 0); else { wish.flags = 1; wish.colour = colour; pass_begin(0); }
  pass_end(); memcpy(target, keep, sizeof keep);
}
static id<MTLBuffer> read_back(id<MTLTexture> t, u32 level, u32 face, u32 w, u32 h, u32 bytes) {
  id<MTLBuffer> b = buffer_new9(w * h * bytes); id<MTLBlitCommandEncoder> e = [commands() blitCommandEncoder];
  [e copyFromTexture:t sourceSlice:face sourceLevel:level sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1) toBuffer:b destinationOffset:0 destinationBytesPerRow:w * bytes destinationBytesPerImage:w * h * bytes]; [e endEncoding]; finish(); return b;
}
void gfx9_read(u32 o, u32 out, u32 pitch) {
  picture_begin(); flush_wish(); pass_end(); Surface *s = OBJ(Surface, o); u32 level, face, kind; Gfx9 *g = surface_ready(o, &level, &face); metal_format(s->format, (int *)&kind); u32 bytes = fmt9(s->format).bytes;
  if (kind == CONVERT || fmt9(s->format).depth) pk_die("reading a picture of format %u is not written yet", s->format);
  id<MTLBuffer> b = read_back(g->tex, level, face, s->w, s->hh, bytes); for (u32 y = 0; y < s->hh; y++) memcpy(M + out + y * pitch, (u8 *)b.contents + y * s->w * bytes, s->w * bytes);
}
static void write_shot(const char *name, id<MTLBuffer> b, u32 w, u32 h) { FILE *f = fopen(name, "wb"); if (!f) pk_die("cannot write %s", name); u32 d[2] = {w, h}; fwrite(d, 4, 2, f); fwrite(b.contents, 4, (size_t)w * h, f); fclose(f); }
/* PK_TARGETS=<picture>: after each pass of this picture, what it drew into (32-bit colours only). */
static void dump_target(void) {
  static int in; if (in || !shot_dir || !target[0] || fmt9(OBJ(Surface, target[0])->format).bytes != 4) return; in = 1;
  Surface *s = OBJ(Surface, target[0]); u32 l, f; Gfx9 *g = surface_ready(target[0], &l, &f); char n[1200]; snprintf(n, sizeof n, "%s/pass%04u-%03u-draw%u.raw", shot_dir, dump_pic, step++, ndraw); write_shot(n, read_back(g->tex, l, f, s->w, s->hh, 4), s->w, s->hh); in = 0;
}

/* ---- questions ---- */
void gfx9_query(u32 o, int end) {
  picture_begin(); Query *q = OBJ(Query, o); Gfx9 *g = MADE(q);
  if (end) { if (asking == o) { if (enc) [enc setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0]; asking = 0; } return; }
  g->nslots = 0; g->used = 0; asking = o; if (enc) ask_begin();
}
int gfx9_answer(u32 o, u32 *value, int flush) {
  Query *q = OBJ(Query, o); if (!q->slot) { *value = 0; return 1; } Gfx9 *g = objects[q->slot];
  if (g->used > atomic_load(&done)) { if (flush && g->used == serial) commit(); return 0; }
  u64 n = 0; for (int i = 0; i < g->nslots; i++) n += ((u64 *)seen_buffer.contents)[g->slots[i]]; *value = (u32)n; return 1;
}

/* ---- the picture ---- */
static int wanted_shot(u32 pic) { for (const char *s = shot_at; s && *s;) { char *e; long v = strtol(s, &e, 10); if (v == (long)pic) return 1; if (*e == '+' ) { long n = strtol(e + 1, &e, 10); if ((long)pic > v && n > 0 && ((long)pic - v) % n == 0) return 1; } if (*e != ',') break; s = e + 1; } return 0; }      /* "40,80" or "100+50": 100 and every 50 after it */
/* The screen's colour table (SetGammaRamp): games do their brightness and contrast with it. Here it belongs to the game's own picture, never to the whole screen. */
static float ramp[768];
void gfx9_ramp(const u16 *table) { for (int i = 0; i < 768; i++) ramp[i] = (table[i] >> 8) / 255.0f; }      /* screens read the upper 8 bits */
static void show(id<MTLTexture> t, u32 w, u32 h) {
  CAMetalLayer *layer = (__bridge CAMetalLayer *)pk_window_layer(); if (!layer) return;
  u64 began = now_ns(); void *rest = pk_rest_begin(); id<CAMetalDrawable> d = [layer nextDrawable]; pk_rest_end(rest); waited_ns += now_ns() - began; if (!d) return;
  MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor]; p.colorAttachments[0].texture = d.texture; p.colorAttachments[0].loadAction = MTLLoadActionClear; p.colorAttachments[0].storeAction = MTLStoreActionStore; p.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
  id<MTLRenderCommandEncoder> e = [commands() renderCommandEncoderWithDescriptor:p]; double dw = d.texture.width, dh = d.texture.height, a = dw / dh, b = (double)w / h; float sx = a > b ? (float)(b / a) : 1, sy = a > b ? 1 : (float)(a / b);
  float r[8] = {-sx, sy, sx, -sy, 0, 0, 1, 1}; MTLPixelFormat pf[4] = {d.texture.pixelFormat, 0, 0, 0}; u32 ss[14] = {0, 3, 3, 3, 0, 2, 2, 0, 0, 0, 1};
  [e setRenderPipelineState:own_pipe(@"copy_v", @"show_f", pf, 0, 0, MTLColorWriteMaskAll, 0)]; [e setFragmentBytes:ramp length:sizeof ramp atIndex:1]; [e setVertexBytes:r length:sizeof r atIndex:0]; [e setFragmentTexture:t atIndex:0]; [e setFragmentSamplerState:sampler_state(ss, 0) atIndex:0]; [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
  PkOverlay o; if (pk_overlay && pk_overlay((u32)dw, (u32)dh, &o) && o.texture && o.alpha > 0) {
    float q[8] = {o.x0, o.y1, o.x1, o.y0, 0, 0, 1, 1}; [e setRenderPipelineState:own_pipe(@"copy_v", @"over_f", pf, 0, 0, MTLColorWriteMaskAll, 1)]; [e setVertexBytes:q length:sizeof q atIndex:0]; [e setFragmentBytes:&o.alpha length:4 atIndex:1]; [e setFragmentTexture:(__bridge id<MTLTexture>)o.texture atIndex:0]; [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
  }
  [e endEncoding];
  /* a little under the time of one picture: a 60 Hz screen that runs a hair fast must not miss every other turn */
  if (pk_game.most_pictures && pk_display_vsync()) { if (@available(macOS 10.15.4, *)) { [commands() presentDrawable:d afterMinimumDuration:1.0 / pk_game.most_pictures - 0.0005]; return; } }
  [commands() presentDrawable:d];
}
/* Without the screen's own beat the kit keeps time. A late picture does not make the next ones hurry. */
static void hold_back(void) {
  static u64 due; static int test = -1; if (test < 0) test = getenv("PK_PACE") != 0;      /* PK_PACE=1: also in a hidden run */
  if (!pk_game.most_pictures || pk_clock_fixed() || (!test && (hidden || pk_display_vsync()))) { due = 0; return; }
  u64 now = now_ns(), step = 1000000000ull / (u32)pk_game.most_pictures;
  if (due > now && due - now <= step) { u64 ns = due - now; void *rest = pk_rest_begin(); usleep((useconds_t)(ns / 1000)); pk_rest_end(rest); waited_ns += ns; }
  else if (due + step < now) due = now;
  due += step;
}
void gfx9_present(u32 o) {
  picture_begin(); pk_window_picture(0); flush_wish(); pass_end(); u32 level, face, pic = pk_clock_pictures() + 1; Surface *s = OBJ(Surface, o); Gfx9 *g = surface_ready(o, &level, &face);
  if (shot_dir && wanted_shot(pic)) { char n[1200]; snprintf(n, sizeof n, "%s/shot%05u.raw", shot_dir, pic); 
    id<MTLBuffer> b = read_back(g->tex, 0, 0, s->w, s->hh, 4); u8 *px = b.contents;      /* as the player sees it */
    for (size_t i = 0; i < (size_t)s->w * s->hh; i++) for (int k = 0; k < 3; k++) px[i * 4 + k] = (u8)(ramp[(2 - k) * 256 + px[i * 4 + k]] * 255 + 0.5f);
    write_shot(n, b, s->w, s->hh);
  }
  hold_back(); pk_display_sync(); if (!hidden) { pk_window_vsync(pk_display_vsync()); show(g->tex, s->w, s->hh); }
  u64 t = now_ns(); void *rest = pk_rest_begin(); dispatch_semaphore_wait(room, DISPATCH_TIME_FOREVER); pk_rest_end(rest); waited_ns += now_ns() - t;
  dispatch_semaphore_t r = room; [commands() addCompletedHandler:^(id<MTLCommandBuffer> b) { (void)b; dispatch_semaphore_signal(r); }]; commit();
  t = now_ns(); if (last_ns && stat_n < 100000) stat_ms[stat_n++] = (u32)((t - last_ns - waited_ns) / 1000); last_ns = t; waited_ns = 0;
  if (stats_on && pic % 100 == 0) { u64 sum = 0; u32 most = 0; for (u32 i = stat_n > 100 ? stat_n - 100 : 0; i < stat_n; i++) { sum += stat_ms[i]; if (stat_ms[i] > most) most = stat_ms[i]; } fprintf(stderr, "picture %u: %u draws, work %.2f ms a picture, longest %.2f ms, %u pipelines\n", pic, ndraw, (double)sum / 100000.0, most / 1000.0, made_pipes); }
  pk_window_picture(1); ndraw = 0; objc_autoreleasePoolPop(pool); pool = 0;
}
void gfx9_init(void) { @autoreleasepool {
  if (dev) return;
  { const char *w = getenv("PK_WINDOW"); unsigned a = 0, b = 0; if (w && sscanf(w, "%ux%u", &a, &b) == 2 && a && b) pk_display_set_window(a, b); }
  dev = MTLCreateSystemDefaultDevice(); if (!dev) pk_die("there is no Metal device"); queue = [dev newCommandQueue]; room = dispatch_semaphore_create(3); apple = [dev supportsFamily:MTLGPUFamilyApple7];
  if (!dev.supportsBCTextureCompression) pk_die("this Mac's graphics chip cannot read the game's textures");
  NSError *e = nil; own = [dev newLibraryWithSource:[NSString stringWithUTF8String:own_src] options:nil error:&e]; if (!own) pk_die("our own shaders do not compile: %s", e.localizedDescription.UTF8String);
  seen_buffer = buffer_new9(SEEN * 8);
  for (int i = 0; i < 3; i++) {
    nothing[i] = texture_make(i == 1 ? 5 : i == 2 ? 4 : 3, 1, 1, 1, 1, 21, 0); u32 black = 0xff000000; for (u32 f = 0; f < (i == 1 ? 6u : 1u); f++) [nothing[i] replaceRegion:MTLRegionMake3D(0, 0, 0, 1, 1, 1) mipmapLevel:0 slice:f withBytes:&black bytesPerRow:4 bytesPerImage:4];
  }
  const char *h = getenv("PK_HIDDEN"); hidden = h && strcmp(h, "0"); shot_dir = getenv("PK_SHOTS"); shot_at = getenv("PK_SHOT_AT"); stats_on = getenv("PK_STATS") != 0; h = getenv("PK_TARGETS"); if (h) dump_pic = (u32)atoi(h);
  h = getenv("PK_DRAWLOG"); if (h && sscanf(h, "%u,%u", &log_first, &log_last) != 2) { log_first = 0; log_last = ~0u; }
  if (!hidden) dispatch_async(dispatch_get_main_queue(), ^{ pk_window_create((__bridge void *)dev); });
} }
