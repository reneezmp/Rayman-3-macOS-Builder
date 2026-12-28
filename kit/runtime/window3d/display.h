/* The window of a game that draws with Direct3D, and the sizes of its picture. */
#ifndef PK_DISPLAY_H
#define PK_DISPLAY_H
#include "win.h"
/* Display geometry (display.c): the game mode, the target picture and the 4:3 content area. */
void pk_display_settings(int wide, int height, int vsync);     /* from the game's part, at the start and when the player changes them; height 0 = the window's own */
void pk_display_set_game(u32 w, u32 h);
void pk_display_set_window(u32 w, u32 h);
int pk_display_sync(void);
int pk_display_wants_wide(void);
int pk_display_vsync(void);
int pk_display_wide(void);
u32 pk_display_game_w(void);
u32 pk_display_game_h(void);
u32 pk_display_target_w(void);
u32 pk_display_target_h(void);
void pk_display_area(u32 *x, u32 *y, u32 *w, u32 *h);
double pk_display_k(void);
/* window.m */
void pk_window_create(void *metal_device);     /* first thread */
void *pk_window_layer(void);                   /* the CAMetalLayer, 0 before there is a window */
void pk_window_vsync(int on);
void pk_window_picture(int counted);           /* a picture is about to be shown (0), was handed over (1): keys and tests */
void pk_keyboard_copy(u8 *out, u32 n);         /* DirectInput's key numbers, 0x80 = down */
int pk_window_active(void);
void pk_mouse_want(int on);                    /* the game reads the mouse's movement: hold the arrow while the window is in front */
void pk_mouse_read(int moved[3], u8 buttons[8]);        /* right, down, wheel, since the last time; 0x80 = down */
#endif
