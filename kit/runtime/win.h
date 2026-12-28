/* Windows functions and the interface between them and the guest. */
#ifndef PK_WIN_H
#define PK_WIN_H
#include <stddef.h>
#include "cpu.h"

/* The map of guest memory. The program's image lies from its own base (usually 0x400000) up to PK_TEB at most. */
#define PK_TEB        0x08000000u   /* thread blocks, one page each */
#define PK_STACKS_END 0x08100000u   /* stacks of other threads, 2 MB each, from PK_STACK_LOW down to here */
#define PK_STACK_LOW  0x0C000000u   /* the main thread's stack, 64 MB */
#define PK_STACK_TOP  0x10000000u
#define PK_LIBS       0x10000000u   /* the game's own translated libraries: most were made for this very address */
#define PK_HEAP       0x11000000u
#define PK_HEAP_END   0x50000000u
#define PK_VIRT       0x50000000u   /* VirtualAlloc */
#define PK_VIRT_END   0x70000000u
#define PK_TOKENS     0x7F000000u   /* made-up addresses that stand for Windows functions; the first is the end of a thread */

typedef u32 (*WinFn)(C *);
typedef struct { const char *dll, *name; int argc; WinFn fn; } WinApi;
typedef struct ComKind ComKind;
void win_add(const char *dll, const char *name, int argc, WinFn fn);
WinApi *win_find(const char *dll, const char *name);
u32 win_token(const char *dll, const char *name);
u32 win_com_token(ComKind *k, int method);
const char *win_token_name(u32 token);
void win_dispatch(C *c, u32 token);
void win_init(void);

/* main.c */
extern char pk_game_dir[4096], pk_windows_dir[4096], pk_temp_dir[4096], pk_owner_dir[4096];
extern int pk_app_mode;
extern _Thread_local u32 pk_last_error;
u32 pk_image_base(void);
u32 pk_library(const char *dll);                    /* where one of the game's own translated libraries lies, or 0 */
const char *pk_library_file(u32 base);              /* its file name, or 0 */
u32 pk_library_entry(int i);                        /* the start function of library i, or 0 after the last */
u32 pk_library_base(int i);
u32 pk_library_size(int i);
u32 pk_resource(u32 type, u32 id, u32 *size);       /* guest address of a numbered resource of the program, or 0 */
_Noreturn void pk_die(const char *fmt, ...);
_Noreturn void pk_stop_message(const char *fmt, ...);
const char *pk_stop_text(void);
void pk_stop_init(int windowed);
int pk_stop_window(const char *folder, const char *file);

/* kernel32.c, files.c */
u32 pk_guest_alloc(u32 n, int zero);
void pk_guest_free(u32 p);
int pk_owner_init(void);
int pk_host_path(const char *name, char *host, size_t n);
int pk_ini_int(const char *file, const char *section, const char *key, int def);
int pk_ini_str(const char *file, const char *section, const char *key, const char *def, char *out, size_t n);
int pk_ini_set(const char *file, const char *section, const char *key, const char *value);

/* threads.c: guest threads take turns, and the clock */
void pk_set_current(C *c, int tid);
int pk_current_tid(void);
const char *pk_thread_kind(void);
void pk_check_yield(void);
void pk_start_main(u32 entry);
void pk_run_main(u32 entry);
int pk_close_aux_handle(u32 h);
int pk_signal_event(u32 h);
void *pk_rest_begin(void);          /* let other guest threads run while this one waits outside the game */
void pk_rest_end(void *self);
void pk_mark_sound_thread(void);    /* the thread that runs now is the one that feeds the sound */
extern int pk_sound_paced;          /* the sound goes to a file with the fixed clock: the sound thread goes along with the pictures */
void pk_com_maker(int (*f)(u32 guid, u32 as, u32 out));  /* for CoCreateInstance: f puts a new object of this class at out (`as`: the guest address of the interface's number) and gives back 1, or 0 if it does not know the class */
u32 pk_clock_ms(void);
void pk_clock_skip(void);
extern int pk_show_waits;           /* showing a picture waits for the screen, so a game that shows pictures needs no other rest */
u32 pk_clock_read(void);
int pk_clock_fixed(void);
u32 pk_clock_rate(void);
u32 pk_clock_pictures(void);
int pk_clock_present(void);         /* count a picture; not 0 when PK_PICTURES is reached */
u64 pk_start_ns(void);

void pk_at_start(void (*fn)(void));  /* parts of the kit put these in lists before main: called once before the game starts, */
void pk_at_picture(void (*fn)(void)); /* before each picture is counted, */
void pk_at_end(void (*fn)(void));    /* and when the game has ended and its saves are sent */
extern int pk_ending;               /* the game has ended; only the last of the work remains */
_Noreturn void pk_leave(int code);   /* the end of the program: sends the saves first */
_Noreturn void pk_leave_now(void);          /* the game does not end by itself: any thread; what is still on its way to Dropbox goes at the next start */

/* user32.c */
void pk_post_message(u32 hwnd, u32 msg, u32 wp, u32 lp);
u32 pk_main_hwnd(void);
void pk_input_mouse(int x, int y);          /* from the Mac window, in screen coordinates */
void pk_input_button(int button, int down); /* 0 left, 1 right, 2 middle */
void pk_input_key(u32 vk, int down, int repeat);
void pk_input_text(int ch);
void pk_diary(const char *what, ...);        /* what the player's window did, in pk_owner_dir/window.txt; one run */
void pk_ask_to_leave(void);                  /* as with the window's red button */
void pk_input_active(int on);               /* the player is here, or in another program */
void pk_client_origin(int *x, int *y);      /* where the picture's corner is on the game's screen */
void pk_cursor_changed(void);               /* window.m */
u32 pk_cursor(void);                        /* 0 = hidden */
int pk_cursor_picture(u32 h, u32 *out, int max, int *w, int *hh, int *hx, int *hy);
void pk_cover_screen(C *c, u32 hwnd);       /* makes a window as large as the screen; 0 = none */
void pk_mode_changed(C *c, u32 cover);    /* tell the windows; cover = the window that DirectDraw keeps as large as the screen, or 0 */
u32 pk_window_dc(u32 hwnd);                 /* gdi32.c */
int pk_dc_release(C *c, u32 hdc);
void pk_display_mode(int *w, int *h, int *bits);    /* ddraw.c: the screen as the game set it */
void pk_screen_room(int *w, int *h);            /* window3d: the dots that a full-screen picture has on this screen, 0 in a hidden run */
void pk_add_mode(int w, int h);                 /* one more size that the game may ask for, such as one with the shape of this screen */
u32 pk_reg_number(const char *key, const char *name);      /* registry.c: a number as the game will find it, 0 if it is not there */

/* Declares a DLL, name and argument count once. Dispatch and the log both use it. */
#define API(dll, name, n) \
  static u32 win_##name(C *c); \
  static void win_reg_##name(void) __attribute__((constructor)); \
  static void win_reg_##name(void) { win_add(#dll, #name, n, win_##name); } \
  static u32 win_##name(C *c)
#define A(i) L32(c->r[4] + 4 + 4 * (i))
#endif
