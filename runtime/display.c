/* The window's display geometry: the game's 4:3 mode, the target picture, and the 4:3 content area. */
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx.h"

static pthread_once_t display_once = PTHREAD_ONCE_INIT;
static int classic, wide_setting, vsync_setting = 1;
static u32 resolution_height;                 /* 0: the window's own height */
static _Atomic u32 win_w, win_h, win_gen;
static u32 seen_gen, gw, gh, tw, th, ax, ay, aw, ah;
static int wide, dirty;

static void display_read(void) {
  const char *file = "C:\\Rayman3\\display.ini";
  wide_setting = r3_ini_int(file, "Display", "Widescreen", 1) ? 1 : 0;
  int h = r3_ini_int(file, "Display", "Resolution", 0);
  resolution_height = h > 0 ? (u32)h : 0;        /* native is 0 */
  vsync_setting = r3_ini_int(file, "Display", "VSync", 1) ? 1 : 0;
}
static void display_init_once(void) {
  const char *d = getenv("R3_DISPLAY");
  classic = d && !strcmp(d, "classic");
  wide_setting = 1; resolution_height = 0; vsync_setting = 1;
  if (!classic) display_read();
  if (getenv("R3_NOWIDE")) wide_setting = 0;    /* test hook: 2560 target, 4:3 content */
}
void r3_display_init(void) { pthread_once(&display_once, display_init_once); }
void r3_display_reload(void) {
  r3_display_init();
  if (classic) return;
  int ow = wide_setting, oh = resolution_height, ov = vsync_setting;
  display_read();
  if (getenv("R3_NOWIDE")) wide_setting = 0;
  if (ow != wide_setting || oh != (int)resolution_height || ov != vsync_setting) dirty = 1;
}
void r3_display_set_game(u32 w, u32 h) { r3_display_init(); gw = w; gh = h; dirty = 1; }
void r3_display_set_window(u32 w, u32 h) {
  u32 ow = atomic_load(&win_w), oh = atomic_load(&win_h);
  if (w == ow && h == oh) return;
  atomic_store(&win_w, w); atomic_store(&win_h, h); atomic_fetch_add(&win_gen, 1);
}

static int recompute(void) {
  if (!gw || !gh) return 0;
  u32 nw = gw, nh = gh; int nwide = 0;
  if (!classic) {
    u32 ww = atomic_load(&win_w), wh = atomic_load(&win_h);
    if (ww && wh) {
      double wa = (double)ww / (double)wh, ta = wa < 4.0 / 3.0 ? 4.0 / 3.0 : wa;
      u32 h = resolution_height ? resolution_height : wh;
      if (!h) h = 1;
      nw = (u32)llround((double)h * ta); nh = h;
      nwide = wide_setting && wa > 4.0 / 3.0 + 1e-9;
    }
  }
  if (!nw && !nh) { nw = gw; nh = gh; }
  u32 naw, nah, nax, nay;
  if ((double)nw / (double)nh > 4.0 / 3.0 + 1e-9) {
    nah = nh; naw = (u32)llround((double)nh * 4.0 / 3.0); nax = (nw > naw) ? (nw - naw) / 2 : 0; nay = 0;
  } else if ((double)nw / (double)nh < 4.0 / 3.0 - 1e-9) {
    naw = nw; nah = (u32)llround((double)nw * 3.0 / 4.0); nax = 0; nay = (nh > nah) ? (nh - nah) / 2 : 0;
  } else { naw = nw; nah = nh; nax = nay = 0; }
  if (!naw || !nah) { naw = nw; nah = nh; nax = nay = 0; }
  int changed = nw != tw || nh != th;
  tw = nw; th = nh; ax = nax; ay = nay; aw = naw; ah = nah; wide = nwide;
  return changed;
}
int r3_display_sync(void) {
  r3_display_init();
  u32 g = atomic_load(&win_gen);
  if (!dirty && g == seen_gen) return 0;
  dirty = 0; seen_gen = g;
  return recompute();
}
int r3_display_classic(void) { r3_display_init(); return classic; }
int r3_display_wants_wide(void) { r3_display_init(); return !classic && wide_setting; }
int r3_display_vsync(void) { r3_display_init(); return vsync_setting; }
int r3_display_wide(void) { return wide; }
u32 r3_display_game_w(void) { return gw; }
u32 r3_display_game_h(void) { return gh; }
u32 r3_display_target_w(void) { return tw; }
u32 r3_display_target_h(void) { return th; }
void r3_display_area(u32 *x, u32 *y, u32 *w, u32 *h) {
  if (x) *x = ax; if (y) *y = ay; if (w) *w = aw; if (h) *h = ah;
}
double r3_display_k(void) { return wide && tw && th ? (4.0 / 3.0) / ((double)tw / (double)th) : 1.0; }

/* The game's camera-plane builder at 0x47c340: after it, widen the two side planes of a camera. */
void r3_after_47c340(C *c) {
  u32 cam = L32(c->r[4] + 12);
  r3_call(c, 0x47c340);
  if (getenv("R3_NOCULL") || !r3_display_wide() || !cam || L32(cam) != 0x67) return;
  double k = r3_display_k(); if (k == 1.0) return;
  static const u32 offs[2] = {0x23u * 4u, 0x27u * 4u};
  for (int i = 0; i < 2; i++) {
    u32 a = cam + offs[i]; float x, y, z; memcpy(&x, M + a, 4); memcpy(&y, M + a + 4, 4); memcpy(&z, M + a + 8, 4);
    z = (float)(z / k); double n = sqrt((double)x * x + (double)y * y + (double)z * z); if (n > 0) { x = (float)(x / n); y = (float)(y / n); z = (float)(z / n); }
    memcpy(M + a, &x, 4); memcpy(M + a + 4, &y, 4); memcpy(M + a + 8, &z, 4);
  }
}
/* The game's video draw at 0x4854f0: while a story video plays, its frame is zoomed to the target's width. */
void r3_draw_video(C *c) {
  int zoom = r3_display_wide() && r3_bink_video_story();
  if (zoom) gfx_video_draw(1);
  r3_call(c, 0x4854f0);
  if (zoom) gfx_video_draw(0);
}
