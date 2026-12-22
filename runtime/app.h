/* The app-only UI: menu, Import Saves, the settings window and the window state. */
#ifndef R3_APP_H
#define R3_APP_H
void r3_app_menu_setup(void *appMenu, void *viewMenu);
const char *r3_app_language(void);
const char *r3_first_language(void);
void r3_app_restart_if_asked(void);
int r3_app_window_restore(void *window);
void r3_app_window_shown(void *window);
void r3_app_window_changed(void *window);
void r3_app_window_fullscreen(void *window, int full);
void r3_app_settings_open(void);
void r3_app_test_import(void);
void r3_app_test_settings(void);
void r3_sync_open(void);
void r3_sync_start(void);
void r3_sync_finish(void);
int r3_sync_save_preopen(const char *path);
void r3_sync_save_open_failed(const char *path);
void r3_sync_save_closed(const char *path);
void r3_sync_trophy_changed(void);
#endif
