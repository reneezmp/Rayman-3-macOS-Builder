/* A window record and the messages the start-up expects. No real macOS window yet. */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <pthread.h>
#include "win.h"
#include "trophies.h"

#define TOKEN_RET 0x7f000000u

typedef struct { int used; u32 atom, proc; char name[128]; } WClass;
typedef struct { int used, x, y, w, h, cw, ch, style, visible, enabled, maximized; u32 hwnd, proc, cs; char title[128]; } Window;
static WClass classes[16];
static Window windows[16], desktop;
static int desktop_ready;
static Window *ensure_desktop(void) {
  if (!desktop_ready) { memset(&desktop, 0, sizeof desktop); desktop.used = 1; desktop.hwnd = 0x10010u; desktop.w = desktop.cw = 2940; desktop.h = desktop.ch = 1912; desktop.visible = desktop.enabled = 1; desktop_ready = 1; }
  return &desktop;
}
static u32 focus;
static int cursor_count;

typedef struct { u32 hwnd, msg, wp, lp; } QMsg;
#define QMAX 256
static QMsg queue[QMAX];
static int queue_n;
static pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
void r3_post_message(u32 hwnd, u32 msg, u32 wp, u32 lp) {
  pthread_mutex_lock(&queue_mutex);
  if (queue_n < QMAX) { queue[queue_n].hwnd = hwnd; queue[queue_n].msg = msg; queue[queue_n].wp = wp; queue[queue_n].lp = lp; queue_n++; }
  pthread_mutex_unlock(&queue_mutex);
}
u32 r3_main_hwnd(void) {
  for (int i = 0; i < 16; i++) if (windows[i].used && windows[i].visible) return windows[i].hwnd;
  return 0;
}

static int gstr(u32 p, char *out, size_t n) {
  if (!p) { if (n) out[0] = 0; return 0; }
  size_t i = 0; for (; i + 1 < n; i++) { char c = (char)L8(p + (u32)i); if (!c) break; out[i] = c; }
  out[i] = 0; return 1;
}
static WClass *find_class(const char *name) {
  for (int i = 0; i < 16; i++) if (classes[i].used && !strcasecmp(classes[i].name, name)) return &classes[i];
  return 0;
}
static Window *find_window(u32 h) {
  if (h == 0x10010u) return ensure_desktop();
  for (int i = 0; i < 16; i++) if (windows[i].used && windows[i].hwnd == h) return &windows[i];
  return 0;
}
static u32 send_msg(C *c, u32 hwnd, u32 proc, u32 msg, u32 wp, u32 lp) {
  if (!proc) return 0;
  u32 sp = c->r[4];
  if (sp < 0x10000u + 20u) return 0;
  S32(sp - 4, lp); S32(sp - 8, wp); S32(sp - 12, msg); S32(sp - 16, hwnd); S32(sp - 20, TOKEN_RET);
  c->r[4] = sp - 20;
  r3_call(c, proc);
  u32 r = c->r[0];
  c->r[4] = sp;
  return r;
}
API(user32, LoadIconA, 2) { (void)A(0); (void)A(1); return 0x30001u; }
API(user32, LoadCursorA, 2) { (void)A(0); (void)A(1); return 0x20001u; }
API(user32, LoadBitmapA, 2) { (void)A(0); (void)A(1); return 0x0a090001u; }
API(user32, RegisterClassA, 1) {
  u32 p = A(0); if (!p) { r3_last_error = 87; return 0; }
  char name[128] = ""; gstr(L32(p + 36), name, sizeof name);
  WClass *cl = find_class(name);
  if (!cl) for (int i = 0; i < 16; i++) if (!classes[i].used) { cl = &classes[i]; cl->used = 1; cl->atom = 0xc001u + (u32)i; snprintf(cl->name, sizeof cl->name, "%s", name); break; }
  if (!cl) { r3_last_error = 87; return 0; }
  cl->proc = L32(p + 4);
  return cl->atom;
}
API(user32, CreateWindowExA, 12) {
  char name[128], title[128]; gstr(A(1), name, sizeof name); gstr(A(2), title, sizeof title);
  WClass *cl = find_class(name); if (!cl) { r3_last_error = 1407; return 0; }
  Window *w = 0; for (int i = 0; i < 16; i++) if (!windows[i].used) { w = &windows[i]; break; }
  if (!w) return 0;
  memset(w, 0, sizeof *w); w->used = 1; w->hwnd = 0x20000u + 0x100u * (u32)(w - windows);
  w->proc = cl->proc; w->style = (int)A(3); w->x = (int)A(4); w->y = (int)A(5); w->w = (int)A(6); w->h = (int)A(7);
  w->cw = w->w; w->ch = w->h; w->visible = (A(3) & 0x10000000u) != 0; w->enabled = 1; snprintf(w->title, sizeof w->title, "%s", title);
  u32 cs = r3_guest_alloc(48, 1);
  if (cs) {
    S32(cs + 0, A(11)); S32(cs + 4, A(10)); S32(cs + 8, A(9)); S32(cs + 12, A(8));
    S32(cs + 16, A(7)); S32(cs + 20, A(6)); S32(cs + 24, A(5)); S32(cs + 28, A(4));
    S32(cs + 32, A(3)); S32(cs + 36, A(2)); S32(cs + 40, A(1)); S32(cs + 44, A(0));
  }
  w->cs = cs;
  send_msg(c, w->hwnd, w->proc, 0x0081, 0, cs);
  send_msg(c, w->hwnd, w->proc, 0x0001, 0, cs);
  send_msg(c, w->hwnd, w->proc, 0x0005, 0, ((u32)(u16)w->h << 16) | (u32)(u16)w->w);
  if (w->style & 0x01000000) {
    w->w = w->cw = 2940; w->h = w->ch = 1912; w->maximized = 1;
    send_msg(c, w->hwnd, w->proc, 0x0005, 2, (1912u << 16) | 2940u);
  }
  send_msg(c, w->hwnd, w->proc, 0x0018, w->visible ? 1 : 0, 0);
  send_msg(c, w->hwnd, w->proc, 0x001c, 1, 0);
  send_msg(c, w->hwnd, w->proc, 0x0006, 1, 0);
  send_msg(c, w->hwnd, w->proc, 0x0007, 0, 0);
  return w->hwnd;
}
API(user32, DefWindowProcA, 4) {
  switch (A(1)) {
    case 0x0081u: return 1;                       /* WM_NCCREATE */
    case 0x0010u:                                 /* WM_CLOSE */
    case 0x0002u: r3_post_message(0, 0x0012, 0, 0); return 0;  /* WM_QUIT */
    default: return 0;
  }
}
API(user32, SetWindowTextA, 2) {
  Window *w = find_window(A(0)); if (!w) return 0;
  char t[128]; gstr(A(1), t, sizeof t); snprintf(w->title, sizeof w->title, "%s", t); return 1;
}
API(user32, ShowWindow, 2) {
  Window *w = find_window(A(0)); if (!w) return 0; int old = w->visible; u32 cmd = A(1); w->visible = cmd != 0;
  if (cmd == 3 || cmd == 11) {
    if (!w->maximized) { w->w = w->cw = 2940; w->h = w->ch = 1912; w->maximized = 1;
      send_msg(c, w->hwnd, w->proc, 0x0005, 2, (1912u << 16) | 2940u); }
  }
  send_msg(c, w->hwnd, w->proc, 0x0018, w->visible ? 1 : 0, 0);
  return (u32)old;
}
API(user32, SetWindowPos, 7) {
  Window *w = find_window(A(0)); if (!w) return 0; u32 flags = A(6); int oldx = w->x, oldy = w->y, oldw = w->w, oldh = w->h;
  if (!(flags & 2)) { w->x = (int)A(2); w->y = (int)A(3); }
  if (!(flags & 1)) { w->w = w->cw = (int)A(4); w->h = w->ch = (int)A(5); w->maximized = 0; }
  if (flags & 0x40) { w->visible = 1; send_msg(c, w->hwnd, w->proc, 0x0018, 1, 0); }
  if (w->x != oldx || w->y != oldy) send_msg(c, w->hwnd, w->proc, 0x0003, 0, ((u32)(u16)w->y << 16) | (u32)(u16)w->x);
  if (w->w != oldw || w->h != oldh) send_msg(c, w->hwnd, w->proc, 0x0005, 0, ((u32)(u16)w->h << 16) | (u32)(u16)w->w);
  return 1;
}
API(user32, EnableWindow, 2) { Window *w = find_window(A(0)); if (!w) return 0; int old = w->enabled; w->enabled = A(1) != 0; return (u32)old; }
API(user32, SetFocus, 1) { u32 old = focus; focus = A(0); return old; }
API(user32, UpdateWindow, 1) { Window *w = find_window(A(0)); if (!w) return 0; send_msg(c, w->hwnd, w->proc, 0x000f, 0, 0); return 1; }
API(user32, SetForegroundWindow, 1) { return 1; }
API(user32, GetFocus, 0) { return focus; }
API(user32, GetClientRect, 2) { Window *w = find_window(A(0)); if (!w || !A(1)) return 0; S32(A(1), 0); S32(A(1) + 4, 0); S32(A(1) + 8, (u32)w->cw); S32(A(1) + 12, (u32)w->ch); return 1; }
API(user32, GetWindowRect, 2) {
  Window *w = find_window(A(0)); if (!w || !A(1)) return 0;
  S32(A(1), (u32)w->x); S32(A(1) + 4, (u32)w->y); S32(A(1) + 8, (u32)(w->x + w->w)); S32(A(1) + 12, (u32)(w->y + w->h)); return 1;
}
API(user32, ClipCursor, 1) { return 1; }
API(user32, ShowCursor, 1) { cursor_count += A(0) ? 1 : -1; return (u32)cursor_count; }
API(user32, PostQuitMessage, 1) { r3_post_message(0, 0x0012, A(0), 0); return 0; }
API(user32, GetDesktopWindow, 0) { (void)ensure_desktop(); return 0x10010u; }
API(user32, GetTopWindow, 1) { (void)A(0); return 0; }
API(user32, GetActiveWindow, 0) { return r3_main_hwnd(); }
API(user32, MoveWindow, 6) {
  Window *w = find_window(A(0)); if (!w) return 0; int oldx = w->x, oldy = w->y, oldw = w->w, oldh = w->h;
  w->x = (int)A(1); w->y = (int)A(2); w->w = w->cw = (int)A(3); w->h = w->ch = (int)A(4); w->maximized = 0;
  if (w->x != oldx || w->y != oldy) send_msg(c, w->hwnd, w->proc, 0x0003, 0, ((u32)(u16)w->y << 16) | (u32)(u16)w->x);
  if (w->w != oldw || w->h != oldh) send_msg(c, w->hwnd, w->proc, 0x0005, 0, ((u32)(u16)w->h << 16) | (u32)(u16)w->w);
  return 1;
}
static const u8 vk_digits[10] = {0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A};
static const u8 vk_letters[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
static const u8 vk_fkeys[12] = {0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58};
static u32 vk_to_dik(u32 vk) {
  switch (vk) {
    case 0x08: return 0x0E; case 0x09: return 0x0F; case 0x0D: return 0x1C; case 0x1B: return 0x01; case 0x20: return 0x39;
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
static int vk_is_down(u32 vk) {
  if (vk == 0x10) return r3_key_down(0x2A) || r3_key_down(0x36);
  if (vk == 0x11) return r3_key_down(0x1D) || r3_key_down(0x9D);
  if (vk == 0x12) return r3_key_down(0x38) || r3_key_down(0xB8);
  u32 d = vk_to_dik(vk);
  return d ? r3_key_down(d) : 0;
}
API(user32, GetAsyncKeyState, 1) { return vk_is_down(A(0)) ? 0x8000u : 0; }
API(user32, GetDC, 1) { return 0x1200u; }
API(user32, ReleaseDC, 2) { return 1; }
API(user32, BeginPaint, 2) { u32 p = A(1); if (p) for (int i = 0; i < 16; i++) S32(p + 4 * i, 0); return 0x1200u; }
API(user32, EndPaint, 2) { return 1; }
API(user32, DrawTextA, 5) { return 0; }
API(user32, GetKeyState, 1) { return vk_is_down(A(0)) ? 0x8000u : 0; }
API(user32, SetCursor, 1) { return 0; }
API(user32, SetCursorPos, 2) { return 1; }
API(user32, GetCursorPos, 1) { u32 p = A(0); if (p) { S32(p, 0); S32(p + 4, 0); } return 1; }
API(user32, GetClipCursor, 1) { u32 p = A(0); if (p) { S32(p, 0); S32(p + 4, 0); S32(p + 8, 2940); S32(p + 12, 1912); } return 1; }
API(user32, LoadKeyboardLayoutA, 2) { return 0x04090409u; }
API(user32, GetKeyboardLayoutNameA, 1) { u32 p = A(0); const char *s = "00000409"; if (p) for (int i = 0; i < 9; i++) S8(p + (u32)i, s[i]); return 1; }
API(user32, MapVirtualKeyExA, 3) { return 0; }
API(user32, ToAsciiEx, 6) { u32 p = A(3); if (p) S16(p, 0); return 0; }
API(user32, MessageBoxA, 4) { return 1; }
/* R3_FOCUS_PUMP=<n>,<m>: the window loses the focus when the game looks for messages for the n-th time, and has it back m looks later.
   Exact, unlike a delay in seconds: every possible moment can be tried. */
static void focus_pump_test(void) {
  static int at = -1, gap = 1; static u32 looks, last;
  if (at < 0) { const char *e = getenv("R3_FOCUS_PUMP"); at = 0; if (e) sscanf(e, "%d,%d", &at, &gap); }
  if (!at) return;
  looks++;
  if (L32(0x83be0c) != last) { last = L32(0x83be0c); fprintf(stderr, "look %u: loading picture %08x\n", looks, last); }
  if (looks == (u32)at) { r3_post_message(r3_main_hwnd(), 6, 0, 0); r3_post_message(r3_main_hwnd(), 0x1c, 0, 0); r3_post_message(r3_main_hwnd(), 8, 0, 0); }
  if (looks == (u32)(at + gap)) { r3_post_message(r3_main_hwnd(), 6, 1, 0); r3_post_message(r3_main_hwnd(), 0x1c, 1, 0); r3_post_message(r3_main_hwnd(), 7, 0, 0); }
}
/* The game must not hear that its window lost or got back the focus while it loads a level or fades a loading picture in or out.
   When the focus comes back it makes its device anew and throws the loading picture away, and the loading code then follows the
   empty pointer (seen once in play: SIGBUS at guest 0, called from 0x4faab0). The messages stay in the queue until the game's
   main loop or a video looks for them. All looks come from the function at 0x402560; what matters is who called that. */
static u32 message_from(C *c) {
  u32 ret = L32(c->r[4]);
  if (ret == 0x402579) return L32(c->r[4] + 0x38);        /* return address, 5 arguments, edi, 28 bytes of locals */
  if (ret == 0x4025a9) return L32(c->r[4] + 0x44);        /* the same with ebx, ebp and esi saved too */
  return 0;
}
static int loading_look(u32 from) {
  return from == 0x4fa67a || from == 0x4fae76 || from == 0x47bf3a || from == 0x47bc44;
}
API(user32, PeekMessageA, 5) {
  u32 out = A(0), hwnd = A(1), lo = A(2), hi = A(3), remove = A(4);
  u32 from = message_from(c);
  int loading = loading_look(from);
  r3_trophies_context(from == 0x4011ff ? 0 : loading ? 1 : from == 0x4427d5 ? 2 : 3);
  focus_pump_test();
  if (!out) { r3_last_error = 87; return 0; }
  pthread_mutex_lock(&queue_mutex);
  int found = -1;
  for (int i = 0; i < queue_n; i++) {
    if (hwnd && queue[i].hwnd != hwnd) continue;
    if ((lo || hi) && (queue[i].msg < lo || queue[i].msg > hi)) continue;
    if (loading && (queue[i].msg == 0x0006 || queue[i].msg == 0x0007 || queue[i].msg == 0x0008 || queue[i].msg == 0x001c)) continue;
    found = i; break;
  }
  QMsg m;
  if (found >= 0) {
    m = queue[found];
    if (remove & 1) { memmove(&queue[found], &queue[found + 1], (size_t)(queue_n - found - 1) * sizeof queue[0]); queue_n--; }
  }
  pthread_mutex_unlock(&queue_mutex);
  if (found < 0) return 0;
  for (int i = 0; i < 7; i++) S32(out + 4u * (u32)i, 0);
  S32(out, m.hwnd); S32(out + 4, m.msg); S32(out + 8, m.wp); S32(out + 12, m.lp);
  return 1;
}
API(user32, TranslateMessage, 1) { return 0; }
API(user32, DispatchMessageA, 1) {
  u32 p = A(0); if (!p) return 0;
  u32 hwnd = L32(p), msg = L32(p + 4);
  if (msg == 0x0012) return 0;
  Window *w = find_window(hwnd); if (!w) return 0;
  return send_msg(c, hwnd, w->proc, msg, L32(p + 8), L32(p + 12));
}
API(user32, GetSystemMetrics, 1) {
  switch (A(0)) { case 0: return 2940; case 1: return 1912; case 78: case 79: return 2940; default: return 0; }
}
API(user32, SystemParametersInfoA, 4) {
  u32 action = A(0), p = A(2);
  switch (action) {
    case 0x10: if (p) S32(p, 0); return 1;
    case 0x11: case 0x61: return 1;
    case 0x30: if (p) { S32(p, 0); S32(p + 4, 0); S32(p + 8, 2940); S32(p + 12, 1912); } return 1;
    default: r3_die("SystemParametersInfoA action %x is not written yet", action); return 0;
  }
}
