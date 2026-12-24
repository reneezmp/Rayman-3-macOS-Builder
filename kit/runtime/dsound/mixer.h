/* The mixer behind DirectSound: up to 512 voices, played by Core Audio, or written to a WAV file for checks (PK_WAV with PK_CLOCK). */
#ifndef PK_MIXER_H
#define PK_MIXER_H
#include "win.h"
int audio_active(void);
int audio_real(void);
void audio_chime(void);                 /* a short chime of the kit's own */
int audio_voice_new(void);
#define START_FORMAT 1
#define START_POS 2
void audio_voice_start(int slot, u32 flags, u32 data, u32 size, u32 rate, u32 channels, u32 bits, u64 pos_bytes, u32 loop, u32 volume, u32 pan, u32 freq, const u32 *no, const u32 *ne, u32 nn);
void audio_voice_update(int slot, u32 volume, u32 pan, u32 freq, u32 loop);
void audio_voice_stop(int slot);
void audio_voice_seek(int slot, u64 pos_fp, u32 pos_bytes);
void audio_voice_remove(int slot);
void audio_voice_set_notify(int slot, const u32 *off, const u32 *ev, u32 n);
void audio_voice_format(int slot, u32 data, u32 size, u32 rate, u32 channels, u32 bits, u64 pos_bytes);
u32 audio_voice_position(int slot);
u32 audio_voice_status(int slot);
int audio_voice_dead(int slot);
void audio_voice_free(int slot);
#endif
