/* The registry. A game finds the values that its description lists (PkGame.reg), and what it wrote itself: that lies in the player's folder, in registry.txt,
   one value a line: key, name, type, the bytes in hexadecimal, with tabs between them. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "win.h"
#include "game.h"

typedef struct { char *key, *name; u32 type, n; u8 *data; } Value;
static Value *values; static int nvalues;
#define REG_HANDLES 256
static char *opened[REG_HANDLES]; static int nopened;

static int gstr(u32 p, char *out, size_t n) {
  size_t i = 0; if (p) for (; i + 1 < n && L8(p + (u32)i); i++) out[i] = (char)L8(p + (u32)i);
  out[i] = 0; return p != 0;
}
static Value *find(const char *key, const char *name) {
  for (int i = 0; i < nvalues; i++) if (!strcasecmp(values[i].key, key) && !strcasecmp(values[i].name, name)) return &values[i];
  return 0;
}
static void put(const char *key, const char *name, u32 type, const void *data, u32 n) {
  Value *v = find(key, name);
  if (!v) { values = realloc(values, (size_t)(nvalues + 1) * sizeof *values); if (!values) pk_die("out of memory"); v = &values[nvalues++]; v->key = strdup(key); v->name = strdup(name); v->data = 0; }
  u8 *copy = malloc(n + 1); if (!copy) pk_die("out of memory"); memcpy(copy, data, n); free(v->data); v->type = type; v->n = n; v->data = copy;
}
static void file_name(char *out, size_t n) { snprintf(out, n, "%s/registry.txt", pk_owner_dir); }
static void load(void) {
  static int done; if (done) return; done = 1;
  for (const PkReg *r = pk_game.reg; r && r->key; r++) if (r->text) put(r->key, r->name, 1, r->text, (u32)strlen(r->text) + 1); else put(r->key, r->name, 4, &r->number, 4);
  if (!pk_owner_dir[0]) return;
  char p[4200]; file_name(p, sizeof p); FILE *f = fopen(p, "r"); if (!f) return;
  static char line[70000]; static u8 b[32768];
  while (fgets(line, sizeof line, f)) {
    char *name = strchr(line, '\t'), *type = name ? strchr(name + 1, '\t') : 0, *hex = type ? strchr(type + 1, '\t') : 0; if (!hex) continue;
    *name++ = *type++ = *hex++ = 0; u32 n = 0; unsigned x; while (n < sizeof b && sscanf(hex + 2 * n, "%2x", &x) == 1) b[n++] = (u8)x;
    put(line, name, (u32)atoi(type), b, n);
  }
  fclose(f);
}
/* For the game's part: a number as the game will find it. Call it after the last change to PkGame.reg. */
u32 pk_reg_number(const char *key, const char *name) { load(); Value *v = find(key, name); u32 n = 0; if (v && v->type == 4 && v->n == 4) memcpy(&n, v->data, 4); return n; }
static void save(void) {
  if (!pk_owner_dir[0]) return;
  char p[4200], q[4210]; file_name(p, sizeof p); snprintf(q, sizeof q, "%s.new", p); FILE *f = fopen(q, "w"); if (!f) return;
  for (int i = 0; i < nvalues; i++) {
    fprintf(f, "%s\t%s\t%u\t", values[i].key, values[i].name, values[i].type);
    for (u32 k = 0; k < values[i].n; k++) fprintf(f, "%02x", values[i].data[k]);
    fputc('\n', f);
  }
  if (!fclose(f)) rename(q, p);
}
static const char *key_of(u32 h) { return h - 0x1200u < (u32)nopened ? opened[h - 0x1200u] : 0; }
static u32 key_open(u32 parent, const char *sub, u32 out, int create) {
  load(); char full[1024]; const char *up = key_of(parent); snprintf(full, sizeof full, "%s%s%s", up ? up : "", up && sub[0] ? "\\" : "", sub);
  size_t l = strlen(full); while (l && full[l - 1] == '\\') full[--l] = 0;
  int there = create; for (int i = 0; i < nvalues && !there; i++) there = !strncasecmp(values[i].key, full, l) && (!values[i].key[l] || values[i].key[l] == '\\');
  int k = 0; while (k < nopened && strcasecmp(opened[k], full)) k++;
  if (!there && k == nopened) return 2;
  if (k == nopened) { if (nopened == REG_HANDLES) return 8; opened[nopened++] = strdup(full); }
  if (out) S32(out, 0x1200u + (u32)k);
  return 0;
}
static u32 query(u32 h, const char *name, u32 typep, u32 datap, u32 sizep, int wide) {
  load(); const char *key = key_of(h); if (!key) return 6;
  Value *v = find(key, name); if (!v) return 2;
  int w = wide && v->type == 1; u32 need = w ? 2 * v->n : v->n;
  if (typep) S32(typep, v->type);
  if (datap && sizep && L32(sizep) < need) { S32(sizep, need); return 234; }
  if (datap) { if (w) for (u32 i = 0; i < v->n; i++) S16(datap + 2 * i, v->data[i]); else memcpy(M + datap, v->data, need); }
  if (sizep) S32(sizep, need);
  return 0;
}
static void wstr(u32 p, char *out, size_t n) { size_t i = 0; for (; p && i + 1 < n; i++) { u16 ch = L16(p + 2 * (u32)i); if (!ch) break; out[i] = ch < 256 ? (char)ch : '?'; } out[i] = 0; }

API(advapi32, RegOpenKeyA, 3) { char s[512]; gstr(A(1), s, sizeof s); return key_open(A(0), s, A(2), 0); }
API(advapi32, RegOpenKeyExA, 5) { char s[512]; gstr(A(1), s, sizeof s); return key_open(A(0), s, A(4), 0); }
API(advapi32, RegOpenKeyW, 3) { char s[512]; wstr(A(1), s, sizeof s); return key_open(A(0), s, A(2), 0); }
API(advapi32, RegCreateKeyExA, 9) { char s[512]; gstr(A(1), s, sizeof s); int is = !key_open(A(0), s, 0, 0); if (A(8)) S32(A(8), is ? 2 : 1); return key_open(A(0), s, A(7), 1); }
API(advapi32, RegQueryValueExA, 6) { char s[256]; gstr(A(1), s, sizeof s); return query(A(0), s, A(3), A(4), A(5), 0); }
API(advapi32, RegQueryValueExW, 6) { char s[256]; wstr(A(1), s, sizeof s); return query(A(0), s, A(3), A(4), A(5), 1); }
API(advapi32, RegSetValueExA, 6) {
  load(); const char *key = key_of(A(0)); if (!key) return 6;
  char s[256]; gstr(A(1), s, sizeof s); Value *v = find(key, s);
  if (v && v->type == A(3) && v->n == A(5) && !memcmp(v->data, M + A(4), v->n)) return 0;
  put(key, s, A(3), M + A(4), A(5)); save(); return 0;
}
API(advapi32, RegEnumValueA, 8) {
  load(); const char *key = key_of(A(0)); if (!key) return 6;
  u32 k = A(1);
  for (int i = 0; i < nvalues; i++) if (!strcasecmp(values[i].key, key) && !k--) {
    Value *v = &values[i]; u32 l = (u32)strlen(v->name); if (L32(A(3)) <= l) return 234;
    memcpy(M + A(2), v->name, l + 1); S32(A(3), l); if (A(5)) S32(A(5), v->type);
    if (A(6) && A(7) && L32(A(7)) < v->n) { S32(A(7), v->n); return 234; }
    if (A(6)) memcpy(M + A(6), v->data, v->n); if (A(7)) S32(A(7), v->n);
    return 0;
  }
  return 259;
}
API(advapi32, RegCloseKey, 1) { return 0; }
