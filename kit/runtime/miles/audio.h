/* The mixer and the Mac's output. Voices play samples from memory, double buffers or streamed files. All calls come from game threads. */
#ifndef PK_AUDIO_H
#define PK_AUDIO_H
#include "win.h"

#define PK_VOICES 64
enum { PK_V_FREE = 1, PK_V_DONE = 2, PK_V_PLAYING = 4, PK_V_STOPPED = 8 };   /* the numbers that Miles reports */

void pk_audio_open(int rate, int channels);     /* starts the output; may be called again with another rate */
void pk_audio_hold(int on);                      /* the player is elsewhere: fade out and wait there; 0 = go on */
void pk_audio_update(void);                     /* without a device: mix what time has passed */
void pk_audio_on_end(void (*wake)(void));       /* called when a buffer has ended (from any thread; it must not call back here) */

int pk_voice_new(void);                         /* -1: all are taken */
void pk_voice_free(int v);
void pk_voice_init(int v);
int pk_voice_status(int v);
void pk_voice_type(int v, int channels, int bits, int flags);   /* flags: 1 signed, 2 channels swapped */
void pk_voice_rate(int v, int rate);
void pk_voice_volume(int v, int volume);        /* 0..127 */
int pk_voice_get_volume(int v);
void pk_voice_pan(int v, int pan);              /* 0 left, 64 middle, 127 right */
void pk_voice_loops(int v, int n);              /* 0 = forever */
int pk_voice_get_loops(int v);
void pk_voice_memory(int v, const u8 *data, u32 bytes, u8 *owned);    /* in the current type. owned is freed with the sound, or 0 */
void pk_voice_start(int v);
void pk_voice_stop(int v);
void pk_voice_resume(int v);
int pk_voice_end(int v);                        /* not 0: it was still going, so the end has to be announced */
void pk_voice_load(int v, int n, const u8 *data, u32 bytes);          /* double buffering */
int pk_voice_ready(int v);                      /* which buffer to fill, or -1 */
int pk_voice_info(int v, u32 pos[2], u32 len[2]);                     /* returns: has run dry */
int pk_voice_take_ends(int v);                  /* buffers that ended since the last call */
void pk_voice_name(int v, const char *name);    /* for the report of PK_WAV only */

int pk_stream_open(int v, const char *path);    /* the file is read by a helper thread. 0 = no room */
void pk_stream_start(int v);
void pk_stream_close(int v);                    /* also frees the voice */

/* Decodes a whole sound file held in memory (ADPCM, MP3...) to 16 bit. 0 = cannot. */
i16 *pk_decode(const u8 *file, u32 size, u32 *frames, int *channels, int *rate);

/* for tests: what the sound callback would take, and whether the Mac's output unit accepts our format (nothing is started) */
void pk_audio_pull(i16 *out, u32 frames);
int pk_audio_probe(int rate);
#endif
