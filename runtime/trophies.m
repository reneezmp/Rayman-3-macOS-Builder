/* Trophies: the list, the earned ones and their file.  App mode only. */
#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <Metal/Metal.h>
#include <dispatch/dispatch.h>
#include <math.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "win.h"
#include "app.h"
#include "gfx.h"
#include "trophies.h"

typedef enum { TROPHY_BRONZE, TROPHY_SILVER, TROPHY_GOLD } TrophyMetal;
typedef enum { TROPHY_WORLD, TROPHY_STORY_END } TrophyKind;

/* Titles have a capital only where a sentence would, in both languages (the owner's choice).
   One table, one line per trophy.  The condition is a world number, or the story's end. */
typedef struct {
  const char *id;
  TrophyMetal metal;
  int hidden;
  const char *title_en, *title_fr, *text_en, *text_fr;
  TrophyKind kind;
  int world;
} TrophyDef;

static const TrophyDef trophy_defs[] = {
  {"world1", TROPHY_BRONZE, 0, "A fresh start", "Nouveau départ",
   "The Fairy Council gives the adventure its first spark.", "Le Concile des Fées donne le premier élan de l'aventure.",
   TROPHY_WORLD, 1},
  {"world2", TROPHY_BRONZE, 0, "Into the woods", "En plein bois",
   "Clearleaf Forest: the trail begins under the leaves.", "La Forêt de Claire-Feuille : le sentier commence sous les feuilles.",
   TROPHY_WORLD, 2},
  {"world3", TROPHY_BRONZE, 0, "Murk and mire", "Marais et mystères",
   "The Bog of Murk: muddy boots ahead.", "Les Marais Crapoteux : attention aux bottes crottées.",
   TROPHY_WORLD, 3},
  {"world4", TROPHY_BRONZE, 0, "Rest in pieces", "Repos éternel",
   "The Land of the Livid Dead: a lively detour.", "La Lande aux Esprits Frappés : un détour plein de vie.",
   TROPHY_WORLD, 4},
  {"world5", TROPHY_SILVER, 0, "Sand and secrets", "Sable et secrets",
   "The Desert of the Knaaren: hot sand, cool nerves.", "Le Désert des Knaarens : sable chaud, nerfs solides.",
   TROPHY_WORLD, 5},
  {"world6", TROPHY_SILVER, 0, "The long way", "Le grand détour",
   "The Longest Shortcut: the shortcut was not that short.", "Le Grand Raccourci : le raccourci n'était pas si court.",
   TROPHY_WORLD, 6},
  {"world7", TROPHY_SILVER, 0, "Cloud nine", "La tête dans les nuages",
   "The Summit Beyond the Clouds: a well-earned view.", "Le Sommet d'Outre-Nuées : une vue bien méritée.",
   TROPHY_WORLD, 7},
  {"world8", TROPHY_SILVER, 0, "Hoodlum hideout", "Repaire des Hoodlums",
   "Hoodlum Headquarters: you found their hideout.", "Le Quartier Général Hoodlums : tu as trouvé leur repaire.",
   TROPHY_WORLD, 8},
  {"world9", TROPHY_SILVER, 1, "Top of the heap", "Au sommet",
   "The Tower of the Leptys: the view is worth the climb.", "La Tour du Leptys : la vue vaut la montée.",
   TROPHY_WORLD, 9},
  {"finished", TROPHY_GOLD, 1, "The end?", "La fin ?",
   "The story is over. For now.", "L'histoire est finie. Pour l'instant.",
   TROPHY_STORY_END, 0},
};
#define N_TROPHIES (sizeof trophy_defs / sizeof trophy_defs[0])

static pthread_mutex_t trophy_mutex = PTHREAD_MUTEX_INITIALIZER;
static NSMutableDictionary<NSString *, id> *trophy_entries;
static int trophy_started;
static dispatch_queue_t trophy_io;
static unsigned long long trophy_generation;
static int trophy_dirty;
static int trophy_flushing;

static int trophy_fr(void) { return !strcmp(r3_app_language(), "French"); }
static int trophy_hidden_env(void) {
  const char *h = getenv("R3_HIDDEN");
  return h && strcmp(h, "0");
}
static int trophy_test_conditions(void) {
  return r3_app_mode && trophy_hidden_env() && getenv("R3_TROPHY_TEST");
}
static const char *trophy_base(const char *path) {
  const char *b = path;
  for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/') b = p + 1;
  return b;
}
/* sea_10 opens world 7: so says the exe's own table of first levels, at 0x5bee94. */
static int trophy_world_of_level(const char *base) {
  static const struct { const char *prefix; int world; } t[] = {
    {"intro_", 1}, {"wood_", 2}, {"swamp_", 3}, {"moor_", 4}, {"knaar_", 5},
    {"flash_", 6}, {"sea_", 7}, {"mount_", 7}, {"fact_", 8}, {"tower_", 9}, {"lept_", 9}, {0, 0}
  };
  for (int i = 0; t[i].prefix; i++) if (!strncasecmp(base, t[i].prefix, strlen(t[i].prefix))) return t[i].world;
  return 0;
}
static NSString *trophy_iso_now(void) {
  NSDateFormatter *f = [NSDateFormatter new];
  f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
  f.dateFormat = @"yyyy-MM-dd'T'HH:mm:ss'Z'";
  f.timeZone = [NSTimeZone timeZoneWithAbbreviation:@"UTC"];
  return [f stringFromDate:[NSDate date]];
}
static NSString *trophy_mac_name(void) {
  char h[256] = "";
  gethostname(h, sizeof h - 1);
  NSString *s = [NSString stringWithUTF8String:h];
  if (!s.length) return @"This Mac";
  if ([s hasSuffix:@".local"]) s = [s substringToIndex:s.length - 6];
  return s;
}

@interface R3TrophyNote : NSObject
@property(strong) NSString *header, *title;
@property(assign) TrophyMetal metal;
@property(assign) int summary;
@property(strong) id<MTLTexture> texture;
@property(assign) int textureState;      /* 0 none, 1 being made, 2 ready, 3 failed */
@property(assign) int texW, texH;
@property(assign) double elapsed, lastTick;
@property(assign) int started;
@end
@implementation R3TrophyNote
@end

static NSMutableArray<R3TrophyNote *> *trophy_pending;
static R3TrophyNote *trophy_active;
static dispatch_queue_t trophy_draw_queue;
static _Atomic int trophy_notify_enabled = 1;
static _Atomic int trophy_reduce_motion;
static double trophy_normal_since;
static void trophy_page_refresh_async(void);
static void trophy_test_page_hook(void);
static void trophy_test_levels_hook(void);
static void trophy_write_status(void);
static pthread_mutex_t trophy_test_mutex = PTHREAD_MUTEX_INITIALIZER;
static NSMutableArray<NSString *> *trophy_test_events;
static void trophy_test_event(NSString *fmt, ...) NS_FORMAT_FUNCTION(1, 2);

static double trophy_now(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000000.0; }
static NSString *trophy_localized(NSString *en, NSString *fr) { return trophy_fr() ? fr : en; }
static TrophyMetal trophy_metal_max(TrophyMetal a, TrophyMetal b) { return a > b ? a : b; }
static void trophy_note_set_summary(R3TrophyNote *n) {
  n.title = [NSString stringWithFormat:trophy_localized(@"%d trophies earned", @"%d trophées obtenus"), n.summary];
}
static R3TrophyNote *trophy_note_new(const TrophyDef *d) {
  R3TrophyNote *n = [R3TrophyNote new];
  n.header = trophy_localized(@"Trophy earned", @"Trophée obtenu");
  n.title = [NSString stringWithUTF8String:trophy_fr() ? d->title_fr : d->title_en];
  n.metal = d->metal;
  return n;
}
static void trophy_queue_trophy(const TrophyDef *d) {
  if (!r3_app_mode || !d || !atomic_load_explicit(&trophy_notify_enabled, memory_order_relaxed)) return;
  if (!trophy_pending) trophy_pending = [NSMutableArray array];
  if (trophy_pending.count && trophy_pending[0].summary) {
    R3TrophyNote *s = trophy_pending[0];
    s.summary++;
    s.metal = trophy_metal_max(s.metal, d->metal);
    trophy_note_set_summary(s);
    return;
  }
  [trophy_pending addObject:trophy_note_new(d)];
  if (trophy_pending.count > 2) {
    int count = 0; TrophyMetal metal = TROPHY_BRONZE;
    for (R3TrophyNote *n in trophy_pending) { count += n.summary ? n.summary : 1; metal = trophy_metal_max(metal, n.metal); }
    R3TrophyNote *s = [R3TrophyNote new];
    s.header = trophy_localized(@"Well played!", @"Bien joué !");
    s.metal = metal; s.summary = count;
    trophy_note_set_summary(s);
    [trophy_pending removeAllObjects];
    [trophy_pending addObject:s];
  }
}

/* The trophy drawing is ours: a cup, a stem and a base, in the metal's colour. */
static CGColorRef trophy_metal_color(TrophyMetal metal, int locked, CGFloat *shade) {
  CGFloat r, g, b;
  if (locked) { r = 0.43; g = 0.45; b = 0.48; }
  else if (metal == TROPHY_GOLD) { r = 0.98; g = 0.78; b = 0.14; }
  else if (metal == TROPHY_SILVER) { r = 0.76; g = 0.79; b = 0.84; }
  else { r = 0.78; g = 0.47; b = 0.19; }
  if (shade) *shade = locked ? 0.30 : 0.62;
  return CGColorCreateGenericRGB(r, g, b, 1.0);
}
static void trophy_draw_icon(CGContextRef ctx, CGRect r, TrophyMetal metal, int locked) {
  CGFloat shade; CGColorRef main = trophy_metal_color(metal, locked, &shade);
  CGColorRef dark = CGColorCreateGenericRGB(0.10, 0.11, 0.13, locked ? 0.30 : 0.22);
  CGContextSaveGState(ctx);
  CGContextTranslateCTM(ctx, r.origin.x, r.origin.y);
  CGContextScaleCTM(ctx, r.size.width, r.size.height);
  if (locked) { CGContextSetAlpha(ctx, 0.72); CGContextBeginTransparencyLayer(ctx, NULL); }   /* one layer: overlapping parts do not get darker */
  /* the two handles */
  CGContextSetStrokeColorWithColor(ctx, main);
  CGContextSetLineWidth(ctx, 0.070);
  CGContextStrokeEllipseInRect(ctx, CGRectMake(0.09, 0.45, 0.26, 0.29));
  CGContextStrokeEllipseInRect(ctx, CGRectMake(0.65, 0.45, 0.26, 0.29));
  /* the stem and the base */
  CGContextSetFillColorWithColor(ctx, main);
  CGContextFillRect(ctx, CGRectMake(0.455, 0.25, 0.09, 0.25));
  CGPathRef base = CGPathCreateWithRoundedRect(CGRectMake(0.27, 0.10, 0.46, 0.13), 0.04, 0.04, NULL);
  CGContextAddPath(ctx, base); CGContextFillPath(ctx); CGPathRelease(base);
  /* the cup */
  CGMutablePathRef cup = CGPathCreateMutable();
  CGPathMoveToPoint(cup, NULL, 0.24, 0.88);
  CGPathAddLineToPoint(cup, NULL, 0.76, 0.88);
  CGPathAddLineToPoint(cup, NULL, 0.71, 0.64);
  CGPathAddCurveToPoint(cup, NULL, 0.68, 0.48, 0.57, 0.44, 0.50, 0.44);
  CGPathAddCurveToPoint(cup, NULL, 0.43, 0.44, 0.32, 0.48, 0.29, 0.64);
  CGPathCloseSubpath(cup);
  CGContextAddPath(ctx, cup); CGContextFillPath(ctx); CGPathRelease(cup);
  /* a little light on the cup */
  CGContextSetFillColorWithColor(ctx, dark);
  CGContextFillRect(ctx, CGRectMake(0.33, 0.62, 0.055, 0.18));
  CGContextSetFillColorWithColor(ctx, main);
  CGContextFillRect(ctx, CGRectMake(0.39, 0.61, 0.035, 0.19));
  if (locked) CGContextEndTransparencyLayer(ctx);
  CGContextRestoreGState(ctx);
  CGColorRelease(main); CGColorRelease(dark);
}
static CTFontRef trophy_font(CGFloat size, int bold) {
  return CTFontCreateUIFontForLanguage(bold ? kCTFontUIFontEmphasizedSystem : kCTFontUIFontSystem, size, NULL);
}
static CTLineRef trophy_line(NSString *text, CTFontRef font, CGColorRef color) {
  NSDictionary *attrs = @{(__bridge id)kCTFontAttributeName: (__bridge id)font,
    (__bridge id)kCTForegroundColorAttributeName: (__bridge id)color};
  NSAttributedString *as = [[NSAttributedString alloc] initWithString:(text ?: @"") attributes:attrs];
  return CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)as);
}
static const CGFloat trophy_panel_h = 168.0;
static void trophy_fail_note(R3TrophyNote *n) {
  @synchronized(n) { n.textureState = 3; }
}
/* Core Text and Core Graphics, on a queue of our own, never on the game's thread. */
static void trophy_build_texture(R3TrophyNote *n, void *devp) {
  @autoreleasepool {
    id<MTLDevice> dev = (__bridge id<MTLDevice>)devp;
    if (!dev) { trophy_fail_note(n); return; }
    CTFontRef fh = trophy_font(28.0, 0);
    CTFontRef ft = trophy_font(56.0, 1);
    CGColorRef cHead = CGColorCreateGenericRGB(0.86, 0.88, 0.92, 0.96);
    CGColorRef cTitle = CGColorCreateGenericRGB(1, 1, 1, 1);
    CTLineRef lh = trophy_line(n.header, fh, cHead);
    CTLineRef lt = trophy_line(n.title, ft, cTitle);
    CGFloat ah = 0, dh = 0, lhgt = 0, at = 0, dt = 0, lt_leading = 0;
    double wh = lh ? CTLineGetTypographicBounds(lh, &ah, &dh, &lhgt) : 0;
    double wt = lt ? CTLineGetTypographicBounds(lt, &at, &dt, &lt_leading) : 0;
    CGFloat pad = 26.0, icon = 112.0, gap = 20.0;
    CGFloat pw = ceil(pad * 2 + icon + gap + MAX(wh, wt));
    if (pw < 300) pw = 300;
    if (pw > 4096) pw = 4096;
    CGFloat ph = trophy_panel_h;
    NSMutableData *pixels = [NSMutableData dataWithLength:(NSUInteger)pw * (NSUInteger)ph * 4];
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = pixels.length ? CGBitmapContextCreate(pixels.mutableBytes, (size_t)pw, (size_t)ph, 8, (size_t)pw * 4, cs,
      kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little) : NULL;
    if (!ctx || !lh || !lt) {
      if (ctx) CGContextRelease(ctx);
      CGColorSpaceRelease(cs); if (lh) CFRelease(lh); if (lt) CFRelease(lt); CFRelease(fh); CFRelease(ft);
      CGColorRelease(cHead); CGColorRelease(cTitle); trophy_fail_note(n); return;
    }
    CGRect all = CGRectMake(0, 0, pw, ph);
    CGColorRef panel = CGColorCreateGenericRGB(0.075, 0.085, 0.105, 0.84);
    CGColorRef edge = CGColorCreateGenericRGB(1, 1, 1, 0.15);
    CGPathRef rp = CGPathCreateWithRoundedRect(all, 28, 28, NULL);
    CGContextAddPath(ctx, rp); CGContextSetFillColorWithColor(ctx, panel); CGContextFillPath(ctx);
    CGContextAddPath(ctx, rp); CGContextSetStrokeColorWithColor(ctx, edge); CGContextSetLineWidth(ctx, 2.0); CGContextStrokePath(ctx);
    CGPathRelease(rp);
    trophy_draw_icon(ctx, CGRectMake(pad, (ph - icon) / 2, icon, icon), n.metal, 0);
    CGFloat th = ah + dh, tt = at + dt, total = th + 6 + tt;
    CGFloat top = (ph - total) / 2;
    CGContextSetTextPosition(ctx, pad + icon + gap, ph - (top + ah));
    CTLineDraw(lh, ctx);
    CGContextSetTextPosition(ctx, pad + icon + gap, ph - (top + th + 6 + at));
    CTLineDraw(lt, ctx);
    CGContextFlush(ctx);
    CGContextRelease(ctx); CGColorSpaceRelease(cs); CGColorRelease(panel); CGColorRelease(edge);
    CFRelease(lh); CFRelease(lt); CFRelease(fh); CFRelease(ft); CGColorRelease(cHead); CGColorRelease(cTitle);
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
      width:(NSUInteger)pw height:(NSUInteger)ph mipmapped:NO];
    td.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
    if (!tex) { trophy_fail_note(n); return; }
    [tex replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)pw, (NSUInteger)ph) mipmapLevel:0
      withBytes:pixels.bytes bytesPerRow:(NSUInteger)pw * 4];
    @synchronized(n) { n.texture = tex; n.texW = (int)pw; n.texH = (int)ph; n.textureState = 2; }
  }
}
static void trophy_start_texture(R3TrophyNote *n) {
  if (!trophy_draw_queue) return;
  @synchronized(n) {
    if (n.textureState != 0) return;
    n.textureState = 1;
  }
  void *devp = r3_gfx_device();
  if (!devp) { trophy_fail_note(n); return; }
  dispatch_async(trophy_draw_queue, ^{ trophy_build_texture(n, devp); });
}
static void trophy_tick(void) {
  if (!r3_app_mode) return;
  if (!atomic_load_explicit(&trophy_notify_enabled, memory_order_relaxed)) { trophy_active = nil; [trophy_pending removeAllObjects]; return; }
  if (!trophy_active && (!trophy_pending || !trophy_pending.count)) return;
  double now = trophy_now();
  if (!trophy_active) {
    if (!trophy_pending.count) return;
    trophy_active = trophy_pending[0];
    [trophy_pending removeObjectAtIndex:0];
    trophy_active.elapsed = 0; trophy_active.started = 0; trophy_active.lastTick = now;
    trophy_start_texture(trophy_active);
  }
  R3TrophyNote *n = trophy_active;
  int state; @synchronized(n) { state = n.textureState; }
  if (state == 3) { trophy_active = nil; return; }
  if (state != 2) return;
  int safe = trophy_normal_since > 0 && now - trophy_normal_since >= 2.0;
  if (!n.started) {
    if (!safe) { n.lastTick = now; return; }
    n.started = 1; n.elapsed = 0; n.lastTick = now;
    trophy_test_event(@"show %@", n.title);
    audio_chime();
    return;
  }
  if (!safe) { n.lastTick = now; return; }
  double dt = now - n.lastTick; if (dt < 0) dt = 0; if (dt > 0.25) dt = 0.25;
  n.elapsed += dt; n.lastTick = now;
  if (n.elapsed >= 5.6) { trophy_test_event(@"end %@", n.title); trophy_active = nil; }
}
int r3_trophies_overlay(unsigned int w, unsigned int h, R3TrophyOverlay *out) {
  if (!out || !w || !h || !r3_app_mode) return 0;
  if (!atomic_load_explicit(&trophy_notify_enabled, memory_order_relaxed)) return 0;
  R3TrophyNote *n = trophy_active;
  if (!n || !n.started) return 0;
  int state; id<MTLTexture> tex; int tw = 0, th = 0;
  @synchronized(n) { state = n.textureState; tex = n.texture; tw = n.texW; th = n.texH; }
  if (state != 2 || !tex || !tw || !th) return 0;
  double now = trophy_now();
  if (!trophy_normal_since || now - trophy_normal_since < 2.0) return 0;
  double t = n.elapsed;
  if (t < 0 || t >= 5.6) return 0;
  float scale = (float)h / 1664.0f;
  float panelW = (float)tw * scale, panelH = (float)th * scale;
  float maxW = 0.8f * (float)w;
  if (panelW > maxW && panelW > 0) { float k = maxW / panelW; scale *= k; panelW *= k; panelH *= k; }
  float topMargin = 0.04f * (float)h, top, alpha = 1.0f;
  int reduce = atomic_load_explicit(&trophy_reduce_motion, memory_order_relaxed);
  if (reduce) {
    top = topMargin;
    if (t < 0.3) alpha = (float)(t / 0.3);
    else if (t < 5.3) alpha = 1.0f;
    else if (t < 5.6) alpha = 1.0f - (float)((t - 5.3) / 0.3);
    else return 0;
    if (alpha < 0) alpha = 0; if (alpha > 1) alpha = 1;
  } else {
    float startTop = -panelH;
    if (t < 0.3) { float u = (float)(t / 0.3); u = u * u * (3 - 2 * u); top = startTop + (topMargin - startTop) * u; }
    else if (t < 5.3) top = topMargin;
    else if (t < 5.6) { float u = (float)((t - 5.3) / 0.3); u = u * u * (3 - 2 * u); top = topMargin + (startTop - topMargin) * u; }
    else return 0;
  }
  float x = ((float)w - panelW) / 2.0f;
  out->texture = (__bridge void *)tex;
  out->x0 = x / (float)w * 2.0f - 1.0f;
  out->x1 = (x + panelW) / (float)w * 2.0f - 1.0f;
  out->y0 = 1.0f - (top + panelH) / (float)h * 2.0f;
  out->y1 = 1.0f - top / (float)h * 2.0f;
  out->alpha = alpha;
  out->capture = (getenv("R3_TROPHY_SHOT") && t >= 2.8 && t < 5.3) ? 1 : 0;
  return 1;
}
void r3_trophies_settings_changed(void) {
  int en = r3_ini_int("C:\\Rayman3\\display.ini", "Display", "TrophyNotifications", 1) != 0;
  atomic_store_explicit(&trophy_notify_enabled, en, memory_order_relaxed);
}
static const TrophyDef *trophy_find(const char *id) {
  for (size_t i = 0; i < N_TROPHIES; i++) if (!strcmp(trophy_defs[i].id, id)) return &trophy_defs[i];
  return 0;
}
static NSString *trophy_path(void) {
  return [[NSString stringWithUTF8String:r3_owner_dir] stringByAppendingPathComponent:@"trophies.json"];
}
static NSString *trophy_bad_path(NSString *path) {
  NSDateFormatter *f = [NSDateFormatter new];
  f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
  f.dateFormat = @"yyyy-MM-dd HH.mm.ss";
  f.timeZone = [NSTimeZone localTimeZone];
  NSString *base = [NSString stringWithFormat:@"%@.bad-%@", path, [f stringFromDate:[NSDate date]]];
  NSString *cand = base;
  int k = 2;
  while (access(cand.UTF8String, F_OK) == 0) cand = [NSString stringWithFormat:@"%@ (%d)", base, k++];
  return cand;
}
/* A file that cannot be understood is moved aside, never overwritten and never deleted. */
static void trophy_bad_rename(NSString *path) {
  NSString *dst = trophy_bad_path(path);
  if (rename(path.UTF8String, dst.UTF8String) != 0) return;
}
static void trophy_load_file(void) {
  @autoreleasepool {
    NSString *path = trophy_path();
    NSData *d = [NSData dataWithContentsOfFile:path];
    NSDictionary *trophies = nil;
    if (d) {
      id root = [NSJSONSerialization JSONObjectWithData:d options:0 error:NULL];
      if ([root isKindOfClass:[NSDictionary class]] && [root[@"version"] isKindOfClass:[NSNumber class]] &&
          [root[@"trophies"] isKindOfClass:[NSDictionary class]]) trophies = root[@"trophies"];
    }
    if (!trophies && access(path.UTF8String, F_OK) == 0) trophy_bad_rename(path);
    pthread_mutex_lock(&trophy_mutex);
    trophy_entries = trophies ? [trophies mutableCopy] : [NSMutableDictionary dictionary];
    pthread_mutex_unlock(&trophy_mutex);
  }
}
static NSData *trophy_json_locked(void) {
  NSDictionary *root = @{@"version": @1, @"trophies": trophy_entries ?: @{}};
  return [NSJSONSerialization dataWithJSONObject:root options:(NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys) error:NULL];
}
static int trophy_write_bytes(NSString *path, NSData *d) {
  NSString *dir = [path stringByDeletingLastPathComponent];
  [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL];
  NSString *tmp = [dir stringByAppendingPathComponent:[NSString stringWithFormat:@".trophies.json.%d.%@.tmp", getpid(), NSUUID.UUID.UUIDString]];
  int fd = open(tmp.UTF8String, O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (fd < 0) return 0;
  const char *p = d.bytes;
  NSUInteger left = d.length;
  int ok = 1;
  while (left) {
    ssize_t n = write(fd, p, left);
    if (n < 0) { if (errno == EINTR) continue; ok = 0; break; }
    p += n; left -= (NSUInteger)n;
  }
  if (ok && fsync(fd) != 0) ok = 0;
  if (close(fd) != 0) ok = 0;
  if (!ok) { unlink(tmp.UTF8String); return 0; }
  if (rename(tmp.UTF8String, path.UTF8String) != 0) { unlink(tmp.UTF8String); return 0; }
  int dfd = open(dir.UTF8String, O_RDONLY);
  if (dfd >= 0) { fsync(dfd); close(dfd); }
  return 1;
}
static void trophy_save_if_dirty(void) {
  @autoreleasepool {
    pthread_mutex_lock(&trophy_mutex);
    int dirty = trophy_dirty;
    unsigned long long gen = trophy_generation;
    NSData *d = dirty ? trophy_json_locked() : nil;
    pthread_mutex_unlock(&trophy_mutex);
    if (!dirty) return;
    int ok = d && trophy_write_bytes(trophy_path(), d);
    pthread_mutex_lock(&trophy_mutex);
    if (ok && trophy_generation == gen) trophy_dirty = 0;
    pthread_mutex_unlock(&trophy_mutex);
    if (!ok && !trophy_flushing) dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC)), trophy_io, ^{ trophy_save_if_dirty(); });
  }
}
static void trophy_mark_dirty(void) {
  pthread_mutex_lock(&trophy_mutex);
  trophy_generation++;
  trophy_dirty = 1;
  pthread_mutex_unlock(&trophy_mutex);
  if (trophy_io) dispatch_async(trophy_io, ^{ trophy_save_if_dirty(); });
}
static NSDate *trophy_parse_date(id v) {
  if ([v isKindOfClass:[NSDate class]]) return v;
  if (![v isKindOfClass:[NSString class]]) return nil;
  NSISO8601DateFormatter *f = [NSISO8601DateFormatter new];
  NSDate *d = [f dateFromString:v];
  if (d) return d;
  NSDateFormatter *g = [NSDateFormatter new];
  g.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
  g.dateFormat = @"yyyy-MM-dd'T'HH:mm:ss'Z'";
  g.timeZone = [NSTimeZone timeZoneWithAbbreviation:@"UTC"];
  return [g dateFromString:v];
}
static NSDate *trophy_entry_date(id e) {
  return [e isKindOfClass:[NSDictionary class]] ? trophy_parse_date(((NSDictionary *)e)[@"at"]) : nil;
}
static NSString *trophy_entry_mac(id e) {
  if (![e isKindOfClass:[NSDictionary class]]) return nil;
  id m = ((NSDictionary *)e)[@"mac"];
  return [m isKindOfClass:[NSString class]] ? m : nil;
}
static NSDictionary *trophy_entries_snapshot(void) {
  pthread_mutex_lock(&trophy_mutex);
  NSDictionary *d = trophy_entries ? [trophy_entries copy] : @{};
  pthread_mutex_unlock(&trophy_mutex);
  return d;
}
static id trophy_entry_choose(id local, id remote) {
  NSDate *dl = trophy_entry_date(local), *dr = trophy_entry_date(remote);
  if (dl && dr) {
    NSComparisonResult c = [dl compare:dr];
    if (c == NSOrderedAscending) return local;
    if (c == NSOrderedDescending) return remote;
    NSString *ml = trophy_entry_mac(local), *mr = trophy_entry_mac(remote);
    if (ml && mr) return [ml compare:mr] == NSOrderedDescending ? remote : local;
    if (mr) return remote;
    return local;
  }
  if (dl) return local;
  if (dr) return remote;
  return local;
}
/* Union of both sides, older time first.  Unknown ids survive.  Called on the sync queue, never on the game's thread. */
NSData *r3_trophies_merge_remote(NSData *remote, int *new_from_remote, int *remote_valid, int *upload_needed) {
  if (new_from_remote) *new_from_remote = 0;
  if (remote_valid) *remote_valid = 0;
  if (upload_needed) *upload_needed = 0;
  if (!r3_app_mode) return nil;
  NSDictionary *re = nil;
  if (remote.length) {
    id root = [NSJSONSerialization JSONObjectWithData:remote options:0 error:NULL];
    if ([root isKindOfClass:[NSDictionary class]] && [root[@"trophies"] isKindOfClass:[NSDictionary class]]) re = root[@"trophies"];
  }
  int rv = re != nil;
  pthread_mutex_lock(&trophy_mutex);
  NSMutableDictionary *local = trophy_entries ? [trophy_entries mutableCopy] : [NSMutableDictionary dictionary];
  NSMutableDictionary *merged = [local mutableCopy];
  int fresh = 0;
  if (rv) for (NSString *key in re) {
    if (![key isKindOfClass:[NSString class]]) continue;
    id le = local[key], rr = re[key];
    if (!le) { merged[key] = rr; fresh++; }
    else merged[key] = trophy_entry_choose(le, rr);
  }
  int changed = ![merged isEqual:local];
  int upload = rv ? ![merged isEqual:re] : merged.count > 0;
  if (changed) {
    trophy_entries = merged;
    trophy_generation++;
    trophy_dirty = 1;
  }
  NSData *out = trophy_json_locked();
  pthread_mutex_unlock(&trophy_mutex);
  if (changed) {
    if (trophy_io) dispatch_sync(trophy_io, ^{ trophy_save_if_dirty(); });
    trophy_write_status();
    trophy_page_refresh_async();
  }
  if (new_from_remote) *new_from_remote = fresh;
  if (remote_valid) *remote_valid = rv;
  if (upload_needed) *upload_needed = upload;
  return out;
}
/* Test-only: the earned ids and the notification events, so the checks can see what the game did. */
static void trophy_write_status(void) {
  const char *p = getenv("R3_TROPHY_TEST_STATUS");
  if (!p || !*p) return;
  pthread_mutex_lock(&trophy_mutex);
  NSArray<NSString *> *ids = trophy_entries ? [[trophy_entries allKeys] sortedArrayUsingSelector:@selector(compare:)] : @[];
  pthread_mutex_unlock(&trophy_mutex);
  pthread_mutex_lock(&trophy_test_mutex);
  NSArray<NSString *> *events = trophy_test_events ? [trophy_test_events copy] : @[];
  pthread_mutex_unlock(&trophy_test_mutex);
  NSData *d = [NSJSONSerialization dataWithJSONObject:@{@"earned": ids, @"events": events} options:0 error:NULL];
  if (d) [d writeToFile:[NSString stringWithUTF8String:p] atomically:YES];
}
static void trophy_test_event(NSString *fmt, ...) {
  if (!getenv("R3_TROPHY_TEST_STATUS")) return;
  va_list ap; va_start(ap, fmt); NSString *s = [[NSString alloc] initWithFormat:fmt arguments:ap]; va_end(ap);
  pthread_mutex_lock(&trophy_test_mutex);
  if (!trophy_test_events) trophy_test_events = [NSMutableArray array];
  [trophy_test_events addObject:s];
  pthread_mutex_unlock(&trophy_test_mutex);
  trophy_write_status();
}
static void trophy_add(const TrophyDef *d, int announce) {
  if (!r3_app_mode || !d) return;
  pthread_mutex_lock(&trophy_mutex);
  if (!trophy_entries) trophy_entries = [NSMutableDictionary dictionary];
  NSString *key = [NSString stringWithUTF8String:d->id];
  int fresh = trophy_entries[key] == nil;
  if (fresh) trophy_entries[key] = @{@"at": trophy_iso_now(), @"mac": trophy_mac_name()};
  pthread_mutex_unlock(&trophy_mutex);
  if (fresh) {
    trophy_test_event(@"earned %s", d->id);
    trophy_mark_dirty();
    trophy_write_status();
    if (announce) trophy_queue_trophy(d);
    trophy_page_refresh_async();
    r3_sync_trophy_changed();
  }
}
void r3_trophies_start(void) {
  if (!r3_app_mode || trophy_started) return;
  trophy_started = 1;
  if (!trophy_io) trophy_io = dispatch_queue_create("r3.trophies.io", DISPATCH_QUEUE_SERIAL);
  if (!trophy_draw_queue) trophy_draw_queue = dispatch_queue_create("r3.trophies.draw", DISPATCH_QUEUE_SERIAL);
  if (!trophy_pending) trophy_pending = [NSMutableArray array];
  dispatch_sync(trophy_io, ^{ trophy_load_file(); });
  r3_trophies_settings_changed();
  dispatch_async(dispatch_get_main_queue(), ^{
    BOOL reduce = [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceMotion];
    atomic_store_explicit(&trophy_reduce_motion, reduce ? 1 : 0, memory_order_relaxed);
  });
  trophy_test_levels_hook();
  trophy_write_status();
  trophy_test_page_hook();
}
void r3_trophies_finish(void) {
  if (!r3_app_mode || !trophy_io) return;
  trophy_flushing = 1;
  dispatch_sync(trophy_io, ^{
    for (int i = 0; i < 3; i++) { trophy_save_if_dirty(); int left; pthread_mutex_lock(&trophy_mutex); left = trophy_dirty; pthread_mutex_unlock(&trophy_mutex); if (!left) break; }
  });
  trophy_flushing = 0;
}
static void trophy_story_end(void) {
  for (size_t i = 0; i < N_TROPHIES; i++) if (trophy_defs[i].kind == TROPHY_STORY_END) trophy_add(&trophy_defs[i], 1);
}
void r3_trophies_level(const char *path) {
  if (!r3_app_mode || !path) return;
  trophy_normal_since = 0;
  trophy_test_event(@"level %s", trophy_base(path));
  if (getenv("R3_LEVEL") && !trophy_test_conditions()) return;
  const char *base = trophy_base(path);
  /* After the last level comes the credits level. Leaving the last level for the menu opens menumap first, so the menu's credits do not count. */
  static int in_last;
  if (in_last && !strcasecmp(base, "staff.lvl")) trophy_story_end();
  in_last = !strcasecmp(base, "lept_15.lvl");
  int world = trophy_world_of_level(base);
  if (!world) return;
  for (size_t i = 0; i < N_TROPHIES; i++)
    if (trophy_defs[i].kind == TROPHY_WORLD && trophy_defs[i].world <= world) trophy_add(&trophy_defs[i], 1);
}
void r3_trophies_video(const char *name) {
  if (!r3_app_mode || !name) return;
  trophy_normal_since = 0;
  trophy_test_event(@"video %s level %s", trophy_base(name), r3_level_file);
  if (getenv("R3_LEVEL") && !trophy_test_conditions()) return;
  const char *base = trophy_base(name);
  if (strcasecmp(base, "outro.bik")) return;
  /* The story ends in lept_15; the menu's Album can play the same video at another level. */
  if (strcasecmp(trophy_base(r3_level_file), "lept_15.lvl")) return;
  trophy_story_end();
}
void r3_trophies_picture(void) {
  if (!r3_app_mode) return;
  trophy_tick();
  static int read_it, give_on; static u32 at; static char list[512];
  if (!read_it) {
    read_it = 1;
    if (trophy_hidden_env()) {
      const char *p = getenv("R3_TROPHY_GIVE");
      if (p && *p && sscanf(p, "%u %511s", &at, list) == 2) give_on = 1;
    }
  }
  if (!give_on || r3_clock_pictures() + 1 != at) return;
  char copy[512]; snprintf(copy, sizeof copy, "%s", list);
  char *save = 0;
  for (char *id = strtok_r(copy, ",", &save); id; id = strtok_r(0, ",", &save)) {
    const TrophyDef *d = trophy_find(id);
    if (d) trophy_add(d, 1);
  }
}
void r3_trophies_context(int context) {
  if (!r3_app_mode) return;
  static int last = -1;
  if (context != last) { last = context; trophy_test_event(@"context %d pic %u", context, r3_clock_pictures() + 1); }
  if (context == 0) { if (!trophy_normal_since) trophy_normal_since = trophy_now(); }
  else trophy_normal_since = 0;
}

/* ---------- the page ---------- */
static CGImageRef trophy_icon_cgimage(TrophyMetal metal, int locked, CGFloat points) {
  CGFloat s = points * 2.0;
  NSMutableData *pixels = [NSMutableData dataWithLength:(NSUInteger)(s * s * 4)];
  CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
  CGContextRef ctx = CGBitmapContextCreate(pixels.mutableBytes, (size_t)s, (size_t)s, 8, (size_t)s * 4, cs,
    kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
  CGColorSpaceRelease(cs);
  if (!ctx) return NULL;
  trophy_draw_icon(ctx, CGRectMake(0, 0, s, s), metal, locked);
  CGImageRef img = CGBitmapContextCreateImage(ctx);
  CGContextRelease(ctx);
  return img;
}
static NSImage *trophy_icon_image(TrophyMetal metal, int locked, CGFloat points) {
  CGImageRef ref = trophy_icon_cgimage(metal, locked, points);
  if (!ref) return nil;
  NSImage *img = [[NSImage alloc] initWithCGImage:ref size:NSMakeSize(points, points)];
  CGImageRelease(ref);
  return img;
}
static NSString *trophy_metal_name(TrophyMetal m) {
  if (m == TROPHY_GOLD) return trophy_localized(@"Gold", @"Or");
  if (m == TROPHY_SILVER) return trophy_localized(@"Silver", @"Argent");
  return trophy_localized(@"Bronze", @"Bronze");
}
static NSString *trophy_date_text(NSDate *d, NSDateFormatter *f) {
  if (!d) return trophy_localized(@"(unknown)", @"(inconnu)");
  return [f stringFromDate:d];
}
static int trophy_test_row_count(void) {
  int n = (int)N_TROPHIES;
  const char *e = getenv("R3_TROPHY_TEST_ROWS");
  if (e && atoi(e) > n) n = atoi(e);
  return n;
}
@interface R3TrophyPageController : NSObject <NSTableViewDataSource, NSTableViewDelegate, NSWindowDelegate>
@property(strong) NSWindow *window;
@property(strong) NSTableView *table;
@property(strong) NSTextField *totalLabel;
@property(strong) NSArray<NSTextField *> *metalLabels;
@property(strong) NSDateFormatter *dateFormat;
- (void)open;
- (void)refresh;
- (void)savePicture:(NSString *)path;
@end
static R3TrophyPageController *trophy_page;

@implementation R3TrophyPageController
- (void)buildOpen {
  BOOL fr = trophy_fr();
  self.dateFormat = [NSDateFormatter new];
  self.dateFormat.locale = [NSLocale currentLocale];
  self.dateFormat.dateStyle = NSDateFormatterMediumStyle;
  self.dateFormat.timeStyle = NSDateFormatterShortStyle;
  NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 700, 600)
    styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable) backing:NSBackingStoreBuffered defer:NO];
  w.title = fr ? @"Trophées" : @"Trophies";
  w.releasedWhenClosed = NO;
  w.delegate = self;
  const char *ap = getenv("R3_TROPHY_APPEARANCE");
  if (ap && !strcmp(ap, "dark")) w.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  else if (ap && !strcmp(ap, "light")) w.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
  NSView *content = [[NSView alloc] initWithFrame:NSZeroRect];
  content.translatesAutoresizingMaskIntoConstraints = NO;
  NSStackView *top = [NSStackView new];
  top.orientation = NSUserInterfaceLayoutOrientationHorizontal;
  top.alignment = NSLayoutAttributeCenterY;
  top.spacing = 18;
  NSMutableArray<NSTextField *> *metalLabels = [NSMutableArray array];
  TrophyMetal metals[3] = {TROPHY_BRONZE, TROPHY_SILVER, TROPHY_GOLD};
  for (int i = 0; i < 3; i++) {
    NSImageView *iv = [[NSImageView alloc] initWithFrame:NSMakeRect(0, 0, 22, 22)];
    iv.image = trophy_icon_image(metals[i], 0, 22);
    iv.imageScaling = NSImageScaleProportionallyUpOrDown;
    iv.translatesAutoresizingMaskIntoConstraints = NO;
    [iv.widthAnchor constraintEqualToConstant:22].active = YES;
    [iv.heightAnchor constraintEqualToConstant:22].active = YES;
    NSTextField *l = [NSTextField labelWithString:@""];
    l.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    [metalLabels addObject:l];
    NSStackView *item = [NSStackView stackViewWithViews:@[iv, l]];
    item.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    item.alignment = NSLayoutAttributeCenterY;
    item.spacing = 5;
    [top addArrangedSubview:item];
  }
  self.metalLabels = metalLabels;
  NSView *spacer = [NSView new];
  [spacer setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
  [spacer setContentCompressionResistancePriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
  [top addArrangedSubview:spacer];
  self.totalLabel = [NSTextField labelWithString:@""];
  self.totalLabel.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
  [top addArrangedSubview:self.totalLabel];
  top.translatesAutoresizingMaskIntoConstraints = NO;
  [content addSubview:top];
  NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
  scroll.hasVerticalScroller = YES;
  scroll.autohidesScrollers = YES;
  scroll.drawsBackground = NO;
  scroll.borderType = NSNoBorder;
  scroll.translatesAutoresizingMaskIntoConstraints = NO;
  [content addSubview:scroll];
  NSTableView *tv = [[NSTableView alloc] initWithFrame:NSZeroRect];
  NSTableColumn *col = [[NSTableColumn alloc] initWithIdentifier:@"trophy"];
  col.width = 656;
  [tv addTableColumn:col];
  tv.headerView = nil;
  tv.rowHeight = 92;
  tv.intercellSpacing = NSMakeSize(0, 4);
  tv.backgroundColor = [NSColor clearColor];
  tv.selectionHighlightStyle = NSTableViewSelectionHighlightStyleNone;
  tv.allowsEmptySelection = YES;
  tv.dataSource = self;
  tv.delegate = self;
  scroll.documentView = tv;
  self.table = tv;
  [NSLayoutConstraint activateConstraints:@[
    [top.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:20],
    [top.trailingAnchor constraintEqualToAnchor:content.trailingAnchor constant:-20],
    [top.topAnchor constraintEqualToAnchor:content.topAnchor constant:16],
    [scroll.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:20],
    [scroll.trailingAnchor constraintEqualToAnchor:content.trailingAnchor constant:-20],
    [scroll.topAnchor constraintEqualToAnchor:top.bottomAnchor constant:12],
    [scroll.bottomAnchor constraintEqualToAnchor:content.bottomAnchor constant:-16]
  ]];
  w.contentView = content;
  self.window = w;
}
- (void)open {
  if (!self.window) [self buildOpen];
  [self refresh];
  [self.window center];
  [self.window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
}
- (void)refresh {
  if (!self.window) return;
  NSDictionary *entries = trophy_entries_snapshot();
  int counts[3] = {0, 0, 0}, total = 0;
  for (size_t i = 0; i < N_TROPHIES; i++) {
    if (entries[[NSString stringWithUTF8String:trophy_defs[i].id]] != nil) {
      counts[(int)trophy_defs[i].metal]++; total++;
    }
  }
  for (int i = 0; i < 3; i++) {
    TrophyMetal m = (TrophyMetal)i;
    self.metalLabels[i].stringValue = [NSString stringWithFormat:@"%@ %d", trophy_metal_name(m), counts[i]];
  }
  self.totalLabel.stringValue = [NSString stringWithFormat:trophy_localized(@"%d of %zu", @"%d sur %zu"), total, N_TROPHIES];
  trophy_test_event(@"page %d rows %d", total, trophy_test_row_count());
  [self.table reloadData];
}
- (NSInteger)numberOfRowsInTableView:(NSTableView *)tv { (void)tv; return (NSInteger)trophy_test_row_count(); }
- (NSView *)tableView:(NSTableView *)tv viewForTableColumn:(NSTableColumn *)col row:(NSInteger)row {
  (void)tv; (void)col;
  BOOL fr = trophy_fr();
  const TrophyDef *d = row < (NSInteger)N_TROPHIES ? &trophy_defs[row] : NULL;
  NSDictionary *entries = trophy_entries_snapshot();
  id entry = d ? entries[[NSString stringWithUTF8String:d->id]] : nil;
  int earned = entry != nil;
  NSString *title, *text;
  if (!d) {
    title = [NSString stringWithFormat:fr ? @"Trophée de test %ld" : @"Test trophy %ld", (long)row + 1];
    text = fr ? @"Une ligne pour essayer les trente lignes." : @"A row to try the thirty-row layout.";
  } else if (!earned && d->hidden) {
    title = @"?";
    text = fr ? @"Trophée caché" : @"Hidden trophy";
  } else {
    title = [NSString stringWithUTF8String:fr ? d->title_fr : d->title_en];
    text = [NSString stringWithUTF8String:fr ? d->text_fr : d->text_en];
  }
  NSString *state = earned ? (fr ? @"Obtenu" : @"Earned") : (fr ? @"Pas encore obtenu" : @"Not earned");
  NSString *when = earned ? trophy_date_text(trophy_entry_date(entry), self.dateFormat) : (fr ? @"Pas encore obtenu" : @"Not earned");
  NSView *cell = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 656, 92)];
  cell.accessibilityElement = YES;
  cell.accessibilityRole = NSAccessibilityGroupRole;
  cell.accessibilityLabel = [NSString stringWithFormat:@"%@, %@, %@", title, text, state];
  NSImageView *icon = [[NSImageView alloc] initWithFrame:NSMakeRect(0, 14, 64, 64)];
  icon.image = trophy_icon_image(d ? d->metal : TROPHY_BRONZE, !earned, 64);
  icon.imageScaling = NSImageScaleProportionallyUpOrDown;
  icon.accessibilityElement = NO;
  [cell addSubview:icon];
  NSTextField *tl = [NSTextField labelWithString:title];
  tl.frame = NSMakeRect(76, 56, 560, 22);
  tl.font = [NSFont systemFontOfSize:14 weight:NSFontWeightSemibold];
  tl.textColor = earned ? [NSColor labelColor] : [NSColor tertiaryLabelColor];
  tl.lineBreakMode = NSLineBreakByTruncatingTail;
  [cell addSubview:tl];
  NSTextField *xl = [NSTextField labelWithString:text];
  xl.frame = NSMakeRect(76, 30, 560, 24);
  xl.font = [NSFont systemFontOfSize:12];
  xl.textColor = earned ? [NSColor secondaryLabelColor] : [NSColor tertiaryLabelColor];
  xl.lineBreakMode = NSLineBreakByTruncatingTail;
  [cell addSubview:xl];
  NSTextField *dl = [NSTextField labelWithString:when];
  dl.frame = NSMakeRect(76, 8, 560, 16);
  dl.font = [NSFont systemFontOfSize:11];
  dl.textColor = [NSColor tertiaryLabelColor];
  dl.lineBreakMode = NSLineBreakByTruncatingTail;
  [cell addSubview:dl];
  return cell;
}
- (void)savePicture:(NSString *)path {
  if (!self.window) return;
  NSView *v = self.window.contentView.superview;
  [v layoutSubtreeIfNeeded];
  NSBitmapImageRep *b = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
  [v cacheDisplayInRect:v.bounds toBitmapImageRep:b];
  [[b representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:path atomically:YES];
}
@end
void r3_trophies_open_page(void) {
  if (!r3_app_mode) return;
  if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ r3_trophies_open_page(); }); return; }
  if (!trophy_page) trophy_page = [R3TrophyPageController new];
  [trophy_page open];
}
static void trophy_page_refresh_async(void) {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (trophy_page) [trophy_page refresh];
  });
}
/* Test-only: feed level names through the same condition function, without the game's start-up. */
static void trophy_test_levels_hook(void) {
  const char *list = getenv("R3_TROPHY_TEST_LEVELS");
  if (!list || !*list || !trophy_hidden_env() || !getenv("R3_TROPHY_TEST")) return;
  char copy[4096]; snprintf(copy, sizeof copy, "%s", list);
  char *save = 0;
  for (char *name = strtok_r(copy, ",", &save); name; name = strtok_r(0, ",", &save)) {
    char path[512]; size_t n = strlen(name);
    if (n >= 4 && !strcasecmp(name + n - 4, ".bik")) { r3_trophies_video(name); continue; }
    if (n >= 4 && !strcasecmp(name + n - 4, ".lvl")) snprintf(path, sizeof path, "%s", name);
    else snprintf(path, sizeof path, "%s.lvl", name);
    snprintf(r3_level_file, sizeof r3_level_file, "%s", path);
    r3_trophies_level(path);
  }
  r3_level_file[0] = 0;
  trophy_write_status();
}
static void trophy_test_page_hook(void) {
  const char *page = getenv("R3_TROPHY_PAGE"), *shot = getenv("R3_TROPHY_PAGE_SHOT");
  if (!page && !shot) return;
  dispatch_async(dispatch_get_main_queue(), ^{
    r3_trophies_open_page();
    const char *add = getenv("R3_TROPHY_PAGE_ADD");
    if (add && *add) {
      double secs = 0; char ids[512] = "";
      if (sscanf(add, "%lf %511s", &secs, ids) == 2) {
        NSString *idlist = [NSString stringWithUTF8String:ids];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(secs * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
          char copy[512]; snprintf(copy, sizeof copy, "%s", idlist.UTF8String);
          char *save = 0;
          for (char *id = strtok_r(copy, ",", &save); id; id = strtok_r(0, ",", &save)) {
            const TrophyDef *d = trophy_find(id);
            if (d) trophy_add(d, 0);
          }
        });
      }
    }
    if (shot && *shot) {
      const char *dly = getenv("R3_TROPHY_PAGE_DELAY");
      double secs = dly ? atof(dly) : 0.7; if (secs < 0) secs = 0;
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(secs * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        if (trophy_page) [trophy_page savePicture:[NSString stringWithUTF8String:shot]];
        exit(0);
      });
    }
  });
}
