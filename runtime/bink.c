/* Load the translated Bink video library, its imports and its exports. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "win.h"
#include "trophies.h"

static int loaded;
static u32 entry, image_end, export_rva;
static int video_story;
static int story_video(const char *name) {
  const char *base = name; for (const char *p = name; *p; p++) if (*p == '\\' || *p == '/') base = p + 1;
  static const char *story[] = {"intro.bik", "outro.bik", "ubi.bik", "trailer.bik", "menu10.bik", "menu20.bik", "menu30.bik", "kna60.bik", "mount4x.bik", "fact22.bik", "swamp51.bik", 0};
  for (int i = 0; story[i]; i++) if (!strcasecmp(base, story[i])) return 1;
  return 0;
}
int r3_bink_video_story(void) { return video_story; }

static u32 le32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static u16 le16(const u8 *p) { u16 v; memcpy(&v, p, 2); return v; }
static void guest_str(char *out, size_t n, u32 a) {
  size_t i = 0; for (; i + 1 < n && M[a + i]; i++) out[i] = (char)M[a + i]; out[i] = 0;
}
int r3_bink_loaded(void) { return loaded; }
u32 r3_bink_end(void) { return loaded ? image_end : 0; }
u32 r3_bink_entry(void) { return entry; }

int r3_bink_load(void) {
  char path[4096]; snprintf(path, sizeof path, "%s/binkw32.dll", r3_game_dir);
  FILE *f = fopen(path, "rb"); if (!f) return 0;
  fseek(f, 0, SEEK_END); long len = ftell(f); rewind(f);
  u8 *pe = malloc((size_t)len); if (!pe || fread(pe, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(pe); return 0; }
  fclose(f);
  if (len != 291840) { free(pe); r3_die("binkw32.dll is not the version this runtime was made for (size %ld, expected 291840)", len); }
  { u64 h = 14695981039346656037ull; for (long i = 0; i < len; i++) { h ^= pe[i]; h *= 1099511628211ull; }
    if (h != 0xcf67bdcf49096b35ull) { free(pe); r3_die("binkw32.dll is not the version this runtime was made for (checksum %016llx)", (unsigned long long)h); } }
  u32 p = le32(pe + 60), oh = le16(pe + p + 20), ns = le16(pe + p + 6);
  if (le16(pe + p + 24) != 0x10b || le32(pe + p + 24 + 28) != R3_BINK_BASE) { free(pe); r3_die("binkw32.dll is not a PE32 DLL at 0x%08x", R3_BINK_BASE); }
  u32 hdr = le32(pe + p + 24 + 60), size = le32(pe + p + 24 + 56);
  if (hdr > (u32)len) hdr = (u32)len;
  memcpy(M + R3_BINK_BASE, pe, hdr);
  for (u16 i = 0; i < ns; i++) {
    u8 *s = pe + p + 24 + oh + 40 * i;
    u32 rs = le32(s + 16), rp = le32(s + 20), va = le32(s + 12);
    if (rp + rs <= (u32)len && va + rs <= size) memcpy(M + R3_BINK_BASE + va, pe + rp, rs);
  }
  free(pe);
  image_end = R3_BINK_BASE + size;
  u32 imp = le32(M + R3_BINK_BASE + p + 24 + 104);
  if (imp) for (u32 d = R3_BINK_BASE + imp; ; d += 20) {
    u32 oft = L32(d), namep = L32(d + 12), ft = L32(d + 16);
    if (!namep) break;
    char dll[128], name[256]; guest_str(dll, sizeof dll, R3_BINK_BASE + namep);
    for (u32 k = 0, th = oft ? oft : ft; ; k++) {
      u32 v = L32(R3_BINK_BASE + th + 4 * k); if (!v) break;
      if (v & 0x80000000u) snprintf(name, sizeof name, "#%u", v & 0xffffu);
      else guest_str(name, sizeof name, R3_BINK_BASE + v + 2);
      S32(R3_BINK_BASE + ft + 4 * k, win_token(dll, name));
    }
  }
  export_rva = le32(M + R3_BINK_BASE + p + 24 + 96);
  entry = R3_BINK_BASE + L32(R3_BINK_BASE + p + 40);
  loaded = 1;
  return 1;
}

/* BinkOpen uses the requested sound track only when this flag is set. */
u32 r3_bink_open_flags(u32 namep, u32 flags) {
  char name[4096], host[4096], h[0x2c];
  guest_str(name, sizeof name, namep);
  video_story = story_video(name);
  if (r3_host_path(name, host, sizeof host)) return flags;
  FILE *f = fopen(host, "rb"); if (!f) return flags;
  size_t n = fread(h, 1, sizeof h, f); fclose(f);
  if (n != sizeof h || memcmp(h, "BIKi", 4)) return flags;
  if (r3_app_mode) r3_trophies_video(name);
  u32 tracks = le32(h + 0x28), want = L32(R3_BINK_BASE + 0x3a03c);
  return tracks > 1 && want >= 1 && want <= tracks ? flags | 0x4000 : flags;
}
int r3_bink_export(const char *name, u32 *out) {
  if (!loaded || !export_rva) return 0;
  u32 e = R3_BINK_BASE + export_rva;
  u32 n = L32(e + 24), an = L32(e + 32), ao = L32(e + 36), af = L32(e + 28);
  for (u32 i = 0; i < n; i++) {
    const char *s = (const char *)(M + R3_BINK_BASE + L32(R3_BINK_BASE + an + 4 * i));
    if (!strcmp(s, name)) {
      u16 ord; memcpy(&ord, M + R3_BINK_BASE + ao + 2 * i, 2);
      u32 r = L32(R3_BINK_BASE + af + 4u * ord);
      if (r >= export_rva) return 0;
      *out = R3_BINK_BASE + r; return 1;
    }
  }
  return 0;
}
