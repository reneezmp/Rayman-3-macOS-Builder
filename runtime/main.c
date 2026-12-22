/* Loader and runtime core for the Mac version of Rayman 3. */
#define _DARWIN_C_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <unistd.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <time.h>
#include <pthread.h>
#include <fcntl.h>
#include <errno.h>
#include <pwd.h>
#include <mach-o/dyld.h>
#include "win.h"
#include "com.h"
#include "app.h"
#include "trophies.h"

u8 *M;
char r3_game_dir[4096], r3_windows_dir[4096], r3_temp_dir[4096];
int r3_app_mode;
char r3_owner_dir[4096];
_Thread_local u32 r3_last_error;

#define TOKEN_BASE 0x7F000000u
#define MAX_TOKENS 1024
#define MAX_APIS 512
#define CODE_BASE 0x400000u
#define CODE_END 0x597000u
#define STACK_TOP 0x10000000u
#define STACK_BOTTOM 0x0C000000u
#define TEB_ADDR 0x0BFFF000u

typedef struct { u32 value; char *dll, *name; WinApi *api; int com; u32 target; } Token;
static Token tokens[MAX_TOKENS]; static int ntokens;
static WinApi apis[MAX_APIS]; static int napis;
static u16 *code_index, *bink_index;
extern const R3Entry r3_bink_table[]; extern const int r3_bink_table_n;   /* no weak default here: older clangs use its value (0) instead of the real one */
static C *cur_c; static int cur_tid = 1;
void r3_set_current(C *c, int tid) { cur_c = c; cur_tid = tid; }
int r3_current_tid(void) { return cur_tid; }
#define HISTORY_N 64
static struct { u32 token; u32 ret; u16 tid; } history[HISTORY_N]; static int nhistory, history_pos;
static FILE *g_log; static char *stop_name;

void win_add(const char *dll, const char *name, int argc, WinFn fn) {
  if (napis >= MAX_APIS) r3_die("too many Windows functions");
  apis[napis].dll = strdup(dll); apis[napis].name = strdup(name); apis[napis].argc = argc; apis[napis].fn = fn; napis++;
}
static int same_dll(const char *a, const char *b) {
  char x[64], y[64]; size_t i;
  for (i = 0; a[i] && i + 1 < sizeof x; i++) x[i] = a[i] == '\\' || a[i] == '/' ? '/' : (char)tolower((unsigned char)a[i]);
  x[i] = 0; if (i > 4 && !strcmp(x + i - 4, ".dll")) x[i - 4] = 0;
  for (i = 0; b[i] && i + 1 < sizeof y; i++) y[i] = (char)tolower((unsigned char)b[i]);
  y[i] = 0; if (i > 4 && !strcmp(y + i - 4, ".dll")) y[i - 4] = 0;
  const char *sx = strrchr(x, '/'); sx = sx ? sx + 1 : x;
  return !strcasecmp(sx, y);
}
WinApi *win_find(const char *dll, const char *name) {
  for (int i = 0; i < napis; i++) if (!strcmp(apis[i].name, name) && same_dll(apis[i].dll, dll)) return &apis[i];
  return 0;
}
static Token *token_ptr(u32 value) {
  if (value < TOKEN_BASE) return 0;
  u32 k = value - TOKEN_BASE;
  return k < (u32)ntokens ? &tokens[k] : 0;
}
u32 win_token(const char *dll, const char *name) {
  for (int i = 0; i < ntokens; i++) if (!strcmp(tokens[i].name, name) && same_dll(tokens[i].dll, dll)) {
    if (same_dll(dll, "binkw32") && r3_bink_loaded()) { u32 a; if (r3_bink_export(name, &a)) tokens[i].target = a; }
    return tokens[i].value;
  }
  if (ntokens >= MAX_TOKENS) r3_die("too many import tokens");
  Token *t = &tokens[ntokens]; t->value = TOKEN_BASE + (u32)ntokens; t->dll = strdup(dll); t->name = strdup(name);
  t->api = win_find(dll, name); t->com = win_com_method(name); t->target = 0;
  if (same_dll(dll, "binkw32") && r3_bink_loaded()) { u32 a; if (r3_bink_export(name, &a)) t->target = a; }
  ntokens++; return t->value;
}
const char *win_token_name(u32 token) { Token *t = token_ptr(token); return t ? t->name : "?"; }

static const char *whyname(int w) {
  static const char *n[] = {"", "division", "wild pointer", "code write", "too many writes", "x87 stack", "long loop", "Windows call", "untranslated", "thread block", "crooked stack after a call that should return to"};
  return w > 0 && w < WHY_N ? n[w] : "trap";
}
static void out(const char *s) { (void)!write(2, s, strlen(s)); }
/* ---- stop reports ---- */
static int stop_windowed;
static int stop_app;
static char stop_dir[4096], stop_file[256], stop_msg[2048];
static char stop_home[4096], stop_cwd[4096], stop_user[256], stop_model[256], stop_os[256];
static char stop_game[4096], stop_windows[4096], stop_temp[4096];
static volatile sig_atomic_t stop_writing;
static int stop_pipe[2] = {-1, -1};

static void stop_append(char *b, size_t n, size_t *at, const char *fmt, ...) {
  if (*at >= n) return;
  va_list ap; va_start(ap, fmt); int k = vsnprintf(b + *at, n - *at, fmt, ap); va_end(ap);
  if (k > 0) { *at += (size_t)k; if (*at >= n) *at = n - 1; }
}
static void stop_make_dirs(const char *path) {
  char p[4096]; if (!path[0]) return; snprintf(p, sizeof p, "%s", path);
  for (char *q = p + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(p, 0755); *q = '/'; }
  mkdir(p, 0755);
}
static void stop_redact(char *s) {
  const char *pat[] = {stop_game, stop_windows, stop_temp, stop_cwd, stop_home, stop_user, 0};
  const char *rep[] = {"<game>", "<windows>", "<temp>", "<project>", "~", "<user>", 0};
  for (int i = 0; pat[i]; i++) {
    size_t pl = strlen(pat[i]); if (!pl || !strcmp(pat[i], "/") || !strcmp(pat[i], "~")) continue;
    char *q = s;
    while ((q = strstr(q, pat[i]))) {
      size_t rl = strlen(rep[i]); memmove(q + rl, q + pl, strlen(q + pl) + 1); memcpy(q, rep[i], rl); q += rl;
    }
  }
}
static void stop_sysctl(const char *name, char *out, size_t n) {
  size_t l = n; if (sysctlbyname(name, out, &l, 0, 0) || !l) snprintf(out, n, "unknown"); else out[l < n ? l : n - 1] = 0;
}
static void stop_write_all(int fd, const char *b, size_t n) {
  size_t at = 0; while (at < n) { ssize_t k = write(fd, b + at, n - at); if (k <= 0) return; at += (size_t)k; }
}
static int stop_prepare(const char *message) {
  char ts[64], tb[64]; time_t now = time(0); struct tm tm; localtime_r(&now, &tm);
  strftime(ts, sizeof ts, "%Y-%m-%d-%H%M%S", &tm); strftime(tb, sizeof tb, "%Y-%m-%d %H:%M:%S", &tm);
  snprintf(stop_msg, sizeof stop_msg, "%s", message); stop_redact(stop_msg);
  if (stop_dir[0]) stop_make_dirs(stop_dir);
  int fd = -1; char path[4096];
  if (stop_app && stop_dir[0]) {
    snprintf(path, sizeof path, "%s/%s", stop_dir, stop_file);
    fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
  } else for (int i = 0; i < 100 && stop_dir[0]; i++) {
    if (i) snprintf(stop_file, sizeof stop_file, "stop-%s-%d.txt", ts, i + 1); else snprintf(stop_file, sizeof stop_file, "stop-%s.txt", ts);
    snprintf(path, sizeof path, "%s/%s", stop_dir, stop_file); fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd >= 0 || errno != EEXIST) break;
  }
  char b[16384]; size_t at = 0;
  stop_append(b, sizeof b, &at, "Rayman 3 stop report\n");
  stop_append(b, sizeof b, &at, "time: %s\nmessage: %s\nthread: T%d (%s)\npicture: %u\nlevel: %s\nMac: %s\nmacOS: %s\n",
              tb, stop_msg, cur_tid, r3_thread_kind(), r3_clock_pictures(), r3_level_file[0] ? r3_level_file : "(none)", stop_model, stop_os);
  C *c = cur_c; stop_append(b, sizeof b, &at, "guest registers:\n");
  if (c) stop_append(b, sizeof b, &at, "  eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x\n  eflags=%08x fs=%08x x87 top=%d cw=%04x\n",
                     c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7], c->ef, c->fs, c->d, c->cw);
  else stop_append(b, sizeof b, &at, "  (unavailable)\n");
  stop_append(b, sizeof b, &at, "last Windows and COM calls:\n");
  int show = nhistory < 50 ? nhistory : 50, first = nhistory < 50 ? 0 : ((history_pos - 50) & (HISTORY_N - 1));
  for (int i = 0; i < show; i++) { int k = (first + i) & (HISTORY_N - 1); stop_append(b, sizeof b, &at, "  T%d %s from 0x%08x\n", history[k].tid, win_token_name(history[k].token), history[k].ret); }
  if (c) {
    u32 sp = c->r[4]; stop_append(b, sizeof b, &at, "guest stack return addresses:\n");
    if (sp >= 0x10000u && sp < 0x100000000u - 0x200u) for (u32 i = 0; i < 0x80; i += 4) {
      u32 v = L32(sp + i); if ((v >= 0x401000u && v < 0x597000u) || (v >= R3_BINK_CODE_BASE && v < R3_BINK_CODE_END)) stop_append(b, sizeof b, &at, "  [esp+%02x] = %08x\n", i, v);
    }
  }
  if (fd >= 0) { stop_write_all(fd, b, at); close(fd); return 1; }
  return 0;
}
static _Noreturn void stop_finish(void) {
  if (stop_windowed && r3_stop_window(stop_dir, stop_file)) for (;;) pause();
  _exit(3);
}
static void *stop_helper(void *arg) {
  (void)arg; char c;
  if (read(stop_pipe[0], &c, 1) != 1) _exit(3);
  if (!r3_stop_window(stop_dir, stop_file)) _exit(3);
  for (;;) pause();
}
static _Noreturn void stop_signal(const char *message) {
  if (stop_writing) _exit(3); stop_writing = 1; stop_prepare(message);
  if (stop_windowed && !pthread_main_np() && stop_pipe[1] >= 0) { char c = 1; (void)!write(stop_pipe[1], &c, 1); for (;;) pause(); }
  _exit(3);
}
void r3_stop_init(int windowed) {
  stop_windowed = windowed;
  const char *home = getenv("HOME"); struct passwd *pw = getpwuid(getuid());
  if (!home && pw) home = pw->pw_dir;
  if (home) snprintf(stop_home, sizeof stop_home, "%s", home);
  if (pw && pw->pw_name) snprintf(stop_user, sizeof stop_user, "%s", pw->pw_name);
  else if (getenv("USER")) snprintf(stop_user, sizeof stop_user, "%s", getenv("USER"));
  if (getcwd(stop_cwd, sizeof stop_cwd) == 0) stop_cwd[0] = 0;
  snprintf(stop_game, sizeof stop_game, "%s", r3_game_dir); snprintf(stop_windows, sizeof stop_windows, "%s", r3_windows_dir);
  snprintf(stop_temp, sizeof stop_temp, "%s", r3_temp_dir);
  stop_sysctl("hw.model", stop_model, sizeof stop_model); stop_sysctl("kern.osproductversion", stop_os, sizeof stop_os);
  if (r3_app_mode) {
    stop_app = 1;
    if (stop_home[0]) snprintf(stop_dir, sizeof stop_dir, "%s/Library/Logs", stop_home);
    snprintf(stop_file, sizeof stop_file, "Rayman 3.log");
  } else if (stop_home[0]) snprintf(stop_dir, sizeof stop_dir, "%s/Library/Logs/Rayman3", stop_home);
  if (windowed && pipe(stop_pipe) == 0) {
    pthread_t th; if (pthread_create(&th, 0, stop_helper, 0) == 0) pthread_detach(th);
  }
}
_Noreturn void r3_die(const char *fmt, ...) {
  char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
  out("STOP: "); out(b); out("\n");
  if (stop_writing) _exit(3); stop_writing = 1; stop_prepare(b); stop_finish();
}
const char *r3_stop_text(void) { return stop_msg; }
_Noreturn void r3_stop_message(const char *fmt, ...) {
  char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
  out("STOP: "); out(b); out("\n");
  if (stop_writing) _exit(3); stop_writing = 1; stop_prepare(b); stop_finish();
}
_Noreturn void r3_trap(int why, u32 addr) {
  char b[512]; snprintf(b, sizeof b, "STOP (%s) at guest 0x%08x, thread T%d\n", whyname(why), addr, cur_tid); out(b);
  char m[512]; snprintf(m, sizeof m, "trap: %s at guest 0x%08x", whyname(why), addr);
  if (stop_writing) _exit(3); stop_writing = 1; stop_prepare(m); stop_finish();
}
static void on_signal(int sig, siginfo_t *si, void *u) {
  (void)u; const char *n = sig == SIGBUS ? "SIGBUS" : sig == SIGSEGV ? "SIGSEGV" : sig == SIGILL ? "SIGILL" : sig == SIGABRT ? "SIGABRT" : "signal";
  char m[256];
  if (sig == SIGABRT) snprintf(m, sizeof m, "%s", n);
  else {
    u64 a = (u64)(uintptr_t)si->si_addr;
    if (M && a >= (u64)(uintptr_t)M && a < (u64)(uintptr_t)M + 0x100010000ull) snprintf(m, sizeof m, "%s at guest 0x%08x", n, (u32)(a - (u64)(uintptr_t)M));
    else snprintf(m, sizeof m, "%s at host 0x%016llx", n, (unsigned long long)a);
  }
  stop_signal(m);
}
static void catch_faults(void) {
  struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_signal; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0); sigaction(SIGILL, &sa, 0); sigaction(SIGABRT, &sa, 0);
}

static R3Fn lookup_addr(u32 a) {
  if (a >= CODE_BASE && a < CODE_END && code_index) {
    u16 k = code_index[a - CODE_BASE];
    return k ? r3_table[k - 1].fn : 0;
  }
  if (a >= R3_BINK_CODE_BASE && a < R3_BINK_CODE_END && bink_index) {
    u16 k = bink_index[a - R3_BINK_CODE_BASE];
    return k ? r3_bink_table[k - 1].fn : 0;
  }
  return 0;
}
void r3_call(C *c, u32 target) {
  if (target >= TOKEN_BASE) { win_dispatch(c, target); return; }
  R3Fn f = lookup_addr(target);
  if (!f) r3_trap(WHY_POINTER, target);
  f(c);
}
void r3_import(C *c, u32 slot) {
  u32 t = L32(slot);
  if (t < TOKEN_BASE) r3_trap(WHY_POINTER, slot);
  win_dispatch(c, t);
}
static void hist_add(u32 token, u32 ret) {
  history[history_pos].token = token; history[history_pos].ret = ret; history[history_pos].tid = (u16)cur_tid;
  history_pos = (history_pos + 1) & (HISTORY_N - 1); if (nhistory < HISTORY_N) nhistory++;
}
static int print_char(unsigned char c) { return (c >= 0x20 && c < 0x7f) || c == '\n' || c == '\r' || c == '\t'; }
static int wide_ok(u32 p, int *len) {
  if (p < 0x10000u || p >= 0x70000000u) return 0;
  for (int i = 0; i < 61; i++) {
    if (i == 60) return 0;
    u16 c = L16(p + 2 * (u32)i);
    if (!c) { *len = i; return i > 0; }
    if ((c >> 8) || !print_char((unsigned char)c)) return 0;
  }
  return 0;
}
static int ascii_ok(u32 p, int *len) {
  if (p < 0x10000u || p >= 0x70000000u) return 0;
  for (int i = 0; i < 61; i++) {
    if (i == 60) return 0;
    unsigned char c = L8(p + (u32)i);
    if (!c) { *len = i; return i > 0; }
    if (!print_char(c)) return 0;
  }
  return 0;
}
static void escaped(FILE *f, const char *s, int n) {
  for (int i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c == '"' || c == '\\') fputc('\\', f), fputc(c, f);
    else if (c == '\n') fputs("\\n", f);
    else if (c == '\r') fputs("\\r", f);
    else if (c == '\t') fputs("\\t", f);
    else if (c >= 0x20 && c < 0x7f) fputc(c, f);
    else fprintf(f, "\\x%02x", c);
  }
}
static void log_arg(FILE *f, u32 v) {
  fprintf(f, "0x%08x", v);
  int al = 0, wl = 0;
  if (wide_ok(v, &wl) && wl >= 2) { fputs(" L\"", f); for (int i = 0; i < wl; i++) { char c = (char)L16(v + 2 * (u32)i); escaped(f, &c, 1); } fputc('"', f); return; }
  if (ascii_ok(v, &al)) { fputc(' ', f); fputc('"', f); for (int i = 0; i < al; i++) { char c = (char)L8(v + (u32)i); escaped(f, &c, 1); } fputc('"', f); return; }
  if (wide_ok(v, &wl)) { fputs(" L\"", f); for (int i = 0; i < wl; i++) { char c = (char)L16(v + 2 * (u32)i); escaped(f, &c, 1); } fputc('"', f); }
}
void win_init(void) {
  com_init();
  const char *p = getenv("R3_LOG"); if (p) { g_log = fopen(p, "w"); if (!g_log) r3_die("cannot open log %s", p); }
  const char *s = getenv("R3_STOP"); if (s) stop_name = strdup(s);
}
void win_dispatch(C *c, u32 token) {
  Token *t = token_ptr(token);
  if (!t) r3_trap(WHY_POINTER, token);
  r3_check_yield();
  cur_c = c;
  u32 ret = L32(c->r[4]);
  int argc = t->api ? t->api->argc : t->com >= 0 ? com_methods[t->com].argc : 0;
  if (g_log) {
    fprintf(g_log, "T%d > %s(", cur_tid, t->name);
    for (int i = 0; i < argc; i++) { if (i) fputs(", ", g_log); log_arg(g_log, L32(c->r[4] + 4 + 4 * (u32)i)); }
    fprintf(g_log, ") ret=%08x\n", ret); fflush(g_log);
  }
  hist_add(token, ret);
  if (stop_name && !strcmp(stop_name, t->name)) { if (g_log) fflush(g_log); exit(0); }
  if (t->target) {
    /* The game leaves out the sound-track-selection flag, so set it when it is meaningful. */
    if (!strcmp(t->name, "_BinkOpen@8") && t->target >= R3_BINK_BASE) {
      u32 flags = L32(c->r[4] + 8); S32(c->r[4] + 8, r3_bink_open_flags(L32(c->r[4] + 4), flags));
    }
    r3_call(c, t->target);
    if (g_log) { fprintf(g_log, "T%d < %s = %08x\n", cur_tid, t->name, c->r[0]); fflush(g_log); }
    return;
  }
  u32 r;
  if (t->com >= 0) r = com_call(c, t->com);
  else {
    if (!t->api) r3_die("Windows function %s is not written yet (caller %08x, thread T%d)", t->name, ret, cur_tid);
    r = t->api->fn(c);
  }
  c->ra = ret; c->r[0] = r; c->r[4] += 4 + 4 * (u32)argc;
  if (g_log) { fprintf(g_log, "T%d < %s = %08x\n", cur_tid, t->name, r); fflush(g_log); }
}

static void set_dirs(const char *game) {
  char cwd[4096]; if (!getcwd(cwd, sizeof cwd)) r3_die("getcwd failed");
  if (game[0] == '/') snprintf(r3_game_dir, sizeof r3_game_dir, "%s", game);
  else snprintf(r3_game_dir, sizeof r3_game_dir, "%s/%s", cwd, game);
  size_t n = strlen(r3_game_dir); while (n > 1 && r3_game_dir[n - 1] == '/') r3_game_dir[--n] = 0;
  char *slash = strrchr(r3_game_dir, '/'); if (slash) { *slash = 0; snprintf(r3_windows_dir, sizeof r3_windows_dir, "%s/windows", r3_game_dir); *slash = '/'; }
  else snprintf(r3_windows_dir, sizeof r3_windows_dir, "windows");
  snprintf(r3_temp_dir, sizeof r3_temp_dir, "%s/build/temp", cwd); mkdir(r3_temp_dir, 0755);
}
/* The app mode.  argv[0] is Contents/MacOS/rayman3; the game data are in Contents/Resources. */
static void set_app_dirs(void) {
  char exe[4096]; uint32_t sz = sizeof exe;
  if (_NSGetExecutablePath(exe, &sz)) r3_die("cannot find the app's executable");
  char real[4096]; if (!realpath(exe, real)) snprintf(real, sizeof real, "%s", exe);
  char *cut = strstr(real, "/Contents/MacOS/");
  if (!cut) r3_die("this is not the Rayman 3 app bundle (%s)", real);
  *cut = 0;
  snprintf(r3_game_dir, sizeof r3_game_dir, "%s/Contents/Resources/game", real);
  snprintf(r3_windows_dir, sizeof r3_windows_dir, "%s/Contents/Resources/windows", real);
  const char *home = getenv("HOME"); struct passwd *pw = getpwuid(getuid());
  if (!home && pw) home = pw->pw_dir;
  if (!home) home = ".";
  snprintf(r3_owner_dir, sizeof r3_owner_dir, "%s/Library/Application Support/Rayman 3", home);
  snprintf(r3_temp_dir, sizeof r3_temp_dir, "%s/temp", r3_owner_dir);
  r3_app_mode = 1;
}

static u32 pe32(u32 off) { u32 v; memcpy(&v, M + 0x400000 + off, 4); return v; }
static const char *pe32s(u32 off) { return (const char *)(M + 0x400000 + off); }

static void load_exe(const char *path, u32 *entry_out) {
  FILE *f = fopen(path, "rb"); if (!f) r3_die("cannot open %s", path);
  fseek(f, 0, SEEK_END); long len = ftell(f); rewind(f);
  u8 *pe = malloc((size_t)len); if (!pe || fread(pe, 1, (size_t)len, f) != (size_t)len) r3_die("cannot read %s", path);
  fclose(f);
  u32 peoff; memcpy(&peoff, pe + 60, 4);
  u16 nsec, oh; memcpy(&nsec, pe + peoff + 6, 2); memcpy(&oh, pe + peoff + 20, 2);
  u16 magic; memcpy(&magic, pe + peoff + 24, 2);
  if (magic != 0x10b) r3_die("not a PE32 executable");
  u32 hdr; memcpy(&hdr, pe + peoff + 24 + 60, 4); if (hdr > (u32)len) hdr = (u32)len;
  memcpy(M + 0x400000, pe, hdr);
  for (u16 i = 0; i < nsec; i++) {
    u8 *s = pe + peoff + 24 + oh + 40 * i;
    u32 vs, va, rs, rp; memcpy(&vs, s + 8, 4); memcpy(&va, s + 12, 4); memcpy(&rs, s + 16, 4); memcpy(&rp, s + 20, 4);
    if (va < 0x480000 && rp + rs <= (u32)len) memcpy(M + 0x400000 + va, pe + rp, rs);
  }
  memcpy(entry_out, pe + peoff + 40, 4); *entry_out += 0x400000;
  u32 imp_rva, imp_sz; memcpy(&imp_rva, pe + peoff + 24 + 104, 4); memcpy(&imp_sz, pe + peoff + 24 + 108, 4);
  if (imp_rva) {
    for (u32 p = 0x400000 + imp_rva; ; p += 20) {
      u32 oft = pe32(p - 0x400000), ts = pe32(p + 4 - 0x400000), fc = pe32(p + 8 - 0x400000), nr = pe32(p + 12 - 0x400000), ft = pe32(p + 16 - 0x400000);
      (void)ts; (void)fc; if (!nr) break;
      char dll[128]; const char *dn = pe32s(nr); snprintf(dll, sizeof dll, "%s", dn);
      u32 thunk = oft ? oft : ft; u32 slots[1024], vals[1024]; int n = 0;
      for (u32 i = 0; n < 1024; i++) {
        u32 v = pe32(thunk + 4 * i); if (!v) break;
        char nm[256];
        if (v & 0x80000000u) snprintf(nm, sizeof nm, "#%u", v & 0xffffu);
        else snprintf(nm, sizeof nm, "%s", pe32s(v + 2));
        slots[n] = ft + 4 * i; vals[n] = win_token(dll, nm); n++;
      }
      for (int i = 0; i < n; i++) { u32 t = vals[i]; memcpy(M + 0x400000 + slots[i], &t, 4); }
    }
  }
  free(pe);
}

int main(int ac, char **av) {
  int app = ac < 2;
  if (app) set_app_dirs(); else set_dirs(av[1]);
  r3_app_mode = app;
  const char *h = getenv("R3_HIDDEN"), *vtest = getenv("R3_VIDEOTEST");
  int windowed = !(h && strcmp(h, "0")) && !getenv("R3_TEST") && !vtest;
  r3_stop_init(windowed);
  catch_faults();
  M = mmap(0, 0x100010000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
  if (M == MAP_FAILED) r3_die("cannot reserve guest memory");
  if (mprotect(M, 0x10000, PROT_NONE)) r3_die("cannot protect the null page");
  if (app) gfx_app_init();
  if (r3_app_mode && !r3_owner_init()) r3_die("cannot make the game's folder %s", r3_owner_dir);
  if (r3_app_mode) r3_trophies_start();
  if (r3_app_mode) r3_sync_start();
  if (r3_app_mode) r3_app_test_import();
  if (r3_app_mode && getenv("R3_OPEN_SETTINGS")) r3_app_settings_open();
  if (r3_app_mode && getenv("R3_SET_TEST")) { if (!getenv("R3_OPEN_SETTINGS")) r3_app_settings_open(); r3_app_test_settings(); }
  if (r3_app_mode) mkdir(r3_temp_dir, 0755);
  win_init();
  const char *nv = getenv("R3_NOVIDEO");
  int videos = vtest || (!(nv && strcmp(nv, "0")) && !getenv("R3_TEST"));
  if (videos && !r3_bink_load()) r3_die("cannot open binkw32.dll in %s", r3_game_dir);
  r3_stop_install_exception_handler();
  if (vtest) {
    if (!r3_bink_loaded() || r3_bink_table_n <= 0) r3_die("the video test needs the Bink library");
    int n = r3_bink_table_n;
    bink_index = calloc(R3_BINK_CODE_END - R3_BINK_CODE_BASE, sizeof *bink_index);
    if (!bink_index) r3_die("out of memory");
    for (int i = 0; i < n; i++) if (r3_bink_table[i].addr >= R3_BINK_CODE_BASE && r3_bink_table[i].addr < R3_BINK_CODE_END)
      bink_index[r3_bink_table[i].addr - R3_BINK_CODE_BASE] = (u16)(i + 1);
    r3_set_main_dll(r3_bink_entry(), R3_BINK_BASE);
    r3_run_main(0);
    r3_die("the video test returned");
  }
  u32 entry; char exe[4096]; snprintf(exe, sizeof exe, "%s/Rayman3.exe", r3_game_dir);
  load_exe(exe, &entry);
  code_index = calloc(CODE_END - CODE_BASE, sizeof *code_index);
  if (!code_index) r3_die("out of memory");
  for (int i = 0; i < r3_table_n; i++) if (r3_table[i].addr >= CODE_BASE && r3_table[i].addr < CODE_END) code_index[r3_table[i].addr - CODE_BASE] = (u16)(i + 1);
  if (r3_bink_table_n > 0) {
    int n = r3_bink_table_n;
    bink_index = calloc(R3_BINK_CODE_END - R3_BINK_CODE_BASE, sizeof *bink_index);
    if (!bink_index) r3_die("out of memory");
    for (int i = 0; i < n; i++) if (r3_bink_table[i].addr >= R3_BINK_CODE_BASE && r3_bink_table[i].addr < R3_BINK_CODE_END)
      bink_index[r3_bink_table[i].addr - R3_BINK_CODE_BASE] = (u16)(i + 1);
  }
  if (r3_bink_loaded()) r3_set_main_dll(r3_bink_entry(), R3_BINK_BASE);
  if (windowed) {
    if (!app) gfx_app_init();
    r3_start_main(entry);
    gfx_app_run();
  } else {
    r3_run_main(entry);
  }
  r3_die("the game's entry point returned");
}
