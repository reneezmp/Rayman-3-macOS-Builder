/* Looking on without a person: PK_SHOTS=<folder> writes every PK_SHOT_EVERY-th picture (default 1) there as a BMP file.
 * PK_INPUT="60 click 320 240; +500 text Amenhotep; +100 key 13; +2000 shot city" plays the mouse and keys.
 * Each command is <when> <what> <values>. <when> is a picture number, or +<milliseconds> after the command before it ended.
 * move x y, click x y, right x y, double x y, down x y, up x y, drag x0 y0 x1 y1 (left button held on the way),
 * key vk, keydown vk, keyup vk (Windows key numbers), hold vk ms, text word (_ is a space),
 * shot name (writes PK_SHOTS/name.bmp: the last picture shown), quit (ends the program at once),
 * zoom percent (as with the menu; 0 = the usual size), pinch percent (one step of two fingers on the trackpad; 0 = they are lifted), pan dx dy (two fingers move the view),
 * shape w h (as if the window had this size),
 * away and back (another program comes in front, and the game again),
 * close (asks the game to leave, like Cmd-Q).
 * The commands are played by their own thread, which starts with the first picture: a still game shows no new ones. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include "gfx.h"
#include "game.h"
#ifdef PK_NO_WINDOW                               /* the tests have none */
int pk_stop_window(const char *folder, const char *file) { (void)folder; (void)file; return 0; }
void pk_show_mode(int w, int h, int bits) { (void)w; (void)h; (void)bits; }
void pk_cursor_changed(void) {}
void pk_window_zoom(double by, int pinching) { pk_game.zoom(by, pinching); }
void pk_view_spot(double at[2], double on[2]) { at[0] = at[1] = on[0] = on[1] = 0.5; }
PkLayer pk_view;
void pk_window_open(void) {} void pk_window_run(void) {}
void pk_window_show(const PkPicture *p) { (void)p; }
#endif
static u32 part(u32 v, u32 mask) { return mask ? (u32)((u64)(v & mask) * 255 / mask) : 0; }
static void shot(const char *name);
/* A button or key that is down comes up again after `keep` milliseconds: the game must have time to see it. */
static void play(u32 now) {
  static const char *s; static int up_button = -1, stage; static u32 up_key, keep, shift; static u64 gap, since, done;
  static char what[16], arg[64]; static int v[4], typed, started; static u32 when; static int relative, held;
  u64 ms = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000;
  if (!s) { s = getenv("PK_INPUT"); if (!s) s = ""; done = ms; }
  if (held) {
    if (ms - since < keep) return;
    if (up_button >= 0) pk_input_button(up_button, 0);
    if (up_key) pk_input_key(up_key, 0, 0);
    if (shift) pk_input_key(0x10, 0, 0);
    up_button = -1; up_key = shift = 0; held = 0; gap = ms + 50; done = ms; return;
  }
  if (ms < gap) return;                                         /* a rest after the last one */
  if (!started) {
    char w[24]; int n = 0, k;
    if (sscanf(s, " %23s %15s%n", w, what, &n) != 2) return;
    { char *e = strchr(what, ';'); if (e) *e = 0; }              /* "quit;" */
    s += n; relative = w[0] == '+'; when = (u32)atoi(w + relative);
    int need = !strcmp(what, "drag") ? 4 : !strcmp(what, "key") || !strcmp(what, "keydown") || !strcmp(what, "keyup") || !strcmp(what, "zoom") || !strcmp(what, "pinch") ? 1 : !strcmp(what, "text") || !strcmp(what, "shot") || !strcmp(what, "quit") || !strcmp(what, "close") || !strcmp(what, "away") || !strcmp(what, "back") ? 0 : 2;
    for (k = 0; k < need; k++) { if (sscanf(s, "%d%n", &v[k], &n) != 1) pk_die("PK_INPUT: %s misses a value", what); s += n; }
    if (!strcmp(what, "text") || !strcmp(what, "shot")) { if (sscanf(s, " %63[^; ]%n", arg, &n) != 1) pk_die("PK_INPUT: %s misses a word", what); s += n; }
    while (*s == ' ' || *s == ';') s++;
    started = 1; typed = stage = 0;
  }
  if (!typed && !stage && (relative ? ms - done < when : now < when)) return;
  keep = 100;
  if (!strcmp(what, "move")) pk_input_mouse(v[0], v[1]);
  else if (!strcmp(what, "click") || !strcmp(what, "right") || !strcmp(what, "double")) {
    /* the pointer arrives a moment before the button, as with a real mouse: the game looks at what is under it */
    if (!stage) { pk_input_mouse(v[0], v[1]); stage = 1; gap = ms + 100; return; }
    up_button = what[0] == 'r'; pk_input_button(up_button, 1); held = 1;
    if (what[0] == 'd' && stage == 1) { stage = 2; since = ms; return; }
  }
  else if (!strcmp(what, "down")) {
    if (!stage) { pk_input_mouse(v[0], v[1]); stage = 1; gap = ms + 100; return; }
    pk_input_button(0, 1);
  }
  else if (!strcmp(what, "up")) { pk_input_mouse(v[0], v[1]); pk_input_button(0, 0); }
  else if (!strcmp(what, "drag")) {
    if (stage == 0) pk_input_mouse(v[0], v[1]);
    else if (stage == 1) pk_input_button(0, 1);
    else if (stage <= 9) pk_input_mouse(v[0] + (v[2] - v[0]) * (stage - 1) / 8, v[1] + (v[3] - v[1]) * (stage - 1) / 8);
    else pk_input_button(0, 0);
    if (stage++ <= 9) { gap = ms + (stage == 1 ? 100 : 50); return; }
  }
  else if (!strcmp(what, "key")) { up_key = (u32)v[0]; pk_input_key(up_key, 1, 0); held = 1; }
  else if (!strcmp(what, "hold")) { up_key = (u32)v[0]; pk_input_key(up_key, 1, 0); held = 1; keep = (u32)v[1]; }
  else if (!strcmp(what, "keydown")) pk_input_key((u32)v[0], 1, 0);
  else if (!strcmp(what, "keyup")) pk_input_key((u32)v[0], 0, 0);
  else if (!strcmp(what, "text")) {
    char ch = arg[typed++];
    u32 vk = ch == '_' ? 0x20 : ch >= 'a' && ch <= 'z' ? (u32)ch - 32 : (u32)ch;
    if (ch & 0x80) { vk = 0xba; pk_input_text((unsigned char)ch); }                   /* a letter with an accent, as one byte */
    if (ch >= 'A' && ch <= 'Z') { shift = 1; pk_input_key(0x10, 1, 0); }
    up_key = vk; pk_input_key(vk, 1, 0); held = 1;
    if (!arg[typed]) started = 0;
    since = ms; return;
  }
  else if (!strcmp(what, "shot")) shot(arg);
  else if (!strcmp(what, "zoom")) { if (pk_game.zoom) pk_window_zoom(v[0] / 100.0, 0); }
  else if (!strcmp(what, "pinch")) { if (pk_game.zoom) pk_window_zoom(v[0] ? v[0] / 100.0 : 1, v[0] != 0); }
  else if (!strcmp(what, "pan")) { if (pk_game.pan) pk_game.pan(v[0], v[1]); }
  else if (!strcmp(what, "shape")) { if (pk_game.shape) pk_game.shape(v[0], v[1]); }
  else if (!strcmp(what, "away")) pk_input_active(0);
  else if (!strcmp(what, "back")) pk_input_active(1);
  else if (!strcmp(what, "quit")) exit(0);
  else if (!strcmp(what, "close")) pk_ask_to_leave();
  else pk_die("PK_INPUT: what is %s?", what);
  started = 0; since = ms; done = ms; gap = ms + 30;
}
static void write_bmp(const PkPicture *p, const char *name) {
  FILE *f = fopen(name, "wb"); if (!f) pk_die("cannot write %s", name);
  u32 n = (u32)(p->w * p->h * 4), h[13] = {n + 54, 0, 54, 40, (u32)p->w, (u32)-p->h, 32u << 16 | 1, 0, n, 0, 0, 0, 0};
  fwrite("BM", 1, 2, f); fwrite(h, 4, 13, f);
  for (int y = 0; y < p->h; y++) {
    const u8 *s = p->pixels + (long)y * p->pitch;
    for (int x = 0; x < p->w; x++) {
      u32 v, c;
      if (p->bits == 8) c = p->palette ? p->palette[s[x]] : s[x] * 0x10101u;
      else { v = p->bits == 16 ? ((const u16 *)s)[x] : ((const u32 *)s)[x]; c = part(v, p->red) << 16 | part(v, p->green) << 8 | part(v, p->blue); }
      fwrite(&c, 4, 1, f);
    }
  }
  fclose(f);
}
static pthread_mutex_t last_mutex = PTHREAD_MUTEX_INITIALIZER;
static PkPicture last_picture; static u8 *last_pixels; static u32 last_palette[256];
static void keep_picture(const PkPicture *p) {
  pthread_mutex_lock(&last_mutex);
  size_t row = (size_t)p->w * (size_t)p->bits / 8;
  last_pixels = realloc(last_pixels, row * (size_t)p->h); if (!last_pixels) pk_die("out of memory for a picture");
  for (int y = 0; y < p->h; y++) memcpy(last_pixels + row * (size_t)y, p->pixels + (long)y * p->pitch, row);
  last_picture = *p; last_picture.pixels = last_pixels; last_picture.pitch = (int)row;
  if (p->palette) { memcpy(last_palette, p->palette, sizeof last_palette); last_picture.palette = last_palette; }
  pthread_mutex_unlock(&last_mutex);
}
static void shot(const char *name) {
  const char *dir = getenv("PK_SHOTS"); if (!dir) return;
  char path[4096]; snprintf(path, sizeof path, "%s/%s.bmp", dir, name);
  pthread_mutex_lock(&last_mutex); write_bmp(&last_picture, path); pthread_mutex_unlock(&last_mutex);
}
static void *player(void *arg) { for (;;) { play(pk_clock_pictures()); usleep(5000); } return arg; }
void pk_show(const PkPicture *p) {
  static int playing;
  pk_window_show(p);
  if (getenv("PK_INPUT")) { keep_picture(p); if (!playing) { playing = 1; pthread_t t; pthread_create(&t, 0, player, 0); } }
  static int every = -1, count; static const char *dir;
  if (every < 0) { const char *e = getenv("PK_SHOT_EVERY"); every = e ? atoi(e) : 1; if (every < 1) every = 1; dir = getenv("PK_SHOTS"); }
  if (!dir || count++ % every) return;
  u64 sum = 14695981039346656037ull; static u64 last;                /* the same picture again is not written again */
  for (int y = 0; y < p->h; y++) for (int x = 0; x + 1 < p->w * p->bits / 8; x += 2) sum = (sum ^ *(const u16 *)(p->pixels + (long)y * p->pitch + x)) * 1099511628211ull;
  if (p->bits == 8 && p->palette) for (int i = 0; i < 256; i++) sum = (sum ^ p->palette[i]) * 1099511628211ull;
  if (sum == last) return;
  last = sum;
  char name[4096]; snprintf(name, sizeof name, "%s/%06d.bmp", dir, count);
  write_bmp(p, name);
}
