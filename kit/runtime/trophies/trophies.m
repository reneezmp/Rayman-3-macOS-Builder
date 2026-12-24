/* Trophies: the earned ones, their file, the message and the page.  The list is the game's.  App mode only. */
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
#include "game.h"
#include "gfx.h"
#include "mac.h"
#include "trophies.h"

void (*pk_trophies_chime)(void);
static const PkTrophy *trophy_defs;
static size_t trophy_count;

static pthread_mutex_t trophy_mutex = PTHREAD_MUTEX_INITIALIZER;
static NSMutableDictionary<NSString *, id> *trophy_entries;
static int trophy_started;
static dispatch_queue_t trophy_io;
static unsigned long long trophy_generation;
static int trophy_dirty;
static int trophy_flushing;

/* 0 English, 1 French, 2 Portuguese: the choice of pk_say. */
static int trophy_lang(void) { return [pk_say("0", "1", "2") intValue]; }
static const char *trophy_word(const char *const w[3]) { int l = trophy_lang(); return l > 0 && l < 3 && w[l] ? w[l] : w[0]; }
static int trophy_hidden_env(void) {
  const char *h = getenv("PK_HIDDEN");
  return h && strcmp(h, "0");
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

@interface PkTrophyNote : NSObject
@property(strong) NSString *header, *title;
@property(assign) PkMetal metal;
@property(assign) int summary;
@property(strong) id<MTLTexture> texture;
@property(assign) int textureState;      /* 0 none, 1 being made, 2 ready, 3 failed */
@property(assign) int texW, texH;
@property(assign) double elapsed, lastTick;
@property(assign) int started;
@end
@implementation PkTrophyNote
@end

static NSMutableArray<PkTrophyNote *> *trophy_pending;
static PkTrophyNote *trophy_active;
static dispatch_queue_t trophy_draw_queue;
static _Atomic int trophy_notify_enabled = 1;
static _Atomic int trophy_reduce_motion;
static _Atomic double trophy_normal_since;    /* since when a message would not disturb; 0 = it would */
/* The waiting and the shown message: earned on any thread, moved on by the game's, drawn by the renderer's. */
static pthread_mutex_t trophy_queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static id<MTLTexture> trophy_lent;             /* keeps the texture that the renderer was given alive */
static void trophy_page_refresh_async(void);
static void trophy_test_page_hook(void);
static void trophy_write_status(void);
static pthread_mutex_t trophy_test_mutex = PTHREAD_MUTEX_INITIALIZER;
static NSMutableArray<NSString *> *trophy_test_events;
static void trophy_test_event(NSString *fmt, ...) NS_FORMAT_FUNCTION(1, 2);

static double trophy_now(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000000.0; }
static PkMetal trophy_metal_max(PkMetal a, PkMetal b) { return a > b ? a : b; }
static void trophy_note_set_summary(PkTrophyNote *n) {
  n.title = [NSString stringWithFormat:pk_say("%d trophies earned", "%d trophées obtenus", "%d troféus conquistados"), n.summary];
}
static PkTrophyNote *trophy_note_new(const PkTrophy *d) {
  PkTrophyNote *n = [PkTrophyNote new];
  n.header = pk_say("Trophy earned", "Trophée obtenu", "Troféu conquistado");
  n.title = [NSString stringWithUTF8String:trophy_word(d->title)];
  n.metal = d->metal;
  return n;
}
static void trophy_queue_trophy(const PkTrophy *d) {
  if (!pk_app_mode || !d || !atomic_load_explicit(&trophy_notify_enabled, memory_order_relaxed)) return;
  if (!trophy_pending) trophy_pending = [NSMutableArray array];
  if (trophy_pending.count && trophy_pending[0].summary) {
    PkTrophyNote *s = trophy_pending[0];
    s.summary++;
    s.metal = trophy_metal_max(s.metal, d->metal);
    trophy_note_set_summary(s);
    return;
  }
  [trophy_pending addObject:trophy_note_new(d)];
  if (trophy_pending.count > 2) {
    int count = 0; PkMetal metal = PK_BRONZE;
    for (PkTrophyNote *n in trophy_pending) { count += n.summary ? n.summary : 1; metal = trophy_metal_max(metal, n.metal); }
    PkTrophyNote *s = [PkTrophyNote new];
    s.header = pk_say("Well played!", "Bien joué !", "Mandou bem!");
    s.metal = metal; s.summary = count;
    trophy_note_set_summary(s);
    [trophy_pending removeAllObjects];
    [trophy_pending addObject:s];
  }
}

/* The trophy drawing is ours: a cup, a stem and a base, in the metal's colour. */
static CGColorRef trophy_metal_color(PkMetal metal, int locked, CGFloat *shade) {
  CGFloat r, g, b;
  if (locked) { r = 0.43; g = 0.45; b = 0.48; }
  else if (metal == PK_GOLD) { r = 0.98; g = 0.78; b = 0.14; }
  else if (metal == PK_SILVER) { r = 0.76; g = 0.79; b = 0.84; }
  else { r = 0.78; g = 0.47; b = 0.19; }
  if (shade) *shade = locked ? 0.30 : 0.62;
  return CGColorCreateGenericRGB(r, g, b, 1.0);
}
static void trophy_draw_icon(CGContextRef ctx, CGRect r, PkMetal metal, int locked) {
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
static void trophy_fail_note(PkTrophyNote *n) {
  @synchronized(n) { n.textureState = 3; }
}
/* Core Text and Core Graphics, on a queue of our own, never on the game's thread. */
static void trophy_build_texture(PkTrophyNote *n, void *devp) {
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
static void trophy_start_texture(PkTrophyNote *n) {
  if (!trophy_draw_queue) return;
  @synchronized(n) {
    if (n.textureState != 0) return;
    n.textureState = 1;
  }
  void *devp = pk_metal_device();
  if (!devp) { trophy_fail_note(n); return; }
  dispatch_async(trophy_draw_queue, ^{ trophy_build_texture(n, devp); });
}
static void trophy_tick_locked(void) {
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
  PkTrophyNote *n = trophy_active;
  int state; @synchronized(n) { state = n.textureState; }
  if (state == 3) { trophy_active = nil; return; }
  if (state != 2) return;
  double since = trophy_normal_since;
  int safe = since > 0 && now - since >= 2.0;
  if (!n.started) {
    if (!safe) { n.lastTick = now; return; }
    n.started = 1; n.elapsed = 0; n.lastTick = now;
    trophy_test_event(@"show %@", n.title);
    if (pk_trophies_chime) pk_trophies_chime();
    return;
  }
  if (!safe) { n.lastTick = now; return; }
  double dt = now - n.lastTick; if (dt < 0) dt = 0; if (dt > 0.25) dt = 0.25;
  n.elapsed += dt; n.lastTick = now;
  if (n.elapsed >= 5.6) { trophy_test_event(@"end %@", n.title); trophy_active = nil; }
}
static void trophy_tick(void) {
  pthread_mutex_lock(&trophy_queue_mutex);
  trophy_tick_locked();
  pthread_mutex_unlock(&trophy_queue_mutex);
}
static int trophy_overlay_locked(unsigned int w, unsigned int h, PkOverlay *out) {
  if (!out || !w || !h || !pk_app_mode) return 0;
  if (!atomic_load_explicit(&trophy_notify_enabled, memory_order_relaxed)) return 0;
  PkTrophyNote *n = trophy_active;
  if (!n || !n.started) return 0;
  int state; id<MTLTexture> tex; int tw = 0, th = 0;
  @synchronized(n) { state = n.textureState; tex = n.texture; tw = n.texW; th = n.texH; }
  if (state != 2 || !tex || !tw || !th) return 0;
  double now = trophy_now();
  double since = trophy_normal_since;
  if (!since || now - since < 2.0) return 0;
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
  trophy_lent = tex;
  out->texture = (__bridge void *)tex;
  out->x0 = x / (float)w * 2.0f - 1.0f;
  out->x1 = (x + panelW) / (float)w * 2.0f - 1.0f;
  out->y0 = 1.0f - (top + panelH) / (float)h * 2.0f;
  out->y1 = 1.0f - top / (float)h * 2.0f;
  out->alpha = alpha;
  out->capture = (getenv("PK_TROPHY_SHOT") && t >= 2.8 && t < 5.3) ? 1 : 0;
  return 1;
}
static int trophy_overlay(unsigned int w, unsigned int h, PkOverlay *out) {
  pthread_mutex_lock(&trophy_queue_mutex);
  int r = trophy_overlay_locked(w, h, out);
  pthread_mutex_unlock(&trophy_queue_mutex);
  return r;
}
void pk_trophies_show(int on) { atomic_store_explicit(&trophy_notify_enabled, on != 0, memory_order_relaxed); }
void pk_trophies_quiet(int on) {
  if (on) trophy_normal_since = 0;
  else if (!trophy_normal_since) trophy_normal_since = trophy_now();
}
static const PkTrophy *trophy_find(const char *id) {
  for (size_t i = 0; i < trophy_count; i++) if (!strcmp(trophy_defs[i].id, id)) return &trophy_defs[i];
  return 0;
}
static NSString *trophy_path(void) {
  return [[NSString stringWithUTF8String:pk_owner_dir] stringByAppendingPathComponent:@"trophies.json"];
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
static NSData *trophy_merge_remote(NSData *remote, int *new_from_remote, int *remote_valid, int *upload_needed) {
  if (new_from_remote) *new_from_remote = 0;
  if (remote_valid) *remote_valid = 0;
  if (upload_needed) *upload_needed = 0;
  if (!pk_app_mode) return nil;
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
  const char *p = getenv("PK_TROPHY_TEST_STATUS");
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
  if (!getenv("PK_TROPHY_TEST_STATUS")) return;
  va_list ap; va_start(ap, fmt); NSString *s = [[NSString alloc] initWithFormat:fmt arguments:ap]; va_end(ap);
  pthread_mutex_lock(&trophy_test_mutex);
  if (!trophy_test_events) trophy_test_events = [NSMutableArray array];
  [trophy_test_events addObject:s];
  pthread_mutex_unlock(&trophy_test_mutex);
  trophy_write_status();
}
void pk_trophies_note(const char *fmt, ...) {
  if (!pk_app_mode || !getenv("PK_TROPHY_TEST_STATUS")) return;
  char line[1024];
  va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
  @autoreleasepool { trophy_test_event(@"%@", [NSString stringWithUTF8String:line] ?: @"?"); }
}
static void trophy_add(const PkTrophy *d, int announce) {
  if (!pk_app_mode || !d) return;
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
    if (announce) { pthread_mutex_lock(&trophy_queue_mutex); trophy_queue_trophy(d); pthread_mutex_unlock(&trophy_queue_mutex); }
    trophy_page_refresh_async();
    pk_sync_extra_changed();
  }
}
void pk_trophies_earn(const char *id) {
  if (!pk_app_mode || !trophy_started || !id) return;
  @autoreleasepool { trophy_add(trophy_find(id), 1); }
}
int pk_trophies_has(const char *id) {
  if (!id) return 0;
  @autoreleasepool { return trophy_entries_snapshot()[[NSString stringWithUTF8String:id]] != nil; }
}
static void trophy_finish(void) {
  if (!pk_app_mode || !trophy_io) return;
  trophy_flushing = 1;
  dispatch_sync(trophy_io, ^{
    for (int i = 0; i < 3; i++) { trophy_save_if_dirty(); int left; pthread_mutex_lock(&trophy_mutex); left = trophy_dirty; pthread_mutex_unlock(&trophy_mutex); if (!left) break; }
  });
  trophy_flushing = 0;
}
static void trophy_picture(void) {
  if (!pk_app_mode) return;
  @autoreleasepool { trophy_tick(); }
  static int read_it, give_on; static unsigned at; static char list[512];
  if (!read_it) {
    read_it = 1;
    if (trophy_hidden_env()) {
      const char *p = getenv("PK_TROPHY_GIVE");
      if (p && *p && sscanf(p, "%u %511s", &at, list) == 2) give_on = 1;
    }
  }
  if (!give_on || pk_clock_pictures() + 1 != at) return;
  char copy[512]; snprintf(copy, sizeof copy, "%s", list);
  char *save = 0;
  for (char *id = strtok_r(copy, ",", &save); id; id = strtok_r(0, ",", &save)) {
    const PkTrophy *d = trophy_find(id);
    if (d) @autoreleasepool { trophy_add(d, 1); }
  }
}
void pk_trophies_start(const PkTrophy *list, int n) {
  if (!pk_app_mode || trophy_started) return;
  trophy_defs = list; trophy_count = n > 0 ? (size_t)n : 0;
  trophy_started = 1;
  if (!trophy_io) trophy_io = dispatch_queue_create("pk.trophies.io", DISPATCH_QUEUE_SERIAL);
  if (!trophy_draw_queue) trophy_draw_queue = dispatch_queue_create("pk.trophies.draw", DISPATCH_QUEUE_SERIAL);
  if (!trophy_pending) trophy_pending = [NSMutableArray array];
  dispatch_sync(trophy_io, ^{ trophy_load_file(); });
  pk_trophies_quiet(0);
  dispatch_async(dispatch_get_main_queue(), ^{
    BOOL reduce = [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceMotion];
    atomic_store_explicit(&trophy_reduce_motion, reduce ? 1 : 0, memory_order_relaxed);
  });
  pk_overlay = trophy_overlay;
  pk_at_picture(trophy_picture);
  pk_at_end(trophy_finish);
  pk_sync_extra("trophies.json", trophy_merge_remote);
  trophy_write_status();
  trophy_test_page_hook();
}

/* ---------- the page ---------- */
static CGImageRef trophy_icon_cgimage(PkMetal metal, int locked, CGFloat points) {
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
static NSImage *trophy_icon_image(PkMetal metal, int locked, CGFloat points) {
  CGImageRef ref = trophy_icon_cgimage(metal, locked, points);
  if (!ref) return nil;
  NSImage *img = [[NSImage alloc] initWithCGImage:ref size:NSMakeSize(points, points)];
  CGImageRelease(ref);
  return img;
}
static NSString *trophy_metal_name(PkMetal m) {
  if (m == PK_GOLD) return pk_say("Gold", "Or", "Ouro");
  if (m == PK_SILVER) return pk_say("Silver", "Argent", "Prata");
  return pk_say("Bronze", "Bronze", "Bronze");
}
static NSString *trophy_date_text(NSDate *d, NSDateFormatter *f) {
  if (!d) return pk_say("(unknown)", "(inconnu)", "(desconhecido)");
  return [f stringFromDate:d];
}
static int trophy_test_row_count(void) {
  int n = (int)trophy_count;
  const char *e = getenv("PK_TROPHY_TEST_ROWS");
  if (e && atoi(e) > n) n = atoi(e);
  return n;
}
@interface PkTrophyPageController : NSObject <NSTableViewDataSource, NSTableViewDelegate, NSWindowDelegate>
@property(strong) NSWindow *window;
@property(strong) NSTableView *table;
@property(strong) NSTextField *totalLabel;
@property(strong) NSArray<NSTextField *> *metalLabels;
@property(strong) NSDateFormatter *dateFormat;
- (void)open;
- (void)refresh;
- (void)savePicture:(NSString *)path;
@end
static PkTrophyPageController *trophy_page;

@implementation PkTrophyPageController
- (void)buildOpen {
  self.dateFormat = [NSDateFormatter new];
  self.dateFormat.locale = [NSLocale currentLocale];
  self.dateFormat.dateStyle = NSDateFormatterMediumStyle;
  self.dateFormat.timeStyle = NSDateFormatterShortStyle;
  NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 700, 600)
    styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable) backing:NSBackingStoreBuffered defer:NO];
  w.title = pk_say("Trophies", "Trophées", "Troféus");
  w.releasedWhenClosed = NO;
  w.delegate = self;
  const char *ap = getenv("PK_TROPHY_APPEARANCE");
  if (ap && !strcmp(ap, "dark")) w.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  else if (ap && !strcmp(ap, "light")) w.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
  NSView *content = [[NSView alloc] initWithFrame:NSZeroRect];
  content.translatesAutoresizingMaskIntoConstraints = NO;
  NSStackView *top = [NSStackView new];
  top.orientation = NSUserInterfaceLayoutOrientationHorizontal;
  top.alignment = NSLayoutAttributeCenterY;
  top.spacing = 18;
  NSMutableArray<NSTextField *> *metalLabels = [NSMutableArray array];
  PkMetal metals[3] = {PK_BRONZE, PK_SILVER, PK_GOLD};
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
  for (size_t i = 0; i < trophy_count; i++) {
    if (entries[[NSString stringWithUTF8String:trophy_defs[i].id]] != nil) {
      counts[(int)trophy_defs[i].metal]++; total++;
    }
  }
  for (int i = 0; i < 3; i++) {
    PkMetal m = (PkMetal)i;
    self.metalLabels[i].stringValue = [NSString stringWithFormat:@"%@ %d", trophy_metal_name(m), counts[i]];
  }
  self.totalLabel.stringValue = [NSString stringWithFormat:pk_say("%d of %zu", "%d sur %zu", "%d de %zu"), total, trophy_count];
  trophy_test_event(@"page %d rows %d", total, trophy_test_row_count());
  [self.table reloadData];
}
- (NSInteger)numberOfRowsInTableView:(NSTableView *)tv { (void)tv; return (NSInteger)trophy_test_row_count(); }
- (NSView *)tableView:(NSTableView *)tv viewForTableColumn:(NSTableColumn *)col row:(NSInteger)row {
  (void)tv; (void)col;
  const PkTrophy *d = row < (NSInteger)trophy_count ? &trophy_defs[row] : NULL;
  NSDictionary *entries = trophy_entries_snapshot();
  id entry = d ? entries[[NSString stringWithUTF8String:d->id]] : nil;
  int earned = entry != nil;
  NSString *title, *text;
  if (!d) {
    title = [NSString stringWithFormat:pk_say("Test trophy %ld", "Trophée de test %ld", "Troféu de teste %ld"), (long)row + 1];
    text = pk_say("A row to try the thirty-row layout.", "Une ligne pour essayer les trente lignes.", "Uma linha para testar a lista com trinta linhas.");
  } else if (!earned && d->hidden) {
    title = @"?";
    text = pk_say("Hidden trophy", "Trophée caché", "Troféu oculto");
  } else {
    title = [NSString stringWithUTF8String:trophy_word(d->title)];
    text = [NSString stringWithUTF8String:trophy_word(d->text)];
  }
  NSString *missing = pk_say("Not earned", "Pas encore obtenu", "Ainda não conquistado");
  NSString *state = earned ? pk_say("Earned", "Obtenu", "Conquistado") : missing;
  NSString *when = earned ? trophy_date_text(trophy_entry_date(entry), self.dateFormat) : missing;
  NSView *cell = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 656, 92)];
  cell.accessibilityElement = YES;
  cell.accessibilityRole = NSAccessibilityGroupRole;
  cell.accessibilityLabel = [NSString stringWithFormat:@"%@, %@, %@", title, text, state];
  NSImageView *icon = [[NSImageView alloc] initWithFrame:NSMakeRect(0, 14, 64, 64)];
  icon.image = trophy_icon_image(d ? d->metal : PK_BRONZE, !earned, 64);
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
void pk_trophies_open(void) {
  if (!pk_app_mode) return;
  if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ pk_trophies_open(); }); return; }
  if (!trophy_page) trophy_page = [PkTrophyPageController new];
  [trophy_page open];
}
static void trophy_page_refresh_async(void) {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (trophy_page) [trophy_page refresh];
  });
}
static void trophy_test_page_hook(void) {
  const char *page = getenv("PK_TROPHY_PAGE"), *shot = getenv("PK_TROPHY_PAGE_SHOT");
  if (!page && !shot) return;
  dispatch_async(dispatch_get_main_queue(), ^{
    pk_trophies_open();
    const char *add = getenv("PK_TROPHY_PAGE_ADD");
    if (add && *add) {
      double secs = 0; char ids[512] = "";
      if (sscanf(add, "%lf %511s", &secs, ids) == 2) {
        NSString *idlist = [NSString stringWithUTF8String:ids];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(secs * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
          char copy[512]; snprintf(copy, sizeof copy, "%s", idlist.UTF8String);
          char *save = 0;
          for (char *id = strtok_r(copy, ",", &save); id; id = strtok_r(0, ",", &save)) {
            const PkTrophy *d = trophy_find(id);
            if (d) trophy_add(d, 0);
          }
        });
      }
    }
    if (shot && *shot) {
      const char *dly = getenv("PK_TROPHY_PAGE_DELAY");
      double secs = dly ? atof(dly) : 0.7; if (secs < 0) secs = 0;
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(secs * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        if (trophy_page) [trophy_page savePicture:[NSString stringWithUTF8String:shot]];
        exit(0);
      });
    }
  });
}
