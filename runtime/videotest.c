/* Decode one Bink video directly through the translated DLL, for tools/videotest.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "win.h"

static u64 fnv1a(const u8 *p, size_t n) {
  u64 h = 1469598103934665603ull;
  for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
  return h;
}
static u32 bcall(C *c, const char *name, int n, ...) {
  u32 fn; if (!r3_bink_export(name, &fn)) r3_die("the video library has no %s", name);
  u32 a[8], sp = c->r[4], q; va_list ap;
  va_start(ap, n); for (int i = 0; i < n; i++) a[i] = va_arg(ap, u32); va_end(ap);
  q = sp - 4 - 4 * (u32)n;
  S32(q, 0x7f000000u); for (int i = 0; i < n; i++) S32(q + 4 + 4 * i, a[i]);
  c->r[4] = q; r3_call(c, fn);
  if (c->r[4] != sp) r3_die("%s left the stack wrong", name);
  return c->r[0];
}
void r3_videotest_run(C *c) {
  const char *name = getenv("R3_VIDEOTEST"); if (!name || !name[0]) r3_die("no video name");
  u32 path = r3_guest_alloc((u32)strlen(name) + 1, 1);
  for (u32 i = 0; ; i++) { S8(path + i, (u8)name[i]); if (!name[i]) break; }
  u32 b = bcall(c, "_BinkOpen@8", 2, path, 0x01080000u);
  if (!b) r3_die("%s did not open", name);
  u32 w = L32(b), h = L32(b + 4), frames = L32(b + 8);
  printf("video %s %ux%u %u frames\n", name, w, h, frames);
  u32 pitch = w * 4, rawbuf = r3_guest_alloc(pitch * h + 0x10000, 1);
  if (!rawbuf) r3_die("out of memory for a video buffer");
  u32 buf = (rawbuf + 0xffffu) & ~0xffffu;
  const char *raw = getenv("R3_VIDEOTEST_RAW"), *fs = getenv("R3_VIDEOTEST_FRAME");
  u32 save = fs ? (u32)strtoul(fs, 0, 0) : frames / 2;
  for (u32 f = 0; f < frames; f++) {
    bcall(c, "_BinkWait@4", 1, b);
    bcall(c, "_BinkDoFrame@4", 1, b);
    u32 r = bcall(c, "_BinkCopyToBuffer@28", 7, b, buf, pitch, h, 0, 0, 3);
    if (r) r3_die("_BinkCopyToBuffer failed at frame %u: %u", f, r);
    if (f % 50 == 0) printf("frame %u %016llx\n", f, (unsigned long long)fnv1a(M + buf, (size_t)pitch * h));
    if (raw && f == save) {
      FILE *o = fopen(raw, "wb"); if (!o) r3_die("cannot write %s", raw);
      fwrite(&w, 4, 1, o); fwrite(&h, 4, 1, o); fwrite(M + buf, 1, (size_t)pitch * h, o); fclose(o);
    }
    bcall(c, "_BinkNextFrame@4", 1, b);
  }
  bcall(c, "_BinkClose@4", 1, b);
  printf("done %s\n", name); fflush(0);
}
