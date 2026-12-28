/* The GameController half of DirectInput: one controller, read into the XInput-shaped state. */
#import <GameController/GameController.h>
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <strings.h>
#include "dinput.h"
#include "mac.h"

static int pressed(GCControllerButtonInput *b) { return b && b.isPressed; }
static i16 axis16(float v) {
  long n = lroundf(v * 32767.0f); if (n < -32768) n = -32768; if (n > 32767) n = 32767; return (i16)n;
}
static int contains(NSString *s, const char *word) {
  if (!s) return 0;
  return [s rangeOfString:[NSString stringWithUTF8String:word] options:NSCaseInsensitiveSearch].location != NSNotFound;
}
/* Is this letter printed on the button? The name may be "A", "A Button" or "Bouton A"; the symbol is "a.circle". */
static int labelled(GCControllerButtonInput *b, NSString *letter) {
  if ([b.sfSymbolsName hasPrefix:[letter stringByAppendingString:@"."]]) return 1;
  for (NSString *w in [b.localizedName.lowercaseString componentsSeparatedByString:@" "]) if ([w isEqualToString:letter]) return 1;
  return 0;
}
static const char *str(NSString *s) { return s ? s.UTF8String : "(none)"; }
static void tell_mapping(GCController *c, GCExtendedGamepad *g, int swap) {
  NSString *la = g.buttonA.localizedName, *lb = g.buttonB.localizedName, *lx = g.buttonX.localizedName, *ly = g.buttonY.localizedName;
  fprintf(stderr, "pad: vendor=\"%s\" product=\"%s\"; by place: A=buttonA B=buttonB X=buttonX Y=buttonY; labels: A=\"%s\" B=\"%s\" X=\"%s\" Y=\"%s\"; %s\n",
          str(c.vendorName), str(c.productCategory), str(la), str(lb), str(lx), str(ly),
          swap ? "using place (A/B and X/Y swapped from the framework's by-name buttons)" : "using place");
}
int pk_pad_nintendo;
int pk_pad_read(PkPadState *out) {
  memset(out, 0, sizeof *out);
  GCController *c = nil;
  for (GCController *x in [GCController controllers]) if (x.extendedGamepad) { c = x; break; }
  if (!c) { pk_pad_nintendo = 0; return 0; }
  GCExtendedGamepad *g = c.extendedGamepad;
  static __weak GCController *last;
  static int swap_for_last;
  if (c != last) {
    last = c;
    NSString *vendor = c.vendorName, *product = c.productCategory;
    int nintendo = contains(vendor, "Nintendo") || contains(product, "Nintendo") || contains(vendor, "Switch") || contains(product, "Switch");
    swap_for_last = 0;
    if (nintendo) {
      swap_for_last = labelled(g.buttonA, @"a") && labelled(g.buttonB, @"b");
    }
    tell_mapping(c, g, swap_for_last);
  }
  pk_pad_nintendo = swap_for_last;
  out->btn = 0;
  if (g.dpad.up.isPressed) out->btn |= 0x0001;
  if (g.dpad.down.isPressed) out->btn |= 0x0002;
  if (g.dpad.left.isPressed) out->btn |= 0x0004;
  if (g.dpad.right.isPressed) out->btn |= 0x0008;
  if (g.buttonMenu.isPressed) out->btn |= 0x0010;
  if (pressed(g.buttonOptions)) out->btn |= 0x0020;
  if (pressed(g.leftThumbstickButton)) out->btn |= 0x0040;
  if (pressed(g.rightThumbstickButton)) out->btn |= 0x0080;
  if (g.leftShoulder.isPressed) out->btn |= 0x0100;
  if (g.rightShoulder.isPressed) out->btn |= 0x0200;
  int a = g.buttonA.isPressed, b = g.buttonB.isPressed, x = g.buttonX.isPressed, y = g.buttonY.isPressed;
  if (swap_for_last) { int t = a; a = b; b = t; t = x; x = y; y = t; }
  if (a) out->btn |= 0x1000;
  if (b) out->btn |= 0x2000;
  if (x) out->btn |= 0x4000;
  if (y) out->btn |= 0x8000;
  long lt = lroundf(g.leftTrigger.value * 255.0f), rt = lroundf(g.rightTrigger.value * 255.0f);
  if (lt < 0) lt = 0; if (lt > 255) lt = 255; if (rt < 0) rt = 0; if (rt > 255) rt = 255;
  out->lt = (u8)lt; out->rt = (u8)rt;
  out->lx = axis16(g.leftThumbstick.xAxis.value); out->ly = axis16(g.leftThumbstick.yAxis.value);
  out->rx = axis16(g.rightThumbstick.xAxis.value); out->ry = axis16(g.rightThumbstick.yAxis.value);
  return 1;
}

/* Vibration, for controllers that have it (macOS 11). One player each for the slow and the fast motor. */
#import <CoreHaptics/CoreHaptics.h>
void pk_pad_rumble(double low, double high) {
  static CHHapticEngine *engine[2]; static id<CHHapticPatternPlayer> player[2]; static __weak GCController *owner; static double was[2];
  static dispatch_queue_t q; if (!q) q = dispatch_queue_create("rumble", DISPATCH_QUEUE_SERIAL);
  if (low == was[0] && high == was[1]) return; was[0] = low; was[1] = high;
  dispatch_async(q, ^{ @autoreleasepool {
    GCController *c = nil; for (GCController *x in [GCController controllers]) if (x.extendedGamepad) { c = x; break; }
    if (c != owner) { owner = c; for (int i = 0; i < 2; i++) { player[i] = nil; engine[i] = c.haptics ? [c.haptics createEngineWithLocality:i ? GCHapticsLocalityRightHandle : GCHapticsLocalityLeftHandle] : nil; } }
    for (int i = 0; i < 2; i++) {
      double v = i ? high : low; NSError *e = nil; if (!engine[i]) continue;
      if (player[i]) { [player[i] stopAtTime:0 error:&e]; player[i] = nil; }
      if (v <= 0 || ![engine[i] startAndReturnError:&e]) continue;
      CHHapticEvent *ev = [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous parameters:@[[[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity value:(float)v],
        [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticSharpness value:i ? 0.8f : 0.2f]] relativeTime:0 duration:30];
      CHHapticPattern *p = [[CHHapticPattern alloc] initWithEvents:@[ev] parameters:@[] error:&e]; if (p) player[i] = [engine[i] createPlayerWithPattern:p error:&e];
      [player[i] startAtTime:0 error:&e];
    }
  } });
}

/* The controller's style, in the program's menu. */
@interface PkPadMenu : NSObject <NSMenuItemValidation> @end
@implementation PkPadMenu
- (void)choose:(NSMenuItem *)i { pk_pad_choose((int)i.tag); }
- (BOOL)validateMenuItem:(NSMenuItem *)i { i.state = i.tag == pk_pad_style() ? NSControlStateValueOn : NSControlStateValueOff; return YES; }
@end
static void pad_menu_items(void *app_menu) {
  static PkPadMenu *me; me = [PkPadMenu new]; NSMenu *all = (__bridge NSMenu *)app_menu, *m = [[NSMenu alloc] initWithTitle:pk_say("Controller Buttons", "Boutons de la manette", "Botões do controle")];
  NSString *t[3] = {pk_say("Automatic", "Automatique", "Automático"), @"Nintendo", @"Xbox"};
  for (int i = 0; i < 3; i++) { NSMenuItem *x = [m addItemWithTitle:t[i] action:@selector(choose:) keyEquivalent:@""]; x.target = me; x.tag = i; }
  [all addItem:NSMenuItem.separatorItem]; [all addItemWithTitle:m.title action:0 keyEquivalent:@""].submenu = m;
}
static void __attribute__((constructor)) pad_menu_known(void) { pk_more_menu = pad_menu_items; }
