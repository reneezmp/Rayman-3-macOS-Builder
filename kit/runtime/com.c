/* COM objects, their method tables and the log of calls. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "com.h"
static FILE *log_file; static u32 log_buf[65536], log_n, serial; static int log_asked;
static void log_out(void) { if (log_file && log_n) fwrite(log_buf, 4, log_n, log_file); log_n = 0; if (log_file) fflush(log_file); }
static int logging(void) {
  if (!log_asked) {
    log_asked = 1; const char *p = getenv("PK_COMLOG");
    if (p && *p) { log_file = fopen(p, "wb"); if (!log_file) pk_die("cannot open the log of calls %s", p); atexit(log_out); }
  }
  return log_file != 0;
}
void com_log(u32 v) { log_buf[log_n++] = v; if (log_n == sizeof log_buf / sizeof *log_buf) { fwrite(log_buf, 4, log_n, log_file); log_n = 0; } }
void com_log_values(int argument, u32 p, int count) {
  if (p <= 0xffffu) return;
  com_log(0xE0000000u | (u32)argument << 16 | (u32)count); for (int i = 0; i < count; i++) com_log(L32(p + 4u * (u32)i));
}
u32 com_call(C *c, ComKind *k, int method) {
  u32 n = k->log ? ++serial : 0, id = (u32)(k->log - 1 + method); int log = k->log && logging();
  if (log) {
    u32 sp = c->r[4]; com_log(0xC0000000u | id); com_log(n); com_log((u32)pk_current_tid()); com_log(pk_clock_read()); com_log(L32(sp));
    for (int i = 0; i < k->methods[method].argc; i++) com_log(L32(sp + 4u + 4u * (u32)i));
    if (k->log_more) k->log_more(c, method, 0);
  }
  u32 r = k->call(c, method);
  if (log) { com_log(0xD0000000u | id); com_log(n); com_log(r); if (k->log_more) k->log_more(c, method, 1); }
  if (k->done) k->done(c, method);
  return r;
}

u32 com_new(ComKind *k, u32 size) {
  if (!k->table) {
    k->table = pk_guest_alloc(4u * (u32)k->n, 0); if (!k->table) pk_die("out of guest memory for a method table");
    for (int i = 0; i < k->n; i++) S32(k->table + 4u * (u32)i, win_com_token(k, i));
  }
  u32 o = pk_guest_alloc(size < sizeof(ComHeader) ? (u32)sizeof(ComHeader) : size, 1); if (!o) return 0;
  S32(o, k->table); S32(o + 4, 1); return o;
}
static void destroy(ComKind *k, u32 o) { if (k->gone) k->gone(o); pk_guest_free(o); }
u32 com_ref(u32 o) { if (!o) return 0; u32 n = L32(o + 4) + 1; S32(o + 4, n); return n; }
u32 com_release(ComKind *k, u32 o) {
  if (!o) return 0;
  u32 n = L32(o + 4); if (n > 1) { S32(o + 4, n - 1); return n - 1; }
  S32(o + 4, 0); if (!L32(o + 8)) destroy(k, o);
  return 0;
}
void com_bind(u32 o) { if (o) S32(o + 8, L32(o + 8) + 1); }
void com_unbind(ComKind *k, u32 o) {
  if (!o) return;
  u32 n = L32(o + 8) - 1; S32(o + 8, n); if (!n && !L32(o + 4)) destroy(k, o);
}
u32 com_basic(C *c, ComKind *k, int method) {
  u32 o = A(0);
  if (method == 0) { com_ref(o); if (A(2)) S32(A(2), o); return 0; }
  return method == 1 ? com_ref(o) : com_release(k, o);
}
