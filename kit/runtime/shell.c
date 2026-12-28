/* ole32 and shell32. */
#include <stdio.h>
#include "com.h"
#include "game.h"
#include "win.h"

static int co_count;
API(ole32, CoInitialize, 1) { return co_count++ ? 1u : 0u; }    /* S_OK, then S_FALSE */
API(ole32, CoUninitialize, 0) { if (co_count) co_count--; return 0; }

/* Objects that a program asks for by number: the parts that have any say so. */
static int (*com_makers[8])(u32 guid, u32 as, u32 out); static int ncom_makers;
void pk_com_maker(int (*f)(u32 guid, u32 as, u32 out)) { if (ncom_makers < 8) com_makers[ncom_makers++] = f; }
API(ole32, CoCreateInstance, 5) {
  u32 id = A(0), out = A(4); if (!id || !out) return 0x80070057u; S32(out, 0);
  for (int i = 0; i < ncom_makers; i++) if (com_makers[i](id, A(3), out)) return 0;
  fprintf(stderr, "CoCreateInstance: no class %08x-%04x-%04x\n", L32(id), L16(id + 4), L16(id + 6)); return 0x80040154u;       /* REGDB_E_CLASSNOTREG */
}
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
/* The player's documents: here the game's own folder, so that what it saves there lies with everything else of the player. */
static void malloc_gone(u32 o) { (void)o; }
static u32 malloc_call(C *c, int k);
static const ComMethod malloc_methods[] = {{"QueryInterface", 3}, {"AddRef", 1}, {"Release", 1}, {"Alloc", 2}, {"Realloc", 3}, {"Free", 2}, {"GetSize", 2}, {"DidAlloc", 2}, {"HeapMinimize", 1}};
static ComKind malloc_kind = {.name = "IMalloc", .methods = malloc_methods, .n = 9, .call = malloc_call, .gone = malloc_gone};
static u32 malloc_call(C *c, int k) {
  if (k < 3) return com_basic(c, &malloc_kind, k);
  if (k == 3) return pk_guest_alloc(A(1), 0);
  if (k == 5) { if (A(1)) pk_guest_free(A(1)); return 0; }
  pk_die("IMalloc: %s is not written yet", malloc_methods[k].name); return 0;
}
API(shell32, SHGetMalloc, 1) { u32 o = com_new(&malloc_kind, 16); if (!A(0) || !o) return 0x80004005u; S32(A(0), o); return 0; }
API(shell32, SHGetFolderLocation, 5) {       /* the list of numbers is only the folder's own */
  if ((A(1) & 0xff) != 5 || !A(4)) { fprintf(stderr, "SHGetFolderLocation: folder %u is not known\n", A(1)); return 0x80004005u; }
  u32 p = pk_guest_alloc(8, 1); if (!p) return 0x8007000eu; S16(p, 6); S32(p + 2, 5); S32(A(4), p); return 0;
}
API(shell32, SHGetPathFromIDListW, 2) {
  if (!A(0) || L32(A(0) + 2) != 5) return 0;
  char s[260]; snprintf(s, sizeof s, "C:\\%s", pk_game.dir); u32 i = 0; do S16(A(1) + 2 * i, (u8)s[i]); while (s[i++]); return 1;
}
