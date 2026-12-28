/* DirectInput 8: a mouse, a keyboard, and the gamepad. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include "com.h"
#include "game.h"
#include "dinput.h"

static const ComMethod input_methods[] = {
  {"QueryInterface", 3}, {"AddRef", 1}, {"Release", 1}, {"CreateDevice", 4}, {"EnumDevices", 5}, {"GetDeviceStatus", 2}, {"RunControlPanel", 3}, {"Initialize", 3},
  {"FindDevice", 4}, {"EnumDevicesBySemantics", 6}, {"ConfigureDevices", 5} };
static const ComMethod inputdevice_methods[] = {
  {"QueryInterface", 3}, {"AddRef", 1}, {"Release", 1}, {"GetCapabilities", 2}, {"EnumObjects", 4}, {"GetProperty", 3}, {"SetProperty", 3}, {"Acquire", 1},
  {"Unacquire", 1}, {"GetDeviceState", 3}, {"GetDeviceData", 5}, {"SetDataFormat", 2}, {"SetEventNotification", 2}, {"SetCooperativeLevel", 3}, {"GetObjectInfo", 4},
  {"GetDeviceInfo", 2}, {"RunControlPanel", 3}, {"Initialize", 4}, {"CreateEffect", 5}, {"EnumEffects", 4}, {"GetEffectInfo", 3}, {"GetForceFeedbackState", 2},
  {"SendForceFeedbackCommand", 2}, {"EnumCreatedEffectObjects", 4}, {"Escape", 2}, {"Poll", 1}, {"SendDeviceData", 5}, {"EnumEffectsInFile", 5},
  {"WriteEffectToFile", 5}, {"BuildActionMap", 4}, {"SetActionMap", 4}, {"GetImageInfo", 2} };
static u32 input_call(C *c, int k), inputdevice_call(C *c, int k);
static ComKind input_kind = {"Input", input_methods, 11, input_call, 0, 0, 1 + 176, 0, 0};
static ComKind inputdevice_kind = {"InputDevice", inputdevice_methods, 32, inputdevice_call, 0, 0, 1 + 187, 0, 0};

typedef struct { ComHeader h; u32 wide; } Input;                /* wide: the program took the interface whose names are UTF-16 */
typedef struct { ComHeader h; u32 wide, input, type, acquired, instance, sequence, nqueue; u8 last[256]; u16 queue[256]; } InputDevice;      /* queue: key | 0x100 if it went down */
static int xinput(void) { static int is = -1; if (is < 0) { is = 0; for (int i = 0; pk_game.modules[i]; i++) is |= !strncmp(pk_game.modules[i], "xinput", 6); } return is; }

static const u32 pad_guid[4] = {0x52334d50u, 0x4d504431u, 0x1a2b3c4du, 0x5e6f7081u};
static PkPadState pad;
typedef struct { u32 pic; u8 control; double value; } PadEvent;
#define MAX_PAD_EVENTS 4096
static PadEvent pad_events[MAX_PAD_EVENTS];
static u32 n_pad_events;
static int pad_events_read, pad_events_any;

enum { P_A, P_B, P_X, P_Y, P_LB, P_RB, P_LT, P_RT, P_LS, P_RS, P_START, P_BACK,
       P_UP, P_DOWN, P_LEFT, P_RIGHT, P_LX, P_LY, P_RX, P_RY };

static int is_hidden(void) {
  const char *h = getenv("PK_HIDDEN");
  return (h && strcmp(h, "0"));
}
static PkPad set = {.enabled = 1, .menu_swap = 2, .dead_percent = 15}; static int dead = 4915, menu_swapped;
void pk_pad_settings(const PkPad *p) { set = *p; dead = p->dead_percent * 32767 / 100; if (dead < 0 || dead > 30000) dead = 4915; }
/* The style. */
static int style = -1;
static int style_named(const char *s) { return !strncasecmp(s, "nintendo", 8) ? PK_PAD_NINTENDO : !strncasecmp(s, "xbox", 4) ? PK_PAD_XBOX : PK_PAD_AUTOMATIC; }
static void style_file(char *out, size_t n) { snprintf(out, n, "%s/controller.txt", pk_owner_dir); }
int pk_pad_style(void) {
  if (style >= 0) return style;
  const char *e = getenv("PK_PAD_STYLE"); if (e && *e) return style = style_named(e);
  char p[4200], line[32] = ""; style_file(p, sizeof p); FILE *f = pk_owner_dir[0] ? fopen(p, "r") : 0; if (f) { if (!fgets(line, sizeof line, f)) line[0] = 0; fclose(f); }
  return style = style_named(line);
}
void pk_pad_choose(int s) {
  static const char *const word[3] = {"automatic", "nintendo", "xbox"}; if (s < 0 || s > 2) return; style = s;
  char p[4200]; style_file(p, sizeof p); FILE *f = pk_owner_dir[0] ? fopen(p, "w") : 0; if (f) { fprintf(f, "%s\n", word[s]); fclose(f); }
}
int pk_pad_letters(void) { int s = pk_pad_style(); return s == PK_PAD_NINTENDO || (s == PK_PAD_AUTOMATIC && pk_pad_nintendo); }
const char *pk_pad_name(int button) {
  static const char *const names[2][16] = {
    {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "Left Stick", "Right Stick", "Start", "Back", "D-Pad Up", "D-Pad Down", "D-Pad Left", "D-Pad Right"},
    {"B", "A", "Y", "X", "L", "R", "ZL", "ZR", "Left Stick", "Right Stick", "+", "-", "D-Pad Up", "D-Pad Down", "D-Pad Left", "D-Pad Right"} };
  return button < 0 || button > 15 ? "" : names[pk_pad_letters()][button];
}
static int in_use;
int pk_pad_in_use(void) { return in_use; }
static void keys_touched(const u8 *k) { static u8 before[256]; for (int i = 0; i < 256; i++) { if (k[i] & ~before[i] & 0x80) in_use = 0; before[i] = k[i]; } }
static void mouse_touched(const int *moved, const u8 *buttons) { if (abs(moved[0]) + abs(moved[1]) > 7 || moved[2] || buttons[0] | buttons[1] | buttons[2]) in_use = 0; }      /* a push against the table is not playing */
static void pad_touched(void) {
  int far = 12000;
  if (pad.btn || pad.lt > 60 || pad.rt > 60 || abs(pad.lx) > far || abs(pad.ly) > far || abs(pad.rx) > far || abs(pad.ry) > far) in_use = 1;
}
static int pad_control(const char *name) {
  static const struct { const char *name; int control; } t[] = {
    {"A", P_A}, {"B", P_B}, {"X", P_X}, {"Y", P_Y}, {"LB", P_LB}, {"RB", P_RB},
    {"LT", P_LT}, {"RT", P_RT}, {"LS", P_LS}, {"RS", P_RS}, {"Start", P_START}, {"Back", P_BACK},
    {"Up", P_UP}, {"Down", P_DOWN}, {"Left", P_LEFT}, {"Right", P_RIGHT},
    {"lx", P_LX}, {"ly", P_LY}, {"rx", P_RX}, {"ry", P_RY}, {0, 0}
  };
  for (int i = 0; t[i].name; i++) if (!strcasecmp(name, t[i].name)) return t[i].control;
  return -1;
}
static void pad_load_events(void) {
  if (pad_events_read) return;
  pad_events_read = 1;
  const char *p = getenv("PK_KEYS"); if (!p || !*p) return;
  FILE *f = fopen(p, "r"); if (!f) pk_die("cannot open %s", p);
  char line[256];
  while (fgets(line, sizeof line, f)) {
    unsigned pic; char word[32];
    if (sscanf(line, "%u %31s", &pic, word) != 2 || strcasecmp(word, "pad")) continue;
    char name[32]; double val;
    if (sscanf(line, "%u %*31s %31s %lf", &pic, name, &val) != 3)
      pk_die("PK_KEYS: a pad line must be '<picture> pad <name> <value>'");
    int control = pad_control(name);
    if (control < 0) pk_die("PK_KEYS: unknown pad name '%s'", name);
    if (n_pad_events >= MAX_PAD_EVENTS) pk_die("too many PK_KEYS pad lines");
    pad_events[n_pad_events].pic = pic; pad_events[n_pad_events].control = (u8)control;
    pad_events[n_pad_events].value = val; n_pad_events++;
    pad_events_any = 1;
  }
  fclose(f);
}
static int pad_reported(void) {
  pad_load_events();
  if (pad_events_any) return 1;
  if (is_hidden() || pk_clock_fixed()) return 0;
  return set.enabled != 0;
}
static int pad_i16(double v) {
  double n = fabs(v) <= 1.0 ? v * 32767.0 : v;
  if (n < -32768.0) n = -32768.0; if (n > 32767.0) n = 32767.0;
  return (int)lround(n);
}
static int pad_byte(double v) {
  if (v < 0.0) v = 0.0; if (v > 1.0) v = 1.0;
  return (int)lround(v * 255.0);
}
static void pad_apply_events(PkPadState *s) {
  memset(s, 0, sizeof *s);
  u32 upto = pk_clock_pictures() + 1;
  for (u32 i = 0; i < n_pad_events; i++) {
    PadEvent *e = &pad_events[i]; if (e->pic > upto) continue;
    u32 bit = 0;
    switch (e->control) {
      case P_A: bit = 0x1000; break; case P_B: bit = 0x2000; break; case P_X: bit = 0x4000; break; case P_Y: bit = 0x8000; break;
      case P_LB: bit = 0x0100; break; case P_RB: bit = 0x0200; break; case P_LS: bit = 0x0040; break; case P_RS: bit = 0x0080; break;
      case P_START: bit = 0x0010; break; case P_BACK: bit = 0x0020; break;
      case P_UP: bit = 0x0001; break; case P_DOWN: bit = 0x0002; break; case P_LEFT: bit = 0x0004; break; case P_RIGHT: bit = 0x0008; break;
    }
    if (bit) { if (e->value != 0.0) s->btn |= (u16)bit; else s->btn &= (u16)~bit; continue; }
    switch (e->control) {
      case P_LT: s->lt = (u8)pad_byte(e->value); break;
      case P_RT: s->rt = (u8)pad_byte(e->value); break;
      case P_LX: s->lx = (i16)pad_i16(e->value); break; case P_LY: s->ly = (i16)pad_i16(e->value); break;
      case P_RX: s->rx = (i16)pad_i16(e->value); break; case P_RY: s->ry = (i16)pad_i16(e->value); break;
    }
  }
}
/* Actions go by the place of a button, so that jumping is the lower one on every controller. In menus, players with Nintendo's letters confirm with A, on the right, and go back with B.
   PkPad.in_menu tells whether one is open. The change waits until both buttons are up: the press that closes a menu must not become a roll. */
static void pad_menu(void) {
  int want = set.in_menu && set.in_menu() && (set.menu_swap == 1 || (set.menu_swap == 2 && pk_pad_letters()));
  if (want != menu_swapped && !(pad.btn & 0x3000)) menu_swapped = want;
}
static void pad_poll_raw(void) {
  pad_load_events();
  if (pad_events_any) { pad_apply_events(&pad); return; }
  if (is_hidden() || pk_clock_fixed()) { memset(&pad, 0, sizeof pad); return; }
  if (!set.enabled || !pk_window_active()) { memset(&pad, 0, sizeof pad); return; }
  if (!pk_pad_read(&pad)) memset(&pad, 0, sizeof pad);
}
static void pad_poll(void) { pad_poll_raw(); pad_touched(); pad_menu(); }
static int pad_down(int i) {
  static const u16 mask[10] = {0x1000, 0x2000, 0x4000, 0x8000, 0x0100, 0x0200, 0, 0, 0x0040, 0x0080};
  if (i < 2 && ((set.swap_ab != 0) ^ menu_swapped)) i ^= 1; else if (i > 1 && i < 4 && set.swap_xy) i ^= 1;
  if (i == 6) return pad.lt > 60;
  if (i == 7) return pad.rt > 60;
  return (pad.btn & mask[i]) != 0;
}
static int pad_axis(int v, int inv) {
  int s = v < 0 ? -1 : 1; v *= s; if (v > 32767) v = 32767; if (v <= dead) return 32767;
  v = (v - dead) * 32767 / (32767 - dead); if (v > 32767) v = 32767;
  return 32767 + (inv ? -s : s) * v;
}
/* For what games take from the keyboard only, such as their menus: a button also presses a key (PkPad.keys). */
static void pad_inject(u8 *k) {
  static const u16 fixed[6] = {0x0001, 0x0002, 0x0004, 0x0008, 0x0010, 0x0020}; static const u8 button[4] = {0, 1, 4, 5};
  int menu = set.in_menu && set.in_menu();
  for (int i = 0; i < 10; i++) {
    if (!(i < 6 ? (pad.btn & fixed[i]) != 0 : pad_down(button[i - 6]))) continue;
    if (set.keys[i]) k[set.keys[i]] = 0x80; if (menu && set.menu_keys[i]) k[set.menu_keys[i]] = 0x80;
  }
}
static u32 call_guest(C *c, u32 target, u32 a0, u32 a1) {
  u32 keep[8]; memcpy(keep, c->r, sizeof keep);
  u32 sp = c->r[4], q = sp - 12;
  S32(q, 0x7f000000u); S32(q + 4, a0); S32(q + 8, a1); c->r[4] = q;
  pk_call(c, target); u32 r = c->r[0];
  memcpy(c->r, keep, sizeof keep);
  return r;
}
static void guid11(u32 p, const u32 *q) {
  S32(p, q[0]); S16(p + 4, q[1]); S16(p + 6, q[2]); for (int i = 0; i < 8; i++) S8(p + 8 + (u32)i, q[3] >> (8 * i));
}
/* A name in a structure: letters of one byte, or of two for the UTF-16 interface. */
static void put_name(u32 p, const char *s, int wide) { for (u32 i = 0; s[i]; i++) if (wide) S16(p + 2 * i, (u8)s[i]); else S8(p + i, (u8)s[i]); }
static void instance_names(u32 p, const char *s, int wide) { put_name(p + 40, s, wide); put_name(p + (wide ? 560 : 300), s, wide); }
static u32 instance_size(int wide) { return wide ? 1100 : 580; }
static int wide_guid(u32 p) { return p && L32(p) == 0xbf798031u; }      /* IID_IDirectInput8W; ...30 is the one with bytes */
static u32 device_instance(u32 p, int type, int wide) {
  memset(M + p, 0, instance_size(wide)); S32(p, instance_size(wide));
  S32(p + 4, type == 0 ? 0x6f1d2b60u : 0x6f1d2b61u);
  S16(p + 8, 0x11cf); S16(p + 10, 0xd5a0);
  static const u8 d4[8] = {0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0, 0};
  for (int i = 0; i < 8; i++) S8(p + 12 + (u32)i, d4[i]);
  S32(p + 36, type == 0 ? 0x12u : 0x13u);
  instance_names(p, type == 0 ? "Mouse" : "Keyboard", wide);
  return p;
}
static void pad_instance(u32 p, int wide) {
  memset(M + p, 0, instance_size(wide)); S32(p, instance_size(wide));
  for (int i = 0; i < 4; i++) { S32(p + 4 + 4u * (u32)i, pad_guid[i]); S32(p + 20 + 4u * (u32)i, pad_guid[i]); }
  S32(p + 36, 0x215);
  instance_names(p, "Gamepad", wide);
}
static int same_guid(u32 p, const u32 *g) { return p && L32(p) == g[0] && L32(p + 4) == g[1] && L32(p + 8) == g[2] && L32(p + 12) == g[3]; }
API(dinput8, DirectInput8Create, 5) {
  u32 out = A(3); if (!out) return 0x80070057u;
  u32 o = com_new(&input_kind, (u32)sizeof(Input)); if (!o) return 0x8007000eu;
  ((Input *)(M + o))->wide = (u32)wide_guid(A(2)); S32(out, o); return 0;
}
/* CoCreateInstance finds DirectInput by its number. */
static int com_dinput(u32 guid, u32 as, u32 out) {
  static const u32 id[4] = {0x25e609e4u, 0x11cfb259u, 0x4544c7bfu, 0x00005453u}; if (!same_guid(guid, id)) return 0;
  u32 o = com_new(&input_kind, (u32)sizeof(Input)); if (!o) pk_die("out of guest memory"); ((Input *)(M + o))->wide = (u32)wide_guid(as); S32(out, o); return 1;
}
static void __attribute__((constructor)) com_known(void) { pk_com_maker(com_dinput); }
/* What a keyboard and a mouse have, for EnumObjects: place in the data, kind, name. */
static const char *const key_names[256] = {
  [1] = "Esc", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "-", "=", "Backspace", "Tab", "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "[", "]", "Enter", "Ctrl", "A", "S", "D", "F", "G", "H", "J", "K", "L", ";", "'", "`",
  "Shift", "\\", "Z", "X", "C", "V", "B", "N", "M", ",", ".", "/", "Right Shift", "Num *", "Alt", "Space", "Caps Lock", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "Num Lock", "Scroll Lock",
  "Num 7", "Num 8", "Num 9", "Num -", "Num 4", "Num 5", "Num 6", "Num +", "Num 1", "Num 2", "Num 3", "Num 0", "Num Del", [0x56] = "\\", [0x57] = "F11", "F12", [0x64] = "F13", "F14", "F15",
  [0x9c] = "Num Enter", "Right Ctrl", [0xb5] = "Num /", [0xb7] = "Prnt Scrn", "Right Alt", [0xc5] = "Pause", [0xc7] = "Home", "Up", "Page Up", [0xcb] = "Left", [0xcd] = "Right", [0xcf] = "End", "Down", "Page Down", "Insert", "Delete" };
static u32 enum_objects(C *c, u32 type, u32 cb, u32 user, u32 want, int wide) {
  u32 size = wide ? 576 : 316;
  static const char *const mouse[11] = {"X-axis", "Y-axis", "Wheel", "Button 0", "Button 1", "Button 2", "Button 3", "Button 4", "Button 5", "Button 6", "Button 7"};
  if (type == 2) pk_die("EnumObjects of a controller is not written yet");
  u32 p = pk_guest_alloc(size, 1); if (!p) return 0x8007000eu;
  static const u32 rest[3] = {0x11cfc9f3u, 0x4544c7bfu, 0x00005453u};      /* GUID_XAxis and its brothers begin with A36D02E0, E1, E2; a button is F0, a key 55728220 */
  for (u32 i = 0; i < (type ? 256u : 11u); i++) {
    const char *name = type ? key_names[i] : mouse[i]; u32 what = type || i > 2 ? 4 : 1; if (!name || (want && !(what & want))) continue;
    memset(M + p, 0, size); S32(p, size); S32(p + 4, type ? 0x55728220u : i > 2 ? 0xa36d02f0u : 0xa36d02e0u + i); S32(p + 8, type ? 0x11cfd33cu : rest[0]); S32(p + 12, rest[1]); S32(p + 16, rest[2]);
    S32(p + 20, type ? i : i > 2 ? 9 + i : 4 * i); S32(p + 24, what | (type ? i : i > 2 ? i - 3 : i) << 8); put_name(p + 32, name, wide);
    if (!call_guest(c, cb, p, user)) break;
  }
  pk_guest_free(p); return 0;
}
/* The keys that changed since the last time, one after the other, the way DirectInput hands them over. */
static u32 device_data(C *c, InputDevice *d) {
  u32 size = A(1), out = A(2), count = A(3), peek = A(4) & 1; if (!count || d->type != 1) { if (count) S32(count, 0); return 0; }
  u8 now[256]; pk_keyboard_copy(now, 256); keys_touched(now); pad_poll(); pad_inject(now);
  for (u32 i = 0; i < 256; i++) if ((now[i] ^ d->last[i]) & 0x80 && d->nqueue < 256) { d->queue[d->nqueue++] = (u16)(i | (now[i] & 0x80 ? 0x100 : 0)); d->last[i] = now[i]; }
  u32 n = L32(count) < d->nqueue ? L32(count) : d->nqueue;
  if (out) for (u32 i = 0; i < n; i++) { u32 q = out + i * size; S32(q, d->queue[i] & 0xff); S32(q + 4, d->queue[i] >> 8 ? 0x80 : 0); S32(q + 8, pk_clock_ms()); S32(q + 12, ++d->sequence); if (size >= 20) S32(q + 16, 0); }
  if (!peek) { d->nqueue -= n; memmove(d->queue, d->queue + n, d->nqueue * 2); }
  S32(count, n); return 0;
}
/* ---- XInput: the same controller, as programs of 2006 and later ask for it ---- */
static u32 pad_state(u32 i, u32 p) {
  static PkPadState before; static u32 packet;
  if (i || !pad_reported()) return 1167;                            /* ERROR_DEVICE_NOT_CONNECTED */
  pad_poll(); if (!p) return 0; if (memcmp(&before, &pad, sizeof pad)) { before = pad; packet++; }
  u32 b = pad.btn & 0x3ff; for (int k = 0; k < 4; k++) if (pad_down(k)) b |= 0x1000u << k;
  S32(p, packet); S16(p + 4, b); S8(p + 6, pad.lt); S8(p + 7, pad.rt); S16(p + 8, pad.lx); S16(p + 10, pad.ly); S16(p + 12, set.invert_x ? ~pad.rx : pad.rx); S16(p + 14, set.invert_y ? ~pad.ry : pad.ry); return 0;
}
static u32 pad_shake(u32 i, u32 p) { if (i || !pad_reported()) return 1167; if (p && !is_hidden()) pk_pad_rumble(L16(p) / 65535.0, L16(p + 2) / 65535.0); return 0; }
API(xinput9_1_0, XInputGetState, 2) { return pad_state(A(0), A(1)); }
API(xinput9_1_0, XInputSetState, 2) { return pad_shake(A(0), A(1)); }
static u32 input_call(C *c, int k) {
  if (k < 3) return com_basic(c, &input_kind, k);
  switch (k) {
    case 3: {                                                       /* CreateDevice */
      u32 guid = A(1), out = A(2); if (!guid || !out) return 0x80070057u;
      int type = same_guid(guid, pad_guid) ? 2 : L32(guid) == 0x6f1d2b61u ? 1 : 0;
      u32 o = com_new(&inputdevice_kind, (u32)sizeof(InputDevice)); if (!o) return 0x8007000eu;
      InputDevice *d = (InputDevice *)(M + o); d->input = A(0); d->type = (u32)type; d->wide = ((Input *)(M + A(0)))->wide;
      S32(out, o); return 0;
    }
    case 4: {                                                       /* EnumDevices */
      u32 cls = A(1), cb = A(2), user = A(3); if (!cb) return 0;
      int wide = (int)((Input *)(M + A(0)))->wide; u32 buf = pk_guest_alloc(instance_size(wide), 0); if (!buf) return 0x8007000eu;
      int stop = 0;
      if ((cls == 0 || cls == 2) && !stop) { device_instance(buf, 0, wide); stop = !call_guest(c, cb, buf, user); }
      if ((cls == 0 || cls == 3) && !stop) { device_instance(buf, 1, wide); stop = !call_guest(c, cb, buf, user); }
      if ((cls == 0 || cls == 4) && !stop && !xinput() && pad_reported()) { pad_instance(buf, wide); stop = !call_guest(c, cb, buf, user); }
      pk_guest_free(buf); return 0;
    }
    case 7: return 0;                                               /* Initialize */
    default: pk_die("DirectInput method %s is not written yet", input_methods[k].name); return 0;
  }
}
static u32 inputdevice_call(C *c, int k) {
  if (k < 3) return com_basic(c, &inputdevice_kind, k);
  u32 obj = A(0); InputDevice *d = (InputDevice *)(M + obj);
  switch (k) {
    case 3: {                                                       /* GetCapabilities */
      u32 p = A(1); if (!p) return 0;
      static const u32 mouse[11] = {0x2c, 5, 0x212, 3, 5, 0, 0, 0, 0x40, 0x40, 0};
      static const u32 kbd[11] = {0x2c, 5, 0x413, 0, 0x72, 0, 0, 0, 0x40, 0x40, 0};
      static const u32 padcaps[11] = {0x2c, 5, 0x215, 4, 10, 0, 0, 0, 0x40, 0x40, 0};
      const u32 *v = d->type == 2 ? padcaps : d->type ? kbd : mouse;
      for (int i = 0; i < 11; i++) S32(p + 4u * (u32)i, v[i]);
      return 0;
    }
    case 4: return enum_objects(c, d->type, A(1), A(2), A(3), (int)d->wide);      /* EnumObjects */
    case 10: return device_data(c, d);                              /* GetDeviceData */
    case 5: {                                                       /* GetProperty */
      u32 id = A(1), p = A(2); if (!p) return 0x80070057u;
      if (d->type == 2) {
        if (id != 4) return 0x80004001u;
        u32 how = L32(p + 12), object = L32(p + 8);
        if (how == 1 && object != 0 && object != 4 && object != 8 && object != 20) return 0x80070002u;
        S32(p + 16, 0); S32(p + 20, 65534); return 0;
      }
      S32(p + 16, 0x80000000u); S32(p + 20, 0x7fffffffu); return 0;
    }
    case 6: return 0;                                              /* SetProperty */
    case 7: if (!d->acquired) { d->acquired = 1; return 0; } return 1; /* Acquire */
    case 8: d->acquired = 0; return 1;                              /* Unacquire */
    case 9: {                                                       /* GetDeviceState */
      u32 n = A(1), p = A(2);
      if (d->type == 2) {
        if (n < 0x50) return 0x80070057u;
        if (!p) return 0x80070057u;
        memset(M + p, 0, n);
        pad_poll();
        for (int i = 0; i < 6; i++) S32(p + 4u * (u32)i, 32767);
        S32(p, (u32)pad_axis(pad.lx, 0)); S32(p + 4, (u32)pad_axis(pad.ly, 1));
        S32(p + 8, (u32)pad_axis(pad.rx, set.invert_x)); S32(p + 20, (u32)pad_axis(pad.ry, !set.invert_y));
        S32(p + 24, 32767); S32(p + 28, 32767);
        for (int i = 8; i < 12; i++) S32(p + 4u * (u32)i, 0xffffffffu);
        for (int i = 0; i < 10; i++) if (set.map[i] > 0 && set.map[i] <= 10 && pad_down(i)) S8(p + 48u + (u32)(set.map[i] - 1), 0x80);
        return 0;
      }
      if (p) {
        if (d->type == 1) {
          pk_keyboard_copy(M + p, n);
          if (n == 256) { keys_touched(M + p); pad_poll(); pad_inject(M + p); }
        } else {                                                    /* the mouse: right, down, wheel, then the buttons */
          int moved[3]; u8 buttons[8]; memset(M + p, 0, n); if (n < 16) return 0x80070057u;
          pk_mouse_want(1); pk_mouse_read(moved, buttons); mouse_touched(moved, buttons); for (int i = 0; i < 3; i++) S32(p + 4u * (u32)i, (u32)moved[i]); memcpy(M + p + 12, buttons, n < 20 ? 4 : 8);
        }
      }
      return 0;
    }
    case 11: return 0;                                              /* SetDataFormat */
    case 12: return 0;                                              /* SetEventNotification */
    case 13: return 0;                                              /* SetCooperativeLevel */
    case 25: return 0;                                              /* Poll */
    default: pk_die("DirectInput method %s is not written yet", inputdevice_methods[k].name); return 0;
  }
}
