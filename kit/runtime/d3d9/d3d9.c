/* Direct3D 9: the game's objects and their state. metal9.m draws. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "d3d9.h"
#include "gfx.h"
#include "game.h"
#include "methods9.h"

#define BAD 0x8876086cu             /* D3DERR_INVALIDCALL */
#define NO_MEMORY 0x8876017cu
#define NONE 0x8876086au            /* D3DERR_NOTAVAILABLE */
static u32 d3d_call(C *c, int k), device_call(C *c, int k), surface_call(C *c, int k), volume_call(C *c, int k), texture_call(C *c, int k), buffer_call(C *c, int k), shader_call(C *c, int k),
  decl_call(C *c, int k), block_call(C *c, int k), query_call(C *c, int k), chain_call(C *c, int k);
static void surface_gone(u32 o), texture_gone(u32 o), buffer_gone(u32 o), shader_gone(u32 o), decl_gone(u32 o), block_gone(u32 o), query_gone(u32 o), device_gone(u32 o);
/* The picture counts once its call is over. */
static void device_done(C *c, int k) { if (k == Dev_Present && pk_clock_present()) exit(0); (void)c; }
static void chain_done(C *c, int k) { if (k == 3 && pk_clock_present()) exit(0); (void)c; }
static ComKind d3d_kind = {"D3D9", d3d_methods, 17, d3d_call, 0, 0, 1, 0, 0};
static ComKind device_kind = {"Device9", device_methods, DEVICE_METHODS, device_call, device_gone, 0, 1 + 17, 0, device_done};
static ComKind surface_kind = {"Surface9", surface_methods, 17, surface_call, surface_gone, 0, 0, 0, 0};
static ComKind volume_kind = {"Volume9", volume_methods, 11, volume_call, surface_gone, 0, 0, 0, 0};
static ComKind texture_kind = {"Texture9", texture_methods, 22, texture_call, texture_gone, 0, 0, 0, 0};
static ComKind cube_kind = {"CubeTexture9", cube_methods, 22, texture_call, texture_gone, 0, 0, 0, 0};
static ComKind voltex_kind = {"VolumeTexture9", voltex_methods, 22, texture_call, texture_gone, 0, 0, 0, 0};
static ComKind buffer_kind = {"Buffer9", buffer_methods, 14, buffer_call, buffer_gone, 0, 0, 0, 0};
static ComKind shader_kind = {"Shader9", shader_methods, 5, shader_call, shader_gone, 0, 0, 0, 0};
static ComKind decl_kind = {"VertexDeclaration9", decl_methods, 5, decl_call, decl_gone, 0, 0, 0, 0};
static ComKind block_kind = {"StateBlock9", block_methods, 6, block_call, block_gone, 0, 0, 0, 0};
static ComKind query_kind = {"Query9", query_methods, 8, query_call, query_gone, 0, 0, 0, 0};
static ComKind chain_kind = {"SwapChain9", chain_methods, 10, chain_call, 0, 0, 0, 0, chain_done};

/* ---- formats ---- */
Fmt fmt9(u32 f) {
  switch (f) {
    case 28: case 50: case 52: case 27: case 41: return (Fmt){1, 1, 1, 0};
    case 23: case 24: case 25: case 26: case 29: case 30: case 51: case 60: case 61: case 81: case 111: case 40: return (Fmt){1, 1, 2, 0};
    case 20: return (Fmt){1, 1, 3, 0};
    case 21: case 22: case 31: case 32: case 33: case 34: case 35: case 62: case 63: case 64: case 67: case 112: case 114: return (Fmt){1, 1, 4, 0};
    case 36: case 110: case 113: case 115: return (Fmt){1, 1, 8, 0};
    case 116: return (Fmt){1, 1, 16, 0};
    case 70: case 73: case 80: return (Fmt){1, 1, 2, 1};
    case 71: case 75: case 77: case 79: case 82: case 83: return (Fmt){1, 1, 4, 1};
    case FOURCC('D', 'X', 'T', '1'): case FOURCC('A', 'T', 'I', '1'): return (Fmt){4, 4, 8, 0};
    case FOURCC('D', 'X', 'T', '2'): case FOURCC('D', 'X', 'T', '3'): case FOURCC('D', 'X', 'T', '4'): case FOURCC('D', 'X', 'T', '5'): case FOURCC('A', 'T', 'I', '2'): return (Fmt){4, 4, 16, 0};
  }
  return (Fmt){1, 1, 0, 0};
}
static int renderable(u32 f) { switch (f) { case 21: case 22: case 23: case 31: case 32: case 34: case 35: case 36: case 111: case 112: case 113: case 114: case 115: case 116: return 1; } return 0; }

/* ---- the state ---- */
static State state, *cur = &state;           /* cur: where SetXxx writes: the device's state, or the block that is being recorded */
typedef struct { State s; u8 mask[WORDS]; } Block;
static Block *recording, *blocks[4096];
static u32 the_device, the_d3d, back, depth, target[5], pp[14], behaviour;
static u16 gamma_ramp[768]; static int fpu_single;
#define AT(field) (offsetof(State, field) / 4)
static ComKind *kind_of(u32 word) {
  if (word < AT(stream)) return &texture_kind;
  return word < AT(vshader) ? &buffer_kind : word < AT(decl) ? &shader_kind : &decl_kind;
}
static void set(u32 word, const void *v, u32 n) { memcpy((u32 *)cur + word, v, 4 * n); if (recording) memset(recording->mask + word, 1, n); }
static void set1(u32 word, u32 v) { ((u32 *)cur)[word] = v; if (recording) recording->mask[word] = 1; }
static void set_object(u32 word, u32 o) {
  u32 *p = (u32 *)cur + word, old = *p; if (recording) recording->mask[word] = 1;
  if (old == o) return;
  com_bind(o); *p = o; com_unbind(kind_of(word), old);
}
static void apply(Block *b) {
  State *keep = cur; Block *r = recording; cur = &state; recording = 0; const u32 *v = (const u32 *)&b->s;
  for (u32 i = 0; i < WORDS; i++) if (b->mask[i]) { if (i >= FIRST_OBJECT) set_object(i, v[i]); else ((u32 *)&state)[i] = v[i]; }
  cur = keep; recording = r;
}
static void capture(Block *b) {
  State *keep = cur; Block *r = recording; cur = &b->s; recording = 0; const u32 *v = (const u32 *)&state;
  for (u32 i = 0; i < WORDS; i++) if (b->mask[i]) { if (i >= FIRST_OBJECT) set_object(i, v[i]); else ((u32 *)&b->s)[i] = v[i]; }
  cur = keep; recording = r;
}
static u32 block_new(Block *b) {
  u32 i = 0; while (i < 4096 && blocks[i]) i++;
  if (i == 4096) pk_die("too many state blocks");
  u32 o = com_new(&block_kind, sizeof(ComHeader) + 4); if (!o) pk_die("out of guest memory");
  blocks[i] = b; S32(o + sizeof(ComHeader), i); return o;
}
#define BLOCK(o) blocks[L32((o) + sizeof(ComHeader))]
static void block_gone(u32 o) { Block *b = BLOCK(o); cur = &b->s; for (u32 i = FIRST_OBJECT; i < WORDS; i++) set_object(i, 0); cur = &state; BLOCK(o) = 0; free(b); }
/* The state of a new device, from the documentation of Direct3D 9. */
static void defaults(void) {
  static const u32 rs[][2] = {{7, 1}, {8, 3}, {9, 2}, {14, 1}, {16, 1}, {19, 2}, {20, 1}, {22, 3}, {23, 4}, {25, 8}, {37, 0x3f800000}, {38, 0x3f800000}, {53, 1}, {54, 1}, {55, 1}, {56, 8},
    {58, ~0u}, {59, ~0u}, {60, ~0u}, {136, 1}, {137, 1}, {141, 1}, {142, 1}, {145, 1}, {146, 2}, {154, 0x3f800000}, {155, 0x3f800000}, {158, 0x3f800000}, {161, 1}, {163, 0},
    {166, 0x42800000}, {168, 15}, {170, 0x3f800000}, {171, 1}, {172, 3}, {173, 1}, {178, 0x3f800000}, {179, 0x3f800000}, {180, 0}, {186, 1}, {187, 1}, {188, 1}, {189, 8},
    {190, 15}, {191, 15}, {192, 15}, {193, ~0u}, {207, 2}, {208, 1}, {209, 1}};
  for (u32 i = FIRST_OBJECT; i < WORDS; i++) set_object(i, 0);
  memset(&state, 0, FIRST_OBJECT * 4);
  for (u32 i = 0; i < sizeof rs / sizeof *rs; i++) state.render[rs[i][0]] = rs[i][1];
  state.render[RS_ZENABLE] = pp[9] != 0;
  for (int i = 0; i < SAMPLERS; i++) { u32 *s = state.sampler[i]; s[SS_U] = s[SS_V] = s[SS_W] = 1; s[SS_MAG] = s[SS_MIN] = 1; s[SS_ANISO] = 1; }
  for (int i = 0; i < 8; i++) { u32 *s = state.stage[i]; s[TSS_COLOROP] = i ? 1 : 4; s[TSS_COLORARG1] = 2; s[TSS_COLORARG2] = 1; s[TSS_ALPHAOP] = i ? 1 : 2; s[TSS_ALPHAARG1] = 2; s[TSS_ALPHAARG2] = 1; s[TSS_COORD] = (u32)i; s[26] = 1; s[27] = 1; s[28] = 1; }
  for (int t = 0; t < 9; t++) for (int i = 0; i < 4; i++) state.transform[t][5 * i] = 0x3f800000;
  for (int i = 0; i < 16; i++) state.freq[i] = 1;
}

/* ---- surfaces and textures ---- */
static void hold(u32 s) { if (s) com_bind(OBJ(Surface, s)->owner ? OBJ(Surface, s)->owner : s); }
static ComKind *texture_kind_of(u32 t) { u32 k = OBJ(Texture, t)->type; return k == 3 ? &texture_kind : k == 5 ? &cube_kind : &voltex_kind; }
static void drop(u32 s) { if (s) { u32 t = OBJ(Surface, s)->owner; if (t) com_unbind(texture_kind_of(t), t); else com_unbind(&surface_kind, s); } }
static u32 surface_ref(u32 s) { u32 t = OBJ(Surface, s)->owner; return com_ref(t ? t : s); }
static u32 give(u32 out, u32 surface) { if (!out) return BAD; S32(out, surface); if (!surface) return 0x88760866u; surface_ref(surface); return 0; }      /* D3DERR_NOTFOUND */
static u32 surface_new(u32 dev, u32 owner, u32 kind, u32 face, u32 level, u32 w, u32 h, u32 d, u32 format, u32 usage, u32 pool) {
  Fmt f = fmt9(format); u32 o = com_new(kind == 2 ? &volume_kind : &surface_kind, sizeof(Surface)); if (!o) return 0;
  Surface *s = OBJ(Surface, o); s->device = dev; s->owner = owner; s->kind = kind; s->face = face; s->level = level; s->w = w; s->hh = h; s->d = d; s->format = format; s->usage = usage; s->pool = pool;
  s->pitch = ((w + f.bw - 1) / f.bw * f.bytes + 3) & ~3u; s->size = s->pitch * ((h + f.bh - 1) / f.bh) * d; return o;
}
/* The game's side of the pixels. It exists from the first time that somebody wants to see or write it. */
static u32 pixels(Surface *s) { if (!s->data) { s->data = pk_guest_alloc(s->size, 1); if (!s->data) pk_die("out of guest memory for a picture of %u x %u", s->w, s->hh); } return s->data; }
static void surface_gone(u32 o) { Surface *s = OBJ(Surface, o); if (s->data) pk_guest_free(s->data); if (s->slot) gfx9_free(s->slot); }
static u32 texture_new(u32 type, u32 w, u32 h, u32 d, u32 levels, u32 usage, u32 format, u32 pool, u32 out) {
  if (!out || !w || !h || !d) return BAD;
  if (!fmt9(format).bytes) { fprintf(stderr, "a texture of unknown format %x\n", format); return NONE; }
  u32 full = 1; for (u32 m = w > h ? w : h, z = type == 4 ? d : 1; (m > z ? m : z) >> full; ) full++;
  int autogen = (usage & 0x400) != 0; u32 shown = !levels || levels > full ? full : levels; if (autogen) shown = 1;
  u32 o = com_new(type == 3 ? &texture_kind : type == 5 ? &cube_kind : &voltex_kind, sizeof(Texture)); if (!o) return NO_MEMORY;
  Texture *t = OBJ(Texture, o); t->device = the_device; t->type = type; t->w = w; t->hh = h; t->d = d; t->levels = shown; t->usage = usage; t->format = format; t->pool = pool; t->autogen = autogen ? full : 0;
  for (u32 f = 0; f < (type == 5 ? 6u : 1u); f++) for (u32 i = 0; i < shown; i++) {
    u32 s = surface_new(the_device, o, type == 4 ? 2 : 1, f, i, w >> i ? w >> i : 1, h >> i ? h >> i : 1, d >> i ? d >> i : 1, format, usage, pool); if (!s) pk_die("out of guest memory for a texture");
    t->level[f * 13 + i] = s;
  }
  S32(out, o); return 0;
}
static void texture_gone(u32 o) {
  Texture *t = OBJ(Texture, o);
  for (int i = 0; i < 6 * 13; i++) if (t->level[i]) com_release(t->type == 4 ? &volume_kind : &surface_kind, t->level[i]);
  if (t->slot) gfx9_free(t->slot);
}
static void changed(Surface *s) { if (s->owner) OBJ(Texture, s->owner)->dirty[s->face] |= 1u << s->level; else s->locked |= 0x80000000u; }
static int on_card(const Surface *s) { return (s->usage & 3) != 0; }      /* the graphics chip draws into it: its pixels are not the game's copy */
static u32 lock(u32 o, u32 out, u32 rect, u32 flags) {
  Surface *s = OBJ(Surface, o); if (!out) return BAD;
  Fmt f = fmt9(s->format); u32 p = pixels(s);
  if (on_card(s) && !s->locked) gfx9_read(o, p, s->pitch);
  u32 slice = s->d ? s->size / s->d : 0;
  S32(out, s->pitch); if (s->kind == 2) { S32(out + 4, slice); out += 4; }
  if (rect) {       /* RECT: left, top, right, bottom; D3DBOX: left, top, right, bottom, front, back */
    p += L32(rect + 4) / f.bh * s->pitch + L32(rect) / f.bw * f.bytes; if (s->kind == 2) p += L32(rect + 16) * slice;
  }
  S32(out + 4, p); s->locked |= 1; s->lock_flags = flags; return 0;
}
static u32 unlock(u32 o) {
  Surface *s = OBJ(Surface, o); if (!(s->locked & 1)) return 0;
  s->locked &= ~1u; if (!(s->lock_flags & 0x10)) changed(s);           /* D3DLOCK_READONLY */
  if (on_card(s) && !(s->lock_flags & 0x10)) pk_die("writing into a render target with Lock is not written yet");
  return 0;
}
static u32 describe(Surface *s, u32 p) {
  if (!p) return BAD;
  S32(p, s->format); S32(p + 4, s->kind); S32(p + 8, s->usage); S32(p + 12, s->pool);
  if (s->kind == 2) { S32(p + 16, s->w); S32(p + 20, s->hh); S32(p + 24, s->d); } else { S32(p + 16, s->multisample); S32(p + 20, 0); S32(p + 24, s->w); S32(p + 28, s->hh); }
  return 0;
}
static u32 device_of(u32 dev, u32 out) { if (!out) return BAD; S32(out, dev); com_ref(dev); return 0; }
static u32 resource(C *c, int k, u32 dev, u32 type) {      /* the methods that all resources have */
  switch (k) {
    case 3: return device_of(dev, A(1));
    case 4: case 6: return 0;                       /* SetPrivateData, FreePrivateData */
    case 5: return 0x88760866u;                     /* GetPrivateData: none */
    case 7: case 8: return 0;                       /* SetPriority, GetPriority */
    case 9: return 0;                               /* PreLoad */
    case 10: return type;
  }
  return 0;
}
static u32 surface_call(C *c, int k) {
  u32 o = A(0); Surface *s = OBJ(Surface, o);
  if (k == 0) { if (A(2)) S32(A(2), o); surface_ref(o); return 0; }
  if (k == 1) return surface_ref(o);
  if (k == 2) return s->owner ? com_release(texture_kind_of(s->owner), s->owner) : com_release(&surface_kind, o);
  switch (k) {
    case 11: { u32 up = s->owner ? s->owner : s->device; S32(A(2), up); com_ref(up); return 0; }      /* GetContainer */
    case 12: return describe(s, A(1));
    case 13: return lock(o, A(1), A(2), A(3));
    case 14: return unlock(o);
    case 15: case 16: pk_die("Direct3D surface method %s is not written yet", surface_methods[k].name);
  }
  return resource(c, k, s->device, 1);
}
static u32 volume_call(C *c, int k) {
  u32 o = A(0); Surface *s = OBJ(Surface, o);
  if (k == 0) { if (A(2)) S32(A(2), o); surface_ref(o); return 0; }
  if (k == 1) return surface_ref(o);
  if (k == 2) return com_release(&voltex_kind, s->owner);
  switch (k) {
    case 7: S32(A(2), s->owner); com_ref(s->owner); return 0;
    case 8: return describe(s, A(1));
    case 9: return lock(o, A(1), A(2), A(3));
    case 10: return unlock(o);
  }
  return resource(c, k, s->device, 2);
}
static u32 texture_call(C *c, int k) {
  u32 o = A(0); Texture *t = OBJ(Texture, o); if (k < 3) return com_basic(c, texture_kind_of(o), k);
  u32 cube = t->type == 5, face = cube && k > 17 ? A(1) : 0, level = cube && k > 17 ? A(2) : A(1), s = face < 6 && level < t->levels ? t->level[face * 13 + level] : 0;
  switch (k) {
    case 11: { u32 old = t->lod; t->lod = A(1); return old; }      /* SetLOD */
    case 12: return t->lod;
    case 13: return t->levels;
    case 14: return 0;                                              /* SetAutoGenFilterType: linear */
    case 15: return 2;
    case 16: return 0;                                              /* GenerateMipSubLevels: happens when the texture is used */
    case 17: return s ? describe(OBJ(Surface, s), A(2)) : BAD;
    case 18: return s ? give(A(2 + cube), s) : BAD;
    case 19: return s ? lock(s, A(2 + cube), A(3 + cube), A(4 + cube)) : BAD;
    case 20: return s ? unlock(s) : BAD;
    case 21: for (u32 f = 0; f < (cube ? 6u : 1u); f++) t->dirty[f] = ~0u; return 0;       /* AddDirtyRect */
  }
  return resource(c, k, t->device, t->type);
}

/* ---- vertices and indices ---- */
static u32 buffer_new(u32 size, u32 usage, u32 fvf, u32 format, u32 pool, u32 out) {
  if (!out || !size) return BAD;
  u32 data = pk_guest_alloc(size, 1); if (!data) return NO_MEMORY;    /* also for a sum that went below zero: the game goes on without it */
  u32 o = com_new(&buffer_kind, sizeof(Buffer)); if (!o) { pk_guest_free(data); return NO_MEMORY; }
  Buffer *b = OBJ(Buffer, o); b->device = the_device; b->size = size; b->usage = usage; b->fvf = fvf; b->format = format; b->pool = pool;
  b->data = data;
  S32(out, o); return 0;
}
static void buffer_gone(u32 o) { Buffer *b = OBJ(Buffer, o); pk_guest_free(b->data); if (b->slot) gfx9_free(b->slot); }
static u32 buffer_call(C *c, int k) {
  u32 o = A(0); if (k < 3) return com_basic(c, &buffer_kind, k);
  Buffer *b = OBJ(Buffer, o); int index = b->format != 100;
  switch (k) {
    case 11: {                                                      /* Lock(offset, size, &data, flags) */
      u32 off = A(1), n = A(2), flags = A(4); if (off > b->size || !A(3)) return BAD;
      if (!n || n > b->size - off) n = b->size - off;
      if (b->locked && !(flags & 0x10)) { u32 lo = b->lock_offset < off ? b->lock_offset : off, hi = b->lock_offset + b->lock_size > off + n ? b->lock_offset + b->lock_size : off + n; b->lock_offset = lo; b->lock_size = hi - lo; }
      else if (!b->locked) { b->lock_offset = off; b->lock_size = n; b->lock_flags = flags; }
      b->locked++; S32(A(3), b->data + off); return 0;
    }
    case 12:                                                        /* Unlock */
      if (!b->locked || --b->locked) return 0;
      if (!(b->lock_flags & 0x10)) gfx9_buffer(o, b->lock_offset, b->lock_size, b->lock_flags);
      return 0;
    case 13: {
      u32 p = A(1); if (!p) return BAD;
      S32(p, b->format); S32(p + 4, index ? 7 : 6); S32(p + 8, b->usage); S32(p + 12, b->pool); S32(p + 16, b->size); if (!index) S32(p + 20, b->fvf);
      return 0;
    }
  }
  return resource(c, k, b->device, index ? 7 : 6);
}

/* ---- shaders and declarations ---- */
static u32 shader_new(u32 code, u32 out, u32 pixel) {
  if (!code || !out) return BAD;
  if (L32(code) >> 16 != (pixel ? 0xffff : 0xfffe)) return BAD;
  u32 n = 1; while (L32(code + 4 * n) != 0xffff) { u32 t = L32(code + 4 * n); if ((t & 0xffff) == 0xfffe) n += 1 + (t >> 16 & 0x7fff); else n++; if (n > 65536) return BAD; }
  n++; u32 o = com_new(&shader_kind, sizeof(Shader)); if (!o) return NO_MEMORY;
  Shader *s = OBJ(Shader, o); s->device = the_device; s->words = n; s->code = pk_guest_alloc(4 * n, 0); if (!s->code) pk_die("out of guest memory for a shader");
  memcpy(M + s->code, M + code, 4 * n); S32(out, o); return 0;
}
static void shader_gone(u32 o) { Shader *s = OBJ(Shader, o); pk_guest_free(s->code); if (s->slot) gfx9_free(s->slot); }
static u32 shader_call(C *c, int k) {
  u32 o = A(0); if (k < 3) return com_basic(c, &shader_kind, k);
  Shader *s = OBJ(Shader, o); if (k == 3) return device_of(s->device, A(1));
  if (!A(2)) return BAD;
  if (A(1)) { if (L32(A(2)) < 4 * s->words) return BAD; memcpy(M + A(1), M + s->code, 4 * s->words); }      /* GetFunction */
  S32(A(2), 4 * s->words); return 0;
}
static u32 decl_new(u32 p, u32 out) {
  if (!p || !out) return BAD;
  u32 n = 0; while (L16(p + 8 * n) != 0xff) if (++n > 64) return BAD;
  u32 o = com_new(&decl_kind, sizeof(Decl)); if (!o) return NO_MEMORY;
  Decl *d = OBJ(Decl, o); d->device = the_device; d->n = n; memcpy(d->e, M + p, 8 * (n + 1)); S32(out, o); return 0;
}
static void decl_gone(u32 o) { if (OBJ(Decl, o)->slot) gfx9_free(OBJ(Decl, o)->slot); }
static u32 decl_call(C *c, int k) {
  u32 o = A(0); if (k < 3) return com_basic(c, &decl_kind, k);
  Decl *d = OBJ(Decl, o); if (k == 3) return device_of(d->device, A(1));
  if (!A(2)) return BAD;
  if (A(1)) memcpy(M + A(1), d->e, 8 * (d->n + 1)); S32(A(2), d->n + 1); return 0;
}
/* The declaration that a flexible vertex format stands for. Each is made once. */
static u32 fvf_decl(u32 f) {
  static struct { u32 fvf, decl; } made[256]; static int n;
  for (int i = 0; i < n; i++) if (made[i].fvf == f) return made[i].decl;
  if (n == 256) pk_die("too many vertex formats");
  u32 o = com_new(&decl_kind, sizeof(Decl)); if (!o) pk_die("out of guest memory");
  Decl *d = OBJ(Decl, o); d->device = the_device; d->fvf = f; u32 off = 0, k = 0;
#define E(type_, size_, usage_, index_) do { d->e[k].offset = (u16)off; d->e[k].type = type_; d->e[k].usage = usage_; d->e[k].index = (u8)(index_); k++; off += size_; } while (0)
  u32 pos = f & 0x400e;
  if (pos == 0x4002) E(3, 16, 0, 0); else if (pos == 4) E(3, 16, 9, 0); else E(2, 12, 0, 0);
  if (pos >= 6 && pos <= 14) {
    u32 w = (pos - 4) / 2; int last = (f & 0x1000) != 0, colour = (f & 0x8000) != 0; if (last || colour) w--;
    if (w) E((u8)(w - 1), 4 * w, 1, 0); if (last) E(5, 4, 2, 0); else if (colour) E(4, 4, 2, 0);
  }
  if (f & 0x10) E(2, 12, 3, 0); if (f & 0x20) E(0, 4, 4, 0); if (f & 0x40) E(4, 4, 10, 0); if (f & 0x80) E(4, 4, 10, 1);
  for (u32 i = 0; i < (f >> 8 & 15); i++) { static const u8 type[4] = {1, 2, 3, 0}, size[4] = {8, 12, 16, 4}; u32 q = f >> (16 + 2 * i) & 3; E(type[q], size[q], 5, i); }
#undef E
  d->e[k].stream = 0xff; d->e[k].type = 17; d->n = k; made[n].fvf = f; made[n++].decl = o; return o;
}

/* ---- state blocks and queries ---- */
static u32 block_call(C *c, int k) {
  u32 o = A(0); if (k < 3) return com_basic(c, &block_kind, k);
  if (k == 3) return device_of(the_device, A(1));
  if (k == 4) capture(BLOCK(o)); else apply(BLOCK(o));
  return 0;
}
static u32 block_create(u32 type, u32 out) {
  Block *b = calloc(1, sizeof *b); if (!b) pk_die("out of memory"); u8 *m = b->mask;
#define ALL(field) memset(m + AT(field), 1, sizeof state.field / 4)
  if (type == 1) memset(m, 1, WORDS);
  if (type == 3) { ALL(vconst); ALL(vint); ALL(vbool); ALL(vshader); ALL(decl); ALL(fvf); ALL(freq); for (int i = 0; i < 210; i++) m[AT(render) + (u32)i] = (i >= 28 && i <= 38) || (i >= 136 && i <= 152) || i == 9 || i == 22 || (i >= 154 && i <= 172); }
  if (type == 2) { ALL(pconst); ALL(pint); ALL(pbool); ALL(pshader); ALL(sampler); ALL(stage); for (int i = 0; i < 210; i++) m[AT(render) + (u32)i] = !(i >= 136 && i <= 152) && !(i >= 154 && i <= 166); }
#undef ALL
  capture(b); S32(out, block_new(b)); return 0;
}
static void query_gone(u32 o) { if (OBJ(Query, o)->slot) gfx9_free(OBJ(Query, o)->slot); }
static u32 query_call(C *c, int k) {
  u32 o = A(0); if (k < 3) return com_basic(c, &query_kind, k);
  Query *q = OBJ(Query, o);
  switch (k) {
    case 3: return device_of(q->device, A(1));
    case 4: return q->type;
    case 5: return 4;                                               /* event: a truth value; occlusion: a number of pixels */
    case 6: if (A(1) & 1) q->issued = 1; if (A(1) & 2) q->issued = 2; if (q->type == 9) gfx9_query(o, (A(1) & 1) != 0); return 0;       /* Issue(1 = end, 2 = begin) */
    case 7: {
      u32 v = 1; if (q->type == 9 && !gfx9_answer(o, &v, (A(3) & 1) != 0)) return 1;      /* S_FALSE: not known yet */
      if (A(1) && A(2) >= 4) S32(A(1), v); return 0;
    }
  }
  return 0;
}

/* ---- the card ---- */
/* The abilities of a good card of 2005 (shader model 3), as D3DCAPS9 lists them. */
static const u32 caps[76] = {
  1, 0, 0x20000, 0x60020000, 0x320, 0x8000000f, 1, 0x1bbff0, 0xfcff2, 0x7732191, 0xff, 0x3fff, 0x3fff, 0xff, 0x84208, 0x1ec45,
  0x7030700, 0x7030700, 0x7030700, 0x3f, 0x3f, 0x1f, 8192, 8192, 2048, 8192, 8192, 16, 0x501502f9, 0xccbebc20,
  0xccbebc20, 0x4cbebc20, 0x4cbebc20, 0, 0x1ff, 0x100008, 0x3feffff, 8, 8, 0x13b, 8, 6, 4, 0, 0x46000000,
  0x555555, 0xffffff, 16, 508, 0xfffe0300, 256, 0xffff0300, 0x7f7fffff, 0x51, 0, 0, 0, 0, 1, 0x3ff, 4, 0x3000300,
  1, 24, 32, 4, 0x1f, 24, 32, 4, 512, 0x1000100, 65535, 65535, 512, 512 };
static void put_caps(u32 p) { memcpy(M + p, caps, sizeof caps); }
static struct { u32 w, h; } modes[24] = {{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 800}, {1280, 1024}, {1440, 900}, {1600, 1200}, {1680, 1050}, {1920, 1080}, {1920, 1200}, {2560, 1440}, {2560, 1600}};
static u32 nmodes = 13;
void pk_add_mode(int w, int h) {
  u32 i = 0; while (i < nmodes && (modes[i].w < (u32)w || (modes[i].w == (u32)w && modes[i].h < (u32)h))) i++;
  if ((i < nmodes && modes[i].w == (u32)w && modes[i].h == (u32)h) || nmodes == 24) return;
  memmove(modes + i + 1, modes + i, (nmodes - i) * sizeof *modes); modes[i].w = (u32)w; modes[i].h = (u32)h; nmodes++;
}
static void put_mode(u32 p, u32 w, u32 h) { S32(p, w); S32(p + 4, h); S32(p + 8, 60); S32(p + 12, 22); }
API(d3d9, Direct3DCreate9, 1) { return com_new(&d3d_kind, sizeof(ComHeader)); }
static u32 format_check(u32 usage, u32 type, u32 f) {
  Fmt q = fmt9(f); if (!q.bytes || f == 20 || f == 27 || f == 29 || f == 41 || f == 40 || f == 82 || f == 83 || f == 71 || f == 73 || f == 79) return NONE;
  if (usage & 2) return q.depth && type != 4 && type != 5 ? 0 : NONE;
  if (q.depth) return type == 3 ? 0 : NONE;       /* a depth texture: a shadow map that compares by itself */
  if (usage & 1) return renderable(f) && type != 4 ? 0 : NONE;
  if (usage & 0x20000) return f == 114 || f == 116 ? 0 : NONE;    /* textures for the vertex shader */
  return 0;
}
static void screen_new(void) {      /* the pictures that belong to the device itself */
  for (int i = 0; i < 4; i++) { drop(target[i]); target[i] = 0; } drop(target[4]); target[4] = 0;
  if (back) com_release(&surface_kind, back); if (depth) com_release(&surface_kind, depth); depth = 0;
  if (!pp[0] || !pp[1]) { pp[0] = (u32)pk_game.screen_w; pp[1] = (u32)pk_game.screen_h; }
  if (!pp[2]) pp[2] = 22;
  back = surface_new(the_device, 0, 1, 0, 0, pp[0], pp[1], 1, pp[2], 1, 0); if (!back) pk_die("out of guest memory");
  if (pp[9]) { depth = surface_new(the_device, 0, 1, 0, 0, pp[0], pp[1], 1, pp[10], 2, 0); if (!depth) pk_die("out of guest memory"); }
  hold(target[0] = back); hold(target[4] = depth); gfx9_target(0, back); for (u32 i = 1; i < 4; i++) gfx9_target(i, 0); gfx9_target(4, depth);
  defaults(); state.viewport[2] = pp[0]; state.viewport[3] = pp[1]; state.viewport[5] = 0x3f800000; state.scissor[2] = pp[0]; state.scissor[3] = pp[1];
  pk_display_set_game(pp[0], pp[1]);
}
static void take_parameters(u32 p) {
  memcpy(pp, M + p, sizeof pp); if (!pp[3]) pp[3] = 1;
}
static void give_parameters(u32 p) { S32(p, pp[0]); S32(p + 4, pp[1]); S32(p + 8, pp[2]); S32(p + 12, pp[3]); }
static void device_gone(u32 o) { (void)o; the_device = 0; }
static u32 d3d_call(C *c, int k) {
  u32 o = A(0); if (k < 3) return com_basic(c, &d3d_kind, k);
  switch (k) {
    case 4: return 1;                                               /* GetAdapterCount */
    case 5: {                                                       /* GetAdapterIdentifier: driver, name, device, version, numbers */
      u32 p = A(3); if (!p) return BAD;
      memset(M + p, 0, 1100); strcpy((char *)M + p, "nv4_disp.dll"); strcpy((char *)M + p + 512, "NVIDIA GeForce 7800 GTX"); strcpy((char *)M + p + 1024, "\\\\.\\DISPLAY1");
      S32(p + 1056, 0x000a2918u); S32(p + 1060, 0x0006000eu); S32(p + 1064, 0x10de); S32(p + 1068, 0x0091); S32(p + 1072, 0); S32(p + 1076, 0xa1); S32(p + 1096, 1); return 0;
    }
    case 6: return A(2) == 22 ? nmodes : 0;                         /* GetAdapterModeCount(adapter, format) */
    case 7: if (A(2) != 22 || A(3) >= nmodes || !A(4)) return BAD; put_mode(A(4), modes[A(3)].w, modes[A(3)].h); return 0;
    case 8: if (!A(2)) return BAD; put_mode(A(2), (u32)pk_game.screen_w, (u32)pk_game.screen_h); return 0;
    case 9: return A(3) == 22 && (A(4) == 22 || A(4) == 21 || !A(4)) ? 0 : NONE;       /* CheckDeviceType(adapter, type, display, back, windowed) */
    case 10: return format_check(A(4), A(5), A(6));                 /* CheckDeviceFormat(adapter, type, display, usage, resource, format) */
    case 11: if (A(6)) S32(A(6), 1); return A(5) ? NONE : 0;        /* CheckDeviceMultiSampleType(.., format, windowed, samples, &quality) */
    case 12: case 13: return 0;                                     /* CheckDepthStencilMatch, CheckDeviceFormatConversion */
    case 14: if (!A(3)) return BAD; put_caps(A(3)); return 0;
    case 15: return 1;                                              /* GetAdapterMonitor */
    case 16: {                                                      /* CreateDevice(adapter, type, focus, behaviour, &parameters, &device) */
      u32 p = A(5), out = A(6); if (!p || !out) return BAD;
      if (the_device) pk_die("a second Direct3D device is not written yet");
      gfx9_init(); for (int i = 0; i < 768; i++) gamma_ramp[i] = (u16)(i % 256 * 257);
      gfx9_ramp(gamma_ramp); the_d3d = o; com_ref(o); behaviour = A(4);
      the_device = com_new(&device_kind, sizeof(ComHeader)); if (!the_device) return NO_MEMORY;
      take_parameters(p); if (!(behaviour & 2)) { fpu_single = 1; c->cw = (u16)((c->cw & ~0xf3fu) | 0x3fu); }       /* Direct3D sets the old floating-point unit to single precision */
      screen_new(); give_parameters(p); S32(out, the_device); if (!pp[8]) pk_cover_screen(c, pp[7] ? pp[7] : A(3));
      return 0;
    }
  }
  pk_die("Direct3D method %s is not written yet", d3d_methods[k].name); return 0;
}
static u32 sampler_of(u32 i) { return i < 16 ? i : i >= 257 && i <= 260 ? i - 241 : ~0u; }
static u32 transform_of(u32 t) { return t == 256 ? 0 : t == 2 ? 1 : t == 3 ? 2 : t >= 16 && t < 22 ? t - 13 : ~0u; }
static u32 constants(C *c, u32 field, u32 count, u32 width, int get) {       /* first, values, number */
  u32 at = A(1), p = A(2), n = A(3); if (!p || at + n > count) return BAD;
  if (get) memcpy(M + p, (u32 *)&state + field + at * width, 4 * n * width); else set(field + at * width, M + p, n * width);
  return 0;
}
static u32 bools(C *c, u32 field, int get) {
  u32 at = A(1), p = A(2), n = A(3), v = ((u32 *)(get ? &state : cur))[field]; if (!p || at + n > 16) return BAD;
  for (u32 i = 0; i < n; i++) if (get) S32(p + 4 * i, v >> (at + i) & 1); else v = (v & ~(1u << (at + i))) | (u32)(L32(p + 4 * i) != 0) << (at + i);
  if (!get) set1(field, v); return 0;
}
static u32 update_surface(u32 from, u32 r, u32 to, u32 point) {
  Surface *a = OBJ(Surface, from), *b = OBJ(Surface, to); Fmt f = fmt9(a->format); if (a->format != b->format) return BAD;
  u32 x0 = r ? L32(r) : 0, y0 = r ? L32(r + 4) : 0, x1 = r ? L32(r + 8) : a->w, y1 = r ? L32(r + 12) : a->hh, dx = point ? L32(point) : 0, dy = point ? L32(point + 4) : 0;
  if (x1 > a->w || y1 > a->hh || dx + (x1 - x0) > ((b->w + f.bw - 1) / f.bw * f.bw) || dy + (y1 - y0) > ((b->hh + f.bh - 1) / f.bh * f.bh)) return BAD;
  if (on_card(b)) pk_die("UpdateSurface into a render target is not written yet");
  u32 p = pixels(a), q = pixels(b), n = (x1 - x0 + f.bw - 1) / f.bw * f.bytes;
  for (u32 y = 0; y < (y1 - y0 + f.bh - 1) / f.bh; y++) memcpy(M + q + (dy / f.bh + y) * b->pitch + dx / f.bw * f.bytes, M + p + (y0 / f.bh + y) * a->pitch + x0 / f.bw * f.bytes, n);
  changed(b); return 0;
}
static u32 update_texture(u32 from, u32 to) {
  if (!from || !to) return BAD;
  Texture *a = OBJ(Texture, from), *b = OBJ(Texture, to); if (a->type != b->type || a->format != b->format) return BAD;
  u32 skip = 0; while (skip < a->levels && OBJ(Surface, a->level[skip])->w != b->w) skip++;      /* the source may have more large levels */
  for (u32 f = 0; f < (a->type == 5 ? 6u : 1u); f++) for (u32 i = 0; i < b->levels && i + skip < a->levels; i++) {
    Surface *s = OBJ(Surface, a->level[f * 13 + i + skip]), *d = OBJ(Surface, b->level[f * 13 + i]); if (!s->data) continue;
    if (s->size != d->size) return BAD; memcpy(M + pixels(d), M + s->data, s->size); changed(d);
  }
  return 0;
}
static u32 surface_out(u32 w, u32 h, u32 format, u32 usage, u32 pool, u32 samples, u32 out) {
  if (!out || !w || !h) return BAD; if (!fmt9(format).bytes) return NONE;
  u32 s = surface_new(the_device, 0, 1, 0, 0, w, h, 1, format, usage, pool); if (!s) return NO_MEMORY;
  OBJ(Surface, s)->multisample = samples; S32(out, s); return 0;
}
static u32 device_call(C *c, int k) {
  u32 o = A(0); if (k < 3) return com_basic(c, &device_kind, k);
  switch (k) {
    case Dev_TestCooperativeLevel: case Dev_EvictManagedResources: return 0;
    case Dev_GetAvailableTextureMem: return 0x20000000;
    case Dev_GetDirect3D: if (!A(1)) return BAD; S32(A(1), the_d3d); com_ref(the_d3d); return 0;
    case Dev_GetDeviceCaps: if (!A(1)) return BAD; put_caps(A(1)); return 0;
    case Dev_GetDisplayMode: if (!A(2)) return BAD; put_mode(A(2), pp[8] ? (u32)pk_game.screen_w : pp[0], pp[8] ? (u32)pk_game.screen_h : pp[1]); return 0;
    case Dev_GetCreationParameters: S32(A(1), 0); S32(A(1) + 4, 1); S32(A(1) + 8, pp[7]); S32(A(1) + 12, behaviour); return 0;
    case Dev_SetCursorProperties: case Dev_SetCursorPosition: return 0;
    case Dev_ShowCursor: return 0;
    case Dev_GetSwapChain: { static u32 chain; if (A(1) || !A(2)) return BAD; if (!chain) chain = com_new(&chain_kind, sizeof(ComHeader)); com_ref(chain); S32(A(2), chain); return 0; }
    case Dev_GetNumberOfSwapChains: return 1;
    case Dev_Reset: if (!A(1)) return BAD; take_parameters(A(1)); screen_new(); give_parameters(A(1)); if (!pp[8]) pk_cover_screen(c, pp[7] ? pp[7] : pk_main_hwnd()); return 0;
    case Dev_Present: gfx9_present(back); return 0;
    case Dev_GetBackBuffer: return A(1) || A(2) ? BAD : give(A(4), back);
    case Dev_GetRasterStatus: { static u32 line; if (!A(2)) return BAD; line = (line + 100) % (pp[1] + 30); S32(A(2), line >= pp[1]); S32(A(2) + 4, line >= pp[1] ? 0 : line); return 0; }
    case Dev_SetDialogBoxMode: return 0;
    case Dev_SetGammaRamp: if (!A(3)) return 0; memcpy(gamma_ramp, M + A(3), sizeof gamma_ramp); if (!pp[8]) gfx9_ramp(gamma_ramp);      /* Windows: only on a full screen */
      if (getenv("PK_STATS")) fprintf(stderr, "colour table: %u %u %u %u %u\n", gamma_ramp[0], gamma_ramp[64], gamma_ramp[128], gamma_ramp[192], gamma_ramp[255]);
      return 0;
    case Dev_GetGammaRamp: if (A(2)) memcpy(M + A(2), gamma_ramp, sizeof gamma_ramp); return 0;
    case Dev_CreateTexture: return texture_new(3, A(1), A(2), 1, A(3), A(4), A(5), A(6), A(7));
    case Dev_CreateVolumeTexture: return texture_new(4, A(1), A(2), A(3), A(4), A(5), A(6), A(7), A(8));
    case Dev_CreateCubeTexture: return texture_new(5, A(1), A(1), 1, A(2), A(3), A(4), A(5), A(6));
    case Dev_CreateVertexBuffer: return buffer_new(A(1), A(2), A(3), 100, A(4), A(5));
    case Dev_CreateIndexBuffer: return A(3) == 101 || A(3) == 102 ? buffer_new(A(1), A(2), 0, A(3), A(4), A(5)) : BAD;
    case Dev_CreateRenderTarget: return surface_out(A(1), A(2), A(3), 1, 0, A(4), A(7));
    case Dev_CreateDepthStencilSurface: return surface_out(A(1), A(2), A(3), 2, 0, A(4), A(7));
    case Dev_CreateOffscreenPlainSurface: return surface_out(A(1), A(2), A(3), 0, A(4), 0, A(5));
    case Dev_UpdateSurface: return update_surface(A(1), A(2), A(3), A(4));
    case Dev_UpdateTexture: return update_texture(A(1), A(2));
    case Dev_GetRenderTargetData: { Surface *s = OBJ(Surface, A(2)); gfx9_read(A(1), pixels(s), s->pitch); changed(s); return 0; }
    case Dev_GetFrontBufferData: { Surface *s = OBJ(Surface, A(2)); if (s->w != pp[0] || s->hh != pp[1]) pk_die("GetFrontBufferData of another size is not written yet"); gfx9_read(back, pixels(s), s->pitch); return 0; }
    case Dev_StretchRect: if (!A(1) || !A(3)) return BAD; gfx9_copy(A(1), A(2), A(3), A(4), A(5)); return 0;
    case Dev_ColorFill: gfx9_fill(A(1), A(2), A(3)); return 0;
    case Dev_SetRenderTarget: {
      u32 i = A(1), s = A(2); if (i > 3 || (!i && !s)) return BAD;
      hold(s); drop(target[i]); target[i] = s; gfx9_target(i, s);
      if (!i) { u32 v[6] = {0, 0, OBJ(Surface, s)->w, OBJ(Surface, s)->hh, 0, 0x3f800000}; memcpy(state.viewport, v, 24); memcpy(state.scissor, v, 16); }
      return 0;
    }
    case Dev_GetRenderTarget: return A(1) > 3 ? BAD : give(A(2), target[A(1)]);
    case Dev_SetDepthStencilSurface: hold(A(1)); drop(target[4]); target[4] = A(1); gfx9_target(4, A(1)); return 0;
    case Dev_GetDepthStencilSurface: return give(A(1), target[4]);
    case Dev_BeginScene: case Dev_EndScene: return 0;
    case Dev_Clear: { float z; u32 v = A(5); memcpy(&z, &v, 4); gfx9_clear(&state, A(1), A(2), A(3), A(4), z, A(6)); return 0; }
    case Dev_SetTransform: { u32 t = transform_of(A(1)); if (t == ~0u) return 0; set(AT(transform) + 16 * t, M + A(2), 16); return 0; }
    case Dev_GetTransform: { u32 t = transform_of(A(1)); if (t == ~0u) return BAD; memcpy(M + A(2), state.transform[t], 64); return 0; }
    case Dev_SetViewport: set(AT(viewport), M + A(1), 6); return 0;
    case Dev_GetViewport: memcpy(M + A(1), state.viewport, 24); return 0;
    case Dev_SetMaterial: set(AT(material), M + A(1), 17); return 0;
    case Dev_GetMaterial: memcpy(M + A(1), state.material, 68); return 0;
    case Dev_SetLight: case Dev_LightEnable: return 0;              /* for the fixed functions, which draw without light */
    case Dev_SetClipPlane: if (A(1) > 5) return BAD; set(AT(clip) + 4 * A(1), M + A(2), 4); return 0;
    case Dev_GetClipPlane: if (A(1) > 5) return BAD; memcpy(M + A(2), state.clip[A(1)], 16); return 0;
    case Dev_SetRenderState: if (A(1) < 210) set1(AT(render) + A(1), A(2)); return 0;
    case Dev_GetRenderState: if (A(1) >= 210) return BAD; S32(A(2), state.render[A(1)]); return 0;
    case Dev_CreateStateBlock: return block_create(A(1), A(2));
    case Dev_BeginStateBlock: if (recording) return BAD; recording = calloc(1, sizeof *recording); if (!recording) pk_die("out of memory"); cur = &recording->s; return 0;
    case Dev_EndStateBlock: { if (!recording || !A(1)) return BAD; Block *b = recording; recording = 0; cur = &state; S32(A(1), block_new(b)); return 0; }
    case Dev_SetClipStatus: return 0;
    case Dev_GetTexture: { u32 i = sampler_of(A(1)); if (i == ~0u || !A(2)) return BAD; S32(A(2), state.texture[i]); com_ref(state.texture[i]); return 0; }
    case Dev_SetTexture: { u32 i = sampler_of(A(1)); if (i == ~0u) return 0; set_object(AT(texture) + i, A(2)); return 0; }
    case Dev_GetTextureStageState: if (A(1) > 7 || A(2) > 32) return BAD; S32(A(3), state.stage[A(1)][A(2)]); return 0;
    case Dev_SetTextureStageState: if (A(1) > 7 || A(2) > 32) return BAD; set1(AT(stage) + 33 * A(1) + A(2), A(3)); return 0;
    case Dev_GetSamplerState: { u32 i = sampler_of(A(1)); if (i == ~0u || A(2) > 13) return BAD; S32(A(3), state.sampler[i][A(2)]); return 0; }
    case Dev_SetSamplerState: { u32 i = sampler_of(A(1)); if (i == ~0u || A(2) > 13) return 0; set1(AT(sampler) + 14 * i + A(2), A(3)); return 0; }
    case Dev_ValidateDevice: if (A(1)) S32(A(1), 1); return 0;
    case Dev_SetScissorRect: set(AT(scissor), M + A(1), 4); return 0;
    case Dev_GetScissorRect: memcpy(M + A(1), state.scissor, 16); return 0;
    case Dev_SetSoftwareVertexProcessing: case Dev_GetSoftwareVertexProcessing: case Dev_SetNPatchMode: case Dev_GetNPatchMode: return 0;
    case Dev_DrawPrimitive: { Draw d = {.prim = A(1), .start = A(2), .count = A(3)}; gfx9_draw(&state, &d); return 0; }
    case Dev_DrawIndexedPrimitive: {                                /* kind, base vertex, lowest vertex, their number, first index, count */
      if (!state.indices) return BAD;
      Draw d = {.prim = A(1), .base = (int)A(2), .start = A(5), .count = A(6), .index_size = OBJ(Buffer, state.indices)->format == 102 ? 4 : 2}; gfx9_draw(&state, &d); return 0;
    }
    case Dev_DrawPrimitiveUP: { Draw d = {.prim = A(1), .count = A(2), .vertices = A(3), .vertex_stride = A(4)}; gfx9_draw(&state, &d); set_object(AT(stream), 0); return 0; }
    case Dev_DrawIndexedPrimitiveUP: {                              /* kind, lowest vertex, their number, count, indices, format, vertices, stride */
      Draw d = {.prim = A(1), .count = A(4), .indices = A(5), .index_size = A(6) == 102 ? 4 : 2, .vertices = A(7), .vertex_stride = A(8), .vertex_count = A(2) + A(3)};
      gfx9_draw(&state, &d); set_object(AT(stream), 0); set_object(AT(indices), 0); return 0;
    }
    case Dev_CreateVertexDeclaration: return decl_new(A(1), A(2));
    case Dev_SetVertexDeclaration: set_object(AT(decl), A(1)); set1(AT(fvf), 0); return 0;
    case Dev_GetVertexDeclaration: S32(A(1), state.decl); com_ref(state.decl); return 0;
    case Dev_SetFVF: if (A(1)) set_object(AT(decl), fvf_decl(A(1))); set1(AT(fvf), A(1)); return 0;
    case Dev_GetFVF: S32(A(1), state.fvf); return 0;
    case Dev_CreateVertexShader: return shader_new(A(1), A(2), 0);
    case Dev_CreatePixelShader: return shader_new(A(1), A(2), 1);
    case Dev_SetVertexShader: set_object(AT(vshader), A(1)); return 0;
    case Dev_SetPixelShader: set_object(AT(pshader), A(1)); return 0;
    case Dev_GetVertexShader: S32(A(1), state.vshader); com_ref(state.vshader); return 0;
    case Dev_GetPixelShader: S32(A(1), state.pshader); com_ref(state.pshader); return 0;
    case Dev_SetVertexShaderConstantF: return constants(c, AT(vconst), 256, 4, 0);
    case Dev_GetVertexShaderConstantF: return constants(c, AT(vconst), 256, 4, 1);
    case Dev_SetPixelShaderConstantF: return constants(c, AT(pconst), 224, 4, 0);
    case Dev_GetPixelShaderConstantF: return constants(c, AT(pconst), 224, 4, 1);
    case Dev_SetVertexShaderConstantI: return constants(c, AT(vint), 16, 4, 0);
    case Dev_GetVertexShaderConstantI: return constants(c, AT(vint), 16, 4, 1);
    case Dev_SetPixelShaderConstantI: return constants(c, AT(pint), 16, 4, 0);
    case Dev_GetPixelShaderConstantI: return constants(c, AT(pint), 16, 4, 1);
    case Dev_SetVertexShaderConstantB: return bools(c, AT(vbool), 0);
    case Dev_GetVertexShaderConstantB: return bools(c, AT(vbool), 1);
    case Dev_SetPixelShaderConstantB: return bools(c, AT(pbool), 0);
    case Dev_GetPixelShaderConstantB: return bools(c, AT(pbool), 1);
    case Dev_SetStreamSource: { u32 i = A(1); if (i > 15) return BAD; set_object(AT(stream) + i, A(2)); if (A(2)) { set1(AT(offset) + i, A(3)); set1(AT(stride) + i, A(4)); } return 0; }
    case Dev_GetStreamSource: { u32 i = A(1); if (i > 15) return BAD; S32(A(2), state.stream[i]); com_ref(state.stream[i]); S32(A(3), state.offset[i]); S32(A(4), state.stride[i]); return 0; }
    case Dev_SetStreamSourceFreq: if (A(1) > 15) return BAD; set1(AT(freq) + A(1), A(2)); return 0;
    case Dev_GetStreamSourceFreq: if (A(1) > 15) return BAD; S32(A(2), state.freq[A(1)]); return 0;
    case Dev_SetIndices: set_object(AT(indices), A(1)); return 0;
    case Dev_GetIndices: S32(A(1), state.indices); com_ref(state.indices); return 0;
    case Dev_CreateQuery: {
      if (A(1) != 8 && A(1) != 9) return NONE;
      if (!A(2)) return 0;
      u32 q = com_new(&query_kind, sizeof(Query)); if (!q) return NO_MEMORY;
      OBJ(Query, q)->device = o; OBJ(Query, q)->type = A(1); S32(A(2), q); return 0;
    }
  }
  pk_die("Direct3D method %s is not written yet", device_methods[k].name); return 0;
}
static u32 chain_call(C *c, int k) {
  if (k < 3) return com_basic(c, &chain_kind, k);
  if (k == 3) { gfx9_present(back); return 0; }
  if (k == 5) return give(A(3), back);
  if (k == 8) return device_of(the_device, A(1));
  if (k == 9) { memcpy(M + A(1), pp, sizeof pp); return 0; }
  pk_die("Direct3D swap chain method %s is not written yet", chain_methods[k].name); return 0;
}

/* The desktop, for the rest of the kit: Direct3D's picture has the window for itself, so nothing else can be drawn on the screen. */
void pk_display_mode(int *w, int *h, int *bits) { int full = the_device && !pp[8]; *w = full ? (int)pp[0] : pk_game.screen_w; *h = full ? (int)pp[1] : pk_game.screen_h; *bits = 32; }
void pk_screen_picture(PkPicture *p) {
  static u32 *black; if (!black) black = calloc(4096 * 4096, 4); if (!black) pk_die("out of memory");
  int w, h, b; pk_display_mode(&w, &h, &b); *p = (PkPicture){(const u8 *)black, w, h, w * 4, 32, 0xff0000, 0xff00, 0xff, 0};
}
void pk_screen_changed(C *c) { (void)c; }
