/* Direct3D 8: the objects and their state. metal.m draws. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "win.h"
#include "com.h"
#include "gfx.h"
#include "game.h"
#include "d3d8.h"

static const ComMethod d3d_methods[] = {
  {"QueryInterface", 3}, {"AddRef", 1}, {"Release", 1}, {"RegisterSoftwareDevice", 2}, {"GetAdapterCount", 1}, {"GetAdapterIdentifier", 4}, {"GetAdapterModeCount", 2},
  {"EnumAdapterModes", 4}, {"GetAdapterDisplayMode", 3}, {"CheckDeviceType", 6}, {"CheckDeviceFormat", 7}, {"CheckDeviceMultiSampleType", 6},
  {"CheckDepthStencilMatch", 6}, {"GetDeviceCaps", 4}, {"GetAdapterMonitor", 2}, {"CreateDevice", 7} };
static const ComMethod device_methods[] = {
  {"QueryInterface", 3}, {"AddRef", 1}, {"Release", 1}, {"TestCooperativeLevel", 1}, {"GetAvailableTextureMem", 1}, {"ResourceManagerDiscardBytes", 2},
  {"GetDirect3D", 2}, {"GetDeviceCaps", 2}, {"GetDisplayMode", 2}, {"GetCreationParameters", 2}, {"SetCursorProperties", 4}, {"SetCursorPosition", 4},
  {"ShowCursor", 2}, {"CreateAdditionalSwapChain", 3}, {"Reset", 2}, {"Present", 5}, {"GetBackBuffer", 4}, {"GetRasterStatus", 2}, {"SetGammaRamp", 3},
  {"GetGammaRamp", 2}, {"CreateTexture", 8}, {"CreateVolumeTexture", 9}, {"CreateCubeTexture", 7}, {"CreateVertexBuffer", 6}, {"CreateIndexBuffer", 6},
  {"CreateRenderTarget", 7}, {"CreateDepthStencilSurface", 6}, {"CreateImageSurface", 5}, {"CopyRects", 6}, {"UpdateTexture", 3}, {"GetFrontBuffer", 2},
  {"SetRenderTarget", 3}, {"GetRenderTarget", 2}, {"GetDepthStencilSurface", 2}, {"BeginScene", 1}, {"EndScene", 1}, {"Clear", 7}, {"SetTransform", 3},
  {"GetTransform", 3}, {"MultiplyTransform", 3}, {"SetViewport", 2}, {"GetViewport", 2}, {"SetMaterial", 2}, {"GetMaterial", 2}, {"SetLight", 3}, {"GetLight", 3},
  {"LightEnable", 3}, {"GetLightEnable", 3}, {"SetClipPlane", 3}, {"GetClipPlane", 3}, {"SetRenderState", 3}, {"GetRenderState", 3}, {"BeginStateBlock", 1},
  {"EndStateBlock", 2}, {"ApplyStateBlock", 2}, {"CaptureStateBlock", 2}, {"DeleteStateBlock", 2}, {"CreateStateBlock", 3}, {"SetClipStatus", 2}, {"GetClipStatus", 2},
  {"GetTexture", 3}, {"SetTexture", 3}, {"GetTextureStageState", 4}, {"SetTextureStageState", 4}, {"ValidateDevice", 2}, {"GetInfo", 4}, {"SetPaletteEntries", 3},
  {"GetPaletteEntries", 3}, {"SetCurrentTexturePalette", 2}, {"GetCurrentTexturePalette", 2}, {"DrawPrimitive", 4}, {"DrawIndexedPrimitive", 6},
  {"DrawPrimitiveUP", 5}, {"DrawIndexedPrimitiveUP", 9}, {"ProcessVertices", 6}, {"CreateVertexShader", 5}, {"SetVertexShader", 2}, {"GetVertexShader", 2},
  {"DeleteVertexShader", 2}, {"SetVertexShaderConstant", 4}, {"GetVertexShaderConstant", 4}, {"GetVertexShaderDeclaration", 4}, {"GetVertexShaderFunction", 4},
  {"SetStreamSource", 4}, {"GetStreamSource", 4}, {"SetIndices", 3}, {"GetIndices", 3}, {"CreatePixelShader", 3}, {"SetPixelShader", 2}, {"GetPixelShader", 2},
  {"DeletePixelShader", 2}, {"SetPixelShaderConstant", 4}, {"GetPixelShaderConstant", 4}, {"GetPixelShaderFunction", 4}, {"DrawRectPatch", 4}, {"DrawTriPatch", 4},
  {"DeletePatch", 2} };
static const ComMethod texture_methods[] = {
  {"QueryInterface", 3}, {"AddRef", 1}, {"Release", 1}, {"GetDevice", 2}, {"SetPrivateData", 5}, {"GetPrivateData", 4}, {"FreePrivateData", 2}, {"SetPriority", 2},
  {"GetPriority", 1}, {"PreLoad", 1}, {"GetType", 1}, {"SetLOD", 2}, {"GetLOD", 1}, {"GetLevelCount", 1}, {"GetLevelDesc", 3}, {"GetSurfaceLevel", 3}, {"LockRect", 5},
  {"UnlockRect", 2}, {"AddDirtyRect", 2} };
static const ComMethod surface_methods[] = {
  {"QueryInterface", 3}, {"AddRef", 1}, {"Release", 1}, {"GetDevice", 2}, {"SetPrivateData", 5}, {"GetPrivateData", 4}, {"FreePrivateData", 2}, {"GetContainer", 3},
  {"GetDesc", 2}, {"LockRect", 4}, {"UnlockRect", 1} };
static const ComMethod buffer_methods[] = {
  {"QueryInterface", 3}, {"AddRef", 1}, {"Release", 1}, {"GetDevice", 2}, {"SetPrivateData", 5}, {"GetPrivateData", 4}, {"FreePrivateData", 2}, {"SetPriority", 2},
  {"GetPriority", 1}, {"PreLoad", 1}, {"GetType", 1}, {"Lock", 5}, {"Unlock", 1}, {"GetDesc", 2} };
static u32 d3d_call(C *c, int k), device_call(C *c, int k), texture_call(C *c, int k), surface_call(C *c, int k), buffer_call(C *c, int k);
static void device_gone(u32 obj), texture_gone(u32 obj), buffer_gone(u32 obj);
/* What the log of calls keeps besides the arguments; after Surface.UnlockRect, unless the lock was read-only: width, height, format, checksum. */
static int unlock_valid; static u32 unlocked[4];
static void d3d_more(C *c, int k, int after) {
  if (k == 8 && after) com_log_values(2, A(2), 4); else if (k == 13 && after) com_log_values(3, A(3), 53); else if (k == 15 && !after) com_log_values(5, A(5), 13);
}
static void device_more(C *c, int k, int after) {
  if (k == 7 && after) com_log_values(1, A(1), 53);
  if (after) return;
  if (k == 37) com_log_values(2, A(2), 16); else if (k == 40) com_log_values(1, A(1), 6); else if (k == 42) com_log_values(1, A(1), 17); else if (k == 44) com_log_values(2, A(2), 26);
}
static void surface_more(C *c, int k, int after) {
  (void)c; if (k != 10 || !after || !unlock_valid) return;
  com_log(0xE0FF0004u); for (int i = 0; i < 4; i++) com_log(unlocked[i]); unlock_valid = 0;
}
static u32 checksum(const u8 *bits, u32 pitch, u32 w, u32 h) {      /* 32-bit colours only */
  u32 s = 2166136261u;
  for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) s = (s ^ ((const u32 *)(const void *)(bits + y * pitch))[x]) * 16777619u;
  return s;
}
/* The picture counts once its call is over. */
static void device_done(C *c, int k) { if (k == 15 && pk_clock_present()) exit(0); (void)c; }
static ComKind d3d_kind = {"D3D", d3d_methods, 16, d3d_call, 0, 0, 1 + 0, d3d_more, 0};
static ComKind device_kind = {"Device", device_methods, 97, device_call, device_gone, 0, 1 + 16, device_more, device_done};
static ComKind texture_kind = {"Texture", texture_methods, 19, texture_call, texture_gone, 0, 1 + 113, 0, 0};
static ComKind surface_kind = {"Surface", surface_methods, 11, surface_call, 0, 0, 1 + 132, surface_more, 0};
static ComKind buffer_kind = {"Buffer", buffer_methods, 14, buffer_call, buffer_gone, 0, 1 + 143, 0, 0};

#define D3D_CAP_COUNT 53
static const u32 caps_table[D3D_CAP_COUNT] = {
  0x1, 0x0, 0x0, 0x200a0000, 0x20, 0x80000001, 0x3, 0x19aff1, 0xff2, 0x336199, 0xff, 0x1fff, 0x7ff, 0xff, 0xc528a, 0x1ec85,
  0x7030700, 0x7030700, 0x3030300, 0x1f, 0x1f, 0x1f, 0x4000, 0x4000, 0x800, 0x8000, 0x4000, 0x10, 0x501502f9, 0xc7000000,
  0xc7000000, 0x47000000, 0x47000000, 0x0, 0xff, 0x100008, 0x3feffff, 0x8, 0x8, 0x3b, 0x8, 0x8, 0x4, 0x0, 0x42800000,
  0x555555, 0xffffff, 0x10, 0x400, 0xfffe0101, 0x100, 0xffff0104, 0x7f7fffff
};


static const char *render_state_name(u32 s) {
  switch (s) {
    case D3DRS_ZENABLE: return "D3DRS_ZENABLE";
    case D3DRS_SHADEMODE: return "D3DRS_SHADEMODE";
    case D3DRS_ZWRITEENABLE: return "D3DRS_ZWRITEENABLE";
    case D3DRS_ALPHATESTENABLE: return "D3DRS_ALPHATESTENABLE";
    case D3DRS_SRCBLEND: return "D3DRS_SRCBLEND";
    case D3DRS_DESTBLEND: return "D3DRS_DESTBLEND";
    case D3DRS_CULLMODE: return "D3DRS_CULLMODE";
    case D3DRS_ZFUNC: return "D3DRS_ZFUNC";
    case D3DRS_ALPHAREF: return "D3DRS_ALPHAREF";
    case D3DRS_ALPHAFUNC: return "D3DRS_ALPHAFUNC";
    case D3DRS_DITHERENABLE: return "D3DRS_DITHERENABLE";
    case D3DRS_ALPHABLENDENABLE: return "D3DRS_ALPHABLENDENABLE";
    case D3DRS_FOGENABLE: return "D3DRS_FOGENABLE";
    case D3DRS_SPECULARENABLE: return "D3DRS_SPECULARENABLE";
    case D3DRS_FOGCOLOR: return "D3DRS_FOGCOLOR";
    case D3DRS_FOGSTART: return "D3DRS_FOGSTART";
    case D3DRS_FOGEND: return "D3DRS_FOGEND";
    case D3DRS_STENCILENABLE: return "D3DRS_STENCILENABLE";
    case D3DRS_STENCILFAIL: return "D3DRS_STENCILFAIL";
    case D3DRS_STENCILZFAIL: return "D3DRS_STENCILZFAIL";
    case D3DRS_STENCILPASS: return "D3DRS_STENCILPASS";
    case D3DRS_STENCILFUNC: return "D3DRS_STENCILFUNC";
    case D3DRS_STENCILREF: return "D3DRS_STENCILREF";
    case D3DRS_STENCILMASK: return "D3DRS_STENCILMASK";
    case D3DRS_STENCILWRITEMASK: return "D3DRS_STENCILWRITEMASK";
    case D3DRS_CLIPPING: return "D3DRS_CLIPPING";
    case D3DRS_LIGHTING: return "D3DRS_LIGHTING";
    case D3DRS_AMBIENT: return "D3DRS_AMBIENT";
    case D3DRS_COLORVERTEX: return "D3DRS_COLORVERTEX";
    case D3DRS_LOCALVIEWER: return "D3DRS_LOCALVIEWER";
    case D3DRS_DIFFUSEMATERIALSOURCE: return "D3DRS_DIFFUSEMATERIALSOURCE";
    case D3DRS_SPECULARMATERIALSOURCE: return "D3DRS_SPECULARMATERIALSOURCE";
    case D3DRS_AMBIENTMATERIALSOURCE: return "D3DRS_AMBIENTMATERIALSOURCE";
    case D3DRS_EMISSIVEMATERIALSOURCE: return "D3DRS_EMISSIVEMATERIALSOURCE";
    case D3DRS_FOGVERTEXMODE: return "D3DRS_FOGVERTEXMODE";
    case D3DRS_NORMALIZENORMALS: return "D3DRS_NORMALIZENORMALS";
    case D3DRS_COLORWRITEENABLE: return "D3DRS_COLORWRITEENABLE";
    case D3DRS_BLENDOP: return "D3DRS_BLENDOP";
    default: return 0;
  }
}
static void check_render_state(u32 s, u32 v) {
  const char *n = render_state_name(s); if (!n) pk_die("render state %u is not written yet", s);
  int bad = 0;
  switch (s) {
    case D3DRS_ZENABLE: case D3DRS_ZWRITEENABLE: case D3DRS_ALPHATESTENABLE: case D3DRS_DITHERENABLE:
    case D3DRS_ALPHABLENDENABLE: case D3DRS_FOGENABLE: case D3DRS_STENCILENABLE: case D3DRS_LIGHTING:
    case D3DRS_COLORVERTEX: case D3DRS_DIFFUSEMATERIALSOURCE: case D3DRS_LOCALVIEWER: case D3DRS_SPECULARMATERIALSOURCE:
    case D3DRS_AMBIENTMATERIALSOURCE: case D3DRS_EMISSIVEMATERIALSOURCE: bad = v > 1; break;
    case D3DRS_NORMALIZENORMALS: bad = v > 1; break;
    case D3DRS_SHADEMODE: bad = v != 1 && v != 2; break;
    case D3DRS_SRCBLEND: case D3DRS_DESTBLEND: bad = v < 1 || v > 11; break;
    case D3DRS_CULLMODE: bad = v < 1 || v > 3; break;
    case D3DRS_ZFUNC: case D3DRS_ALPHAFUNC: case D3DRS_STENCILFAIL: case D3DRS_STENCILZFAIL:
    case D3DRS_STENCILPASS: case D3DRS_STENCILFUNC: bad = v < 1 || v > 8; break;
    case D3DRS_ALPHAREF: bad = v > 255; break;
    case D3DRS_SPECULARENABLE: bad = v != 0; break;
    case D3DRS_CLIPPING: bad = v != 1; break;
    case D3DRS_FOGVERTEXMODE: bad = v > 3; break;
    case D3DRS_COLORWRITEENABLE: bad = v > 15; break;
    case D3DRS_BLENDOP: bad = v < 1 || v > 5; break;
    default: break;
  }
  if (bad) pk_die("render state %s value %u is not written yet", n, v);
}
static const char *texture_state_name(u32 t) {
  switch (t) {
    case D3DTSS_COLOROP: return "D3DTSS_COLOROP";
    case D3DTSS_COLORARG1: return "D3DTSS_COLORARG1";
    case D3DTSS_COLORARG2: return "D3DTSS_COLORARG2";
    case D3DTSS_ALPHAOP: return "D3DTSS_ALPHAOP";
    case D3DTSS_ALPHAARG1: return "D3DTSS_ALPHAARG1";
    case D3DTSS_ALPHAARG2: return "D3DTSS_ALPHAARG2";
    case D3DTSS_TEXCOORDINDEX: return "D3DTSS_TEXCOORDINDEX";
    case D3DTSS_ADDRESSU: return "D3DTSS_ADDRESSU";
    case D3DTSS_ADDRESSV: return "D3DTSS_ADDRESSV";
    case D3DTSS_MAGFILTER: return "D3DTSS_MAGFILTER";
    case D3DTSS_MINFILTER: return "D3DTSS_MINFILTER";
    case D3DTSS_MIPFILTER: return "D3DTSS_MIPFILTER";
    case D3DTSS_TEXTURETRANSFORMFLAGS: return "D3DTSS_TEXTURETRANSFORMFLAGS";
    default: return 0;
  }
}
static void check_texture_stage_state(u32 t, u32 v) {
  const char *n = texture_state_name(t); if (!n) pk_die("texture stage state %u is not written yet", t);
  int bad = 0;
  switch (t) {
    case D3DTSS_COLOROP: case D3DTSS_ALPHAOP: bad = v > 5; break;             /* 0: not set yet */
    case D3DTSS_COLORARG1: case D3DTSS_COLORARG2: case D3DTSS_ALPHAARG1: case D3DTSS_ALPHAARG2: bad = v > 2; break;
    case D3DTSS_TEXCOORDINDEX: {
      u32 mode = v & 0xffff0000u, index = v & 0xffffu;
      if (mode == 0x10000u || mode == 0x20000u || mode == 0x30000u) bad = index > 2;   /* camera-space normal, position, reflection */
      else if (mode == 0) bad = index > 2;
      else bad = 1;
      break;
    }
    case D3DTSS_ADDRESSU: case D3DTSS_ADDRESSV: bad = v != 0 && v != 1 && v != 3; break;
    case D3DTSS_MAGFILTER: case D3DTSS_MINFILTER: bad = v > 2; break;
    case D3DTSS_MIPFILTER: bad = v > 2; break;
    case D3DTSS_TEXTURETRANSFORMFLAGS: bad = v != 0 && v != 2; break;
  }
  if (bad) pk_die("texture stage state %s value %u is not written yet", n, v);
}

API(d3d8, Direct3DCreate8, 1) { return com_new(&d3d_kind, (u32)sizeof(ComHeader)); }
static void fill_mode(u32 p) { S32(p, (u32)pk_game.screen_w); S32(p + 4, (u32)pk_game.screen_h); S32(p + 8, 60); S32(p + 12, 22); }
static void fill_caps(u32 p) { for (int i = 0; i < D3D_CAP_COUNT; i++) S32(p + 4u * (u32)i, caps_table[i]); }
static void fill_desc(Surface *s, u32 p) {
  S32(p, s->format); S32(p + 4, 1); S32(p + 8, s->usage); S32(p + 12, s->pool);
  S32(p + 16, s->size); S32(p + 20, 0); S32(p + 24, s->width); S32(p + 28, s->height);
}
static u32 surface_new(u32 device, u32 owner, u32 width, u32 height, u32 format, u32 usage, u32 pool) {
  if (format != 21 && !(format == 41 && owner)) pk_die("surface format %u is not written yet", format);
  if (!width || !height) return 0;
  u64 bytes = (u64)width * format_bytes(format) * height; if (bytes > 0x70000000ull) return 0;
  u32 size = (u32)bytes, total = (u32)sizeof(Surface) + size;
  u32 o = com_new(&surface_kind, total); if (!o) return 0;
  Surface *s = (Surface *)(M + o);
  s->device = device; s->owner = owner; s->width = width; s->height = height; s->format = format;
  s->usage = usage; s->pool = pool; s->size = size; s->pitch = width * format_bytes(format); s->data = o + (u32)sizeof(Surface);
  return o;
}
static u32 texture_new(Device *d, u32 width, u32 height, u32 levels, u32 usage, u32 format, u32 pool) {
  if (!width || !height) return 0;
  if (!levels) {
    u32 w = width, h = height; levels = 0;
    while (w > 1 || h > 1) { levels++; w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1; }
    levels++;
  }
  if (levels > 16) levels = 16;
  u32 o = com_new(&texture_kind, (u32)sizeof(Texture)); if (!o) return 0;
  Texture *t = (Texture *)(M + o);
  t->device = (u32)((u8 *)d - M); t->width = width; t->height = height; t->levels = levels;
  t->usage = usage; t->format = format; t->pool = pool;
  u32 w = width, h = height;
  for (u32 i = 0; i < levels; i++) {
    u32 s = surface_new(t->device, o, w ? w : 1, h ? h : 1, format, usage, pool);
    if (s) get_surface(s)->level = i;
    if (!s) { com_release(&texture_kind, o); return 0; }
    t->surfaces[i] = s; w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1;
  }
  return o;
}
static Buffer *buffer_new(u32 device, u32 size, u32 usage, u32 fvf, u32 format, u32 pool) {
  /* A game's sum can go below zero, for example for a surface with one row: Direct3D refuses that, and the game goes on without it. */
  if (!size || size > 0xffffffffu - (u32)sizeof(Buffer)) return 0;
  u32 o = com_new(&buffer_kind, (u32)sizeof(Buffer) + size); if (!o) return 0;
  Buffer *b = (Buffer *)(M + o);
  b->device = device; b->size = size; b->usage = usage; b->fvf = fvf; b->format = format; b->pool = pool;
  b->data = o + (u32)sizeof(Buffer);
  return b;
}

static void texture_gone(u32 obj) {
  gfx_release(obj, GFX_TEXTURE); Texture *t = get_texture(obj);
  for (u32 i = 0; i < t->levels && i < 16; i++) com_release(&surface_kind, t->surfaces[i]);
}
static void buffer_gone(u32 obj) { gfx_release(obj, GFX_BUFFER); }
static void device_gone(u32 obj) {
  gfx_release(obj, GFX_DEVICE); Device *d = get_device(obj);
  for (int i = 0; i < 8; i++) com_unbind(&texture_kind, d->textures[i]);
  for (int i = 0; i < 16; i++) com_unbind(&buffer_kind, d->streams[i][0]);
  com_unbind(&buffer_kind, d->indices);
  com_release(&surface_kind, d->backbuffer); com_release(&surface_kind, d->render_target); com_release(&surface_kind, d->depth_surface);
  com_release(&d3d_kind, d->d3d);
}
/* The state of a new device, from the Direct3D 8 documentation. The game depends on it when it makes a second device. */
static void device_defaults(Device *d) {
  static const u32 rs[][2] = {{7, 1}, {8, 3}, {9, 2}, {14, 1}, {16, 1}, {19, 2}, {20, 1}, {22, 3}, {23, 4}, {25, 8}, {37, 0x3f800000}, {38, 0x3f800000},
    {53, 1}, {54, 1}, {55, 1}, {56, 8}, {58, ~0u}, {59, ~0u}, {60, ~0u}, {136, 1}, {137, 1}, {141, 1}, {142, 1}, {145, 1}, {146, 2}, {168, 15}, {171, 1}};
  for (u32 i = 0; i < sizeof rs / sizeof *rs; i++) d->render[rs[i][0]] = rs[i][1];
  if (!d->pp[8]) d->render[7] = 0;           /* no depth buffer */
  for (u32 i = 0; i < 8; i++) {
    u32 *t = d->texstage[i]; t[1] = i ? 1 : 4; t[2] = 2; t[3] = 1; t[4] = i ? 1 : 2; t[5] = 2; t[6] = 1; t[11] = i; t[13] = t[14] = t[25] = 1; t[16] = t[17] = 1; t[21] = 1;
  }
  for (u32 i = 0; i < 264; i++) for (u32 j = 0; j < 4; j++) d->transforms[i][5 * j] = 0x3f800000;
  d->viewport[2] = d->pp[0]; d->viewport[3] = d->pp[1]; d->viewport[5] = 0x3f800000;
}
static u32 d3d_call(C *c, int k) {
  if (k < 3) return com_basic(c, &d3d_kind, k);
  u32 obj = A(0); Device *d; (void)d;
  switch (k) {
    case 8: { u32 p = A(2); if (p) fill_mode(p); return 0; }      /* GetAdapterDisplayMode */
    case 10: return A(6) == 0x14u ? 0x8876086au : 0;              /* CheckDeviceFormat */
    case 13: { u32 p = A(3); if (p) fill_caps(p); return 0; }     /* GetDeviceCaps */
    case 15: {                                                    /* CreateDevice */
      u32 pp = A(5), out = A(6); if (!pp || !out) return 0x8876086au;
      u32 dev = com_new(&device_kind, (u32)sizeof(Device)); if (!dev) return 0x8876086au;
      Device *nd = get_device(dev); nd->d3d = obj; com_ref(obj);
      for (int i = 0; i < 13; i++) nd->pp[i] = L32(pp + 4u * (u32)i);
      u32 format = nd->pp[2] ? nd->pp[2] : 0x15u;
      nd->backbuffer = surface_new(dev, 0, nd->pp[0], nd->pp[1], format, 1, 0);
      if (!nd->backbuffer) { com_release(&device_kind, dev); return 0x8876086au; }
      device_defaults(nd);
      nd->matrix_dirty = 1;
      c->cw = (u16)((c->cw & ~0xf3fu) | 0x3fu);
      gfx_init(nd->pp[0], nd->pp[1]);
      S32(out, dev); return 0;
    }
    default: pk_die("Direct3D method %s is not written yet", d3d_methods[k].name); return 0;
  }
}

static u32 vdecl_size(u32 t) { static const u8 s[8] = {4, 8, 12, 16, 4, 4, 4, 8}; return s[t]; }

/* Read a D3D8 vertex shader declaration token stream. The game uses declaration-only shaders: the
   byte code is null, and the declaration says where each input lives in the two streams. */
static void vdecl_parse(VDecl *v, u32 p, u32 code) {
  if (code) pk_die("programmable vertex shaders are not written yet");
  if (!p) pk_die("a vertex shader has no declaration");
  memset(v, 0, sizeof *v);
  u32 off[2] = {0, 0}; int stream = 0, ntex = 0, have_pos = 0, have_nrm = 0, have_col = 0, ended = 0;
  for (int i = 0; i < 256; i++) {
    u32 tok = L32(p + 4u * (u32)i);
    if (tok == 0xffffffffu) { ended = 1; break; }
    u32 type = tok >> 29;
    if (type == 0) continue;
    if (type == 1) {
      if (tok & 0x10000000u) pk_die("vertex shader tessellation is not written yet");
      stream = (int)(tok & 0xfu);
      if (stream > 1) pk_die("vertex shader stream %d is not written yet", stream);
    } else if (type == 2) {
      if (tok & 0x10000000u) {
        off[stream] += 4u * ((tok >> 16) & 0xfu);
      } else {
        u32 reg = tok & 0x1fu, ty = (tok >> 16) & 0xfu, sz = ty < 8 ? vdecl_size(ty) : 0;
        if (!sz) pk_die("vertex shader register type %u is not written yet", ty);
        switch (reg) {
          case 0: if (ty != 2 && ty != 3) pk_die("vertex position type %u is not written yet", ty); v->pos_stream = (u8)stream; v->pos_off = (u8)off[stream]; have_pos = 1; break;
          case 3: if (ty != 2) pk_die("vertex normal type %u is not written yet", ty); v->nrm_stream = (u8)stream; v->nrm_off = (u8)off[stream]; have_nrm = 1; break;
          case 5: if (ty != 4) pk_die("vertex diffuse type %u is not written yet", ty); v->col_stream = (u8)stream; v->col_off = (u8)off[stream]; have_col = 1; break;
          case 4: case 6: break;                    /* point size and specular are not used */
          case 7: case 8: case 9:
            if (ty != 1) pk_die("texture coordinate type %u is not written yet", ty);
            { int k = (int)reg - 7; v->tex_stream[k] = (u8)stream; v->tex_off[k] = (u8)off[stream]; if (k + 1 > ntex) ntex = k + 1; }
            break;
          case 10: case 11: case 12: case 13: case 14: break;   /* more texture coordinates: no texture stage may use them (check_texture_stage_state) */
          default: pk_die("vertex shader register %u is not written yet", reg);
        }
        off[stream] += sz;
      }
    } else if (type == 4) {
      /* constant memory declaration; this renderer does not execute vertex shader code */
    } else {
      pk_die("vertex shader declaration token %08x is not written yet", tok);
    }
  }
  if (!ended) pk_die("vertex shader declaration has no end");
  if (!have_pos) pk_die("vertex shader declaration has no position");
  if (off[0] > 255 || off[1] > 255) pk_die("vertex shader declaration is too large");
  v->fmt = 0x002u | (have_nrm ? 0x010u : 0u) | (have_col ? 0x040u : 0u) | ((u32)ntex << 8);
  v->uses1 = (u8)((v->pos_stream == 1) || (have_nrm && v->nrm_stream == 1) || (have_col && v->col_stream == 1) ||
                  (ntex > 0 && v->tex_stream[0] == 1) || (ntex > 1 && v->tex_stream[1] == 1) || (ntex > 2 && v->tex_stream[2] == 1));
  v->max0 = (u8)off[0]; v->max1 = (u8)off[1];
}

static u32 device_call(C *c, int k) {
  if (k < 3) return com_basic(c, &device_kind, k);
  u32 obj = A(0); Device *d = get_device(obj);
  switch (k) {
    case 6: { u32 out = A(1); if (out) S32(out, d->d3d); if (d->d3d) com_ref(d->d3d); return 0; }
    case 7: { u32 p = A(1); if (p) fill_caps(p); return 0; }      /* GetDeviceCaps */
    case 8: { u32 p = A(1); if (p) fill_mode(p); return 0; }      /* GetDisplayMode */
    case 9: { u32 p = A(1); if (p) for (int i = 0; i < 13; i++) S32(p + 4u * (u32)i, d->pp[i]); return 0; }
    case 15: gfx_present(); if (pk_game.picture) pk_game.picture(c); return 0;      /* Present */
    case 16: { u32 out = A(3); if (!d->backbuffer) return 0x8876017cu; if (out) { S32(out, d->backbuffer); com_ref(d->backbuffer); } return 0; }
    case 20: {                                                    /* CreateTexture */
      u32 w = A(1), h = A(2), levels = A(3), usage = A(4), format = A(5), pool = A(6), out = A(7);
      u32 t = texture_new(d, w, h, levels, usage, format, pool); if (!t) return 0x8876017cu;
      if (out) S32(out, t); return 0;
    }
    case 23: {                                                    /* CreateVertexBuffer */
      u32 size = A(1), usage = A(2), fvf = A(3), out = A(5);
      Buffer *b = buffer_new(obj, size, usage, fvf, 0, A(4)); if (!b) return 0x8876017cu;
      if (out) S32(out, (u32)((u8 *)b - M)); return 0;
    }
    case 24: {                                                    /* CreateIndexBuffer */
      u32 size = A(1), usage = A(2), format = A(3), out = A(5);
      if (format != 101) pk_die("index buffer format %u is not written yet (only 16-bit indices)", format);
      Buffer *b = buffer_new(obj, size, usage, 0, format, A(4)); if (!b) return 0x8876017cu;
      if (out) S32(out, (u32)((u8 *)b - M)); return 0;
    }
    case 25: { u32 out = A(6); u32 s = surface_new(obj, 0, A(1), A(2), A(3), 1, 0); if (!s) return 0x8876017cu; if (out) S32(out, s); return 0; }
    case 26: { u32 out = A(5); u32 s = surface_new(obj, 0, A(1), A(2), A(3), 0, 0); if (!s) return 0x8876017cu; if (out) S32(out, s); return 0; }
    case 27: {                                                    /* CreateImageSurface */
      u32 out = A(4); u32 s = surface_new(obj, 0, A(1), A(2), A(3), 0, 2); if (!s) return 0x8876017cu;
      if (out) S32(out, s); return 0;
    }
    case 28: {                                                    /* CopyRects */
      u32 src = A(1), rects = A(2), nrect = A(3), dst = A(4), points = A(5);
      if (!src || !dst) return 0x8876086au;
      Surface *s = get_surface(src), *t = get_surface(dst);
      if (s->format != 21 || t->format != 21) pk_die("copying format %u to %u is not written yet", s->format, t->format);
      if (src == d->backbuffer) gfx_read_backbuffer((u8 *)(M + s->data), s->pitch, s->width, s->height);
      u32 count = nrect;
      if (!count) { count = 1; }
      for (u32 i = 0; i < count; i++) {
        u32 x1 = 0, y1 = 0, x2 = s->width, y2 = s->height, dx = 0, dy = 0;
        if (nrect && rects) { x1 = L32(rects + 16u * i); y1 = L32(rects + 16u * i + 4); x2 = L32(rects + 16u * i + 8); y2 = L32(rects + 16u * i + 12); }
        if (nrect && points) { dx = L32(points + 8u * i); dy = L32(points + 8u * i + 4); }
        if (x2 > s->width) x2 = s->width; if (y2 > s->height) y2 = s->height;
        if (x1 >= x2 || y1 >= y2) continue;
        u32 w = x2 - x1, h = y2 - y1;
        if (dx >= t->width || dy >= t->height) continue;
        if (w > t->width - dx) w = t->width - dx; if (h > t->height - dy) h = t->height - dy;
        for (u32 y = 0; y < h; y++)
          memcpy(M + t->data + (dy + y) * t->pitch + dx * 4u, M + s->data + (y1 + y) * s->pitch + x1 * 4u, w * 4u);
        if (dst == d->backbuffer) gfx_write_backbuffer((const u8 *)(M + t->data), t->pitch, dx, dy, w, h, t->width, t->height);
      }
      if (t->owner) gfx_texture_changed(t->owner, t->level);
      return 0;
    }
    case 30: { u32 dest = A(1); if (!dest || d->pp[8]) return 0x88760096u; Surface *t = get_surface(dest); if (t->format != 21 || t->width != d->pp[0] || t->height != d->pp[1]) return 0x88760096u; gfx_read_backbuffer((u8 *)(M + t->data), t->pitch, t->width, t->height); return 0; }
    case 31: { u32 s = A(1); if (s) com_ref(s); com_release(&surface_kind, d->render_target); d->render_target = s; return 0; }
    case 32: { u32 out = A(1); if (out && d->render_target) { S32(out, d->render_target); com_ref(d->render_target); } return 0; }
    case 33: { u32 out = A(1); if (out && d->depth_surface) { S32(out, d->depth_surface); com_ref(d->depth_surface); } return 0; }
    case 34: case 35: return 0;                                   /* BeginScene, EndScene */
    case 36: { u32 count = A(1), rects = A(2); float z; u32 zz = A(5); memcpy(&z, &zz, 4);
      if (!count || !rects) { gfx_clear(d->viewport, A(3), A(4), z, A(6)); return 0; }
      if (count > 4096) pk_die("a clear of %u rectangles is not written yet", count);
      for (u32 i = 0; i < count; i++) {
        u32 r = rects + 16u * i; i32 x0 = (i32)L32(r), y0 = (i32)L32(r + 4), x1 = (i32)L32(r + 8), y1 = (i32)L32(r + 12);
        if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > (i32)d->pp[0]) x1 = (i32)d->pp[0]; if (y1 > (i32)d->pp[1]) y1 = (i32)d->pp[1];
        if (x1 > x0 && y1 > y0) gfx_clear_rect((u32)x0, (u32)y0, (u32)x1, (u32)y1, A(3), A(4), z, A(6));
      }
      return 0; }
    case 37: {                                                    /* SetTransform */
      u32 state = A(1), p = A(2);
      if (state != 2 && state != 3 && state != 16 && state != 17 && state != 256) pk_die("transform matrix %u is not written yet", state);
      if (p) for (int i = 0; i < 16; i++) d->transforms[state][i] = L32(p + 4u * (u32)i);
      if (state == 256 || state == 2 || state == 3) d->matrix_dirty = 1;
      return 0;
    }
    case 38: { u32 state = A(1), p = A(2); if (state < 264 && p) for (int i = 0; i < 16; i++) S32(p + 4u * (u32)i, d->transforms[state][i]); return 0; }
    case 40: { u32 p = A(1); if (p) for (int i = 0; i < 6; i++) d->viewport[i] = L32(p + 4u * (u32)i); return 0; }
    case 41: { u32 p = A(1); if (p) for (int i = 0; i < 6; i++) S32(p + 4u * (u32)i, d->viewport[i]); return 0; }
    case 42: { u32 p = A(1); if (p) for (int i = 0; i < 17; i++) d->material[i] = L32(p + 4u * (u32)i); return 0; }
    case 43: { u32 p = A(1); if (p) for (int i = 0; i < 17; i++) S32(p + 4u * (u32)i, d->material[i]); return 0; }
    case 44: { u32 i = A(1), p = A(2); if (i > 7) pk_die("light %u is not written yet", i);
      if (p) { if (L32(p) != 1 && L32(p) != 3) pk_die("light type %u is not written yet (1 point, 3 directional)", L32(p)); for (int j = 0; j < 26; j++) d->light[i][j] = L32(p + 4u * (u32)j); } return 0; }
    case 45: { u32 i = A(1), p = A(2); if (i < 8 && p) for (int j = 0; j < 26; j++) S32(p + 4u * (u32)j, d->light[i][j]); return 0; }
    case 46: { u32 i = A(1); if (i > 7) pk_die("light %u is not written yet", i); d->light_on[i] = A(2) != 0; return 0; }
    case 47: { u32 i = A(1), p = A(2); if (i < 8 && p) S32(p, d->light_on[i]); return 0; }
    case 50: { u32 s = A(1), v = A(2); check_render_state(s, v); d->render[s] = v; return 0; }
    case 51: { u32 s = A(1), p = A(2); if (s < 256 && p) S32(p, d->render[s]); return 0; }
    case 60: { u32 st = A(1), out = A(2); if (st < 8 && out) { S32(out, d->textures[st]); if (d->textures[st]) com_ref(d->textures[st]); } return 0; }
    case 61: { u32 st = A(1), tex = A(2); if (st < 8) { com_bind(tex); com_unbind(&texture_kind, d->textures[st]); d->textures[st] = tex; } return 0; }
    case 62: { u32 st = A(1), tp = A(2), out = A(3); if (st < 8 && tp < 32 && out) S32(out, d->texstage[st][tp]); return 0; }
    case 63: { u32 st = A(1), tp = A(2), v = A(3); if (st >= 8) return 0; check_texture_stage_state(tp, v); d->texstage[st][tp] = v; return 0; }
    case 66: { u32 n = A(1), p = A(2); if (n > 15 || !p) pk_die("palette %u is not written yet", n); memcpy(d->palette[n], M + p, 1024); d->palette_version[n]++; return 0; }   /* SetPaletteEntries */
    case 68: { u32 n = A(1); if (n > 15) pk_die("palette %u is not written yet", n); d->palette_now = n; return 0; }   /* SetCurrentTexturePalette */
    case 70: gfx_draw(d, A(1), A(2), A(3), 0); return 0;          /* DrawPrimitive */
    case 71: gfx_draw(d, A(1), A(4), A(5), 1); return 0;            /* DrawIndexedPrimitive */
    case 75: {                                                    /* CreateVertexShader */
      if (d->next_vshader >= MAX_VDECL) pk_die("too many vertex shader declarations");
      vdecl_parse(&d->vdecl[d->next_vshader], A(1), A(2));
      u32 out = A(3), handle = 0xf0000001u + d->next_vshader++; if (out) S32(out, handle); return 0;
    }
    case 76: { u32 v = A(1); if (!(fvf_known(v) || (v >= 0xf0000001u && v < 0xf0000001u + (u32)d->next_vshader))) pk_die("vertex shader %08x is not written yet", v); d->vshader = v; return 0; }
    case 77: { u32 out = A(1); if (out) S32(out, d->vshader); return 0; }
    case 78: return 0;                                            /* DeleteVertexShader */
    case 83: { u32 st = A(1), buf = A(2); if (st > 1) pk_die("vertex stream %u is not written yet", st); com_bind(buf); com_unbind(&buffer_kind, d->streams[st][0]); d->streams[st][0] = buf; d->streams[st][1] = A(3); return 0; }
    case 84: { u32 st = A(1), o = A(2), sp = A(3); if (st < 16) { if (o) S32(o, d->streams[st][0]); if (sp) S32(sp, d->streams[st][1]); } return 0; }
    case 85: { u32 buf = A(1); com_bind(buf); com_unbind(&buffer_kind, d->indices); d->indices = buf; d->base_vertex = A(2); return 0; }
    case 86: { u32 o = A(1), b = A(2); if (o) S32(o, d->indices); if (b) S32(b, d->base_vertex); return 0; }
    default: pk_die("Direct3D method %s is not written yet", device_methods[k].name); return 0;
  }
}

void pk_dump_texture(u32 obj) {
  if (!obj) return;
  const char *dir = getenv("PK_TEXDUMP"); if (!dir || !*dir) return;
  Texture *t = get_texture(obj); if (!t || !t->levels) return;
  Surface *s = get_surface(t->surfaces[0]); if (!s) return;
  char path[4096]; snprintf(path, sizeof path, "%s/%08x.raw", dir, obj);
  FILE *e = fopen(path, "rb"); if (e) { fclose(e); return; }
  FILE *f = fopen(path, "wb"); if (!f) return;
  u32 h[4] = { s->width, s->height, s->pitch, s->format };
  fwrite(h, sizeof h, 1, f);
  fwrite(M + s->data, 1, (size_t)s->height * s->pitch, f);
  fclose(f);
}
static u32 texture_call(C *c, int k) {
  if (k < 3) return com_basic(c, &texture_kind, k);
  u32 obj = A(0); Texture *t = get_texture(obj);
  switch (k) {
    case 3: { u32 out = A(1); if (out) S32(out, t->device); if (t->device) com_ref(t->device); return 0; }
    case 10: return 3;                                            /* GetType */
    case 13: return t->levels;                                    /* GetLevelCount */
    case 14: { u32 level = A(1), out = A(2); if (level < t->levels && out) fill_desc(get_surface(t->surfaces[level]), out); return 0; }
    case 15: { u32 level = A(1), out = A(2); if (level < t->levels && out) { S32(out, t->surfaces[level]); com_ref(t->surfaces[level]); } return 0; }
    case 16: { u32 level = A(1), lr = A(2), rect = A(3), flags = A(4); if (level >= t->levels || !lr) return 0; Surface *s = get_surface(t->surfaces[level]);
      u32 off = 0; if (rect) off = L32(rect + 4) * s->pitch + L32(rect) * format_bytes(s->format);
      S32(lr, s->pitch); S32(lr + 4, s->data + off); (void)flags; return 0; }
    case 17: { u32 level = A(1); if (level < t->levels) { if (level == 0) pk_dump_texture(obj); gfx_texture_changed(obj, level); } return 0; } /* UnlockRect */
    default: pk_die("Direct3D method %s is not written yet", texture_methods[k].name); return 0;
  }
}

static u32 surface_call(C *c, int k) {
  if (k < 3) return com_basic(c, &surface_kind, k);
  u32 obj = A(0); Surface *s = get_surface(obj);
  switch (k) {
    case 3: { u32 out = A(1); if (out) S32(out, s->device); if (s->device) com_ref(s->device); return 0; }
    case 7: { u32 out = A(2); if (!s->owner) return 0x80004002u; if (out) { S32(out, s->owner); com_ref(s->owner); } return 0; }
    case 8: { u32 out = A(1); if (out) fill_desc(s, out); return 0; }
    case 9: { u32 lr = A(1), rect = A(2), flags = A(3); if (!lr) return 0;
      if (s->device) { Device *d = get_device(s->device); if (d->backbuffer == obj) gfx_read_backbuffer((u8 *)(M + s->data), s->pitch, s->width, s->height); }
      u32 off = 0; if (rect) off = L32(rect + 4) * s->pitch + L32(rect) * format_bytes(s->format);
      S32(lr, s->pitch); S32(lr + 4, s->data + off); s->locked = 1; s->lockflags = flags; return 0; }
    case 10: { int writable = s->locked && !(s->lockflags & 0x10);
      if (writable) {
        if (s->device) { Device *d = get_device(s->device); if (d->backbuffer == obj) gfx_write_backbuffer((const u8 *)(M + s->data), s->pitch, 0, 0, s->width, s->height, s->width, s->height); }
        if (s->owner) gfx_texture_changed(s->owner, s->level);
        unlocked[0] = s->width; unlocked[1] = s->height; unlocked[2] = s->format; if (s->format != 21) pk_die("locking a surface of format %u is not written yet", s->format);
        unlocked[3] = checksum((const unsigned char *)(M + s->data), s->pitch, s->width, s->height); unlock_valid = 1;
      }
      s->locked = 0; return 0; }
    default: pk_die("Direct3D method %s is not written yet", surface_methods[k].name); return 0;
  }
}

/* PK_VERTS=<file>,<first picture>,<last picture>: everything the game writes into buffers. To look for drawing faults. */
static void log_vertices(C *c, Buffer *b) {
  static int on = -1; static u32 first, last; static FILE *f;
  if (on < 0) { char name[1000]; const char *e = getenv("PK_VERTS"); on = e && sscanf(e, "%999[^,],%u,%u", name, &first, &last) == 3 && (f = fopen(name, "wb")); }
  u32 h[4] = {pk_clock_pictures() + 1, L32(c->r[4]), b->lock_offset, b->lock_size};
  if (on && h[0] >= first && h[0] <= last) { fwrite(h, 4, 4, f); fwrite(M + b->data + h[2], 1, h[3], f); fflush(f); }
}
static u32 buffer_call(C *c, int k) {
  if (k < 3) return com_basic(c, &buffer_kind, k);
  u32 obj = A(0); Buffer *b = get_buffer(obj);
  switch (k) {
    case 3: { u32 out = A(1); if (out) S32(out, b->device); if (b->device) com_ref(b->device); return 0; }
    case 10: return b->format ? 7 : 6;                            /* GetType: index or vertex buffer */
    case 11: { u32 off = A(1), size = A(2), out = A(3), flags = A(4);
      flags &= ~0x800u;                                           /* NOSYSLOCK: no meaning here */
      if (flags != 0 && flags != 0x10 && flags != 0x1000 && flags != 0x2000) pk_die("buffer lock flags %x are not written yet", flags);
      if (off > b->size) return 0x8876086cu; if (!size) size = b->size - off; if (size > b->size - off) return 0x8876086cu;
      if (out) S32(out, b->data + off); b->locked = 1; b->lock_offset = off; b->lock_size = size; b->lock_flags = flags; return 0; }
    case 12: if (b->locked) { if (b->lock_flags != 0x10) { gfx_buffer_changed(obj); log_vertices(c, b); } b->locked = 0; } return 0;   /* 0x10: only read */  /* Unlock */
    case 13: { u32 p = A(1); if (!p) return 0x8876086cu;          /* GetDesc */
      S32(p, b->format ? b->format : 100); S32(p + 4, b->format ? 7 : 6); S32(p + 8, b->usage); S32(p + 12, b->pool); S32(p + 16, b->size);
      if (!b->format) S32(p + 20, b->fvf);
      return 0; }
    default: pk_die("Direct3D method %s is not written yet", buffer_methods[k].name); return 0;
  }
}


/* The desktop, for the rest of the kit: Direct3D's picture has the window for itself, so nothing else can be drawn on the screen. */
void pk_display_mode(int *w, int *h, int *bits) { *w = pk_game.screen_w; *h = pk_game.screen_h; *bits = 32; }
void pk_screen_picture(PkPicture *p) {
  static u32 *black; if (!black) black = calloc((size_t)pk_game.screen_w * (size_t)pk_game.screen_h, 4); if (!black) pk_die("out of memory");
  *p = (PkPicture){(const u8 *)black, pk_game.screen_w, pk_game.screen_h, pk_game.screen_w * 4, 32, 0xff0000, 0xff00, 0xff, 0};
}
void pk_screen_changed(C *c) { (void)c; }
