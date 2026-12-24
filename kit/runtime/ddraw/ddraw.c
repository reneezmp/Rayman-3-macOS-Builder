/* DirectDraw 1 to 7. Surfaces are blocks of guest memory; the primary surface is what pk_show gets. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "com.h"
#include "gfx.h"
#include "game.h"

/* gdi32.c */
u32 pk_surface_dc(const PkPicture *p);
void pk_dc_free(u32 hdc);
int pk_client_rect(C *c, u32 hwnd, int r[4]);
/* for gdi32.c and user32.c */
void pk_display_mode(int *w, int *h, int *bits);
void pk_screen_picture(PkPicture *p);
void pk_screen_changed(C *c);

#define DD_OK 0u
#define E_NOINTERFACE 0x80004002u
#define DDERR_UNSUPPORTED 0x80004001u
#define DDERR_INVALIDPARAMS 0x80070057u
#define DDERR_OUTOFMEMORY 0x8007000eu
#define DDERR_ALREADYINITIALIZED 0x88760005u
#define DDERR_CANNOTATTACHSURFACE 0x8876000au
#define DDERR_CANNOTDETACHSURFACE 0x88760014u
#define DDERR_INVALIDCAPS 0x88760064u
#define DDERR_INVALIDMODE 0x88760078u
#define DDERR_INVALIDOBJECT 0x88760082u
#define DDERR_INVALIDPIXELFORMAT 0x88760091u
#define DDERR_INVALIDRECT 0x88760096u
#define DDERR_NOCLIPLIST 0x887600cdu
#define DDERR_NOCOOPERATIVELEVELSET 0x887600d4u
#define DDERR_NOCOLORKEY 0x887600d7u
#define DDERR_NOEXCLUSIVEMODE 0x887600e1u
#define DDERR_NOTFOUND 0x887600ffu
#define DDERR_SURFACELOST 0x887601c2u
#define DDERR_PRIMARYSURFACEALREADYEXISTS 0x88760234u
#define DDERR_NOCLIPPERATTACHED 0x88760238u
#define DDERR_NOPALETTEATTACHED 0x8876023cu
#define DDERR_BLTFASTCANTCLIP 0x8876023eu
#define DDERR_NOTLOCKED 0x88760248u
#define DDERR_NODC 0x8876024au
#define DDERR_NOTFLIPPABLE 0x8876024eu
#define DDERR_DCALREADYCREATED 0x8876026cu

#define CAPS_BACKBUFFER 0x4u
#define CAPS_COMPLEX 0x8u
#define CAPS_FLIP 0x10u
#define CAPS_FRONTBUFFER 0x20u
#define CAPS_OFFSCREEN 0x40u
#define CAPS_OVERLAY 0x80u
#define CAPS_PRIMARY 0x200u
#define CAPS_SYSTEM 0x800u
#define CAPS_VIDEO 0x4000u
#define CAPS_VISIBLE 0x8000u
#define CAPS_ZBUFFER 0x20000u
#define CAPS_LOCALVID 0x10000000u

#define DESKTOP_BITS 16                 /* 5-6-5 */
#define VIDMEM (64u << 20)

/* ---- objects ---- */
enum { O_DD = 1, O_SURF, O_PAL, O_CLIP, O_GAMMA };
enum { V1, V2, V3, V4, V7 };
typedef struct { int left, top, right, bottom; } Rect;
typedef struct Obj {
  int type, id;
  u32 iface[5];                          /* one guest block for each interface version: vtable, refs, id, version */
  /* DirectDraw */
  u32 hwnd, level;
  /* surface */
  u32 pixels; int w, h, pitch, bits; u32 rm, gm, bm, am, caps, caps2;
  u32 key[4][2]; int keys;               /* dest overlay, dest blt, source overlay, source blt */
  struct Obj *clipper, *palette, *next, *root;   /* next: attached surface; root: front of an implicit chain */
  int implicit, locks, readonly, lost, own, dd;
  u32 hdc;
  /* clipper */
  Rect *clip; int nclip;                 /* and hwnd */
  /* palette */
  u32 pcaps; int count; u8 entry[256][4];
  /* gamma */
  struct Obj *owner;
} Obj;
#define MAX_OBJ 8192
static Obj *objs[MAX_OBJ];
static Obj *primary;
static int mode_w, mode_h, mode_bits;    /* 0: the desktop */
static u32 coop_hwnd; static int fullscreen;
static u32 desk_pixels; static int desk_w, desk_h, desk_bits;
static u32 vid_used;

void pk_display_mode(int *w, int *h, int *bits) {
  *w = mode_w ? mode_w : pk_game.screen_w; *h = mode_h ? mode_h : pk_game.screen_h; *bits = mode_bits ? mode_bits : DESKTOP_BITS;
}

#define M_(n, a) {#n, a}
#define DD_METHODS(setmode) \
  M_(QueryInterface,3), M_(AddRef,1), M_(Release,1), M_(Compact,1), M_(CreateClipper,4), M_(CreatePalette,5), M_(CreateSurface,4), \
  M_(DuplicateSurface,3), M_(EnumDisplayModes,5), M_(EnumSurfaces,5), M_(FlipToGDISurface,1), M_(GetCaps,3), M_(GetDisplayMode,2), \
  M_(GetFourCCCodes,3), M_(GetGDISurface,2), M_(GetMonitorFrequency,2), M_(GetScanLine,2), M_(GetVerticalBlankStatus,2), M_(Initialize,2), \
  M_(RestoreDisplayMode,1), M_(SetCooperativeLevel,3), M_(SetDisplayMode,setmode), M_(WaitForVerticalBlank,3), M_(GetAvailableVidMem,4), \
  M_(GetSurfaceFromDC,3), M_(RestoreAllSurfaces,1), M_(TestCooperativeLevel,1), M_(GetDeviceIdentifier,3), M_(StartModeTest,4), M_(EvaluateMode,3)
static const ComMethod dd1_methods[] = { DD_METHODS(4) };
static const ComMethod dd_methods[] = { DD_METHODS(6) };
static const ComMethod surf_methods[] = {
  M_(QueryInterface,3), M_(AddRef,1), M_(Release,1), M_(AddAttachedSurface,2), M_(AddOverlayDirtyRect,2), M_(Blt,6), M_(BltBatch,4),
  M_(BltFast,6), M_(DeleteAttachedSurface,3), M_(EnumAttachedSurfaces,3), M_(EnumOverlayZOrders,4), M_(Flip,3), M_(GetAttachedSurface,3),
  M_(GetBltStatus,2), M_(GetCaps,2), M_(GetClipper,2), M_(GetColorKey,3), M_(GetDC,2), M_(GetFlipStatus,2), M_(GetOverlayPosition,3),
  M_(GetPalette,2), M_(GetPixelFormat,2), M_(GetSurfaceDesc,2), M_(Initialize,3), M_(IsLost,1), M_(Lock,5), M_(ReleaseDC,2), M_(Restore,1),
  M_(SetClipper,2), M_(SetColorKey,3), M_(SetOverlayPosition,3), M_(SetPalette,2), M_(Unlock,2), M_(UpdateOverlay,6),
  M_(UpdateOverlayDisplay,2), M_(UpdateOverlayZOrder,3),
  M_(GetDDInterface,2), M_(PageLock,2), M_(PageUnlock,2),
  M_(SetSurfaceDesc,3),
  M_(SetPrivateData,5), M_(GetPrivateData,4), M_(FreePrivateData,2), M_(GetUniquenessValue,2), M_(ChangeUniquenessValue,1),
  M_(SetPriority,2), M_(GetPriority,2), M_(SetLOD,2), M_(GetLOD,2) };
static const ComMethod pal_methods[] = {
  M_(QueryInterface,3), M_(AddRef,1), M_(Release,1), M_(GetCaps,2), M_(GetEntries,5), M_(Initialize,4), M_(SetEntries,5) };
static const ComMethod clip_methods[] = {
  M_(QueryInterface,3), M_(AddRef,1), M_(Release,1), M_(GetClipList,4), M_(GetHWnd,2), M_(Initialize,3), M_(IsClipListChanged,2),
  M_(SetClipList,3), M_(SetHWnd,3) };
static const ComMethod gamma_methods[] = {
  M_(QueryInterface,3), M_(AddRef,1), M_(Release,1), M_(GetGammaRamp,3), M_(SetGammaRamp,3) };

static u32 dd_call(C *c, int m), surf_call(C *c, int m), pal_call(C *c, int m), clip_call(C *c, int m), gamma_call(C *c, int m);
static ComKind dd_kinds[5] = {
  {"IDirectDraw", dd1_methods, 23, dd_call, 0, 0}, {"IDirectDraw2", dd_methods, 24, dd_call, 0, 0}, {0},
  {"IDirectDraw4", dd_methods, 28, dd_call, 0, 0}, {"IDirectDraw7", dd_methods, 30, dd_call, 0, 0} };
static ComKind surf_kinds[5] = {
  {"IDirectDrawSurface", surf_methods, 36, surf_call, 0, 0}, {"IDirectDrawSurface2", surf_methods, 39, surf_call, 0, 0},
  {"IDirectDrawSurface3", surf_methods, 40, surf_call, 0, 0}, {"IDirectDrawSurface4", surf_methods, 45, surf_call, 0, 0},
  {"IDirectDrawSurface7", surf_methods, 49, surf_call, 0, 0} };
static ComKind pal_kind = {"IDirectDrawPalette", pal_methods, 7, pal_call, 0, 0};
static ComKind clip_kind = {"IDirectDrawClipper", clip_methods, 9, clip_call, 0, 0};
static ComKind gamma_kind = {"IDirectDrawGammaControl", gamma_methods, 5, gamma_call, 0, 0};

static ComKind *obj_kind(Obj *o, int ver) {
  switch (o->type) {
    case O_DD: return &dd_kinds[ver]; case O_SURF: return &surf_kinds[ver]; case O_PAL: return &pal_kind;
    case O_CLIP: return &clip_kind; default: return &gamma_kind;
  }
}
static Obj *obj_new(int type) {
  int i = 1; while (i < MAX_OBJ && objs[i]) i++;
  if (i == MAX_OBJ) pk_die("too many DirectDraw objects");
  Obj *o = calloc(1, sizeof *o); if (!o) pk_die("out of memory");
  o->type = type; o->id = i; return objs[i] = o;
}
/* The interface of this version, with one more reference. */
static u32 obj_give(Obj *o, int ver) {
  if (o->iface[ver]) com_ref(o->iface[ver]);
  else {
    u32 p = com_new(obj_kind(o, ver), 16); if (!p) pk_die("out of guest memory");
    S32(p + 8, (u32)o->id); S32(p + 12, (u32)ver); o->iface[ver] = p;
  }
  return o->iface[ver];
}
static Obj *obj_of(u32 p, int type) {
  if (p < 0x10000u) return 0;
  u32 i = L32(p + 8), v = L32(p + 12);
  if (i >= MAX_OBJ || v > V7 || !objs[i] || objs[i]->type != type || objs[i]->iface[v] != p) return 0;
  return objs[i];
}
static u32 obj_refs(Obj *o) { u32 n = 0; for (int v = 0; v < 5; v++) if (o->iface[v]) n += L32(o->iface[v] + 4); return n; }
static void obj_drop(Obj *o);
static void obj_unref(Obj *o) {          /* give back one reference that the library itself held */
  if (!o) return;
  for (int v = 0; v < 5; v++) if (o->iface[v] && L32(o->iface[v] + 4)) { S32(o->iface[v] + 4, L32(o->iface[v] + 4) - 1); break; }
  if (!obj_refs(o) && !o->implicit) obj_drop(o);
}
static void pixels_free(Obj *s) {
  if (s->own && s->pixels) { pk_guest_free(s->pixels); if (s->caps & CAPS_VIDEO) vid_used -= (u32)(s->pitch * s->h); }
  s->pixels = 0;
}
static void show_mode_restore(void) {
  if (!mode_w) return;
  mode_w = mode_h = mode_bits = 0; if (primary) primary->lost = 1;
  pk_show_mode(0, 0, 0);
}
static void obj_drop(Obj *o) {
  if (o->type == O_SURF) {
    if (o->hdc) pk_dc_free(o->hdc);
    if (o == primary) primary = 0;
    if (o->next && o->next->implicit) {        /* the back buffers die with the front */
      for (Obj *n = o->next, *nx; n && n != o; n = nx) { nx = n->next; n->next = 0; obj_drop(n); }
    } else obj_unref(o->next);
    obj_unref(o->clipper); obj_unref(o->palette); pixels_free(o);
  } else if (o->type == O_CLIP) free(o->clip);
  else if (o->type == O_DD) { show_mode_restore(); fullscreen = 0; coop_hwnd = 0; }
  else if (o->type == O_GAMMA) obj_unref(o->owner);
  for (int v = 0; v < 5; v++) if (o->iface[v]) { S32(o->iface[v] + 8, 0); pk_guest_free(o->iface[v]); }
  objs[o->id] = 0; free(o);
}
static u32 obj_release(Obj *o, u32 p) {
  u32 n = L32(p + 4); if (!n) return 0;
  S32(p + 4, --n);
  if (!obj_refs(o) && !o->implicit) obj_drop(o);
  return n;
}

/* ---- interface numbers ---- */
static const u32 iid_unknown[4] = {0x00000000u, 0x00000000u, 0x000000c0u, 0x46000000u};
static const u32 iid_dd[5][4] = {
  {0x6c14db80u, 0x11cea733u, 0x200021a5u, 0x60e50bafu}, {0xb3a6f3e0u, 0x11cf2b43u, 0xaa00dea2u, 0x5633b900u}, {1, 1, 1, 1},
  {0x9c59509au, 0x11d139bdu, 0xc0004a8cu, 0xc530d94fu}, {0x15e65ec0u, 0x11d23b9cu, 0x60002fb9u, 0x5bea9797u} };
static const u32 iid_surf[5][4] = {
  {0x6c14db81u, 0x11cea733u, 0x200021a5u, 0x60e50bafu}, {0x57805885u, 0x11cf6eecu, 0x23a84194u, 0x270ec103u},
  {0xda044e00u, 0x11d069b2u, 0xaa00d5a1u, 0xbbdfb800u}, {0x0b2b8630u, 0x11d0ad35u, 0x6000a68eu, 0x5bea9797u},
  {0x06675a80u, 0x11d23b9bu, 0x60002fb9u, 0x5bea9797u} };
static const u32 iid_pal[4] = {0x6c14db84u, 0x11cea733u, 0x200021a5u, 0x60e50bafu};
static const u32 iid_clip[4] = {0x6c14db85u, 0x11cea733u, 0x200021a5u, 0x60e50bafu};
static const u32 iid_gamma[4] = {0x69c11c3eu, 0x11d1b46bu, 0xc0007aadu, 0x4e9bc24fu};
static int iid_is(u32 p, const u32 *g) { return L32(p) == g[0] && L32(p + 4) == g[1] && L32(p + 8) == g[2] && L32(p + 12) == g[3]; }
static u32 obj_query(Obj *o, u32 self, u32 iid, u32 out) {
  if (!iid || !out) return DDERR_INVALIDPARAMS;
  S32(out, 0);
  if (iid_is(iid, iid_unknown)) { com_ref(self); S32(out, self); return DD_OK; }
  if (o->type == O_DD || o->type == O_SURF) for (int v = 0; v < 5; v++)
    if (iid_is(iid, o->type == O_DD ? iid_dd[v] : iid_surf[v])) { S32(out, obj_give(o, v)); return DD_OK; }
  if ((o->type == O_PAL && iid_is(iid, iid_pal)) || (o->type == O_CLIP && iid_is(iid, iid_clip)) || (o->type == O_GAMMA && iid_is(iid, iid_gamma))) {
    com_ref(self); S32(out, self); return DD_OK;
  }
  if (o->type == O_SURF && iid_is(iid, iid_gamma)) {
    Obj *g = obj_new(O_GAMMA); g->owner = o; com_ref(self); S32(out, obj_give(g, V1)); return DD_OK;
  }
  return E_NOINTERFACE;
}

/* ---- pacing and the screen ---- */
#define VBL_NS (1000000000ull / 60)
static u64 now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000ull + (u64)t.tv_nsec; }
static void wait_until_vblank(u64 n) {
  if (pk_clock_fixed()) return;
  u64 target = n * VBL_NS, t = now_ns();
  if (t >= target) return;
  struct timespec d = {0, (long)(target - t)};
  void *self = pk_rest_begin(); nanosleep(&d, 0); pk_rest_end(self);
}
static int in_vblank(void) {
  static int fake;
  if (pk_clock_fixed()) return (++fake & 7) == 0;
  return now_ns() % VBL_NS > VBL_NS * 14 / 15;
}
static void picture_of(Obj *s, PkPicture *p) {
  static u32 pal[256];
  p->pixels = M + s->pixels; p->w = s->w; p->h = s->h; p->pitch = s->pitch; p->bits = s->bits;
  p->red = s->rm; p->green = s->gm; p->blue = s->bm; p->palette = 0;
  if (s->bits == 8) {
    Obj *q = s->palette ? s->palette : primary ? primary->palette : 0;
    for (int i = 0; i < 256; i++) pal[i] = q ? (u32)q->entry[i][0] << 16 | (u32)q->entry[i][1] << 8 | q->entry[i][2] : (u32)i * 0x010101u;
    p->palette = pal;
  }
}
/* The screen when there is no primary surface: plain GDI drawing still has to go somewhere. */
void pk_screen_picture(PkPicture *p) {
  if (primary && !primary->lost) { picture_of(primary, p); return; }
  int w, h, bits; pk_display_mode(&w, &h, &bits);
  if (!desk_pixels || w != desk_w || h != desk_h || bits != desk_bits) {
    if (desk_pixels) pk_guest_free(desk_pixels);
    desk_w = w; desk_h = h; desk_bits = bits;
    desk_pixels = pk_guest_alloc((u32)(w * (bits / 8) * h), 1); if (!desk_pixels) pk_die("out of guest memory for the desktop");
  }
  Obj s; memset(&s, 0, sizeof s); s.pixels = desk_pixels; s.w = w; s.h = h; s.pitch = w * (bits / 8); s.bits = bits;
  if (bits == 16) s.rm = 0xf800, s.gm = 0x7e0, s.bm = 0x1f; else if (bits == 32) s.rm = 0xff0000, s.gm = 0xff00, s.bm = 0xff;
  picture_of(&s, p);
}
/* A new picture is on the screen. In a window only its client area is shown. */
void pk_screen_changed(C *c) {
  PkPicture p; pk_screen_picture(&p);
  if (!fullscreen && !mode_w) {
    u32 hwnd = primary && primary->clipper && primary->clipper->hwnd ? primary->clipper->hwnd : coop_hwnd ? coop_hwnd : pk_main_hwnd();
    int r[4];
    if (hwnd && pk_client_rect(c, hwnd, r)) {
      if (r[0] < 0) r[0] = 0;
      if (r[1] < 0) r[1] = 0;
      if (r[2] > p.w) r[2] = p.w;
      if (r[3] > p.h) r[3] = p.h;
      if (r[2] > r[0] && r[3] > r[1]) { p.pixels += r[1] * p.pitch + r[0] * (p.bits / 8); p.w = r[2] - r[0]; p.h = r[3] - r[1]; }
    }
  }
  pk_show(&p);
  if (pk_clock_present()) exit(0);
}
static void shown(C *c, Obj *s) { if (s == primary) pk_screen_changed(c); }

/* ---- descriptions ---- */
static void put_pf(u32 p, int bits, u32 rm, u32 gm, u32 bm, u32 am) {
  S32(p, 32); S32(p + 4, 0x40u | (bits == 8 ? 0x20u : 0) | (am ? 1u : 0)); S32(p + 8, 0); S32(p + 12, (u32)bits);
  S32(p + 16, rm); S32(p + 20, gm); S32(p + 24, bm); S32(p + 28, am);
}
static void default_masks(int bits, u32 *rm, u32 *gm, u32 *bm) {
  *rm = bits == 16 ? 0xf800u : bits == 32 ? 0xff0000u : 0; *gm = bits == 16 ? 0x7e0u : bits == 32 ? 0xff00u : 0; *bm = bits == 16 ? 0x1fu : bits == 32 ? 0xffu : 0;
}
static u32 desc_size(u32 p, int ver) { return ver >= V4 && L32(p) != 108 ? 124 : 108; }
static void put_desc(u32 p, u32 size, Obj *s) {
  memset(M + p, 0, size); S32(p, size);
  u32 flags = 0x100fu;                   /* caps, height, width, pitch, pixel format */
  S32(p + 8, (u32)s->h); S32(p + 12, (u32)s->w); S32(p + 16, (u32)s->pitch);
  int backs = 0; if ((s->caps & CAPS_FLIP) && s->root == s) for (Obj *n = s->next; n && n != s; n = n->next) backs++;
  if (backs) flags |= 0x20u, S32(p + 20, (u32)backs);
  static const u32 keyflag[4] = {0x2000u, 0x4000u, 0x8000u, 0x10000u};
  for (int k = 0; k < 4; k++) if (s->keys >> k & 1) { flags |= keyflag[k]; S32(p + 40 + 8 * k, s->key[k][0]); S32(p + 44 + 8 * k, s->key[k][1]); }
  put_pf(p + 72, s->bits, s->rm, s->gm, s->bm, s->am);
  S32(p + 104, s->caps); if (size >= 124) S32(p + 108, s->caps2);
  S32(p + 4, flags);
}
static void put_mode(u32 p, u32 size, int w, int h, int bits) {
  memset(M + p, 0, size); S32(p, size);
  u32 rm, gm, bm; default_masks(bits, &rm, &gm, &bm);
  S32(p + 4, 0x4100eu); S32(p + 8, (u32)h);                      /* height, width, pitch, format, rate */ S32(p + 12, (u32)w); S32(p + 16, (u32)(w * (bits / 8))); S32(p + 24, 60);
  put_pf(p + 72, bits, rm, gm, bm, 0);
}
static const int modes[][2] = {{320, 200}, {320, 240}, {640, 400}, {640, 480}, {800, 600}, {1024, 768}, {1152, 864}, {1280, 720},
  {1280, 960}, {1280, 1024}, {1600, 1200}, {1920, 1080}};
#define NMODES ((int)(sizeof modes / sizeof modes[0]))
static int own_w, own_h;
void pk_add_mode(int w, int h) { own_w = w; own_h = h; }
static int mode_known(int w, int h) {
  if (w == own_w && h == own_h) return w > 0;
  for (int i = 0; i < NMODES; i++) if (modes[i][0] == w && modes[i][1] == h) return 1;
  return w == pk_game.screen_w && h == pk_game.screen_h;
}

/* Calls a function of the guest (stdcall); the arguments are pushed below the current stack. */
static u32 call_guest(C *c, u32 fn, int n, const u32 *args) {
  u32 sp = c->r[4], ns = sp - 4u * (u32)(n + 1);
  S32(ns, PK_TOKENS); for (int i = 0; i < n; i++) S32(ns + 4 + 4 * (u32)i, args[i]);
  c->r[4] = ns; pk_call(c, fn);
  u32 r = c->r[0]; c->r[4] = sp; return r;
}

/* ---- surfaces ---- */
static int pixels_alloc(Obj *s) {
  u64 n = (u64)s->pitch * (u64)s->h + 16; if (n > 0x10000000u) return 0;
  s->pixels = pk_guest_alloc((u32)n, 1); if (!s->pixels) return 0;
  s->own = 1; if (s->caps & CAPS_VIDEO) vid_used += (u32)(s->pitch * s->h);
  return 1;
}
static Obj *surf_new(int w, int h, int bits, u32 rm, u32 gm, u32 bm, u32 am, u32 caps) {
  Obj *s = obj_new(O_SURF); s->w = w; s->h = h; s->bits = bits; s->pitch = (w * (bits / 8) + 7) & ~7;
  s->rm = rm; s->gm = gm; s->bm = bm; s->am = am; s->caps = caps; s->root = s;
  if (!pixels_alloc(s)) { obj_drop(s); return 0; }
  return s;
}
static u32 dd_create_surface(Obj *dd, int ver, u32 desc, u32 out) {
  if (!desc || !out) return DDERR_INVALIDPARAMS;
  S32(out, 0);
  if (!dd->level) return DDERR_NOCOOPERATIVELEVELSET;
  u32 flags = L32(desc + 4), caps = flags & 1 ? L32(desc + 104) : 0, caps2 = flags & 1 && desc_size(desc, ver) == 124 ? L32(desc + 108) : 0;
  u32 backs = flags & 0x20u ? L32(desc + 20) : 0;
  if (caps & CAPS_OVERLAY) return DDERR_UNSUPPORTED;
  if (flags & 0x20000u && L32(desc + 24) > 1) pk_die("DirectDraw: mipmaps are not written yet");
  int w, h, bits; pk_display_mode(&w, &h, &bits);
  u32 rm, gm, bm, am = 0; default_masks(bits, &rm, &gm, &bm);
  if (caps & CAPS_PRIMARY) {
    if (flags & (2u | 4u | 0x1000u)) return DDERR_INVALIDPARAMS;
    if (primary) return DDERR_PRIMARYSURFACEALREADYEXISTS;
    if (backs && !fullscreen) return DDERR_NOEXCLUSIVEMODE;
    caps |= CAPS_FRONTBUFFER | CAPS_VISIBLE | CAPS_VIDEO | CAPS_LOCALVID;
  } else {
    if ((flags & 6u) != 6u) return DDERR_INVALIDPARAMS;
    w = (int)L32(desc + 12); h = (int)L32(desc + 8);
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return DDERR_INVALIDPARAMS;
    if (flags & 0x1000u) {
      u32 pf = L32(desc + 76);
      bits = (int)L32(desc + 84);
      if (pf & 4u) return DDERR_INVALIDPIXELFORMAT;
      if (pf & 0x400u) bits = bits > 16 ? 32 : 16, rm = gm = bm = 0;
      else if (pf & 0x20u) { if (bits != 8) return DDERR_INVALIDPIXELFORMAT; rm = gm = bm = 0; }
      else if (pf & 0x40u) {
        if (bits != 16 && bits != 32) return DDERR_INVALIDPIXELFORMAT;
        rm = L32(desc + 88); gm = L32(desc + 92); bm = L32(desc + 96); am = pf & 1u ? L32(desc + 100) : 0;
      } else return DDERR_INVALIDPIXELFORMAT;
    } else if (caps & CAPS_ZBUFFER) bits = 16, rm = gm = bm = 0;
    if (!(caps & (CAPS_SYSTEM | CAPS_VIDEO))) caps |= CAPS_VIDEO | CAPS_LOCALVID;
    if (!(caps & (CAPS_ZBUFFER | 0x1000u | CAPS_FLIP))) caps |= CAPS_OFFSCREEN;
  }
  if (backs && (!(caps & CAPS_FLIP) || !(caps & CAPS_COMPLEX))) return DDERR_INVALIDCAPS;
  if (backs > 8) return DDERR_INVALIDPARAMS;
  Obj *s = surf_new(w, h, bits, rm, gm, bm, am, caps); if (!s) return DDERR_OUTOFMEMORY;
  s->caps2 = caps2; s->dd = dd->id;
  if (!(caps & CAPS_PRIMARY) && (flags & 0x800u)) {      /* the program's own memory */
    pixels_free(s); s->own = 0; s->pixels = L32(desc + 36); if (flags & 8u) s->pitch = (int)L32(desc + 16);
  }
  static const u32 keyflag[4] = {0x2000u, 0x4000u, 0x8000u, 0x10000u};
  for (int k = 0; k < 4; k++) if (flags & keyflag[k]) { s->keys |= 1 << k; s->key[k][0] = L32(desc + 40 + 8 * k); s->key[k][1] = L32(desc + 44 + 8 * k); }
  Obj *last = s;
  for (u32 i = 0; i < backs; i++) {
    u32 bc = (caps & ~(CAPS_PRIMARY | CAPS_FRONTBUFFER | CAPS_VISIBLE)) | (i == 0 ? CAPS_BACKBUFFER : 0);
    Obj *b = surf_new(w, h, bits, rm, gm, bm, am, bc); if (!b) { obj_drop(s); return DDERR_OUTOFMEMORY; }
    b->implicit = 1; b->root = s; b->dd = dd->id; last->next = b; last = b;
  }
  if (backs) last->next = s;              /* the chain is a ring, as in Windows */
  if (caps & CAPS_PRIMARY) primary = s;
  S32(out, obj_give(s, ver >= V4 ? ver : V1));
  return DD_OK;
}

/* ---- blits ---- */
static Rect whole(Obj *s) { Rect r = {0, 0, s->w, s->h}; return r; }
static Rect read_rect(u32 p) { Rect r = {(int)L32(p), (int)L32(p + 4), (int)L32(p + 8), (int)L32(p + 12)}; return r; }
static int inside(Rect r, Obj *s) { return r.left >= 0 && r.top >= 0 && r.right <= s->w && r.bottom <= s->h && r.left < r.right && r.top < r.bottom; }
static int intersect(Rect *a, Rect b) {
  if (b.left > a->left) a->left = b.left;
  if (b.top > a->top) a->top = b.top;
  if (b.right < a->right) a->right = b.right;
  if (b.bottom < a->bottom) a->bottom = b.bottom;
  return a->left < a->right && a->top < a->bottom;
}
typedef struct { int skey, dkey; u32 slo, shi, dlo, dhi, mask; } Keys;
/* One row, with colour keys, or stretched or mirrored (map gives the source column of each destination column). */
#define ROW(name, T) \
static void name(u8 *dp, const u8 *sp, int n, const int *map, const Keys *k) { \
  T *d = (T *)dp; const T *s = (const T *)sp; \
  if (!k->skey && !k->dkey) { for (int i = 0; i < n; i++) d[i] = s[map[i]]; return; } \
  if (!k->dkey && !map) { \
    u32 mask = k->mask, lo = k->slo, span = k->shi - k->slo; \
    for (int i = 0; i < n; i++) { T v = s[i]; if (((u32)v & mask) - lo > span) d[i] = v; } \
    return; \
  } \
  for (int i = 0; i < n; i++) { \
    T v = s[map ? map[i] : i]; \
    if (k->skey && ((u32)v & k->mask) - k->slo <= k->shi - k->slo) continue; \
    if (k->dkey && ((u32)d[i] & k->mask) - k->dlo > k->dhi - k->dlo) continue; \
    d[i] = v; \
  } \
}
ROW(row8, u8) ROW(row16, u16) ROW(row32, u32)

static void fill_rect(Obj *s, Rect r, u32 v) {
  int bpp = s->bits / 8, n = r.right - r.left;
  u8 *first = M + s->pixels + r.top * s->pitch + r.left * bpp;
  if (bpp == 1) memset(first, (u8)v, (size_t)n);
  else if (bpp == 2) { u16 *d = (u16 *)first; for (int i = 0; i < n; i++) d[i] = (u16)v; }
  else { u32 *d = (u32 *)first; for (int i = 0; i < n; i++) d[i] = v; }
  u8 *row = first + s->pitch;
  for (int y = r.top + 1; y < r.bottom; y++, row += s->pitch) memcpy(row, first, (size_t)(n * bpp));
}
/* Copies sr of src to dr of dst; only the pixels inside clip (which is inside dst) are written. */
static void copy_rect(Obj *dst, Rect dr, Obj *src, Rect sr, Rect clip, const Keys *k, int mx, int my) {
  Rect c = dr; if (!intersect(&c, clip)) return;
  int bpp = dst->bits / 8, n = c.right - c.left, dw = dr.right - dr.left, dh = dr.bottom - dr.top, sw = sr.right - sr.left, sh = sr.bottom - sr.top;
  int stretch_x = dw != sw || mx, stretch_y = dh != sh || my, keyed = k->skey || k->dkey;
  int *map = 0, small[2048];
  if (stretch_x) {
    map = n <= 2048 ? small : malloc((size_t)n * sizeof *map); if (!map) pk_die("out of memory");
    for (int i = 0; i < n; i++) {
      int x = (int)((i64)(c.left - dr.left + i) * sw / dw);
      map[i] = mx ? sw - 1 - x : x;
    }
  }
  const u8 *sbase = M + src->pixels + sr.top * src->pitch + sr.left * bpp; int spitch = src->pitch;
  u8 *tmp = 0;
  int overlap = src->pixels == dst->pixels && sr.left < c.right && c.left < sr.right && sr.top < c.bottom && c.top < sr.bottom;
  if (overlap) {                          /* read all of the source first */
    tmp = malloc((size_t)sw * (size_t)sh * (size_t)bpp); if (!tmp) pk_die("out of memory");
    for (int y = 0; y < sh; y++) memcpy(tmp + (size_t)y * (size_t)(sw * bpp), sbase + y * spitch, (size_t)(sw * bpp));
    sbase = tmp; spitch = sw * bpp;
  }
  u8 *d = M + dst->pixels + c.top * dst->pitch + c.left * bpp;
  if (!stretch_x) sbase += (c.left - dr.left) * bpp;
  int plain = !stretch_x && !keyed;
  for (int y = c.top; y < c.bottom; y++, d += dst->pitch) {
    int sy = y - dr.top;
    if (stretch_y) { sy = (int)((i64)sy * sh / dh); if (my) sy = sh - 1 - sy; }
    const u8 *s = sbase + sy * spitch;
    if (plain) memcpy(d, s, (size_t)(n * bpp));
    else if (bpp == 1) row8(d, s, n, map, k);
    else if (bpp == 2) row16(d, s, n, map, k);
    else row32(d, s, n, map, k);
  }
  if (map != small) free(map);
  free(tmp);
}
static u32 key_mask(Obj *s) { return s->bits == 8 ? 0xffu : (s->rm | s->gm | s->bm) ? s->rm | s->gm | s->bm : 0xffffffffu; }
static int surf_usable(Obj *s) { return s->pixels && !s->lost; }
/* The parts of the surface that a clipper lets through. */
static int clip_rects(C *c, Obj *d, Rect *out, int max) {
  Obj *cl = d->clipper;
  if (!cl) { out[0] = whole(d); return 1; }
  if (cl->hwnd) {
    int r[4];
    out[0] = whole(d);
    if (pk_client_rect(c, cl->hwnd, r)) { Rect w = {r[0], r[1], r[2], r[3]}; if (!intersect(&out[0], w)) return 0; }
    return 1;
  }
  int n = 0;
  for (int i = 0; i < cl->nclip && n < max; i++) { out[n] = cl->clip[i]; if (intersect(&out[n], whole(d))) n++; }
  return n;
}
static u32 surf_blt(C *c, Obj *d, u32 drp, Obj *s, u32 srp, u32 flags, u32 fx) {
  if (!surf_usable(d) || (s && !surf_usable(s))) return DDERR_SURFACELOST;
  Rect dr = drp ? read_rect(drp) : whole(d);
  if (dr.left >= dr.right || dr.top >= dr.bottom) return DDERR_INVALIDRECT;
  if (!d->clipper && !inside(dr, d)) return DDERR_INVALIDRECT;
  static Rect clips[256]; int nc = clip_rects(c, d, clips, 256);
  if (d->clipper && !d->clipper->hwnd && !d->clipper->nclip) return DDERR_NOCLIPLIST;
  u32 ddfx = flags & 0x800u && fx ? L32(fx + 4) : 0;
  if (flags & (0x4u | 0x8u | 0x10u | 0x40u | 0x80u | 0x1000u | 0x40000u | 0x100u | 0x20u | 0x1u | 0x2u | 0x80000u)) pk_die("DirectDraw Blt flags %x are not written yet", flags);
  int fill = (flags & 0x02000400u) != 0; u32 fillv = 0;
  if (flags & 0x20000u) {
    if (!fx) return DDERR_INVALIDPARAMS;
    u32 rop = L32(fx + 8);
    if (rop == 0x42u) fill = 1, fillv = 0;
    else if (rop == 0xff0062u) fill = 1, fillv = 0xffffffffu;
    else if (rop != 0xcc0020u) pk_die("DirectDraw Blt raster operation %x is not written yet", rop);
  } else if (fill) { if (!fx) return DDERR_INVALIDPARAMS; fillv = L32(fx + 80); }
  if (fill) {
    for (int i = 0; i < nc; i++) { Rect r = dr; if (intersect(&r, clips[i])) fill_rect(d, r, fillv); }
    shown(c, d); return DD_OK;
  }
  if (!s) return DDERR_INVALIDPARAMS;
  Rect sr = srp ? read_rect(srp) : whole(s);
  if (!inside(sr, s)) return DDERR_INVALIDRECT;
  if (s->bits != d->bits) return DDERR_UNSUPPORTED;
  Keys k = {0, 0, 0, 0, 0, 0, key_mask(d)};
  if (flags & 0x10000u) { if (!fx) return DDERR_INVALIDPARAMS; k.skey = 1; k.slo = L32(fx + 92); k.shi = L32(fx + 96); }
  else if (flags & 0x8000u) { if (!(s->keys & 8)) return DDERR_NOCOLORKEY; k.skey = 1; k.slo = s->key[3][0]; k.shi = s->key[3][1]; }
  if (flags & 0x4000u) { if (!fx) return DDERR_INVALIDPARAMS; k.dkey = 1; k.dlo = L32(fx + 84); k.dhi = L32(fx + 88); }
  else if (flags & 0x2000u) { if (!(d->keys & 2)) return DDERR_NOCOLORKEY; k.dkey = 1; k.dlo = d->key[1][0]; k.dhi = d->key[1][1]; }
  k.slo &= k.mask; k.shi &= k.mask; k.dlo &= k.mask; k.dhi &= k.mask;
  if (k.shi < k.slo) k.shi = k.slo;
  if (k.dhi < k.dlo) k.dhi = k.dlo;
  for (int i = 0; i < nc; i++) copy_rect(d, dr, s, sr, clips[i], &k, (ddfx & 2u) != 0, (ddfx & 4u) != 0);
  shown(c, d);
  return DD_OK;
}
static u32 surf_blt_fast(C *c, Obj *d, int x, int y, Obj *s, u32 srp, u32 trans) {
  if (!surf_usable(d) || !surf_usable(s)) return DDERR_SURFACELOST;
  if (d->clipper) return DDERR_BLTFASTCANTCLIP;
  Rect sr = srp ? read_rect(srp) : whole(s);
  if (!inside(sr, s)) return DDERR_INVALIDRECT;
  Rect dr = {x, y, x + (sr.right - sr.left), y + (sr.bottom - sr.top)};
  if (x < 0 || y < 0 || !inside(dr, d)) return DDERR_INVALIDRECT;
  if (s->bits != d->bits) return DDERR_UNSUPPORTED;
  Keys k = {0, 0, 0, 0, 0, 0, key_mask(d)};
  if (trans & 1u) { if (!(s->keys & 8)) return DDERR_NOCOLORKEY; k.skey = 1; k.slo = s->key[3][0] & k.mask; k.shi = s->key[3][1] & k.mask; if (k.shi < k.slo) k.shi = k.slo; }
  if (trans & 2u) { if (!(d->keys & 2)) return DDERR_NOCOLORKEY; k.dkey = 1; k.dlo = d->key[1][0] & k.mask; k.dhi = d->key[1][1] & k.mask; if (k.dhi < k.dlo) k.dhi = k.dlo; }
  copy_rect(d, dr, s, sr, dr, &k, 0, 0);
  shown(c, d);
  return DD_OK;
}
static u32 surf_flip(C *c, Obj *s, Obj *over) {
  if (!(s->caps & CAPS_FLIP) || s->root != s || !s->next) return DDERR_NOTFLIPPABLE;
  if (!surf_usable(s)) return DDERR_SURFACELOST;
  if (over) {
    Obj *n = s->next; while (n != s && n != over) n = n->next;
    if (n != over || over == s) return DDERR_NOTFLIPPABLE;
    u32 t = s->pixels; s->pixels = over->pixels; over->pixels = t;
  } else {
    u32 front = s->pixels; Obj *n = s;
    for (; n->next != s; n = n->next) n->pixels = n->next->pixels;
    n->pixels = front;
  }
  static u64 last;
  u64 v = now_ns() / VBL_NS; wait_until_vblank(v > last ? v : last + 1); last = now_ns() / VBL_NS;
  shown(c, s);
  return DD_OK;
}
/* After a change of screen mode the primary and its back buffers come back at the new size. */
static u32 surf_restore(Obj *s) {
  if (!s->lost) return DD_OK;
  int w, h, bits; pk_display_mode(&w, &h, &bits);
  Obj *n = s;
  do {
    pixels_free(n); n->w = w; n->h = h; n->bits = bits; n->pitch = (w * (bits / 8) + 7) & ~7; default_masks(bits, &n->rm, &n->gm, &n->bm);
    if (!pixels_alloc(n)) return DDERR_OUTOFMEMORY;
    n->lost = 0; n = n->next;
  } while (n && n != s && n->implicit);
  return DD_OK;
}
static u32 surf_attached(Obj *s, u32 caps, int ver, u32 out) {
  Obj *n = s->next;
  for (int i = 0; n && n != s && i < MAX_OBJ; i++, n = n->next) {
    if ((n->caps & caps) == caps) { S32(out, obj_give(n, ver)); return DD_OK; }
    if (!(n->caps & CAPS_FLIP)) break;
  }
  return DDERR_NOTFOUND;
}
static void set_link(Obj **slot, Obj *o, u32 p) {
  if (o) com_ref(p);
  Obj *old = *slot; *slot = o; obj_unref(old);
}

static u32 surf_call(C *c, int m) {
  u32 self = A(0); Obj *s = obj_of(self, O_SURF);
  if (!s) return DDERR_INVALIDOBJECT;
  int ver = (int)L32(self + 12);
  switch (m) {
    case 0: return obj_query(s, self, A(1), A(2));
    case 1: return com_ref(self);
    case 2: return obj_release(s, self);
    case 3: {                             /* AddAttachedSurface */
      Obj *a = obj_of(A(1), O_SURF); if (!a || a == s) return DDERR_INVALIDPARAMS;
      if (s->next || a->implicit) return DDERR_CANNOTATTACHSURFACE;
      com_ref(A(1)); s->next = a; return DD_OK;
    }
    case 5: {                             /* Blt */
      Obj *src = A(2) ? obj_of(A(2), O_SURF) : 0; if (A(2) && !src) return DDERR_INVALIDOBJECT;
      return surf_blt(c, s, A(1), src, A(3), A(4), A(5));
    }
    case 7: {                             /* BltFast */
      Obj *src = obj_of(A(3), O_SURF); if (!src) return DDERR_INVALIDOBJECT;
      return surf_blt_fast(c, s, (int)A(1), (int)A(2), src, A(4), A(5));
    }
    case 8: {                             /* DeleteAttachedSurface */
      Obj *a = A(2) ? obj_of(A(2), O_SURF) : s->next;
      if (!a || s->next != a) return DDERR_NOTFOUND;
      if (a->implicit || a->root == a->next) return DDERR_CANNOTDETACHSURFACE;
      s->next = 0; obj_unref(a); return DD_OK;
    }
    case 9: {                             /* EnumAttachedSurfaces */
      Obj *n = s->next; if (!A(2)) return DDERR_INVALIDPARAMS;
      if (!n) return DD_OK;
      u32 size = ver >= V4 ? 124 : 108, ctx = A(1), fn = A(2), desc = pk_guest_alloc(size, 1);
      put_desc(desc, size, n);
      u32 args[3] = {obj_give(n, ver), desc, ctx};
      call_guest(c, fn, 3, args); pk_guest_free(desc); return DD_OK;
    }
    case 11: {                            /* Flip */
      Obj *over = A(1) ? obj_of(A(1), O_SURF) : 0; if (A(1) && !over) return DDERR_INVALIDOBJECT;
      return surf_flip(c, s, over);
    }
    case 12: if (!A(1) || !A(2)) return DDERR_INVALIDPARAMS; S32(A(2), 0); return surf_attached(s, L32(A(1)), ver, A(2));
    case 13: case 18: return DD_OK;       /* GetBltStatus, GetFlipStatus: always done */
    case 14: if (!A(1)) return DDERR_INVALIDPARAMS; S32(A(1), s->caps); if (ver >= V4) { S32(A(1) + 4, s->caps2); S32(A(1) + 8, 0); S32(A(1) + 12, 0); } return DD_OK;
    case 15: if (!s->clipper) return DDERR_NOCLIPPERATTACHED; S32(A(1), obj_give(s->clipper, V1)); return DD_OK;
    case 16: case 29: {                   /* GetColorKey, SetColorKey */
      u32 f = A(1), p = A(2);
      int k = f & 2u ? 1 : f & 4u ? 0 : f & 8u ? 3 : f & 16u ? 2 : -1; if (k < 0) return DDERR_INVALIDPARAMS;
      if (m == 16) { if (!p) return DDERR_INVALIDPARAMS; if (!(s->keys >> k & 1)) return DDERR_NOCOLORKEY; S32(p, s->key[k][0]); S32(p + 4, s->key[k][1]); return DD_OK; }
      if (!p) { s->keys &= ~(1 << k); return DD_OK; }
      s->keys |= 1 << k; s->key[k][0] = L32(p); s->key[k][1] = f & 1u ? L32(p + 4) : L32(p);
      return DD_OK;
    }
    case 17: {                            /* GetDC */
      if (!A(1)) return DDERR_INVALIDPARAMS;
      if (!surf_usable(s)) return DDERR_SURFACELOST;
      if (s->hdc) return DDERR_DCALREADYCREATED;
      PkPicture p; picture_of(s, &p); s->hdc = pk_surface_dc(&p); S32(A(1), s->hdc); return DD_OK;
    }
    case 20: if (!s->palette) return DDERR_NOPALETTEATTACHED; S32(A(1), obj_give(s->palette, V1)); return DD_OK;
    case 21: if (!A(1)) return DDERR_INVALIDPARAMS; put_pf(A(1), s->bits, s->rm, s->gm, s->bm, s->am); return DD_OK;
    case 22: if (!A(1)) return DDERR_INVALIDPARAMS; put_desc(A(1), desc_size(A(1), ver), s); return DD_OK;
    case 23: return DDERR_ALREADYINITIALIZED;
    case 24: return s->lost ? DDERR_SURFACELOST : DD_OK;
    case 25: {                            /* Lock */
      u32 rp = A(1), desc = A(2), flags = A(3);
      if (!desc) return DDERR_INVALIDPARAMS;
      if (!surf_usable(s)) return DDERR_SURFACELOST;
      Rect r = rp ? read_rect(rp) : whole(s); if (!inside(r, s)) return DDERR_INVALIDRECT;
      u32 size = desc_size(desc, ver);
      put_desc(desc, size, s); S32(desc + 36, s->pixels + (u32)(r.top * s->pitch + r.left * (s->bits / 8)));
      s->readonly = (s->locks ? s->readonly : 1) && (flags & 0x10u);
      s->locks++; return DD_OK;
    }
    case 26:                              /* ReleaseDC */
      if (!s->hdc || A(1) != s->hdc) return DDERR_NODC;
      pk_dc_free(s->hdc); s->hdc = 0; shown(c, s); return DD_OK;
    case 27: return surf_restore(s);
    case 28: {                            /* SetClipper */
      Obj *cl = A(1) ? obj_of(A(1), O_CLIP) : 0; if (A(1) && !cl) return DDERR_INVALIDOBJECT;
      if (!cl && !s->clipper) return DDERR_NOCLIPPERATTACHED;
      set_link(&s->clipper, cl, A(1)); return DD_OK;
    }
    case 31: {                            /* SetPalette */
      Obj *p = A(1) ? obj_of(A(1), O_PAL) : 0; if (A(1) && !p) return DDERR_INVALIDOBJECT;
      if (p && s->bits != 8) return DDERR_INVALIDPIXELFORMAT;
      set_link(&s->palette, p, A(1)); shown(c, s); return DD_OK;
    }
    case 32:                              /* Unlock */
      if (!s->locks) return DDERR_NOTLOCKED;
      s->locks--; if (!s->locks && !s->readonly) shown(c, s);
      return DD_OK;
    case 36: if (!A(1)) return DDERR_INVALIDPARAMS; if (!s->dd || !objs[s->dd] || objs[s->dd]->type != O_DD) return DDERR_INVALIDOBJECT;
      S32(A(1), obj_give(objs[s->dd], ver >= V4 ? ver : V1)); return DD_OK;
    case 37: case 38: return DD_OK;
    default: pk_die("DirectDraw %s.%s is not written yet", surf_kinds[ver].name, surf_methods[m].name);
  }
}

/* ---- DirectDraw itself ---- */
static void set_mode(C *c, int w, int h, int bits) {
  if (w == mode_w && h == mode_h && bits == mode_bits) return;
  mode_w = w; mode_h = h; mode_bits = bits; if (primary) primary->lost = 1;
  pk_show_mode(w, h, bits);
  pk_mode_changed(c, fullscreen ? coop_hwnd : 0);
}
static u32 enum_modes(C *c, int ver, u32 filter, u32 ctx, u32 fn) {
  if (!fn) return DDERR_INVALIDPARAMS;
  u32 size = ver >= V4 ? 124 : 108, ff = filter ? L32(filter + 4) : 0;
  int fw = ff & 4u ? (int)L32(filter + 12) : 0, fh = ff & 2u ? (int)L32(filter + 8) : 0, fb = ff & 0x1000u ? (int)L32(filter + 84) : 0;
  u32 desc = pk_guest_alloc(size, 1); if (!desc) return DDERR_OUTOFMEMORY;
  int go = 1;
  for (int i = 0; go && i < NMODES; i++) for (int bits = 8; go && bits <= 32; bits *= 2) {
    if (bits == 24) continue;
    int w = modes[i][0], h = modes[i][1];
    if ((fw && w != fw) || (fh && h != fh) || (fb && bits != fb)) continue;
    put_mode(desc, size, w, h, bits);
    u32 args[2] = {desc, ctx};
    go = call_guest(c, fn, 2, args) != 0;
  }
  pk_guest_free(desc); return DD_OK;
}
static u32 dd_call(C *c, int m) {
  u32 self = A(0); Obj *d = obj_of(self, O_DD);
  if (!d) return DDERR_INVALIDOBJECT;
  int ver = (int)L32(self + 12);
  switch (m) {
    case 0: return obj_query(d, self, A(1), A(2));
    case 1: return com_ref(self);
    case 2: return obj_release(d, self);
    case 3: return DD_OK;                 /* Compact */
    case 4: if (!A(2)) return DDERR_INVALIDPARAMS; S32(A(2), obj_give(obj_new(O_CLIP), V1)); return DD_OK;
    case 5: {                             /* CreatePalette */
      u32 f = A(1), e = A(2), out = A(3); if (!e || !out) return DDERR_INVALIDPARAMS;
      Obj *p = obj_new(O_PAL); p->pcaps = f; p->count = f & 4u ? 256 : f & 1u ? 16 : f & 2u ? 4 : f & 0x200u ? 2 : 256;
      memcpy(p->entry, M + e, 4u * (size_t)p->count);
      S32(out, obj_give(p, V1)); return DD_OK;
    }
    case 6: return dd_create_surface(d, ver, A(1), A(2));
    case 8: return enum_modes(c, ver, A(2), A(3), A(4));
    case 10: return DD_OK;                /* FlipToGDISurface */
    case 11: {                            /* GetCaps */
      for (int i = 1; i <= 2; i++) {
        u32 p = A(i); if (!p) continue;
        u32 n = L32(p); if (n < 68 || n > 1024) return DDERR_INVALIDPARAMS;
        memset(M + p + 4, 0, n - 4);
        S32(p + 4, 0x40u | 0x200u | 0x400u | 0x8000u | 0x400000u | 0x04000000u | 0x20000000u | 0x40000000u | 0x80000000u);
        S32(p + 8, 0x00080000u);          /* can render in a window */
        S32(p + 12, 0x201u);              /* colour keys: destination and source blits */
        S32(p + 24, 0x44u);               /* 8 bit palettes, all 256 */
        S32(p + 60, VIDMEM); S32(p + 64, VIDMEM - vid_used);
      }
      return DD_OK;
    }
    case 12: {                            /* GetDisplayMode */
      if (!A(1)) return DDERR_INVALIDPARAMS;
      int w, h, bits; pk_display_mode(&w, &h, &bits); put_mode(A(1), desc_size(A(1), ver), w, h, bits); return DD_OK;
    }
    case 13: if (A(1)) S32(A(1), 0); return DD_OK;
    case 14: if (!primary) return DDERR_NOTFOUND; S32(A(1), obj_give(primary, ver >= V4 ? ver : V1)); return DD_OK;
    case 15: if (A(1)) S32(A(1), 60); return DD_OK;
    case 16: if (A(1)) { int w, h, bits; pk_display_mode(&w, &h, &bits); S32(A(1), pk_clock_fixed() ? 0 : (u32)(now_ns() % VBL_NS * (u64)h / VBL_NS)); } return DD_OK;
    case 17: if (A(1)) S32(A(1), (u32)in_vblank()); return DD_OK;
    case 18: return DDERR_ALREADYINITIALIZED;
    case 19: if (mode_w) { show_mode_restore(); pk_mode_changed(c, fullscreen ? coop_hwnd : 0); } return DD_OK;
    case 20: {                            /* SetCooperativeLevel */
      u32 f = A(2);
      if ((f & 0x10u) && (!(f & 1u) || !A(1))) return DDERR_INVALIDPARAMS;
      if (!(f & 0x18u)) return DDERR_INVALIDPARAMS;
      d->hwnd = A(1); d->level = f; coop_hwnd = A(1); fullscreen = (f & 0x10u) != 0;
      if (fullscreen) pk_cover_screen(c, coop_hwnd);   /* at once, as Windows does: the program hears its size before the mode changes */
      return DD_OK;
    }
    case 21: {                            /* SetDisplayMode */
      int w = (int)A(1), h = (int)A(2), bits = (int)A(3);
      if ((bits != 8 && bits != 16 && bits != 32) || !mode_known(w, h)) return DDERR_INVALIDMODE;
      set_mode(c, w, h, bits); return DD_OK;
    }
    case 22: { u64 v = now_ns() / VBL_NS; wait_until_vblank(v + 1); return DD_OK; }
    case 23: if (A(2)) S32(A(2), VIDMEM); if (A(3)) S32(A(3), VIDMEM - vid_used); return DD_OK;
    case 25: return primary ? surf_restore(primary) : DD_OK;
    case 26: return DD_OK;                /* TestCooperativeLevel */
    case 27: {                            /* GetDeviceIdentifier */
      u32 p = A(1); if (!p) return DDERR_INVALIDPARAMS;
      u32 n = ver >= V7 ? 1068 : 1064; memset(M + p, 0, n);
      strcpy((char *)M + p, "display"); strcpy((char *)M + p + 512, "Primary Display Driver"); return DD_OK;
    }
    default: pk_die("DirectDraw %s.%s is not written yet", dd_kinds[ver].name, dd_methods[m].name);
  }
}

/* ---- palettes, clippers, gamma ---- */
static u32 pal_call(C *c, int m) {
  u32 self = A(0); Obj *p = obj_of(self, O_PAL); if (!p) return DDERR_INVALIDOBJECT;
  switch (m) {
    case 0: return obj_query(p, self, A(1), A(2));
    case 1: return com_ref(self);
    case 2: return obj_release(p, self);
    case 3: if (!A(1)) return DDERR_INVALIDPARAMS; S32(A(1), p->pcaps); return DD_OK;
    case 4: case 6: {                     /* GetEntries, SetEntries */
      u32 start = A(2), n = A(3), e = A(4);
      if (!e || start > (u32)p->count || n > (u32)p->count - start) return DDERR_INVALIDPARAMS;
      if (m == 4) { memcpy(M + e, p->entry[start], 4u * n); return DD_OK; }
      memcpy(p->entry[start], M + e, 4u * n);
      if (primary && primary->palette == p && primary->bits == 8) pk_screen_changed(c);
      return DD_OK;
    }
    default: return DDERR_ALREADYINITIALIZED;
  }
}
static u32 clip_call(C *c, int m) {
  u32 self = A(0); Obj *k = obj_of(self, O_CLIP); if (!k) return DDERR_INVALIDOBJECT;
  switch (m) {
    case 0: return obj_query(k, self, A(1), A(2));
    case 1: return com_ref(self);
    case 2: return obj_release(k, self);
    case 3: {                             /* GetClipList */
      u32 rp = A(1), list = A(2), sizep = A(3);
      if (!sizep) return DDERR_INVALIDPARAMS;
      Rect only = {0, 0, 16384, 16384}; int r[4];
      if (rp) only = read_rect(rp);
      Rect *src = k->clip; int n = k->nclip; Rect win;
      if (k->hwnd) { if (!pk_client_rect(c, k->hwnd, r)) return DDERR_NOCLIPLIST; win.left = r[0]; win.top = r[1]; win.right = r[2]; win.bottom = r[3]; src = &win; n = 1; }
      if (!n) return DDERR_NOCLIPLIST;
      int used = 0; Rect bound = {0, 0, 0, 0};
      for (int i = 0; i < n; i++) {
        Rect a = src[i]; if (!intersect(&a, only)) continue;
        if (list && 32u + 16u * (u32)(used + 1) <= L32(sizep)) memcpy(M + list + 32 + 16 * (u32)used, &a, 16);
        if (!used) bound = a;
        else { if (a.left < bound.left) bound.left = a.left; if (a.top < bound.top) bound.top = a.top; if (a.right > bound.right) bound.right = a.right; if (a.bottom > bound.bottom) bound.bottom = a.bottom; }
        used++;
      }
      u32 need = 32u + 16u * (u32)used;
      if (list) {
        if (L32(sizep) < need) return 0x88760246u;   /* DDERR_REGIONTOOSMALL */
        S32(list, 32); S32(list + 4, 1); S32(list + 8, (u32)used); S32(list + 12, 16u * (u32)used); memcpy(M + list + 16, &bound, 16);
      }
      S32(sizep, need); return DD_OK;
    }
    case 4: if (!A(1)) return DDERR_INVALIDPARAMS; S32(A(1), k->hwnd); return DD_OK;
    case 6: if (A(1)) S32(A(1), 0); return DD_OK;
    case 7: {                             /* SetClipList */
      u32 list = A(1);
      if (k->hwnd) return 0x88760237u;    /* DDERR_CLIPPERISUSINGHWND */
      free(k->clip); k->clip = 0; k->nclip = 0;
      if (!list) return DD_OK;
      u32 n = L32(list + 8); if (n > 4096) return DDERR_INVALIDPARAMS;
      k->clip = malloc(16u * n + 1); if (!k->clip) pk_die("out of memory");
      memcpy(k->clip, M + list + 32, 16u * n); k->nclip = (int)n; return DD_OK;
    }
    case 8: k->hwnd = A(2); return DD_OK;
    default: return DDERR_ALREADYINITIALIZED;
  }
}
static u32 gamma_call(C *c, int m) {
  static u8 ramp[1536]; static int ramp_set;
  u32 self = A(0); Obj *g = obj_of(self, O_GAMMA); if (!g) return DDERR_INVALIDOBJECT;
  if (!ramp_set) { for (int i = 0; i < 768; i++) ((u16 *)ramp)[i] = (u16)((i & 255) * 257); ramp_set = 1; }
  switch (m) {
    case 0: return obj_query(g, self, A(1), A(2));
    case 1: return com_ref(self);
    case 2: return obj_release(g, self);
    case 3: if (!A(2)) return DDERR_INVALIDPARAMS; memcpy(M + A(2), ramp, sizeof ramp); return DD_OK;
    default: if (!A(2)) return DDERR_INVALIDPARAMS; memcpy(ramp, M + A(2), sizeof ramp); return DD_OK;   /* stored, not applied */
  }
}

/* ---- the DLL's own functions ---- */
static u32 dd_make(u32 out, int ver) {
  if (!out) return DDERR_INVALIDPARAMS;
  S32(out, obj_give(obj_new(O_DD), ver)); return DD_OK;
}
API(ddraw, DirectDrawCreate, 3) { if (A(2)) return 0x80040110u; return dd_make(A(1), V1); }
API(ddraw, DirectDrawCreateEx, 4) {
  if (A(3)) return 0x80040110u;
  if (!A(2) || !iid_is(A(2), iid_dd[V7])) return DDERR_INVALIDPARAMS;
  return dd_make(A(1), V7);
}
API(ddraw, DirectDrawCreateClipper, 3) { if (!A(1)) return DDERR_INVALIDPARAMS; S32(A(1), obj_give(obj_new(O_CLIP), V1)); return DD_OK; }
static void enum_driver(C *c, u32 fn, u32 ctx, int extra) {
  u32 s = pk_guest_alloc(64, 1); if (!s) return;
  strcpy((char *)M + s, "Primary Display Driver"); strcpy((char *)M + s + 32, "display");
  u32 args[5] = {0, s, s + 32, ctx, 0};
  call_guest(c, fn, 4 + extra, args); pk_guest_free(s);
}
API(ddraw, DirectDrawEnumerateA, 2) { if (!A(0)) return DDERR_INVALIDPARAMS; enum_driver(c, A(0), A(1), 0); return DD_OK; }
API(ddraw, DirectDrawEnumerateExA, 3) { if (!A(0)) return DDERR_INVALIDPARAMS; enum_driver(c, A(0), A(1), 1); return DD_OK; }
