/* For the kit's Mac-only parts (window.m, app.m, sync.m). */
#ifndef PK_MAC_H
#define PK_MAC_H
#ifdef __OBJC__
#import <AppKit/AppKit.h>
NSString *pk_say(const char *en, const char *fr, const char *pt);     /* one of the three, by pk_language */
/* One more file that is kept the same on all Macs, by putting both sides together: it lies in the player's folder. merge gets what Dropbox has (nil = nothing yet), takes over
   what is new in it, and gives back what both should have. valid = 0: Dropbox's file could not be read; upload = 0: Dropbox has it all already. Called on the sync's own thread,
   and at the end of the program on the thread that ends it. */
void pk_sync_extra(const char *name, NSData *(*merge)(NSData *remote, int *new_here, int *valid, int *upload));
#endif
void pk_sync_extra_changed(void);            /* the file changed here */
void pk_app_restart(void);                   /* app.m: end the game as with the red button, and open the app again */
extern const char *pk_language;              /* "en", "fr" or "pt", if the game's own language decides; 0 = the Mac's */
extern void (*pk_more_menu)(void *app_menu); /* a part that not every game has (the controller) adds its items here; it fills this in before the start */
void pk_menu_bar(void);                      /* common.m: makes the menus. First thread */
void pk_app_menu(void *app_menu);            /* app.m: adds its own items to the program's menu */
#endif
