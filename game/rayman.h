/* Between the files of this folder. */
#ifndef RAYMAN_H
#define RAYMAN_H
#define DISPLAY_INI "C:\\Rayman3\\display.ini"
#define CONTROLLER_INI "C:\\Rayman3\\controller.ini"
#define UBI_INI "C:\\windows\\Ubisoft\\ubi.ini"
/* game.c */
void game_display_reload(void);
void game_pad_reload(void);
/* videotest.c */
void game_videotest(void);                   /* PK_VIDEOTEST=<file>: decode it, print checksums, end */
/* menu.m */
const char *game_first_language(void);       /* the name that ubi.ini uses */
void game_language_start(void);              /* our own windows speak the game's language, if they can */
void game_menu(void *app_menu);
/* rewards.m */
void game_trophies_start(void);
void game_trophies_level(const char *file);
void game_trophies_video(const char *name);
void game_trophies_context(int context);     /* 0 the main loop, 1 loading, 2 a video, 3 something else */
void game_trophies_settings_changed(void);
#endif
