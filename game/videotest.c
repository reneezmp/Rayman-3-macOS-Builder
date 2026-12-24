/* For tools/videotest.sh: PK_VIDEOTEST=<video> decodes it through the translated Bink library alone and prints a checksum of every
   50th picture. PK_VIDEOTEST_RAW=<file> also keeps one picture, the middle one or number PK_VIDEOTEST_FRAME.
   Call game_videotest() first in game.c's start(): the program ends here, before the game or a window. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "win.h"
#include "game.h"

static u64 fnv1a(const u8 *p, size_t n) {
  u64 h = 1469598103934665603ull;
  for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
  return h;
}
static u32 bcall(C *c, const char *name, int n, ...) {
  u32 fn = win_token("binkw32.dll", name); if (!fn) pk_die("the video library has no %s", name);
  u32 sp = c->r[4], q = sp - 4 - 4 * (u32)n;
  va_list ap; va_start(ap, n); for (int i = 0; i < n; i++) S32(q + 4 + 4 * (u32)i, va_arg(ap, u32)); va_end(ap);
  S32(q, PK_TOKENS); c->r[4] = q; pk_call(c, fn);
  if (c->r[4] != sp) pk_die("%s left the stack wrong", name);
  return c->r[0];
}
/* Made to look like a Windows function, so that the kit can run it as the game's main thread: the library has then started. */
API(videotest, decode, 0) {
  const char *name = getenv("PK_VIDEOTEST");
  u32 path = pk_guest_alloc((u32)strlen(name) + 1, 1); memcpy(M + path, name, strlen(name) + 1);
  u32 b = bcall(c, "_BinkOpen@8", 2, path, 0x01080000u);
  if (!b) pk_die("%s did not open", name);
  u32 w = L32(b), h = L32(b + 4), frames = L32(b + 8), pitch = w * 4;
  printf("video %s %ux%u %u frames\n", name, w, h, frames);
  u32 room = pk_guest_alloc(pitch * h + 0x10000, 1); if (!room) pk_die("out of memory for a video picture");
  u32 buf = (room + 0xffffu) & ~0xffffu;        /* the same alignment in the Windows reference */
  const char *raw = getenv("PK_VIDEOTEST_RAW"), *fs = getenv("PK_VIDEOTEST_FRAME");
  u32 keep = fs ? (u32)strtoul(fs, 0, 0) : frames / 2;
  for (u32 f = 0; f < frames; f++) {
    bcall(c, "_BinkWait@4", 1, b);
    bcall(c, "_BinkDoFrame@4", 1, b);
    u32 r = bcall(c, "_BinkCopyToBuffer@28", 7, b, buf, pitch, h, 0, 0, 3);
    if (r) pk_die("_BinkCopyToBuffer failed at frame %u: %u", f, r);
    if (f % 50 == 0) printf("frame %u %016llx\n", f, (unsigned long long)fnv1a(M + buf, (size_t)pitch * h));
    if (raw && f == keep) {
      FILE *o = fopen(raw, "wb"); if (!o) pk_die("cannot write %s", raw);
      fwrite(&w, 4, 1, o); fwrite(&h, 4, 1, o); fwrite(M + buf, 1, (size_t)pitch * h, o); fclose(o);
    }
    bcall(c, "_BinkNextFrame@4", 1, b);
  }
  bcall(c, "_BinkClose@4", 1, b);
  printf("done %s\n", name);
  return 0;                                     /* the exit code */
}
void game_videotest(void) {
  const char *name = getenv("PK_VIDEOTEST"); if (!name || !*name) return;
  if (!pk_library("binkw32.dll")) pk_die("the video test needs the Bink library: not with PK_NOVIDEO");
  pk_run_main(win_token("videotest", "decode"));
  pk_die("the video test returned");
}
