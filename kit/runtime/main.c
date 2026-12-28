/* Loads the game's exe and answers its calls to Windows. */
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
#include <execinfo.h>
#include "win.h"
#include "com.h"
#include "game.h"
#include "gfx.h"
#include "sync.h"
#ifdef PK_NO_WINDOW
#define PK_SYNC_START (void)0
#else
#define PK_SYNC_START pk_sync_start()
#endif

u8 *M;
char pk_game_dir[4096], pk_windows_dir[4096], pk_temp_dir[4096];
int pk_app_mode;
char pk_owner_dir[4096];
_Thread_local u32 pk_last_error;

#define TOKEN_BASE PK_TOKENS
#define MAX_TOKENS 2048
#define MAX_APIS 1024
typedef struct { u32 value; char *dll, *name; WinApi *api; ComKind *com; int method; } Token;
static Token tokens[MAX_TOKENS]; static int ntokens;
static WinApi apis[MAX_APIS]; static int napis;
#define MAX_LIBS 8
typedef struct { u32 base, size, lo, hi, entry, resources, exports; u16 *index; const PkEntry *table; const char *file; } Image;
static Image images[1 + MAX_LIBS]; static int nimages = 1;        /* the first is the program, then its libraries */
u32 pk_image_base(void) { return images[0].base; }
static C *cur_c; static int cur_tid = 1;
void pk_set_current(C *c, int tid) { cur_c = c; cur_tid = tid; }
int pk_current_tid(void) { return cur_tid; }
#define HISTORY_N 64
static struct { u32 token; u32 ret; u16 tid; } history[HISTORY_N]; static int nhistory, history_pos;
static FILE *g_log; static char *stop_name;

void win_add(const char *dll, const char *name, int argc, WinFn fn) {
  if (napis >= MAX_APIS) pk_die("too many Windows functions");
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
static Token *token_new(const char *dll, const char *name) {
  if (ntokens >= MAX_TOKENS) pk_die("too many import tokens");
  Token *t = &tokens[ntokens]; memset(t, 0, sizeof *t); t->value = TOKEN_BASE + (u32)ntokens++; t->dll = strdup(dll); t->name = strdup(name); return t;
}
u32 pk_library(const char *dll) {
  for (int i = 1; i < nimages; i++) if (same_dll(dll, images[i].file)) return images[i].base;
  return 0;
}
const char *pk_library_file(u32 base) { for (int i = 1; i < nimages; i++) if (images[i].base == base) return images[i].file; return 0; }
u32 pk_library_entry(int i) { return i + 1 < nimages ? images[i + 1].entry : 0; }
u32 pk_library_base(int i) { return images[i + 1].base; }
u32 pk_library_size(int i) { return images[i + 1].size; }
static u32 exported(const Image *m, const char *name) {
  u32 e = m->exports; if (!e) return 0;
  u32 n = L32(e + 24), funcs = m->base + L32(e + 28), names = m->base + L32(e + 32), numbers = m->base + L32(e + 36);
  for (u32 i = 0; i < n; i++) if (!strcmp((const char *)M + m->base + L32(names + 4 * i), name)) return m->base + L32(funcs + 4u * L16(numbers + 2 * i));
  return 0;
}
/* What an import slot holds: a function of one of the game's own libraries, or a made-up address for a Windows function. */
u32 win_token(const char *dll, const char *name) {
  for (int i = 1; i < nimages; i++) if (same_dll(dll, images[i].file)) return exported(&images[i], name);
  for (int i = 0; i < ntokens; i++) if (!tokens[i].com && !strcmp(tokens[i].name, name) && same_dll(tokens[i].dll, dll)) return tokens[i].value;
  Token *t = token_new(dll, name); t->api = win_find(dll, name); return t->value;
}
u32 win_com_token(ComKind *k, int method) {
  char n[128]; snprintf(n, sizeof n, "%s.%s", k->name, k->methods[method].name);
  Token *t = token_new("com", n); t->com = k; t->method = method; return t->value;
}
const char *win_token_name(u32 token) { Token *t = token_ptr(token); return t ? t->name : "?"; }

static const char *whyname(int w) {
  static const char *n[] = {"", "division", "wild pointer", "code write", "too many writes", "x87 stack", "long loop", "Windows call", "untranslated", "thread block", "crooked stack after a call that should return to"};
  return w > 0 && w < WHY_N ? n[w] : "trap";
}
/* Modules that the game loaded from its data and that are in use, as far as we know: one goes when another comes to its place. */
typedef struct { u32 at, size, lo, hi; const PkModule *m; u16 *index; } Loaded;
static Loaded *loaded; static int nloaded, room_loaded;
void pk_module(u32 at) {
  u32 pe = at + L32(at + 60), n = L16(pe + 6), o = pe + 24 + L16(pe + 20), size = 0; if (L16(at) != 0x5a4d || (L32(pe) & 0xffff) != 0x4550) pk_die("a module has no header");
  for (u32 i = 0; i < n; i++) { u32 e = L32(o + 40 * i + 16) + L32(o + 40 * i + 20); if (e > size) size = e; }
  unsigned long long id = 0xcbf29ce484222325ull; for (u32 i = 0; i + 4 <= size; i += 4) id = (id ^ L32(at + i)) * 0x100000001b3ull;
  const PkModule *m = pk_game.loaded; while (m && m->table && m->id != id) m++;
  if (!m || !m->table) pk_die("the game loaded a module that was not translated: %016llx, %u bytes", id, size);
  int j = 0; for (int i = 0; i < nloaded; i++) if (loaded[i].m == m || (loaded[i].at < at + size && at < loaded[i].at + loaded[i].size)) free(loaded[i].index); else loaded[j++] = loaded[i];
  nloaded = j; if (nloaded == room_loaded) { room_loaded = room_loaded ? 2 * room_loaded : 32; loaded = realloc(loaded, (size_t)room_loaded * sizeof *loaded); if (!loaded) pk_die("out of memory"); }
  u32 lo = at + m->table[0].addr, hi = at + m->table[*m->n - 1].addr + 1; Loaded *l = &loaded[nloaded++]; *l = (Loaded){at, size, lo, hi, m, calloc(hi - lo, 2)}; if (!l->index) pk_die("out of memory");
  for (int i = 0; i < *m->n; i++) l->index[at + m->table[i].addr - lo] = (u16)(i + 1);
  *m->base = at;
}
static const Loaded *module_of(u32 a) { for (int i = 0; i < nloaded; i++) if (a >= loaded[i].lo && a < loaded[i].hi) return &loaded[i]; return 0; }
static int lookup_code(u32 a) { if (module_of(a)) return 1; for (int i = 0; i < nimages; i++) if (a >= images[i].lo && a < images[i].hi) return 1; return 0; }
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
  stop_append(b, sizeof b, &at, "%s stop report\n", pk_game.name);
  stop_append(b, sizeof b, &at, "time: %s\nmessage: %s\nthread: T%d (%s)\npicture: %u\n%s%sMac: %s\nmacOS: %s\n",
              tb, stop_msg, cur_tid, pk_thread_kind(), pk_clock_pictures(), pk_game.where ? pk_game.where() : "", pk_game.where ? "\n" : "", stop_model, stop_os);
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
      u32 v = L32(sp + i); if (lookup_code(v)) stop_append(b, sizeof b, &at, "  [esp+%02x] = %08x\n", i, v);
    }
  }
  if (fd >= 0) { stop_write_all(fd, b, at); close(fd); return 1; }
  return 0;
}
static _Noreturn void stop_finish(void) {
  if (stop_windowed && pk_stop_window(stop_dir, stop_file)) for (;;) pause();
  _exit(3);
}
static void *stop_helper(void *arg) {
  (void)arg; char c;
  if (read(stop_pipe[0], &c, 1) != 1) _exit(3);
  if (!pk_stop_window(stop_dir, stop_file)) _exit(3);
  for (;;) pause();
}
static _Noreturn void stop_signal(const char *message) {
  if (stop_writing) _exit(3); stop_writing = 1; stop_prepare(message);
  if (stop_windowed && !pthread_main_np() && stop_pipe[1] >= 0) { char c = 1; (void)!write(stop_pipe[1], &c, 1); for (;;) pause(); }
  _exit(3);
}
void pk_stop_init(int windowed) {
  stop_windowed = windowed;
  const char *home = getenv("HOME"); struct passwd *pw = getpwuid(getuid());
  if (!home && pw) home = pw->pw_dir;
  if (home) snprintf(stop_home, sizeof stop_home, "%s", home);
  if (pw && pw->pw_name) snprintf(stop_user, sizeof stop_user, "%s", pw->pw_name);
  else if (getenv("USER")) snprintf(stop_user, sizeof stop_user, "%s", getenv("USER"));
  if (getcwd(stop_cwd, sizeof stop_cwd) == 0) stop_cwd[0] = 0;
  snprintf(stop_game, sizeof stop_game, "%s", pk_game_dir); snprintf(stop_windows, sizeof stop_windows, "%s", pk_windows_dir);
  snprintf(stop_temp, sizeof stop_temp, "%s", pk_temp_dir);
  stop_sysctl("hw.model", stop_model, sizeof stop_model); stop_sysctl("kern.osproductversion", stop_os, sizeof stop_os);
  if (pk_app_mode) {
    stop_app = 1;
    if (stop_home[0]) snprintf(stop_dir, sizeof stop_dir, "%s/Library/Logs", stop_home);
    snprintf(stop_file, sizeof stop_file, "%s.log", pk_game.name);
  } else if (stop_home[0]) snprintf(stop_dir, sizeof stop_dir, "%s/Library/Logs/%s", stop_home, pk_game.name);
  if (windowed && pipe(stop_pipe) == 0) {
    pthread_t th; if (pthread_create(&th, 0, stop_helper, 0) == 0) pthread_detach(th);
  }
}
_Noreturn void pk_die(const char *fmt, ...) {
  char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
  out("STOP: "); out(b); out("\n");
  if (stop_writing) _exit(3); stop_writing = 1; stop_prepare(b); stop_finish();
}
const char *pk_stop_text(void) { return stop_msg; }
_Noreturn void pk_stop_message(const char *fmt, ...) {
  char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
  out("STOP: "); out(b); out("\n");
  if (stop_writing) _exit(3); stop_writing = 1; stop_prepare(b); stop_finish();
}
_Noreturn void pk_trap(int why, u32 addr) {
  char b[512]; snprintf(b, sizeof b, "STOP (%s) at guest 0x%08x, thread T%d\n", whyname(why), addr, cur_tid); out(b);
  { const char *d = getenv("PK_DUMP"); FILE *f = d && M ? fopen(d, "wb") : 0; if (f) { u32 lo = (addr & ~0xffffu) - 0x80000, n = 0x100000; if (addr > 0x100000) for (u32 i = 0; i < n; i += 4096) { static char z[4096]; int p[2]; if (!pipe(p)) { if (write(p[1], M + lo + i, 4096) == 4096) fwrite(M + lo + i, 1, 4096, f); else fwrite(z, 1, 4096, f); close(p[0]); close(p[1]); } } fclose(f); fprintf(stderr, "memory from %08x in %s\n", lo, d); } }      /* what lies around the place, for study */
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
  if (getenv("PK_TRACE")) { out(m); out("\n"); void *at[40]; backtrace_symbols_fd(at, backtrace(at, 40), 2); }      /* where in our own code */
  stop_signal(m);
}
static void catch_faults(void) {
  struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_signal; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0); sigaction(SIGILL, &sa, 0); sigaction(SIGABRT, &sa, 0);
}

static PkFn lookup_addr(u32 a) {
  for (int i = 0; i < nimages; i++) if (a >= images[i].lo && a < images[i].hi) { u16 k = images[i].index[a - images[i].lo]; return k ? images[i].table[k - 1].fn : 0; }
  const Loaded *l = module_of(a); if (l) { u16 k = l->index[a - l->lo]; return k ? l->m->table[k - 1].fn : 0; }
  return 0;
}
void pk_call(C *c, u32 target) {
  if (target >= TOKEN_BASE) { win_dispatch(c, target); return; }
  PkFn f = lookup_addr(target);
  if (!f) pk_trap(WHY_POINTER, target);
  f(c);
}
void pk_import(C *c, u32 slot) {
  u32 t = L32(slot);
  if (t < TOKEN_BASE) { PkFn f = lookup_addr(t); if (!f) pk_trap(WHY_POINTER, slot); f(c); return; }        /* one of the game's own libraries */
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
  const char *p = getenv("PK_LOG"); if (p && *p) { g_log = fopen(p, "w"); if (!g_log) pk_die("cannot open log %s", p); }
  const char *s = getenv("PK_STOP"); if (s) stop_name = strdup(s);
}
void win_dispatch(C *c, u32 token) {
  Token *t = token_ptr(token);
  if (!t) pk_trap(WHY_POINTER, token);
  pk_check_yield();
  cur_c = c;
  u32 ret = L32(c->r[4]);
  int argc = t->api ? t->api->argc : t->com ? t->com->methods[t->method].argc : 0;
  if (g_log) {
    fprintf(g_log, "T%d > %s(", cur_tid, t->name);
    for (int i = 0; i < argc; i++) { if (i) fputs(", ", g_log); log_arg(g_log, L32(c->r[4] + 4 + 4 * (u32)i)); }
    fprintf(g_log, ") ret=%08x\n", ret); fflush(g_log);
  }
  hist_add(token, ret);
  if (stop_name && !strcmp(stop_name, t->name)) { if (g_log) fflush(g_log); exit(0); }
  u32 r;
  if (t->com) r = com_call(c, t->com, t->method);
  else {
    if (!t->api) pk_die("Windows function %s is not written yet (caller %08x, thread T%d)", t->name, ret, cur_tid);
    r = t->api->fn(c);
  }
  c->ra = ret; c->r[0] = r; c->r[4] += 4 + 4 * (u32)argc;
  if (g_log) { fprintf(g_log, "T%d < %s = %08x\n", cur_tid, t->name, r); fflush(g_log); }
}

static void set_dirs(const char *game) {
  char cwd[4096]; if (!getcwd(cwd, sizeof cwd)) pk_die("getcwd failed");
  if (game[0] == '/') snprintf(pk_game_dir, sizeof pk_game_dir, "%s", game);
  else snprintf(pk_game_dir, sizeof pk_game_dir, "%s/%s", cwd, game);
  size_t n = strlen(pk_game_dir); while (n > 1 && pk_game_dir[n - 1] == '/') pk_game_dir[--n] = 0;
  char *slash = strrchr(pk_game_dir, '/'); if (slash) { *slash = 0; snprintf(pk_windows_dir, sizeof pk_windows_dir, "%s/windows", pk_game_dir); *slash = '/'; }
  else snprintf(pk_windows_dir, sizeof pk_windows_dir, "windows");
  snprintf(pk_temp_dir, sizeof pk_temp_dir, "%s/build/temp", cwd);
  const char *own = getenv("PK_OWNER"); if (own) snprintf(pk_owner_dir, sizeof pk_owner_dir, "%s", own); else snprintf(pk_owner_dir, sizeof pk_owner_dir, "%s/build/owner", cwd);
}
/* The app mode.  argv[0] is Contents/MacOS/<program>; the game data are in Contents/Resources. */
static void set_app_dirs(void) {
  char exe[4096]; uint32_t sz = sizeof exe;
  if (_NSGetExecutablePath(exe, &sz)) pk_die("cannot find the app's executable");
  char real[4096]; if (!realpath(exe, real)) snprintf(real, sizeof real, "%s", exe);
  char *cut = strstr(real, "/Contents/MacOS/");
  if (!cut) pk_die("this is not the %s app bundle (%s)", pk_game.name, real);
  *cut = 0;
  snprintf(pk_game_dir, sizeof pk_game_dir, "%s/Contents/Resources/game", real);
  snprintf(pk_windows_dir, sizeof pk_windows_dir, "%s/Contents/Resources/windows", real);
  const char *home = getenv("HOME"); struct passwd *pw = getpwuid(getuid());
  if (!home && pw) home = pw->pw_dir;
  if (!home) home = ".";
  snprintf(pk_owner_dir, sizeof pk_owner_dir, "%s/Library/Application Support/%s", home, pk_game.name);
  snprintf(pk_temp_dir, sizeof pk_temp_dir, "%s/temp", pk_owner_dir);
  pk_app_mode = 1;
}

/* The images of the exe and of its own libraries are laid out as Windows does it: sections at their places, the rest zero. The import slots get tokens. */
static void load_image(Image *m, const char *path, const PkEntry *table, int n) {
  u32 lo = 0, hi = 0;
  FILE *f = fopen(path, "rb"); if (!f) pk_die("cannot open %s", path);
  fseek(f, 0, SEEK_END); long len = ftell(f); rewind(f);
  u8 *pe = malloc((size_t)len + 1); if (!pe || len < 1024 || fread(pe, 1, (size_t)len, f) != (size_t)len) pk_die("cannot read %s", path);
  fclose(f);
#define P16(o) (*(u16 *)(pe + (o)))
#define P32(o) (*(u32 *)(pe + (o)))
  u32 h = P32(60); if (h > (u32)len - 512 || P32(h) != 0x4550 || P16(h + 24) != 0x10b) pk_die("%s is not a 32-bit Windows program", path);
  u32 nsec = P16(h + 6), sec = h + 24 + P16(h + 20), hdr = P32(h + 24 + 60), size = P32(h + 24 + 56);
  u32 image_base = P32(h + 24 + 28), lowest = m == images ? 0x10000u : PK_LIBS, end = m == images ? PK_TEB : PK_HEAP_END;       /* a library may lie in the heap, which leaves it out */
  if (image_base < lowest || image_base + size > end) pk_die("the program needs memory up to 0x%x, more than the map leaves", image_base + size);
  memcpy(M + image_base, pe, hdr > (u32)len ? (u32)len : hdr);
  for (u32 i = 0; i < nsec; i++) {
    u32 s = sec + 40 * i, vs = P32(s + 8), va = P32(s + 12), rs = P32(s + 16), rp = P32(s + 20);
    if (!memcmp(pe + s, ".text", 6) || (m != images && P32(s + 36) & 0x20)) {       /* as in decode.py: a library's code may lie in several sections */
      if (!lo || image_base + va < lo) lo = image_base + va; if (image_base + va + vs > hi) hi = image_base + va + vs;
    }
    if (rs > vs) rs = vs;
    if (rs && ((u64)rp + rs > (u64)len || (u64)va + rs > size)) pk_die("section %u of %s is cut off", i, path);
    memcpy(M + image_base + va, pe + rp, rs);
  }
  m->base = image_base; m->size = size; m->lo = lo; m->hi = hi; m->entry = image_base + P32(h + 40); m->table = table;
  m->resources = P32(h + 24 + 112) ? image_base + P32(h + 24 + 112) : 0; m->exports = P32(h + 24 + 96) ? image_base + P32(h + 24 + 96) : 0;
  for (Image *o = images; o < m; o++) if (o->base < image_base + size && image_base < o->base + o->size) pk_die("%s and %s want the same memory", path, o->file);
  m->index = calloc(hi - lo + 1, sizeof *m->index); if (!m->index) pk_die("out of memory"); if (n > 65535) pk_die("too many functions");
  for (int i = 0; i < n; i++) if (table[i].addr >= lo && table[i].addr < hi) m->index[table[i].addr - lo] = (u16)(i + 1);
  for (u32 p = P32(h + 24 + 104) ? image_base + P32(h + 24 + 104) : 0; p && L32(p + 12); p += 20) {
    const char *dll = (const char *)M + image_base + L32(p + 12);
    u32 names = L32(p) ? L32(p) : L32(p + 16), slots = L32(p + 16);
    for (u32 i = 0, v; (v = L32(image_base + names + 4 * i)); i++) {
      char num[16]; snprintf(num, sizeof num, "#%u", v & 0xffffu);
      S32(image_base + slots + 4 * i, win_token(dll, v >> 31 ? num : (const char *)M + image_base + v + 2));
    }
  }
#undef P16
#undef P32
  free(pe);
}

static u32 res_dir(u32 dir, u32 id) {       /* the entry with this number; id 0 = the first */
  u32 p = images[0].resources + dir, n = (u32)L16(p + 12) + L16(p + 14);
  for (u32 i = 0; i < n; i++) if (!id || L32(p + 16 + 8 * i) == id) return L32(p + 20 + 8 * i);
  return 0;
}
u32 pk_resource(u32 type, u32 id, u32 *size) {
  if (!images[0].resources) return 0;
  u32 d = res_dir(0, type); if (d >> 31) d = res_dir(d & 0x7fffffffu, id); if (d >> 31) d = res_dir(d & 0x7fffffffu, 0);
  if (!d || d >> 31) return 0;
  d += images[0].resources; *size = L32(d + 4); return images[0].base + L32(d);
}

int main(int ac, char **av) {
  pk_app_mode = ac < 2;
  if (pk_app_mode) set_app_dirs(); else set_dirs(av[1]);
  const char *h = getenv("PK_HIDDEN"); int windowed = !(h && strcmp(h, "0"));
  pk_stop_init(windowed);
  catch_faults();
  M = mmap(0, 0x100010000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
  if (M == MAP_FAILED) pk_die("cannot reserve guest memory");
  if (mprotect(M, 0x10000, PROT_NONE)) pk_die("cannot protect the null page");
  if (!pk_owner_init()) pk_die("cannot make the game's folder %s", pk_owner_dir);
  stop_make_dirs(pk_temp_dir);
  if (pk_game.first_start) pk_game.first_start();
  win_init();
  char file[4096 + 256];
  for (const PkLibrary *l = pk_game.libs; l && l->file; l++) {
    if (nimages > MAX_LIBS) pk_die("too many libraries");
    const char *cut = strrchr(l->file, '/'); images[nimages].file = cut ? cut + 1 : l->file; snprintf(file, sizeof file, "%s/%s", pk_game_dir, l->file);
    load_image(&images[nimages], file, l->table, *l->n); nimages++;
  }
  images[0].file = pk_game.exe; snprintf(file, sizeof file, "%s/%s", pk_game_dir, pk_game.exe); load_image(&images[0], file, pk_table, pk_table_n);
  u32 entry = images[0].entry;
  if (pk_game.start) pk_game.start();
  if (windowed) pk_window_open();
  else if (pk_game.shape) { int w = 0, h = 0; const char *e = getenv("PK_SHAPE"); if (e && sscanf(e, "%dx%d", &w, &h) == 2) pk_game.shape(w, h); }
  if (windowed || getenv("PK_SYNC_SERVER")) PK_SYNC_START;       /* a hidden run is a test: it must not see the player's own Dropbox */
  if (windowed) { pk_start_main(entry); pk_window_run(); }
  pk_run_main(entry);
  pk_die("the game's entry point returned");
}

/* ---- a small diary of the window ---- */
void pk_diary(const char *what, ...) {
  static FILE *f; static int lines; if (!pk_owner_dir[0] || lines++ > 2000) return;
  if (!f) { char p[4200]; snprintf(p, sizeof p, "%s/window.txt", pk_owner_dir); f = fopen(p, "w"); if (!f) return; }
  time_t t = time(0); struct tm m; localtime_r(&t, &m); fprintf(f, "%02d:%02d:%02d ", m.tm_hour, m.tm_min, m.tm_sec);
  va_list a; va_start(a, what); vfprintf(f, what, a); va_end(a); fputc('\n', f); fflush(f);
}
