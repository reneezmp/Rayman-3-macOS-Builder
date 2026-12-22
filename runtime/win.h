/* Windows functions and the interface between them and the guest. */
#ifndef R3_WIN_H
#define R3_WIN_H
#include "cpu.h"

typedef u32 (*WinFn)(C *);
typedef struct { const char *dll, *name; int argc; WinFn fn; } WinApi;

void win_add(const char *dll, const char *name, int argc, WinFn fn);
WinApi *win_find(const char *dll, const char *name);
u32 win_token(const char *dll, const char *name);
const char *win_token_name(u32 token);
void win_dispatch(C *c, u32 token);
void win_init(void);

extern char r3_game_dir[4096], r3_windows_dir[4096], r3_temp_dir[4096];
extern int r3_app_mode;
extern char r3_owner_dir[4096];
int r3_owner_init(void);
extern char r3_level_file[256];
extern _Thread_local u32 r3_last_error;
_Noreturn void r3_die(const char *fmt, ...);
void r3_set_current(C *c, int tid);
void r3_check_yield(void);
void r3_run_main(u32 entry);
int r3_close_aux_handle(u32 h);
typedef struct { u32 vtable, kind, refs, bound; } ComHeader;    /* refs: held by the game. bound: in use by the device */
int win_com_method(const char *name);
int win_com_argc(int id);
void com_init(void);
u32 com_call(C *c, int id);
u32 com_new(int kind, u32 size);
u32 com_ref(u32 obj);
u32 com_release(u32 obj);
void com_bind(u32 obj); void com_unbind(u32 obj);               /* the device uses it, uses it no more */
void d3d8_released(u32 obj, int kind);
int d3d8_take_unlock(u32 *w, u32 *h, u32 *fmt, u32 *sum);
u32 d3d8_call(C *c, int id);
u32 dinput_call(C *c, int id);
u32 dsound_call(C *c, int id);
int r3_current_tid(void);
const char *r3_thread_kind(void);

/* bink.c: the translated video library at its own image base. */
#define R3_BINK_BASE 0x30000000u
#define R3_BINK_CODE_BASE 0x30001000u
#define R3_BINK_CODE_END 0x30033000u
int r3_bink_load(void);
int r3_bink_loaded(void);
u32 r3_bink_end(void);
u32 r3_bink_entry(void);
int r3_bink_export(const char *name, u32 *addr);
int r3_bink_video_story(void);
u32 r3_bink_open_flags(u32 name, u32 flags);
int r3_host_path(const char *name, char *host, size_t n);
void r3_set_main_dll(u32 entry, u32 hinst);
void r3_videotest_run(C *c);
u32 r3_clock_ms(void);
u32 r3_clock_read(void);
int r3_clock_fixed(void);
u32 r3_clock_rate(void);
u32 r3_clock_pictures(void);
u64 r3_start_ns(void);
void *r3_rest_begin(void);          /* let other guest threads run while this one waits outside the game */
void r3_rest_end(void *self);
void r3_start_main(u32 entry);
void r3_mark_sound_thread(void);

/* The controller: a GameController read, the game folder's ini, and the Mac window state. */
typedef struct { u32 pkt; u16 btn; u8 lt, rt; i16 lx, ly, rx, ry; } R3Pad;
extern int r3_pad_nintendo;                                    /* the controller has A on the right and B below */
int r3_pad_read(R3Pad *out);
int r3_ini_int(const char *file, const char *section, const char *key, int def);
int r3_ini_str(const char *file, const char *section, const char *key, const char *def, char *out, size_t n);
int r3_ini_set(const char *file, const char *section, const char *key, const char *value);
void r3_display_reload(void);
void r3_pad_reload(void);
const char *r3_stop_text(void);
int r3_window_active(void);

/* audio.c: the Core Audio mixer and the WAV capture. */
void audio_init(void);
int audio_active(void);
int audio_real(void);
int audio_wav(void);
void audio_chime(void);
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
void audio_render_picture(void);
void dsound_reap(void);
int dsound_release_buffer(u32 obj);
int r3_signal_event(u32 h);
void r3_post_message(u32 hwnd, u32 msg, u32 wp, u32 lp);
u32 r3_main_hwnd(void);
void gfx_app_init(void);
void gfx_app_run(void);
int r3_game_ended(void);
void r3_keyboard_copy(u8 *out, u32 n);
/* Stop reports and the message window. */
void r3_stop_init(int windowed);
void r3_stop_install_exception_handler(void);
_Noreturn void r3_stop_message(const char *fmt, ...);
int r3_stop_window(const char *folder, const char *file);
int r3_key_down(u32 dik);
int r3_clock_present(void);
u32 r3_guest_alloc(u32 n, int zero);
void r3_guest_free(u32 p);

/* Declares a DLL, name and argument count once. Dispatch and the log both use it. */
#define API(dll, name, n) \
  static u32 win_##name(C *c); \
  static void win_reg_##name(void) __attribute__((constructor)); \
  static void win_reg_##name(void) { win_add(#dll, #name, n, win_##name); } \
  static u32 win_##name(C *c)
#define A(i) L32(c->r[4] + 4 + 4 * (i))
#endif
