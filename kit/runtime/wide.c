/* The W forms of Windows functions: the text becomes one byte a character and the A form does the work. A file's name with other letters than
   the Western ones becomes UTF-8, which files.c understands as well. */
#include <stdio.h>
#include <string.h>
#include "win.h"

/* Calls the A form with the same arguments; those named in texts (bit = number) are texts. */
u32 pk_utf8_wide(u32 src, u32 n, u32 dst, u32 room), pk_wide_utf8(u32 src, u32 n, u32 dst, u32 room);       /* kernel32.c */
extern int pk_wide_names;            /* files.c */
static u32 narrow(C *c, const char *dll, const char *name, u32 texts) {
  WinApi *f = win_find(dll, name); if (!f) pk_die("Windows function %s is not written yet", name);
  u32 a[16], made[16]; for (int i = 0; i < f->argc; i++) {
    a[i] = A(i); made[i] = 0; if (!(texts >> i & 1) || a[i] < 0x10000u) continue;
    u32 n = 0; while (L16(a[i] + 2 * n)) n++;
    u32 other = 0; for (u32 k = 0; k < n; k++) other |= L16(a[i] + 2 * k) >> 8;
    made[i] = pk_guest_alloc(other ? 3 * n + 1 : n + 1, 0); if (!made[i]) pk_die("out of guest memory");
    if (other) pk_wide_utf8(a[i], n + 1, made[i], 3 * n + 1); else for (u32 k = 0; k <= n; k++) S8(made[i] + k, L16(a[i] + 2 * k));
    a[i] = made[i];
  }
  u32 sp = c->r[4], q = sp - 4 * (u32)f->argc - 4; S32(q, L32(sp)); for (int i = 0; i < f->argc; i++) S32(q + 4 + 4 * (u32)i, a[i]);
  c->r[4] = q; u32 r = f->fn(c); c->r[4] = sp; for (int i = 0; i < f->argc; i++) if (made[i]) pk_guest_free(made[i]);
  return r;
}
/* WIN32_FIND_DATA: the A form's names (260 and 14 letters at 44) become twice as wide. */
static u32 find(C *c, const char *name, u32 texts) {
  u32 out = A(1), tmp = pk_guest_alloc(320, 1), sp = c->r[4]; if (!tmp) pk_die("out of guest memory");
  S32(sp + 8, tmp); pk_wide_names = 1; u32 r = narrow(c, "kernel32", name, texts); pk_wide_names = 0; S32(sp + 8, out);
  if (r && r != 0xffffffffu) { memcpy(M + out, M + tmp, 44); memset(M + out + 44, 0, 548); u32 n = 0; while (n < 259 && L8(tmp + 44 + n)) n++; pk_utf8_wide(tmp + 44, n, out + 44, 259); for (u32 i = 0; i < 14; i++) S16(out + 564 + 2 * i, L8(tmp + 304 + i)); }
  pk_guest_free(tmp); return r;
}
API(kernel32, CreateFileW, 7) { return narrow(c, "kernel32", "CreateFileA", 1); }
API(kernel32, FindFirstFileW, 2) { return find(c, "FindFirstFileA", 1); }
API(kernel32, FindNextFileW, 2) { return find(c, "FindNextFileA", 0); }
API(kernel32, CreateDirectoryW, 2) { return narrow(c, "kernel32", "CreateDirectoryA", 1); }
API(kernel32, DeleteFileW, 1) { return narrow(c, "kernel32", "DeleteFileA", 1); }
API(kernel32, GetDiskFreeSpaceExW, 4) { return narrow(c, "kernel32", "GetDiskFreeSpaceExA", 1); }
API(user32, MessageBoxW, 4) { return narrow(c, "user32", "MessageBoxA", 6); }
API(user32, SetWindowTextW, 2) { return narrow(c, "user32", "SetWindowTextA", 2); }
