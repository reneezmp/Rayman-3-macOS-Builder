/* The window of a game that draws with Direct3D: its place on the screen, the keyboard and the focus. metal.m draws into its layer. */
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <Carbon/Carbon.h>
#include <pthread.h>
#include <time.h>
#include "game.h"
#include "gfx.h"
#include "display.h"
#include "mac.h"

static u64 now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static void update_drawable(void);
static void request_game_close(void);
static void focus_changed(int active);
static void mouse_activity(void), mouse_moved(NSEvent *e), mouse_button(NSEvent *e, int down), mouse_wheel(NSEvent *e), mouse_hold(int on);
static void cursor_show(void);
static void key_event(NSEvent *e, int down);
static void keep_place(void);
static NSWindow *g_window;
static NSView *g_view;
static CAMetalLayer *g_layer;
static int g_focus_active = -1, g_mouse_inside, g_cursor_hidden, g_close_requested;
static double g_last_mouse_move;
static NSTimer *g_cursor_timer;
static pthread_mutex_t g_layer_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_key_lock = PTHREAD_MUTEX_INITIALIZER;
static u8 g_keys[256], g_release_due[256];
static u32 g_pressed_at[256];
typedef struct { u32 pic; u16 key; u8 down; } KeyEvent;
#define MAX_KEY_EVENTS 4096
static KeyEvent key_events[MAX_KEY_EVENTS];
static u32 n_key_events;
static int vsync = 1;

@interface GfxView : NSView
@property (strong) NSTrackingArea *tracking;
@end
@implementation GfxView
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)isOpaque { return YES; }
- (void)setFrameSize:(NSSize)s { [super setFrameSize:s]; update_drawable(); }
- (void)viewDidChangeBackingProperties { [super viewDidChangeBackingProperties]; update_drawable(); }
- (void)viewDidMoveToWindow { [super viewDidMoveToWindow]; update_drawable(); }
- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  if (self.tracking) [self removeTrackingArea:self.tracking];
  self.tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect options:(NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect) owner:self userInfo:nil];
  [self addTrackingArea:self.tracking];
}
- (void)mouseMoved:(NSEvent *)e { mouse_activity(); mouse_moved(e); }
- (void)mouseDragged:(NSEvent *)e { mouse_moved(e); }
- (void)rightMouseDragged:(NSEvent *)e { mouse_moved(e); }
- (void)otherMouseDragged:(NSEvent *)e { mouse_moved(e); }
- (void)mouseUp:(NSEvent *)e { mouse_button(e, 0); }
- (void)rightMouseDown:(NSEvent *)e { mouse_button(e, 1); }
- (void)rightMouseUp:(NSEvent *)e { mouse_button(e, 0); }
- (void)otherMouseDown:(NSEvent *)e { mouse_button(e, 1); }
- (void)otherMouseUp:(NSEvent *)e { mouse_button(e, 0); }
- (void)scrollWheel:(NSEvent *)e { mouse_wheel(e); }
- (void)mouseEntered:(NSEvent *)e { mouse_activity(); }
- (void)mouseExited:(NSEvent *)e { cursor_show(); }
- (void)mouseDown:(NSEvent *)e { [self.window makeFirstResponder:self]; mouse_button(e, 1); }
- (void)keyDown:(NSEvent *)e { key_event(e, 1); }
- (void)keyUp:(NSEvent *)e { key_event(e, 0); }
- (void)flagsChanged:(NSEvent *)e { key_event(e, 2); }
@end

@interface GfxWindowDelegate : NSObject <NSWindowDelegate>
@end
@implementation GfxWindowDelegate
- (BOOL)windowShouldClose:(NSWindow *)sender { request_game_close(); return NO; }
- (void)windowDidBecomeKey:(NSNotification *)n { focus_changed(1); }
- (void)windowDidResignKey:(NSNotification *)n { focus_changed(0); }
- (void)windowDidMove:(NSNotification *)n { keep_place(); }
- (void)windowDidResize:(NSNotification *)n { update_drawable(); keep_place(); }
- (void)windowDidEnterFullScreen:(NSNotification *)n { update_drawable(); mouse_activity(); keep_place(); }
- (void)windowDidExitFullScreen:(NSNotification *)n { update_drawable(); mouse_activity(); keep_place(); }
@end

@interface GfxAppDelegate : NSObject <NSApplicationDelegate> @end
@implementation GfxAppDelegate
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender { request_game_close(); return NSTerminateCancel; }
@end

/* The window's place and whether it filled the screen, in the player's folder. */
static NSRect normal_place;
static NSString *place_file(void) { return pk_app_mode && pk_owner_dir[0] && !getenv("PK_WINDOW") ? [[NSString stringWithUTF8String:pk_owner_dir] stringByAppendingPathComponent:@"window.state"] : nil; }
static int restore(NSWindow *w, int *full) {
  NSString *p = place_file(), *s = p ? [NSString stringWithContentsOfFile:p encoding:NSUTF8StringEncoding error:NULL] : nil; double x, y, ww, hh;
  if (!s || sscanf(s.UTF8String, "%lf %lf %lf %lf %d", &x, &y, &ww, &hh, full) != 5 || ww < 100 || hh < 100) { *full = 0; return 0; }
  normal_place = NSMakeRect(x, y, ww, hh); [w setFrame:normal_place display:NO]; return 1;
}
static void keep_place(void) {
  NSString *p = place_file(); if (!p || !g_window) return;
  int full = (g_window.styleMask & NSWindowStyleMaskFullScreen) != 0; if (!full) normal_place = g_window.frame;
  NSRect r = normal_place; if (r.size.width < 100) return;
  [[NSString stringWithFormat:@"%.0f %.0f %.0f %.0f %d\n", r.origin.x, r.origin.y, r.size.width, r.size.height, full] writeToFile:p atomically:YES encoding:NSUTF8StringEncoding error:NULL];
}

void *pk_window_layer(void) {
  pthread_mutex_lock(&g_layer_lock);
  CAMetalLayer *l = g_layer;
  pthread_mutex_unlock(&g_layer_lock);
  return (__bridge void *)l;
}
static void update_drawable(void) {
  if (!g_window || !g_view || !g_layer) return;
  CGFloat scale = g_window.backingScaleFactor;
  NSSize size = g_view.bounds.size;
  CGFloat w = round(size.width * scale), h = round(size.height * scale);
  if (w < 1) w = 1; if (h < 1) h = 1;
  g_layer.contentsScale = scale;
  g_layer.drawableSize = CGSizeMake(w, h);
  pk_display_set_window((u32)w, (u32)h);
}
void pk_window_vsync(int on) { vsync = on; if (g_layer && (g_layer.displaySyncEnabled != 0) != on) g_layer.displaySyncEnabled = on; }
static void cursor_show(void) {
  if (g_cursor_hidden) { [NSCursor unhide]; g_cursor_hidden = 0; }
}
static void mouse_activity(void) {
  g_mouse_inside = 1;
  g_last_mouse_move = (double)now_ns() / 1000000000.0;
}
/* ---- the mouse as a game with a free camera wants it: how far it moved. While the game holds it the arrow is hidden and stays where it is.
   The player gets it back with the Cmd key or by leaving the program, and gives it again with a click. ---- */
static pthread_mutex_t g_mouse_lock = PTHREAD_MUTEX_INITIALIZER;
static double g_moved[3]; static u8 g_buttons[8], g_buttons_seen[8]; static int g_mouse_wanted, g_mouse_held, g_mouse_free;
static struct { u32 pic; int button, x, y; } mouse_events[1024]; static int n_mouse_events;        /* PK_KEYS: "picture mouse dx dy", "picture button number down" */
static void mouse_hold(int on) {
  if (on == g_mouse_held) return;
  g_mouse_held = on; CGAssociateMouseAndMouseCursorPosition(!on);
  if (on && !g_cursor_hidden) { [NSCursor hide]; g_cursor_hidden = 1; } else if (!on) cursor_show();
}
static void mouse_check(void) { mouse_hold(g_mouse_wanted && !g_mouse_free && g_window && [g_window isKeyWindow] && [NSApp isActive]); }
static void mouse_moved(NSEvent *e) {
  if (!g_mouse_held) return;
  pthread_mutex_lock(&g_mouse_lock); g_moved[0] += e.deltaX; g_moved[1] += e.deltaY; pthread_mutex_unlock(&g_mouse_lock);
}
static void mouse_button(NSEvent *e, int down) {
  if (down && g_mouse_wanted && g_mouse_free) { g_mouse_free = 0; mouse_check(); return; }      /* this click only gives the mouse back */
  NSInteger n = e.buttonNumber; if (n < 0 || n > 7) return;
  pthread_mutex_lock(&g_mouse_lock); g_buttons[n] = down ? 0x80 : 0; if (down) g_buttons_seen[n] = 0x80; pthread_mutex_unlock(&g_mouse_lock);
}
static void mouse_wheel(NSEvent *e) { pthread_mutex_lock(&g_mouse_lock); g_moved[2] += e.scrollingDeltaY * (e.hasPreciseScrollingDeltas ? 12 : 120); pthread_mutex_unlock(&g_mouse_lock); }
void pk_mouse_want(int on) { if (g_mouse_wanted == on) return; g_mouse_wanted = on; dispatch_async(dispatch_get_main_queue(), ^{ mouse_check(); }); }
void pk_mouse_read(int moved[3], u8 buttons[8]) {
  pthread_mutex_lock(&g_mouse_lock);
  for (int i = 0; i < 3; i++) { moved[i] = (int)g_moved[i]; g_moved[i] -= moved[i]; }            /* the rest counts next time */
  for (int i = 0; i < 8; i++) buttons[i] = g_buttons[i] | g_buttons_seen[i]; memset(g_buttons_seen, 0, 8);
  pthread_mutex_unlock(&g_mouse_lock);
}
static void update_cursor(void) {
  mouse_check(); if (g_mouse_held) return;
  if (!g_window) { cursor_show(); return; }
  BOOL full = (g_window.styleMask & NSWindowStyleMaskFullScreen) != 0;
  double idle = (double)now_ns() / 1000000000.0 - g_last_mouse_move;
  BOOL hide = [g_window isKeyWindow] && g_mouse_inside && (full || idle >= 2.0);
  if (hide && !g_cursor_hidden) { [NSCursor hide]; g_cursor_hidden = 1; }
  else if (!hide && g_cursor_hidden) { [NSCursor unhide]; g_cursor_hidden = 0; }
}
static void focus_changed(int active) {
  if (g_focus_active == active) return;
  g_focus_active = active;
  if (active) {
    g_mouse_free = 0; mouse_check();
    if (g_window && g_view) g_mouse_inside = NSPointInRect(g_window.mouseLocationOutsideOfEventStream, g_view.bounds);
    g_last_mouse_move = (double)now_ns() / 1000000000.0;
  } else {
    pthread_mutex_lock(&g_key_lock);
    memset(g_keys, 0, sizeof g_keys); memset(g_release_due, 0, sizeof g_release_due);
    pthread_mutex_unlock(&g_key_lock);
    g_mouse_inside = 0;
    pthread_mutex_lock(&g_mouse_lock); memset(g_buttons, 0, 8); pthread_mutex_unlock(&g_mouse_lock);
    mouse_hold(0); cursor_show();
  }
  if (!active && (getenv("PK_PICTURES") || g_close_requested)) return;      /* games pause in the background: good for playing, but a test must go on */
  pk_input_active(active);
}
/* The game leaves by itself. One that has not after three seconds is ended. */
static void request_game_close(void) {
  if (g_close_requested) return;
  g_close_requested = 1;
  if (!pk_main_hwnd()) pk_leave_now();
  pk_ask_to_leave();
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(3 * NSEC_PER_SEC)), dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{ if (!pk_ending) pk_leave_now(); });
}
static const u8 mac_to_dik[128] = {
  [0x00] = 0x1E, [0x01] = 0x1F, [0x02] = 0x20, [0x03] = 0x21, [0x04] = 0x23, [0x05] = 0x22,
  [0x06] = 0x2C, [0x07] = 0x2D, [0x08] = 0x2E, [0x09] = 0x2F, [0x0A] = 0x56, [0x0B] = 0x30,
  [0x0C] = 0x10, [0x0D] = 0x11, [0x0E] = 0x12, [0x0F] = 0x13, [0x10] = 0x15, [0x11] = 0x14,
  [0x12] = 0x02, [0x13] = 0x03, [0x14] = 0x04, [0x15] = 0x05, [0x16] = 0x07, [0x17] = 0x06,
  [0x18] = 0x0D, [0x19] = 0x0A, [0x1A] = 0x08, [0x1B] = 0x0C, [0x1C] = 0x09, [0x1D] = 0x0B,
  [0x1E] = 0x1B, [0x1F] = 0x18, [0x20] = 0x16, [0x21] = 0x1A, [0x22] = 0x17, [0x23] = 0x19,
  [0x24] = 0x1C, [0x25] = 0x26, [0x26] = 0x24, [0x27] = 0x28, [0x28] = 0x25, [0x29] = 0x27,
  [0x2A] = 0x2B, [0x2B] = 0x33, [0x2C] = 0x35, [0x2D] = 0x31, [0x2E] = 0x32, [0x2F] = 0x34,
  [0x30] = 0x0F, [0x31] = 0x39, [0x32] = 0x29, [0x33] = 0x0E, [0x35] = 0x01, 
  /* 0x36 to 0x3E, the modifiers: see modifiers() */
  [0x41] = 0x53, [0x43] = 0x37, [0x45] = 0x4E, [0x47] = 0x45, [0x4B] = 0xB5,
  [0x4C] = 0x9C, [0x4E] = 0x4A, [0x52] = 0x52, [0x53] = 0x4F, [0x54] = 0x50,
  [0x55] = 0x51, [0x56] = 0x4B, [0x57] = 0x4C, [0x58] = 0x4D, [0x59] = 0x47,
  [0x5B] = 0x48, [0x5C] = 0x49, [0x60] = 0x3F, [0x61] = 0x40, [0x62] = 0x41,
  [0x63] = 0x3D, [0x64] = 0x42, [0x65] = 0x43, [0x67] = 0x57, [0x69] = 0x64,
  [0x6B] = 0x65, [0x6D] = 0x44, [0x6F] = 0x58, [0x71] = 0x66, [0x72] = 0xD2,
  [0x73] = 0xC7, [0x74] = 0xC9, [0x75] = 0xD3, [0x76] = 0x3E, [0x77] = 0xCF,
  [0x78] = 0x3C, [0x79] = 0xD1, [0x7A] = 0x3B, [0x7B] = 0xCB, [0x7C] = 0xCD,
  [0x7D] = 0xD0, [0x7E] = 0xC8
};
/* A key that is pressed and released between two looks of the game must still be seen: it stays down for one whole picture. */
static void set_key(u8 dik, int down) {      /* with g_key_lock held */
  u32 pic = pk_clock_pictures();
  if (down) { if (!g_keys[dik]) g_pressed_at[dik] = pic; g_keys[dik] = 0x80; g_release_due[dik] = 0; }
  else if (g_keys[dik]) { if (pic > g_pressed_at[dik] + 1) g_keys[dik] = 0; else g_release_due[dik] = 1; }
}
static void release_due_keys(void) {
  u32 pic = pk_clock_pictures() + 1;         /* called just before this picture is counted */
  pthread_mutex_lock(&g_key_lock);
  for (int i = 0; i < 256; i++) if (g_release_due[i] && pic > g_pressed_at[i] + 1) { g_keys[i] = 0; g_release_due[i] = 0; }
  pthread_mutex_unlock(&g_key_lock);
}
/* macOS reports modifiers as a state, not as presses. The low bits tell left from right (IOLLEvent.h). */
static void modifiers(NSEventModifierFlags f) {
  static const struct { NSEventModifierFlags any; u32 left, right; u8 dl, dr; } t[3] = {
    {NSEventModifierFlagShift, 0x02, 0x04, 0x2A, 0x36}, {NSEventModifierFlagControl, 0x01, 0x2000, 0x1D, 0x9D}, {NSEventModifierFlagOption, 0x20, 0x40, 0x38, 0xB8}};
  for (int i = 0; i < 3; i++) {
    int r = (f & t[i].right) != 0, l = (f & t[i].left) != 0 || ((f & t[i].any) && !r);
    set_key(t[i].dl, l); set_key(t[i].dr, r);
  }
}
static void key_event(NSEvent *e, int down) {
  pthread_mutex_lock(&g_key_lock);
  int cmd = (e.modifierFlags & NSEventModifierFlagCommand) != 0;
  if (cmd && g_mouse_held) { g_mouse_free = 1; mouse_hold(0); }
  if (cmd) for (int i = 0; i < 256; i++) set_key((u8)i, 0);   /* macOS does not report releases while Cmd is down */
  if (down == 2) { if (!cmd) modifiers(e.modifierFlags); }
  else if (e.keyCode < 128 && !(cmd && down)) {
    u8 dik = mac_to_dik[e.keyCode];
    if (dik == 0x29 || dik == 0x56) {        /* on ISO keyboards (most of Europe) macOS swaps these two */
      int iso = KBGetLayoutType((SInt16)CGEventGetIntegerValueField(e.CGEvent, kCGKeyboardEventKeyboardType)) == kKeyboardISO;
      if (iso) dik = dik == 0x29 ? 0x56 : 0x29;
    }
    if (dik) set_key(dik, down);
  }
  pthread_mutex_unlock(&g_key_lock);
}
void pk_keyboard_copy(u8 *out, u32 n) {
  if (!out || !n) return;
  pthread_mutex_lock(&g_key_lock);
  u32 c = n < 256 ? n : 256;
  memcpy(out, g_keys, c);
  if (n > 256) memset(out + 256, 0, n - 256);
  pthread_mutex_unlock(&g_key_lock);
}
/* PK_KEYS=<file>: lines of "picture key down", for tests. */
static void load_key_events(void) {
  const char *p = getenv("PK_KEYS"); if (!p || !*p) return;
  FILE *f = fopen(p, "r"); if (!f) pk_die("cannot open %s", p);
  char line[256];
  while (fgets(line, sizeof line, f)) {
    unsigned pic, key, down; int x, y;
    if (sscanf(line, "%u mouse %d %d", &pic, &x, &y) == 3 || sscanf(line, "%u button %d %d", &pic, &x, &y) == 3) {
      if (n_mouse_events == 1024) pk_die("too many PK_KEYS lines for the mouse");
      int b = strstr(line, "button") != 0; if (b && (x < 0 || x > 7)) pk_die("PK_KEYS: no mouse button %d", x);
      mouse_events[n_mouse_events].pic = pic; mouse_events[n_mouse_events].button = b; mouse_events[n_mouse_events].x = x; mouse_events[n_mouse_events++].y = y; continue;
    }
    if (sscanf(line, "%u %u %u", &pic, &key, &down) != 3) continue;
    if (key > 255) pk_die("PK_KEYS key %u is not a DirectInput key", key);
    if (n_key_events >= MAX_KEY_EVENTS) pk_die("too many PK_KEYS lines");
    key_events[n_key_events].pic = pic; key_events[n_key_events].key = (u16)key; key_events[n_key_events].down = down ? 1 : 0;
    n_key_events++;
  }
  fclose(f);
}
static void apply_key_events(u32 pic) {
  pthread_mutex_lock(&g_mouse_lock);
  for (int i = 0; i < n_mouse_events; i++) if (mouse_events[i].pic == pic) { if (mouse_events[i].button) g_buttons[mouse_events[i].x] = mouse_events[i].y ? 0x80 : 0; else { g_moved[0] += mouse_events[i].x; g_moved[1] += mouse_events[i].y; } }
  pthread_mutex_unlock(&g_mouse_lock);
  if (!n_key_events) return;
  pthread_mutex_lock(&g_key_lock);
  for (u32 i = 0; i < n_key_events; i++) if (key_events[i].pic == pic) g_keys[key_events[i].key] = key_events[i].down ? 0x80 : 0;
  pthread_mutex_unlock(&g_key_lock);
}
static void first_keys(void) { load_key_events(); apply_key_events(1); }
static void __attribute__((constructor)) hook(void) { pk_at_start(first_keys); pk_show_waits = 1; }

void pk_window_create(void *metal_device) { @autoreleasepool {
  if (g_window) return;
  NSScreen *screen = [NSScreen mainScreen];
  NSRect vis = screen ? screen.visibleFrame : NSMakeRect(0, 0, 1440, 900);
  CGFloat cw = 1024, ch = 768;
  const char *wt = getenv("PK_WINDOW");
  unsigned ww = 0, wh = 0;
  if (wt && sscanf(wt, "%ux%u", &ww, &wh) == 2 && ww && wh) {
    CGFloat scale = screen ? screen.backingScaleFactor : 1.0; if (scale < 1.0) scale = 1.0;
    cw = (CGFloat)ww / scale; ch = (CGFloat)wh / scale;       /* PK_WINDOW is the backing pixel size */
  } else if (pk_display_wants_wide()) {
    CGFloat maxw = vis.size.width * 0.9, maxh = (vis.size.height - 28) * 0.9;
    cw = maxw; ch = cw / 1.6;                       /* 16:10; resize or go full screen for another shape */
    if (ch > maxh) { ch = maxh; cw = ch * 1.6; }
  } else {
    CGFloat maxw = vis.size.width * 0.9, maxh = (vis.size.height - 28) * 0.9;
    if (cw > maxw) { cw = maxw; ch = cw * 3.0 / 4.0; }
    if (ch > maxh) { ch = maxh; cw = ch * 4.0 / 3.0; }
  }
  NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, cw, ch)
    styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
    backing:NSBackingStoreBuffered defer:NO];
  w.title = [NSString stringWithUTF8String:pk_game.name];
  w.backgroundColor = [NSColor blackColor];
  w.releasedWhenClosed = NO;
  w.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
  g_window = w;
  static GfxWindowDelegate *delegate; delegate = [GfxWindowDelegate new]; w.delegate = delegate;
  GfxView *v = [[GfxView alloc] initWithFrame:NSMakeRect(0, 0, cw, ch)];
  v.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  v.wantsLayer = YES;
  CAMetalLayer *layer = [CAMetalLayer layer];
  layer.device = (__bridge id<MTLDevice>)metal_device;
  layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
  layer.framebufferOnly = YES;
  layer.opaque = YES;
  layer.displaySyncEnabled = vsync;
  layer.maximumDrawableCount = 3;
  layer.contentsScale = w.backingScaleFactor;
  v.layer = layer;
  g_view = v;
  pthread_mutex_lock(&g_layer_lock); g_layer = layer; pthread_mutex_unlock(&g_layer_lock);
  w.contentView = v;
  w.acceptsMouseMovedEvents = YES;
  int full = 0; if (!restore(w, &full)) [w center];
  [w makeKeyAndOrderFront:nil];
  if (full) [w toggleFullScreen:nil];
  [w makeFirstResponder:v];
  [NSApp activateIgnoringOtherApps:YES];
  update_drawable();
  g_last_mouse_move = (double)now_ns() / 1000000000.0;
  g_cursor_timer = [NSTimer scheduledTimerWithTimeInterval:0.5 repeats:YES block:^(NSTimer *t) { (void)t; update_cursor(); }];
  if ([w isKeyWindow]) focus_changed(1);
} }

void pk_screen_room(int *w, int *h) { @autoreleasepool {
  const char *hidden = getenv("PK_HIDDEN"); NSScreen *screen = hidden && strcmp(hidden, "0") ? nil : NSScreen.mainScreen; *w = *h = 0; if (!screen) return;
  CGDirectDisplayID id_ = [screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue]; NSSize s = screen.frame.size; double top = 0, wide = s.width * screen.backingScaleFactor;
  if (@available(macOS 12, *)) top = screen.safeAreaInsets.top;
  CFArrayRef all = CGDisplayCopyAllDisplayModes(id_, (__bridge CFDictionaryRef)@{(__bridge id)kCGDisplayShowDuplicateLowResolutionModes: @YES});
  for (CFIndex i = 0; all && i < CFArrayGetCount(all); i++) { CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(all, i); if (CGDisplayModeGetIOFlags(m) & 0x02000000) wide = (double)CGDisplayModeGetPixelWidth(m); }   /* the panel's own dots */
  if (all) CFRelease(all);
  *w = (int)wide & ~1; *h = (int)(wide * (s.height - top) / s.width + 0.5) & ~1;
} }
void pk_window_open(void) { @autoreleasepool {
  static GfxAppDelegate *d; d = [GfxAppDelegate new];
  [NSApplication sharedApplication]; NSApp.activationPolicy = NSApplicationActivationPolicyRegular; NSApp.delegate = d;
  pk_menu_bar();
  /* A controller does not count as activity: without this the screen goes dark while playing. */
  static id<NSObject> awake __attribute__((unused));
  awake = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityIdleDisplaySleepDisabled | NSActivityLatencyCritical reason:@"Playing"];
} }
void pk_window_run(void) { @autoreleasepool { [NSApp run]; } exit(0); }
void pk_cursor_changed(void) {}         /* the arrow is hidden while the mouse rests */
int pk_window_active(void) { return !g_window || g_focus_active != 0; }

/* PK_CLOSE=<picture>: close the window once. */
static void close_test(void) {
  static int at = -1, done; if (at < 0) { const char *e = getenv("PK_CLOSE"); at = e ? atoi(e) : 0; }
  if (!at || done || pk_clock_pictures() < (u32)at) return;
  done = 1; request_game_close();
}
/* PK_FOCUS=<picture>: every so many pictures the window loses the focus for one second. */
static void focus_test(void) {
  static int at = -1; static u32 k; if (at < 0) { const char *e = getenv("PK_FOCUS"); at = e ? atoi(e) : 0; }
  if (!at || ++k % (u32)at) return;
  fprintf(stderr, "focus lost\n"); pk_input_active(0);
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)NSEC_PER_SEC), dispatch_get_global_queue(0, 0), ^{ fprintf(stderr, "focus back\n"); pk_input_active(1); });
}
void pk_window_picture(int counted) {
  if (!counted) { focus_test(); close_test(); return; }
  release_due_keys(); apply_key_events(pk_clock_pictures() + 2);
}
