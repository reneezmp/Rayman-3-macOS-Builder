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
  u8 menu_keys[10];                                            /* the same, but only while a menu is open */
} PkPad;
void pk_pad_settings(const PkPad *p);
typedef struct { u32 pkt; u16 btn; u8 lt, rt; i16 lx, ly, rx, ry; } PkPadState;
extern int pk_pad_nintendo;                                    /* the controller has A on the right and B below */
/* The style that the player chose in the menu bar: which letters the buttons have, and with that which one confirms in menus (menu_swap 2). */
enum { PK_PAD_AUTOMATIC, PK_PAD_NINTENDO, PK_PAD_XBOX };
int pk_pad_style(void); void pk_pad_choose(int style);         /* kept in the player's folder, controller.txt; PK_PAD_STYLE=nintendo or xbox: only for this run */
int pk_pad_letters(void);                                      /* 1: Nintendo's letters, 0: Xbox's */
int pk_pad_in_use(void);                                       /* the last thing that the player touched was the controller, not the keyboard or the mouse */
enum { PK_PAD_A, PK_PAD_B, PK_PAD_X, PK_PAD_Y, PK_PAD_LB, PK_PAD_RB, PK_PAD_LT, PK_PAD_RT, PK_PAD_LS, PK_PAD_RS, PK_PAD_START, PK_PAD_BACK, PK_PAD_UP, PK_PAD_DOWN, PK_PAD_LEFT, PK_PAD_RIGHT };
const char *pk_pad_name(int button);                           /* what is written on it in the player's style. button: by place, with Xbox's letters, so PK_PAD_A is the lower one */
int pk_pad_read(PkPadState *out);
void pk_keyboard_copy(u8 *out, u32 n);                         /* the window's part: DirectInput's key numbers, 0x80 = down */
int pk_window_active(void);
void pk_mouse_want(int on); void pk_mouse_read(int moved[3], u8 buttons[8]);
void pk_pad_rumble(double low, double high);                   /* the two motors, 0 to 1 */
#endif
