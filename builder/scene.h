/* The picture at the top of the builder's window and in its icon. Each game brings a scene.m with the first two; window.m has the rest. */
#import <Cocoa/Cocoa.h>
void draw_scene(NSRect b, CGFloat t);          /* t: 0 at the start of the work, 1 at its end. The name is written over the middle of the upper half */
extern const unsigned scene_accent[2];         /* 0xRRGGBB, the two ends of the progress bar */

NSColor *mix(CGFloat t, unsigned a, unsigned b);                                     /* from a to b */
void glow(NSPoint p, CGFloat radius, NSColor *c, CGFloat strength);
void disc(NSPoint p, CGFloat radius, NSColor *c);
