/* What a game tells the kit about itself. Each game has one `const PkGame pk_game` in its own folder. */
#ifndef PK_GAME_H
#define PK_GAME_H
#include "cpu.h"
typedef struct { const char *key, *name, *text; unsigned number; } PkReg;    /* key without HKEY_...; text, or a number if text is 0 */
typedef struct { const char *file; const PkEntry *table; const int *n; } PkLibrary;       /* a library of the game's own, translated with recomp.py --table. file: in the game's folder, also in a folder there */
typedef struct { unsigned long long id; u32 size; const PkEntry *table; const int *n; u32 *base; } PkModule;       /* a small library that the game loads from its data; pk_modules is made by tools/build.sh */
typedef struct {
  const char *name;                 /* for people, and for the folders in ~/Library */
  const char *exe;                  /* the program's file in the game's folder */
  const char *dir;                  /* the game's folder on the pretend disk: C:\<dir> */
  const char *volume;               /* the pretend disk's label */
  const char *const *modules;       /* libraries that the game may find, in small letters, without .dll; ends with 0 */
  const PkLibrary *libs;            /* the game's own libraries, in the order in which they start; ends with an empty one. May be 0 */
  const PkModule *loaded;           /* pk_modules, if MODULES is set in tools/build.sh. The game's part tells with pk_module where one lies now */
  const PkReg *reg;                 /* registry values; ends with an empty one. May be 0 */
  int screen_w, screen_h;           /* the desktop's size that the game sees */
  int waits;                       /* for PK_CLOCK: this game waits in a loop until some time has passed, so the test clock also moves there. 0 = exactly the same time each picture, as in recordings */
  int most_pictures;                /* never more pictures in a second than this, also on faster screens (Direct3D 9). 0 = as many as the screen shows */
  int inner_w, inner_h;             /* the size of menus that the game shows in the middle of a larger black picture. The window then shows
                                       only the middle. 0 = the window always shows everything */
  int full_w, full_h;               /* the same for full-screen pictures that are smaller than the game's largest picture. May be 0 */
  void (*start)(void);              /* called once the program is in memory, before it runs, to change what it needs changed. May be 0 */
  const char *save_dir, *save_ext;  /* where saved games are, below the game's folder, and their ending without the dot. May be 0 */
  /* For a game that can take any size and change it while it runs. Both only note the wish: the game changes its size itself, between two pictures. */
  void (*shape)(int w, int h);      /* the room for the picture, in points: once before the program runs, then after each change. May be 0 */
  /* The player wants the view (gfx.h) larger by this much; 0 = back to the usual size. pinching: more is coming at once. Gives back the new zoom: how many of the
     picture's pixels one of the view's should cover. May be 0 */
  double (*zoom)(double by, int pinching);
  /* Two fingers on the trackpad, or a wheel: what is under the pointer shall move by this much, in the picture's pixels. Comes often, in small parts. May be 0 */
  void (*pan)(double dx, double dy);
  int zoom_x, zoom_y, zoom_h;       /* where the window puts its - and + buttons: this far from the picture's right and top, and this high */
  int save_flat;                    /* saved games lie in save_dir itself, not in a folder for each player */
  int save_letters;                 /* the game's names for saves are at most this long, without spaces: a copy of "Anna" is called "Anna2" and not "Anna (imported)". 0 = longer names are fine */
  const char *cloud;                /* the folder in the app's Dropbox folder, such as "/Name"; "" = no folder of its own. 0 = "/<name>" */
  void (*menu)(void *app_menu);     /* adds the game's own items to the program's menu (an NSMenu), before the kit's. May be 0 */
  /* The game looks for messages. Gives back 1 while it must not hear that its window lost or got back the focus: it hears it at a later look. May be 0 */
  int (*looks)(C *c);
  void (*picture)(C *c);            /* the game has just shown a picture, on the game's thread; it may be called from here. May be 0 */
  void (*opened)(const char *path); /* the game opened a file; path as the game gave it. May be 0 */
  void (*first_start)(void);        /* the player's folder is ready: put settings there that are missing. May be 0 */
  const char *(*where)(void);       /* a line for the stop report, such as "level: 3". May be 0 */
} PkGame;
extern const PkGame pk_game; extern const PkModule pk_modules[];
void pk_module(u32 at);               /* a module lies here in the game's memory, just as it came from the file and not yet moved */
#endif
