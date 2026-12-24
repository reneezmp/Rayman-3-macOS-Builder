/* Dropbox sync of the saves folder (pk_owner_dir/pk_game.save_dir). Only in an app, or in a test with PK_SYNC_SERVER. */
#ifndef PK_SYNC_H
#define PK_SYNC_H
void pk_sync_start(void);                    /* main thread, before the game runs: the only moment when files may be installed or renamed here */
void pk_sync_saves_changed(void);            /* any thread, returns at once: the game has written or deleted something in the saves folder */
void pk_sync_finish(void);                   /* any thread, when the game leaves: sends what is new, 5 seconds at most */
void pk_sync_open(void);                     /* main thread: the window to connect, to see the state, to disconnect */
#endif
