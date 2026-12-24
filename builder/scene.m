/* The picture at the top of the builder's window: night at the start of the work, sunrise at its end. All drawn here. */
#import "scene.h"
#include <math.h>

const unsigned scene_accent[2] = {0xf2994a, 0xf6c453};

static CGFloat ridge(int layer, CGFloat x) {          /* the height of a hill, x and the result as parts of the picture */
  static const CGFloat base[] = {0.40, 0.27, 0.13}, amp[] = {0.085, 0.075, 0.05}, freq[] = {7.0, 9.5, 6.0}, shift[] = {0.6, 2.5, 4.4};
  return base[layer] + amp[layer] * sin(freq[layer] * x + shift[layer]) + amp[layer] * 0.4 * sin(2.3 * freq[layer] * x + layer);
}
void draw_scene(NSRect b, CGFloat t) {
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
