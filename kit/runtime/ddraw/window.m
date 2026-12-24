/* The game's window on the Mac: shows the pictures with Metal, and passes on the mouse, the keys and the pointer. */
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <pthread.h>
#include <unistd.h>
#include "gfx.h"
#include "mac.h"
#include "audio.h"
#include "game.h"

static NSWindow *win; static NSView *view; static CAMetalLayer *layer;
static id<MTLDevice> dev; static id<MTLCommandQueue> cmds; static id<MTLRenderPipelineState> pipe_;
static id<MTLTexture> tex[3]; static int tex_at = -1;

/* The newest picture, written by the game's thread and shown by the first thread. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static u32 *newest; static int new_w, new_h, fresh, asked;
static int new_x, new_y;                         /* the newest picture's corner on the game's own picture, when only its middle is shown */
static int pic_w = 640, pic_h = 480, pic_x, pic_y; /* first thread: the picture on the window */
static u32 cursor_wanted, cursor_shown = 0xffffffffu; static double cursor_scale;
static int closing, awake, fronts;            /* fronts: how often the window came in front or went behind */


static const char *shader =
  "#include <metal_stdlib>\nusing namespace metal;\n"
  "struct V { float4 p [[position]]; float2 uv; };\n"
  /* d: a rectangle of the view, s: of the picture; both as parts, 0 to 1, from the top left */
  "vertex V vs(uint i [[vertex_id]], constant float4 &d [[buffer(0)]], constant float4 &s [[buffer(1)]]) { V o; float2 c = float2(i & 1, i >> 1); o.p = float4(((d.xy + c * d.zw) * 2 - 1) * float2(1, -1), 0, 1); o.uv = s.xy + c * s.zw; return o; }\n"
  /* Large pixels with soft edges as thin as one pixel of the screen */
  "fragment float4 fs(V v [[stage_in]], texture2d<float> t [[texture(0)]], constant float &scale [[buffer(0)]]) {\n"
  "  constexpr sampler s(filter::linear); float2 n = float2(t.get_width(), t.get_height()), p = v.uv * n, e = floor(p + 0.5);\n"
  "  if (scale > 1) p = e + clamp((p - e) * scale, -0.5, 0.5);\n"
  "  return t.sample(s, p / n); }\n";

/* The picture's place in the view, in points. Almost the same shape: fill the view, nobody sees a hundredth */
static NSRect place(void) {
  NSSize v = view.bounds.size; double x = v.width / pic_w, y = v.height / pic_h, s = MIN(x, y);
  if (pk_game.shape && fabs(x / y - 1) < 0.02) return view.bounds;
  return NSMakeRect((v.width - pic_w * s) / 2, (v.height - pic_h * s) / 2, pic_w * s, pic_h * s);
}

static void set_cursor(void) {
  double s = place().size.width / pic_w; if (s <= 0) return;
  if (cursor_wanted == cursor_shown && fabs(s - cursor_scale) < 0.01) return;
  cursor_shown = cursor_wanted; cursor_scale = s;
  [win invalidateCursorRectsForView:view];
}
static NSCursor *make_cursor(void) {
  static NSMutableDictionary<NSNumber *, NSCursor *> *made; static double made_scale;
  if (!made || made_scale != cursor_scale) { made = [NSMutableDictionary new]; made_scale = cursor_scale; }
  NSCursor *c = made[@(cursor_wanted)]; if (c) return c;
  static u32 px[128 * 128]; int w = 0, h = 0, hx = 0, hy = 0;
  if (!cursor_wanted) { w = h = 16; memset(px, 0, sizeof px); }
  else if (!pk_cursor_picture(cursor_wanted, px, 128 * 128, &w, &h, &hx, &hy)) c = NSCursor.arrowCursor;
  if (!c) {
    NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:0 pixelsWide:w pixelsHigh:h bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:4 * w bitsPerPixel:32];
    u8 *d = r.bitmapData;
    for (int i = 0; i < w * h; i++) { d[4 * i] = (u8)(px[i] >> 16); d[4 * i + 1] = (u8)(px[i] >> 8); d[4 * i + 2] = (u8)px[i]; d[4 * i + 3] = (u8)(px[i] >> 24); }
    double s = MIN(MAX(cursor_scale, 1), 3);
    NSImage *im = [NSImage imageWithSize:NSMakeSize(w * s, h * s) flipped:NO drawingHandler:^BOOL(NSRect to) {
      NSGraphicsContext.currentContext.imageInterpolation = NSImageInterpolationHigh; [r drawInRect:to]; return YES; }];
    c = [[NSCursor alloc] initWithImage:im hotSpot:NSMakePoint((hx + 0.5) * s, (hy + 0.5) * s)];
  }
  made[@(cursor_wanted)] = c; return c;
}

/* ---- the zoomed view ----
   It lies behind the picture, which is transparent where it shows nothing but the view. A game changes the size of its view in steps; the window glides from one to
   the next, around the point under the pointer. All on the first thread. */
typedef struct { int on, w, h, x, y, place_w, place_h, can; double seen_x, seen_y, seen_w, seen_h, dx, dy; } Seen;
static Seen new_view, v; static u32 *view_px; static int view_fresh, view_room;       /* new_view and view_px: with the newest picture, under `lock`; v: on the window */
static id<MTLTexture> view_tex[3]; static int view_at;
static double g_k, g_x, g_y;                    /* points for one of the view's pixels, across; the view's pixel at the top left corner of its place */
static double g_want, g_ax, g_ay, g_until, g_last; static int gliding, pinch; static NSTimer *g_timer;
static double seconds(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }
static double g_wide(void) { return view.bounds.size.width / pic_w; }              /* points for one of the picture's pixels */
static double g_tall(void) { return view.bounds.size.height / pic_h; }
static double g_fit(void) { return v.place_w * g_wide() / v.seen_w; }
static double g_flat(void) { return g_tall() / g_wide(); }                         /* the picture's shape is not quite the window's */
static void g_keep(void) {                      /* never beyond the edges */
  double mx = v.seen_w - v.place_w * g_wide() / g_k, my = v.seen_h - v.place_h * g_wide() / g_k;
  g_x = v.seen_x + MAX(0, MIN(g_x - v.seen_x, mx)); g_y = v.seen_y + MAX(0, MIN(g_y - v.seen_y, my));
}
static void g_to(double k) {                    /* a new scale, and the anchor (points from the place's corner) stays where it is */
  double f = g_flat(), x = g_x + g_ax / g_k, y = g_y + g_ay / (g_k * f);
  g_k = MAX(k, g_fit()); g_x = x - g_ax / g_k; g_y = y - g_ay / (g_k * f); g_keep();
}
static double spot_at[2] = {0.5, 0.5}, spot_on[2] = {0.5, 0.5};       /* for the game, under `lock` */
static void g_tell(void) {
  pthread_mutex_lock(&lock);
  spot_at[0] = (g_x - v.seen_x + g_ax / g_k) / v.seen_w; spot_at[1] = (g_y - v.seen_y + g_ay / (g_k * g_flat())) / v.seen_h;
  spot_on[0] = g_ax / (v.place_w * g_wide()); spot_on[1] = g_ay / (v.place_h * g_tall());
  pthread_mutex_unlock(&lock);
}
static void g_step(void) {
  double now = seconds(), dt = MIN(now - g_last, 0.1), hold = pinch || now < g_until, to = hold ? MAX(g_want, g_fit()) : g_fit(); g_last = now;
  g_to(g_k + (to - g_k) * (1 - exp(-dt / (pinch ? 0.025 : 0.07))));
  if (!hold && fabs(g_k / g_fit() - 1) < 0.0015) { gliding = 0; [g_timer invalidate]; g_timer = nil; }
}
static NSView *buttons; static void place_buttons(void);
static int moved;                                /* the picture has a new size: the resting pointer is somewhere else on it */
static void pointer_again(void);
static void upload(id<MTLTexture> __strong *t, const u32 *px, int w, int h) {
  if (!*t || (int)(*t).width != w || (int)(*t).height != h)
    *t = [dev newTextureWithDescriptor:[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:(NSUInteger)w height:(NSUInteger)h mipmapped:NO]];
  [*t replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)w, (NSUInteger)h) mipmapLevel:0 withBytes:px bytesPerRow:(NSUInteger)w * 4];
}
static void draw(void) {
  if (!layer || layer.drawableSize.width < 1 || (!awake && !(win.occlusionState & NSWindowOcclusionStateVisible))) return;
  pthread_mutex_lock(&lock);
  if (fresh) {
    fresh = 0; tex_at = (tex_at + 1) % 3; upload(&tex[tex_at], newest, new_w, new_h);
    pic_x = new_x; pic_y = new_y;
    if (new_w != pic_w || new_h != pic_h) { moved = 1; pic_w = new_w; pic_h = new_h; gliding = 0; if (!pk_game.shape) win.contentAspectRatio = NSMakeSize(pic_w, pic_h); }
    if (new_view.on && view_fresh) { view_fresh = 0; view_at = (view_at + 1) % 3; upload(&view_tex[view_at], view_px, new_view.w, new_view.h); }
    v = new_view; new_view.dx = new_view.dy = 0;
    if (!v.on || !v.can) gliding = 0;
    else if (gliding) { g_x += v.dx; g_y += v.dy; g_k = MAX(g_k, g_fit()); g_keep(); }
  }
  pthread_mutex_unlock(&lock);
  if (gliding) { g_step(); g_tell(); }
  place_buttons();
  if (moved) { moved = 0; pointer_again(); }
  set_cursor();
  id<CAMetalDrawable> to = [layer nextDrawable]; if (!to) return;
  MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
  rp.colorAttachments[0].texture = to.texture; rp.colorAttachments[0].loadAction = MTLLoadActionClear;
  rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1); rp.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLCommandBuffer> cb = [cmds commandBuffer]; id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
  if (tex_at >= 0) {
    NSRect r = place(); NSSize all = view.bounds.size; [e setRenderPipelineState:pipe_];
    void (^part)(id<MTLTexture>, double, NSRect, NSRect) = ^(id<MTLTexture> t, double k, NSRect d, NSRect s) {       /* from s, in the texture's pixels, to d, in points */
      double w = t.width, h = t.height; float scale = (float)(k * layer.contentsScale);
      float to[4] = {(float)(d.origin.x / all.width), (float)(d.origin.y / all.height), (float)(d.size.width / all.width), (float)(d.size.height / all.height)};
      float from[4] = {(float)(s.origin.x / w), (float)(s.origin.y / h), (float)(s.size.width / w), (float)(s.size.height / h)};
      [e setFragmentTexture:t atIndex:0]; [e setVertexBytes:to length:sizeof to atIndex:0]; [e setVertexBytes:from length:sizeof from atIndex:1]; [e setFragmentBytes:&scale length:4 atIndex:0];
      [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4]; };
    if (v.on) {
      double kx = r.size.width / pic_w, ky = r.size.height / pic_h, w = v.place_w * kx, h = v.place_h * ky, k = gliding ? g_k : w / v.seen_w;
      part(view_tex[view_at], k, NSMakeRect(r.origin.x + v.x * kx, r.origin.y + v.y * ky, w, h), NSMakeRect(gliding ? g_x : v.seen_x, gliding ? g_y : v.seen_y, w / k, h / (k * ky / kx)));
    }
    part(tex[tex_at], r.size.width / pic_w, r, NSMakeRect(0, 0, pic_w, pic_h));
  }
  [e endEncoding]; [cb presentDrawable:to]; [cb commit];
}

/* ---- keys ---- */
static const u8 mac_vk[128] = {       /* by place on the keyboard; letters come from the player's layout */
  [0x00] = 'A', [0x01] = 'S', [0x02] = 'D', [0x03] = 'F', [0x04] = 'H', [0x05] = 'G', [0x06] = 'Z', [0x07] = 'X', [0x08] = 'C', [0x09] = 'V', [0x0a] = 0xe2, [0x0b] = 'B',
  [0x0c] = 'Q', [0x0d] = 'W', [0x0e] = 'E', [0x0f] = 'R', [0x10] = 'Y', [0x11] = 'T', [0x12] = '1', [0x13] = '2', [0x14] = '3', [0x15] = '4', [0x16] = '6', [0x17] = '5',
  [0x18] = 0xbb, [0x19] = '9', [0x1a] = '7', [0x1b] = 0xbd, [0x1c] = '8', [0x1d] = '0', [0x1e] = 0xdd, [0x1f] = 'O', [0x20] = 'U', [0x21] = 0xdb, [0x22] = 'I', [0x23] = 'P',
  [0x24] = 0x0d, [0x25] = 'L', [0x26] = 'J', [0x27] = 0xde, [0x28] = 'K', [0x29] = 0xba, [0x2a] = 0xdc, [0x2b] = 0xbc, [0x2c] = 0xbf, [0x2d] = 'N', [0x2e] = 'M', [0x2f] = 0xbe,
  [0x30] = 0x09, [0x31] = 0x20, [0x32] = 0xc0, [0x33] = 0x08, [0x35] = 0x1b, [0x41] = 0x6e, [0x43] = 0x6a, [0x45] = 0x6b, [0x47] = 0x90, [0x4b] = 0x6f, [0x4c] = 0x0d, [0x4e] = 0x6d,
  [0x52] = 0x60, [0x53] = 0x61, [0x54] = 0x62, [0x55] = 0x63, [0x56] = 0x64, [0x57] = 0x65, [0x58] = 0x66, [0x59] = 0x67, [0x5b] = 0x68, [0x5c] = 0x69,
  [0x60] = 0x74, [0x61] = 0x75, [0x62] = 0x76, [0x63] = 0x72, [0x64] = 0x77, [0x65] = 0x78, [0x67] = 0x7a, [0x6d] = 0x79, [0x6f] = 0x7b, [0x72] = 0x2d, [0x73] = 0x24, [0x74] = 0x21,
  [0x75] = 0x2e, [0x76] = 0x73, [0x77] = 0x23, [0x78] = 0x71, [0x79] = 0x22, [0x7a] = 0x70, [0x7b] = 0x25, [0x7c] = 0x27, [0x7d] = 0x28, [0x7e] = 0x26,
};
static u8 held[128];                  /* what each key was when it went down */
static int typed(NSString *s) {       /* one character in the Windows western set, or 0 */
  if (s.length != 1) return 0;
  unichar u = [s characterAtIndex:0]; if (u >= 0xf700 && u < 0xf900) return 0;
  if (u == 0x7f) return 8;
  if (u == 3) return 13;
  NSData *d = [s dataUsingEncoding:NSWindowsCP1252StringEncoding]; return d.length == 1 ? *(const u8 *)d.bytes : 0;
}
static void key(NSEvent *e, int down) {
  if (e.keyCode > 127 || (down && (e.modifierFlags & NSEventModifierFlagCommand))) return;
  u32 vk = held[e.keyCode];
  if (down) {
    NSString *s = e.charactersIgnoringModifiers.uppercaseString; unichar u = s.length == 1 ? [s characterAtIndex:0] : 0;
    vk = u >= 'A' && u <= 'Z' ? u : mac_vk[e.keyCode]; held[e.keyCode] = (u8)vk; pk_input_text(typed(e.characters));
  }
  if (vk) pk_input_key(vk, down, down && e.isARepeat);
  if (!down) held[e.keyCode] = 0;
}
static void modifiers(NSEvent *e) {
  static const struct { u16 code; u8 vk; u32 bit; } m[] = {{0x38, 0xa0, 0x2}, {0x3c, 0xa1, 0x4}, {0x3b, 0xa2, 0x1}, {0x3e, 0xa3, 0x2000}, {0x3a, 0xa4, 0x20}, {0x3d, 0xa5, 0x40}};
  static u32 before; u32 now = (u32)e.modifierFlags;
  for (int i = 0; i < 6; i++) if ((now ^ before) & m[i].bit) pk_input_key(m[i].vk, (now & m[i].bit) != 0, 0);
  if ((now ^ before) & NSEventModifierFlagCapsLock) { pk_input_key(0x14, 1, 0); pk_input_key(0x14, 0, 0); }
  before = now;
}

/* by: larger by this much, 0 = the usual size. Around the pointer when two fingers do it, else around the middle. */
static void zoom(double by, int pinching, int pointer) {
  if (!pk_game.zoom || !v.on || !v.can) return;
  double w = v.place_w * g_wide(), h = v.place_h * g_tall(), ax = w / 2, ay = h / 2;
  if (pointer) {
    NSPoint p = [view convertPoint:win.mouseLocationOutsideOfEventStream fromView:nil];
    ax = MAX(0, MIN(p.x - v.x * g_wide(), w)); ay = MAX(0, MIN(view.bounds.size.height - p.y - v.y * g_tall(), h));
  }
  double k = pk_game.zoom(by, pinching); if (k <= 0) return;
  if (!gliding) { gliding = 1; g_k = g_fit(); g_x = v.seen_x; g_y = v.seen_y; g_last = seconds(); }
  g_ax = ax; g_ay = ay; g_tell(); g_want = k * g_wide(); pinch = pinching; g_until = seconds() + 0.35;
  if (!g_timer) { g_timer = [NSTimer timerWithTimeInterval:1.0 / 120 repeats:YES block:^(NSTimer *x) { draw(); }]; [NSRunLoop.mainRunLoop addTimer:g_timer forMode:NSRunLoopCommonModes]; }
}
void pk_window_zoom(double by, int pinching) {
  if (!win) { pk_game.zoom(by, pinching); return; }
  dispatch_async(dispatch_get_main_queue(), ^{ zoom(by, pinching, NO); }); }

/* The two buttons, - and +, in the empty part of the game's bar, so that they are there in full screen too. */
@interface PkZoom : NSView @end
@implementation PkZoom { int down; }
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }
- (void)drawRect:(NSRect)all {
  NSSize s = self.bounds.size; double u = s.height / 24, half = s.width * 26 / 56;
  for (int i = 0; i < 2; i++) {
    NSRect r = NSInsetRect(NSMakeRect(i ? s.width - half : 0, 0, half, s.height), u, u); NSBezierPath *b = [NSBezierPath bezierPathWithRoundedRect:r xRadius:3 * u yRadius:3 * u];
    [[NSColor colorWithSRGBRed:down == i + 1 ? 0.62 : 0.87 green:down == i + 1 ? 0.36 : 0.60 blue:down == i + 1 ? 0.20 : 0.38 alpha:1] setFill]; [b fill];
    NSColor *dark = [NSColor colorWithSRGBRed:0.24 green:0.11 blue:0.05 alpha:1]; [dark setStroke]; b.lineWidth = 1.5 * u; [b stroke];
    double x = NSMidX(r), y = NSMidY(r), a = 5.5 * u; [dark setFill]; NSRectFill(NSMakeRect(x - a, y - 1.3 * u, 2 * a, 2.6 * u)); if (i) NSRectFill(NSMakeRect(x - 1.3 * u, y - a, 2.6 * u, 2 * a));
  }
}
- (void)mouseDown:(NSEvent *)e {
  down = [self convertPoint:e.locationInWindow fromView:nil].x < self.bounds.size.width / 2 ? 1 : 2; self.needsDisplay = YES; zoom(down == 2 ? 1.15 : 1 / 1.15, 0, NO);
}
- (void)mouseUp:(NSEvent *)e { down = 0; self.needsDisplay = YES; }
- (void)rightMouseDown:(NSEvent *)e {}
- (void)rightMouseUp:(NSEvent *)e {}
- (NSString *)view:(NSView *)v stringForToolTip:(NSToolTipTag)t point:(NSPoint)p userData:(void *)d {
  return p.x < self.bounds.size.width / 2 ? pk_say("See more (Cmd −)", "Voir plus (Cmd −)", "Ver mais (Cmd −)") : pk_say("Larger (Cmd +)", "Agrandir (Cmd +)", "Ampliar (Cmd +)");
}
@end
static void place_buttons(void) {
  if (!buttons) return;
  int show = v.on && v.can; if (buttons.hidden == show) buttons.hidden = !show;
  if (!show) return;
  double k = g_wide(), l = g_tall(), bh = pk_game.zoom_h, bw = bh * 56 / 24; NSRect r = NSMakeRect(view.bounds.size.width - (pk_game.zoom_x + bw) * k, view.bounds.size.height - (pk_game.zoom_y + bh) * l, bw * k, bh * l);
  if (NSEqualRects(buttons.frame, r)) return;
  buttons.frame = r; [buttons removeAllToolTips]; [buttons addToolTipRect:buttons.bounds owner:buttons userData:0]; buttons.needsDisplay = YES;
}

@interface PkView : NSView @end
@implementation PkView { int inside, ctrl_right; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }       /* the click that brings the window in front counts too */
- (BOOL)isOpaque { return YES; }
- (BOOL)wantsUpdateLayer { return YES; }
- (CALayer *)makeBackingLayer { return layer; }
- (void)fit {
  double s = self.window ? self.window.backingScaleFactor : 1; layer.contentsScale = s;
  layer.drawableSize = CGSizeMake(self.bounds.size.width * s, self.bounds.size.height * s); draw();
}
- (void)setFrameSize:(NSSize)s { [super setFrameSize:s]; [self fit]; if (pk_game.shape && s.width > 0) pk_game.shape((int)s.width, (int)s.height); }
- (void)viewDidChangeBackingProperties { [super viewDidChangeBackingProperties]; [self fit]; }
- (void)updateTrackingAreas {
  for (NSTrackingArea *a in self.trackingAreas) [self removeTrackingArea:a];
  [self addTrackingArea:[[NSTrackingArea alloc] initWithRect:NSZeroRect options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect owner:self userInfo:nil]];
  [super updateTrackingAreas];
}
- (void)resetCursorRects { [self addCursorRect:self.bounds cursor:make_cursor()]; }
/* Games scroll when the pointer touches the edge of the screen. In a window that edge is hard to hit, so the outermost points count as the edge. */
- (void)at:(NSEvent *)e leaving:(BOOL)leaving { [self point:e.locationInWindow leaving:leaving]; }
- (void)point:(NSPoint)at leaving:(BOOL)leaving {
  NSPoint p = [self convertPoint:at fromView:nil]; NSRect r = place(); double s = r.size.width / pic_w; if (s <= 0) return;
  double x = (p.x - r.origin.x) / s, y = (NSMaxY(r) - p.y) * pic_h / r.size.height, rim = 3 / s;
  if (x < rim) x = 0; else if (x > pic_w - rim) x = pic_w - 1;
  if (y < rim) y = 0; else if (y > pic_h - rim) y = pic_h - 1;
  if (leaving) { x = MIN(MAX(x, 8), pic_w - 9); y = MIN(MAX(y, 8), pic_h - 9); }     /* outside, nothing scrolls */
  int ox, oy; pk_client_origin(&ox, &oy); pk_input_mouse((int)x + pic_x + ox, (int)y + pic_y + oy);
}
- (void)mouseMoved:(NSEvent *)e { [self at:e leaving:NO]; }
- (void)mouseEntered:(NSEvent *)e { [self at:e leaving:NO]; }
- (void)mouseExited:(NSEvent *)e { [self at:e leaving:YES]; }
- (void)mouseDragged:(NSEvent *)e { [self at:e leaving:NO]; }
- (void)rightMouseDragged:(NSEvent *)e { [self at:e leaving:NO]; }
- (void)otherMouseDragged:(NSEvent *)e { [self at:e leaving:NO]; }
- (void)button:(int)b down:(int)down event:(NSEvent *)e { if (down) pk_diary("button %d at %d %d", b, (int)e.locationInWindow.x, (int)e.locationInWindow.y); [self at:e leaving:NO]; pk_input_button(b, down); }
- (void)mouseDown:(NSEvent *)e { ctrl_right = (e.modifierFlags & NSEventModifierFlagControl) != 0; [self button:ctrl_right down:1 event:e]; }
- (void)mouseUp:(NSEvent *)e { [self button:ctrl_right down:0 event:e]; }
- (void)rightMouseDown:(NSEvent *)e { [self button:1 down:1 event:e]; }
- (void)rightMouseUp:(NSEvent *)e { [self button:1 down:0 event:e]; }
- (void)otherMouseDown:(NSEvent *)e { if (e.buttonNumber == 2) [self button:2 down:1 event:e]; }
- (void)otherMouseUp:(NSEvent *)e { if (e.buttonNumber == 2) [self button:2 down:0 event:e]; }
- (void)magnifyWithEvent:(NSEvent *)e {
  int more = !(e.phase & (NSEventPhaseEnded | NSEventPhaseCancelled)); if (e.magnification > -0.9) zoom(1 + e.magnification, more, YES);
}
/* A wheel with steps counts lines, a trackpad points. The system's setting for the direction is already in it, and so is the run after a flick. */
- (void)scrollWheel:(NSEvent *)e {
  double k = e.hasPreciseScrollingDeltas ? 1 : 40, x = e.scrollingDeltaX * k / g_wide(), y = e.scrollingDeltaY * k / g_tall(); if (pk_game.pan && (x != 0 || y != 0)) pk_game.pan(x, y);
}
- (void)larger:(id)from { zoom(1.15, 0, NO); }
- (void)smaller:(id)from { zoom(1 / 1.15, 0, NO); }
- (void)usual:(id)from { zoom(0, 0, NO); }
- (void)keyDown:(NSEvent *)e { key(e, 1); }
- (void)keyUp:(NSEvent *)e { key(e, 0); }
- (void)flagsChanged:(NSEvent *)e { modifiers(e); }
@end

static void pointer_again(void) { NSPoint p = win.mouseLocationOutsideOfEventStream; [(PkView *)view point:p leaving:!NSPointInRect([view convertPoint:p fromView:nil], view.bounds)]; }
static void ask_to_close(const char *how) { pk_diary("asked to leave: %s", how); closing = 1; pk_audio_hold(0); pk_ask_to_leave(); }      /* WM_CLOSE: the game leaves by itself */
@interface PkDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate> @end
@implementation PkDelegate
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)a { if (!pk_main_hwnd()) return NSTerminateNow; ask_to_close("quit"); return NSTerminateCancel; }
- (BOOL)windowShouldClose:(NSWindow *)w { ask_to_close("red button"); return NO; }
- (void)windowDidBecomeKey:(NSNotification *)n { fronts++; pk_diary("in front"); pk_input_active(1); pk_audio_hold(0); }
- (void)windowDidResignKey:(NSNotification *)n { pk_diary("behind, now in front: %s", NSApp.isActive ? (NSApp.keyWindow.title.UTF8String ?: "another window") : "another program"); int mine = ++fronts; if (closing || awake) return;
  /* The front place can be lost for a blink, for example around a click. Only a longer absence stops the game. */
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 350 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ if (mine == fronts && !closing) { pk_diary("away"); pk_input_active(0); pk_audio_hold(1); } }); }
- (void)windowDidChangeOcclusionState:(NSNotification *)n { draw(); }
- (NSApplicationPresentationOptions)window:(NSWindow *)w willUseFullScreenPresentationOptions:(NSApplicationPresentationOptions)o {
  return NSApplicationPresentationFullScreen | NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar;       /* the top edge belongs to the game */
}
@end

void pk_window_open(void) { @autoreleasepool {
  static PkDelegate *d; d = [PkDelegate new]; awake = getenv("PK_AWAKE") != 0;
  [NSApplication sharedApplication]; NSApp.activationPolicy = NSApplicationActivationPolicyRegular; NSApp.delegate = d;
  NSString *name = [NSString stringWithUTF8String:pk_game.name]; pk_menu_bar();

  dev = MTLCreateSystemDefaultDevice(); if (!dev) pk_die("this Mac has no Metal");
  cmds = [dev newCommandQueue]; NSError *err = nil; id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithUTF8String:shader] options:nil error:&err];
  MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
  p.vertexFunction = [lib newFunctionWithName:@"vs"]; p.fragmentFunction = [lib newFunctionWithName:@"fs"]; p.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
  p.colorAttachments[0].blendingEnabled = YES; p.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne; p.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
  p.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne; p.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
  pipe_ = lib ? [dev newRenderPipelineStateWithDescriptor:p error:&err] : nil; if (!pipe_) pk_die("the picture program does not compile: %s", err.localizedDescription.UTF8String);
  layer = [CAMetalLayer layer]; layer.device = dev; layer.pixelFormat = MTLPixelFormatBGRA8Unorm; layer.opaque = YES;
  CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB); layer.colorspace = cs; CGColorSpaceRelease(cs);

  NSRect room = NSScreen.mainScreen.visibleFrame; NSSize whole = NSScreen.mainScreen.frame.size; double a = pk_game.shape ? whole.width / whole.height : 4.0 / 3;
  double h = MIN(floor(room.size.height * 0.85), floor(room.size.width * 0.85 / a));
  win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, floor(h * a), h) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable backing:NSBackingStoreBuffered defer:NO];
  win.releasedWhenClosed = NO; win.title = name; win.delegate = d; win.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
  win.backgroundColor = NSColor.blackColor; win.contentMinSize = NSMakeSize(480, 360); if (!pk_game.shape) win.contentAspectRatio = NSMakeSize(4, 3); win.tabbingMode = NSWindowTabbingModeDisallowed;
  view = [PkView new]; view.wantsLayer = YES; if (pk_game.zoom) { buttons = [PkZoom new]; buttons.hidden = YES; [view addSubview:buttons]; } win.contentView = view; [win makeFirstResponder:view];
  NSString *kept = pk_game.shape ? [name stringByAppendingString:@" wide"] : name;        /* a place kept from a 4:3 window does not suit a wide one */
  [win center]; [win setFrameUsingName:kept]; [win setFrameAutosaveName:kept];
  [win makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES];
} }
void pk_window_run(void) { @autoreleasepool { [NSApp run]; } exit(0); }

/* ---- called by the game's thread ---- */
void pk_show_mode(int w, int h, int bits) { (void)w; (void)h; (void)bits; }        /* the window follows the pictures */
static void ask_to_draw(void) {
  if (__atomic_exchange_n(&asked, 1, __ATOMIC_ACQ_REL)) return;
  dispatch_async(dispatch_get_main_queue(), ^{ __atomic_store_n(&asked, 0, __ATOMIC_RELEASE); cursor_wanted = pk_cursor(); draw(); });
}
static inline u32 eight_bits(u32 v, u32 mask) { u32 s = (u32)__builtin_ctz(mask), top = mask >> s; return ((v & mask) >> s) * 255 / top; }
static int black(const PkPicture *p, int x0, int y0, int x1, int y1) {
  u32 any = 0;
  for (int y = y0; y < y1 && !any; y++) {
    const u8 *s = p->pixels + (long)y * p->pitch;
    if (p->bits == 8) for (int x = x0; x < x1; x++) any |= p->palette ? p->palette[s[x]] & 0xffffffu : s[x];
    else if (p->bits == 16) for (int x = x0; x < x1; x++) any |= ((const u16 *)s)[x];
    else for (int x = x0; x < x1; x++) any |= ((const u32 *)s)[x] & 0xffffffu;
  }
  return !any;
}
/* Is this a smaller picture in a black frame? One that is black everywhere changes nothing, so the size does not jump between two menus. */
typedef struct { int was, w, h; } Frame;
static int in_frame(Frame *f, const PkPicture *p, int iw, int ih) {
  if (!iw || p->w < iw || p->h < ih || (p->w == iw && p->h == ih)) return f->was = 0;
  int w = p->w, h = p->h, x = (w - iw) / 2, y = (h - ih) / 2; if (f->w != w || f->h != h) { f->w = w; f->h = h; f->was = 0; }
  if (!black(p, 0, 0, w, y) || !black(p, 0, y, x, y + ih) || !black(p, x + iw, y, w, y + ih) || !black(p, 0, y + ih, w, h)) return f->was = 0;
  if (!f->was && !black(p, x, y, x + iw, y + ih)) f->was = 1;
  return f->was;
}
PkLayer pk_view; static int last_w, last_h;       /* the game's thread */
/* Is the view to be seen in this picture? Not if another screen has covered it: a few equal pixels are chance. */
static int view_seen(const PkPicture *p) {
  const PkLayer *g = &pk_view; if (!g->pixels || p->bits != 16 || g->x + g->place_w > p->w || g->y + g->place_h > p->h) return 0;
  int same = 0, all = 0;
  for (int y = 2; y < g->place_h; y += 5) {
    const u16 *a = (const u16 *)(const void *)(p->pixels + (long)(g->y + y) * p->pitch) + g->x, *b = g->copy + (long)y * g->copy_pitch;
    for (int x = y % 5; x < g->place_w; x += 5) all++, same += a[x] == b[x];
  }
  return same * 8 > all;
}
void pk_view_spot(double at[2], double on[2]) { pthread_mutex_lock(&lock); memcpy(at, spot_at, sizeof spot_at); memcpy(on, spot_on, sizeof spot_on); pthread_mutex_unlock(&lock); }
void pk_window_show(const PkPicture *whole) {
  if (!win) return;
  static Frame menu, full; PkPicture part = *whole, *p = &part; int fx = 0, fy = 0, iw = 0, ih = 0;
  int a = in_frame(&menu, whole, pk_game.inner_w, pk_game.inner_h), b = in_frame(&full, whole, pk_game.full_w, pk_game.full_h);
  if (a) iw = pk_game.inner_w, ih = pk_game.inner_h; else if (b) iw = pk_game.full_w, ih = pk_game.full_h;
  if (iw) {
    fx = (part.w - iw) / 2; fy = (part.h - ih) / 2; part.w = iw; part.h = ih; part.pixels += (long)fy * part.pitch + (long)fx * part.bits / 8;
  }
  static u32 *table; static u32 tr, tg, tb;
  if (p->bits == 16 && (!table || tr != p->red || tg != p->green || tb != p->blue)) {
    if (!table) table = malloc(65536 * 4);
    tr = p->red; tg = p->green; tb = p->blue; for (u32 i = 0; i < 65536; i++) table[i] = eight_bits(i, tr) << 16 | eight_bits(i, tg) << 8 | eight_bits(i, tb);
  }
  static double since; double now = seconds();
  if (pk_game.zoom && newest && whole->w * 2 > new_w && (whole->w != last_w || whole->h != last_h)) {      /* after a change of size the first picture is empty: keep the old one a moment */
    if (!since) since = now;
    if (now - since < 0.5 && black(whole, 0, 0, whole->w, whole->h)) return;
  }
  since = 0; last_w = whole->w; last_h = whole->h;
  int seen = !iw && view_seen(p); PkLayer *g = &pk_view;
  pthread_mutex_lock(&lock); new_view.on = seen;
  if (seen) {
    new_view.w = g->w; new_view.h = g->h; new_view.x = g->x; new_view.y = g->y; new_view.place_w = g->place_w; new_view.place_h = g->place_h; new_view.seen_x = g->seen_x; new_view.seen_y = g->seen_y; new_view.seen_w = g->seen_w; new_view.seen_h = g->seen_h;
    new_view.can = g->can; new_view.dx += g->dx; new_view.dy += g->dy; g->dx = g->dy = 0;
    if (g->fresh) {
      g->fresh = 0; view_fresh = 1; if (view_room < g->w * g->h) { view_room = g->w * g->h; free(view_px); view_px = malloc((size_t)view_room * 4); }
      for (int y = 0; y < g->h; y++) { const u16 *a = g->pixels + (long)y * g->pitch; u32 *d = view_px + (long)y * g->w; for (int x = 0; x < g->w; x++) d[x] = table[a[x]] | 0xff000000u; }
    }
  }
  if (!newest || new_w != p->w || new_h != p->h) { free(newest); newest = malloc((size_t)p->w * (size_t)p->h * 4); new_w = p->w; new_h = p->h; }
  for (int y = 0; y < p->h; y++) {
    const u8 *s = p->pixels + (long)y * p->pitch; u32 *d = newest + (long)y * p->w;
    if (p->bits == 16) for (int x = 0; x < p->w; x++) d[x] = table[((const u16 *)s)[x]];
    else if (p->bits == 8) for (int x = 0; x < p->w; x++) d[x] = p->palette ? p->palette[s[x]] : s[x] * 0x10101u;
    else memcpy(d, s, (size_t)p->w * 4);
    for (int x = 0; x < p->w; x++) d[x] |= 0xff000000u;
    if (seen && y >= g->y && y < g->y + g->place_h) {       /* where only the view's copy is, the picture is transparent */
      const u16 *a = (const u16 *)(const void *)s + g->x, *b = g->copy + (long)(y - g->y) * g->copy_pitch; u32 *t = d + g->x;
      for (int x = 0; x < g->place_w; x++) t[x] = a[x] == b[x] ? 0 : t[x];
    }
  }
  new_x = fx; new_y = fy; fresh = 1; pthread_mutex_unlock(&lock);
  ask_to_draw();
}
void pk_cursor_changed(void) { if (win) dispatch_async(dispatch_get_main_queue(), ^{ cursor_wanted = pk_cursor(); set_cursor(); }); }
