/* ole32 and shell32. */
#include <stdio.h>
#include "win.h"

static int co_count;
API(ole32, CoInitialize, 1) { return co_count++ ? 1u : 0u; }    /* S_OK, then S_FALSE */
API(ole32, CoUninitialize, 0) { if (co_count) co_count--; return 0; }

static void gstr(u32 p, char *out, size_t n) {
  size_t i = 0; for (; p && i + 1 < n; i++) { char ch = (char)L8(p + (u32)i); if (!ch) break; out[i] = ch; }
  out[i] = 0;
}
/* Nothing is opened: say what was asked for and report success. */
API(shell32, ShellExecuteA, 6) {
  char verb[64], file[1024], par[1024]; gstr(A(1), verb, sizeof verb); gstr(A(2), file, sizeof file); gstr(A(3), par, sizeof par);
  fprintf(stderr, "ShellExecute (not done): %s \"%s\" %s\n", verb, file, par);
  return 33;
}
