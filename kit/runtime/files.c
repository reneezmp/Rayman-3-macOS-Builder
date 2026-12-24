/* Files, virtual paths, ini files and the registry. */
#define _DARWIN_C_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include "win.h"
#include "game.h"

static char cur_dir[4096];
static const char *root_virt[3] = {0, "windows", "temp"};
static char root_real[3][4096];
static int roots_ready;
static char owner_real[4096];
static int mkdir_p(const char *path);
static int copy_file(const char *src, const char *dst) {
  int in = open(src, O_RDONLY); if (in < 0) return 0;
  int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (out < 0) { close(in); return 0; }
  char b[65536]; ssize_t n; int ok = 1;
  while ((n = read(in, b, sizeof b)) > 0) {
    ssize_t done = 0; while (done < n) { ssize_t k = write(out, b + done, (size_t)(n - done)); if (k <= 0) { ok = 0; break; } done += k; }
    if (!ok) break;
  }
  if (n < 0) ok = 0;
  close(in); close(out); return ok;
}
static void init_roots(void) {
  if (roots_ready) return;
  roots_ready = 1; root_virt[0] = pk_game.dir; snprintf(cur_dir, sizeof cur_dir, "C:\\%s", pk_game.dir);
  const char *r[3] = {pk_game_dir, pk_windows_dir, pk_temp_dir};
  for (int i = 0; i < 3; i++) if (!realpath(r[i], root_real[i])) snprintf(root_real[i], sizeof root_real[i], "%s", r[i]);
  if (pk_owner_dir[0] && !realpath(pk_owner_dir, owner_real)) snprintf(owner_real, sizeof owner_real, "%s", pk_owner_dir);
}
static int is_abs(const char *s) {
  return (isalpha((unsigned char)s[0]) && s[1] == ':') || s[0] == '\\' || s[0] == '/';
}
static int parse_abs(const char *s, char comps[][256], int *np) {
  char tmp[4096]; size_t len = strlen(s); if (len >= sizeof tmp) return -1;
  for (size_t i = 0; i <= len; i++) tmp[i] = s[i] == '\\' ? '/' : s[i];
  char *p = tmp;
  if (isalpha((unsigned char)p[0]) && p[1] == ':') {
    if ((p[0] != 'C' && p[0] != 'c') || (p[2] != '/' && p[2])) return -1;
    p += 2; if (*p == '/') p++;
  } else if (*p == '/') p++;
  else return -1;
  int n = 0;
  while (*p) {
    while (*p == '/') p++;
    if (!*p) break;
    char *b = p; while (*p && *p != '/') p++;
    size_t l = (size_t)(p - b);
    if (l == 1 && b[0] == '.') continue;
    if (l == 2 && b[0] == '.' && b[1] == '.') { if (!n) return -1; n--; continue; }
    if (l >= 256 || n >= 64) return -1;
    memcpy(comps[n], b, l); comps[n][l] = 0; n++;
  }
  *np = n; return 0;
}
static int find_entry(const char *dir, const char *want, char *out) {
  char cand[4096]; snprintf(cand, sizeof cand, "%s/%s", dir, want);
  struct stat st;
  if (!lstat(cand, &st)) { snprintf(out, 256, "%s", want); return 1; }
  DIR *d = opendir(dir); if (!d) return 0;
  struct dirent *e; int ok = 0;
  while ((e = readdir(d))) if (!strcasecmp(e->d_name, want)) { snprintf(out, 256, "%s", e->d_name); ok = 1; break; }
  closedir(d); return ok;
}
static int inside_root(const char *rp, const char *root) {
  size_t n = strlen(root); return !strncmp(rp, root, n) && (rp[n] == 0 || rp[n] == '/');
}
/* File names: the game writes one byte for a letter (Windows' Western set), macOS wants UTF-8 and refuses anything else. The Mac's form is
   used everywhere in here; names change when they come from the game and when they go to it. Text that is UTF-8 already stays as it is. */
static const u16 win_high[32] = {0x20ac, 0, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021, 0x2c6, 0x2030, 0x160, 0x2039, 0x152, 0, 0x17d, 0,
  0, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0, 0x17e, 0x178};
static u32 next_letter(const char **s) {          /* one letter of UTF-8, 0xffffffff if it is not UTF-8 */
  const u8 *p = (const u8 *)*s; u32 c = p[0]; int n = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
  if (n < 0) return 0xffffffffu;
  if (n) c &= 0x3fu >> n;
  for (int i = 1; i <= n; i++) { if ((p[i] & 0xc0) != 0x80) return 0xffffffffu; c = c << 6 | (p[i] & 0x3fu); }
  *s += n + 1; return c;
}
void pk_mac_name(const char *in, char *out, size_t n) {
  const char *s = in; while (*s) if (next_letter(&s) == 0xffffffffu) break;
  if (!*s) { snprintf(out, n, "%s", in); return; }
  size_t at = 0;
  for (s = in; *s && at + 4 < n; s++) {
    u32 c = (u8)*s; if (c >= 0x80 && c < 0xa0) c = win_high[c - 0x80] ? win_high[c - 0x80] : '_';
    if (c < 0x80) out[at++] = (char)c;
    else if (c < 0x800) { out[at++] = (char)(0xc0 | c >> 6); out[at++] = (char)(0x80 | (c & 0x3f)); }
    else { out[at++] = (char)(0xe0 | c >> 12); out[at++] = (char)(0x80 | (c >> 6 & 0x3f)); out[at++] = (char)(0x80 | (c & 0x3f)); }
  }
  out[at] = 0;
}
/* 0 if the name has a letter that the game cannot write. A letter and its accent may come apart (some Mac programs do that): they are joined. */
int pk_win_name(const char *in, char *out, size_t n) {
  static const struct { u16 mark; const char *plain; const u8 joined[13]; } marks[] = {
    {0x300, "AEIOUaeiou", {0xc0, 0xc8, 0xcc, 0xd2, 0xd9, 0xe0, 0xe8, 0xec, 0xf2, 0xf9}}, {0x301, "AEIOUYaeiouy", {0xc1, 0xc9, 0xcd, 0xd3, 0xda, 0xdd, 0xe1, 0xe9, 0xed, 0xf3, 0xfa, 0xfd}},
    {0x302, "AEIOUaeiou", {0xc2, 0xca, 0xce, 0xd4, 0xdb, 0xe2, 0xea, 0xee, 0xf4, 0xfb}}, {0x303, "ANOano", {0xc3, 0xd1, 0xd5, 0xe3, 0xf1, 0xf5}},
    {0x308, "AEIOUYaeiouy", {0xc4, 0xcb, 0xcf, 0xd6, 0xdc, 0x9f, 0xe4, 0xeb, 0xef, 0xf6, 0xfc, 0xff}}, {0x30a, "Aa", {0xc5, 0xe5}}, {0x327, "Cc", {0xc7, 0xe7}}, {0x30c, "SZsz", {0x8a, 0x8e, 0x9a, 0x9e}}};
  size_t at = 0;
  for (const char *s = in; *s;) {
    if (at + 1 >= n) return 0;
    u32 c = next_letter(&s); int found = 0;
    if (c == 0xffffffffu) { snprintf(out, n, "%s", in); return 1; }           /* it is the game's own form already */
    if (c >= 0x300 && c < 0x370) {
      for (size_t i = 0; i < sizeof marks / sizeof *marks && at; i++) if (marks[i].mark == c) {
        const char *p = strchr(marks[i].plain, out[at - 1]); if (p && *p) { out[at - 1] = (char)marks[i].joined[p - marks[i].plain]; found = 1; }
      }
      if (!found) return 0; continue;
    }
    if (c >= 0x80 && !(c >= 0xa0 && c < 0x100)) { for (u32 i = 0; i < 32; i++) if (win_high[i] == c) { c = 0x80 + i; found = 1; break; } if (!found) return 0; }
    out[at++] = (char)c;
  }
  out[at] = 0; return 1;
}
static int virtual_parts(const char *given, char comps[][256], int *np, int *ri) {
  char work[4096], in[4096]; pk_mac_name(given, in, sizeof in);
  if (!*in || strlen(given) >= sizeof work) return 3;                 /* no name at all is not the current folder */
  if (!is_abs(in)) snprintf(work, sizeof work, "%s\\%s", cur_dir, in);
  else snprintf(work, sizeof work, "%s", in);
  if (parse_abs(work, comps, np) || !*np) return 3;
  *ri = -1;
  for (int i = 0; i < 3; i++) if (!strcasecmp(comps[0], root_virt[i])) { *ri = i; break; }
  return *ri < 0 ? 3 : 0;
}
static int build_app_path(int ri, char comps[][256], int n, int must_exist, char *host, size_t hn, char *canon, size_t cn) {
  const char *r[3] = {pk_game_dir, pk_windows_dir, pk_temp_dir};
  char h[4096]; snprintf(h, sizeof h, "%s", r[ri]);
  if (canon && cn) snprintf(canon, cn, "C:\\%s", root_virt[ri]);
  for (int i = 1; i < n; i++) {
    char actual[256];
    if (!find_entry(h, comps[i], actual)) {
      if (i == n - 1 && !must_exist) snprintf(actual, sizeof actual, "%s", comps[i]);
      else return i == n - 1 ? 2 : 3;
    }
    size_t l = strlen(h);
    if (l + 1 + strlen(actual) >= sizeof h) return 3;
    h[l] = '/'; snprintf(h + l + 1, sizeof h - l - 1, "%s", actual);
    if (canon && cn) { size_t cl = strlen(canon); if (cl + 1 + strlen(actual) >= cn) return 3; canon[cl] = '\\'; snprintf(canon + cl + 1, cn - cl - 1, "%s", actual); }
  }
  struct stat st;
  int exists = !stat(h, &st);
  if (must_exist && !exists) return 2;
  char rp[4096];
  if (exists) {
    if (!realpath(h, rp)) return 3;
    if (!inside_root(rp, root_real[ri])) return 3;
    snprintf(h, sizeof h, "%s", rp);
  } else {
    char par[4096]; snprintf(par, sizeof par, "%s", h);
    char *sl = strrchr(par, '/'); if (!sl) return 3; *sl = 0;
    if (!realpath(par, rp) || !inside_root(rp, root_real[ri])) return 3;
  }
  if (strlen(h) >= hn) return 3;
  snprintf(host, hn, "%s", h);
  return 0;
}
static int owner_root(int ri, char *out, size_t n) {
  static const char *sub[3] = {"", "/windows", "/temp"};   /* the game's folder, C:\windows, C:\temp: apart, so they never collide */
  snprintf(out, n, "%s%s", pk_owner_dir, sub[ri]);
  return 0;
}
static int build_owner_path(int ri, char comps[][256], int n, int create_parents, char *host, size_t hn, char *canon, size_t cn) {
  if (!pk_owner_dir[0]) return 0;
  char root[4096]; owner_root(ri, root, sizeof root);
  char h[4096]; snprintf(h, sizeof h, "%s", root);
  if (canon && cn) snprintf(canon, cn, "C:\\%s", root_virt[ri]);
  for (int i = 1; i < n - 1; i++) {
    char actual[256];
    if (!find_entry(h, comps[i], actual)) {
      if (!create_parents) return 0;
      snprintf(actual, sizeof actual, "%s", comps[i]);
    }
    size_t l = strlen(h);
    if (l + 1 + strlen(actual) >= sizeof h) return 0;
    h[l] = '/'; snprintf(h + l + 1, sizeof h - l - 1, "%s", actual);
    if (canon && cn) { size_t cl = strlen(canon); if (cl + 1 + strlen(actual) >= cn) return 0; canon[cl] = '\\'; snprintf(canon + cl + 1, cn - cl - 1, "%s", actual); }
  }
  if (n > 1) {
    char actual[256]; const char *leaf = comps[n - 1];
    if (find_entry(h, leaf, actual)) leaf = actual;
    size_t l = strlen(h);
    if (l + 1 + strlen(leaf) >= sizeof h) return 0;
    h[l] = '/'; snprintf(h + l + 1, sizeof h - l - 1, "%s", leaf);
    if (canon && cn) { size_t cl = strlen(canon); if (cl + 1 + strlen(leaf) >= cn) return 0; canon[cl] = '\\'; snprintf(canon + cl + 1, cn - cl - 1, "%s", leaf); }
  }
  if (strlen(h) >= hn) return 0;
  snprintf(host, hn, "%s", h);
  return 1;
}
static int resolve_read(const char *in, char *host, size_t hn, char *canon, size_t cn) {
  init_roots();
  char comps[64][256]; int n, ri; int err = virtual_parts(in, comps, &n, &ri);
  if (err) return err;
  if (pk_owner_dir[0]) {
    char oh[4096];
    if (build_owner_path(ri, comps, n, 0, oh, sizeof oh, canon, cn)) {
      struct stat st;
      if (!stat(oh, &st)) {
        char rp[4096];
        if (!realpath(oh, rp) || !inside_root(rp, owner_real)) return 3;
        if (strlen(rp) < hn) { snprintf(host, hn, "%s", rp); return 0; }
      }
    }
  }
  return build_app_path(ri, comps, n, 1, host, hn, canon, cn);
}
static int resolve_write(const char *in, char *host, size_t hn, char *canon, size_t cn) {
  init_roots();
  char comps[64][256]; int n, ri; int err = virtual_parts(in, comps, &n, &ri);
  if (err) return err;
  if (pk_owner_dir[0]) {
    char oh[4096];
    if (!build_owner_path(ri, comps, n, 1, oh, sizeof oh, canon, cn)) return 3;
    {
      char par[4096]; snprintf(par, sizeof par, "%s", oh);
      char *sl = strrchr(par, '/'); int have_parent = 0;
      if (sl) {
        *sl = 0;
        struct stat pst;
        if (!stat(par, &pst) && S_ISDIR(pst.st_mode)) have_parent = 1;
        if (!have_parent && n > 1) {
          char ah[4096];
          if (!build_app_path(ri, comps, n - 1, 1, ah, sizeof ah, 0, 0) && !stat(ah, &pst) && S_ISDIR(pst.st_mode)) have_parent = 1;
        }
        if (!have_parent) return 3;
        mkdir_p(par);
      }
    }
    struct stat st;
    if (stat(oh, &st)) {
      char ah[4096], ac[4096];
      if (!build_app_path(ri, comps, n, 1, ah, sizeof ah, ac, sizeof ac)) {
        struct stat ast;
        if (!stat(ah, &ast) && S_ISREG(ast.st_mode)) copy_file(ah, oh);
      }
    }
    char rp[4096];
    if (!realpath(oh, rp)) {
      char par[4096]; snprintf(par, sizeof par, "%s", oh); char *sl = strrchr(par, '/'); if (sl) { *sl = 0; if (!realpath(par, rp) || !inside_root(rp, owner_real)) return 3; }
    } else if (!inside_root(rp, owner_real)) return 3;
    if (strlen(oh) >= hn) return 3;
    snprintf(host, hn, "%s", oh);
    return 0;
  }
  return build_app_path(ri, comps, n, 0, host, hn, canon, cn);
}
int pk_host_path(const char *name, char *host, size_t n) { return resolve_read(name, host, n, 0, 0); }

typedef struct { int used, fd, access, bad; char *whole; } FH;
/* A saved game is written beside the old one, which it replaces only when the game has closed it: a crash or an empty battery in the
   middle leaves the old one. Only in the folder that the game names (PkGame.save_dir). */
#define PART ".part"
static int is_save(const char *host) {
  if (!pk_owner_dir[0] || !pk_game.save_dir) return 0;
  char dir[4200]; for (int i = 0; i < 2; i++) { size_t n = (size_t)snprintf(dir, sizeof dir, "%s/%s/", i ? owner_real : pk_owner_dir, pk_game.save_dir); if (!strncasecmp(host, dir, n)) return 1; }
  return 0;
}
/* The Mac's part of the kit sends saves to the player's other Macs. */
#ifdef PK_NO_WINDOW
static void saves_changed(const char *host) { (void)host; }
#else
#include "sync.h"
static void saves_changed(const char *host) { if (is_save(host)) pk_sync_saves_changed(); }
#endif
#define MAX_FILES 1024
static FH fhs[MAX_FILES];
static FH *fh_get(u32 h) {
  if (h < 0x2000u || (h & 3u)) return 0;
  u32 i = (h - 0x2000u) >> 2; return i < MAX_FILES && fhs[i].used ? &fhs[i] : 0;
}
static u32 fh_new(int fd, int access) {
  for (u32 i = 0; i < MAX_FILES; i++) if (!fhs[i].used) {
    fhs[i] = (FH){1, fd, access, 0, 0}; return 0x2000u + 4 * i;
  }
  return 0xffffffffu;
}
static int gstr(u32 p, char *out, size_t n) {
  if (!p) { if (n) out[0] = 0; return 0; }
  size_t i = 0; for (; i + 1 < n; i++) { char c = (char)L8(p + (u32)i); if (!c) break; out[i] = c; }
  out[i] = 0; return 1;
}
static u32 write_str(u32 p, u32 n, const char *s) {
  size_t l = strlen(s); if (!p || !n) return (u32)l;
  size_t c = l < n - 1 ? l : n - 1;
  for (size_t i = 0; i < c; i++) S8(p + (u32)i, (u8)s[i]);
  S8(p + (u32)c, 0);
  return (u32)l;
}

API(kernel32, GetFileType, 1) {
  u32 h = A(0);
  if (h == 8 || h == 0x0cu || h == 0x10u) return 2;
  return fh_get(h) ? 1 : 0;
}
API(kernel32, CreateFileA, 7) {
  char path[4096], host[4096], canon[4096]; u32 p = A(0);
  if (!gstr(p, path, sizeof path)) { pk_last_error = 3; return 0xffffffffu; }
  u32 acc = A(1), disp = A(4);
  int rd = (acc & 0x80000000u) || (acc & 0x1u), wr = (acc & 0x40000000u) || (acc & 0x2u) || (acc & 0x4u);
  if (!rd && !wr) rd = 1;
  char existing[4096]; int rerr = resolve_read(path, existing, sizeof existing, canon, sizeof canon);
  int have = !rerr;
  struct stat st; int existed = have && !stat(existing, &st);
  if (existed && S_ISDIR(st.st_mode)) { pk_last_error = 5; return 0xffffffffu; }
  if (disp == 1 && existed) { pk_last_error = 80; return 0xffffffffu; }
  int err;
  if (!wr && disp == 3) {
    if (!have) { pk_last_error = (u32)rerr; return 0xffffffffu; }
    snprintf(host, sizeof host, "%s", existing);
  } else {
    if ((disp == 3 || disp == 5) && !existed) { pk_last_error = (u32)(rerr ? rerr : 2); return 0xffffffffu; }
    err = resolve_write(path, host, sizeof host, canon, sizeof canon);
    if (err) { pk_last_error = (u32)err; return 0xffffffffu; }
  }
  int oflags = (rd && wr) ? O_RDWR : wr ? O_WRONLY : O_RDONLY;
  if (disp == 1) oflags |= O_CREAT | O_EXCL;
  else if (disp == 2) oflags |= O_CREAT | O_TRUNC;
  else if (disp == 4) oflags |= O_CREAT;
  else if (disp == 5) oflags |= O_TRUNC;
  char *whole = 0;
  if (disp == 2 && wr && is_save(host) && strlen(host) + sizeof PART < sizeof host) { whole = strdup(host); strcat(host, PART); }
  int fd = open(host, oflags, 0666);
  if (fd < 0) {
    free(whole);
    if (errno == EEXIST) pk_last_error = 80;
    else if (errno == EISDIR) pk_last_error = 5;
    else if (errno == ENOENT) pk_last_error = 2;
    else pk_last_error = 5;
    return 0xffffffffu;
  }
  u32 h = fh_new(fd, rd && wr ? 3 : wr ? 2 : 1);
  if (h == 0xffffffffu) { close(fd); if (whole) { unlink(host); free(whole); } pk_last_error = 8; return 0xffffffffu; }
  fh_get(h)->whole = whole;
  if (pk_game.opened) pk_game.opened(canon);
  pk_last_error = existed && (disp == 2 || disp == 4) ? 183u : 0;
  return h;
}
API(kernel32, CreateFileW, 7) {
  char path[4096]; u32 wp = A(0), a1 = A(1), a2 = A(2), a3 = A(3), a4 = A(4), a5 = A(5), a6 = A(6);
  if (!wp) { pk_last_error = 3; return 0xffffffffu; }
  int n = 0; for (; n + 1 < (int)sizeof path; n++) { u16 c = L16(wp + 2u * (u32)n); if (!c) break; path[n] = c < 0x100 ? (char)c : '?'; }
  path[n] = 0;
  u32 tmp = pk_guest_alloc(4096, 0); if (!tmp) { pk_last_error = 8; return 0xffffffffu; }
  for (int i = 0; i <= n; i++) S8(tmp + (u32)i, (u8)path[i]);
  u32 keep[8]; memcpy(keep, c->r, sizeof keep);
  u32 q = c->r[4] - 32;
  S32(q, 0x7f000000u); S32(q + 4, tmp); S32(q + 8, a1); S32(q + 12, a2); S32(q + 16, a3);
  S32(q + 20, a4); S32(q + 24, a5); S32(q + 28, a6); c->r[4] = q;
  u32 r = win_CreateFileA(c);
  memcpy(c->r, keep, sizeof keep);
  pk_guest_free(tmp);
  return r;
}
API(kernel32, ReadFile, 5) {
  u32 h = A(0), buf = A(1), n = A(2), out = A(3);
  int fd = h == 8 ? 0 : -1; FH *fh = fh_get(h);
  if (fh) fd = fh->fd;
  if (fd < 0) { pk_last_error = 6; return 0; }
  ssize_t got = read(fd, M + buf, n);
  if (got < 0) { pk_last_error = 5; return 0; }
  if (out) S32(out, (u32)got);
  return 1;
}
API(kernel32, WriteFile, 5) {
  u32 h = A(0), buf = A(1), n = A(2), out = A(3);
  int fd = h == 0x0cu ? 1 : h == 0x10u ? 2 : -1; FH *fh = fh_get(h);
  if (fh) { if (!(fh->access & 2)) { pk_last_error = 5; return 0; } fd = fh->fd; }
  if (fd < 0) { pk_last_error = 6; return 0; }
  size_t done = 0;
  while (done < n) {
    ssize_t put = write(fd, M + buf + (u32)done, n - done);
    if (put <= 0) { if (fh) fh->bad = 1; if (out) S32(out, (u32)done); pk_last_error = 5; return 0; }
    done += (size_t)put;
  }
  if (out) S32(out, (u32)done);
  return 1;
}
API(kernel32, SetFilePointer, 4) {
  u32 h = A(0); i32 dist = (i32)A(1); u32 highp = A(2), method = A(3);
  FH *fh = fh_get(h); if (!fh) { pk_last_error = 6; return 0xffffffffu; }
  i64 off = (i64)dist;
  if (highp) off |= (i64)L32(highp) << 32;
  if (method == 1) { off_t cur = lseek(fh->fd, 0, SEEK_CUR); if (cur < 0) { pk_last_error = 6; return 0xffffffffu; } off += (i64)cur; }
  else if (method == 2) { off_t cur = lseek(fh->fd, 0, SEEK_END); if (cur < 0) { pk_last_error = 6; return 0xffffffffu; } off += (i64)cur; }
  else if (method != 0) { pk_last_error = 87; return 0xffffffffu; }
  if (off < 0) { pk_last_error = 131; return 0xffffffffu; }
  off_t pos = lseek(fh->fd, (off_t)off, SEEK_SET);
  if (pos < 0) { pk_last_error = 131; return 0xffffffffu; }
  if (highp) S32(highp, (u32)((u64)pos >> 32));
  return (u32)pos;
}
API(kernel32, GetFileSize, 2) {
  u32 h = A(0), highp = A(1); FH *fh = fh_get(h); if (!fh) { pk_last_error = 6; return 0xffffffffu; }
  struct stat st; if (fstat(fh->fd, &st)) { pk_last_error = 6; return 0xffffffffu; }
  if (highp) S32(highp, (u32)((u64)st.st_size >> 32));
  return (u32)st.st_size;
}
API(kernel32, SetEndOfFile, 1) {
  FH *fh = fh_get(A(0)); if (!fh) { pk_last_error = 6; return 0; }
  off_t pos = lseek(fh->fd, 0, SEEK_CUR); if (pos < 0 || ftruncate(fh->fd, pos)) { pk_last_error = 5; return 0; }
  return 1;
}
API(kernel32, FlushFileBuffers, 1) {
  FH *fh = fh_get(A(0)); if (!fh) { pk_last_error = 6; return 0; }
  return fsync(fh->fd) == 0;
}
typedef struct { int used, fd; u64 size; } MapView;
typedef struct { int used; u32 base, size; } View;
#define MAX_MAPS 32
#define MAX_VIEWS 64
static MapView maps[MAX_MAPS];
static View views[MAX_VIEWS];
static MapView *map_get(u32 h) {
  if (h < 0x8000u || (h & 3u)) return 0;
  u32 i = (h - 0x8000u) >> 2; return i < MAX_MAPS && maps[i].used ? &maps[i] : 0;
}
static int close_mapping(u32 h) {
  MapView *m = map_get(h); if (!m) return 0;
  if (m->fd >= 0) close(m->fd);
  m->used = 0; m->fd = -1; return 1;
}
API(kernel32, CreateFileMappingA, 6) {
  u32 hFile = A(0), out = 0; u64 size = ((u64)A(3) << 32) | A(4);
  int fd = -1;
  if (hFile != 0xffffffffu) {
    FH *fh = fh_get(hFile); if (!fh) { pk_last_error = 6; return 0; }
    if (!size) { struct stat st; if (fstat(fh->fd, &st)) { pk_last_error = 6; return 0; } size = (u64)st.st_size; }
    fd = dup(fh->fd); if (fd < 0) { pk_last_error = 8; return 0; }
  } else if (!size) { pk_last_error = 87; return 0; }
  int slot = -1; for (int i = 0; i < MAX_MAPS; i++) if (!maps[i].used) { slot = i; break; }
  if (slot < 0) { if (fd >= 0) close(fd); pk_last_error = 8; return 0; }
  maps[slot].used = 1; maps[slot].fd = fd; maps[slot].size = size;
  out = 0x8000u + 4u * (u32)slot; pk_last_error = 0; return out;
}
API(kernel32, MapViewOfFile, 5) {
  MapView *m = map_get(A(0)); if (!m) { pk_last_error = 6; return 0; }
  u64 off = ((u64)A(2) << 32) | A(3); u32 bytes = A(4);
  if (off > m->size) { pk_last_error = 5; return 0; }
  u64 n = bytes ? bytes : m->size - off;
  if (n > m->size - off) n = m->size - off;
  if (!n || n > 0x7fffffffu) { pk_last_error = 5; return 0; }
  int slot = -1; for (int i = 0; i < MAX_VIEWS; i++) if (!views[i].used) { slot = i; break; }
  if (slot < 0) { pk_last_error = 8; return 0; }
  u32 base = pk_guest_alloc((u32)n, 1); if (!base) { pk_last_error = 8; return 0; }
  if (m->fd >= 0) {
    u64 done = 0;
    while (done < n) {
      ssize_t got = pread(m->fd, M + base + (u32)done, (size_t)(n - done), (off_t)(off + done));
      if (got <= 0) break;
      done += (u64)got;
    }
  }
  views[slot].used = 1; views[slot].base = base; views[slot].size = (u32)n;
  pk_last_error = 0; return base;
}
API(kernel32, UnmapViewOfFile, 1) {
  u32 base = A(0);
  for (int i = 0; i < MAX_VIEWS; i++) if (views[i].used && views[i].base == base) {
    pk_guest_free(base); views[i].used = 0; pk_last_error = 0; return 1;
  }
  pk_last_error = 6; return 0;
}
API(kernel32, CloseHandle, 1) {
  u32 h = A(0); FH *fh = fh_get(h);
  if (fh) {
    if (fh->whole) {
      char part[4096]; snprintf(part, sizeof part, "%s" PART, fh->whole);
      if (fh->bad) unlink(part); else { fsync(fh->fd); if (rename(part, fh->whole)) { fh->bad = 1; pk_last_error = 5; } else saves_changed(fh->whole); }
      free(fh->whole); fh->whole = 0;
    }
    close(fh->fd); fh->used = 0; return !fh->bad;
  }
  if (close_mapping(h)) return 1;
  if (pk_close_aux_handle(h)) return 1;
  pk_last_error = 6; return 0;
}

static void filetime_from_stat(struct stat *st, u64 *ct, u64 *at, u64 *mt) {
  const u64 base = 11644473600ull;
  *ct = ((u64)st->st_ctime + base) * 10000000ull;
  *at = ((u64)st->st_atime + base) * 10000000ull;
  *mt = ((u64)st->st_mtime + base) * 10000000ull;
}
API(kernel32, GetFileInformationByHandle, 2) {
  FH *fh = fh_get(A(0)); if (!fh) { pk_last_error = 6; return 0; }
  struct stat st; if (fstat(fh->fd, &st)) { pk_last_error = 6; return 0; }
  u32 p = A(1); if (!p) { pk_last_error = 6; return 0; }
  u64 ct, at, mt; filetime_from_stat(&st, &ct, &at, &mt);
  S32(p, S_ISDIR(st.st_mode) ? 0x10u : 0x20u);
  S64(p + 4, ct); S64(p + 12, at); S64(p + 20, mt);
  S32(p + 28, 0x12345678u);
  S32(p + 32, (u32)((u64)st.st_size >> 32)); S32(p + 36, (u32)st.st_size);
  S32(p + 40, (u32)st.st_nlink);
  S32(p + 44, (u32)((u64)st.st_ino >> 32)); S32(p + 48, (u32)st.st_ino);
  pk_last_error = 0; return 1;
}
API(kernel32, PeekNamedPipe, 6) {
  u32 nread = A(3), avail = A(4), left = A(5);
  if (nread) S32(nread, 0); if (avail) S32(avail, 0); if (left) S32(left, 0);
  pk_last_error = 6; return 0;
}
API(kernel32, GetFileAttributesA, 1) {
  char path[4096], host[4096]; gstr(A(0), path, sizeof path);
  int err = resolve_read(path, host, sizeof host, 0, 0);
  if (err) { pk_last_error = (u32)err; return 0xffffffffu; }
  struct stat st; if (stat(host, &st)) { pk_last_error = 2; return 0xffffffffu; }
  return S_ISDIR(st.st_mode) ? 0x10u : 0x20u;       /* ordinary files have the archive mark: some games list only files that have it */
}
API(kernel32, CreateDirectoryA, 2) {
  char path[4096], host[4096]; gstr(A(0), path, sizeof path);
  if (!resolve_read(path, host, sizeof host, 0, 0)) { pk_last_error = 183; return 0; }
  int err = resolve_write(path, host, sizeof host, 0, 0);
  if (err) { pk_last_error = (u32)err; return 0; }
  if (mkdir(host, 0777)) { pk_last_error = errno == ENOENT ? 3 : 5; return 0; }
  return 1;
}
API(kernel32, DeleteFileA, 1) {
  char path[4096], host[4096]; gstr(A(0), path, sizeof path);
  int err = resolve_read(path, host, sizeof host, 0, 0);
  if (err) { pk_last_error = (u32)err; return 0; }
  if (pk_owner_dir[0]) { char rp[4096]; if (!realpath(host, rp) || !inside_root(rp, owner_real)) { pk_last_error = 5; return 0; } }
  struct stat st; if (!stat(host, &st) && S_ISDIR(st.st_mode)) { pk_last_error = 5; return 0; }
  if (unlink(host)) { pk_last_error = 2; return 0; }
  saves_changed(host); return 1;
}
static void make_full(const char *in, char *out, size_t on) {
  char work[8192], cur[4096]; if (!pk_win_name(cur_dir, cur, sizeof cur)) snprintf(cur, sizeof cur, "%s", cur_dir);
  if (!in[0]) snprintf(work, sizeof work, "%s", cur);
  else if (is_abs(in)) {
    if (in[0] == '\\' || in[0] == '/') snprintf(work, sizeof work, "C:%s", in);
    else snprintf(work, sizeof work, "%s", in);
  } else snprintf(work, sizeof work, "%s\\%s", cur, in);
  for (size_t i = 0; work[i]; i++) if (work[i] == '/') work[i] = '\\';
  char drive[3] = "C:"; char *p = work;
  if (isalpha((unsigned char)p[0]) && p[1] == ':') { drive[0] = (char)toupper((unsigned char)p[0]); p += 2; }
  if (*p == '\\') p++;
  char comps[64][256]; int n = 0;
  while (*p) {
    while (*p == '\\') p++;
    if (!*p) break;
    char *b = p; while (*p && *p != '\\') p++;
    size_t l = (size_t)(p - b);
    if (l == 1 && b[0] == '.') continue;
    if (l == 2 && b[0] == '.' && b[1] == '.') { if (n) n--; continue; }
    if (n < 64) { if (l > 255) l = 255; memcpy(comps[n], b, l); comps[n][l] = 0; n++; }
  }
  size_t il = strlen(in); int trailing = il && (in[il - 1] == '\\' || in[il - 1] == '/');
  char tmp[8192]; size_t at = 0; tmp[at++] = drive[0]; tmp[at++] = drive[1];
  if (!n) tmp[at++] = '\\';
  else for (int i = 0; i < n; i++) { tmp[at++] = '\\'; size_t l = strlen(comps[i]); memcpy(tmp + at, comps[i], l); at += l; }
  if (trailing && n) tmp[at++] = '\\';
  tmp[at] = 0; snprintf(out, on, "%s", tmp);
}
API(kernel32, GetCurrentDirectoryA, 2) {
  char now[4096]; if (!pk_win_name(cur_dir, now, sizeof now)) { pk_last_error = 3; return 0; }
  u32 n = A(0), p = A(1); size_t l = strlen(now);
  if (!p || n <= l) return (u32)(l + 1);
  write_str(p, n, now); return (u32)l;
}
API(kernel32, SetCurrentDirectoryA, 1) {
  char path[4096], host[4096], canon[4096]; if (!gstr(A(0), path, sizeof path)) { pk_last_error = 3; return 0; }
  int err = resolve_read(path, host, sizeof host, canon, sizeof canon);
  if (err) { pk_last_error = (u32)err; return 0; }
  struct stat st; if (stat(host, &st) || !S_ISDIR(st.st_mode)) { pk_last_error = 267; return 0; }
  snprintf(cur_dir, sizeof cur_dir, "%s", canon); return 1;
}
API(kernel32, GetFullPathNameA, 4) {
  u32 n = A(1), buf = A(2), partp = A(3); char in[4096], out[8192];
  if (!gstr(A(0), in, sizeof in)) { pk_last_error = 3; return 0; }
  make_full(in, out, sizeof out); size_t l = strlen(out);
  if (!buf || n <= l) { if (partp) S32(partp, 0); return (u32)(l + 1); }
  for (size_t i = 0; i <= l; i++) S8(buf + (u32)i, (u8)out[i]);
  u32 part = 0;
  if (l && out[l - 1] != '\\') {
    const char *sl = strrchr(out, '\\'); size_t off = sl ? (size_t)(sl - out + 1) : 0; part = buf + (u32)off;
  }
  if (partp) S32(partp, part);
  return (u32)l;
}
API(kernel32, SearchPathA, 6) {
  char path[4096], file[4096], host[4096], canon[4096];
  gstr(A(0), path, sizeof path); gstr(A(1), file, sizeof file);
  char combined[4096];
  if (is_abs(file) || strchr(file, '\\') || strchr(file, '/') || !path[0]) snprintf(combined, sizeof combined, "%s", file);
  else snprintf(combined, sizeof combined, "%s\\%s", path, file);
  int err = resolve_read(combined, host, sizeof host, canon, sizeof canon);
  if (err) { pk_last_error = 2; return 0; }
  { char w[4096]; if (pk_win_name(canon, w, sizeof w)) strcpy(canon, w); }
  size_t l = strlen(canon);
  if (!A(4) || A(3) == 0) return (u32)(l + 1);
  if (l + 1 > A(3)) return (u32)(l + 1);
  write_str(A(4), A(3), canon);
  if (A(5)) { char *sl = strrchr(canon, '\\'); S32(A(5), A(4) + (u32)(sl ? sl - canon + 1 : 0)); }
  return (u32)l;
}

static int split_full(const char *p, char comps[][256], char drive[3]) {
  char work[8192]; snprintf(work, sizeof work, "%s", p);
  for (size_t i = 0; work[i]; i++) if (work[i] == '/') work[i] = '\\';
  drive[0] = 'C'; drive[1] = ':'; drive[2] = 0; char *q = work;
  if (isalpha((unsigned char)q[0]) && q[1] == ':') { drive[0] = (char)toupper((unsigned char)q[0]); q += 2; }
  if (*q == '\\') q++;
  int n = 0;
  while (*q) {
    while (*q == '\\') q++;
    if (!*q) break;
    char *b = q; while (*q && *q != '\\') q++;
    size_t l = (size_t)(q - b); if (l > 255) l = 255;
    if (n < 64) { memcpy(comps[n], b, l); comps[n][l] = 0; n++; }
  }
  return n;
}
API(shlwapi, PathRelativePathToA, 5) {
  char from[4096], to[4096], ff[8192], ft[8192], df[3], dt[3], cf[64][256], ct[64][256];
  if (!gstr(A(1), from, sizeof from) || !gstr(A(3), to, sizeof to)) return 0;
  make_full(from, ff, sizeof ff); make_full(to, ft, sizeof ft);
  int nf = split_full(ff, cf, df), nt = split_full(ft, ct, dt);
  if (df[0] != dt[0]) return 0;
  if (!(A(2) & 0x10) && nf > 0) nf--;
  int common = 0; while (common < nf && common < nt && !strcasecmp(cf[common], ct[common])) common++;
  char out[8192]; size_t at = 0;                                    /* "..\\x" upwards, ".\\x" downwards, "." for the same folder */
  if (common == nf) out[at++] = '.';
  for (int i = common; i < nf; i++) { if (i > common) out[at++] = '\\'; out[at++] = '.'; out[at++] = '.'; }
  for (int i = common; i < nt; i++) { size_t l = strlen(ct[i]); out[at++] = '\\'; memcpy(out + at, ct[i], l); at += l; }
  out[at] = 0; write_str(A(0), 260, out); return 1;
}
static void path_join(const char *base, const char *file, char *out, size_t on) {
  char work[8192];
  if (!base[0]) snprintf(work, sizeof work, "%s", file);
  else { size_t l = strlen(base); char last = base[l - 1]; snprintf(work, sizeof work, "%s%s%s", base, (last == '\\' || last == '/') ? "" : "\\", file); }
  for (size_t i = 0; work[i]; i++) if (work[i] == '/') work[i] = '\\';
  char drive[3] = "", *p = work;
  if (isalpha((unsigned char)p[0]) && p[1] == ':') { drive[0] = (char)toupper((unsigned char)p[0]); drive[1] = ':'; p += 2; }
  int root = *p == '\\'; if (root) p++;
  char comps[64][256]; int n = 0;
  while (*p) {
    while (*p == '\\') p++;
    if (!*p) break;
    char *b = p; while (*p && *p != '\\') p++;
    size_t l = (size_t)(p - b);
    if (l == 1 && b[0] == '.') continue;
    if (l == 2 && b[0] == '.' && b[1] == '.') { if (n) n--; else if (!root && n < 64) { memcpy(comps[n], b, 2); comps[n][2] = 0; n++; } continue; }
    if (n < 64) { if (l > 255) l = 255; memcpy(comps[n], b, l); comps[n][l] = 0; n++; }
  }
  size_t il = strlen(work); int trailing = il && (work[il - 1] == '\\');
  char tmp[8192]; size_t at = 0;
  if (drive[0]) { tmp[at++] = drive[0]; tmp[at++] = ':'; }
  if (root) tmp[at++] = '\\';
  for (int i = 0; i < n; i++) { if (i) tmp[at++] = '\\'; size_t l = strlen(comps[i]); memcpy(tmp + at, comps[i], l); at += l; }
  if (trailing && n) tmp[at++] = '\\';
  tmp[at] = 0; snprintf(out, on, "%s", tmp);
}
API(shlwapi, PathCanonicalizeA, 2) {
  char in[4096], out[8192]; if (!gstr(A(1), in, sizeof in)) return 0;
  path_join("", in, out, sizeof out);
  for (size_t i = 0; out[i]; i++) S8(A(0) + (u32)i, (u8)out[i]);
  S8(A(0) + (u32)strlen(out), 0); return 1;
}
API(shlwapi, PathAppendA, 2) {
  char base[4096], file[4096], out[8192]; if (!gstr(A(0), base, sizeof base) || !gstr(A(1), file, sizeof file)) return 0;
  path_join(base, file, out, sizeof out);
  for (size_t i = 0; out[i]; i++) S8(A(0) + (u32)i, (u8)out[i]);
  S8(A(0) + (u32)strlen(out), 0); return 1;
}
API(shlwapi, PathRemoveFileSpecA, 1) {
  char s[4096]; gstr(A(0), s, sizeof s); size_t l = strlen(s);
  if (!l) return 1;
  size_t sl = (size_t)-1; for (size_t i = 0; i < l; i++) if (s[i] == '\\' || s[i] == '/') sl = i;
  if (sl == (size_t)-1) s[0] = 0;
  else if ((sl == 2 && s[1] == ':') || sl == 0) s[sl + 1] = 0;
  else s[sl] = 0;
  for (size_t i = 0;; i++) { S8(A(0) + (u32)i, (u8)s[i]); if (!s[i]) break; }
  return 1;
}
API(shlwapi, PathAddBackslashA, 1) {
  char s[4096]; gstr(A(0), s, sizeof s); size_t l = strlen(s);
  if (!l || s[l - 1] == '\\' || s[l - 1] == '/') return A(0);
  S8(A(0) + (u32)l, '\\'); S8(A(0) + (u32)(l + 1), 0);
  return A(0);
}


static const char *trim_span(const char *s, size_t *n) {
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
  size_t l = strlen(s); while (l && (s[l - 1] == ' ' || s[l - 1] == '\t' || s[l - 1] == '\r' || s[l - 1] == '\n')) l--;
  *n = l; return s;
}
static int section_name(const char *line, char *out, size_t outn) {
  size_t l; const char *s = trim_span(line, &l);
  if (l < 3 || s[0] != '[') return 0;
  const char *e = memchr(s, ']', l); if (!e) return 0;
  const char *name = s + 1; size_t nl = (size_t)(e - name);
  while (nl && (*name == ' ' || *name == '\t')) { name++; nl--; }
  while (nl && (name[nl - 1] == ' ' || name[nl - 1] == '\t')) nl--;
  if (nl >= outn) nl = outn - 1; memcpy(out, name, nl); out[nl] = 0; return 1;
}
static int line_is_comment(const char *line) { size_t l; const char *s = trim_span(line, &l); return l && s[0] == ';'; }
static char *key_of_line(const char *line, char *out, size_t outn) {
  size_t l; const char *s = trim_span(line, &l); if (!l || s[0] == ';' || s[0] == '[') return 0;
  const char *eq = memchr(s, '=', l); if (!eq) return 0;
  size_t kl = (size_t)(eq - s); while (kl && (s[kl - 1] == ' ' || s[kl - 1] == '\t')) kl--;
  if (kl >= outn) kl = outn - 1; memcpy(out, s, kl); out[kl] = 0; return out;
}
static int value_of_line(const char *line, char *out, size_t outn) {
  size_t l; const char *s = trim_span(line, &l); if (!l) return 0;
  const char *eq = memchr(s, '=', l); if (!eq) return 0;
  size_t vl; const char *v = trim_span(eq + 1, &vl);
  if (vl >= 2 && ((v[0] == '"' && v[vl - 1] == '"') || (v[0] == '\'' && v[vl - 1] == '\''))) { v++; vl -= 2; }
  if (vl >= outn) vl = outn - 1; memcpy(out, v, vl); out[vl] = 0; return 1;
}
static int read_all(const char *host, char **buf, size_t *len) {
  int fd = open(host, O_RDONLY); if (fd < 0) return 0;
  struct stat st; if (fstat(fd, &st)) { close(fd); return 0; }
  size_t n = (size_t)st.st_size; char *b = malloc(n + 1); if (!b) { close(fd); return 0; }
  size_t done = 0; while (done < n) { ssize_t r = read(fd, b + done, n - done); if (r <= 0) break; done += (size_t)r; }
  close(fd); b[done] = 0; *buf = b; *len = done; return 1;
}
static int write_all_file(const char *host, const char *buf, size_t len) {
  int fd = open(host, O_WRONLY | O_CREAT | O_TRUNC, 0666); if (fd < 0) return 0;
  size_t done = 0; while (done < len) { ssize_t r = write(fd, buf + done, len - done); if (r <= 0) { close(fd); return 0; } done += (size_t)r; }
  close(fd); return 1;
}
static int mkdir_p(const char *path) {
  char p[4096]; if (!path || !path[0] || strlen(path) >= sizeof p) return 0;
  snprintf(p, sizeof p, "%s", path);
  for (char *q = p + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(p, 0755); *q = '/'; }
  if (mkdir(p, 0755) && errno != EEXIST) return 0;
  return 1;
}
/* The player's own folder: everything the game writes goes there, never into the game's folder. */
int pk_owner_init(void) {
  init_roots();
  if (!pk_owner_dir[0]) return 1;
  if (!mkdir_p(pk_owner_dir)) return 0;
  char rp[4096]; if (realpath(pk_owner_dir, rp)) snprintf(owner_real, sizeof owner_real, "%s", rp);
  return 1;
}
static int ini_query(const char *buf, size_t len, const char *sec, const char *key, int want_keys, int want_secs, char *out, size_t outn, size_t *outlen) {
  char cur[512] = ""; int foundsec = want_secs ? 1 : (*sec == 0), seen = 0; size_t used = 0, i = 0;
  while (i < len) {
    size_t j = i; while (j < len && buf[j] != '\n') j++;
    size_t ll = j - i; while (ll && buf[i + ll - 1] == '\r') ll--;
    char line[4096]; if (ll >= sizeof line) ll = sizeof line - 1;
    memcpy(line, buf + i, ll); line[ll] = 0; i = j + 1;
    char nm[512];
    if (section_name(line, nm, sizeof nm)) {
      snprintf(cur, sizeof cur, "%s", nm);
      if (want_secs) {
        size_t nl = strlen(nm); if (used + nl + 1 > outn) return 0;
        memcpy(out + used, nm, nl); used += nl; out[used++] = 0;
      } else if (sec && !strcasecmp(cur, sec) && !seen) { foundsec = 1; seen = 1; }
      else foundsec = 0;
      continue;
    }
    if (want_secs || !foundsec || !cur[0] || line_is_comment(line)) continue;
    char k[512]; if (!key_of_line(line, k, sizeof k)) continue;
    if (want_keys) {
      size_t kl = strlen(k); if (used + kl + 1 > outn) return 0;
      memcpy(out + used, k, kl); used += kl; out[used++] = 0; continue;
    }
    if (key && !strcasecmp(k, key)) {
      char v[2048]; if (!value_of_line(line, v, sizeof v)) continue;
      size_t vl = strlen(v); if (vl >= outn) vl = outn - 1;
      memcpy(out, v, vl); out[vl] = 0; *outlen = vl; return 1;
    }
  }
  if (want_keys || want_secs) { *outlen = used; return 1; }
  return 0;
}
static int ini_lookup(u32 filep, const char *sec, const char *key, int want_keys, int want_secs, char *out, size_t outn, size_t *outlen) {
  char path[4096], host[4096]; if (!gstr(filep, path, sizeof path)) return 0;
  if (resolve_read(path, host, sizeof host, 0, 0)) return 0;
  char *buf; size_t len; if (!read_all(host, &buf, &len)) return 0;
  int ok = ini_query(buf, len, sec ? sec : "", key, want_keys, want_secs, out, outn, outlen);
  free(buf); return ok;
}
static void put_profile_string(u32 outp, u32 n, const char *s, size_t l) {
  if (!outp || !n) return;
  size_t cnt = l < n - 1 ? l : n - 1;
  for (size_t i = 0; i < cnt; i++) S8(outp + (u32)i, (u8)s[i]);
  S8(outp + (u32)cnt, 0);
}
API(kernel32, GetPrivateProfileStringA, 6) {
  u32 secp = A(0), keyp = A(1), defp = A(2), outp = A(3), n = A(4);
  char sec[512] = "", key[512] = "";
  if (secp) gstr(secp, sec, sizeof sec); if (keyp) gstr(keyp, key, sizeof key);
  int want_secs = !secp && !keyp, want_keys = secp && !keyp;
  char *out = malloc(65536); if (!out) return 0; size_t len = 0; int found = 0;
  if (want_secs) found = ini_lookup(A(5), 0, 0, 0, 1, out, 65536, &len);
  else if (want_keys) found = ini_lookup(A(5), sec, 0, 1, 0, out, 65536, &len);
  else found = ini_lookup(A(5), sec, key, 0, 0, out, 65536, &len);
  if (!found) {
    char def[2048] = ""; if (defp) gstr(defp, def, sizeof def);
    size_t dl; const char *ds = trim_span(def, &dl); if (dl >= sizeof def) dl = sizeof def - 1;
    memcpy(out, ds, dl); out[dl] = 0; len = dl;
  }
  if (!outp || !n) { free(out); return (want_keys || want_secs) ? (u32)len : (found ? (u32)len : 0); }
  put_profile_string(outp, n, out, len);
  free(out);
  return (u32)(len < n - 1 ? len : n - 1);
}
API(kernel32, GetPrivateProfileIntA, 4) {
  char sec[512] = "", key[512] = "", val[2048] = ""; size_t len = 0;
  u32 secp = A(0), keyp = A(1); i32 def = (i32)A(2);
  if (secp) gstr(secp, sec, sizeof sec); if (keyp) gstr(keyp, key, sizeof key);
  if (!sec[0] || !key[0] || !ini_lookup(A(3), sec, key, 0, 0, val, sizeof val, &len)) return (u32)def;
  if (!val[0]) return (u32)def;
  char *end; long long v;
  if (val[0] == '0' && (val[1] == 'x' || val[1] == 'X')) v = strtoll(val + 2, &end, 16);
  else v = strtoll(val, &end, 10);
  if (end == val) return 0;
  return (u32)v;
}
int pk_ini_int(const char *file, const char *section, const char *key, int def) {
  char host[4096], *buf; size_t len, vl = 0; char val[2048];
  if (resolve_read(file, host, sizeof host, 0, 0)) return def;
  if (!read_all(host, &buf, &len)) return def;
  int found = ini_query(buf, len, section, key, 0, 0, val, sizeof val, &vl); free(buf);
  if (!found || !val[0]) return def;
  char *end; long long v;
  if (val[0] == '0' && (val[1] == 'x' || val[1] == 'X')) v = strtoll(val + 2, &end, 16);
  else v = strtoll(val, &end, 10);
  if (end == val) return 0;
  return (int)v;
}
int pk_ini_str(const char *file, const char *section, const char *key, const char *def, char *out, size_t n) {
  char host[4096], *buf; size_t len, vl = 0; char val[2048];
  if (!out || !n) return 0;
  out[0] = 0;
  if (!resolve_read(file, host, sizeof host, 0, 0) && read_all(host, &buf, &len)) {
    int found = ini_query(buf, len, section, key, 0, 0, val, sizeof val, &vl); free(buf);
    if (found) { snprintf(out, n, "%s", val); return 1; }
  }
  if (def) snprintf(out, n, "%s", def);
  return 0;
}

static char **split_lines(char *buf, size_t len, int *n) {
  int cap = 8; char **v = malloc((size_t)cap * sizeof *v); int k = 0, i = 0;
  while ((size_t)i < len) {
    int j = i; while ((size_t)j < len && buf[j] != '\n') j++;
    size_t ll = (size_t)(j - i); while (ll && buf[i + (int)ll - 1] == '\r') ll--;
    char *s = malloc(ll + 1); memcpy(s, buf + i, ll); s[ll] = 0;
    if (k == cap) { cap *= 2; v = realloc(v, (size_t)cap * sizeof *v); }
    v[k++] = s; i = j + 1;
  }
  *n = k; return v;
}
static int section_match_line(const char *line, const char *want) {
  char nm[512]; return section_name(line, nm, sizeof nm) && !strcasecmp(nm, want);
}
static int key_match_line(const char *line, const char *want) {
  char k[512]; return key_of_line(line, k, sizeof k) && !strcasecmp(k, want);
}
static int ini_set_path(const char *path, const char *sec, const char *key, const char *val, int has_key, int has_val) {
  char host[4096];
  int err = resolve_write(path, host, sizeof host, 0, 0);
  if (err) { pk_last_error = (u32)err; return 0; }
  char *buf = 0; size_t len = 0; if (access(host, F_OK) == 0) { if (!read_all(host, &buf, &len)) { pk_last_error = 5; return 0; } }
  if (!buf) { buf = malloc(1); buf[0] = 0; len = 0; }
  int n; char **lines = split_lines(buf, len, &n);
  int cap = n + 4; char **out = malloc((size_t)cap * sizeof *out); int m = 0;
  int start = -1, end = n;
  for (int i = 0; i < n; i++) if (section_match_line(lines[i], sec)) { start = i + 1; break; }
  if (start >= 0) { for (int i = start; i < n; i++) { char nm[512]; if (section_name(lines[i], nm, sizeof nm)) { end = i; break; } } }
  int keyidx = -1;
  if (has_key && start >= 0) for (int i = start; i < end; i++) if (!line_is_comment(lines[i]) && key_match_line(lines[i], key)) { keyidx = i; break; }
  for (int i = 0; i < n; i++) {
    if (keyidx == i && has_val) {
      size_t l = strlen(key) + 1 + strlen(val) + 1; char *s = malloc(l);
      snprintf(s, l, "%s=%s", key, val); out[m++] = s;
    } else if (keyidx == i) {
      /* removed */
    } else out[m++] = strdup(lines[i]);
    if (start >= 0 && i == end - 1 && start > 0 && keyidx < 0 && has_val && has_key) {
      size_t l = strlen(key) + 1 + strlen(val) + 1; char *s = malloc(l);
      snprintf(s, l, "%s=%s", key, val); out[m++] = s;
    }
  }
  if (has_key && has_val && start < 0) {
    size_t l = strlen(sec) + 3; char *s = malloc(l); snprintf(s, l, "[%s]", sec); out[m++] = s;
    l = strlen(key) + 1 + strlen(val) + 1; s = malloc(l); snprintf(s, l, "%s=%s", key, val); out[m++] = s;
  } else if (has_key && has_val && start >= 0 && keyidx < 0 && end == start) {
    size_t l = strlen(key) + 1 + strlen(val) + 1; char *s = malloc(l); snprintf(s, l, "%s=%s", key, val); out[m++] = s;
  }
  size_t total = 0; for (int i = 0; i < m; i++) total += strlen(out[i]) + 2;
  char *newbuf = malloc(total + 2); size_t at = 0;
  for (int i = 0; i < m; i++) { size_t l = strlen(out[i]); memcpy(newbuf + at, out[i], l); at += l; newbuf[at++] = '\r'; newbuf[at++] = '\n'; free(out[i]); }
  newbuf[at] = 0;
  int ok = write_all_file(host, newbuf, at);
  free(newbuf); free(out); for (int i = 0; i < n; i++) free(lines[i]); free(lines); free(buf);
  if (!ok) { pk_last_error = 5; return 0; }
  return 1;
}
API(kernel32, WritePrivateProfileStringA, 4) {
  u32 secp = A(0), keyp = A(1), valp = A(2), filep = A(3);
  char sec[512], key[512], val[2048], path[4096];
  if (!gstr(secp, sec, sizeof sec)) return 0;
  int has_key = keyp && gstr(keyp, key, sizeof key), has_val = valp && gstr(valp, val, sizeof val);
  if (!gstr(filep, path, sizeof path)) return 0;
  return ini_set_path(path, sec, key, val, has_key, has_val);
}
int pk_ini_set(const char *file, const char *section, const char *key, const char *value) {
  if (!file || !section || !key) return 0;
  return ini_set_path(file, section, key, value ? value : "", 1, value != 0);
}

typedef struct { char name[260]; char host[4096]; } FindEnt;
typedef struct {
  int used, exact, done, dot;
  u32 handle;
  FindEnt *ents; int n, next;                       /* merged, sorted, no duplicates */
  char pat[260], name[260];
  u32 attrs, size;
  u64 ct, at, mt;
} FindH;
#define MAX_FINDS 64
static FindH finds[MAX_FINDS];
static FindH *find_get(u32 h) {
  if (h < 0x3000u || (h & 3u)) return 0;
  u32 i = (h - 0x3000u) >> 2; return i < MAX_FINDS && finds[i].used ? &finds[i] : 0;
}
static void fill_find(u32 out, const char *name, u32 attrs, u32 size, u64 ct, u64 at, u64 mt) {
  for (u32 i = 0; i < 320; i++) S8(out + i, 0);
  S32(out, attrs); S64(out + 4, ct); S64(out + 12, at); S64(out + 20, mt);
  S32(out + 28, 0); S32(out + 32, size);
  for (size_t i = 0; name[i] && i < 259; i++) S8(out + 44 + (u32)i, (u8)name[i]);
}
static int wildcard(const char *name, const char *pat) {
  if (!strcmp(pat, "*") || !strcmp(pat, "*.*")) return 1;
  while (*pat) {
    if (*pat == '*') {
      while (*pat == '*') pat++;
      if (!*pat) return 1;
      for (; *name; name++) if (wildcard(name, pat)) return 1;
      return 0;
    }
    if (!*name) return 0;
    if (*pat != '?' && tolower((unsigned char)*name) != tolower((unsigned char)*pat)) return 0;
    name++; pat++;
  }
  return !*name;
}
static int by_name(const struct dirent **a, const struct dirent **b) { return strcasecmp((*a)->d_name, (*b)->d_name); }
static int ent_cmp(const void *a, const void *b) { return strcasecmp(((const FindEnt *)a)->name, ((const FindEnt *)b)->name); }
static void free_find(FindH *f) { free(f->ents); f->ents = 0; f->n = 0; f->used = 0; }
static int next_find(FindH *f, u32 out) {
  if (f->exact) {
    if (f->done) return 0; f->done = 1;
    fill_find(out, f->name, f->attrs, f->size, f->ct, f->at, f->mt); return 1;
  }
  if (f->dot < 2) {
    const char *nm = f->dot == 0 ? "." : ".."; f->dot++;
    if (wildcard(nm, f->pat)) { fill_find(out, nm, 0x10, 0, 0, 0, 0); return 1; }
  }
  while (f->next < f->n) {
    FindEnt *e = &f->ents[f->next++];
    if (!strcmp(e->name, ".") || !strcmp(e->name, "..")) continue;
    char name[260]; if (!pk_win_name(e->name, name, sizeof name) || !wildcard(name, f->pat)) continue;
    char path[4096]; snprintf(path, sizeof path, "%s/%s", e->host, e->name);
    struct stat st; if (stat(path, &st)) continue;
    u64 ct, at, mt; filetime_from_stat(&st, &ct, &at, &mt);
    fill_find(out, name, S_ISDIR(st.st_mode) ? 0x10u : 0x20u, S_ISDIR(st.st_mode) ? 0 : (u32)st.st_size, ct, at, mt);
    return 1;
  }
  return 0;
}
API(kernel32, FindFirstFileA, 2) {
  char path[4096]; if (!gstr(A(0), path, sizeof path)) { pk_last_error = 2; return 0xffffffffu; }
  char work[4096]; snprintf(work, sizeof work, "%s", path);
  for (size_t i = 0; work[i]; i++) if (work[i] == '/') work[i] = '\\';
  char dirpart[4096] = "", pat[260] = "";
  char *sl = strrchr(work, '\\');
  if (sl) { size_t l = (size_t)(sl - work); if (l >= sizeof dirpart) l = sizeof dirpart - 1; memcpy(dirpart, work, l); dirpart[l] = 0; snprintf(pat, sizeof pat, "%s", sl + 1); }
  else snprintf(pat, sizeof pat, "%s", work);
  int haswild = strchr(pat, '*') || strchr(pat, '?');
  FindH *f = 0; for (int i = 0; i < MAX_FINDS; i++) if (!finds[i].used) { f = &finds[i]; break; }
  if (!f) { pk_last_error = 8; return 0xffffffffu; }
  memset(f, 0, sizeof *f);
  char host[4096];
  if (!haswild) {
    char canon[4096]; int err = resolve_read(path, host, sizeof host, canon, sizeof canon);
    if (err) { pk_last_error = (u32)err; return 0xffffffffu; }
    struct stat st; if (stat(host, &st)) { pk_last_error = 2; return 0xffffffffu; }
    const char *base = strrchr(host, '/'); base = base ? base + 1 : host;
    f->exact = 1; f->attrs = S_ISDIR(st.st_mode) ? 0x10u : 0x20u; f->size = S_ISDIR(st.st_mode) ? 0 : (u32)st.st_size;
    filetime_from_stat(&st, &f->ct, &f->at, &f->mt); if (!pk_win_name(base, f->name, sizeof f->name)) return 0xffffffffu;
    f->used = 1; f->handle = 0x3000u + 4u * (u32)(f - finds); if (next_find(f, A(1))) { pk_last_error = 0; return f->handle; }
    f->used = 0; pk_last_error = 2; return 0xffffffffu;
  }
  char dpath[4096]; if (dirpart[0]) snprintf(dpath, sizeof dpath, "%s", dirpart); else snprintf(dpath, sizeof dpath, ".");
  char comps[64][256]; int dn, dri; int derr = virtual_parts(dpath, comps, &dn, &dri);
  if (derr) { pk_last_error = 3; return 0xffffffffu; }
  char ohost[4096], ahost[4096]; int ohave = 0, ahave = 0;
  if (pk_owner_dir[0] && build_owner_path(dri, comps, dn, 0, ohost, sizeof ohost, 0, 0)) {
    struct stat st; if (!stat(ohost, &st) && S_ISDIR(st.st_mode)) ohave = 1;
  }
  if (!build_app_path(dri, comps, dn, 1, ahost, sizeof ahost, 0, 0)) {
    struct stat st; if (!stat(ahost, &st) && S_ISDIR(st.st_mode)) ahave = 1;
  }
  if (!ohave && !ahave) { pk_last_error = 3; return 0xffffffffu; }
  struct dirent **olist = 0, **alist = 0; int on = 0, an = 0;
  if (ohave) { on = scandir(ohost, &olist, 0, by_name); if (on < 0) on = 0; }
  if (ahave) { an = scandir(ahost, &alist, 0, by_name); if (an < 0) an = 0; }
  FindEnt *ents = 0; int en = 0, cap = 0;
  for (int i = 0; i < on; i++) {
    const char *nm = olist[i]->d_name; if (!strcmp(nm, ".") || !strcmp(nm, "..")) continue;
    if (en == cap) { cap = cap ? cap * 2 : 32; ents = realloc(ents, (size_t)cap * sizeof *ents); }
    snprintf(ents[en].name, sizeof ents[en].name, "%s", nm); snprintf(ents[en].host, sizeof ents[en].host, "%s", ohost); en++;
  }
  for (int i = 0; i < an; i++) {
    const char *nm = alist[i]->d_name; if (!strcmp(nm, ".") || !strcmp(nm, "..")) continue;
    int dup = 0; for (int k = 0; k < en; k++) if (!strcasecmp(ents[k].name, nm)) { dup = 1; break; }
    if (dup) continue;
    if (en == cap) { cap = cap ? cap * 2 : 32; ents = realloc(ents, (size_t)cap * sizeof *ents); }
    snprintf(ents[en].name, sizeof ents[en].name, "%s", nm); snprintf(ents[en].host, sizeof ents[en].host, "%s", ahost); en++;
  }
  qsort(ents, (size_t)en, sizeof *ents, ent_cmp);
  for (int i = 0; i < on; i++) free(olist[i]); free(olist);
  for (int i = 0; i < an; i++) free(alist[i]); free(alist);
  f->ents = ents; f->n = en; f->used = 1; snprintf(f->pat, sizeof f->pat, "%s", pat);
  f->handle = 0x3000u + 4u * (u32)(f - finds);
  if (next_find(f, A(1))) { pk_last_error = 0; return f->handle; }
  free_find(f); pk_last_error = 2; return 0xffffffffu;
}
API(kernel32, FindNextFileA, 2) {
  FindH *f = find_get(A(0)); if (!f) { pk_last_error = 6; return 0; }
  if (next_find(f, A(1))) return 1;
  pk_last_error = 18; return 0;
}
API(kernel32, FindClose, 1) {
  FindH *f = find_get(A(0)); if (!f) { pk_last_error = 6; return 0; }
  free_find(f); return 1;
}

API(kernel32, GetWindowsDirectoryA, 2) { const char *s = "C:\\windows"; size_t l = strlen(s); if (!A(0) || A(1) <= l) return 0; write_str(A(0), A(1), s); return (u32)l; }
API(kernel32, GetSystemDirectoryA, 2) { const char *s = "C:\\windows\\system32"; size_t l = strlen(s); if (!A(0) || A(1) <= l) return 0; write_str(A(0), A(1), s); return (u32)l; }
API(kernel32, GetTempPathA, 2) { const char *s = "C:\\temp\\"; size_t l = strlen(s); if (A(1) && A(0)) write_str(A(1), A(0), s); return (u32)l; }
API(kernel32, GetModuleFileNameA, 3) {
  const char *own = pk_library_file(A(0)); char s[512]; snprintf(s, sizeof s, "C:\\%s\\%s", pk_game.dir, own ? own : pk_game.exe); size_t l = strlen(s);
  if (!A(1) || !A(2)) { pk_last_error = 122; return 0; }
  write_str(A(1), A(2), s);
  return (u32)(l < A(2) ? l : A(2) - 1);
}


/* The registry: the values that the game's description lists, read only. */
#define REG_HANDLES 64
static char reg_open[REG_HANDLES][256]; static int reg_n;
static u32 reg_open_key(u32 hkey, u32 sub, u32 res) {
  char s[256]; if (!gstr(sub, s, sizeof s)) return 2;
  char full[512];
  if (hkey >= 0x1200u && hkey < 0x1200u + (u32)reg_n) snprintf(full, sizeof full, "%s\\%s", reg_open[hkey - 0x1200u], s); else snprintf(full, sizeof full, "%s", s);
  size_t l = strlen(full); while (l && full[l - 1] == '\\') full[--l] = 0;
  for (const PkReg *r = pk_game.reg; r && r->key; r++) if (!strncasecmp(r->key, full, l) && (!r->key[l] || r->key[l] == '\\')) {
    int i = 0; while (i < reg_n && strcasecmp(reg_open[i], full)) i++;
    if (i == reg_n) { if (reg_n == REG_HANDLES) return 8; snprintf(reg_open[reg_n++], sizeof reg_open[0], "%s", full); }
    if (res) S32(res, 0x1200u + (u32)i);
    return 0;
  }
  return 2;
}
API(advapi32, RegOpenKeyA, 3) { return reg_open_key(A(0), A(1), A(2)); }
API(advapi32, RegOpenKeyExA, 5) { return reg_open_key(A(0), A(1), A(4)); }
API(advapi32, RegQueryValueExA, 6) {
  u32 h = A(0) - 0x1200u, typep = A(3), datap = A(4), sizep = A(5); char name[256];
  if (h >= (u32)reg_n || !gstr(A(1), name, sizeof name)) return 6;
  for (const PkReg *r = pk_game.reg; r && r->key; r++) if (!strcasecmp(r->key, reg_open[h]) && !strcasecmp(r->name, name)) {
    u32 need = r->text ? (u32)strlen(r->text) + 1 : 4;
    if (typep) S32(typep, r->text ? 1 : 4);
    if (datap && sizep && L32(sizep) < need) { S32(sizep, need); return 234; }
    if (datap) { if (r->text) memcpy(M + datap, r->text, need); else S32(datap, r->number); }
    if (sizep) S32(sizep, need);
    return 0;
  }
  return 2;
}
API(advapi32, RegCloseKey, 1) { return 0; }

/* Disk space. Games only want to know whether a saved game fits. 2 GB is the most that old programs expect. */
API(kernel32, GetDiskFreeSpaceA, 5) {
  u32 sectors = A(1), bytes = A(2), clusters = A(3), total = A(4);
  if (sectors) S32(sectors, 64); if (bytes) S32(bytes, 512);
  if (clusters) S32(clusters, 65526); if (total) S32(total, 65526);
  return 1;
}
API(kernel32, GetDiskFreeSpaceExA, 4) {
  for (u32 i = 1; i < 4; i++) if (A(i)) S64(A(i), 65526ull * 64 * 512);
  return 1;
}
API(kernel32, GetDriveTypeA, 1) { return 3; }                     /* a fixed disk */
