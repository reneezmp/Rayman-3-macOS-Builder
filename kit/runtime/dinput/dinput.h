/* The controller, and what the game's part says about it. */
#ifndef PK_DINPUT_H
#define PK_DINPUT_H
#include "win.h"
typedef struct {                                               /* the player's settings and the game's needs; the game's part reads them and passes them on */
  int enabled, swap_ab, swap_xy, invert_x, invert_y, dead_percent;
  int menu_swap;                                               /* confirm with the right button in menus: 0 never, 1 always, 2 only with Nintendo's letters */
  int (*in_menu)(void);                                        /* is a menu open? May be 0 */
  int map[10];                                                 /* the game's button, 1 to 10, for A, B, X, Y, LB, RB, LT, RT, LS, RS by their place; 0 = none */
  u8 keys[10];                                                 /* DirectInput keys that up, down, left, right, start, back, A, B, LB, RB press too; 0 = none */
} PkPad;
void pk_pad_settings(const PkPad *p);
typedef struct { u32 pkt; u16 btn; u8 lt, rt; i16 lx, ly, rx, ry; } PkPadState;
extern int pk_pad_nintendo;                                    /* the controller has A on the right and B below */
int pk_pad_read(PkPadState *out);
void pk_keyboard_copy(u8 *out, u32 n);                         /* the window's part: DirectInput's key numbers, 0x80 = down */
int pk_window_active(void);
#endif
