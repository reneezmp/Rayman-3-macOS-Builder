/* kernel32: memory, strings, C start-up and modules. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <sys/mman.h>
#include <time.h>
#include <errno.h>
#include <limits.h>
#include <unistd.h>
#include "win.h"
#include "game.h"

#define HDR 32
#define HEAP_MAGIC 0x48454150u
#define INUSE 1u
#define NBINS 48
#define MAX_VREG 4096

typedef struct {
  u32 prev_size, size, req, next, prev, magic, heap, pad;
} H;
typedef struct { u32 base, size; int used; } VReg;

static H *bh(u32 a) { return (H *)(M + a); }
static u32 block_total(H *h) { return HDR + (h->size & ~15u); }
static u32 bins[NBINS];
static VReg vregs[MAX_VREG];
static u32 heap_next_id = 1;
static int heap_ready;

static int bin_of(u32 n) {
  if (n <= 256) return (int)(n / 16) - 1;
  u32 v = n - 1; int p = 0; while (v) { p++; v >>= 1; }
  return 16 + p - 8;
}
static void bin_remove(H *h) {
  int b = bin_of(h->size & ~15u);
  if (h->prev) bh(h->prev)->next = h->next; else bins[b] = h->next;
  if (h->next) bh(h->next)->prev = h->prev;
  h->next = h->prev = 0;
}
static void bin_insert(H *h) {
  int b = bin_of(h->size & ~15u);
  h->prev = 0; h->next = bins[b];
  if (h->next) bh(h->next)->prev = (u32)((u8 *)h - M);
  bins[b] = (u32)((u8 *)h - M);
}
static H *block(u32 at, u32 total, u32 before, u32 inuse) {
  H *h = bh(at); memset(h, 0, sizeof *h); h->prev_size = before; h->size = (total - HDR) | inuse; h->magic = HEAP_MAGIC; return h;
}
static void heap_init(void) {
  if (heap_ready) return;
  heap_ready = 1;
  for (int i = 0; i < NBINS; i++) bins[i] = 0;
  /* One free block from end to end, except where the game's own libraries lie: those count as blocks in use. */
  u32 at = PK_HEAP, before = 0;
  while (at < PK_HEAP_END) {
    u32 lib = PK_HEAP_END, end = PK_HEAP_END;
    for (int i = 0; pk_library_entry(i); i++) { u32 b = pk_library_base(i); if (b >= at + HDR && b < lib) { lib = b; end = b + ((pk_library_size(i) + 0xffffu) & ~0xffffu); } }
    if (lib == PK_HEAP_END) { bin_insert(block(at, PK_HEAP_END - at, before, 0)); break; }
    bin_insert(block(at, lib - HDR - at, before, 0)); before = lib - HDR - at;
    block(lib - HDR, end - lib + HDR, before, INUSE); before = end - lib + HDR; at = end;
  }
}
static H *find_block(u32 want) {
  for (int b = bin_of(want); b < NBINS; b++)
    for (u32 q = bins[b]; q; q = bh(q)->next) {
      H *h = bh(q); if ((h->size & ~15u) >= want) return h;
    }
  return 0;
}
static u32 mem_alloc(u32 n, u32 zero, u32 heap) {
  heap_init();
  if (n > 0xfffffff0u) return 0;                                   /* rounding up would make it tiny */
  u32 want = (n + 15u) & ~15u; if (want < 16) want = 16;
  H *h = find_block(want); if (!h) return 0;
  bin_remove(h);
  u32 addr = (u32)((u8 *)h - M), cap = h->size & ~15u, used = cap;
  if (cap >= want + HDR + 16) {
    used = want;
    u32 rem = cap - want - HDR;
    H *r = bh(addr + HDR + want);
    r->prev_size = HDR + used; r->size = rem; r->req = 0; r->next = r->prev = 0; r->magic = HEAP_MAGIC; r->heap = 0; r->pad = 0;
    H *after = bh(addr + HDR + cap);
    if ((u32)((u8 *)after - M) < PK_HEAP_END) after->prev_size = HDR + rem;
    bin_insert(r);
  }
  h->size = used | INUSE; h->req = n; h->heap = heap; h->magic = HEAP_MAGIC; h->next = h->prev = 0;
  H *after = bh(addr + HDR + used);
  if ((u32)((u8 *)after - M) < PK_HEAP_END) after->prev_size = HDR + used;
  if (zero && n) memset(M + addr + HDR, 0, n);
  return addr + HDR;
}
static u32 mem_size(u32 p) {
  if (!p || p < PK_HEAP + HDR || p >= PK_HEAP_END) return 0xffffffffu;
  H *h = bh(p - HDR);
  return h->magic == HEAP_MAGIC && (h->size & INUSE) ? h->req : 0xffffffffu;
}
static int mem_free(u32 p) {
  if (!p) return 1;
  if (p < PK_HEAP + HDR || p >= PK_HEAP_END) return 0;
  H *h = bh(p - HDR);
  if (h->magic != HEAP_MAGIC || !(h->size & INUSE)) return 0;
  h->size &= ~INUSE; h->req = 0; h->heap = 0;
  if (h->prev_size) {
    H *pv = bh((u32)((u8 *)h - M) - h->prev_size);
    if (pv->magic == HEAP_MAGIC && !(pv->size & INUSE)) {
      bin_remove(pv); pv->size = (pv->size & ~15u) + HDR + (h->size & ~15u); h = pv;
    }
  }
  for (;;) {
    u32 a = (u32)((u8 *)h - M), nxt = a + block_total(h);
    if (nxt >= PK_HEAP_END) break;
    H *nx = bh(nxt); if (nx->size & INUSE) break;
    bin_remove(nx); h->size = (h->size & ~15u) + HDR + (nx->size & ~15u);
  }
  u32 a = (u32)((u8 *)h - M), nxt = a + block_total(h);
  if (nxt < PK_HEAP_END) bh(nxt)->prev_size = block_total(h);
  h->magic = HEAP_MAGIC; h->heap = 0; h->req = 0; h->next = h->prev = 0;
  bin_insert(h);
  return 1;
}
static void heap_rebuild(int free_id) {
  for (int i = 0; i < NBINS; i++) bins[i] = 0;
  u32 a = PK_HEAP;
  while (a < PK_HEAP_END) {
    H *h = bh(a);
    if (free_id >= 0 && (h->size & INUSE) && h->heap == (u32)free_id) h->size &= ~INUSE;
    if (!(h->size & INUSE)) {
      h->size &= ~15u;
      for (;;) {
        u32 nxt = a + HDR + (h->size & ~15u); if (nxt >= PK_HEAP_END) break;
        H *n = bh(nxt); if (n->size & INUSE) break;
        h->size = (h->size & ~15u) + HDR + (n->size & ~15u);
      }
      h->req = 0; h->heap = 0; h->magic = HEAP_MAGIC; h->next = h->prev = 0;
      bin_insert(h);
      u32 total = block_total(h), nxt = a + total;
      if (nxt < PK_HEAP_END) bh(nxt)->prev_size = total;
      a = nxt;
    } else {
      u32 total = block_total(h), nxt = a + total;
      if (nxt < PK_HEAP_END) bh(nxt)->prev_size = total;
      a = nxt;
    }
  }
}
static int heap_id(u32 h) {
  if (h < 0x01960004u || ((h - 0x01960000u) & 3u)) return -1;
  return (int)((h - 0x01960000u) / 4u);
}
API(kernel32, HeapCreate, 3) { (void)A(0); (void)A(1); (void)A(2); return 0x01960000u + 4u * heap_next_id++; }
API(kernel32, HeapDestroy, 1) {
  int id = heap_id(A(0)); if (id < 1) return 0;
  heap_init(); heap_rebuild(id); return 1;
}
API(kernel32, HeapAlloc, 3) {
  int id = heap_id(A(0)); if (id < 0) id = 0;
  u32 p = mem_alloc(A(2), A(1) & 8u, (u32)id); if (!p) pk_last_error = 8; return p;
}
API(kernel32, HeapReAlloc, 4) {
  u32 old = A(2), n = A(3); int id = heap_id(A(0)); if (id < 0) id = 0;
  if (!old) return mem_alloc(n, A(1) & 8u, (u32)id);
  u32 m = mem_size(old); if (m == 0xffffffffu) { pk_last_error = 6; return 0; }
  u32 np = mem_alloc(n, A(1) & 8u, (u32)id); if (!np) return 0;
  u32 cnt = m < n ? m : n; if (cnt) memcpy(M + np, M + old, cnt);
  mem_free(old); return np;
}
API(kernel32, HeapFree, 3) { (void)A(0); (void)A(1); return mem_free(A(2)) ? 1 : 0; }
API(kernel32, HeapSize, 3) { (void)A(0); (void)A(1); return mem_size(A(2)); }
API(kernel32, GlobalAlloc, 2) { return mem_alloc(A(1), A(0) & 0x40u, 0); }
API(kernel32, GlobalFree, 1) { return mem_free(A(0)) ? 0 : A(0); }
API(kernel32, GlobalLock, 1) { if (mem_size(A(0)) == 0xffffffffu) { pk_last_error = 6; return 0; } return A(0); }
API(kernel32, GlobalUnlock, 1) { pk_last_error = 0; return 0; }          /* memory never moves: no lock is left */
/* A comfortable machine of the time, the same on every Mac. */
API(kernel32, GlobalMemoryStatus, 1) {
  u32 p = A(0); if (!p) return 0;
  static const u32 v[8] = {32, 25, 0x20000000u, 0x18000000u, 0x40000000u, 0x30000000u, 0x7ffe0000u, 0x70000000u};
  for (int i = 0; i < 8; i++) S32(p + 4u * (u32)i, v[i]);
  return 0;
}

static int vreg_used(u32 base, u32 size) {
  for (int i = 0; i < MAX_VREG; i++)
    if (vregs[i].used && base < vregs[i].base + vregs[i].size && vregs[i].base < base + size) return 1;
  return 0;
}
static u32 vreg_alloc(u32 size) {
  u32 a = PK_VIRT;
  for (;;) {
    u32 next = a, changed;
    do {
      changed = 0;
      for (int i = 0; i < MAX_VREG; i++)
        if (vregs[i].used && vregs[i].base < next + size && next < vregs[i].base + vregs[i].size) {
          u32 e = vregs[i].base + vregs[i].size; if (e > next) { next = (e + 0xffffu) & ~0xffffu; changed = 1; }
        }
    } while (changed);
    if (next + size <= PK_VIRT_END) return next;
    return 0;
  }
}
API(kernel32, VirtualAlloc, 4) {
  u32 addr = A(0), size = A(1), type = A(2); (void)A(3);
  if (!size) { pk_last_error = 87; return 0; }
  u32 rs = (size + 0xffffu) & ~0xffffu;
  if ((type & 0x2000u) || !(type & 0x1000u) || !addr) {
    u32 base = addr ? addr & ~0xffffu : vreg_alloc(rs);
    if (!base || base < PK_VIRT || base + rs > PK_VIRT_END || vreg_used(base, rs)) { pk_last_error = 487; return 0; }
    int slot = -1; for (int i = 0; i < MAX_VREG; i++) if (!vregs[i].used) { slot = i; break; }
    if (slot < 0) { pk_last_error = 8; return 0; }
    vregs[slot].used = 1; vregs[slot].base = base; vregs[slot].size = rs;
    return base;
  }
  for (int i = 0; i < MAX_VREG; i++)
    if (vregs[i].used && addr >= vregs[i].base && addr + rs <= vregs[i].base + vregs[i].size) return addr;
  pk_last_error = 487; return 0;
}
API(kernel32, VirtualFree, 3) {
  u32 addr = A(0), size = A(1), type = A(2);
  if (type == 0x8000u) {
    for (int i = 0; i < MAX_VREG; i++) if (vregs[i].used && vregs[i].base == addr) {
      memset(M + addr, 0, vregs[i].size); madvise(M + addr, vregs[i].size, MADV_DONTNEED); vregs[i].used = 0; return 1;
    }
  } else if (type == 0x4000u) {
    for (int i = 0; i < MAX_VREG; i++) if (vregs[i].used && addr >= vregs[i].base && addr + size <= vregs[i].base + vregs[i].size) {
      u32 rs = (size + 0xffffu) & ~0xffffu;
      if (addr + rs > vregs[i].base + vregs[i].size) return 0;
      memset(M + addr, 0, rs); madvise(M + addr, rs, MADV_DONTNEED); return 1;
    }
  }
  pk_last_error = 487; return 0;
}
u32 pk_guest_alloc(u32 n, int zero) { return mem_alloc(n, zero ? 1u : 0u, 0); }
void pk_guest_free(u32 p) { mem_free(p); }
static int bad_ptr(u32 p, u32 n) {
  return p < 0x10000u || (u64)p + n > 0x100000000ull;
}
API(kernel32, IsBadReadPtr, 2) { return (u32)bad_ptr(A(0), A(1)); }
API(kernel32, IsBadWritePtr, 2) { return (u32)bad_ptr(A(0), A(1)); }
API(kernel32, IsBadCodePtr, 1) { return (u32)bad_ptr(A(0), 1); }

/* Exceptions are not passed to the program's handlers: stop and say which one. */
API(kernel32, RaiseException, 4) {
  pk_die("the program raised exception 0x%08x (caller %08x); exceptions are not supported yet", A(0), L32(c->r[4])); return 0;
}
API(kernel32, RtlUnwind, 4) {
  u32 rec = A(2);
  pk_die("RtlUnwind for exception 0x%08x (caller %08x); exceptions are not supported yet", rec ? L32(rec) : 0, L32(c->r[4])); return 0;
}
API(kernel32, UnhandledExceptionFilter, 1) {
  u32 rec = A(0) ? L32(A(0)) : 0;
  pk_die("unhandled exception 0x%08x (caller %08x)", rec ? L32(rec) : 0, L32(c->r[4])); return 0;
}
API(kernel32, TerminateProcess, 2) {
  if (A(0) != 0xffffffffu) { pk_last_error = 6; return 0; }
  fflush(0); exit((int)A(1)); return 1;
}

API(kernel32, GetVersion, 0) { return 0x0a280105u; }
API(kernel32, GetVersionExA, 1) {
  u32 p = A(0); if (!p) return 0;
  u32 sz = L32(p);
  if (sz >= 20) {
    S32(p + 4, 5); S32(p + 8, 1); S32(p + 12, 2600); S32(p + 16, 2);
    u32 end = sz < 148 ? sz : 148;
    for (u32 i = 20; i < end; i++) S8(p + i, 0);
  }
  return 1;
}
API(kernel32, GetStartupInfoA, 1) {
  u32 p = A(0); if (p) for (int i = 0; i < 17; i++) S32(p + 4 * i, 0);
  if (p) S32(p, 68);
  return 0;
}
static u32 std_handles[3] = {8, 0x0c, 0x10};
static int std_index(u32 n) { return n == 0xfffffff6u ? 0 : n == 0xfffffff5u ? 1 : n == 0xfffffff4u ? 2 : -1; }
API(kernel32, GetStdHandle, 1) {
  int i = std_index(A(0)); return i < 0 ? 0xffffffffu : std_handles[i];
}
API(kernel32, SetStdHandle, 2) {
  int i = std_index(A(0)); if (i < 0) { pk_last_error = 6; return 0; }
  std_handles[i] = A(1); pk_last_error = 0; return 1;
}
API(kernel32, SetHandleCount, 1) { return A(0); }
API(kernel32, GetLastError, 0) { return pk_last_error; }
API(kernel32, SetLastError, 1) { pk_last_error = A(0); return 0; }
API(kernel32, SetErrorMode, 1) { static u32 old; u32 v = A(0), o = old; old = v; return o; }
API(kernel32, SetUnhandledExceptionFilter, 1) {
  static u32 old; u32 o = old; old = A(0); return o;
}
API(kernel32, IsProcessorFeaturePresent, 1) { (void)A(0); return 0; }
API(kernel32, SetProcessAffinityMask, 2) { (void)A(0); return A(1) ? 1 : 0; }
API(kernel32, SetThreadAffinityMask, 2) { return A(1) ? 1 : 0; }
API(kernel32, SetPriorityClass, 2) { return 1; }
API(kernel32, GetSystemInfo, 1) {
  static const u32 v[9] = {0, 4096, 0x10000, 0x7ffeffff, 1, 1, 586, 0x10000, 0x0b010006};      /* one processor, of the Pentium III's family as in cpuid */
  for (int i = 0; i < 9; i++) S32(A(0) + 4 * (u32)i, v[i]);
  return 0;
}
/* All of the guest's memory can be read, written and run. */
API(kernel32, VirtualProtect, 4) { if (A(3)) S32(A(3), 0x40); return 1; }
API(kernel32, VirtualLock, 2) { return 1; }
API(kernel32, VirtualQuery, 3) {
  u32 a = A(0) & ~0xfffu, p = A(1), base = a & ~0xffffu, size = 0x10000, state = 0x10000;
  for (int i = 0; i < MAX_VREG; i++) if (vregs[i].used && a >= vregs[i].base && a < vregs[i].base + vregs[i].size) { base = vregs[i].base; size = vregs[i].size; state = 0x1000; }
  if (a < PK_HEAP_END && a >= 0x10000u) state = 0x1000;
  S32(p, a); S32(p + 4, base); S32(p + 8, 4); S32(p + 12, base + size - a); S32(p + 16, state); S32(p + 20, state == 0x1000 ? 0x40 : 1); S32(p + 24, 0x20000); return 28;
}
API(kernel32, LocalAlloc, 2) { return mem_alloc(A(1), A(0) & 0x40u, 0); }
API(kernel32, LocalFree, 1) { return mem_free(A(0)) ? 0 : A(0); }
API(kernel32, GetLocaleInfoA, 4) {         /* the language, for games that ask: English, USA */
  const char *s = A(1) == 0x1004 ? "1252" : A(1) == 0x03 || A(1) == 0x1001 ? "ENU" : A(1) == 1 ? "0409" : A(1) == 0x59 ? "en" : A(1) == 0x5a ? "US" : A(1) == 0x0e ? "." : 0;
  if (!s) pk_die("GetLocaleInfo %x is not written yet", A(1));
  u32 n = (u32)strlen(s) + 1; if (!A(3)) return n; if (A(3) < n) { pk_last_error = 122; return 0; } memcpy(M + A(2), s, n); return n;
}
API(kernel32, OutputDebugStringA, 1) { (void)A(0); return 0; }

static u32 cmdline;
static u32 cmdline_guest(void) {
  if (!cmdline) {
    char cmdline_str[512]; snprintf(cmdline_str, sizeof cmdline_str, "C:\\%s\\%s", pk_game.dir, pk_game.exe);
    u32 n = (u32)strlen(cmdline_str) + 1; cmdline = mem_alloc(n, 0, 0);
    for (u32 i = 0; i < n; i++) S8(cmdline + i, (u8)cmdline_str[i]);
  }
  return cmdline;
}
API(kernel32, GetCommandLineA, 0) { return cmdline_guest(); }

#define ENV_MAX 64
static char *env_list[ENV_MAX]; static int env_n, env_ready;
static u32 env_w;
static const char *const env_defaults[] = {"PATH=C:\\windows;C:\\windows\\system32", "TEMP=C:\\temp", "windir=C:\\windows", 0};
static void env_init(void) {
  if (env_ready) return; env_ready = 1;
  for (int i = 0; env_defaults[i]; i++) {
    if (env_n >= ENV_MAX) pk_die("too many environment variables");
    env_list[env_n] = strdup(env_defaults[i]); if (!env_list[env_n]) pk_die("out of memory");
    env_n++;
  }
}
static const char *env_name_end(const char *e) { const char *p = e; if (*p == '=') p++; return strchr(p, '='); }
static int env_name_is(const char *e, const char *name) {
  const char *eq = env_name_end(e); if (!eq) return 0;
  size_t n = (size_t)(eq - e); return strlen(name) == n && !strncasecmp(e, name, n);
}
static const char *env_value(const char *e) { const char *eq = env_name_end(e); return eq ? eq + 1 : ""; }
static u32 env_wide(void) {
  env_init();
  if (env_w) return env_w;
  u32 n = 1; for (int i = 0; i < env_n; i++) n += (u32)strlen(env_list[i]) + 1;
  u32 p = mem_alloc(2 * n, 1, 0), q = p;
  for (int i = 0; i < env_n; i++) {
    const char *s = env_list[i];
    while (*s) { S16(q, (u8)*s++); q += 2; }
    S16(q, 0); q += 2;
  }
  S16(q, 0); env_w = p; return p;
}
static u32 env_ansi(void) {
  env_init();
  u32 n = 1; for (int i = 0; i < env_n; i++) n += (u32)strlen(env_list[i]) + 1;
  u32 p = mem_alloc(n, 1, 0), q = p;
  for (int i = 0; i < env_n; i++) { const char *s = env_list[i]; while (*s) S8(q++, (u8)*s++); S8(q++, 0); }
  S8(q, 0); return p;
}
API(kernel32, GetEnvironmentStrings, 0) { return env_ansi(); }
API(kernel32, GetEnvironmentStringsW, 0) { return env_wide(); }
API(kernel32, FreeEnvironmentStringsA, 1) { return A(0) ? 1 : 0; }
API(kernel32, FreeEnvironmentStringsW, 1) { return A(0) ? 1 : 0; }
static int guest_str(u32 p, char *out, size_t n) {
  if (!p) { if (n) out[0] = 0; return 0; }
  size_t i = 0; for (; i + 1 < n; i++) { char c = (char)L8(p + (u32)i); if (!c) break; out[i] = c; }
  out[i] = 0; return 1;
}
API(kernel32, GetEnvironmentVariableA, 3) {
  char name[512], value[2048] = ""; guest_str(A(0), name, sizeof name); env_init();
  for (int i = 0; i < env_n; i++) if (env_name_is(env_list[i], name)) { snprintf(value, sizeof value, "%s", env_value(env_list[i])); break; }
  if (!value[0]) { pk_last_error = 203; return 0; }
  size_t l = strlen(value);
  if (!A(1) || A(2) == 0) return (u32)(l + 1);
  if (A(2) <= l) { pk_last_error = 122; return (u32)(l + 1); }
  for (size_t i = 0; i <= l; i++) S8(A(1) + (u32)i, (u8)value[i]);
  return (u32)l;
}
API(kernel32, SetEnvironmentVariableA, 2) {
  u32 np = A(0), vp = A(1);
  char name[512], value[2048] = "";
  if (!np || !guest_str(np, name, sizeof name) || !name[0]) { pk_last_error = 87; return 0; }
  int has = vp && guest_str(vp, value, sizeof value);
  env_init();
  int found = -1; for (int i = 0; i < env_n; i++) if (env_name_is(env_list[i], name)) { found = i; break; }
  if (!has || !value[0]) {
    if (found >= 0) { free(env_list[found]); for (int i = found + 1; i < env_n; i++) env_list[i - 1] = env_list[i]; env_n--; env_w = 0; }
    pk_last_error = 0; return 1;
  }
  size_t l = strlen(name) + 1 + strlen(value) + 1;
  char *s = malloc(l); if (!s) { pk_last_error = 8; return 0; }
  snprintf(s, l, "%s=%s", name, value);
  if (found >= 0) { free(env_list[found]); env_list[found] = s; }
  else {
    if (env_n >= ENV_MAX) { free(s); pk_last_error = 8; return 0; }
    env_list[env_n++] = s;
  }
  env_w = 0; pk_last_error = 0; return 1;
}

static const u16 cp1252hi[32] = {
  0x20ac, 0x0081, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
  0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008d, 0x017d, 0x008f,
  0x0090, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
  0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x009d, 0x017e, 0x0178
};
static u16 mb2wc_byte(u8 b) { return b >= 0x80 && b < 0xa0 ? cp1252hi[b - 0x80] : b; }
static u8 wc2mb(u16 w) {
  if (w < 0x80 || (w >= 0xa0 && w <= 0xff) || (w >= 0x80 && w <= 0x9f)) return (u8)w;
  for (int i = 0; i < 32; i++) if (cp1252hi[i] == w) return (u8)(0x80 + i);
  return '?';
}
API(kernel32, GetACP, 0) { return 1252; }
API(kernel32, GetOEMCP, 0) { return 437; }
API(kernel32, GetCPInfo, 2) {
  u32 cp = A(0), p = A(1); if (cp != 0 && cp != 1252) return 0; if (!p) return 0;
  S32(p, 1); S8(p + 4, '?'); S8(p + 5, 0); for (int i = 6; i < 18; i++) S8(p + i, 0);
  return 1;
}
static const u8 utf8_first[5] = {0, 0, 0xc0, 0xe0, 0xf0};
/* UTF-8 at src (n bytes) to UTF-16 at dst, if there is one. Gives the number of units; what is not UTF-8 becomes U+FFFD. */
u32 pk_utf8_wide(u32 src, u32 n, u32 dst, u32 room) {
  u32 out = 0;
  for (u32 i = 0; i < n;) {
    u32 c = L8(src + i++), more = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : 9;
    if (more == 9) c = 0xfffd; else { if (more) c &= 0x3fu >> more; for (; more; more--) { if (i >= n || (L8(src + i) & 0xc0) != 0x80) { c = 0xfffd; break; } c = c << 6 | (L8(src + i++) & 0x3fu); } }
    u32 units = c > 0xffff ? 2 : 1; if (dst) { if (out + units > room) return 0xffffffffu; if (units == 2) { S16(dst + 2 * out, 0xd800 + ((c - 0x10000) >> 10)); S16(dst + 2 * out + 2, 0xdc00 + ((c - 0x10000) & 0x3ff)); } else S16(dst + 2 * out, c); }
    out += units;
  }
  return out;
}
u32 pk_wide_utf8(u32 src, u32 n, u32 dst, u32 room) {
  u32 out = 0;
  for (u32 i = 0; i < n; i++) {
    u32 c = L16(src + 2 * i); if (c >= 0xd800 && c < 0xdc00 && i + 1 < n && (L16(src + 2 * i + 2) & 0xfc00) == 0xdc00) c = 0x10000 + ((c - 0xd800) << 10) + (L16(src + 2 * ++i) - 0xdc00u); else if ((c & 0xf800) == 0xd800) c = 0xfffd;
    u32 k = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    if (dst) { if (out + k > room) return 0xffffffffu; S8(dst + out, utf8_first[k] | c >> 6 * (k - 1)); for (u32 j = 1; j < k; j++) S8(dst + out + j, 0x80 | (c >> 6 * (k - 1 - j) & 0x3f)); }
    out += k;
  }
  return out;
}
API(kernel32, MultiByteToWideChar, 6) {
  u32 cp = A(0), src = A(2), dst = A(4); int n = (int)A(3), nd = (int)A(5);
  if (cp == 65001) {
    u32 l = 0; if (n < 0) { while (L8(src + l)) l++; l++; } else l = (u32)n;
    u32 r = pk_utf8_wide(src, l, nd ? dst : 0, (u32)nd); if (r == 0xffffffffu) { pk_last_error = 122; return 0; } return r;
  }
  if (cp != 0 && cp != 1252) return 0;
  int len;
  if (n < 0) { len = 0; while (L8(src + (u32)len)) len++; len++; } else len = n;
  if (!dst || nd == 0) return (u32)len;
  if (nd < len) { pk_last_error = 122; return 0; }
  for (int i = 0; i < len; i++) S16(dst + 2u * (u32)i, mb2wc_byte(L8(src + (u32)i)));
  return (u32)len;
}
API(kernel32, WideCharToMultiByte, 8) {
  u32 cp = A(0), src = A(2), dst = A(4), used = A(7); int n = (int)A(3), nd = (int)A(5);
  if (cp == 65001) {
    u32 l = 0; if (n < 0) { while (L16(src + 2 * l)) l++; l++; } else l = (u32)n;
    u32 r = pk_wide_utf8(src, l, nd ? dst : 0, (u32)nd); if (r == 0xffffffffu) { pk_last_error = 122; return 0; } return r;
  }
  if (cp != 0 && cp != 1252) return 0;
  int len; if (n < 0) { len = 0; while (L16(src + 2u * (u32)len)) len++; len++; } else len = n;
  if (!dst || nd == 0) { if (used) S8(used, 0); return (u32)len; }
  if (nd < len) { pk_last_error = 122; return 0; }
  int md = 0;
  for (int i = 0; i < len; i++) { u16 w = L16(src + 2u * (u32)i); u8 b = w ? wc2mb(w) : 0; if (b == '?' && w != '?') md = 1; S8(dst + (u32)i, b); }
  if (used) S8(used, md);
  return (u32)len;
}
static const u16 cp1252_lo[256] = {
  0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007, 0x0008, 0x0009, 0x000a, 0x000b, 0x000c, 0x000d, 0x000e, 0x000f,
  0x0010, 0x0011, 0x0012, 0x0013, 0x0014, 0x0015, 0x0016, 0x0017, 0x0018, 0x0019, 0x001a, 0x001b, 0x001c, 0x001d, 0x001e, 0x001f,
  0x0020, 0x0021, 0x0022, 0x0023, 0x0024, 0x0025, 0x0026, 0x0027, 0x0028, 0x0029, 0x002a, 0x002b, 0x002c, 0x002d, 0x002e, 0x002f,
  0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037, 0x0038, 0x0039, 0x003a, 0x003b, 0x003c, 0x003d, 0x003e, 0x003f,
  0x0040, 0x0061, 0x0062, 0x0063, 0x0064, 0x0065, 0x0066, 0x0067, 0x0068, 0x0069, 0x006a, 0x006b, 0x006c, 0x006d, 0x006e, 0x006f,
  0x0070, 0x0071, 0x0072, 0x0073, 0x0074, 0x0075, 0x0076, 0x0077, 0x0078, 0x0079, 0x007a, 0x005b, 0x005c, 0x005d, 0x005e, 0x005f,
  0x0060, 0x0061, 0x0062, 0x0063, 0x0064, 0x0065, 0x0066, 0x0067, 0x0068, 0x0069, 0x006a, 0x006b, 0x006c, 0x006d, 0x006e, 0x006f,
  0x0070, 0x0071, 0x0072, 0x0073, 0x0074, 0x0075, 0x0076, 0x0077, 0x0078, 0x0079, 0x007a, 0x007b, 0x007c, 0x007d, 0x007e, 0x007f,
  0x20ac, 0x0081, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021, 0x02c6, 0x2030, 0x0161, 0x2039, 0x0153, 0x008d, 0x017e, 0x008f,
  0x0090, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x009d, 0x017e, 0x00ff,
  0x00a0, 0x00a1, 0x00a2, 0x00a3, 0x00a4, 0x00a5, 0x00a6, 0x00a7, 0x00a8, 0x00a9, 0x00aa, 0x00ab, 0x00ac, 0x00ad, 0x00ae, 0x00af,
  0x00b0, 0x00b1, 0x00b2, 0x00b3, 0x00b4, 0x00b5, 0x00b6, 0x00b7, 0x00b8, 0x00b9, 0x00ba, 0x00bb, 0x00bc, 0x00bd, 0x00be, 0x00bf,
  0x00e0, 0x00e1, 0x00e2, 0x00e3, 0x00e4, 0x00e5, 0x00e6, 0x00e7, 0x00e8, 0x00e9, 0x00ea, 0x00eb, 0x00ec, 0x00ed, 0x00ee, 0x00ef,
  0x00f0, 0x00f1, 0x00f2, 0x00f3, 0x00f4, 0x00f5, 0x00f6, 0x00d7, 0x00f8, 0x00f9, 0x00fa, 0x00fb, 0x00fc, 0x00fd, 0x00fe, 0x00df,
  0x00e0, 0x00e1, 0x00e2, 0x00e3, 0x00e4, 0x00e5, 0x00e6, 0x00e7, 0x00e8, 0x00e9, 0x00ea, 0x00eb, 0x00ec, 0x00ed, 0x00ee, 0x00ef,
  0x00f0, 0x00f1, 0x00f2, 0x00f3, 0x00f4, 0x00f5, 0x00f6, 0x00f7, 0x00f8, 0x00f9, 0x00fa, 0x00fb, 0x00fc, 0x00fd, 0x00fe, 0x00ff,
};
static const u16 cp1252_up[256] = {
  0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007, 0x0008, 0x0009, 0x000a, 0x000b, 0x000c, 0x000d, 0x000e, 0x000f,
  0x0010, 0x0011, 0x0012, 0x0013, 0x0014, 0x0015, 0x0016, 0x0017, 0x0018, 0x0019, 0x001a, 0x001b, 0x001c, 0x001d, 0x001e, 0x001f,
  0x0020, 0x0021, 0x0022, 0x0023, 0x0024, 0x0025, 0x0026, 0x0027, 0x0028, 0x0029, 0x002a, 0x002b, 0x002c, 0x002d, 0x002e, 0x002f,
  0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037, 0x0038, 0x0039, 0x003a, 0x003b, 0x003c, 0x003d, 0x003e, 0x003f,
  0x0040, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047, 0x0048, 0x0049, 0x004a, 0x004b, 0x004c, 0x004d, 0x004e, 0x004f,
  0x0050, 0x0051, 0x0052, 0x0053, 0x0054, 0x0055, 0x0056, 0x0057, 0x0058, 0x0059, 0x005a, 0x005b, 0x005c, 0x005d, 0x005e, 0x005f,
  0x0060, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047, 0x0048, 0x0049, 0x004a, 0x004b, 0x004c, 0x004d, 0x004e, 0x004f,
  0x0050, 0x0051, 0x0052, 0x0053, 0x0054, 0x0055, 0x0056, 0x0057, 0x0058, 0x0059, 0x005a, 0x007b, 0x007c, 0x007d, 0x007e, 0x007f,
  0x20ac, 0x0081, 0x201a, 0x0191, 0x201e, 0x2026, 0x2020, 0x2021, 0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008d, 0x017d, 0x008f,
  0x0090, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x02dc, 0x2122, 0x0160, 0x203a, 0x0152, 0x009d, 0x017d, 0x0178,
  0x00a0, 0x00a1, 0x00a2, 0x00a3, 0x00a4, 0x00a5, 0x00a6, 0x00a7, 0x00a8, 0x00a9, 0x00aa, 0x00ab, 0x00ac, 0x00ad, 0x00ae, 0x00af,
  0x00b0, 0x00b1, 0x00b2, 0x00b3, 0x00b4, 0x00b5, 0x00b6, 0x00b7, 0x00b8, 0x00b9, 0x00ba, 0x00bb, 0x00bc, 0x00bd, 0x00be, 0x00bf,
  0x00c0, 0x00c1, 0x00c2, 0x00c3, 0x00c4, 0x00c5, 0x00c6, 0x00c7, 0x00c8, 0x00c9, 0x00ca, 0x00cb, 0x00cc, 0x00cd, 0x00ce, 0x00cf,
  0x00d0, 0x00d1, 0x00d2, 0x00d3, 0x00d4, 0x00d5, 0x00d6, 0x00d7, 0x00d8, 0x00d9, 0x00da, 0x00db, 0x00dc, 0x00dd, 0x00de, 0x00df,
  0x00c0, 0x00c1, 0x00c2, 0x00c3, 0x00c4, 0x00c5, 0x00c6, 0x00c7, 0x00c8, 0x00c9, 0x00ca, 0x00cb, 0x00cc, 0x00cd, 0x00ce, 0x00cf,
  0x00d0, 0x00d1, 0x00d2, 0x00d3, 0x00d4, 0x00d5, 0x00d6, 0x00f7, 0x00d8, 0x00d9, 0x00da, 0x00db, 0x00dc, 0x00dd, 0x00de, 0x0178,
};
static const u16 cp1252_type[256] = {
  0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0268, 0x0228, 0x0228, 0x0228, 0x0228, 0x0220, 0x0220,
  0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220, 0x0220,
  0x0248, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210,
  0x0284, 0x0284, 0x0284, 0x0284, 0x0284, 0x0284, 0x0284, 0x0284, 0x0284, 0x0284, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210,
  0x0210, 0x0381, 0x0381, 0x0381, 0x0381, 0x0381, 0x0381, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301,
  0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210,
  0x0210, 0x0382, 0x0382, 0x0382, 0x0382, 0x0382, 0x0382, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302,
  0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0210, 0x0210, 0x0210, 0x0210, 0x0220,
  0x0200, 0x0220, 0x0210, 0x0302, 0x0210, 0x0210, 0x0210, 0x0210, 0x0300, 0x0210, 0x0301, 0x0210, 0x0301, 0x0220, 0x0301, 0x0220,
  0x0220, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0200, 0x0200, 0x0302, 0x0210, 0x0302, 0x0220, 0x0302, 0x0301,
  0x0248, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210, 0x0312, 0x0210, 0x0210, 0x0230, 0x0210, 0x0210,
  0x0210, 0x0210, 0x0214, 0x0214, 0x0210, 0x0312, 0x0210, 0x0210, 0x0210, 0x0214, 0x0312, 0x0210, 0x0210, 0x0210, 0x0210, 0x0210,
  0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301,
  0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0210, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0301, 0x0302,
  0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302,
  0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0210, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302, 0x0302,
};

static u16 wide_cp1252_byte(u16 c) {
  for (int i = 0; i < 256; i++) if (mb2wc_byte((u8)i) == c) return (u16)i;
  return 0xffffu;
}
static u16 wide_case(u16 c, u32 flags) {
  u16 b = wide_cp1252_byte(c); if (b == 0xffffu) return c;
  if (flags & 0x100) return cp1252_lo[b];
  if (flags & 0x200) return cp1252_up[b];
  return c;
}
API(kernel32, GetStringTypeW, 4) {
  u32 type = A(0), src = A(1), out = A(3); int n = (int)A(2);
  if (n < 0) { n = 0; while (L16(src + 2u * (u32)n)) n++; n++; }
  for (int i = 0; i < n; i++) {
    u16 c = L16(src + 2u * (u32)i), b = wide_cp1252_byte(c);
    S16(out + 2u * (u32)i, type == 1 && b != 0xffffu ? cp1252_type[b] : 0);
  }
  return 1;
}
API(kernel32, LCMapStringW, 6) {
  u32 flags = A(1), src = A(2), dst = A(4); int n = (int)A(3), nd = (int)A(5);
  if (n < 0) { n = 0; while (L16(src + 2u * (u32)n)) n++; n++; }
  if (!dst || nd == 0) return (u32)n;
  if (nd < n) return 0;
  for (int i = 0; i < n; i++) S16(dst + 2u * (u32)i, wide_case(L16(src + 2u * (u32)i), flags));
  return (u32)n;
}
static int str_len(u32 p, int cch) {
  if (cch >= 0) return cch;
  int n = 0; while (L8(p + (u32)n)) n++; return n;
}
static u16 col_primary(u16 c) {
  if (c == '-') return 0x100;
  if (c >= 0x80) return cp1252_lo[c];
  if (c >= 'A' && c <= 'Z') return c + 32;
  return c;
}
API(kernel32, CompareStringA, 6) {
  u32 s1 = A(2), s2 = A(4); int c1 = (int)A(3), c2 = (int)A(5); u32 flags = A(1);
  int n1 = str_len(s1, c1), n2 = str_len(s2, c2), n = n1 < n2 ? n1 : n2;
  for (int i = 0; i < n; i++) {
    u16 a = col_primary(L8(s1 + (u32)i)), b = col_primary(L8(s2 + (u32)i));
    if (a < b) return 1; if (a > b) return 3;
  }
  if (n1 != n2) return n1 < n2 ? 1 : 3;
  if (!(flags & 1)) {
    for (int i = 0; i < n; i++) {
      u16 a = L8(s1 + (u32)i), b = L8(s2 + (u32)i);
      if (a == b) continue;
      int al = a >= 'a' && a <= 'z', au = a >= 'A' && a <= 'Z';
      int bl = b >= 'a' && b <= 'z', bu = b >= 'A' && b <= 'Z';
      if ((al && bu) || (al && bl) || (au && bl)) return 1;
      if ((au && bu)) return 3;
      return a < b ? 1 : 3;
    }
  }
  return 2;
}
static int wide_len(u32 p, int n) {
  if (n >= 0) return n;
  int i = 0; while (L16(p + 2u * (u32)i)) i++; return i;
}
static u16 col_primary_w(u16 c) {
  u16 b = wide_cp1252_byte(c); return b != 0xffffu ? col_primary(b) : c;
}
API(kernel32, GetStringTypeA, 5) {
  u32 type = A(1), src = A(2), out = A(4); int n = (int)A(3);
  if (n < 0) { n = 0; while (L8(src + (u32)n)) n++; n++; }
  for (int i = 0; i < n; i++) S16(out + 2u * (u32)i, type == 1 ? cp1252_type[L8(src + (u32)i)] : 0);
  return 1;
}
API(kernel32, LCMapStringA, 6) {
  u32 flags = A(1), src = A(2), dst = A(4); int n = (int)A(3), nd = (int)A(5);
  if (n < 0) { n = 0; while (L8(src + (u32)n)) n++; n++; }
  if (!dst || nd == 0) return (u32)n;
  if (nd < n) return 0;
  for (int i = 0; i < n; i++) {
    u8 b = L8(src + (u32)i), m = b;
    if (flags & 0x100) m = wc2mb(cp1252_lo[b]); else if (flags & 0x200) m = wc2mb(cp1252_up[b]);
    if (m == '?') m = b;                      /* the other case does not exist in this code page */
    S8(dst + (u32)i, m);
  }
  return (u32)n;
}
API(kernel32, CompareStringW, 6) {
  u32 s1 = A(2), s2 = A(4); int c1 = (int)A(3), c2 = (int)A(5); u32 flags = A(1);
  int n1 = wide_len(s1, c1), n2 = wide_len(s2, c2), n = n1 < n2 ? n1 : n2;
  for (int i = 0; i < n; i++) {
    u16 a = col_primary_w(L16(s1 + 2u * (u32)i)), b = col_primary_w(L16(s2 + 2u * (u32)i));
    if (a < b) return 1; if (a > b) return 3;
  }
  if (n1 != n2) return n1 < n2 ? 1 : 3;
  for (int i = 0; i < n && !(flags & 1); i++) {            /* the same letters: small ones come before capitals */
    u16 a = L16(s1 + 2u * (u32)i), b = L16(s2 + 2u * (u32)i);
    if (a != b) return a == col_primary_w(a) ? 1 : 3;
  }
  return 2;
}
API(kernel32, lstrlenA, 1) { return (u32)str_len(A(0), -1); }
API(kernel32, lstrcpyA, 2) {
  u32 d = A(0), s = A(1); if (!d || !s) return d;
  u32 i = 0; for (;;) { u8 c = L8(s + i); S8(d + i, c); if (!c) break; i++; }
  return d;
}
API(kernel32, lstrcatA, 2) {
  u32 d = A(0), s = A(1); if (!d || !s) return d;
  u32 i = 0; while (L8(d + i)) i++;
  for (;;) { u8 c = L8(s); S8(d + i, c); if (!c) break; s++; i++; }
  return d;
}

static void civil_from_days(i64 z, int *y, int *m, int *d) {
  z += 719468;
  i64 era = (z >= 0 ? z : z - 146096) / 146097;
  u64 doe = (u64)(z - era * 146097);
  u64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  i64 yy = (i64)yoe + era * 400;
  u64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  u64 mp = (5 * doy + 2) / 153;
  *d = (int)(doy - (153 * mp + 2) / 5 + 1);
  *m = (int)(mp < 10 ? mp + 3 : mp - 9);
  *y = (int)(yy + (*m <= 2));
}
API(kernel32, FileTimeToSystemTime, 2) {
  u32 in = A(0), out = A(1); if (!in || !out) return 0;
  u64 ft = L64(in), secs = ft / 10000000ull, frac = ft % 10000000ull;
  u64 days = secs / 86400ull; u32 sod = (u32)(secs % 86400ull);
  int y, mo, d; civil_from_days((i64)days - 134774, &y, &mo, &d);
  if (y < 1601 || y > 30827) { pk_last_error = 87; return 0; }
  S16(out, (u32)y); S16(out + 2, (u32)mo); S16(out + 4, (u32)((days + 1) % 7)); S16(out + 6, (u32)d);
  S16(out + 8, sod / 3600); S16(out + 10, (sod / 60) % 60); S16(out + 12, sod % 60); S16(out + 14, (u32)(frac / 10000));
  return 1;
}
static void fill_systemtime(u32 p, int local) {
  if (pk_clock_fixed()) {
    static const u16 v[8] = {2003, 2, 5, 21, 12, 0, 0, 0};
    for (int i = 0; i < 8; i++) S16(p + 2 * (u32)i, v[i]);
    return;
  }
  struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); struct tm tmv;
  if (local) localtime_r(&ts.tv_sec, &tmv); else gmtime_r(&ts.tv_sec, &tmv);
  S16(p, (u32)(tmv.tm_year + 1900)); S16(p + 2, (u32)(tmv.tm_mon + 1)); S16(p + 4, (u32)tmv.tm_wday); S16(p + 6, (u32)tmv.tm_mday);
  S16(p + 8, (u32)tmv.tm_hour); S16(p + 10, (u32)tmv.tm_min); S16(p + 12, (u32)tmv.tm_sec); S16(p + 14, (u32)(ts.tv_nsec / 1000000));
}
API(kernel32, GetTimeZoneInformation, 1) {
  u32 p = A(0); if (!p) return 0xffffffffu;
  for (int i = 0; i < 172; i++) S8(p + (u32)i, 0);
  struct tm tmv; time_t t = time(0); memset(&tmv, 0, sizeof tmv);
  if (pk_clock_fixed()) tmv.tm_gmtoff = -3 * 3600;          /* fixed too, so that recordings can be compared */
  else if (!localtime_r(&t, &tmv)) return 0xffffffffu;
  int day = tmv.tm_isdst > 0;
  int bias = (int)(-tmv.tm_gmtoff / 60) - (day ? 60 : 0);
  S32(p, (u32)bias);
  if (day) { S32(p + 168, (u32)-60); return 2; }
  const char *std = "Standard", *dl = "Daylight";
  for (int i = 0; std[i]; i++) S16(p + 4 + 2u * (u32)i, (u8)std[i]);
  for (int i = 0; dl[i]; i++) S16(p + 88 + 2u * (u32)i, (u8)dl[i]);
  S32(p + 168, (u32)-60);
  return 1;
}
API(kernel32, GetSystemTime, 1) { if (!A(0)) return 0; fill_systemtime(A(0), 0); return 0; }
API(kernel32, GetLocalTime, 1) { if (!A(0)) return 0; fill_systemtime(A(0), 1); return 0; }
API(kernel32, GetSystemTimeAsFileTime, 1) {
  u32 p = A(0); if (!p) return 0;
  if (pk_clock_fixed()) { S64(p, 0x01c2d95e00000000ull); return 0; }
  struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
  S64(p, ((u64)ts.tv_sec + 11644473600ull) * 10000000ull + (u64)ts.tv_nsec / 100ull); return 0;
}
API(kernel32, FileTimeToLocalFileTime, 2) {
  u32 in = A(0), out = A(1); if (!in || !out) return 0;
  u64 ft = L64(in); i64 secs = (i64)(ft / 10000000ull) - 11644473600ll;
  time_t t = (time_t)secs; struct tm tmv;
  if (!localtime_r(&t, &tmv)) { pk_last_error = 87; return 0; }
  i64 local = secs + tmv.tm_gmtoff;
  if (local < -11644473600ll) local = -11644473600ll;
  S64(out, (u64)(local + 11644473600ll) * 10000000ull + ft % 10000000ull);
  return 1;
}

API(kernel32, GetVolumeInformationA, 8) {
  u32 vol = A(1), vn = A(2), serial = A(3), maxc = A(4), flags = A(5), fs = A(6), fsn = A(7);
  if (vol && vn) { const char *s = pk_game.volume; size_t l = strlen(s); if (l >= vn) l = vn ? vn - 1 : 0; for (size_t i = 0; i < l; i++) S8(vol + (u32)i, (u8)s[i]); S8(vol + (u32)l, 0); }
  if (serial) S32(serial, 0x12345678u);
  if (maxc) S32(maxc, 255);
  if (flags) S32(flags, 0x00000007u);
  if (fs && fsn) { const char *s = "NTFS"; size_t l = strlen(s); if (l >= fsn) l = fsn ? fsn - 1 : 0; for (size_t i = 0; i < l; i++) S8(fs + (u32)i, (u8)s[i]); S8(fs + (u32)l, 0); }
  return 1;
}

/* Only an empty folder of the player's own may go, never one of the game's files. */
API(kernel32, RemoveDirectoryA, 1) {
  char path[4096], host[4096], rp[PATH_MAX], own[PATH_MAX];
  if (!A(0) || !guest_str(A(0), path, sizeof path)) { pk_last_error = 3; return 0; }
  int err = pk_host_path(path, host, sizeof host);
  if (err) { pk_last_error = (u32)err; return 0; }
  if (!pk_owner_dir[0] || !realpath(pk_owner_dir, own) || !realpath(host, rp)) { pk_last_error = 5; return 0; }
  size_t n = strlen(own);
  if (strncmp(rp, own, n) || rp[n] != '/') { pk_last_error = 5; return 0; }
  if (rmdir(host)) { pk_last_error = errno == ENOTEMPTY ? 145 : errno == ENOTDIR ? 267 : errno == ENOENT ? 2 : 5; return 0; }
  return 1;
}

/* Modules: synthetic handles and tokens returned by GetProcAddress. */
typedef struct { u32 h; char name[64]; } Module;
static Module mods[32]; static int nmods;
static void norm_dll_name(const char *in, char *out, size_t n) {
  const char *base = in; for (const char *p = in; *p; p++) if (*p == '\\' || *p == '/') base = p + 1;
  size_t i = 0; for (; base[i] && i + 1 < n; i++) out[i] = (char)tolower((unsigned char)base[i]); out[i] = 0;
  if (i > 4 && !strcmp(out + i - 4, ".dll")) out[i - 4] = 0;
}
static int mod_allowed_name(const char *n) {
  for (int i = 0; pk_game.modules[i]; i++) if (!strcmp(n, pk_game.modules[i])) return 1;
  return 0;
}
static u32 mod_handle(const char *name) {
  u32 own = pk_library(name); if (own) return own;
  char n[64]; norm_dll_name(name, n, sizeof n);
  if (!mod_allowed_name(n)) return 0;
  for (int i = 0; i < nmods; i++) if (!strcmp(mods[i].name, n)) return mods[i].h;
  if (nmods >= 32) return 0;
  mods[nmods].h = 0x70000000u + 0x100u * (u32)nmods; snprintf(mods[nmods].name, sizeof mods[nmods].name, "%s", n);
  return mods[nmods++].h;
}
static const char *mod_name(u32 h) {
  const char *own = pk_library_file(h); if (own) return own;
  for (int i = 0; i < nmods; i++) if (mods[i].h == h) return mods[i].name;
  return 0;
}
API(kernel32, GetModuleHandleA, 1) {
  u32 p = A(0); if (!p) return pk_image_base();
  char n[64]; const char *s = (const char *)(M + p); norm_dll_name(s, n, sizeof n);
  u32 h = mod_handle(n); if (!h) pk_last_error = 126;
  return h;
}
API(kernel32, LoadLibraryA, 1) {
  u32 p = A(0); if (!p) { pk_last_error = 126; return 0; }
  u32 h = mod_handle((const char *)(M + p)); if (!h) pk_last_error = 126;
  return h;
}
API(kernel32, FreeLibrary, 1) { (void)A(0); return 1; }
API(kernel32, DisableThreadLibraryCalls, 1) { (void)A(0); return 1; }       /* libraries are never told of threads here */
API(kernel32, GetProcAddress, 2) {
  u32 h = A(0), p = A(1); if (!p) { pk_last_error = 127; return 0; }
  const char *name = (const char *)(M + p);
  const char *dll = mod_name(h);
  if (!dll) { fprintf(stderr, "GetProcAddress: no module %08x for %s\n", h, name); pk_last_error = 127; return 0; }
  if (pk_library_file(h) ? !win_token(dll, name) : !win_find(dll, name)) {
    fprintf(stderr, "GetProcAddress: no function %s in %s\n", name, dll);
    pk_last_error = 127; return 0;
  }
  return win_token(dll, name);
}

/* The clock is always fine enough. */
API(winmm, timeBeginPeriod, 1) { (void)A(0); return 0; }
API(winmm, timeEndPeriod, 1) { (void)A(0); return 0; }
