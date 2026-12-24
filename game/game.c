/* What the kit must know about Rayman 3, and our own changes to it. */
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "game.h"
#include "win.h"
#include "gfx.h"
#include "d3d8.h"
#include "dinput.h"
#include "rayman.h"

static const char *const modules[] = {"advapi32", "binkw32", "d3d8", "dinput8", "dsound", "gdi32", "kernel32", "shell32", "shlwapi", "user32", "winmm", "dpnhpast", 0};
static const PkReg registry[] = {
  {"software\\ubi soft\\rayman 3", "CompleteInstall", 0, 1}, {"software\\ubi soft\\rayman 3", "InstallDir", "C:\\Rayman3", 0}, {"software\\microsoft\\direct3d", "", "", 0}, {0} };

/* ---- the videos: the game's own Bink library, translated like the game itself ---- */
extern const PkEntry bink_table[]; extern const int bink_table_n;
static PkLibrary libs[] = {{"binkw32.dll", bink_table, &bink_table_n}, {0}};
static int story;                    /* the video that runs tells the story: it fills the picture's width */
static u32 real_open;
static void guest_text(u32 a, char *out, size_t n) { size_t i = 0; if (a) for (; i + 1 < n && L8(a + (u32)i); i++) out[i] = (char)L8(a + (u32)i); out[i] = 0; }
static int story_video(const char *name) {
  const char *base = name; for (const char *p = name; *p; p++) if (*p == '\\' || *p == '/') base = p + 1;
  static const char *list[] = {"intro.bik", "outro.bik", "ubi.bik", "trailer.bik", "menu10.bik", "menu20.bik", "menu30.bik", "kna60.bik", "mount4x.bik", "fact22.bik", "swamp51.bik", 0};
  for (int i = 0; list[i]; i++) if (!strcasecmp(base, list[i])) return 1;
  return 0;
}
/* BinkOpen looks at the sound track that the game chose before (its language) only with the flag 0x4000. */
API(rayman, BinkOpen, 2) {
  char name[4096], host[4096], h[0x2c]; guest_text(A(0), name, sizeof name); story = story_video(name);
  FILE *f = pk_host_path(name, host, sizeof host) ? 0 : fopen(host, "rb"); u32 flags = A(1);
  if (f && fread(h, 1, sizeof h, f) == sizeof h && !memcmp(h, "BIKi", 4)) {
    if (pk_app_mode) game_trophies_video(name);
    u32 tracks, want = L32(0x3003a03c); memcpy(&tracks, h + 0x28, 4);
    if (tracks > 1 && want >= 1 && want <= tracks) flags |= 0x4000;
  }
  if (f) fclose(f);
  u32 sp = c->r[4]; S32(sp - 4, flags); S32(sp - 8, A(0)); S32(sp - 12, PK_TOKENS); c->r[4] = sp - 12;
  pk_call(c, real_open); c->r[4] = sp; return c->r[0];
}
/* PK_NOVIDEO=1, for the checks: no video library. A video is its width, its height and two black pictures. */
static u32 bink_open(C *c) {
  char path[4096], host[4096]; guest_text(A(0), path, sizeof path);
  if (pk_host_path(path, host, sizeof host)) return 0;
  int fd = open(host, O_RDONLY); if (fd < 0) return 0;
  u8 h[44]; ssize_t got = read(fd, h, sizeof h); close(fd); if (got < 28) return 0;
  u32 width, height; memcpy(&width, h + 20, 4); memcpy(&height, h + 24, 4);
  u32 b = pk_guest_alloc(16, 0); if (!b) return 0;
  S32(b, width); S32(b + 4, height); S32(b + 8, 2); S32(b + 12, 1);
  return b;
}
static u32 bink_copy(C *c) {
  u32 b = A(0), dest = A(1), pitch = A(2); if (!b || !dest) return 0;
  u32 height = L32(b + 4);
  for (u32 y = 0; y < height; y++) memset(M + dest + y * pitch, 0, pitch);
  return 0;
}
static u32 bink_next(C *c) { u32 b = A(0); if (b) S32(b + 12, L32(b + 12) + 1); return 0; }
static u32 bink_goto(C *c) { u32 b = A(0); if (b) S32(b + 12, A(1) ? A(1) : 1); return 0; }
static u32 bink_zero(C *c) { (void)c; return 0; }
static void no_videos(void) {
  libs[0] = (PkLibrary){0};
  win_add("binkw32", "_BinkSetVolume@8", 2, bink_zero);
  win_add("binkw32", "_BinkSetSoundTrack@4", 1, bink_zero);
  win_add("binkw32", "_BinkWait@4", 1, bink_zero);
  win_add("binkw32", "_BinkClose@4", 1, bink_zero);
  win_add("binkw32", "_BinkOpenDirectSound@4", 1, bink_zero);
  win_add("binkw32", "_BinkOpen@8", 2, bink_open);
  win_add("binkw32", "_BinkSetIOSize@4", 1, bink_zero);
  win_add("binkw32", "_BinkCopyToBuffer@28", 7, bink_copy);
  win_add("binkw32", "_BinkNextFrame@4", 1, bink_next);
  win_add("binkw32", "_BinkDoFrame@4", 1, bink_zero);
  win_add("binkw32", "_BinkSetSoundSystem@8", 2, bink_zero);
  win_add("binkw32", "_BinkGetRealtime@12", 3, bink_zero);
  win_add("binkw32", "_BinkGoto@12", 3, bink_goto);
  win_add("binkw32", "_BinkService@4", 1, bink_zero);
  win_add("binkw32", "_BinkSetSoundOnOff@8", 2, bink_zero);
}

/* The game's camera-plane builder at 0x47c340: after it, widen the two side planes of a camera. */
void r3_after_47c340(C *c) {
  u32 cam = L32(c->r[4] + 12);
  pk_call(c, 0x47c340);
  if (getenv("PK_NOCULL") || !pk_display_wide() || !cam || L32(cam) != 0x67) return;
  double k = pk_display_k(); if (k == 1.0) return;
  static const u32 offs[2] = {0x23u * 4u, 0x27u * 4u};
  for (int i = 0; i < 2; i++) {
    u32 a = cam + offs[i]; float x, y, z; memcpy(&x, M + a, 4); memcpy(&y, M + a + 4, 4); memcpy(&z, M + a + 8, 4);
    z = (float)(z / k); double n = sqrt((double)x * x + (double)y * y + (double)z * z); if (n > 0) { x = (float)(x / n); y = (float)(y / n); z = (float)(z / n); }
    memcpy(M + a, &x, 4); memcpy(M + a + 4, &y, 4); memcpy(M + a + 8, &z, 4);
  }
}
/* The game's video draw at 0x4854f0: while a story video plays, its frame is zoomed to the target's width. */
void r3_draw_video(C *c) {
  int zoom = pk_display_wide() && story;
  if (zoom) gfx_video_draw(1);
  pk_call(c, 0x4854f0);
  if (zoom) gfx_video_draw(0);
}

/* ---- the picture ---- */
/* The game's speed limiter (0x46fed0) never runs more than 1.2 times as fast as the slowest of the last 59 pictures, so one hiccup costs a second of
   smoothness. Our window waits for the screen anyway. This fills its list with the screen's 60 per second, which leaves a limit of 72.
   Not with the fixed clock: the checks compare with the original. */
static void forget_slow_pictures(void) {
  if (pk_clock_fixed()) return;
  for (u32 i = 0; i < 59; i++) S32(0x5e6b30 + 4 * i, L32(0x5e6b2c));
}
/* For tests: PK_LEVEL="<picture> <level>" goes to any level, for example "700 sea_10". */
static void test_level(C *c) {
  static int read_it; static u32 at; static char name[30];
  if (!read_it) {
    const char *p = getenv("PK_LEVEL"); read_it = 1;
    if (p && *p && sscanf(p, "%u %29s", &at, name) != 2) pk_die("PK_LEVEL must be '<picture> <level>'");
  }
  if (at && pk_clock_pictures() == at) {                          /* call 0x4450c0(name, 0), as the game's own scripts do */
    C save = *c; u32 p = pk_guest_alloc(32, 1); if (!p) pk_die("out of guest memory");
    memcpy(M + p, name, strlen(name) + 1);
    c->r[4] -= 4; S32(c->r[4], 0); c->r[4] -= 4; S32(c->r[4], p); c->r[4] -= 4; S32(c->r[4], c->ra);
    pk_call(c, 0x4450c0); pk_guest_free(p); *c = save;
  }
}
static void picture(C *c) { forget_slow_pictures(); test_level(c); }

/* ---- the window's messages ---- */
/* PK_FOCUS_PUMP=<n>,<m>: the window loses the focus when the game looks for messages for the n-th time, and has it back m looks later.
   Exact, unlike a delay in seconds: every possible moment can be tried. */
static void focus_pump_test(void) {
  static int at = -1, gap = 1; static u32 count, last;
  if (at < 0) { const char *e = getenv("PK_FOCUS_PUMP"); at = 0; if (e) sscanf(e, "%d,%d", &at, &gap); }
  if (!at) return;
  count++;
  if (L32(0x83be0c) != last) { last = L32(0x83be0c); fprintf(stderr, "look %u: loading picture %08x\n", count, last); }
  if (count == (u32)at) pk_input_active(0);
  if (count == (u32)(at + gap)) pk_input_active(1);
}
/* The game must not hear that its window lost or got back the focus while it loads a level or fades a loading picture in or out.
   When the focus comes back it makes its device anew and throws the loading picture away, and the loading code then follows the
   empty pointer (seen once in play: SIGBUS at guest 0, called from 0x4faab0). It hears of it when its main loop or a video looks.
   All looks come from the function at 0x402560; what matters is who called that. */
static int looks(C *c) {
  u32 sp = c->r[4], ret = L32(sp), from = ret == 0x402579 ? L32(sp + 0x38) /* return address, 5 arguments, edi, 28 bytes of locals */ : ret == 0x4025a9 ? L32(sp + 0x44) /* ebx, ebp, esi too */ : 0;
  int loading = from == 0x4fa67a || from == 0x4fae76 || from == 0x47bf3a || from == 0x47bc44;
  game_trophies_context(from == 0x4011ff ? 0 : loading ? 1 : from == 0x4427d5 ? 2 : 3);
  focus_pump_test(); return loading;
}

/* ---- files and settings ---- */
static char level[256];
static void opened(const char *path) {
  const char *b = strrchr(path, '\\'); b = b ? b + 1 : path; const char *e = strrchr(b, '.');
  if (!e || strcasecmp(e, ".lvl") || !strcasecmp(b, "fix.lvl") || !strcasecmp(b, "transit.lvl")) return;
  snprintf(level, sizeof level, "%s", b); if (pk_app_mode) game_trophies_level(level);
}
static const char *where(void) { static char s[300]; snprintf(s, sizeof s, "level: %s", level[0] ? level : "(none)"); return s; }

static const char default_display[] =
  "; Rayman 3 first-start defaults. Import Saves copies the old play folder's display.ini over this file.\n"
  "; Rayman 3 display settings\n"
  "[Display]\n"
  "; 1 = fill the screen (true widescreen), 0 = original 4:3 with black sides\n"
  "Widescreen=1\n"
  "; native, or a height such as 1440, 1080, 900\n"
  "Resolution=native\n"
  "; 1 = wait for the screen, 0 = do not wait\n"
  "VSync=1\n"
  "; 1 = show trophy notifications and play their chime, 0 = neither\n"
  "TrophyNotifications=1\n";
static const char default_controller[] =
  "; Rayman 3 first-start defaults. Import Saves copies the old play folder's controller.ini over this file.\n"
  "; Controller settings for Rayman 3. Kept in the Library/Application Support/Rayman 3 folder.\n"
  "[Controller]\n"
  "; 1 = use a controller, 0 = keyboard only\n"
  "Enabled=1\n"
  "; 1 = swap A/B and X/Y by place, 0 = no\n"
  "SwapAB=0\n"
  "SwapXY=0\n"
  "; Menu buttons: 0 = Xbox layout, 1 = Nintendo layout (A right confirms, B below goes back), 2 = automatic\n"
  "MenuSwapAB=2\n"
  "; 1 = invert the camera's X axis, 0 = normal\n"
  "InvertCameraX=0\n"
  "; 1 = invert the camera's Y axis, 0 = normal\n"
  "InvertCameraY=0\n"
  "; Dead zone as a percentage of the stick's range\n"
  "DeadzonePercent=15\n"
  "; Game actions: 1=look mode  2=life bar/funny face  3=jump/helico\n"
  ";               4=shoot      5=roll                6=lock on     0=nothing\n"
  "; A button\n"
  "A=3\n"
  "; B button\n"
  "B=5\n"
  "; X button\n"
  "X=4\n"
  "; Y button\n"
  "Y=1\n"
  "; left shoulder\n"
  "LB=0\n"
  "; right shoulder\n"
  "RB=6\n"
  "; left trigger\n"
  "LT=2\n"
  "; right trigger\n"
  "RT=6\n"
  "; left stick click\n"
  "LS=0\n"
  "; right stick click\n"
  "RS=0\n"
  "; Fixed: A=Enter, B=Backspace, LB/RB=left/right Ctrl, d-pad=arrows, Start/+=ESC, Back/-=F1\n";

void game_display_reload(void) {
  pk_display_settings(pk_ini_int(DISPLAY_INI, "Display", "Widescreen", 1), pk_ini_int(DISPLAY_INI, "Display", "Resolution", 0), pk_ini_int(DISPLAY_INI, "Display", "VSync", 1));
}
static int pad_number(const char *key, int usual) { return pk_ini_int(CONTROLLER_INI, "Controller", key, usual); }
static int in_menu(void) { return L32(0x5e693c) != 0; }
void game_pad_reload(void) {
  PkPad p = {.enabled = pad_number("Enabled", 1), .swap_ab = pad_number("SwapAB", 0), .swap_xy = pad_number("SwapXY", 0), .invert_x = pad_number("InvertCameraX", 0),
    .invert_y = pad_number("InvertCameraY", 0), .dead_percent = pad_number("DeadzonePercent", 15), .menu_swap = pad_number("MenuSwapAB", 2), .in_menu = in_menu,
    .keys = {0xc8, 0xd0, 0xcb, 0xcd, 0x01, 0x3b, 0x1c, 0x0e, 0x1d, 0x9d}};      /* the arrows, Esc, F1, Enter, Backspace, both Ctrl */
  static const struct { const char *key; int usual; } map[10] = {{"A", 3}, {"B", 5}, {"X", 4}, {"Y", 1}, {"LB", 0}, {"RB", 6}, {"LT", 2}, {"RT", 6}, {"LS", 0}, {"RS", 0}};
  for (int i = 0; i < 10; i++) p.map[i] = pad_number(map[i].key, map[i].usual);
  pk_pad_settings(&p);
}
static void put_missing(const char *file, const char *text, size_t n) {
  char path[4300], part[4320]; struct stat st; snprintf(path, sizeof path, "%s/%s", pk_owner_dir, file); if (!stat(path, &st)) return;
  snprintf(part, sizeof part, "%s.part", path); FILE *f = fopen(part, "wb"); if (!f) pk_die("cannot write %s", path);
  int ok = fwrite(text, 1, n, f) == n; if (fclose(f) || !ok || rename(part, path)) pk_die("cannot write %s", path);
}
static void first_start(void) {
  if (pk_app_mode && pk_owner_dir[0]) {
    put_missing("display.ini", default_display, sizeof default_display - 1); put_missing("controller.ini", default_controller, sizeof default_controller - 1);
    char dir[4300], body[1024]; snprintf(dir, sizeof dir, "%s/windows", pk_owner_dir); mkdir(dir, 0777); snprintf(dir, sizeof dir, "%s/windows/Ubisoft", pk_owner_dir); mkdir(dir, 0777);
    /* The game stops if any of the first four keys is missing; the rest has defaults of its own. */
    int n = snprintf(body, sizeof body, "; Rayman 3 first-start defaults.\r\n[Rayman3]\r\n; The game stops if any of these four keys is missing.\r\nGli_Mode=1 - 2048 x 1536 x 32\r\n"
      "Adapter=0\r\nIdentifier=AEB2CDD4-6E41-43EA-941C-8361CC760781\r\nVignettesFile=Vignette.cnt\r\nLanguage=%s\r\n", game_first_language());
    put_missing("windows/Ubisoft/ubi.ini", body, (size_t)n);
  }
  game_language_start(); game_display_reload(); game_pad_reload(); game_trophies_start();
}
static void start(void) {
  game_videotest();
  if (!libs[0].file) return;
  u32 there = win_token("binkw32.dll", "_BinkOpen@8");
  for (u32 a = 0x597000; a < 0x597374; a += 4) if (L32(a) == there) { real_open = there; S32(a, win_token("rayman", "BinkOpen")); }
  if (!real_open) pk_die("this Rayman3.exe opens no videos");
}
static void __attribute__((constructor)) before(void) { if (getenv("PK_NOVIDEO")) no_videos(); }

const PkGame pk_game = {
  .name = "Rayman 3", .exe = "Rayman3.exe", .dir = "Rayman3", .volume = "Rayman3",
  .modules = modules, .libs = libs, .reg = registry, .screen_w = 2940, .screen_h = 1912, .start = start,
  .save_dir = "GAMEDATA/SaveGame", .save_ext = "sav", .save_flat = 1, .save_letters = 5, .cloud = "",
  .menu = game_menu, .looks = looks, .picture = picture, .opened = opened, .first_start = first_start, .where = where,
};
