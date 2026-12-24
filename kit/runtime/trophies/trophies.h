/* Trophies: the earned ones, their file, the message and the page. The list is the game's. App mode only. */
#ifndef PK_TROPHIES_H
#define PK_TROPHIES_H
typedef enum { PK_BRONZE, PK_SILVER, PK_GOLD } PkMetal;
/* Titles and texts in English, French, Portuguese; the last two may be 0 = English. hidden: the page does not name it before it is earned. */
typedef struct { const char *id; PkMetal metal; int hidden; const char *title[3], *text[3]; } PkTrophy;
/* Main thread, once, when the player's folder is ready, before pk_sync_start. The list is not copied: it must stay. */
void pk_trophies_start(const PkTrophy *list, int n);
void pk_trophies_earn(const char *id);                /* any thread; a trophy already earned: nothing happens */
int  pk_trophies_has(const char *id);
void pk_trophies_quiet(int on);                       /* the game is in a place where a message would disturb (loading, a film): messages wait */
void pk_trophies_show(int on);                        /* the player's setting: messages or none */
void pk_trophies_open(void);                          /* main thread: the page with all trophies */
extern void (*pk_trophies_chime)(void);               /* the sound of a message; 0 = none. The game sets it */
/* For tests: adds a line to the events in PK_TROPHY_TEST_STATUS. Without that, nothing. */
void pk_trophies_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#endif
