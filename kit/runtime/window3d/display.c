/* The window's display geometry: the game's 4:3 mode, the target picture, and the 4:3 content area. */
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "display.h"

static int classic, wide_setting = 1, vsync_setting = 1;
static u32 resolution_height;                 /* 0: the window's own height */
static _Atomic u32 win_w, win_h, win_gen;
static u32 seen_gen, gw, gh, tw, th, ax, ay, aw, ah;
static int wide, dirty;

/* PK_DISPLAY=classic: as the game was made, its own size and 4:3, whatever the player's settings are. PK_NOWIDE: the window's size, 4:3 inside. For tests. */
static void display_init(void) { static int ready; if (ready) return; ready = 1; const char *d = getenv("PK_DISPLAY"); classic = d && !strcmp(d, "classic"); if (getenv("PK_NOWIDE")) wide_setting = 0; }
void pk_display_settings(int wide_on, int height, int vsync) {
  display_init(); if (classic) return;
  wide_setting = wide_on && !getenv("PK_NOWIDE"); resolution_height = height > 0 ? (u32)height : 0; vsync_setting = vsync; dirty = 1;
}
void pk_display_set_game(u32 w, u32 h) { display_init(); gw = w; gh = h; dirty = 1; }
void pk_display_set_window(u32 w, u32 h) {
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
int pk_display_sync(void) {
  display_init();
  u32 g = atomic_load(&win_gen);
  if (!dirty && g == seen_gen) return 0;
  dirty = 0; seen_gen = g;
  return recompute();
}
int pk_display_wants_wide(void) { display_init(); return !classic && wide_setting; }
int pk_display_vsync(void) { display_init(); return vsync_setting; }
int pk_display_wide(void) { return wide; }
u32 pk_display_game_w(void) { return gw; }
u32 pk_display_game_h(void) { return gh; }
u32 pk_display_target_w(void) { return tw; }
u32 pk_display_target_h(void) { return th; }
void pk_display_area(u32 *x, u32 *y, u32 *w, u32 *h) {
  if (x) *x = ax; if (y) *y = ay; if (w) *w = aw; if (h) *h = ah;
}
double pk_display_k(void) { return wide && tw && th ? (4.0 / 3.0) / ((double)tw / (double)th) : 1.0; }

