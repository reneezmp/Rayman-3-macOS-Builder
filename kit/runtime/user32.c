/* Windows as records, their messages, keys and mouse. No real macOS window yet. */
#define _DARWIN_C_SOURCE
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <pthread.h>
#include "win.h"
#include "game.h"

static int screen_size(int height) { int w, h, bits; pk_display_mode(&w, &h, &bits); return height ? h : w; }      /* the game may have changed it */
#define SW screen_size(0)
#define SH screen_size(1)
#define TOKEN_RET PK_TOKENS
#define DESKTOP 0x10010u
#define NWIN 16

u32 pk_window_dc(u32 hwnd);                       /* gdi32.c */
void pk_input_mouse(int x, int y);
void pk_input_button(int button, int down);
void pk_input_key(u32 vk, int down, int repeat);

typedef struct { int used; u32 atom, proc, style, extra, hinst; char name[128]; } WClass;
typedef struct {
  int used, x, y, w, h, visible, enabled, maximized, iconic, dirty, erase;
  int ul, ut, ur, ub;                             /* what needs painting, client coordinates */
  u32 hwnd, proc, style, exstyle, menu, parent, hinst, userdata, extra[8];
  WClass *cls; char title[128];
} Window;
static WClass classes[16];
static Window windows[NWIN], desktop;
static u32 focus, active;
static int cursor_count;
static u32 cursor;
static int away, away_told;                       /* another program is in front; what the game was told */

typedef struct { u32 hwnd, msg, wp, lp, time; int x, y; u16 ch; } QMsg;
#define QMAX 512
static QMsg queue[QMAX];
static int queue_n, quit_set;
static u32 quit_code, arrivals, seen;             /* arrivals counts news; seen is what the last look knew */
static pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t queue_cond = PTHREAD_COND_INITIALIZER;
static u32 last_time, last_pos, last_key;
static u16 last_ch;

static u8 key_down[256], key_toggle[256], key_hit[256];
static int mouse_x, mouse_y, mouse_set;

static u32 pos_long(int x, int y) { return (u32)(u16)x | (u32)(u16)y << 16; }
static void mouse_init(void) { if (!mouse_set) { mouse_set = 1; mouse_x = SW / 2; mouse_y = SH / 2; } }
static Window *ensure_desktop(void) {
  if (!desktop.used) { desktop.used = 1; desktop.hwnd = DESKTOP; desktop.visible = desktop.enabled = 1; desktop.style = 0x80000000u; }
  desktop.w = SW; desktop.h = SH;
  return &desktop;
}
static Window *find_window(u32 h) {
  if (h == DESKTOP) return ensure_desktop();
  for (int i = 0; i < NWIN; i++) if (windows[i].used && windows[i].hwnd == h) return &windows[i];
  return 0;
}
u32 pk_main_hwnd(void) {
  for (int i = 0; i < NWIN; i++) if (windows[i].used && windows[i].visible) return windows[i].hwnd;
  return 0;
}

/* The borders of the classic Windows look: caption 19, menu 20, sizing frame 4, fixed frame 3. */
static void frame_of(u32 style, u32 exstyle, int menu, int *l, int *t, int *r, int *b) {
  int e = style & 0x40000u ? 4 : (style & 0x400000u) || (exstyle & 1u) ? 3 : style & 0x800000u ? 1 : 0;
  if (exstyle & 0x200u) e += 2;
  if (exstyle & 0x20000u) e += 1;
  *l = *r = *b = *t = e;
  if ((style & 0xc00000u) == 0xc00000u) *t += 19;
  if (menu) *t += 20;
}
static void client_area(const Window *w, int *x, int *y, int *cw, int *ch) {
  int l = 0, t = 0, r = 0, b = 0;
  if (w != &desktop) frame_of(w->style, w->exstyle, w->menu && !(w->style & 0x40000000u), &l, &t, &r, &b);
  *x = w->x + l; *y = w->y + t;
  *cw = w->w > l + r ? w->w - l - r : 0; *ch = w->h > t + b ? w->h - t - b : 0;
}
static u32 client_size(const Window *w) { int x, y, cw, ch; client_area(w, &x, &y, &cw, &ch); return pos_long(cw, ch); }
static u32 client_pos(const Window *w) { int x, y, cw, ch; client_area(w, &x, &y, &cw, &ch); return pos_long(x, y); }

/* ---- the queue ---- */
static int next_char = -1;
static void news_locked(void) { arrivals++; pthread_cond_broadcast(&queue_cond); }
static u16 key_char(u32 vk) {
  int shift = key_down[0x10], caps = key_toggle[0x14];
  if (key_down[0x11]) return vk >= 'A' && vk <= 'Z' ? (u16)(vk - 'A' + 1) : vk == 0xdb ? 27 : vk == 0xdc ? 28 : vk == 0xdd ? 29 : vk == 0x0d ? 10 : vk == 0x08 ? 127 : vk == 0x20 ? 32 : 0;
  if (vk >= 'A' && vk <= 'Z') return (u16)(shift ^ caps ? vk : vk + 32);
  if (vk >= '0' && vk <= '9') return (u16)(shift ? ")!@#$%^&*("[vk - '0'] : (char)vk);
  if (vk >= 0x60 && vk <= 0x69) return (u16)('0' + vk - 0x60);
  if (vk >= 0x6a && vk <= 0x6f && vk != 0x6c) return (u16)"*+,-./"[vk - 0x6a];
  if (vk >= 0xba && vk <= 0xc0) return (u16)(shift ? ":+<_>?~" : ";=,-./`")[vk - 0xba];
  if (vk >= 0xdb && vk <= 0xde) return (u16)(shift ? "{|}\"" : "[\\]'")[vk - 0xdb];
  return vk == 0x08 || vk == 0x09 || vk == 0x0d || vk == 0x1b || vk == 0x20 ? (u16)vk : 0;
}
static void fill_msg(QMsg *m, u32 hwnd, u32 msg, u32 wp, u32 lp) {
  mouse_init();
  m->hwnd = hwnd; m->msg = msg; m->wp = wp; m->lp = lp; m->time = pk_clock_read(); m->x = mouse_x; m->y = mouse_y;
  m->ch = msg != 0x100 && msg != 0x104 ? 0 : next_char >= 0 && !key_down[0x11] ? (u16)next_char : key_char(wp); next_char = -1;
}
static void post_locked(u32 hwnd, u32 msg, u32 wp, u32 lp) {
  if (msg == 0x12) { quit_set = 1; quit_code = wp; news_locked(); return; }
  if (queue_n == QMAX)                              /* full: an old mouse move is the least loss */
    for (int i = 0; i < queue_n; i++) if (queue[i].msg == 0x200) { memmove(&queue[i], &queue[i + 1], (size_t)(--queue_n - i) * sizeof queue[0]); break; }
  if (queue_n < QMAX) { fill_msg(&queue[queue_n++], hwnd, msg, wp, lp); news_locked(); }
}
void pk_post_message(u32 hwnd, u32 msg, u32 wp, u32 lp) {
  pthread_mutex_lock(&queue_mutex); post_locked(hwnd, msg, wp, lp); pthread_mutex_unlock(&queue_mutex);
}
/* Posted messages first, then quit, then painting. */
static int fetch_locked(QMsg *m, u32 hwnd, u32 lo, u32 hi, int remove) {
  seen = arrivals;
  for (int i = 0; i < queue_n; i++) {
    if (hwnd && (hwnd == 0xffffffffu ? queue[i].hwnd != 0 : queue[i].hwnd != hwnd)) continue;
    if ((lo || hi) && (queue[i].msg < lo || queue[i].msg > hi)) continue;
    *m = queue[i];
    if (remove) memmove(&queue[i], &queue[i + 1], (size_t)(--queue_n - i) * sizeof queue[0]);
    return 1;
  }
  if (quit_set) { fill_msg(m, 0, 0x12, quit_code, 0); if (remove) quit_set = 0; return 1; }
  if ((lo || hi) && (0x0f < lo || 0x0f > hi)) return 0;
  for (int i = 0; i < NWIN; i++) {
    Window *w = &windows[i];
    if (!w->used || !w->visible || w->iconic || !w->dirty || (hwnd && w->hwnd != hwnd)) continue;
    fill_msg(m, w->hwnd, 0x0f, 0, 0); return 1;
  }
  return 0;
}
static void retrieved(u32 out, const QMsg *m, int removed) {
  S32(out, m->hwnd); S32(out + 4, m->msg); S32(out + 8, m->wp); S32(out + 12, m->lp);
  S32(out + 16, m->time); S32(out + 20, (u32)m->x); S32(out + 24, (u32)m->y);
  last_time = m->time; last_pos = pos_long(m->x, m->y);
  if (removed && (m->msg == 0x100 || m->msg == 0x104)) { last_key = m->wp; last_ch = m->ch; }
}
/* Sleeps until something has arrived since `mark`, without the guest's turn and without the queue's lock. */
static void wait_news(u32 mark) {
  void *self = pk_rest_begin();
  pthread_mutex_lock(&queue_mutex);
  while (arrivals == mark) pthread_cond_wait(&queue_cond, &queue_mutex);
  seen = arrivals;
  pthread_mutex_unlock(&queue_mutex);
  pk_rest_end(self);
}

/* ---- painting ---- */
static void invalidate(Window *w, const int *rc, int erase) {
  int x, y, cw, ch; client_area(w, &x, &y, &cw, &ch);
  int l = 0, t = 0, r = cw, b = ch;
  if (rc) { l = rc[0] > 0 ? rc[0] : 0; t = rc[1] > 0 ? rc[1] : 0; r = rc[2] < cw ? rc[2] : cw; b = rc[3] < ch ? rc[3] : ch; }
  if (l >= r || t >= b) return;
  pthread_mutex_lock(&queue_mutex);
  if (!w->dirty) { w->ul = l; w->ut = t; w->ur = r; w->ub = b; }
  else { if (l < w->ul) w->ul = l; if (t < w->ut) w->ut = t; if (r > w->ur) w->ur = r; if (b > w->ub) w->ub = b; }
  w->dirty = 1; w->erase |= erase; news_locked();
  pthread_mutex_unlock(&queue_mutex);
}
static void validate(Window *w) { w->dirty = w->erase = 0; }

/* ---- windows ---- */
static int gstr(u32 p, char *out, size_t n) {
  if (!p) { if (n) out[0] = 0; return 0; }
  size_t i = 0; for (; i + 1 < n; i++) { char c = (char)L8(p + (u32)i); if (!c) break; out[i] = c; }
  out[i] = 0; return 1;
}
static WClass *find_class(const char *name) {
  for (int i = 0; i < 16; i++) if (classes[i].used && !strcasecmp(classes[i].name, name)) return &classes[i];
  return 0;
}
static WClass *class_arg(u32 p) {
  if (p && p < 0x10000u) { for (int i = 0; i < 16; i++) if (classes[i].used && classes[i].atom == p) return &classes[i]; return 0; }
  char name[128]; gstr(p, name, sizeof name); return find_class(name);
}
static u32 send_msg(C *c, u32 hwnd, u32 proc, u32 msg, u32 wp, u32 lp) {
  if (!proc) return 0;
  u32 sp = c->r[4];
  if (sp < 0x10000u + 20u) return 0;
  S32(sp - 4, lp); S32(sp - 8, wp); S32(sp - 12, msg); S32(sp - 16, hwnd); S32(sp - 20, TOKEN_RET);
  c->r[4] = sp - 20;
  pk_call(c, proc);
  u32 r = c->r[0];
  c->r[4] = sp;
  return r;
}
#define SEND(w, msg, wp, lp) send_msg(c, (w)->hwnd, (w)->proc, msg, wp, lp)
static void set_focus(C *c, u32 h) {
  u32 old = focus; if (old == h) return;
  focus = h;
  Window *o = find_window(old), *n = find_window(h);
  if (o) SEND(o, 0x0008, h, 0);
  if (n && focus == h) SEND(n, 0x0007, old, 0);
}
static void activate(C *c, Window *w) {
  if (active == w->hwnd) return;
  active = w->hwnd;
  SEND(w, 0x001c, 1, 0); SEND(w, 0x0006, 1, 0);
  if (w->used && active == w->hwnd) set_focus(c, w->hwnd);
}
/* The player went to another program or came back: tell the game when it looks for messages, as Windows does. */
static void settle(C *c) {
  if (away == away_told) return;
  away_told = away; Window *w = find_window(away ? active : pk_main_hwnd()); if (!w) return;
  if (!away) { activate(c, w); return; }
  active = 0; SEND(w, 0x0006, 0, 0); SEND(w, 0x001c, 0, 0);
  if (w->used) set_focus(c, 0);
}
static void destroy(C *c, Window *w) {
  u32 h = w->hwnd;
  SEND(w, 0x0002, 0, 0); SEND(w, 0x0082, 0, 0);
  w->used = 0;
  if (focus == h) focus = 0;
  if (active == h) active = 0;
  pthread_mutex_lock(&queue_mutex);
  int n = 0; for (int i = 0; i < queue_n; i++) if (queue[i].hwnd != h) queue[n++] = queue[i];
  queue_n = n;
  pthread_mutex_unlock(&queue_mutex);
}
static int show_window(C *c, Window *w, u32 cmd) {
  int old = w->visible, was_max = w->maximized, was_icon = w->iconic, vis = cmd != 0;
  if (cmd == 3) { w->maximized = 1; w->iconic = 0; w->x = w->y = 0; w->w = SW; w->h = SH; }
  else if (cmd == 2 || cmd == 6 || cmd == 7 || cmd == 11) w->iconic = 1;
  else if (cmd == 1 || cmd == 9) w->iconic = 0;
  w->visible = vis;
  if (w->iconic && !was_icon) SEND(w, 0x0005, 1, 0);
  else if (w->maximized && (!was_max || was_icon)) SEND(w, 0x0005, 2, client_size(w));
  else if (was_icon && !w->iconic) SEND(w, 0x0005, 0, client_size(w));
  if (vis != old) SEND(w, 0x0018, (u32)vis, 0);
  if (vis && !w->iconic) {
    if (!old || was_icon || (w->maximized && !was_max)) invalidate(w, 0, 1);
    if (w->used && cmd != 4 && cmd != 8) activate(c, w);
  } else if (!vis && active == w->hwnd) active = 0;
  return old;
}
static void set_pos(C *c, Window *w, int x, int y, int cx, int cy, u32 flags) {
  u32 oldpos = client_pos(w), oldsize = client_size(w);
  if (!(flags & 2)) { w->x = x; w->y = y; }
  if (!(flags & 1)) { w->w = cx; w->h = cy; w->maximized = 0; }
  if ((flags & 0x40) && !w->visible) { w->visible = 1; SEND(w, 0x0018, 1, 0); invalidate(w, 0, 1); if (!(flags & 0x10)) activate(c, w); }
  if ((flags & 0x80) && w->visible) { w->visible = 0; SEND(w, 0x0018, 0, 0); }
  if (client_pos(w) != oldpos) SEND(w, 0x0003, 0, client_pos(w));
  if (client_size(w) != oldsize) { SEND(w, 0x0005, 0, client_size(w)); invalidate(w, 0, 1); }
}
void pk_cover_screen(C *c, u32 hwnd) {
  int w, h, bits; pk_display_mode(&w, &h, &bits);
  Window *f = find_window(hwnd); if (f && f != &desktop) set_pos(c, f, 0, 0, w, h, 0);
}
void pk_mode_changed(C *c, u32 cover) {
  int w, h, bits; pk_display_mode(&w, &h, &bits);
  pk_cover_screen(c, cover);
  for (int i = 0; i < NWIN; i++) if (windows[i].used) SEND(&windows[i], 0x007e, (u32)bits, (u32)h << 16 | (u32)(w & 0xffff));     /* WM_DISPLAYCHANGE */
}

API(user32, LoadIconA, 2) { (void)A(0); (void)A(1); return 0x30001u; }
API(user32, LoadCursorA, 2) { return 0x90000u | (A(1) & 0xffffu); }
API(user32, LoadBitmapA, 2) { (void)A(0); (void)A(1); return 0x0a090001u; }
API(user32, RegisterClassA, 1) {
  u32 p = A(0); if (!p) { pk_last_error = 87; return 0; }
  char name[128] = ""; gstr(L32(p + 36), name, sizeof name);
  WClass *cl = find_class(name);
  if (!cl) for (int i = 0; i < 16; i++) if (!classes[i].used) { cl = &classes[i]; cl->used = 1; cl->atom = 0xc001u + (u32)i; snprintf(cl->name, sizeof cl->name, "%s", name); break; }
  if (!cl) { pk_last_error = 87; return 0; }
  cl->style = L32(p); cl->proc = L32(p + 4); cl->extra = L32(p + 12); cl->hinst = L32(p + 16);
  return cl->atom;
}
API(user32, CreateWindowExA, 12) {
  WClass *cl = class_arg(A(1)); if (!cl) { pk_last_error = 1407; return 0; }
  Window *w = 0; for (int i = 0; i < NWIN; i++) if (!windows[i].used) { w = &windows[i]; break; }
  if (!w) return 0;
  memset(w, 0, sizeof *w); w->used = 1; w->hwnd = 0x20000u + 0x100u * (u32)(w - windows);
  u32 style = A(3);
  w->cls = cl; w->proc = cl->proc; w->exstyle = A(0); w->parent = A(8); w->menu = A(9); w->hinst = A(10);
  w->x = (int)A(4); w->y = (int)A(5); w->w = (int)A(6); w->h = (int)A(7);
  if (A(4) == 0x80000000u) w->x = w->y = 0;
  if (A(6) == 0x80000000u) { w->w = SW * 3 / 4; w->h = SH * 3 / 4; }
  if (!(style & 0xc0000000u)) style |= 0xc00000u;               /* an overlapped window always has a caption */
  w->style = style & ~0x39000000u; w->enabled = !(style & 0x08000000u); w->iconic = (style & 0x20000000u) != 0;
  gstr(A(2), w->title, sizeof w->title);
  u32 cs = pk_guest_alloc(48, 1);
  if (cs) {
    S32(cs + 0, A(11)); S32(cs + 4, A(10)); S32(cs + 8, A(9)); S32(cs + 12, A(8));
    S32(cs + 16, (u32)w->h); S32(cs + 20, (u32)w->w); S32(cs + 24, (u32)w->y); S32(cs + 28, (u32)w->x);
    S32(cs + 32, A(3)); S32(cs + 36, A(2)); S32(cs + 40, A(1)); S32(cs + 44, A(0));
  }
  u32 h = w->hwnd;
  SEND(w, 0x0081, 0, cs);
  u32 created = SEND(w, 0x0001, 0, cs);
  if (cs) pk_guest_free(cs);
  if (created == 0xffffffffu && w->used) destroy(c, w);
  if (!w->used) return 0;
  SEND(w, 0x0005, 0, client_size(w));
  SEND(w, 0x0003, 0, client_pos(w));
  if (style & 0x01000000u) {
    w->maximized = 1; w->x = w->y = 0; w->w = SW; w->h = SH;
    SEND(w, 0x0005, 2, client_size(w));
  }
  if ((style & 0x10000000u) && w->used) {
    w->visible = 1; SEND(w, 0x0018, 1, 0); invalidate(w, 0, 1); activate(c, w);
  }
  return w->used ? h : 0;
}
API(user32, DestroyWindow, 1) {
  Window *w = find_window(A(0)); if (!w || w == &desktop) { pk_last_error = 1400; return 0; }
  destroy(c, w); return 1;
}
API(user32, DefWindowProcA, 4) {
  Window *w = find_window(A(0)); u32 msg = A(1), wp = A(2), lp = A(3);
  switch (msg) {
    case 0x0081u: return 1;                                     /* WM_NCCREATE */
    case 0x0084u: return 1;                                     /* WM_NCHITTEST: HTCLIENT */
    case 0x0010u: if (w && w != &desktop) destroy(c, w); return 0;
    case 0x000fu: if (w) validate(w); return 0;
    case 0x0104u: if (w && wp == 0x73 && (lp & 0x20000000u)) pk_post_message(w->hwnd, 0x0112, 0xf060u, 0); return 0;
    case 0x0112u: if (w && (wp & 0xfff0u) == 0xf060u) SEND(w, 0x0010, 0, 0); return 0;
    default: return 0;
  }
}
API(user32, SendMessageA, 4) {
  Window *w = find_window(A(0)); if (!w) { pk_last_error = 1400; return 0; }
  return SEND(w, A(1), A(2), A(3));
}
API(user32, PostMessageA, 4) {
  u32 h = A(0);
  if (h == 0xffffu) h = pk_main_hwnd();
  else if (h && !find_window(h)) { pk_last_error = 1400; return 0; }
  pk_post_message(h, A(1), A(2), A(3)); return 1;
}
API(user32, FindWindowA, 2) {
  WClass *cl = A(0) ? class_arg(A(0)) : 0; char title[128]; int named = gstr(A(1), title, sizeof title);
  if (!A(0) || cl) for (int i = 0; i < NWIN; i++)
    if (windows[i].used && (!cl || windows[i].cls == cl) && (!named || !strcasecmp(windows[i].title, title))) return windows[i].hwnd;
  return 0;
}
API(user32, SetWindowTextA, 2) {
  Window *w = find_window(A(0)); if (!w) return 0;
  gstr(A(1), w->title, sizeof w->title); return 1;
}
API(user32, ShowWindow, 2) {
  Window *w = find_window(A(0)); if (!w || w == &desktop) return 0;
  return (u32)show_window(c, w, A(1));
}
API(user32, IsIconic, 1) { Window *w = find_window(A(0)); return w && w->iconic; }
API(user32, OpenIcon, 1) {
  Window *w = find_window(A(0)); if (!w || w == &desktop) return 0;
  if (w->iconic) show_window(c, w, 9);
  return 1;
}
API(user32, SetWindowPos, 7) {
  Window *w = find_window(A(0)); if (!w || w == &desktop) return 0;
  set_pos(c, w, (int)A(2), (int)A(3), (int)A(4), (int)A(5), A(6)); return 1;
}
API(user32, MoveWindow, 6) {
  Window *w = find_window(A(0)); if (!w || w == &desktop) return 0;
  set_pos(c, w, (int)A(1), (int)A(2), (int)A(3), (int)A(4), 0x14);
  if (A(5)) invalidate(w, 0, 1);
  return 1;
}
/* The long values of a window; 0 if there is no such one. */
static u32 *window_long(Window *w, int i) {
  switch (i) {
    case -4: return &w->proc;
    case -6: return &w->hinst;
    case -8: return &w->parent;
    case -12: return &w->menu;
    case -16: return &w->style;
    case -20: return &w->exstyle;
    case -21: return &w->userdata;
    default: return i >= 0 && !(i & 3) && i < 32 && w->cls && (u32)i + 4 <= w->cls->extra ? &w->extra[i / 4] : 0;
  }
}
static u32 state_bits(const Window *w) {
  return (w->visible ? 0x10000000u : 0) | (w->iconic ? 0x20000000u : 0) | (w->maximized ? 0x01000000u : 0) | (w->enabled ? 0 : 0x08000000u);
}
API(user32, GetWindowLongA, 2) {
  Window *w = find_window(A(0)); if (!w) { pk_last_error = 1400; return 0; }
  u32 *p = window_long(w, (int)A(1)); if (!p) { pk_last_error = 1413; return 0; }
  return (int)A(1) == -16 ? *p | state_bits(w) : *p;
}
API(user32, SetWindowLongA, 3) {
  Window *w = find_window(A(0)); if (!w) { pk_last_error = 1400; return 0; }
  u32 *p = window_long(w, (int)A(1)), v = A(2); if (!p) { pk_last_error = 1413; return 0; }
  u32 old = *p;
  if ((int)A(1) == -16) {
    old |= state_bits(w);
    w->visible = (v & 0x10000000u) != 0; w->enabled = !(v & 0x08000000u); v &= ~0x39000000u;
  }
  *p = v; pk_last_error = 0; return old;
}
API(user32, GetMenu, 1) { Window *w = find_window(A(0)); return w && !(w->style & 0x40000000u) ? w->menu : 0; }
API(user32, EnableWindow, 2) { Window *w = find_window(A(0)); if (!w) return 0; int old = !w->enabled; w->enabled = A(1) != 0; return (u32)old; }
API(user32, SetFocus, 1) { u32 old = focus; if (!A(0) || find_window(A(0))) set_focus(c, A(0)); return old; }
API(user32, GetFocus, 0) { return focus; }
API(user32, SetForegroundWindow, 1) {
  Window *w = find_window(A(0)); if (!w || w == &desktop) return 0;
  activate(c, w); return 1;
}
API(user32, SetActiveWindow, 1) {
  u32 old = active; Window *w = find_window(A(0));
  if (w && w != &desktop) activate(c, w);
  return old;
}
API(user32, GetActiveWindow, 0) { return active ? active : pk_main_hwnd(); }
API(user32, GetForegroundWindow, 0) { return active ? active : away ? 0x10020u : pk_main_hwnd(); }
API(user32, UpdateWindow, 1) {
  Window *w = find_window(A(0)); if (!w) return 0;
  if (w->dirty && w->visible && !w->iconic) SEND(w, 0x000f, 0, 0);
  return 1;
}
API(user32, InvalidateRect, 3) {
  u32 p = A(1); int rc[4]; if (p) for (int i = 0; i < 4; i++) rc[i] = (int)L32(p + 4u * (u32)i);
  if (!A(0)) { for (int i = 0; i < NWIN; i++) if (windows[i].used) invalidate(&windows[i], 0, 1); return 1; }
  Window *w = find_window(A(0)); if (!w) return 0;
  invalidate(w, p ? rc : 0, A(2) != 0); return 1;
}
API(user32, ValidateRect, 2) { Window *w = find_window(A(0)); if (!w) return 0; validate(w); return 1; }
API(user32, BeginPaint, 2) {
  Window *w = find_window(A(0)); u32 p = A(1); if (!w || !p) return 0;
  u32 dc = pk_window_dc(w->hwnd);
  int erase = w->erase, l = 0, t = 0, r = 0, b = 0;
  if (w->dirty) { l = w->ul; t = w->ut; r = w->ur; b = w->ub; }
  validate(w);
  if (erase && SEND(w, 0x0014, dc, 0)) erase = 0;
  for (int i = 0; i < 16; i++) S32(p + 4u * (u32)i, 0);
  S32(p, dc); S32(p + 4, (u32)erase); S32(p + 8, (u32)l); S32(p + 12, (u32)t); S32(p + 16, (u32)r); S32(p + 20, (u32)b);
  return dc;
}
API(user32, EndPaint, 2) { if (A(1)) pk_dc_release(c, L32(A(1))); return 1; }

static void put_rect(u32 p, int l, int t, int r, int b) { S32(p, (u32)l); S32(p + 4, (u32)t); S32(p + 8, (u32)r); S32(p + 12, (u32)b); }
API(user32, SetRect, 5) { if (!A(0)) return 0; put_rect(A(0), (int)A(1), (int)A(2), (int)A(3), (int)A(4)); return 1; }
API(user32, AdjustWindowRectEx, 4) {
  u32 p = A(0); if (!p) return 0;
  int l, t, r, b; frame_of(A(1), A(3), A(2) != 0, &l, &t, &r, &b);
  put_rect(p, (int)L32(p) - l, (int)L32(p + 4) - t, (int)L32(p + 8) + r, (int)L32(p + 12) + b); return 1;
}
API(user32, GetClientRect, 2) {
  Window *w = find_window(A(0)); if (!w || !A(1)) return 0;
  int x, y, cw, ch; client_area(w, &x, &y, &cw, &ch); put_rect(A(1), 0, 0, cw, ch); return 1;
}
API(user32, GetWindowRect, 2) {
  Window *w = find_window(A(0)); if (!w || !A(1)) return 0;
  put_rect(A(1), w->x, w->y, w->x + w->w, w->y + w->h); return 1;
}
/* There is one screen, number 1. */
API(user32, MonitorFromWindow, 2) { return 1; }
API(user32, GetMonitorInfoA, 2) { u32 p = A(1); if (A(0) != 1 || !p) return 0; put_rect(p + 4, 0, 0, SW, SH); put_rect(p + 20, 0, 0, SW, SH); S32(p + 36, 1); if (L32(p) >= 72) strcpy((char *)M + p + 40, "\\\\.\\DISPLAY1"); return 1; }
static int to_client(u32 h, u32 p, int sign) {
  Window *w = find_window(h); if (!w || !p) return 0;
  int x, y, cw, ch; client_area(w, &x, &y, &cw, &ch);
  S32(p, L32(p) + (u32)(sign * x)); S32(p + 4, L32(p + 4) + (u32)(sign * y)); return 1;
}
API(user32, ClientToScreen, 2) { return (u32)to_client(A(0), A(1), 1); }
API(user32, ScreenToClient, 2) { return (u32)to_client(A(0), A(1), -1); }
API(user32, GetDesktopWindow, 0) { (void)ensure_desktop(); return DESKTOP; }
API(user32, GetTopWindow, 1) { (void)A(0); return 0; }
API(user32, ClipCursor, 1) { return 1; }
API(user32, ShowCursor, 1) { cursor_count += A(0) ? 1 : -1; pk_cursor_changed(); return (u32)cursor_count; }
API(user32, SetCursor, 1) { u32 old = cursor; cursor = A(0); if (old != cursor) pk_cursor_changed(); return old; }
API(user32, PostQuitMessage, 1) { pk_post_message(0, 0x0012, A(0), 0); return 0; }

/* ---- input ---- */
/* DirectInput key numbers, which are scan codes with 0x80 for the extended keys. */
static const u8 vk_digits[10] = {0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A};
static const u8 vk_letters[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
static const u8 vk_fkeys[12] = {0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58};
static u32 vk_to_dik(u32 vk) {
  switch (vk) {
    case 0x08: return 0x0E; case 0x09: return 0x0F; case 0x0D: return 0x1C; case 0x1B: return 0x01; case 0x20: return 0x39;
    case 0x10: return 0x2A; case 0x11: return 0x1D; case 0x12: return 0x38; case 0x14: return 0x3A;
    case 0x21: return 0xC9; case 0x22: return 0xD1; case 0x23: return 0xCF; case 0x24: return 0xC7;
    case 0x25: return 0xCB; case 0x26: return 0xC8; case 0x27: return 0xCD; case 0x28: return 0xD0;
    case 0x2C: return 0xB7; case 0x2D: return 0xD2; case 0x2E: return 0xD3; case 0x2F: return 0x63;
    case 0x90: return 0x45; case 0x91: return 0x46;
    case 0xA0: return 0x2A; case 0xA1: return 0x36; case 0xA2: return 0x1D; case 0xA3: return 0x9D;
    case 0xA4: return 0x38; case 0xA5: return 0xB8;
    case 0xBA: return 0x27; case 0xBB: return 0x0D; case 0xBC: return 0x33; case 0xBD: return 0x0C;
    case 0xBE: return 0x34; case 0xBF: return 0x35; case 0xC0: return 0x29;
    case 0xDB: return 0x1A; case 0xDC: return 0x2B; case 0xDD: return 0x1B; case 0xDE: return 0x28; case 0xE2: return 0x56;
    case 0x6A: return 0x37; case 0x6B: return 0x4E; case 0x6D: return 0x4A; case 0x6E: return 0x53; case 0x6F: return 0xB5;
    case 0x60: return 0x52; case 0x61: return 0x4F; case 0x62: return 0x50; case 0x63: return 0x51;
    case 0x64: return 0x4B; case 0x65: return 0x4C; case 0x66: return 0x4D; case 0x67: return 0x47;
    case 0x68: return 0x48; case 0x69: return 0x49;
    case 0x7C: return 0x64; case 0x7D: return 0x65; case 0x7E: return 0x66;
    default: break;
  }
  if (vk >= 0x30 && vk <= 0x39) return vk_digits[vk - 0x30];
  if (vk >= 0x41 && vk <= 0x5A) return vk_letters[vk - 0x41];
  if (vk >= 0x70 && vk <= 0x7B) return vk_fkeys[vk - 0x70];
  return 0;
}
static void key_set(u32 vk, int down) {
  if (down && !key_down[vk]) { key_toggle[vk] ^= 1; key_hit[vk] = 1; }
  key_down[vk] = down != 0;
}
static u32 mouse_keys(void) {
  return (key_down[1] ? 1u : 0) | (key_down[2] ? 2u : 0) | (key_down[0x10] ? 4u : 0) | (key_down[0x11] ? 8u : 0) | (key_down[4] ? 0x10u : 0);
}
static u32 mouse_lp(const Window *w) {
  int x = 0, y = 0, cw, ch; if (w) client_area(w, &x, &y, &cw, &ch);
  return pos_long(mouse_x - x, mouse_y - y);
}
static void move_locked(void) {
  Window *w = find_window(pk_main_hwnd()); if (!w) return;
  QMsg *last = queue_n ? &queue[queue_n - 1] : 0;
  if (last && last->msg == 0x200 && last->hwnd == w->hwnd) { fill_msg(last, w->hwnd, 0x200, mouse_keys(), mouse_lp(w)); news_locked(); }
  else post_locked(w->hwnd, 0x200, mouse_keys(), mouse_lp(w));
}
/* x and y are places on the screen that the game sees. */
void pk_input_mouse(int x, int y) {
  pthread_mutex_lock(&queue_mutex);
  mouse_init();
  mouse_x = x < 0 ? 0 : x >= SW ? SW - 1 : x; mouse_y = y < 0 ? 0 : y >= SH ? SH - 1 : y;
  move_locked();
  pthread_mutex_unlock(&queue_mutex);
}
void pk_input_button(int button, int down) {
  static int last_button = -1, lx, ly; static u64 last_ns;
  if (button < 0 || button > 2) return;
  static const u8 vk[3] = {1, 2, 4};
  pthread_mutex_lock(&queue_mutex);
  mouse_init();
  key_set(vk[button], down);
  Window *w = find_window(pk_main_hwnd());
  if (w) {
    u32 msg = 0x201u + 3u * (u32)button + (down ? 0u : 1u);
    if (down) {
      u64 now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
      if (w->cls && (w->cls->style & 8) && button == last_button && now - last_ns <= 500000000ull && abs(mouse_x - lx) <= 2 && abs(mouse_y - ly) <= 2) { msg += 2; last_button = -1; }
      else { last_button = button; last_ns = now; lx = mouse_x; ly = mouse_y; }
    }
    post_locked(w->hwnd, msg, mouse_keys(), mouse_lp(w));
  }
  pthread_mutex_unlock(&queue_mutex);
}
void pk_input_text(int ch) { next_char = ch; }     /* what the next key types on the player's keyboard; 0 = nothing */
void pk_input_active(int on) {
  if (!on) for (u32 v = 1; v < 256; v++) if (key_down[v]) { if (v <= 4) { if (v != 3) pk_input_button(v == 4 ? 2 : (int)v - 1, 0); } else if (v < 0x10 || v > 0x12) pk_input_key(v, 0, 0); }
  pthread_mutex_lock(&queue_mutex); away = !on; news_locked(); pthread_mutex_unlock(&queue_mutex);
}
void pk_client_origin(int *x, int *y) { Window *w = find_window(pk_main_hwnd()); int cw, ch; *x = *y = 0; if (w) client_area(w, x, y, &cw, &ch); }
u32 pk_cursor(void) { return cursor_count < 0 ? 0 : cursor; }
void pk_input_key(u32 vk, int down, int repeat) {
  if (!vk || vk > 0xff) return;
  pthread_mutex_lock(&queue_mutex);
  u32 scan = vk_to_dik(vk), generic = vk, side = 0;
  if (vk >= 0xa0 && vk <= 0xa5) { generic = 0x10u + (vk - 0xa0u) / 2; side = vk; }
  else if (vk >= 0x10 && vk <= 0x12) side = 0xa0u + 2 * (vk - 0x10);
  int alt = key_down[0x12], was = key_down[side ? side : vk];
  if (side) { key_set(side, down); key_set(generic, key_down[0xa0 + 2 * (generic - 0x10)] || key_down[0xa1 + 2 * (generic - 0x10)]); }
  else key_set(vk, down);
  alt |= key_down[0x12];
  int sys = (alt && !key_down[0x11]) || generic == 0x79;
  u32 lp = 1u | (scan & 0x7f) << 16 | (scan & 0x80) << 17;
  if (sys && alt) lp |= 0x20000000u;
  if (!down) lp |= 0xc0000000u; else if (repeat || was) lp |= 0x40000000u;
  u32 h = find_window(focus) ? focus : pk_main_hwnd();
  if (h) post_locked(h, (sys ? 0x104u : 0x100u) + (down ? 0u : 1u), generic, lp);
  pthread_mutex_unlock(&queue_mutex);
}
API(user32, GetAsyncKeyState, 1) {
  u32 vk = A(0) & 0xffu, r = (key_down[vk] ? 0x8000u : 0) | key_hit[vk]; key_hit[vk] = 0; return r;
}
API(user32, GetKeyState, 1) { u32 vk = A(0) & 0xffu; return (key_down[vk] ? 0x8000u : 0) | key_toggle[vk]; }
API(user32, GetCursorPos, 1) { u32 p = A(0); mouse_init(); if (p) { S32(p, (u32)mouse_x); S32(p + 4, (u32)mouse_y); } return 1; }
API(user32, mouse_event, 5) { (void)A(0); return 0; }      /* games use it to keep the screen saver away; the Mac's sleep is held off already */
API(user32, SetCursorPos, 2) { pk_input_mouse((int)A(0), (int)A(1)); return 1; }
API(user32, GetClipCursor, 1) { u32 p = A(0); if (p) put_rect(p, 0, 0, SW, SH); return 1; }
API(user32, LoadKeyboardLayoutA, 2) { return 0x04090409u; }
API(user32, GetKeyboardLayoutNameA, 1) { u32 p = A(0); const char *s = "00000409"; if (p) for (int i = 0; i < 9; i++) S8(p + (u32)i, s[i]); return 1; }
API(user32, MapVirtualKeyExA, 3) { return 0; }
API(user32, ToAsciiEx, 6) { u32 p = A(3); if (p) S16(p, 0); return 0; }
API(user32, MessageBoxA, 4) {
  char text[512], title[128]; gstr(A(1), text, sizeof text); gstr(A(2), title, sizeof title);
  fprintf(stderr, "MessageBox: %s: %s\n", title, text);
  static const u8 answer[8] = {1, 1, 3, 6, 6, 2, 2, 1};     /* OK, OK, Abort, Yes, Yes, Cancel: nothing may loop */
  return answer[A(3) & 7u];
}

/* ---- the message loop ---- */
/* Old games look for messages without a pause while they wait for the time to pass, which keeps a processor core busy. A look that finds
   nothing waits 5 ms, unless the game had much to do since the last one. New input ends the wait. */
int pk_show_waits;
static void idle(void) {
  static u64 last; static u32 last_pic; static int was_away; int shown = last_pic != pk_clock_pictures(), gone = away_told | was_away; last_pic = pk_clock_pictures(); was_away = away_told;
  if (pk_clock_fixed()) { if (!shown && !gone) pk_clock_skip(); return; }       /* the player's absence lasts in real time: no reason for the game's to pass */
  if (shown && pk_show_waits) return;
  if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - last < 12000000ull) {
    void *self = pk_rest_begin();
    pthread_mutex_lock(&queue_mutex);
    struct timespec ms = {0, 5000000}; u32 mark = arrivals;
    if (mark == seen) while (arrivals == mark && !pthread_cond_timedwait_relative_np(&queue_cond, &queue_mutex, &ms)) ;
    pthread_mutex_unlock(&queue_mutex);
    pk_rest_end(self);
  }
  last = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}
/* The player wants to leave: the game closes itself. But it can lose its window in a place that does not look for that, such as the loop around a film,
   and play on, deaf. When it still looks for messages a second after its window went, it leaves here. */
static int leaving; static u64 gone_since;
void pk_ask_to_leave(void) { leaving = 1; pk_input_active(1); pk_post_message(pk_main_hwnd(), 0x10, 0, 0); }
static void missed_leaving(void) {
  if (!leaving) return;
  if (pk_main_hwnd()) { gone_since = 0; return; }
  u64 now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); if (!gone_since) gone_since = now;
  if (now - gone_since < 1000000000ull) return;
  pk_diary("the game played on without its window: left"); pk_leave(0);
}
API(user32, PeekMessageA, 5) {
  u32 out = A(0); int remove = A(4) & 1;
  if (!out) { pk_last_error = 87; return 0; }
  missed_leaving(); if (!pk_game.looks || !pk_game.looks(c)) settle(c);
  QMsg m;
  pthread_mutex_lock(&queue_mutex);
  int found = fetch_locked(&m, A(1), A(2), A(3), remove);
  pthread_mutex_unlock(&queue_mutex);
  if (found) retrieved(out, &m, remove); else if (!A(2) && !A(3)) idle();
  return (u32)found;
}
API(user32, GetMessageA, 4) {
  u32 out = A(0), hwnd = A(1), lo = A(2), hi = A(3);
  if (!out) { pk_last_error = 87; return 0xffffffffu; }
  for (;;) {
    if (!pk_game.looks || !pk_game.looks(c)) settle(c);
    QMsg m;
    pthread_mutex_lock(&queue_mutex);
    int found = fetch_locked(&m, hwnd, lo, hi, 1); u32 mark = arrivals;
    pthread_mutex_unlock(&queue_mutex);
    if (found) { retrieved(out, &m, 1); return m.msg != 0x12; }
    wait_news(mark);
  }
}
API(user32, WaitMessage, 0) {
  pthread_mutex_lock(&queue_mutex); u32 mark = seen; pthread_mutex_unlock(&queue_mutex);
  wait_news(mark); return 1;
}
API(user32, GetMessageTime, 0) { return last_time; }
API(user32, GetMessagePos, 0) { return last_pos; }
API(user32, TranslateMessage, 1) {
  u32 p = A(0); if (!p) return 0;
  u32 msg = L32(p + 4), vk = L32(p + 8);
  if (msg < 0x100 || msg > 0x105) return 0;
  if (msg != 0x100 && msg != 0x104) return 1;
  pthread_mutex_lock(&queue_mutex);
  u16 ch = vk == last_key ? last_ch : key_char(vk);
  if (ch && queue_n < QMAX) {                       /* the character comes before the input that waits */
    memmove(&queue[1], &queue[0], (size_t)queue_n * sizeof queue[0]); queue_n++;
    fill_msg(&queue[0], L32(p), msg + 2, ch, L32(p + 12));
    queue[0].time = L32(p + 16); news_locked();
  }
  pthread_mutex_unlock(&queue_mutex);
  return 1;
}
API(user32, DispatchMessageA, 1) {
  u32 p = A(0); if (!p) return 0;
  u32 hwnd = L32(p), msg = L32(p + 4);
  Window *w = find_window(hwnd); if (!w) return 0;
  return send_msg(c, hwnd, w->proc, msg, L32(p + 8), L32(p + 12));
}

API(user32, GetSystemMetrics, 1) {
  switch (A(0)) {
    case 0: case 16: case 78: return (u32)SW;
    case 1: case 79: return (u32)SH;
    case 17: return (u32)(SH - 19);
    case 4: return 19;
    case 5: case 6: return 1;
    case 7: case 8: return 3;
    case 15: return 19;
    case 32: case 33: return 4;
    case 11: case 12: case 13: case 14: return 32;
    case 36: case 37: return 4;
    case 43: return 3;
    case 80: return 1;
    default: return 0;
  }
}
API(user32, SystemParametersInfoA, 4) {
  u32 action = A(0), p = A(2);
  switch (action) {
    case 0x10: if (p) S32(p, 0); return 1;
    case 0x11: case 0x61: return 1;
    case 0x32: case 0x34: case 0x3a: return 1;             /* filter keys, toggle keys, sticky keys: off; the rest of the record stays */
    case 0x33: case 0x35: case 0x3b: return 1;
    case 0x30: if (p) put_rect(p, 0, 0, SW, SH); return 1;
    default: pk_die("SystemParametersInfoA action %x is not written yet", action); return 0;
  }
}

/* The picture of a cursor from the program's own resources, as 0xAARRGGBB. Returns 0 if it is not one of those (then it is the arrow). */
int pk_cursor_picture(u32 h, u32 *out, int max, int *w, int *hh, int *hx, int *hy) {
  u32 n, g; if (h >> 16 != 9 || (h & 0xffffu) >= 0x7f00u || !(g = pk_resource(12, h & 0xffffu, &n)) || n < 20) return 0;
  u32 r = pk_resource(1, L16(g + 18), &n); if (!r || n < 44) return 0;
  *hx = L16(r); *hy = L16(r + 2);
  u32 b = r + 4; int cw = (int)L32(b + 4), ch = (int)L32(b + 8) / 2, bits = L16(b + 14); u32 used = L32(b + 32);
  if (cw < 1 || ch < 1 || cw * ch > max || (bits != 1 && bits != 4 && bits != 8 && bits != 32)) return 0;
  u32 pal = b + L32(b), px = pal + (bits > 8 ? 0 : 4u * (used ? used : 1u << bits)), row = ((u32)(cw * bits) + 31) / 32 * 4, mask = px + row * (u32)ch, mrow = ((u32)cw + 31) / 32 * 4;
  if (mask + mrow * (u32)ch > r + n) return 0;
  for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) {
    u32 up = (u32)(ch - 1 - y), at = px + up * row, c;
    if (bits == 32) c = L32(at + 4 * (u32)x) & 0xffffffu; else c = L32(pal + 4u * (L8(at + (u32)(x * bits / 8)) >> (8 - bits - x * bits % 8) & ((1u << bits) - 1))) & 0xffffffu;
    int clear = L8(mask + up * mrow + (u32)x / 8) >> (7 - x % 8) & 1;
    out[y * cw + x] = clear ? (c ? 0xff000000u : 0) : 0xff000000u | c;       /* "invert the screen" becomes black */
  }
  *w = cw; *hh = ch; return 1;
}
