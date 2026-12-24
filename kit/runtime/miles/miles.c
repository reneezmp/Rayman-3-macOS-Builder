/* mss32.dll, the Miles Sound System of about 1999, on our mixer (audio.c). What games and Miles-using movie players ask for. */
#define _DARWIN_C_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include "audio.h"

/* What a handle stands for. The guest's block is only an address: nobody reads inside it. */
typedef struct { u32 handle, eob, user[8]; int stream; } Sample;
static Sample sm[PK_VOICES];
static u32 driver;

static int find(u32 h) {
  if (h) for (int i = 0; i < PK_VOICES; i++) if (sm[i].handle == h) return i;
  return -1;
}
static int gstr(u32 p, char *out, size_t n) {
  size_t i = 0;
  if (p) for (; i + 1 < n && L8(p + (u32)i); i++) out[i] = (char)L8(p + (u32)i);
  out[i] = 0;
  return i > 0;
}

/* Names are relative to the game's folder or to its audio folder. */
static FILE *find_file(const char *name, char *host, size_t n) {
  char alt[1100]; FILE *f;
  if (!pk_host_path(name, host, n) && (f = fopen(host, "rb"))) return f;
  snprintf(alt, sizeof alt, "audio\\%s", name);
  if (!pk_host_path(alt, host, n) && (f = fopen(host, "rb"))) return f;
  return 0;
}
/* the names of loaded files, for the report of PK_WAV */
static struct { u32 p; char name[96]; } loaded[64]; static int nloaded;
static void remember(u32 p, const char *name) {
  int i = 0; while (i < 64 && loaded[i].p != p) i++;
  if (i == 64) i = nloaded++ & 63;
  loaded[i].p = p; snprintf(loaded[i].name, sizeof loaded[i].name, "%s", name);
}

/* ---- preferences: Miles' own starting values ---- */
#define NPREF 44
static i32 pref[NPREF];
static const i32 pref0[NPREF] = {655, 64, 127, 120, 8, 127, 1, 0, 2, 0, 1536, 49152, 5, 16, 2048, 0, 32768, 44100, 1, 4096, 120,
  24, 0, 1, 0, 1, 0, 1, 1, 0, 0, 0, 2048, 1, 8, 96, 0, 0, 0, 32768, 0, 250, 8, 1};
enum { DIG_DEFAULT_VOLUME = 2 };

/* ---- calling the game back ---- */
static pthread_mutex_t cm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cc = PTHREAD_COND_INITIALIZER;
static int cwork, have_thread;
static void wake(void) { pthread_mutex_lock(&cm); cwork = 1; pthread_cond_signal(&cc); pthread_mutex_unlock(&cm); }
static u32 call_guest(C *c, u32 fn, int n, const u32 *args) {
  u32 sp = c->r[4], ns = sp - 4u * (u32)(n + 1);
  S32(ns, PK_TOKENS); for (int i = 0; i < n; i++) S32(ns + 4 + 4 * (u32)i, args[i]);
  c->r[4] = ns; pk_call(c, fn);
  u32 r = c->r[0]; c->r[4] = sp; return r;
}
static void call_end(C *c, int i) {
  u32 h = sm[i].handle, fn = sm[i].eob;
  if (h && fn) call_guest(c, fn, 1, &h);
}
/* A thread of the guest's that does nothing but announce ended buffers, as Miles' timer thread does. */
static u32 callbacks(C *c) {
  for (;;) {
    void *self = pk_rest_begin();
    pthread_mutex_lock(&cm);
    while (!cwork) pthread_cond_wait(&cc, &cm);
    cwork = 0;
    pthread_mutex_unlock(&cm);
    pk_rest_end(self);
    for (int i = 0; i < PK_VOICES; i++)
      if (sm[i].handle && !sm[i].stream) for (int n = pk_voice_take_ends(i); n > 0; n--) call_end(c, i);
  }
  return 0;
}
static void start_callbacks(C *c) {
  if (have_thread) return;
  have_thread = 1;
  pk_audio_on_end(wake);
  WinApi *make = win_find("kernel32", "CreateThread");
  if (!make) pk_die("no CreateThread for the sound callbacks");
  u32 args[6] = {0, 0, win_token("mss32", "pk_callbacks"), 0, 0, 0}, sp = c->r[4], ns = sp - 28;
  S32(ns, PK_TOKENS); for (int i = 0; i < 6; i++) S32(ns + 4 + 4 * (u32)i, args[i]);
  c->r[4] = ns; make->fn(c); c->r[4] = sp;
}

/* ---- driver ---- */
static void release(int i) {
  if (sm[i].stream) pk_stream_close(i); else pk_voice_free(i);
  pk_guest_free(sm[i].handle); memset(&sm[i], 0, sizeof sm[i]);
}
static u32 new_sample(int stream) {
  int i = pk_voice_new(); if (i < 0) return 0;
  memset(&sm[i], 0, sizeof sm[i]); sm[i].handle = pk_guest_alloc(64, 1); sm[i].stream = stream;
  if (!sm[i].handle) { pk_voice_free(i); return 0; }
  pk_voice_volume(i, pref[DIG_DEFAULT_VOLUME]);
  return sm[i].handle;
}
static u32 ail_startup(C *c) { (void)c; memcpy(pref, pref0, sizeof pref); return 1; }
static u32 ail_shutdown(C *c) {
  (void)c;
  for (int i = 0; i < PK_VOICES; i++) if (sm[i].handle) release(i);
  return 0;
}
static u32 ail_set_preference(C *c) {
  u32 n = A(0); if (n >= NPREF) return 0;
  u32 old = (u32)pref[n]; pref[n] = (i32)A(1); return old;
}
static u32 ail_get_preference(C *c) { return A(0) < NPREF ? (u32)pref[A(0)] : 0; }
/* (driver out, wave handle out, device, format): 0 = it worked. With no sound device it still works, silently. */
static u32 ail_waveOutOpen(C *c) {
  u32 out = A(0), f = A(3);
  if (!out || !f || L16(f) != 1) return 1;
  int ch = L16(f + 2), rate = (int)L32(f + 4), bits = L16(f + 14);
  if (ch < 1 || ch > 2 || (bits != 8 && bits != 16) || rate < 4000 || rate > 192000) return 1;
  if (!driver) driver = pk_guest_alloc(64, 1);
  pk_audio_open(rate, ch);
  S32(out, driver);
  if (A(1)) S32(A(1), 0);
  return 0;
}
static u32 ail_serve(C *c) { (void)c; pk_audio_update(); return 0; }
static u32 ail_digital_latency(C *c) { (void)c; return 64; }

/* ---- files and memory ---- */
static u32 ail_mem_alloc_lock(C *c) { return A(0) ? pk_guest_alloc(A(0), 0) : 0; }
static u32 ail_mem_free_lock(C *c) { if (A(0)) pk_guest_free(A(0)); return 0; }
/* (name, destination): 0 = allocate. The whole file, or 0. */
static u32 ail_file_read(C *c) {
  char name[1024], host[4096];
  u32 dest = A(1);
  if (!gstr(A(0), name, sizeof name)) return 0;
  FILE *f = find_file(name, host, sizeof host); if (!f) return 0;
  long size = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
  u32 p = size > 0 && size < 0x10000000 && !fseek(f, 0, SEEK_SET) ? dest ? dest : pk_guest_alloc((u32)size, 0) : 0;
  if (p && fread(M + p, 1, (size_t)size, f) != (size_t)size) { if (!dest) pk_guest_free(p); p = 0; }
  fclose(f);
  if (p) remember(p, name);
  return p;
}

/* ---- samples ---- */
#define SAMPLE int i = find(A(0)); if (i < 0) return 0
static u32 ail_allocate_sample_handle(C *c) { (void)c; return new_sample(0); }
static u32 ail_release_sample_handle(C *c) { SAMPLE; release(i); return 0; }
static u32 ail_init_sample(C *c) {
  SAMPLE; pk_voice_init(i);
  pk_voice_volume(i, pref[DIG_DEFAULT_VOLUME]);
  sm[i].eob = 0; memset(sm[i].user, 0, sizeof sm[i].user);
  return 0;
}
/* (sample, a WAV file in memory, block): 1 = it can be played */
static u32 ail_set_sample_file(C *c) {
  SAMPLE;
  u32 p = A(1); if (!p || L32(p) != 0x46464952u || L32(p + 8) != 0x45564157u) return 0;   /* "RIFF", "WAVE" */
  u32 size = L32(p + 4) + 8, tag = 0, ch = 0, rate = 0, bits = 0;
  if (size > 0x10000000u || p > 0xf0000000u - size) return 0;
  for (u32 at = 12; at + 8 <= size; ) {
    u32 id = L32(p + at), n = L32(p + at + 4);
    if (id == 0x20746d66u && n >= 16) { tag = L16(p + at + 8); ch = L16(p + at + 10); rate = L32(p + at + 12); bits = L16(p + at + 22); }
    if (id == 0x61746164u && tag == 1) {                                /* plain PCM plays from where it is */
      if (ch < 1 || ch > 2 || (bits != 8 && bits != 16)) return 0;
      if (n > size - at - 8) n = size - at - 8;
      pk_voice_type(i, (int)ch, (int)bits, bits == 16); pk_voice_rate(i, (int)rate);
      pk_voice_memory(i, M + p + at + 8, n, 0);
      break;
    }
    if (id == 0x61746164u) {
      u32 frames; int dch, drate; i16 *pcm = pk_decode(M + p, size, &frames, &dch, &drate);
      if (!pcm) return 0;
      pk_voice_type(i, dch, 16, 1); pk_voice_rate(i, drate);
      pk_voice_memory(i, (u8 *)pcm, frames * (u32)dch * 2, (u8 *)pcm);
      break;
    }
    if (n > size) return 0;
    at += 8 + n + (n & 1);
  }
  for (int k = 0; k < 64; k++) if (loaded[k].p == p) pk_voice_name(i, loaded[k].name);
  return 1;
}
static u32 ail_start_sample(C *c) { SAMPLE; pk_voice_start(i); return 0; }
static u32 ail_stop_sample(C *c) { SAMPLE; pk_voice_stop(i); return 0; }
static u32 ail_resume_sample(C *c) { SAMPLE; pk_voice_resume(i); return 0; }
static u32 ail_end_sample(C *c) { SAMPLE; if (pk_voice_end(i)) call_end(c, i); return 0; }
static u32 ail_sample_status(C *c) { int i = find(A(0)); return i < 0 ? 0 : (u32)pk_voice_status(i); }
static u32 ail_sample_loop_count(C *c) { SAMPLE; return (u32)pk_voice_get_loops(i); }
static u32 ail_set_sample_loop_count(C *c) { SAMPLE; pk_voice_loops(i, (int)A(1)); return 0; }
static u32 ail_set_sample_volume(C *c) { SAMPLE; pk_voice_volume(i, (int)A(1)); return 0; }
static u32 ail_set_sample_pan(C *c) { SAMPLE; pk_voice_pan(i, (int)A(1)); return 0; }
static u32 ail_set_sample_reverb(C *c) { (void)c; return 0; }            /* not made: the games seen so far set all to zero */
static u32 ail_set_sample_playback_rate(C *c) { SAMPLE; pk_voice_rate(i, (int)A(1)); return 0; }
static u32 ail_set_sample_type(C *c) {                                   /* (sample, format: bit 0 = 16 bit, bit 1 = stereo; flags) */
  SAMPLE; u32 f = A(1);
  pk_voice_type(i, f & 2 ? 2 : 1, f & 1 ? 16 : 8, (int)A(2)); return 0;
}
static u32 ail_set_sample_user_data(C *c) { SAMPLE; if (A(1) < 8) sm[i].user[A(1)] = A(2); return 0; }
static u32 ail_sample_user_data(C *c) { SAMPLE; return A(1) < 8 ? sm[i].user[A(1)] : 0; }
static u32 ail_register_EOB_callback(C *c) {
  SAMPLE; u32 old = sm[i].eob; sm[i].eob = A(1);
  if (A(1)) { pk_voice_take_ends(i); start_callbacks(c); }
  return old;
}
static u32 ail_load_sample_buffer(C *c) { SAMPLE; u32 p = A(2), n = A(3); pk_voice_load(i, (int)A(1), M + p, p ? n : 0); return 0; }
static u32 ail_sample_buffer_ready(C *c) { int i = find(A(0)); return i < 0 ? 0xffffffffu : (u32)pk_voice_ready(i); }
static u32 ail_sample_buffer_info(C *c) {                                /* (sample, pos 0, length 0, pos 1, length 1) */
  SAMPLE; u32 pos[2], len[2]; int dry = pk_voice_info(i, pos, len);
  if (A(1)) S32(A(1), pos[0]);
  if (A(2)) S32(A(2), len[0]);
  if (A(3)) S32(A(3), pos[1]);
  if (A(4)) S32(A(4), len[1]);
  return (u32)dry;
}
/* (driver, rate, format): an eighth of a second */
static u32 ail_minimum_sample_buffer_size(C *c) {
  u32 rate = A(1), f = A(2);
  return (rate / 8 * (f & 1 ? 2 : 1) * (f & 2 ? 2 : 1) + 255) & ~255u;
}

/* ---- streams ---- */
#define STREAM int i = find(A(0)); if (i < 0 || !sm[i].stream) return 0
static u32 ail_open_stream(C *c) {                                       /* (driver, name, memory): 0 = no stream */
  char name[1024], host[4096];
  if (!gstr(A(1), name, sizeof name)) return 0;
  FILE *f = find_file(name, host, sizeof host); if (!f) return 0;
  fclose(f);
  u32 h = new_sample(1); if (!h) return 0;
  int i = find(h);
  if (!pk_stream_open(i, host)) { sm[i].stream = 0; release(i); return 0; }
  pk_voice_name(i, name);
  return h;
}
static u32 ail_close_stream(C *c) { STREAM; release(i); return 0; }
static u32 ail_start_stream(C *c) { STREAM; pk_stream_start(i); return 0; }
static u32 ail_stream_status(C *c) { int i = find(A(0)); return i < 0 || !sm[i].stream ? 0xffffffffu : (u32)pk_voice_status(i); }
static u32 ail_stream_volume(C *c) { STREAM; return (u32)pk_voice_get_volume(i); }
static u32 ail_set_stream_volume(C *c) { STREAM; pk_voice_volume(i, (int)A(1)); return 0; }
static u32 ail_set_stream_loop_count(C *c) { STREAM; pk_voice_loops(i, (int)A(1)); return 0; }

/* ---- 3D: there is no provider, so the list is empty and nothing 3D is ever made ---- */
static u32 ail_nothing(C *c) { (void)c; return 0; }
static u32 ail_open_3D_provider(C *c) { (void)c; return 1; }              /* not 0: failed */
static u32 ail_3D_sample_status(C *c) { (void)c; return PK_V_DONE; }

static const struct { const char *name; int argc; WinFn fn; } api[] = {
#define F(n, a, f) {"_AIL_" n, a, f}
  F("startup@0", 0, ail_startup), F("shutdown@0", 0, ail_shutdown), F("set_preference@8", 2, ail_set_preference),
  F("get_preference@4", 1, ail_get_preference), F("waveOutOpen@16", 4, ail_waveOutOpen), F("serve@0", 0, ail_serve),
  F("digital_latency@4", 1, ail_digital_latency), F("file_read@8", 2, ail_file_read), F("mem_alloc_lock@4", 1, ail_mem_alloc_lock),
  F("mem_free_lock@4", 1, ail_mem_free_lock), F("allocate_sample_handle@4", 1, ail_allocate_sample_handle),
  F("release_sample_handle@4", 1, ail_release_sample_handle), F("init_sample@4", 1, ail_init_sample),
  F("set_sample_file@12", 3, ail_set_sample_file), F("start_sample@4", 1, ail_start_sample), F("stop_sample@4", 1, ail_stop_sample),
  F("resume_sample@4", 1, ail_resume_sample), F("end_sample@4", 1, ail_end_sample), F("sample_status@4", 1, ail_sample_status),
  F("sample_loop_count@4", 1, ail_sample_loop_count), F("set_sample_loop_count@8", 2, ail_set_sample_loop_count),
  F("set_sample_volume@8", 2, ail_set_sample_volume), F("set_sample_pan@8", 2, ail_set_sample_pan),
  F("set_sample_reverb@16", 4, ail_set_sample_reverb), F("set_sample_playback_rate@8", 2, ail_set_sample_playback_rate),
  F("set_sample_type@12", 3, ail_set_sample_type), F("set_sample_user_data@12", 3, ail_set_sample_user_data),
  F("sample_user_data@8", 2, ail_sample_user_data), F("register_EOB_callback@8", 2, ail_register_EOB_callback),
  F("load_sample_buffer@16", 4, ail_load_sample_buffer), F("sample_buffer_ready@4", 1, ail_sample_buffer_ready),
  F("sample_buffer_info@20", 5, ail_sample_buffer_info), F("minimum_sample_buffer_size@12", 3, ail_minimum_sample_buffer_size),
  F("open_stream@12", 3, ail_open_stream), F("close_stream@4", 1, ail_close_stream), F("start_stream@4", 1, ail_start_stream),
  F("stream_status@4", 1, ail_stream_status), F("stream_volume@4", 1, ail_stream_volume),
  F("set_stream_volume@8", 2, ail_set_stream_volume), F("set_stream_loop_count@8", 2, ail_set_stream_loop_count),
  F("enumerate_3D_providers@12", 3, ail_nothing), F("open_3D_provider@4", 1, ail_open_3D_provider),
  F("close_3D_provider@4", 1, ail_nothing), F("3D_provider_attribute@12", 3, ail_nothing),
  F("set_3D_provider_preference@12", 3, ail_nothing), F("allocate_3D_sample_handle@4", 1, ail_nothing),
  F("release_3D_sample_handle@4", 1, ail_nothing), F("set_3D_sample_file@8", 2, ail_nothing), F("set_3D_sample_volume@8", 2, ail_nothing),
  F("set_3D_sample_loop_count@8", 2, ail_nothing), F("start_3D_sample@4", 1, ail_nothing), F("end_3D_sample@4", 1, ail_nothing),
  F("3D_sample_status@4", 1, ail_3D_sample_status), F("set_3D_position@16", 4, ail_nothing),
  F("set_3D_orientation@28", 7, ail_nothing), F("3D_update_position@8", 2, ail_nothing),
};
static void miles_register(void) __attribute__((constructor));
static void miles_register(void) {
  memcpy(pref, pref0, sizeof pref);
  for (size_t i = 0; i < sizeof api / sizeof api[0]; i++) win_add("mss32", api[i].name, api[i].argc, api[i].fn);
  win_add("mss32", "pk_callbacks", 1, callbacks);                        /* our own, for the callback thread's start */
}
