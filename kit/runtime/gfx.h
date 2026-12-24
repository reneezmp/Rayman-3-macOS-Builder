/* The way from a drawing library (ddraw.c) to the screen. */
#ifndef PK_GFX_H
#define PK_GFX_H
#include "win.h"
typedef struct {
  const u8 *pixels; int w, h, pitch, bits;      /* bits a pixel: 8, 16 or 32 */
  u32 red, green, blue;                         /* masks, for 16 and 32 bits */
  const u32 *palette;                           /* 256 colours 0x00RRGGBB, for 8 bits */
} PkPicture;
void pk_show(const PkPicture *p);               /* the game showed a new picture. Copies what it needs */
void pk_show_mode(int w, int h, int bits);      /* the game chose a screen size; 0, 0, 0 = back to the desktop */
/* For a game with zoom. Only a part of the picture is zoomed (the view: a city, a map); menus and texts on and around it keep their size. The game draws the view
   into pixels of its own, puts a reduced or enlarged copy at its place in the picture, and draws everything else on that copy. Wherever the picture still shows the
   copy, the window shows the view itself, in full sharpness. All on the game's thread, before it shows the picture. */
typedef struct {
  const u16 *pixels; int pitch, w, h;           /* the view, in the picture's colours; pitch in pixels. 0: there is none */
  double seen_x, seen_y, seen_w, seen_h;        /* the part of it that fills the place. Parts of a pixel count: so the view can move smoothly */
  int x, y, place_w, place_h;                   /* the place in the picture */
  const u16 *copy; int copy_pitch;              /* what the game put there, place_w x place_h */
  int fresh;                                    /* new pixels */
  double dx, dy;                                /* how far the window's corner has to go along in the view: what was at x, y is now at x + dx, y + dy. The window sets them back to 0 */
  int can;                                      /* the player may zoom now */
} PkLayer;
extern PkLayer pk_view;
/* The spot that stays while the zoom changes. at: where it is in the view, on: where it shall be at the place; both x and y as parts, 0 to 1. */
void pk_view_spot(double at[2], double on[2]);
/* A picture that a part of the kit lays over the game's, such as a message. Corners in parts of the window, from -1 to 1, y up. Read by the renderer for each picture. */
typedef struct { void *texture; float x0, y0, x1, y1, alpha; int capture; } PkOverlay;     /* texture: an id<MTLTexture>. capture: ready for a test's picture */
extern int (*pk_overlay)(unsigned w, unsigned h, PkOverlay *out);      /* 0, or the function that fills it in; that gives back 0 when there is nothing to show */
void *pk_metal_device(void);
/* window.m */
void pk_window_open(void);                      /* on the first thread, before the game starts */
void pk_window_zoom(double by, int pinching);   /* any thread */
void pk_window_run(void);                       /* does not come back */
void pk_window_show(const PkPicture *p);
#endif
