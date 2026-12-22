/* Rayman 3 macOS Builder: the window in front of builder/build.py. The messages it reads are described at the top of build.py.
   Test hooks: R3_BUILDER_SHOT=<folder> draws every state to PNG (no window); R3_BUILDER_AUTO=<installer>[;cancel-after=<s>]
   runs the engine with no window and prints the states. Build: clang -fobjc-arc -Wall -mmacosx-version-min=11.0 -framework Cocoa */
#import <Cocoa/Cocoa.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define R3_NAME @"Rayman 3 macOS Builder"

static int french;
static NSString *T(NSString *en, NSString *fr) { return french ? fr : en; }

/* R3_BUILDER_LANG=en|fr, otherwise French when the first preferred language starts with "fr". */
static int pick_french(void) {
  const char *l = getenv("R3_BUILDER_LANG");
  if (l && !strcasecmp(l, "fr")) return 1;
  if (l && !strcasecmp(l, "en")) return 0;
  return [[NSLocale preferredLanguages].firstObject hasPrefix:@"fr"];
}

/* An installer (.exe) or a folder: the only things the window passes on. */
static int acceptable_source(NSString *path) {
  BOOL dir = NO;
  if (![[NSFileManager defaultManager] fileExistsAtPath:path isDirectory:&dir]) return NO;
  return dir || [path.pathExtension caseInsensitiveCompare:@"exe"] == NSOrderedSame;
}

static NSTextField *text_label(NSString *s, CGFloat size, NSFontWeight weight, NSColor *color) {
  NSTextField *f = [NSTextField wrappingLabelWithString:s];
  f.font = [NSFont systemFontOfSize:size weight:weight];
  f.textColor = color;
  f.alignment = NSTextAlignmentCenter;
  f.preferredMaxLayoutWidth = 500;
  return f;
}

static NSImageView *symbol(NSString *name, CGFloat size, NSColor *color) {
  NSImage *img = [NSImage imageWithSystemSymbolName:name accessibilityDescription:nil];
  img = [img imageWithSymbolConfiguration:[NSImageSymbolConfiguration configurationWithPointSize:size weight:NSFontWeightRegular]];
  NSImageView *v = [NSImageView imageViewWithImage:img];
  v.contentTintColor = color;
  v.accessibilityElement = NO;
  return v;
}

static NSStackView *stack(NSArray *views, NSUserInterfaceLayoutOrientation o, CGFloat spacing) {
  NSStackView *s = [NSStackView stackViewWithViews:views];
  s.orientation = o;
  s.spacing = spacing;
  s.alignment = o == NSUserInterfaceLayoutOrientationVertical ? NSLayoutAttributeCenterX : NSLayoutAttributeCenterY;
  s.translatesAutoresizingMaskIntoConstraints = NO;
  return s;
}

/* The button for what comes next: large, in the accent colour, and Return presses it. */
static NSButton *main_button(NSString *title, id target, SEL action) {
  NSButton *b = [NSButton buttonWithTitle:title target:target action:action];
  b.controlSize = NSControlSizeLarge;
  b.font = [NSFont systemFontOfSize:14 weight:NSFontWeightSemibold];
  b.bezelColor = NSColor.controlAccentColor;
  b.keyEquivalent = @"\r";
  return b;
}

static NSString *fmt_bytes(long long n) {
  return [NSByteCountFormatter stringFromByteCount:n countStyle:NSByteCountFormatterCountStyleFile];
}

static NSString *clock_text(NSTimeInterval secs) {
  int t = (int)secs;
  if (t >= 3600) return [NSString stringWithFormat:@"%d:%02d:%02d", t / 3600, (t % 3600) / 60, t % 60];
  return [NSString stringWithFormat:@"%d:%02d", t / 60, t % 60];
}

static NSString *join_from(NSArray *f, NSUInteger from, NSUInteger to) {
  if (to <= from) return @"";
  return [[f subarrayWithRange:NSMakeRange(from, to - from)] componentsJoinedByString:@"\t"];
}

/* The drop area: one installer or one folder, highlighted while something is dragged over it. */
@interface R3DropView : NSView
@property(copy) void (^onDrop)(NSString *path);
@property BOOL lit;
@end
@implementation R3DropView
- (instancetype)initWithFrame:(NSRect)f {
  self = [super initWithFrame:f];
  [self registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
  self.accessibilityElement = YES;
  self.accessibilityRole = NSAccessibilityGroupRole;
  return self;
}
- (NSString *)pathFromSender:(id<NSDraggingInfo>)info {
  NSArray *urls = [info.draggingPasteboard readObjectsForClasses:@[[NSURL class]]
    options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
  if (urls.count != 1) return nil;
  NSString *p = [(NSURL *)urls[0] path];
  return acceptable_source(p) ? p : nil;
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info {
  self.lit = [self pathFromSender:info] != nil;
  [self setNeedsDisplay:YES];
  return self.lit ? NSDragOperationCopy : NSDragOperationNone;
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info { return [self draggingEntered:info]; }
- (void)draggingExited:(id<NSDraggingInfo>)info { (void)info; self.lit = NO; [self setNeedsDisplay:YES]; }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
  NSString *p = [self pathFromSender:info];
  self.lit = NO;
  [self setNeedsDisplay:YES];
  if (p && self.onDrop) self.onDrop(p);
  return p != nil;
}
- (void)drawRect:(NSRect)r {
  (void)r;
  NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 1, 1) xRadius:14 yRadius:14];
  if (self.lit) {
    [[NSColor.controlAccentColor colorWithAlphaComponent:0.12] setFill];
    [p fill];
    [NSColor.controlAccentColor setStroke];
    p.lineWidth = 2;
  } else {
    [[NSColor.labelColor colorWithAlphaComponent:0.045] setFill];
    [p fill];
    [[NSColor.labelColor colorWithAlphaComponent:0.22] setStroke];
    CGFloat dash[] = {6, 4};
    [p setLineDash:dash count:2 phase:0];
    p.lineWidth = 1.5;
  }
  [p stroke];
}
@end

/* The picture at the top, all drawn here: night at the start of the work, sunrise at its end (t from 0 to 1). */
static NSColor *mix(CGFloat t, unsigned a, unsigned b) {
  CGFloat c[3];
  for (int i = 0; i < 3; i++) {
    CGFloat x = (a >> (16 - 8 * i) & 255) / 255.0, y = (b >> (16 - 8 * i) & 255) / 255.0;
    c[i] = x + (y - x) * t;
  }
  return [NSColor colorWithSRGBRed:c[0] green:c[1] blue:c[2] alpha:1];
}
static void glow(NSPoint p, CGFloat radius, NSColor *c, CGFloat strength) {
  NSGradient *g = [[NSGradient alloc] initWithStartingColor:[c colorWithAlphaComponent:strength] endingColor:[c colorWithAlphaComponent:0]];
  [g drawFromCenter:p radius:0 toCenter:p radius:radius options:0];
}
static void disc(NSPoint p, CGFloat radius, NSColor *c) {
  [c setFill];
  [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(p.x - radius, p.y - radius, 2 * radius, 2 * radius)] fill];
}
static CGFloat ridge(int layer, CGFloat x) {          /* the height of a hill, x and the result as parts of the picture */
  static const CGFloat base[] = {0.40, 0.27, 0.13}, amp[] = {0.085, 0.075, 0.05}, freq[] = {7.0, 9.5, 6.0}, shift[] = {0.6, 2.5, 4.4};
  return base[layer] + amp[layer] * sin(freq[layer] * x + shift[layer]) + amp[layer] * 0.4 * sin(2.3 * freq[layer] * x + layer);
}
static void draw_scene(NSRect b, CGFloat t) {
  CGFloat w = b.size.width, h = b.size.height, u = h / 180;
  [NSGraphicsContext saveGraphicsState];
  NSRectClip(b);
  NSGradient *sky = [[NSGradient alloc] initWithColors:@[mix(t, 0x4b3f7a, 0xffc27a), mix(t, 0x272c5e, 0xe98a8f), mix(t, 0x10163a, 0x3f6fb5)]];
  [sky drawInRect:b angle:90];
  unsigned seed = 12345;
  for (int i = 0; i < 46; i++) {
    seed = seed * 1103515245u + 12345u; CGFloat x = (seed >> 16 & 1023) / 1023.0;
    seed = seed * 1103515245u + 12345u; CGFloat y = 0.45 + 0.55 * (seed >> 16 & 1023) / 1023.0;
    disc(NSMakePoint(NSMinX(b) + x * w, NSMinY(b) + y * h), (0.5 + (i % 4) * 0.22) * u,
      [NSColor colorWithWhite:1 alpha:(0.35 + 0.15 * (i % 4)) * (1 - t)]);
  }
  NSPoint sun = NSMakePoint(NSMinX(b) + 0.88 * w, NSMinY(b) + (0.30 + 0.36 * t) * h);
  glow(sun, 110 * u, mix(t, 0xffd9a0, 0xfff0b8), 0.30 + 0.45 * t);
  disc(sun, 21 * u, mix(t, 0xffe2b0, 0xfff6d8));
  static const unsigned night[] = {0x2f3a6e, 0x1c2c52, 0x0f1c38}, day[] = {0x6d86a8, 0x3f7a72, 0x1f5550};
  for (int l = 0; l < 3; l++) {
    NSBezierPath *hill = [NSBezierPath bezierPath];
    [hill moveToPoint:NSMakePoint(NSMinX(b), NSMinY(b))];
    for (int i = 0; i <= 90; i++) [hill lineToPoint:NSMakePoint(NSMinX(b) + w * i / 90, NSMinY(b) + h * ridge(l, i / 90.0))];
    [hill lineToPoint:NSMakePoint(NSMaxX(b), NSMinY(b))];
    [hill closePath];
    [mix(t, night[l], day[l]) setFill];
    [hill fill];
    if (l == 0) continue;
    for (int i = 0; i < 13; i++) {                      /* fir trees, in the colour of their hill */
      CGFloat x = (i + 0.5 + 0.35 * sin(i * 5.1 + l)) / 13, size = (l == 1 ? 15 : 24) * (0.75 + 0.4 * fabs(sin(i * 2.7 + l))) * u;
      if (l == 2 && i % 3 == 1) continue;
      NSPoint f = NSMakePoint(NSMinX(b) + x * w, NSMinY(b) + ridge(l, x) * h - 2 * u);
      NSBezierPath *fir = [NSBezierPath bezierPath];
      for (int k = 0; k < 3; k++) {
        CGFloat y0 = f.y + size * 0.28 * k, half = size * (0.34 - 0.08 * k);
        [fir moveToPoint:NSMakePoint(f.x - half, y0)];
        [fir lineToPoint:NSMakePoint(f.x + half, y0)];
        [fir lineToPoint:NSMakePoint(f.x, y0 + size * 0.5)];
        [fir closePath];
      }
      [fir fill];
    }
  }
  for (int i = 0; i < 12; i++) {                        /* fireflies */
    CGFloat x = 0.04 + 0.92 * fmod(i * 0.381966 + 0.13, 1.0), y = 0.10 + 0.24 * fmod(i * 0.618 + 0.4, 1.0);
    NSPoint f = NSMakePoint(NSMinX(b) + x * w, NSMinY(b) + y * h);
    NSColor *c = mix(0, 0xffe58a, 0);
    glow(f, 8 * u, c, 0.55 * (1 - 0.6 * t));
    disc(f, 1.4 * u, [c colorWithAlphaComponent:1 - 0.5 * t]);
  }
  [NSGraphicsContext restoreGraphicsState];
}
static NSFont *rounded(CGFloat size, NSFontWeight weight) {
  NSFont *f = [NSFont systemFontOfSize:size weight:weight];
  NSFontDescriptor *d = [f.fontDescriptor fontDescriptorWithDesign:NSFontDescriptorSystemDesignRounded];
  return d ? [NSFont fontWithDescriptor:d size:size] : f;
}

@interface R3Scene : NSView
@property(nonatomic) CGFloat time;
@end
@implementation R3Scene
- (void)setTime:(CGFloat)t { _time = t; [self setNeedsDisplay:YES]; }
- (BOOL)isAccessibilityElement { return YES; }
- (NSAccessibilityRole)accessibilityRole { return NSAccessibilityStaticTextRole; }
- (id)accessibilityValue { return [NSString stringWithFormat:@"%@, %@", R3_NAME, T(@"Unofficial", @"Non officiel")]; }
- (BOOL)mouseDownCanMoveWindow { return YES; }
- (void)drawRect:(NSRect)dirty {
  (void)dirty;
  NSRect b = self.bounds;
  draw_scene(b, self.time);
  NSShadow *sh = [NSShadow new];
  sh.shadowColor = [NSColor colorWithWhite:0 alpha:0.45];
  sh.shadowBlurRadius = 8;
  sh.shadowOffset = NSMakeSize(0, -1);
  NSDictionary *big = @{NSFontAttributeName: rounded(29, NSFontWeightBold), NSForegroundColorAttributeName: NSColor.whiteColor, NSShadowAttributeName: sh};
  NSSize z = [R3_NAME sizeWithAttributes:big];
  [R3_NAME drawAtPoint:NSMakePoint(NSMidX(b) - z.width / 2, NSMaxY(b) - 84) withAttributes:big];
  NSString *tag = T(@"Unofficial", @"Non officiel");
  NSDictionary *small = @{NSFontAttributeName: rounded(11, NSFontWeightSemibold), NSForegroundColorAttributeName: NSColor.whiteColor};
  z = [tag sizeWithAttributes:small];
  NSRect pill = NSMakeRect(NSMidX(b) - z.width / 2 - 10, NSMaxY(b) - 110, z.width + 20, 20);
  [[NSColor colorWithWhite:0 alpha:0.30] setFill];
  [[NSBezierPath bezierPathWithRoundedRect:pill xRadius:10 yRadius:10] fill];
  [tag drawAtPoint:NSMakePoint(NSMinX(pill) + 10, NSMinY(pill) + (20 - z.height) / 2) withAttributes:small];
}
@end

/* The progress bar: thicker and rounder than the system's. */
@interface R3Bar : NSView
@property(nonatomic) double value;
@end
@implementation R3Bar
- (void)setValue:(double)v { _value = v; [self setNeedsDisplay:YES]; }
- (NSSize)intrinsicContentSize { return NSMakeSize(NSViewNoIntrinsicMetric, 12); }
- (BOOL)isAccessibilityElement { return YES; }
- (NSAccessibilityRole)accessibilityRole { return NSAccessibilityProgressIndicatorRole; }
- (id)accessibilityValue { return @(self.value / 100); }
- (void)drawRect:(NSRect)dirty {
  (void)dirty;
  NSRect b = self.bounds;
  CGFloat rad = b.size.height / 2;
  [[NSColor.labelColor colorWithAlphaComponent:0.10] setFill];
  [[NSBezierPath bezierPathWithRoundedRect:b xRadius:rad yRadius:rad] fill];
  NSRect f = b;
  f.size.width = MAX(b.size.height, b.size.width * self.value / 100);
  NSGradient *g = [[NSGradient alloc] initWithStartingColor:mix(0, 0xf2994a, 0) endingColor:mix(0, 0xf6c453, 0)];
  [g drawInBezierPath:[NSBezierPath bezierPathWithRoundedRect:f xRadius:rad yRadius:rad] angle:0];
}
@end

/* The picture in the Dock and in About. */
static NSImage *dock_icon(void) {
  return [NSImage imageWithSize:NSMakeSize(512, 512) flipped:NO drawingHandler:^BOOL(NSRect r) {
    NSRect b = NSInsetRect(r, 50, 50);
    [NSGraphicsContext saveGraphicsState];
    [[NSBezierPath bezierPathWithRoundedRect:b xRadius:92 yRadius:92] addClip];
    draw_scene(b, 0.55);
    [NSGraphicsContext restoreGraphicsState];
    NSImage *h = [[NSImage imageWithSystemSymbolName:@"hammer.fill" accessibilityDescription:nil]
      imageWithSymbolConfiguration:[NSImageSymbolConfiguration configurationWithPointSize:170 weight:NSFontWeightSemibold]];
    NSImage *white = [NSImage imageWithSize:h.size flipped:NO drawingHandler:^BOOL(NSRect q) {
      [h drawInRect:q];
      [NSColor.whiteColor set];
      NSRectFillUsingOperation(q, NSCompositingOperationSourceAtop);
      return YES;
    }];
    [white drawInRect:NSMakeRect(NSMidX(b) - h.size.width / 2, NSMidY(b) - h.size.height / 2 + 10, h.size.width, h.size.height)];
    return YES;
  }];
}

/* The window's background: the system's window colour, light or dark. */
@interface R3Root : NSView
@end
@implementation R3Root
- (void)drawRect:(NSRect)r {
  (void)r;
  [NSColor.windowBackgroundColor setFill];
  NSRectFill(self.bounds);
}
@end

enum { WIDTH = 600, HEIGHT = 520, SCENE = 180, INSIDE = 520 };
enum { W_WELCOME, W_WORKING, W_DONE, W_ERROR };

@interface R3Controller : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property(strong) NSWindow *win;
@property(strong) NSView *root;
@property(strong) R3Scene *scene;
@property(strong) NSView *page;
@property int winState;
/* welcome */
@property(strong) NSString *notice;
@property(strong) NSTextField *noticeLabel;
@property BOOL both;
@property(strong) NSButton *checkBox;
/* working */
@property(strong) NSTextField *stepCount, *stepTitle, *timeLabel, *percentLabel;
@property(strong) R3Bar *bar;
@property(strong) NSButton *cancelButton;
@property double progress;
@property int stepN, stepTotal;
@property(strong) NSString *stepText;
@property(strong) NSDate *started;
@property(strong) NSTimer *clock;
@property(strong) id activity;
/* done */
@property(strong) NSString *appPath;
@property long long doneBytes;
@property(strong) NSTextField *sizeLabel, *pathLabel;
@property(strong) NSButton *emptyButton;
/* error */
@property(strong) NSTextField *errorTitle, *errorText;
@property(strong) NSButton *detailsButton;
@property(strong) NSScrollView *detailsScroll;
@property(strong) NSTextView *detailsView;
@property(strong) NSMutableString *details;
@property(strong) NSString *logPath;
/* engine */
@property(strong) NSTask *task;
@property(strong) NSPipe *outPipe, *errPipe, *inPipe;
@property(strong) NSMutableData *outBuf, *errBuf;
@property int inFD, readers, exitCode;
@property BOOL taskEnded, cancelling, quitAfter, emptying, sawDone, sawEmptied, sawError, sawCancel;
@property long long freedBytes;
@property(strong) NSString *errCode, *endText, *source;
@property(strong) NSString *autoSource;
@property BOOL autoMode, autoBoth;
@property double autoCancel;
@end

@implementation R3Controller

- (void)say:(NSString *)s {
  if (self.autoMode) { printf("%s\n", s.UTF8String); fflush(stdout); }
}

- (void)makeWindow {
  self.win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, WIDTH, HEIGHT)
    styleMask:(NSWindowStyleMaskFullSizeContentView | NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable)
    backing:NSBackingStoreBuffered defer:NO];
  self.win.releasedWhenClosed = NO;
  self.win.title = R3_NAME;
  self.win.delegate = self;
  self.root = [R3Root new];
  self.win.titlebarAppearsTransparent = YES;         /* the picture goes up to the top edge */
  self.win.titleVisibility = NSWindowTitleHidden;
  self.win.contentView = self.root;
  self.scene = [R3Scene new];
  self.scene.translatesAutoresizingMaskIntoConstraints = NO;
  [self.root addSubview:self.scene];
  [NSLayoutConstraint activateConstraints:@[
    [self.scene.topAnchor constraintEqualToAnchor:self.root.topAnchor], [self.scene.heightAnchor constraintEqualToConstant:SCENE],
    [self.scene.leadingAnchor constraintEqualToAnchor:self.root.leadingAnchor],
    [self.scene.trailingAnchor constraintEqualToAnchor:self.root.trailingAnchor]]];
  [self.win center];
}

- (void)buildMenu {
  NSMenu *bar = [NSMenu new];
  NSMenu *app = [[NSMenu alloc] initWithTitle:R3_NAME];
  [app addItemWithTitle:T(@"About Rayman 3 macOS Builder", @"À propos de Rayman 3 macOS Builder") action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
  [app addItem:[NSMenuItem separatorItem]];
  [app addItemWithTitle:T(@"Quit Rayman 3 macOS Builder", @"Quitter Rayman 3 macOS Builder") action:@selector(terminate:) keyEquivalent:@"q"];
  NSMenuItem *appItem = [[NSMenuItem alloc] initWithTitle:R3_NAME action:nil keyEquivalent:@""];
  appItem.submenu = app;
  [bar addItem:appItem];
  NSMenu *edit = [[NSMenu alloc] initWithTitle:T(@"Edit", @"Édition")];
  [edit addItemWithTitle:T(@"Copy", @"Copier") action:@selector(copy:) keyEquivalent:@"c"];
  [edit addItemWithTitle:T(@"Select All", @"Tout sélectionner") action:@selector(selectAll:) keyEquivalent:@"a"];
  NSMenuItem *editItem = [[NSMenuItem alloc] initWithTitle:T(@"Edit", @"Édition") action:nil keyEquivalent:@""];
  editItem.submenu = edit;
  [bar addItem:editItem];
  NSApp.mainMenu = bar;
}

- (void)showPage:(NSView *)p {
  [self.page removeFromSuperview];
  self.page = p;
  p.translatesAutoresizingMaskIntoConstraints = NO;
  [self.root addSubview:p];
  [NSLayoutConstraint activateConstraints:@[
    [p.centerXAnchor constraintEqualToAnchor:self.root.centerXAnchor],
    [p.centerYAnchor constraintEqualToAnchor:self.root.centerYAnchor constant:SCENE / 2],
    [p.widthAnchor constraintLessThanOrEqualToConstant:INSIDE],
    [p.topAnchor constraintGreaterThanOrEqualToAnchor:self.scene.bottomAnchor constant:14],
    [p.bottomAnchor constraintLessThanOrEqualToAnchor:self.root.bottomAnchor constant:-14]]];
}

/* Welcome */

- (NSView *)welcomePage {
  self.scene.time = 0;
  NSTextField *intro = text_label(T(@"Turn your own GOG copy of the game into a real Mac app.",
    @"Transformez votre propre copie GOG du jeu en une vraie app Mac."), 15, NSFontWeightMedium, NSColor.labelColor);

  R3DropView *drop = [[R3DropView alloc] initWithFrame:NSZeroRect];
  NSString *dropText = T(@"Drop the installer or the game folder here", @"Déposez ici le programme d’installation ou le dossier du jeu");
  NSString *chosen = self.source.lastPathComponent;
  drop.accessibilityLabel = chosen ? [NSString stringWithFormat:@"%@. %@", chosen, dropText] : dropText;
  drop.onDrop = ^(NSString *p) { [self sourceChosen:p]; };
  drop.translatesAutoresizingMaskIntoConstraints = NO;
  NSTextField *name = text_label(chosen ?: dropText, 13, chosen ? NSFontWeightSemibold : NSFontWeightRegular, NSColor.labelColor);
  if (chosen) {
    name.maximumNumberOfLines = 1;
    name.lineBreakMode = NSLineBreakByTruncatingMiddle;
    [name.widthAnchor constraintLessThanOrEqualToConstant:470].active = YES;
  }
  NSButton *choose = [NSButton buttonWithTitle:chosen ? T(@"Choose another…", @"Choisir un autre…") : T(@"Choose…", @"Choisir…")
    target:self action:@selector(choose:)];
  NSStackView *inner = stack(@[chosen ? symbol(@"checkmark.circle.fill", 30, NSColor.systemGreenColor)
    : symbol(@"arrow.down.doc", 30, mix(0, 0xf2994a, 0)), name, choose], NSUserInterfaceLayoutOrientationVertical, 8);
  [drop addSubview:inner];
  [NSLayoutConstraint activateConstraints:@[
    [drop.widthAnchor constraintEqualToConstant:INSIDE], [drop.heightAnchor constraintEqualToConstant:128],
    [inner.centerXAnchor constraintEqualToAnchor:drop.centerXAnchor],
    [inner.centerYAnchor constraintEqualToAnchor:drop.centerYAnchor]]];

  /* One line below: where to find the installer, or what has just happened. */
  self.noticeLabel = text_label(self.notice.length ? self.notice
    : T(@"Where to find it: gog.com › your library › Rayman 3 › offline installer",
        @"Où le trouver\u00a0: gog.com › votre bibliothèque › Rayman 3 › programme d’installation hors ligne"),
    11, self.notice.length ? NSFontWeightSemibold : NSFontWeightRegular, NSColor.secondaryLabelColor);

  /* The engine builds for the chip it runs on; the box adds the other one. */
#if defined(__arm64__)
  NSString *chip = T(@"By default: Macs with Apple silicon only", @"Par défaut\u00a0: Mac avec puce Apple uniquement");
  NSString *other = T(@"Make it compatible with Intel Macs too", @"Rendre l’app compatible aussi avec les Mac Intel");
#else
  NSString *chip = T(@"By default: Intel Macs only", @"Par défaut\u00a0: Mac Intel uniquement");
  NSString *other = T(@"Make it compatible with Apple silicon too", @"Rendre l’app compatible aussi avec les puces Apple");
#endif
  self.checkBox = [NSButton checkboxWithTitle:other target:self action:@selector(toggleBoth:)];
  self.checkBox.state = self.both ? NSControlStateValueOn : NSControlStateValueOff;
  self.checkBox.accessibilityHelp = chip;
  NSStackView *under = stack(@[text_label(chip, 11, NSFontWeightRegular, NSColor.secondaryLabelColor)], NSUserInterfaceLayoutOrientationVertical, 0);
  under.edgeInsets = NSEdgeInsetsMake(0, 20, 0, 0);         /* below the words, not below the box */
  NSStackView *option = stack(@[self.checkBox, under],
    NSUserInterfaceLayoutOrientationVertical, 3);
  option.alignment = NSLayoutAttributeLeading;
  option.edgeInsets = NSEdgeInsetsMake(0, 2, 0, 0);
  NSButton *build = main_button(T(@"Create the app", @"Créer l’app"), self, @selector(startBuild:));
  if (!chosen) {
    build.enabled = NO;
    build.bezelColor = nil;
    build.keyEquivalent = @"";
    choose.keyEquivalent = @"\r";
  }
  NSStackView *bottom = [NSStackView stackViewWithViews:@[]];
  [bottom addView:option inGravity:NSStackViewGravityLeading];
  [bottom addView:build inGravity:NSStackViewGravityTrailing];
  [bottom.widthAnchor constraintEqualToConstant:INSIDE].active = YES;

  NSStackView *s = stack(@[intro, drop, self.noticeLabel, bottom], NSUserInterfaceLayoutOrientationVertical, 14);
  [s setCustomSpacing:9 afterView:drop];
  [s setCustomSpacing:22 afterView:self.noticeLabel];
  return s;
}

/* Working */

- (NSView *)workingPage {
  self.stepCount = text_label(@"", 12, NSFontWeightMedium, NSColor.secondaryLabelColor);
  self.stepTitle = text_label(@"", 18, NSFontWeightSemibold, NSColor.labelColor);
  self.stepTitle.font = rounded(18, NSFontWeightSemibold);
  self.bar = [R3Bar new];
  self.bar.accessibilityLabel = T(@"Progress", @"Progression");
  self.bar.translatesAutoresizingMaskIntoConstraints = NO;
  [self.bar.widthAnchor constraintEqualToConstant:INSIDE - 40].active = YES;
  self.timeLabel = text_label(@"", 12, NSFontWeightRegular, NSColor.secondaryLabelColor);
  self.percentLabel = text_label(@"", 12, NSFontWeightSemibold, NSColor.secondaryLabelColor);
  self.timeLabel.font = [NSFont monospacedDigitSystemFontOfSize:12 weight:NSFontWeightRegular];
  self.percentLabel.font = [NSFont monospacedDigitSystemFontOfSize:12 weight:NSFontWeightSemibold];
  NSStackView *numbers = [NSStackView stackViewWithViews:@[]];
  [numbers addView:self.timeLabel inGravity:NSStackViewGravityLeading];
  [numbers addView:self.percentLabel inGravity:NSStackViewGravityTrailing];
  [numbers.widthAnchor constraintEqualToConstant:INSIDE - 40].active = YES;
  NSTextField *note = text_label(T(@"You can do something else meanwhile. Your Mac stays awake until the end.",
    @"Vous pouvez faire autre chose en attendant. Votre Mac reste éveillé jusqu’à la fin."), 12, NSFontWeightRegular, NSColor.secondaryLabelColor);
  self.cancelButton = [NSButton buttonWithTitle:T(@"Cancel", @"Annuler") target:self action:@selector(cancel:)];
  self.cancelButton.controlSize = NSControlSizeLarge;
  self.cancelButton.keyEquivalent = @"\x1b";
  NSStackView *s = stack(@[self.stepCount, self.stepTitle, self.bar, numbers, note, self.cancelButton],
    NSUserInterfaceLayoutOrientationVertical, 12);
  [s setCustomSpacing:4 afterView:self.stepCount];
  [s setCustomSpacing:22 afterView:self.stepTitle];
  [s setCustomSpacing:8 afterView:self.bar];
  [s setCustomSpacing:26 afterView:numbers];
  [s setCustomSpacing:20 afterView:note];
  return s;
}

- (void)updateWorking {
  self.stepCount.stringValue = self.stepTotal > 0
    ? [NSString stringWithFormat:T(@"Step %d of %d", @"Étape %d sur %d"), self.stepN, self.stepTotal] : @"";
  self.stepTitle.stringValue = self.stepText ?: T(@"Starting…", @"Démarrage…");
  self.bar.value = self.progress;
  self.scene.time = self.progress / 100;
  self.percentLabel.stringValue = [NSString stringWithFormat:french ? @"%.0f\u00a0%%" : @"%.0f%%", self.progress];
  self.timeLabel.stringValue = [NSString stringWithFormat:T(@"Time so far: %@", @"Temps écoulé\u00a0: %@"),
    clock_text(-[self.started timeIntervalSinceNow])];
  self.cancelButton.enabled = !self.cancelling;
  self.cancelButton.title = self.cancelling ? T(@"Stopping…", @"Arrêt en cours…") : T(@"Cancel", @"Annuler");
}

/* Done */

- (NSView *)donePage {
  self.scene.time = 1;
  NSTextField *title = text_label(T(@"Rayman 3 is ready.", @"Rayman 3 est prêt."), 24, NSFontWeightBold, NSColor.labelColor);
  title.font = rounded(24, NSFontWeightBold);
  self.pathLabel = text_label([self.appPath stringByAbbreviatingWithTildeInPath], 12, NSFontWeightRegular, NSColor.secondaryLabelColor);
  NSButton *open = main_button(T(@"Open Rayman 3", @"Ouvrir Rayman 3"), self, @selector(openApp:));
  NSButton *show = [NSButton buttonWithTitle:T(@"Show in Finder", @"Afficher dans le Finder") target:self action:@selector(showInFinder:)];
  show.controlSize = NSControlSizeLarge;
  NSStackView *row = stack(@[open, show], NSUserInterfaceLayoutOrientationHorizontal, 10);
  NSString *size = fmt_bytes(self.doneBytes);
  self.sizeLabel = text_label(self.freedBytes > 0
    ? [NSString stringWithFormat:T(@"%@ freed.", @"%@ libérés."), fmt_bytes(self.freedBytes)]
    : [NSString stringWithFormat:T(@"The work folder takes up %@.", @"Le dossier de travail occupe %@."), size],
    12, NSFontWeightRegular, NSColor.secondaryLabelColor);
  self.emptyButton = [NSButton buttonWithTitle:T(@"Empty the work folder", @"Vider le dossier de travail") target:self action:@selector(emptyCache:)];
  self.emptyButton.enabled = self.freedBytes == 0;
  self.emptyButton.controlSize = NSControlSizeSmall;
  NSStackView *space = stack(@[self.sizeLabel, self.emptyButton], NSUserInterfaceLayoutOrientationHorizontal, 10);
  NSStackView *s = stack(@[symbol(@"checkmark.circle.fill", 44, NSColor.systemGreenColor), title, self.pathLabel, row, space],
    NSUserInterfaceLayoutOrientationVertical, 10);
  [s setCustomSpacing:4 afterView:title];
  [s setCustomSpacing:22 afterView:self.pathLabel];
  [s setCustomSpacing:34 afterView:row];
  return s;
}

/* Error */

- (NSView *)errorPage {
  self.errorTitle = text_label(@"", 20, NSFontWeightSemibold, NSColor.labelColor);
  self.errorTitle.font = rounded(20, NSFontWeightSemibold);
  self.errorText = text_label(@"", 13, NSFontWeightRegular, NSColor.labelColor);
  self.detailsButton = [NSButton buttonWithTitle:T(@"Show details", @"Afficher les détails") target:self action:@selector(toggleDetails:)];
  NSButton *copy = [NSButton buttonWithTitle:T(@"Copy details", @"Copier les détails") target:self action:@selector(copyDetails:)];
  NSButton *again = main_button(T(@"Try again", @"Réessayer"), self, @selector(tryAgain:));
  self.detailsButton.controlSize = copy.controlSize = NSControlSizeLarge;
  NSStackView *row = stack(@[self.detailsButton, copy, again], NSUserInterfaceLayoutOrientationHorizontal, 10);

  NSScrollView *sc = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, INSIDE, 120)];
  sc.hasVerticalScroller = YES;
  sc.translatesAutoresizingMaskIntoConstraints = NO;
  NSTextView *tv = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, INSIDE, 120)];
  tv.editable = NO;
  tv.selectable = YES;
  tv.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
  tv.textColor = NSColor.secondaryLabelColor;
  tv.verticallyResizable = YES;
  tv.horizontallyResizable = NO;
  tv.autoresizingMask = NSViewWidthSizable;
  tv.textContainer.containerSize = NSMakeSize(INSIDE, CGFLOAT_MAX);
  tv.textContainer.widthTracksTextView = YES;
  sc.documentView = tv;
  self.detailsView = tv;
  self.detailsScroll = sc;
  [sc.widthAnchor constraintEqualToConstant:INSIDE].active = YES;
  [sc.heightAnchor constraintEqualToConstant:120].active = YES;
  sc.hidden = YES;

  NSStackView *s = stack(@[symbol(@"exclamationmark.triangle.fill", 32, NSColor.systemOrangeColor), self.errorTitle,
    self.errorText, row, sc], NSUserInterfaceLayoutOrientationVertical, 12);
  return s;
}

/* Changing the state */

- (void)showWelcome {
  self.winState = W_WELCOME;
  [self showPage:[self welcomePage]];
  self.win.title = R3_NAME;
}

- (void)showWorking {
  self.winState = W_WORKING;
  self.clock = self.clock ?: [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer *t) {
    (void)t;
    if (self.winState == W_WORKING) [self updateWorking];
  }];
  [self showPage:[self workingPage]];
  [self updateWorking];
}

- (void)showDone {
  self.winState = W_DONE;
  [self showPage:[self donePage]];
}

- (void)showError:(NSString *)title text:(NSString *)text log:(NSString *)log {
  self.winState = W_ERROR;
  [self showPage:[self errorPage]];
  self.errorTitle.stringValue = title;
  self.errorText.stringValue = text;
  NSMutableString *all = [self.details mutableCopy] ?: [NSMutableString new];
  NSString *logText = log.length ? [NSString stringWithContentsOfFile:[log stringByExpandingTildeInPath]
    encoding:NSUTF8StringEncoding error:NULL] : nil;
  if (logText.length) [all appendFormat:@"\n%@\n", logText];
  self.detailsView.string = all;
  [self.detailsView scrollRangeToVisible:NSMakeRange(all.length, 0)];
  [self say:[NSString stringWithFormat:@"error %@ %@", self.errCode ?: @"-", text]];
}

/* Engine messages */

- (void)handleLine:(NSString *)line {
  [self.details appendFormat:@"%@\n", line];
  NSArray *f = [line componentsSeparatedByString:@"\t"];
  NSString *k = f[0];
  NSUInteger n = f.count;
  if ([k isEqualToString:@"STEP"] && n >= 4) {
    self.stepN = [f[1] intValue];
    self.stepTotal = [f[2] intValue];
    self.stepText = join_from(f, 4, n);
    [self say:[NSString stringWithFormat:@"working %d/%d %@ | %@", self.stepN, self.stepTotal, f[3], self.stepText]];
    if (self.winState != W_WORKING) [self showWorking]; else [self updateWorking];
  } else if ([k isEqualToString:@"PROGRESS"] && n >= 2) {
    self.progress = MIN(100, MAX(0, [f[1] doubleValue]));
    if (self.winState == W_WORKING) [self updateWorking];
  } else if ([k isEqualToString:@"ASK"] && n >= 3) {
    [self askText:join_from(f, 2, n)];
  } else if ([k isEqualToString:@"DONE"] && n >= 3) {
    self.sawDone = YES;
    self.appPath = join_from(f, 1, n - 1);
    self.doneBytes = [f[n - 1] longLongValue];
    [self say:[NSString stringWithFormat:@"done %@ %lld", self.appPath, self.doneBytes]];
  } else if ([k isEqualToString:@"EMPTIED"] && n >= 2) {
    self.sawEmptied = YES;
    self.freedBytes = [f[1] longLongValue];
  } else if ([k isEqualToString:@"ERROR"] && n >= 3) {
    self.sawError = YES;
    self.errCode = f[1];
    self.logPath = n >= 4 ? f[n - 1] : nil;
    self.endText = join_from(f, 2, self.logPath ? n - 1 : n);
  } else if ([k isEqualToString:@"CANCELLED"]) {
    self.sawCancel = YES;
    self.endText = join_from(f, 1, n);
  }
}

- (NSArray<NSString *> *)takeLinesFrom:(NSMutableData *)buf {
  NSMutableArray *out = [NSMutableArray array];
  const char *b = buf.bytes;
  NSUInteger start = 0, n = buf.length;
  for (NSUInteger i = 0; i < n; i++) {
    if (b[i] != '\n') continue;
    NSUInteger end = i;
    if (end > start && b[end - 1] == '\r') end--;
    /* A newline byte never sits inside a UTF-8 character, so the line can be decoded whole. */
    NSString *s = [[NSString alloc] initWithBytes:b + start length:end - start encoding:NSUTF8StringEncoding];
    [out addObject:s ?: @"(?)"];
    start = i + 1;
  }
  [buf replaceBytesInRange:NSMakeRange(0, start) withBytes:NULL length:0];
  return out;
}

- (void)gotData:(NSData *)d err:(BOOL)err {
  NSMutableData *buf = err ? self.errBuf : self.outBuf;
  [buf appendData:d];
  for (NSString *line in [self takeLinesFrom:buf]) {
    if (err) [self.details appendFormat:@"! %@\n", line];
    else [self handleLine:line];
  }
}

- (void)readerEnded:(BOOL)err {
  NSMutableData *buf = err ? self.errBuf : self.outBuf;
  if (buf.length) {
    NSString *s = [[NSString alloc] initWithData:buf encoding:NSUTF8StringEncoding];
    [buf setLength:0];
    if (!err && s) [self handleLine:s];
  }
  self.readers--;
  [self maybeFinish];
}

/* Runs on a background thread: blocking reads, the bytes go to the main thread at once, so stderr never blocks. */
- (void)readFD:(int)fd err:(BOOL)err {
  char buf[65536];
  for (;;) {
    ssize_t n = read(fd, buf, sizeof buf);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    NSData *d = [NSData dataWithBytes:buf length:(NSUInteger)n];
    dispatch_async(dispatch_get_main_queue(), ^{ [self gotData:d err:err]; });
  }
  dispatch_async(dispatch_get_main_queue(), ^{ [self readerEnded:err]; });
}

- (void)taskEnded:(int)status {
  self.taskEnded = YES;
  self.exitCode = status;
  [self maybeFinish];
}

- (void)maybeFinish {
  if (!self.taskEnded || self.readers > 0 || !self.task) return;
  self.task = nil;
  [self.clock invalidate];
  self.clock = nil;
  if (self.activity) [[NSProcessInfo processInfo] endActivity:self.activity];
  self.activity = nil;
  [self.inPipe.fileHandleForWriting closeAndReturnError:NULL];
  BOOL emptied = self.emptying;
  self.emptying = NO;
  if (emptied) {
    if (self.sawEmptied) {
      if (self.autoMode) printf("emptied %lld\n", self.freedBytes);
      [self showDone];
    } else {
      [self showError:T(@"The work folder was not emptied.", @"Le dossier de travail n’a pas été vidé.")
        text:self.endText ?: T(@"The builder stopped without saying what happened.", @"Le programme s’est arrêté sans dire ce qui s’est passé.")
        log:self.logPath];
    }
  } else if (self.sawDone && self.exitCode == 0) {
    [self showDone];
  } else if (self.sawError) {
    [self showError:T(@"The app was not made.", @"L’app n’a pas été créée.") text:self.endText log:self.logPath];
  } else if (self.sawCancel || self.cancelling) {
    self.notice = self.endText.length ? self.endText : T(@"Cancelled. Nothing was changed.", @"Annulé. Rien n’a été modifié.");
    [self say:[NSString stringWithFormat:@"cancelled %@", self.notice]];
    [self showWelcome];
  } else {
    NSString *t = T(@"The builder stopped without saying what happened. Nothing was made.",
      @"Le programme s’est arrêté sans dire ce qui s’est passé. Rien n’a été créé.");
    [self showError:T(@"The app was not made.", @"L’app n’a pas été créée.") text:t log:self.logPath];
  }
  if (self.autoMode) {
    [self say:[NSString stringWithFormat:@"exit %d", self.exitCode]];
    exit(self.exitCode);
  }
  if (self.quitAfter) [NSApp terminate:nil];
}

- (void)launch:(NSArray *)args {
  NSDictionary *env0 = [NSProcessInfo processInfo].environment;
  NSString *root = env0[@"R3_BUILDER_ROOT"];
  NSString *engine = env0[@"R3_BUILDER_ENGINE"] ?: (root ? [root stringByAppendingPathComponent:@"builder/build.py"] : nil);
  NSMutableDictionary *env = [env0 mutableCopy];
  env[@"R3_BUILDER_LANG"] = french ? @"fr" : @"en";
  self.details = [NSMutableString new];
  self.outBuf = [NSMutableData new];
  self.errBuf = [NSMutableData new];
  self.taskEnded = self.cancelling = self.sawDone = self.sawEmptied = self.sawError = self.sawCancel = NO;
  self.endText = self.errCode = self.logPath = nil;
  self.freedBytes = 0;
  self.progress = 0;
  self.stepN = self.stepTotal = 0;
  self.stepText = nil;
  self.started = [NSDate date];
  self.readers = 2;

  NSTask *t = [NSTask new];
  t.executableURL = [NSURL fileURLWithPath:@"/usr/bin/python3"];
  t.arguments = engine ? [@[@"-I", engine] arrayByAddingObjectsFromArray:args] : @[];
  t.environment = env;
  self.outPipe = [NSPipe pipe];
  self.errPipe = [NSPipe pipe];
  self.inPipe = [NSPipe pipe];
  t.standardOutput = self.outPipe;
  t.standardError = self.errPipe;
  t.standardInput = self.inPipe;
  t.terminationHandler = ^(NSTask *x) {
    int st = x.terminationStatus;
    dispatch_async(dispatch_get_main_queue(), ^{ [self taskEnded:st]; });
  };
  NSError *err = nil;
  if (!engine) err = [NSError errorWithDomain:R3_NAME code:1 userInfo:@{NSLocalizedDescriptionKey: @"R3_BUILDER_ROOT is not set"}];
  if (err || ![t launchAndReturnError:&err]) {
    self.readers = 0;
    self.taskEnded = YES;
    self.exitCode = 1;
    self.sawError = YES;
    self.endText = T(@"The builder could not be started. Nothing was made.",
      @"Le programme n’a pas pu démarrer. Rien n’a été créé.");
    self.task = nil;
    [self.details appendFormat:@"%@\n", err.localizedDescription ?: @""];
    if (!self.emptying) [self showError:T(@"The app was not made.", @"L’app n’a pas été créée.") text:self.endText log:nil];
    else [self showError:T(@"The work folder was not emptied.", @"Le dossier de travail n’a pas été vidé.") text:self.endText log:nil];
    self.emptying = NO;
    return;
  }
  self.task = t;
  self.inFD = self.inPipe.fileHandleForWriting.fileDescriptor;
  [self.outPipe.fileHandleForWriting closeAndReturnError:NULL];
  [self.errPipe.fileHandleForWriting closeAndReturnError:NULL];
  [self.inPipe.fileHandleForReading closeAndReturnError:NULL];
  int outFD = self.outPipe.fileHandleForReading.fileDescriptor;
  int errFD = self.errPipe.fileHandleForReading.fileDescriptor;
  [NSThread detachNewThreadWithBlock:^{ [self readFD:outFD err:NO]; }];
  [NSThread detachNewThreadWithBlock:^{ [self readFD:errFD err:YES]; }];
  self.activity = [[NSProcessInfo processInfo] beginActivityWithOptions:NSActivityIdleSystemSleepDisabled
    reason:@"Building the game app"];
  [self showWorking];
}

/* Answers ASK: "ok" to try again, "cancel" to stop. */
- (void)answer:(const char *)s {
  if (self.inFD > 0) write(self.inFD, s, strlen(s));
}

- (void)askText:(NSString *)t {
  if (self.autoMode) {
    [self say:[NSString stringWithFormat:@"ask %@ (answered cancel)", t]];
    [self answer:"cancel\n"];
    return;
  }
  NSAlert *a = [NSAlert new];
  a.messageText = t;
  [a addButtonWithTitle:T(@"Try again", @"Réessayer")];
  [a addButtonWithTitle:T(@"Cancel", @"Annuler")];
  [a beginSheetModalForWindow:self.win completionHandler:^(NSModalResponse r) {
    [self answer:r == NSAlertFirstButtonReturn ? "ok\n" : "cancel\n"];
  }];
}

- (void)startWork:(NSArray *)args {
  [self launch:args];
}

- (void)sourceChosen:(NSString *)path {
  if (!acceptable_source(path)) {
    self.notice = T(@"That is neither an installer (.exe) nor a folder.", @"Ce n’est ni un programme d’installation (.exe) ni un dossier.");
    [self showWelcome];
    return;
  }
  self.notice = nil;
  self.source = path;
  [self showWelcome];                 /* nothing starts yet: the player may still look at the options */
}

- (void)startBuild:(id)sender {
  (void)sender;
  if (self.task || !self.source) return;
  self.notice = nil;
  self.cancelling = NO;
  NSMutableArray *args = [NSMutableArray arrayWithObject:@"--machine"];
  if (self.both) [args addObject:@"--both-chips"];
  [args addObject:self.source];
  [self startWork:args];
}

/* Actions */

- (void)toggleBoth:(id)sender { self.both = [sender state] == NSControlStateValueOn; }

- (void)choose:(id)sender {
  (void)sender;
  NSOpenPanel *p = [NSOpenPanel openPanel];
  p.canChooseFiles = YES;
  p.canChooseDirectories = YES;
  p.allowsMultipleSelection = NO;
  p.prompt = T(@"Choose", @"Choisir");
  p.message = T(@"Choose the installer (.exe) or the game folder", @"Choisissez le programme d’installation (.exe) ou le dossier du jeu");
  [p beginSheetModalForWindow:self.win completionHandler:^(NSModalResponse r) {
    if (r == NSModalResponseOK && p.URL.path) [self sourceChosen:p.URL.path];
  }];
}

- (void)cancel:(id)sender {
  (void)sender;
  if (!self.task || self.cancelling) return;
  self.cancelling = YES;
  [self say:@"cancel requested"];
  [self.task terminate];
  if (self.winState == W_WORKING) [self updateWorking];
}

- (void)openApp:(id)sender {
  (void)sender;
  [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:self.appPath]];
}

- (void)showInFinder:(id)sender {
  (void)sender;
  [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[[NSURL fileURLWithPath:self.appPath]]];
}

- (void)emptyCache:(id)sender {
  (void)sender;
  if (self.task) return;
  self.emptying = YES;
  self.stepText = T(@"Emptying the work folder…", @"Vidage du dossier de travail…");
  [self startWork:@[@"--machine", @"--empty-cache"]];
}

- (void)toggleDetails:(id)sender {
  (void)sender;
  self.detailsScroll.hidden = !self.detailsScroll.hidden;
  self.detailsButton.title = self.detailsScroll.hidden ? T(@"Show details", @"Afficher les détails") : T(@"Hide details", @"Masquer les détails");
}

- (void)copyDetails:(id)sender {
  (void)sender;
  NSPasteboard *pb = [NSPasteboard generalPasteboard];
  [pb clearContents];
  [pb setString:self.detailsView.string ?: @"" forType:NSPasteboardTypeString];
}

- (void)tryAgain:(id)sender {
  (void)sender;
  self.notice = nil;
  [self showWelcome];
}

/* Closing or quitting while working: ask first, then cancel, wait, and quit. */
- (void)confirmStop {
  if (self.quitAfter) return;
  NSAlert *a = [NSAlert new];
  a.messageText = T(@"Stop building and quit?", @"Arrêter la création et quitter\u00a0?");
  a.informativeText = T(@"The build is cancelled. The app that is already in place stays as it is.",
    @"La création est annulée. L’app déjà en place reste telle quelle.");
  [a addButtonWithTitle:T(@"Stop and Quit", @"Arrêter et quitter")];
  [a addButtonWithTitle:T(@"Keep Building", @"Continuer la création")];
  [a beginSheetModalForWindow:self.win completionHandler:^(NSModalResponse r) {
    if (r != NSAlertFirstButtonReturn) return;
    self.quitAfter = YES;
    if (!self.task) [NSApp terminate:nil];
    else [self cancel:nil];
  }];
}

- (BOOL)windowShouldClose:(NSWindow *)sender {
  (void)sender;
  if (!self.task) return YES;
  [self confirmStop];
  return NO;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
  (void)sender;
  if (!self.task) return NSTerminateNow;
  [self confirmStop];
  return NSTerminateCancel;
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender {
  (void)sender;
  return YES;
}

- (void)applicationDidFinishLaunching:(NSNotification *)n {
  (void)n;
  if (!self.autoMode) NSApp.applicationIconImage = dock_icon();
  [self buildMenu];
  [self makeWindow];
  [self showWelcome];
  if (self.autoMode) {
    self.both = self.autoBoth;
    self.source = self.autoSource;
    [self startBuild:nil];
    if (self.autoCancel > 0) {
      [NSTimer scheduledTimerWithTimeInterval:self.autoCancel repeats:NO block:^(NSTimer *t) {
        (void)t;
        [self cancel:nil];
      }];
    }
  } else {
    [self.win makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];   /* started from Terminal, it would stay behind it */
  }
}

@end

/* Test hook: every state, both languages, light and dark, to PNG files, and one sheet with them all. */
static NSBitmapImageRep *snapshot(NSView *v) {
  NSBitmapImageRep *rep = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
  [v cacheDisplayInRect:v.bounds toBitmapImageRep:rep];
  return rep;
}

static void show_sample(R3Controller *c, int which) {
  c.progress = 40;
  c.stepN = 3;
  c.stepTotal = 7;
  c.stepText = T(@"Translating the game code. This takes a few minutes.", @"Traduction du code du jeu. Cela prend quelques minutes.");
  c.started = [NSDate dateWithTimeIntervalSinceNow:-42];
  c.appPath = [NSHomeDirectory() stringByAppendingPathComponent:@"Applications/Rayman 3.app"];
  c.doneBytes = 3400000000LL;
  c.details = [NSMutableString stringWithString:T(@"STEP\t3\t7\ttranslate\tTranslating the game code.\n",
    @"STEP\t3\t7\ttranslate\tTraduction du code du jeu.\n")];
  switch (which) {
    case 0: c.notice = nil; [c showWelcome]; break;
    case 6:                      /* the installer is chosen: it must wait for the button */
      [c sourceChosen:@"/private/tmp"];
      if (c.task || c.winState != W_WELCOME) { fprintf(stderr, "the build started by itself\n"); exit(1); }
      c.source = @"/x/setup_rayman_3_-_hoodlum_havoc_1.0.0_(22189).exe";
      [c showWelcome];
      break;
    case 1: [c showWorking]; break;
    case 2: [c showDone]; break;
    case 3:
      [c showError:T(@"The app was not made.", @"L’app n’a pas été créée.")
        text:T(@"The game files are not the ones this builder knows. Nothing was made. Check the installer and try again.",
          @"Les fichiers du jeu ne sont pas ceux que ce programme connaît. Rien n’a été créé. Vérifiez le programme d’installation et réessayez.")
        log:nil];
      break;
    case 5:
      show_sample(c, 3);
      c.details = [NSMutableString new];
      for (int i = 1; i <= 40; i++) [c.details appendFormat:@"%02d  clang -arch arm64 -O2 -c part_%02d.c  a line of the log that is long enough to need a second line here\n", i, i];
      c.detailsView.string = c.details;
      [c toggleDetails:nil];
      break;
    default:
      c.notice = T(@"Cancelled. Nothing was changed.", @"Annulé. Rien n’a été modifié.");
      [c showWelcome];
  }
}

static int run_shot(NSString *dir) {
  NSArray *states = @[@"welcome", @"working", @"done", @"error", @"cancelled", @"details", @"chosen"];
  NSArray *names = @[@"Welcome", @"Working", @"Done", @"Error", @"Cancelled", @"Details", @"Chosen"];
  NSMutableArray *tiles = [NSMutableArray array];
  NSMutableArray *labels = [NSMutableArray array];
  for (int f = 0; f < 2; f++) for (int d = 0; d < 2; d++) {
    french = f;
    for (int s = 0; s < 7; s++) {
      R3Controller *c = [R3Controller new];
      [c makeWindow];
      c.win.appearance = [NSAppearance appearanceNamed:d ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
      show_sample(c, s);
      [c.root layoutSubtreeIfNeeded];
      NSBitmapImageRep *rep = snapshot(c.root);
      NSString *file = [dir stringByAppendingPathComponent:
        [NSString stringWithFormat:@"%@-%@-%@.png", f ? @"fr" : @"en", d ? @"dark" : @"light", states[s]]];
      [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:file atomically:YES];
      [tiles addObject:[[NSImage alloc] initWithData:[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}]]];
      [labels addObject:[NSString stringWithFormat:@"%@ · %@ · %@", f ? @"Français" : @"English", d ? @"dark" : @"light", names[s]]];
    }
  }
  /* The sheet: rows English light, English dark, French light, French dark; columns the seven states. */
  int gap = 24, label = 26, w = 7 * WIDTH + 8 * gap, h = 4 * (HEIGHT + label + gap) + gap;
  NSBitmapImageRep *sheet = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h
    bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
  NSGraphicsContext *g = [NSGraphicsContext graphicsContextWithBitmapImageRep:sheet];
  [NSGraphicsContext saveGraphicsState];
  [NSGraphicsContext setCurrentContext:g];
  [[NSColor colorWithCalibratedWhite:0.5 alpha:1] setFill];
  NSRectFill(NSMakeRect(0, 0, w, h));
  NSDictionary *attr = @{NSFontAttributeName: [NSFont systemFontOfSize:14 weight:NSFontWeightSemibold],
    NSForegroundColorAttributeName: [NSColor whiteColor]};
  for (int i = 0; i < 28; i++) {
    int row = i / 7, col = i % 7;
    CGFloat x = gap + col * (WIDTH + gap);
    CGFloat yTop = h - gap - row * (HEIGHT + label + gap);
    [(NSString *)labels[i] drawAtPoint:NSMakePoint(x, yTop - label + 4) withAttributes:attr];
    [(NSImage *)tiles[i] drawInRect:NSMakeRect(x, yTop - label - HEIGHT, WIDTH, HEIGHT)];
  }
  [NSGraphicsContext restoreGraphicsState];
  [[[[NSBitmapImageRep alloc] initWithData:dock_icon().TIFFRepresentation] representationUsingType:NSBitmapImageFileTypePNG properties:@{}]
    writeToFile:[dir stringByAppendingPathComponent:@"icon.png"] atomically:YES];
  NSData *png = [sheet representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
  [png writeToFile:[dir stringByAppendingPathComponent:@"sheet.png"] atomically:YES];
  return 0;
}

int main(int argc, const char *argv[]) {
  (void)argc; (void)argv;
  @autoreleasepool {
    signal(SIGPIPE, SIG_IGN);
    french = pick_french();
    NSApplication *app = [NSApplication sharedApplication];
    const char *shot = getenv("R3_BUILDER_SHOT");
    if (shot) {
      int code = run_shot([NSString stringWithUTF8String:shot]);
      return code;
    }
    R3Controller *c = [R3Controller new];
    const char *auto_env = getenv("R3_BUILDER_AUTO");
    if (auto_env) {
      NSArray *parts = [[NSString stringWithUTF8String:auto_env] componentsSeparatedByString:@";"];
      c.autoMode = YES;
      c.autoSource = parts[0];
      for (NSUInteger i = 1; i < parts.count; i++) {
        NSString *o = parts[i];
        if ([o isEqualToString:@"both"]) c.autoBoth = YES;
        else if ([o hasPrefix:@"cancel-after="]) c.autoCancel = [[o substringFromIndex:13] doubleValue];
      }
      [app setActivationPolicy:NSApplicationActivationPolicyProhibited];
    }
    app.delegate = c;
    [app run];
  }
  return 0;
}
