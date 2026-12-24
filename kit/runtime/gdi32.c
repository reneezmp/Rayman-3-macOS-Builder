/* Device contexts on the screen, a window, a surface or a memory bitmap; text with the kit's own font; a little GDI. */
#include <stdlib.h>
#include <string.h>
#include "win.h"
#include "gfx.h"

/* ddraw.c */
void pk_display_mode(int *w, int *h, int *bits);
void pk_screen_picture(PkPicture *p);
void pk_screen_changed(C *c);
/* for ddraw.c and user32.c */
u32 pk_surface_dc(const PkPicture *p);
void pk_dc_free(u32 hdc);
u32 pk_window_dc(u32 hwnd);
int pk_dc_release(C *c, u32 hdc);
int pk_client_rect(C *c, u32 hwnd, int r[4]);

#define DESKTOP_HWND 0x10010u
#define DC_HANDLE 0x0d000000u
#define OBJ_HANDLE 0x0b000000u
#define STOCK_HANDLE 0x0c000000u
#define STOCK_BITMAP (STOCK_HANDLE + 32)

enum { DC_FREE, DC_WINDOW, DC_SURFACE, DC_MEMORY };
typedef struct {
  int type, users, dirty; u32 hwnd;
  PkPicture pic;                                          /* a surface's pixels */
  u32 text, back; int back_mode; u32 align; int curx, cury;
  u32 bitmap, brush, pen, font;
} Dc;
enum { G_FREE, G_BITMAP, G_BRUSH, G_PEN, G_FONT };
typedef struct { int type, w, h, pitch, bits; u32 pixels, color; u8 logfont[60]; } Gobj;
static Dc dcs[256];
static Gobj gobjs[1024];

/* The window's client area on the screen, as {left, top, right, bottom}; asks user32. */
int pk_client_rect(C *c, u32 hwnd, int r[4]) {
  WinApi *get = win_find("user32", "GetClientRect"), *to = win_find("user32", "ClientToScreen");
  if (!get) return 0;
  u32 sp = c->r[4], ns = sp - 64, rect = ns + 24, ok;
  S32(ns + 4, hwnd); S32(ns + 8, rect); c->r[4] = ns;
  ok = get->fn(c);
  if (ok && to) {
    S32(ns + 4, hwnd); S32(ns + 8, rect); ok = to->fn(c);
    u32 w = L32(rect + 8), h = L32(rect + 12);
    if (ok) { S32(rect + 8, L32(rect) + w); S32(rect + 12, L32(rect + 4) + h); }
  }
  c->r[4] = sp;
  if (!ok) return 0;
  for (int i = 0; i < 4; i++) r[i] = (int)L32(rect + 4 * (u32)i);
  return 1;
}

static u32 dc_new(int type) {
  for (int i = 1; i < 256; i++) if (dcs[i].type == DC_FREE) {
    Dc *d = &dcs[i]; memset(d, 0, sizeof *d); d->type = type; d->users = 1;
    d->back = 0xffffffu; d->back_mode = 2; d->bitmap = STOCK_BITMAP; d->brush = STOCK_HANDLE; d->pen = STOCK_HANDLE + 7; d->font = STOCK_HANDLE + 13;
    return DC_HANDLE + 4u * (u32)i;
  }
  pk_die("too many device contexts");
}
static Dc *dc_of(u32 h) {
  u32 i = (h - DC_HANDLE) / 4;
  return h >= DC_HANDLE && !(h & 3) && i < 256 && dcs[i].type ? &dcs[i] : 0;
}
u32 pk_surface_dc(const PkPicture *p) { u32 h = dc_new(DC_SURFACE); dc_of(h)->pic = *p; return h; }
void pk_dc_free(u32 hdc) { Dc *d = dc_of(hdc); if (d) d->type = DC_FREE; }
/* One DC for each window, handed out again while it is in use (BeginPaint need not give it back). */
u32 pk_window_dc(u32 hwnd) {
  if (hwnd == DESKTOP_HWND) hwnd = 0;
  for (int i = 1; i < 256; i++) if (dcs[i].type == DC_WINDOW && dcs[i].hwnd == hwnd) { dcs[i].users++; return DC_HANDLE + 4u * (u32)i; }
  u32 h = dc_new(DC_WINDOW); dc_of(h)->hwnd = hwnd; return h;
}
int pk_dc_release(C *c, u32 hdc) {
  Dc *d = dc_of(hdc); if (!d || d->type != DC_WINDOW) return 0;
  int dirty = d->dirty; d->dirty = 0;
  if (!--d->users) d->type = DC_FREE;
  if (dirty) pk_screen_changed(c);
  return 1;
}

/* ---- drawing ---- */
typedef struct { u8 *px; int pitch, bits, ox, oy, x0, y0, x1, y1; u32 rm, gm, bm; const u32 *pal; } Target;
static Gobj *gobj_of(u32 h, int type) {
  u32 i = (h - OBJ_HANDLE) / 4;
  return h >= OBJ_HANDLE && !(h & 3) && i < 1024 && gobjs[i].type && (!type || gobjs[i].type == type) ? &gobjs[i] : 0;
}
static void masks_for(int bits, u32 *rm, u32 *gm, u32 *bm) {
  *rm = bits == 16 ? 0xf800u : 0xff0000u; *gm = bits == 16 ? 0x7e0u : 0xff00u; *bm = bits == 16 ? 0x1fu : 0xffu;
}
static int target(C *c, Dc *d, Target *t, int writing) {
  PkPicture p; memset(t, 0, sizeof *t);
  if (d->type == DC_MEMORY) {
    Gobj *b = gobj_of(d->bitmap, G_BITMAP); if (!b) return 0;
    t->px = M + b->pixels; t->pitch = b->pitch; t->bits = b->bits; t->x1 = b->w; t->y1 = b->h;
    masks_for(b->bits, &t->rm, &t->gm, &t->bm);
    if (b->bits == 8) { pk_screen_picture(&p); t->pal = p.palette; }
    return 1;
  }
  if (d->type == DC_SURFACE) p = d->pic; else pk_screen_picture(&p);
  t->px = (u8 *)(uintptr_t)p.pixels; t->pitch = p.pitch; t->bits = p.bits; t->x1 = p.w; t->y1 = p.h; t->rm = p.red; t->gm = p.green; t->bm = p.blue; t->pal = p.palette;
  if (d->type == DC_WINDOW) {
    int r[4];
    if (d->hwnd && pk_client_rect(c, d->hwnd, r)) {
      t->ox = r[0]; t->oy = r[1];
      if (r[0] > t->x0) t->x0 = r[0];
      if (r[1] > t->y0) t->y0 = r[1];
      if (r[2] < t->x1) t->x1 = r[2];
      if (r[3] < t->y1) t->y1 = r[3];
    }
    if (writing) d->dirty = 1;
  }
  return 1;
}
static int low_bit(u32 m) { return m ? __builtin_ctz(m) : 0; }
static u32 channel(u32 v8, u32 mask) { int n = __builtin_popcount(mask); return n ? (v8 >> (8 - (n > 8 ? 8 : n))) << low_bit(mask) : 0; }
/* COLORREF is 0x00BBGGRR; 0x01...... is a palette index. */
static u32 pixel_of(const Target *t, u32 cr) {
  u32 r = cr & 255, g = cr >> 8 & 255, b = cr >> 16 & 255;
  if (t->bits == 8) {
    if (cr >> 24 == 1 || !t->pal) return cr & 255;
    int best = 0; i64 bd = 1 << 30;
    for (int i = 0; i < 256; i++) {
      int dr = (int)(t->pal[i] >> 16 & 255) - (int)r, dg = (int)(t->pal[i] >> 8 & 255) - (int)g, db = (int)(t->pal[i] & 255) - (int)b;
      int dist = dr * dr + dg * dg + db * db; if (dist < bd) bd = dist, best = i;
    }
    return (u32)best;
  }
  return channel(r, t->rm) | channel(g, t->gm) | channel(b, t->bm);
}
static u32 expand(u32 v, u32 mask) {
  int n = __builtin_popcount(mask); if (!n) return 0;
  u32 x = (v & mask) >> low_bit(mask); return n >= 8 ? x >> (n - 8) : x * 255u / ((1u << n) - 1u);
}
static u32 colorref_of(const Target *t, u32 v) {
  if (t->bits == 8) { u32 p = t->pal ? t->pal[v & 255] : v * 0x010101u; return (p >> 16 & 255) | (p & 0xff00u) | (p & 255) << 16; }
  return expand(v, t->rm) | expand(v, t->gm) << 8 | expand(v, t->bm) << 16;
}
/* x, y in the DC's coordinates */
static void fill(const Target *t, int x, int y, int w, int h, u32 v) {
  int x0 = x + t->ox, y0 = y + t->oy, x1 = x0 + w, y1 = y0 + h;
  if (x0 < t->x0) x0 = t->x0;
  if (y0 < t->y0) y0 = t->y0;
  if (x1 > t->x1) x1 = t->x1;
  if (y1 > t->y1) y1 = t->y1;
  if (x0 >= x1 || y0 >= y1) return;
  int bpp = t->bits / 8, n = x1 - x0; u8 *first = t->px + y0 * t->pitch + x0 * bpp;
  if (bpp == 1) memset(first, (u8)v, (size_t)n);
  else if (bpp == 2) { u16 *d = (u16 *)first; for (int i = 0; i < n; i++) d[i] = (u16)v; }
  else { u32 *d = (u32 *)first; for (int i = 0; i < n; i++) d[i] = v; }
  for (int k = 1; k < y1 - y0; k++) memcpy(first + k * t->pitch, first, (size_t)(n * bpp));
}

/* ---- the font: 5 x 9 dots (two rows for descenders) in a cell of 8 x 13, one base-32 digit for each row ---- */
static const char font[95][10] = {
  "000000000", "444440400", "AAA000000", "AAVAVAA00", "4FKE5U400", "OP248J300", "CIK8LID00", "448000000", "248884200", "842224800",
  "04LEL4000", "044V44000", "00000C480", "000V00000", "00000CC00", "01248G000",
  "EHJLPHE00", "4C4444E00", "EH1248V00", "V2421HE00", "26AIV2200", "VGU11HE00", "68GUHHE00", "V12488800", "EHHEHHE00", "EHHF12C00",
  "0CC0CC000", "0CC0C4800", "248G84200", "00V0V0000", "842124800", "EH1240400",
  "EH1DLLE00", "EHHHVHH00", "UHHUHHU00", "EHGGGHE00", "SIHHHIS00", "VGGUGGV00", "VGGUGGG00", "EHGNHHF00", "HHHVHHH00", "E44444E00",
  "72222IC00", "HIKOKIH00", "GGGGGGV00", "HRLLHHH00", "HHPLJHH00", "EHHHHHE00", "UHHUGGG00", "EHHHLID00", "UHHUKIH00", "FGGE11U00",
  "V44444400", "HHHHHHE00", "HHHHHA400", "HHHLLLA00", "HHA4AHH00", "HHHA44400", "V1248GV00",
  "E88888E00", "0G8421000", "E22222E00", "4AH000000", "0000000V0", "842000000",
  "00E1FHF00", "GGMPHHU00", "00EGGHE00", "11DJHHF00", "00EHVGE00", "698S88800", "00FHHHF1E", "GGMPHHH00", "40C444E00", "2062222IC",
  "GGIKOKI00", "C44444E00", "00QLLHH00", "00MPHHH00", "00EHHHE00", "00UHHHUGG", "00FHHHF11", "00MPGGG00", "00EGE1U00", "88S889600",
  "00HHHJD00", "00HHHA400", "00HHLLA00", "00HA4AH00", "00HHHHF1E", "00V248V00",
  "244844200", "444444400", "844244800", "0008L2000"};
#define CELL_W 8
#define CELL_H 13
static int font_scale(const Dc *d) {
  Gobj *f = gobj_of(d->font, G_FONT); if (!f) return 1;
  i32 h; memcpy(&h, f->logfont, 4); if (h < 0) h = -h;
  int s = h / CELL_H; return s < 1 ? 1 : s > 8 ? 8 : s;
}
static void draw_chars(const Dc *d, const Target *t, int x, int y, const u8 *str, int n, int s) {
  u32 fg = pixel_of(t, d->text), bg = pixel_of(t, d->back);
  if (d->back_mode == 2) fill(t, x, y, n * CELL_W * s, CELL_H * s, bg);
  for (int i = 0; i < n; i++, x += CELL_W * s) {
    unsigned ch = str[i]; if (ch < 32) ch = 32; else if (ch > 126) ch = '?';
    const char *g = font[ch - 32];
    for (int row = 0; row < 9; row++) {
      int bits = g[row] <= '9' ? g[row] - '0' : g[row] - 'A' + 10;
      for (int col = 0; col < 5; col++) if (bits & (16 >> col)) fill(t, x + (1 + col) * s, y + (2 + row) * s, s, s, fg);
    }
  }
}

API(gdi32, TextOutA, 5) {
  Dc *d = dc_of(A(0)); Target t; int n = (int)A(4);
  if (!d || n < 0 || n > 65536 || (n && !A(3))) return 0;
  if (!target(c, d, &t, 1)) return 1;
  int s = font_scale(d), x = (i32)A(1), y = (i32)A(2), w = n * CELL_W * s;
  if (d->align & 1u) x = d->curx, y = d->cury;
  int left = (d->align & 6u) == 6u ? x - w / 2 : (d->align & 2u) ? x - w : x;
  int top = (d->align & 24u) == 24u ? y - 11 * s : (d->align & 8u) ? y - CELL_H * s : y;
  draw_chars(d, &t, left, top, M + A(3), n, s);
  if (d->align & 1u) d->curx += (d->align & 6u) == 6u ? 0 : (d->align & 2u) ? -w : w;
  return 1;
}
static u32 extent(C *c, u32 hdc, u32 str, int n, u32 out) {
  (void)c; Dc *d = dc_of(hdc); if (!d || !out || n < 0 || (n && !str)) return 0;
  int s = font_scale(d); S32(out, (u32)(n * CELL_W * s)); S32(out + 4, (u32)(CELL_H * s)); return 1;
}
API(gdi32, GetTextExtentPointA, 4) { return extent(c, A(0), A(1), (int)A(2), A(3)); }
API(gdi32, GetTextExtentPoint32A, 4) { return extent(c, A(0), A(1), (int)A(2), A(3)); }
API(gdi32, GetTextMetricsA, 2) {
  Dc *d = dc_of(A(0)); u32 p = A(1); if (!d || !p) return 0;
  int s = font_scale(d); memset(M + p, 0, 56);
  S32(p, (u32)(13 * s)); S32(p + 4, (u32)(11 * s)); S32(p + 8, (u32)(2 * s)); S32(p + 20, (u32)(8 * s)); S32(p + 24, (u32)(8 * s)); S32(p + 28, 400);
  S8(p + 44, 32); S8(p + 45, 126); S8(p + 46, '?'); S8(p + 47, 32);
  return 1;
}
API(user32, DrawTextA, 5) {
  Dc *d = dc_of(A(0)); u32 str = A(1), rp = A(3), f = A(4); int count = (int)A(2);
  if (!d || !rp || !str) return 0;
  if (count < 0) count = (int)strlen((const char *)M + str);
  if (count > 4096) count = 4096;
  int s = font_scale(d), cw = CELL_W * s, lh = CELL_H * s;
  int left = (i32)L32(rp), top = (i32)L32(rp + 4), right = (i32)L32(rp + 8), bottom = (i32)L32(rp + 12);
  static u8 text[4097]; int n = 0;
  for (int i = 0; i < count; i++) {
    u8 ch = L8(str + (u32)i);
    if (ch == '&' && !(f & 0x800u)) { if (i + 1 < count && L8(str + (u32)i + 1) == '&') i++; else continue; }
    if (ch == '\r') continue;
    if ((f & 0x20u) && ch == '\n') ch = ' ';
    text[n++] = ch;
  }
  static int start[4097], len[4097]; int lines = 0, widest = 0, max = (right - left) / cw; if (max < 1) max = 1;
  for (int i = 0; i < n || (!lines && !n); ) {
    int e = i; while (e < n && text[e] != '\n') e++;
    int next = e + 1;
    if ((f & 0x10u) && !(f & 0x20u) && e - i > max) {
      int k = i + max; while (k > i && text[k] != ' ') k--;
      if (k == i) { k = i + max; while (k < e && text[k] != ' ') k++; }   /* a word longer than the line stays whole */
      e = k; next = k; while (next < n && text[next] == ' ') next++;
      if (next < n && text[next] == '\n') next++;
    }
    start[lines] = i; len[lines] = e - i; if ((e - i) * cw > widest) widest = (e - i) * cw;
    lines++; i = next;
    if (!n) break;
  }
  int height = lines * lh;
  int y = top;
  if (f & 0x20u) { if (f & 4u) y = top + (bottom - top - height) / 2; else if (f & 8u) y = bottom - height; }
  if (f & 0x400u) {
    if (!(f & 0x10u) || widest > right - left) S32(rp + 8, (u32)(left + widest));
    S32(rp + 12, (u32)(top + height)); return (u32)height;
  }
  Target t; if (!target(c, d, &t, 1)) return (u32)height;
  if (!(f & 0x100u)) {
    if (left + t.ox > t.x0) t.x0 = left + t.ox;
    if (top + t.oy > t.y0) t.y0 = top + t.oy;
    if (right + t.ox < t.x1) t.x1 = right + t.ox;
    if (bottom + t.oy < t.y1) t.y1 = bottom + t.oy;
  }
  for (int i = 0; i < lines; i++) {
    int w = len[i] * cw, x = (f & 1u) ? left + (right - left - w) / 2 : (f & 2u) ? right - w : left;
    draw_chars(d, &t, x, y + i * lh, text + start[i], len[i], s);
  }
  return (u32)(y - top + height);
}

/* ---- device contexts ---- */
API(user32, GetDC, 1) { return pk_window_dc(A(0)); }
API(user32, GetWindowDC, 1) { return pk_window_dc(A(0)); }
API(user32, ReleaseDC, 2) { return (u32)pk_dc_release(c, A(1)); }
API(gdi32, CreateCompatibleDC, 1) { return dc_new(DC_MEMORY); }
API(gdi32, DeleteDC, 1) { Dc *d = dc_of(A(0)); if (!d || d->type != DC_MEMORY) return 0; d->type = DC_FREE; return 1; }
API(gdi32, SetTextColor, 2) { Dc *d = dc_of(A(0)); if (!d) return 0xffffffffu; u32 old = d->text; d->text = A(1); return old; }
API(gdi32, SetBkColor, 2) { Dc *d = dc_of(A(0)); if (!d) return 0xffffffffu; u32 old = d->back; d->back = A(1); return old; }
API(gdi32, SetBkMode, 2) { Dc *d = dc_of(A(0)); if (!d) return 0; u32 old = (u32)d->back_mode; d->back_mode = (int)A(1); return old; }
API(gdi32, SetTextAlign, 2) { Dc *d = dc_of(A(0)); if (!d) return 0xffffffffu; u32 old = d->align; d->align = A(1); return old; }
API(gdi32, GdiFlush, 0) { return 1; }
API(gdi32, GetDeviceCaps, 2) {
  int w, h, bits; pk_display_mode(&w, &h, &bits);
  switch (A(1)) {
    case 2: return 1;                                    /* a raster display */
    case 8: case 118: return (u32)w;
    case 10: case 117: return (u32)h;
    case 12: return (u32)bits;
    case 14: return 1;
    case 24: return bits > 8 ? 0xffffffffu : 20u;
    case 38: return 0x2a99u | (bits == 8 ? 0x100u : 0u);
    case 88: case 90: return 96;
    case 104: return bits == 8 ? 256 : 0;
    case 116: return 60;
    default: return 0;
  }
}
API(gdi32, GetPaletteEntries, 4) { return 0; }           /* no GDI palettes exist */

/* ---- objects ---- */
static u32 gobj_new(int type) {
  for (int i = 1; i < 1024; i++) if (!gobjs[i].type) { memset(&gobjs[i], 0, sizeof gobjs[i]); gobjs[i].type = type; return OBJ_HANDLE + 4u * (u32)i; }
  pk_die("too many GDI objects");
}
API(gdi32, GetStockObject, 1) { return A(0) <= 19 && A(0) != 9 ? STOCK_HANDLE + A(0) : 0; }
API(gdi32, CreateSolidBrush, 1) { u32 h = gobj_new(G_BRUSH); gobj_of(h, 0)->color = A(0); return h; }
API(gdi32, CreatePen, 3) { u32 h = gobj_new(G_PEN); gobj_of(h, 0)->color = A(2); return h; }
API(gdi32, CreateFontA, 14) {
  u32 h = gobj_new(G_FONT); u8 *lf = gobj_of(h, 0)->logfont;
  for (int i = 0; i < 5; i++) { u32 v = A(i); memcpy(lf + 4 * i, &v, 4); }
  for (int i = 5; i < 13; i++) lf[20 + i - 5] = (u8)A(i);
  if (A(13)) strncpy((char *)lf + 28, (const char *)M + A(13), 31);
  return h;
}
API(gdi32, CreateFontIndirectA, 1) {
  if (!A(0)) return 0;
  u32 h = gobj_new(G_FONT); memcpy(gobj_of(h, 0)->logfont, M + A(0), 60); return h;
}
API(gdi32, CreateCompatibleBitmap, 3) {
  int w = (int)A(1), h = (int)A(2), mw, mh, bits; pk_display_mode(&mw, &mh, &bits);
  if (!dc_of(A(0)) || w < 0 || h < 0 || w > 16384 || h > 16384) return 0;
  if (!w || !h) return STOCK_BITMAP;
  int pitch = (w * (bits / 8) + 3) & ~3;
  u32 px = pk_guest_alloc((u32)pitch * (u32)h, 1); if (!px) return 0;
  u32 o = gobj_new(G_BITMAP); Gobj *b = gobj_of(o, 0); b->w = w; b->h = h; b->bits = bits; b->pitch = pitch; b->pixels = px; return o;
}
API(gdi32, SelectObject, 2) {
  Dc *d = dc_of(A(0)); u32 h = A(1), old; if (!d) return 0;
  Gobj *o = gobj_of(h, 0); int type = o ? o->type : 0;
  if (!o && h >= STOCK_HANDLE && h <= STOCK_BITMAP) {
    u32 n = h - STOCK_HANDLE; type = n <= 5 ? G_BRUSH : n <= 8 ? G_PEN : n == 32 ? G_BITMAP : n >= 10 && n != 15 && n <= 17 ? G_FONT : 0;
  }
  u32 *slot = type == G_BITMAP ? &d->bitmap : type == G_BRUSH ? &d->brush : type == G_PEN ? &d->pen : type == G_FONT ? &d->font : 0;
  if (!slot || (type == G_BITMAP && d->type != DC_MEMORY)) return 0;
  old = *slot; *slot = h; return old;
}
API(gdi32, DeleteObject, 1) {
  u32 h = A(0); Gobj *o = gobj_of(h, 0);
  if (!o) return h >= STOCK_HANDLE && h <= STOCK_BITMAP;
  if (o->pixels) pk_guest_free(o->pixels);
  o->type = G_FREE; return 1;
}
API(gdi32, GetObjectA, 3) {
  Gobj *o = gobj_of(A(0), 0); u32 n = A(1), p = A(2); if (!o) return 0;
  u8 b[60]; memset(b, 0, sizeof b); u32 size;
  if (o->type == G_BITMAP) {
    i32 v[4] = {0, o->w, o->h, o->pitch}; u16 pl[2] = {1, (u16)o->bits};
    memcpy(b, v, 16); memcpy(b + 16, pl, 4); size = 24;           /* bmBits is 0: not a DIB section */
  } else if (o->type == G_FONT) { memcpy(b, o->logfont, 60); size = 60; }
  else if (o->type == G_BRUSH) { memcpy(b + 4, &o->color, 4); size = 12; }
  else { memcpy(b + 12, &o->color, 4); size = 16; }
  if (!p) return size;
  if (n < size) return 0;
  memcpy(M + p, b, size); return size;
}
API(gdi32, BitBlt, 9) {
  Dc *d = dc_of(A(0)), *s = dc_of(A(5)); u32 rop = A(8); Target t, u;
  int x = (i32)A(1), y = (i32)A(2), w = (i32)A(3), h = (i32)A(4), sx = (i32)A(6), sy = (i32)A(7);
  if (!d || w < 0 || h < 0) return 0;
  if (rop == 0x42u || rop == 0xff0062u) {
    if (target(c, d, &t, 1)) fill(&t, x, y, w, h, pixel_of(&t, rop == 0x42u ? 0 : 0xffffffu));
    return 1;
  }
  if (rop != 0x00cc0020u) pk_die("BitBlt raster operation %x is not written yet", rop);
  if (!s) return 0;
  if (!target(c, s, &u, 0) || !target(c, d, &t, 1)) return 1;
  /* clip to both, in the destination's buffer */
  int dx = x + t.ox, dy = y + t.oy, ax = sx + u.ox, ay = sy + u.oy;
  if (dx < t.x0) { ax += t.x0 - dx; w -= t.x0 - dx; dx = t.x0; }
  if (dy < t.y0) { ay += t.y0 - dy; h -= t.y0 - dy; dy = t.y0; }
  if (ax < u.x0) { dx += u.x0 - ax; w -= u.x0 - ax; ax = u.x0; }
  if (ay < u.y0) { dy += u.y0 - ay; h -= u.y0 - ay; ay = u.y0; }
  if (dx + w > t.x1) w = t.x1 - dx;
  if (dy + h > t.y1) h = t.y1 - dy;
  if (ax + w > u.x1) w = u.x1 - ax;
  if (ay + h > u.y1) h = u.y1 - ay;
  if (w <= 0 || h <= 0) return 1;
  int bs = u.bits / 8, bd = t.bits / 8, same = bs == bd && (bs == 1 || (t.rm == u.rm && t.gm == u.gm));
  u8 *from = u.px + ay * u.pitch + ax * bs, *to = t.px + dy * t.pitch + dx * bd;
  int up = same && to > from;
  for (int k = 0; k < h; k++) {
    int row = up ? h - 1 - k : k; u8 *sp = from + row * u.pitch, *dp = to + row * t.pitch;
    if (same) { memmove(dp, sp, (size_t)(w * bs)); continue; }
    u32 last = 0, out = 0; int have = 0;
    for (int i = 0; i < w; i++) {
      u32 v = 0; memcpy(&v, sp + i * bs, (size_t)bs);
      if (!have || v != last) { last = v; have = 1; out = pixel_of(&t, colorref_of(&u, v)); }
      memcpy(dp + i * bd, &out, (size_t)bd);
    }
  }
  return 1;
}
