/* Trophies: the list, earned ones, file, notification and page. App mode only. */
#ifndef R3_TROPHIES_H
#define R3_TROPHIES_H
void r3_trophies_start(void);
void r3_trophies_finish(void);
void r3_trophies_level(const char *path);
void r3_trophies_video(const char *name);
void r3_trophies_picture(void);
void r3_trophies_context(int context);
void r3_trophies_settings_changed(void);
void r3_trophies_open_page(void);
#ifdef __OBJC__
#import <Foundation/Foundation.h>
NSData *r3_trophies_merge_remote(NSData *remote, int *new_from_remote, int *remote_valid, int *upload_needed);
#endif
typedef struct { void *texture; float x0, y0, x1, y1, alpha; int capture; } R3TrophyOverlay;
int r3_trophies_overlay(unsigned int w, unsigned int h, R3TrophyOverlay *out);
#endif
