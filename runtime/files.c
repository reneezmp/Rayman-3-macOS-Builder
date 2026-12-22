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
#include "app.h"
#include "trophies.h"

static char cur_dir[4096] = "C:\\Rayman3";
static const char *root_virt[3] = {"Rayman3", "windows", "temp"};
static char root_real[3][4096];
static int roots_ready;
char r3_level_file[256];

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
  roots_ready = 1;
  const char *r[3] = {r3_game_dir, r3_windows_dir, r3_temp_dir};
  for (int i = 0; i < 3; i++) if (!realpath(r[i], root_real[i])) snprintf(root_real[i], sizeof root_real[i], "%s", r[i]);
  if (r3_app_mode && r3_owner_dir[0] && !realpath(r3_owner_dir, owner_real)) snprintf(owner_real, sizeof owner_real, "%s", r3_owner_dir);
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
static int virtual_parts(const char *in, char comps[][256], int *np, int *ri) {
  char work[4096];
  if (strlen(in) >= sizeof work) return 3;
  if (!is_abs(in)) snprintf(work, sizeof work, "%s\\%s", cur_dir, in);
  else snprintf(work, sizeof work, "%s", in);
  if (parse_abs(work, comps, np) || !*np) return 3;
  *ri = -1;
  for (int i = 0; i < 3; i++) if (!strcasecmp(comps[0], root_virt[i])) { *ri = i; break; }
  return *ri < 0 ? 3 : 0;
}
static int build_app_path(int ri, char comps[][256], int n, int must_exist, char *host, size_t hn, char *canon, size_t cn) {
  const char *r[3] = {r3_game_dir, r3_windows_dir, r3_temp_dir};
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
  static const char *sub[3] = {"", "/windows", "/temp"};   /* C:\Rayman3, C:\windows, C:\temp: apart, so they never collide */
  snprintf(out, n, "%s%s", r3_owner_dir, sub[ri]);
  return 0;
}
static int build_owner_path(int ri, char comps[][256], int n, int create_parents, char *host, size_t hn, char *canon, size_t cn) {
  if (!r3_app_mode || !r3_owner_dir[0]) return 0;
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
  if (r3_app_mode) {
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
  if (r3_app_mode) {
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
int r3_host_path(const char *name, char *host, size_t n) { return resolve_read(name, host, n, 0, 0); }

typedef struct { int used, fd, access; } FH;
#define MAX_FILES 1024
static FH fhs[MAX_FILES];
static FH *fh_get(u32 h) {
  if (h < 0x2000u || (h & 3u)) return 0;
  u32 i = (h - 0x2000u) >> 2; return i < MAX_FILES && fhs[i].used ? &fhs[i] : 0;
}
static u32 fh_new(int fd, int access) {
  for (u32 i = 0; i < MAX_FILES; i++) if (!fhs[i].used) {
    fhs[i].used = 1; fhs[i].fd = fd; fhs[i].access = access; return 0x2000u + 4 * i;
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
static void track_level(const char *p) {
  const char *b = strrchr(p, '\\'); if (!b) b = strrchr(p, '/'); b = b ? b + 1 : p;
  const char *e = strrchr(b, '.'); if (!e || strcasecmp(e, ".lvl")) return;
  if (!strcasecmp(b, "fix.lvl") || !strcasecmp(b, "transit.lvl")) return;
  snprintf(r3_level_file, sizeof r3_level_file, "%s", b);
  if (r3_app_mode) r3_trophies_level(r3_level_file);
}
API(kernel32, CreateFileA, 7) {
  char path[4096], host[4096], canon[4096]; u32 p = A(0);
  if (!gstr(p, path, sizeof path)) { r3_last_error = 3; return 0xffffffffu; }
  u32 acc = A(1), disp = A(4);
  int rd = (acc & 0x80000000u) || (acc & 0x1u), wr = (acc & 0x40000000u) || (acc & 0x2u) || (acc & 0x4u);
  if (!rd && !wr) rd = 1;
  char existing[4096]; int rerr = resolve_read(path, existing, sizeof existing, canon, sizeof canon);
  int have = !rerr;
  struct stat st; int existed = have && !stat(existing, &st);
  if (existed && S_ISDIR(st.st_mode)) { r3_last_error = 5; return 0xffffffffu; }
  if (disp == 1 && existed) { r3_last_error = 80; return 0xffffffffu; }
  int err;
  if (!wr && disp == 3) {
    if (!have) { r3_last_error = (u32)rerr; return 0xffffffffu; }
    snprintf(host, sizeof host, "%s", existing);
  } else {
    if ((disp == 3 || disp == 5) && !existed) { r3_last_error = (u32)(rerr ? rerr : 2); return 0xffffffffu; }
    err = resolve_write(path, host, sizeof host, canon, sizeof canon);
    if (err) { r3_last_error = (u32)err; return 0xffffffffu; }
  }
  int oflags = (rd && wr) ? O_RDWR : wr ? O_WRONLY : O_RDONLY;
  if (disp == 1) oflags |= O_CREAT | O_EXCL;
  else if (disp == 2) oflags |= O_CREAT | O_TRUNC;
  else if (disp == 4) oflags |= O_CREAT;
  else if (disp == 5) oflags |= O_TRUNC;
  int track_save = (wr && r3_app_mode) ? r3_sync_save_preopen(host) : 0;
  int fd = open(host, oflags, 0666);
  if (fd < 0) {
    if (track_save) r3_sync_save_open_failed(host);
    if (errno == EEXIST) r3_last_error = 80;
    else if (errno == EISDIR) r3_last_error = 5;
    else if (errno == ENOENT) r3_last_error = 2;
    else r3_last_error = 5;
    return 0xffffffffu;
  }
  u32 h = fh_new(fd, rd && wr ? 3 : wr ? 2 : 1);
  if (h == 0xffffffffu) { if (track_save) r3_sync_save_open_failed(host); close(fd); r3_last_error = 8; return 0xffffffffu; }
  track_level(canon);
  r3_last_error = existed && (disp == 2 || disp == 4) ? 183u : 0;
  return h;
}
API(kernel32, CreateFileW, 7) {
  char path[4096]; u32 wp = A(0), a1 = A(1), a2 = A(2), a3 = A(3), a4 = A(4), a5 = A(5), a6 = A(6);
  if (!wp) { r3_last_error = 3; return 0xffffffffu; }
  int n = 0; for (; n + 1 < (int)sizeof path; n++) { u16 c = L16(wp + 2u * (u32)n); if (!c) break; path[n] = c < 0x100 ? (char)c : '?'; }
  path[n] = 0;
  u32 tmp = r3_guest_alloc(4096, 0); if (!tmp) { r3_last_error = 8; return 0xffffffffu; }
  for (int i = 0; i <= n; i++) S8(tmp + (u32)i, (u8)path[i]);
  u32 keep[8]; memcpy(keep, c->r, sizeof keep);
  u32 q = c->r[4] - 32;
  S32(q, 0x7f000000u); S32(q + 4, tmp); S32(q + 8, a1); S32(q + 12, a2); S32(q + 16, a3);
  S32(q + 20, a4); S32(q + 24, a5); S32(q + 28, a6); c->r[4] = q;
  u32 r = win_CreateFileA(c);
  memcpy(c->r, keep, sizeof keep);
  r3_guest_free(tmp);
  return r;
}
API(kernel32, ReadFile, 5) {
  u32 h = A(0), buf = A(1), n = A(2), out = A(3);
  int fd = h == 8 ? 0 : -1; FH *fh = fh_get(h);
  if (fh) fd = fh->fd;
  if (fd < 0) { r3_last_error = 6; return 0; }
  ssize_t got = read(fd, M + buf, n);
  if (got < 0) { r3_last_error = 5; return 0; }
  if (out) S32(out, (u32)got);
  return 1;
}
API(kernel32, WriteFile, 5) {
  u32 h = A(0), buf = A(1), n = A(2), out = A(3);
  int fd = h == 0x0cu ? 1 : h == 0x10u ? 2 : -1; FH *fh = fh_get(h);
  if (fh) { if (!(fh->access & 2)) { r3_last_error = 5; return 0; } fd = fh->fd; }
  if (fd < 0) { r3_last_error = 6; return 0; }
  size_t done = 0;
  while (done < n) {
    ssize_t put = write(fd, M + buf + (u32)done, n - done);
    if (put <= 0) { if (out) S32(out, (u32)done); r3_last_error = 5; return 0; }
    done += (size_t)put;
  }
  if (out) S32(out, (u32)done);
  return 1;
}
API(kernel32, SetFilePointer, 4) {
  u32 h = A(0); i32 dist = (i32)A(1); u32 highp = A(2), method = A(3);
  FH *fh = fh_get(h); if (!fh) { r3_last_error = 6; return 0xffffffffu; }
  i64 off = (i64)dist;
  if (highp) off |= (i64)L32(highp) << 32;
  if (method == 1) { off_t cur = lseek(fh->fd, 0, SEEK_CUR); if (cur < 0) { r3_last_error = 6; return 0xffffffffu; } off += (i64)cur; }
  else if (method == 2) { off_t cur = lseek(fh->fd, 0, SEEK_END); if (cur < 0) { r3_last_error = 6; return 0xffffffffu; } off += (i64)cur; }
  else if (method != 0) { r3_last_error = 87; return 0xffffffffu; }
  if (off < 0) { r3_last_error = 131; return 0xffffffffu; }
  off_t pos = lseek(fh->fd, (off_t)off, SEEK_SET);
  if (pos < 0) { r3_last_error = 131; return 0xffffffffu; }
  if (highp) S32(highp, (u32)((u64)pos >> 32));
  return (u32)pos;
}
API(kernel32, GetFileSize, 2) {
  u32 h = A(0), highp = A(1); FH *fh = fh_get(h); if (!fh) { r3_last_error = 6; return 0xffffffffu; }
  struct stat st; if (fstat(fh->fd, &st)) { r3_last_error = 6; return 0xffffffffu; }
  if (highp) S32(highp, (u32)((u64)st.st_size >> 32));
  return (u32)st.st_size;
}
API(kernel32, SetEndOfFile, 1) {
  FH *fh = fh_get(A(0)); if (!fh) { r3_last_error = 6; return 0; }
  off_t pos = lseek(fh->fd, 0, SEEK_CUR); if (pos < 0 || ftruncate(fh->fd, pos)) { r3_last_error = 5; return 0; }
  return 1;
}
API(kernel32, FlushFileBuffers, 1) {
  FH *fh = fh_get(A(0)); if (!fh) { r3_last_error = 6; return 0; }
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
    FH *fh = fh_get(hFile); if (!fh) { r3_last_error = 6; return 0; }
    if (!size) { struct stat st; if (fstat(fh->fd, &st)) { r3_last_error = 6; return 0; } size = (u64)st.st_size; }
    fd = dup(fh->fd); if (fd < 0) { r3_last_error = 8; return 0; }
  } else if (!size) { r3_last_error = 87; return 0; }
  int slot = -1; for (int i = 0; i < MAX_MAPS; i++) if (!maps[i].used) { slot = i; break; }
  if (slot < 0) { if (fd >= 0) close(fd); r3_last_error = 8; return 0; }
  maps[slot].used = 1; maps[slot].fd = fd; maps[slot].size = size;
  out = 0x8000u + 4u * (u32)slot; r3_last_error = 0; return out;
}
API(kernel32, MapViewOfFile, 5) {
  MapView *m = map_get(A(0)); if (!m) { r3_last_error = 6; return 0; }
  u64 off = ((u64)A(2) << 32) | A(3); u32 bytes = A(4);
  if (off > m->size) { r3_last_error = 5; return 0; }
  u64 n = bytes ? bytes : m->size - off;
  if (n > m->size - off) n = m->size - off;
  if (!n || n > 0x7fffffffu) { r3_last_error = 5; return 0; }
  int slot = -1; for (int i = 0; i < MAX_VIEWS; i++) if (!views[i].used) { slot = i; break; }
  if (slot < 0) { r3_last_error = 8; return 0; }
  u32 base = r3_guest_alloc((u32)n, 1); if (!base) { r3_last_error = 8; return 0; }
  if (m->fd >= 0) {
    u64 done = 0;
    while (done < n) {
      ssize_t got = pread(m->fd, M + base + (u32)done, (size_t)(n - done), (off_t)(off + done));
      if (got <= 0) break;
      done += (u64)got;
    }
  }
  views[slot].used = 1; views[slot].base = base; views[slot].size = (u32)n;
  r3_last_error = 0; return base;
}
API(kernel32, UnmapViewOfFile, 1) {
  u32 base = A(0);
  for (int i = 0; i < MAX_VIEWS; i++) if (views[i].used && views[i].base == base) {
    r3_guest_free(base); views[i].used = 0; r3_last_error = 0; return 1;
  }
  r3_last_error = 6; return 0;
}
API(kernel32, CloseHandle, 1) {
  u32 h = A(0);
  if (h == 8 || h == 0x0cu || h == 0x10u) return 1;
  FH *fh = fh_get(h); if (fh) {
    char fpath[4096]; int got_save = 0;
    if ((fh->access & 2) && r3_app_mode) got_save = fcntl(fh->fd, F_GETPATH, fpath) == 0;
    close(fh->fd); fh->used = 0; fh->fd = -1;
    if (got_save) r3_sync_save_closed(fpath);
    return 1;
  }
  if (close_mapping(h)) return 1;
  if (r3_close_aux_handle(h)) return 1;
  r3_last_error = 6; return 0;
}

static void filetime_from_stat(struct stat *st, u64 *ct, u64 *at, u64 *mt) {
  const u64 base = 11644473600ull;
  *ct = ((u64)st->st_ctime + base) * 10000000ull;
  *at = ((u64)st->st_atime + base) * 10000000ull;
  *mt = ((u64)st->st_mtime + base) * 10000000ull;
}
API(kernel32, GetFileInformationByHandle, 2) {
  FH *fh = fh_get(A(0)); if (!fh) { r3_last_error = 6; return 0; }
  struct stat st; if (fstat(fh->fd, &st)) { r3_last_error = 6; return 0; }
  u32 p = A(1); if (!p) { r3_last_error = 6; return 0; }
  u64 ct, at, mt; filetime_from_stat(&st, &ct, &at, &mt);
  S32(p, S_ISDIR(st.st_mode) ? 0x10u : 0x20u);
  S64(p + 4, ct); S64(p + 12, at); S64(p + 20, mt);
  S32(p + 28, 0x12345678u);
  S32(p + 32, (u32)((u64)st.st_size >> 32)); S32(p + 36, (u32)st.st_size);
  S32(p + 40, (u32)st.st_nlink);
  S32(p + 44, (u32)((u64)st.st_ino >> 32)); S32(p + 48, (u32)st.st_ino);
  r3_last_error = 0; return 1;
}
API(kernel32, PeekNamedPipe, 6) {
  u32 nread = A(3), avail = A(4), left = A(5);
  if (nread) S32(nread, 0); if (avail) S32(avail, 0); if (left) S32(left, 0);
  r3_last_error = 6; return 0;
}
API(kernel32, GetFileAttributesA, 1) {
  char path[4096], host[4096]; gstr(A(0), path, sizeof path);
  int err = resolve_read(path, host, sizeof host, 0, 0);
  if (err) { r3_last_error = (u32)err; return 0xffffffffu; }
  struct stat st; if (stat(host, &st)) { r3_last_error = 2; return 0xffffffffu; }
  return S_ISDIR(st.st_mode) ? 0x10u : 0x20u;       /* ordinary files have the archive mark: the game lists only saved games that have it */
}
API(kernel32, CreateDirectoryA, 2) {
  char path[4096], host[4096]; gstr(A(0), path, sizeof path);
  if (!resolve_read(path, host, sizeof host, 0, 0)) { r3_last_error = 183; return 0; }
  int err = resolve_write(path, host, sizeof host, 0, 0);
  if (err) { r3_last_error = (u32)err; return 0; }
  if (mkdir(host, 0777)) { r3_last_error = errno == ENOENT ? 3 : 5; return 0; }
  return 1;
}
API(kernel32, DeleteFileA, 1) {
  char path[4096], host[4096]; gstr(A(0), path, sizeof path);
  int err = resolve_read(path, host, sizeof host, 0, 0);
  if (err) { r3_last_error = (u32)err; return 0; }
  if (r3_app_mode) { char rp[4096]; if (!realpath(host, rp) || !inside_root(rp, owner_real)) { r3_last_error = 5; return 0; } }
  struct stat st; if (!stat(host, &st) && S_ISDIR(st.st_mode)) { r3_last_error = 5; return 0; }
  if (unlink(host)) { r3_last_error = 2; return 0; }
  return 1;
}
static void make_full(const char *in, char *out, size_t on) {
  char work[8192];
  if (!in[0]) snprintf(work, sizeof work, "%s", cur_dir);
  else if (is_abs(in)) {
    if (in[0] == '\\' || in[0] == '/') snprintf(work, sizeof work, "C:%s", in);
    else snprintf(work, sizeof work, "%s", in);
  } else snprintf(work, sizeof work, "%s\\%s", cur_dir, in);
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
  u32 n = A(0), p = A(1); size_t l = strlen(cur_dir);
  if (!p || n <= l) return (u32)(l + 1);
  write_str(p, n, cur_dir); return (u32)l;
}
API(kernel32, SetCurrentDirectoryA, 1) {
  char path[4096], host[4096], canon[4096]; if (!gstr(A(0), path, sizeof path)) { r3_last_error = 3; return 0; }
  int err = resolve_read(path, host, sizeof host, canon, sizeof canon);
  if (err) { r3_last_error = (u32)err; return 0; }
  struct stat st; if (stat(host, &st) || !S_ISDIR(st.st_mode)) { r3_last_error = 267; return 0; }
  snprintf(cur_dir, sizeof cur_dir, "%s", canon); return 1;
}
API(kernel32, GetFullPathNameA, 4) {
  u32 n = A(1), buf = A(2), partp = A(3); char in[4096], out[8192];
  if (!gstr(A(0), in, sizeof in)) { r3_last_error = 3; return 0; }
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
  if (err) { r3_last_error = 2; return 0; }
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
/* The app's owner folder.  The first start makes it with the two settings files; an existing folder
   is never touched. */
/* The game refuses to start without these keys.  The rest of ubi.ini has built-in
   defaults.  Import Saves replaces this file with the old play folder's own ubi.ini. */
static int write_default_ubi(void) {
  char dir[4096], dst[4096], body[2048];
  snprintf(dir, sizeof dir, "%s/windows/Ubisoft", r3_owner_dir);
  if (!mkdir_p(dir)) return 0;
  snprintf(dst, sizeof dst, "%s/ubi.ini", dir);
  const char *lang = r3_first_language();
  int n = snprintf(body, sizeof body,
    "; Rayman 3 first-start defaults. Import Saves copies the old play folder's ubi.ini over this file.\r\n"
    "[Rayman3]\r\n"
    "; The game stops if any of these four keys is missing.\r\n"
    "Gli_Mode=1 - 2048 x 1536 x 32\r\n"
    "Adapter=0\r\n"
    "Identifier=AEB2CDD4-6E41-43EA-941C-8361CC760781\r\n"
    "VignettesFile=Vignette.cnt\r\n"
    "Language=%s\r\n", lang ? lang : "English");
  if (n <= 0 || n >= (int)sizeof body) return 0;
  return write_all_file(dst, body, (size_t)n);
}
int r3_owner_init(void) {
  if (!r3_app_mode || !r3_owner_dir[0]) return 1;
  int ok = 1;
  struct stat st; int had = !stat(r3_owner_dir, &st);
  if (had) {
    if (!S_ISDIR(st.st_mode)) return 0;
    char ubi[4096]; struct stat ust;
    snprintf(ubi, sizeof ubi, "%s/windows/Ubisoft/ubi.ini", r3_owner_dir);
    if (stat(ubi, &ust)) ok = write_default_ubi();
  } else if (!mkdir_p(r3_owner_dir)) {
    ok = 0;
  } else {
    char path[4096];
    snprintf(path, sizeof path, "%s/display.ini", r3_owner_dir);
    if (!write_all_file(path, default_display, sizeof default_display - 1)) ok = 0;
    snprintf(path, sizeof path, "%s/controller.ini", r3_owner_dir);
    if (!write_all_file(path, default_controller, sizeof default_controller - 1)) ok = 0;
    if (ok) ok = write_default_ubi();
  }
  /* The menus read the language before this folder exists.  Resolve it again
     now that it is there: a throwaway HOME below /tmp is a symlink path. */
  if (ok) {
    char rp[4096];
    if (realpath(r3_owner_dir, rp)) snprintf(owner_real, sizeof owner_real, "%s", rp);
  }
  return ok;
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
int r3_ini_int(const char *file, const char *section, const char *key, int def) {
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
int r3_ini_str(const char *file, const char *section, const char *key, const char *def, char *out, size_t n) {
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
  if (err) { r3_last_error = (u32)err; return 0; }
  char *buf = 0; size_t len = 0; if (access(host, F_OK) == 0) { if (!read_all(host, &buf, &len)) { r3_last_error = 5; return 0; } }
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
  if (!ok) { r3_last_error = 5; return 0; }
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
int r3_ini_set(const char *file, const char *section, const char *key, const char *value) {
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
  S32(out + 28, size >> 32); S32(out + 32, size);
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
    if (!wildcard(e->name, f->pat)) continue;
    char path[4096]; snprintf(path, sizeof path, "%s/%s", e->host, e->name);
    struct stat st; if (stat(path, &st)) continue;
    u64 ct, at, mt; filetime_from_stat(&st, &ct, &at, &mt);
    fill_find(out, e->name, S_ISDIR(st.st_mode) ? 0x10u : 0x20u, S_ISDIR(st.st_mode) ? 0 : (u32)st.st_size, ct, at, mt);
    return 1;
  }
  return 0;
}
API(kernel32, FindFirstFileA, 2) {
  char path[4096]; if (!gstr(A(0), path, sizeof path)) { r3_last_error = 2; return 0xffffffffu; }
  char work[4096]; snprintf(work, sizeof work, "%s", path);
  for (size_t i = 0; work[i]; i++) if (work[i] == '/') work[i] = '\\';
  char dirpart[4096] = "", pat[260] = "";
  char *sl = strrchr(work, '\\');
  if (sl) { size_t l = (size_t)(sl - work); if (l >= sizeof dirpart) l = sizeof dirpart - 1; memcpy(dirpart, work, l); dirpart[l] = 0; snprintf(pat, sizeof pat, "%s", sl + 1); }
  else snprintf(pat, sizeof pat, "%s", work);
  int haswild = strchr(pat, '*') || strchr(pat, '?');
  FindH *f = 0; for (int i = 0; i < MAX_FINDS; i++) if (!finds[i].used) { f = &finds[i]; break; }
  if (!f) { r3_last_error = 8; return 0xffffffffu; }
  memset(f, 0, sizeof *f);
  char host[4096];
  if (!haswild) {
    char canon[4096]; int err = resolve_read(path, host, sizeof host, canon, sizeof canon);
    if (err) { r3_last_error = (u32)err; return 0xffffffffu; }
    struct stat st; if (stat(host, &st)) { r3_last_error = 2; return 0xffffffffu; }
    const char *base = strrchr(host, '/'); base = base ? base + 1 : host;
    f->used = 1; f->exact = 1; f->attrs = S_ISDIR(st.st_mode) ? 0x10u : 0x20u; f->size = S_ISDIR(st.st_mode) ? 0 : (u32)st.st_size;
    filetime_from_stat(&st, &f->ct, &f->at, &f->mt); snprintf(f->name, sizeof f->name, "%s", base);
    f->handle = 0x3000u + 4u * (u32)(f - finds); if (next_find(f, A(1))) { r3_last_error = 0; return f->handle; }
    f->used = 0; r3_last_error = 2; return 0xffffffffu;
  }
  char dpath[4096]; if (dirpart[0]) snprintf(dpath, sizeof dpath, "%s", dirpart); else snprintf(dpath, sizeof dpath, ".");
  char comps[64][256]; int dn, dri; int derr = virtual_parts(dpath, comps, &dn, &dri);
  if (derr) { r3_last_error = 3; return 0xffffffffu; }
  char ohost[4096], ahost[4096]; int ohave = 0, ahave = 0;
  if (r3_app_mode && build_owner_path(dri, comps, dn, 0, ohost, sizeof ohost, 0, 0)) {
    struct stat st; if (!stat(ohost, &st) && S_ISDIR(st.st_mode)) ohave = 1;
  }
  if (!build_app_path(dri, comps, dn, 1, ahost, sizeof ahost, 0, 0)) {
    struct stat st; if (!stat(ahost, &st) && S_ISDIR(st.st_mode)) ahave = 1;
  }
  if (!ohave && !ahave) { r3_last_error = 3; return 0xffffffffu; }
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
  if (next_find(f, A(1))) { r3_last_error = 0; return f->handle; }
  free_find(f); r3_last_error = 2; return 0xffffffffu;
}
API(kernel32, FindNextFileA, 2) {
  FindH *f = find_get(A(0)); if (!f) { r3_last_error = 6; return 0; }
  if (next_find(f, A(1))) return 1;
  r3_last_error = 18; return 0;
}
API(kernel32, FindClose, 1) {
  FindH *f = find_get(A(0)); if (!f) { r3_last_error = 6; return 0; }
  free_find(f); return 1;
}

API(kernel32, GetWindowsDirectoryA, 2) { const char *s = "C:\\windows"; size_t l = strlen(s); if (!A(0) || A(1) <= l) return 0; write_str(A(0), A(1), s); return (u32)l; }
API(kernel32, GetSystemDirectoryA, 2) { const char *s = "C:\\windows\\system32"; size_t l = strlen(s); if (!A(0) || A(1) <= l) return 0; write_str(A(0), A(1), s); return (u32)l; }
API(kernel32, GetTempPathA, 2) { const char *s = "C:\\temp\\"; size_t l = strlen(s); if (A(1) && A(0)) write_str(A(1), A(0), s); return (u32)l; }
API(kernel32, GetModuleFileNameA, 3) {
  const char *s = "C:\\Rayman3\\Rayman3.exe"; size_t l = strlen(s);
  if (!A(1) || !A(2)) { r3_last_error = 122; return 0; }
  write_str(A(1), A(2), s);
  return (u32)(l < A(2) ? l : A(2) - 1);
}


/* A video is just its width, height and two black pictures for now. */
static u32 bink_open(C *c) {
  char path[4096], host[4096]; if (!gstr(A(0), path, sizeof path)) return 0;
  if (resolve_read(path, host, sizeof host, 0, 0)) return 0;
  int fd = open(host, O_RDONLY); if (fd < 0) return 0;
  u8 h[44]; ssize_t got = read(fd, h, sizeof h); close(fd); if (got < 28) return 0;
  u32 width, height; memcpy(&width, h + 20, 4); memcpy(&height, h + 24, 4);
  u32 b = r3_guest_alloc(16, 0); if (!b) return 0;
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
static void reg_bink_video(void) __attribute__((constructor));
static void reg_bink_video(void) {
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

#define REG_KEY_HANDLE 0x1234u
static int reg_subkey_ok(const char *s) {
  char a[256]; size_t i = 0; for (; s[i] && i + 1 < sizeof a; i++) a[i] = s[i] == '/' ? '\\' : (char)tolower((unsigned char)s[i]); a[i] = 0;
  static const char *const want[] = {"software\\ubi soft\\rayman 3", "software\\microsoft\\direct3d", 0};
  for (int k = 0; want[k]; k++) if (!strcmp(a, want[k])) return 1;
  return 0;
}
API(advapi32, RegOpenKeyA, 3) {
  u32 hkey = A(0), sub = A(1), res = A(2); char s[512];
  if (hkey != 0x80000002u) { r3_last_error = 2; return 2; }
  if (!gstr(sub, s, sizeof s) || !reg_subkey_ok(s)) { r3_last_error = 2; return 2; }
  if (res) S32(res, REG_KEY_HANDLE);
  r3_last_error = 0; return 0;
}
API(advapi32, RegOpenKeyExA, 5) {
  u32 hkey = A(0), sub = A(1), res = A(4); char s[512];
  if (hkey != 0x80000002u) return 2;
  if (!gstr(sub, s, sizeof s) || !reg_subkey_ok(s)) { r3_last_error = 2; return 2; }
  if (res) S32(res, REG_KEY_HANDLE);
  r3_last_error = 0; return 0;
}
API(advapi32, RegQueryValueExA, 6) {
  u32 hkey = A(0), namep = A(1), typep = A(3), datap = A(4), sizep = A(5);
  char name[256]; if (hkey != REG_KEY_HANDLE || !gstr(namep, name, sizeof name)) return 6;
  u32 need = 0, type = 0, val = 0; char str[32];
  if (!strcasecmp(name, "CompleteInstall")) { need = 4; type = 4; val = 1; }
  else if (!strcasecmp(name, "InstallDir")) { snprintf(str, sizeof str, "C:\\Rayman3"); need = (u32)strlen(str) + 1; type = 1; }
  else return 2;
  if (sizep && L32(sizep) < need) { S32(sizep, need); return 234; }
  if (typep) S32(typep, type);
  if (datap) {
    if (type == 4) S32(datap, val);
    else for (u32 i = 0; i < need; i++) S8(datap + i, (u8)(i < need - 1 ? str[i] : 0));
  }
  if (sizep) S32(sizep, need);
  return 0;
}
API(advapi32, RegCloseKey, 1) { (void)A(0); return 0; }

/* Disk space. The game only wants to know whether a saved game fits. 2 GB is the most that old programs expect. */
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
