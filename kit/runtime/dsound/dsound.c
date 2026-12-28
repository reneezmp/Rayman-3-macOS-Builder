/* DirectSound 8 buffers in guest memory. dsound.c keeps the guest state; mixer.c mixes. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "com.h"
#include "mixer.h"

static const ComMethod sound_methods[] = {
  {"QueryInterface", 3}, {"AddRef", 1}, {"Release", 1}, {"CreateSoundBuffer", 4}, {"GetCaps", 2}, {"DuplicateSoundBuffer", 3}, {"SetCooperativeLevel", 3},
  {"Compact", 1}, {"GetSpeakerConfig", 2}, {"SetSpeakerConfig", 2}, {"Initialize", 2} };
static const ComMethod sbuffer_methods[] = {
  {"QueryInterface", 3}, {"AddRef", 1}, {"Release", 1}, {"GetCaps", 2}, {"GetCurrentPosition", 3}, {"GetFormat", 4}, {"GetVolume", 2}, {"GetPan", 2},
  {"GetFrequency", 2}, {"GetStatus", 2}, {"Initialize", 3}, {"Lock", 8}, {"Play", 4}, {"SetCurrentPosition", 2}, {"SetFormat", 2}, {"SetVolume", 2}, {"SetPan", 2},
  {"SetFrequency", 2}, {"Stop", 1}, {"Unlock", 5}, {"Restore", 1}, {"SetFX", 4}, {"AcquireResources", 4}, {"GetObjectInPath", 5} };
static const ComMethod notify_methods[] = {
  {"QueryInterface", 3}, {"AddRef", 1}, {"Release", 1}, {"SetNotificationPositions", 3} };
static u32 sound_call(C *c, int k), sbuffer_call(C *c, int k), notify_call(C *c, int k); static void sbuffer_gone(u32 obj);
static ComKind sound_kind = {"Sound", sound_methods, 11, sound_call, 0, 0, 1 + 219, 0, 0};
static ComKind sbuffer_kind = {"SoundBuffer", sbuffer_methods, 24, sbuffer_call, sbuffer_gone, 0, 1 + 230, 0, 0};
static ComKind notify_kind = {"SoundNotify", notify_methods, 4, notify_call, 0, 0, 0, 0, 0};

typedef struct { ComHeader h; u32 hwnd, level; } Sound;
typedef struct {
  ComHeader h;
  u32 sound, size, flags, data;
  u32 playing, loop, start_ms, start_pos, paused_pos;
  u32 avg_bytes, freq, channels, bits;
  u32 pan, volume, frequency;
  u32 notify_n, notify_off[8], notify_event[8], notify_done, notify_cycle;
  int voice;
} SoundBuffer;
typedef struct { ComHeader h; u32 buffer; } Notify;

/* The samples of a sound that the game let go. They stay until the mixer has faded it out. */
typedef struct { u32 data; int slot; } Retired;
static Retired *retired;
static int nretired, retired_room;

static const u32 sound_caps[24] = {0x60, 0xf5f, 0x64, 0x30d40, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static const unsigned char iid_notify[16] = {0x83,0x07,0x21,0xb0,0xcd,0x89,0xd0,0x11,0xaf,0x08,0x00,0xa0,0xc9,0x25,0xcd,0x16};
static u32 notify_of(u32 obj, u32 iid) {
  if (!obj || !iid || memcmp(M + iid, iid_notify, 16)) return 0;
  u32 o = com_new(&notify_kind, (u32)sizeof(Notify)); if (!o) return 0;
  ((Notify *)(M + o))->buffer = obj;
  return o;
}

static void reap(void);
static u32 bytes_per_frame(SoundBuffer *b) { return b->channels * (b->bits / 8); }
static u64 pos_fp(SoundBuffer *b, u32 bytes) {
  u32 fb = bytes_per_frame(b);
  return fb ? (((u64)bytes << 32) / fb) : 0;
}
static int format_ok(SoundBuffer *b) {
  return b->freq && (b->channels == 1 || b->channels == 2) && (b->bits == 8 || b->bits == 16) && b->size;
}
static void notify_fire(SoundBuffer *b, u64 adv) {
  if (!b->notify_n || !b->start_ms || !b->size) return;
  u32 cycle = 0, pos;
  if (b->loop) { cycle = (u32)(adv / b->size); if (cycle != b->notify_cycle) { b->notify_cycle = cycle; b->notify_done = 0; } pos = (u32)(adv % b->size); }
  else pos = adv >= b->size ? b->size : (u32)adv;
  for (u32 i = 0; i < b->notify_n; i++)
    if (!(b->notify_done & (1u << i)) && pos >= b->notify_off[i]) { b->notify_done |= 1u << i; pk_signal_event(b->notify_event[i]); }
}
static void voice_start(SoundBuffer *b, int fresh) {
  if (b->voice < 0) return;
  u32 flags = fresh ? (START_FORMAT | START_POS) : 0;
  audio_voice_start(b->voice, flags, b->data, b->size, b->freq, b->channels, b->bits, b->paused_pos, b->loop,
                    b->volume, b->pan, b->frequency, b->notify_off, b->notify_event, b->notify_n);
}
static void voice_update(SoundBuffer *b) {
  if (b->voice >= 0) audio_voice_update(b->voice, b->volume, b->pan, b->frequency, b->loop);
}
static void voice_new(SoundBuffer *b) {
  if (b->flags & 1) return;                         /* the primary buffer is not a sound */
  if (!format_ok(b)) pk_die("a sound has no PCM format (or an unsupported one): %u Hz, %u channels, %u bits, %u bytes", b->freq, b->channels, b->bits, b->size);
  reap();
  b->voice = audio_voice_new();
  if (b->voice < 0) pk_die("too many DirectSound buffers with a voice");
}
static u32 ds_create(C *c) {
  u32 out = A(1); if (!out) return 0x80070057u;
  u32 o = com_new(&sound_kind, (u32)sizeof(Sound)); if (!o) return 0x8007000eu;
  S32(out, o); return 0;
}
static u32 call_guest(C *c, u32 fn, int n, const u32 *args) {
  u32 sp = c->r[4], ns = sp - 4u * (u32)(n + 1);
  S32(ns, PK_TOKENS); for (int i = 0; i < n; i++) S32(ns + 4 + 4 * (u32)i, args[i]);
  c->r[4] = ns; pk_call(c, fn);
  u32 r = c->r[0]; c->r[4] = sp; return r;
}
/* One sound card, the usual one: whatever the Mac plays through. */
static u32 ds_enumerate(C *c) {
  u32 cb = A(0), user = A(1); if (!cb) return 0x80070057u;
  u32 t = pk_guest_alloc(32, 1); if (!t) return 0x8007000eu;
  strcpy((char *)M + t, "Primary Sound Driver"); u32 args[4] = {0, t, t + 24, user}; call_guest(c, cb, 4, args);
  pk_guest_free(t); return 0;
}
static void reg_dsound(void) __attribute__((constructor));
static void reg_dsound(void) {
  pk_at_picture(reap);
  win_add("dsound", "#11", 3, ds_create);
  win_add("dsound", "DirectSoundCreate8", 3, ds_create);
  win_add("dsound", "DirectSoundCreate", 3, ds_create);
  win_add("dsound", "DirectSoundEnumerateA", 2, ds_enumerate);
}
static u32 sound_call(C *c, int k) {
  if (k < 3) return com_basic(c, &sound_kind, k);
  pk_mark_sound_thread();
  u32 obj = A(0); Sound *s = (Sound *)(M + obj);
  switch (k) {
    case 3: {                                                       /* CreateSoundBuffer */
      u32 desc = A(1), out = A(2); if (!desc || !out) return 0x80070057u;
      u32 flags = L32(desc + 4), bytes = L32(desc + 8), fmt = L32(desc + 16);
      u32 o = com_new(&sbuffer_kind, (u32)sizeof(SoundBuffer)), data = o ? pk_guest_alloc(bytes ? bytes : 16, 1) : 0; if (!data) return 0x8007000eu;
      SoundBuffer *b = (SoundBuffer *)(M + o); b->sound = obj; b->size = bytes ? bytes : 16; b->flags = flags;
      b->data = data; b->voice = -1;
      if (fmt) {
        if (L16(fmt) != 1) pk_die("a sound is not PCM (format %u)", L16(fmt));
        b->avg_bytes = L32(fmt + 8); b->freq = L32(fmt + 4); b->channels = L16(fmt + 2); b->bits = L16(fmt + 14);
      }
      S32(out, o); return 0;
    }
    case 4: { u32 p = A(1); if (p) for (int i = 0; i < 24; i++) S32(p + 4u * (u32)i, sound_caps[i]); return 0; }
    case 6: { s->hwnd = A(1); s->level = A(2); return 0; }          /* SetCooperativeLevel */
    default: pk_die("DirectSound method %s is not written yet", sound_methods[k].name); return 0;
  }
}
/* PK_SOUNDLOG: what the game asks of its sounds, but for where they play (it asks that all the time). */
static int sound_log(void) { static int on = -1; if (on < 0) on = getenv("PK_SOUNDLOG") != 0; return on; }
static u32 sbuffer_call(C *c, int k) {
  if (sound_log() && k > 2 && k != 4 && k != 9 && k != 19) {
    SoundBuffer *b = (SoundBuffer *)(M + A(0));
    fprintf(stderr, "sound %u.%u: %x %s %d %d %d (%u bytes, %u Hz x%u, volume %d)\n", pk_clock_pictures() + 1, pk_clock_read() - 5000000u, A(0), sbuffer_methods[k].name, (int)A(1), (int)A(2), (int)A(3), b->size, b->freq, b->channels, (int)b->volume);
  }
  if (k == 0) { u32 q = notify_of(A(0), A(1)); if (q) { if (A(2)) S32(A(2), q); return 0; } }
  if (k < 3) return com_basic(c, &sbuffer_kind, k);
  pk_mark_sound_thread();
  u32 obj = A(0); SoundBuffer *b = (SoundBuffer *)(M + obj);
  switch (k) {
    case 3: { u32 p = A(1); if (p) { S32(p, 0x14); S32(p + 4, b->flags); S32(p + 8, b->size); S32(p + 12, 0); S32(p + 16, 0); } return 0; }
    case 4: {                                                       /* GetCurrentPosition */
      u32 pp = A(1), wp = A(2), pos;
      if (!audio_active()) {                                        /* the fixed-clock check keeps its old simulation */
        pos = 0;
        if (b->playing) {
          u32 now = pk_clock_read(); u32 rate = b->avg_bytes ? b->avg_bytes : 176400u;
          u64 adv = b->start_pos + (u64)(now - b->start_ms) * rate / 1000ull;
          notify_fire(b, adv);
          if (b->loop) pos = (u32)(adv % (b->size ? b->size : 1));
          else if (adv >= b->size) { b->playing = 0; pos = b->size; }
          else pos = (u32)adv;
        }
        if (pp) S32(pp, pos); if (wp) S32(wp, pos); return 0;
      }
      pos = b->voice >= 0 ? audio_voice_position(b->voice) : b->paused_pos;
      if (pp) S32(pp, pos); if (wp) S32(wp, pos);
      return 0;
    }
    case 5: {                                                       /* GetFormat */
      u32 p = A(1), n = A(2); if (!p || n < 18) return 0;
      S16(p, 1); S16(p + 2, (u32)(b->channels ? b->channels : 2)); S32(p + 4, b->freq ? b->freq : 44100);
      S32(p + 8, b->avg_bytes ? b->avg_bytes : 176400); S16(p + 12, (u32)(b->bits ? b->bits / 8 * (b->channels ? b->channels : 2) : 4));
      S16(p + 14, (u32)(b->bits ? b->bits : 16)); S16(p + 16, 0); return 0;
    }
    case 6: { u32 p = A(1); if (p) S32(p, b->volume); return 0; }
    case 7: { u32 p = A(1); if (p) S32(p, b->pan); return 0; }
    case 8: { u32 p = A(1); if (p) S32(p, b->frequency); return 0; }
    case 9: {                                                       /* GetStatus */
      u32 p = A(1), st;
      if (!audio_active()) {
        if (b->playing || b->start_ms) {
          u32 now = pk_clock_read(); u32 rate = b->avg_bytes ? b->avg_bytes : 176400u;
          u64 adv = b->start_pos + (u64)(now - b->start_ms) * rate / 1000ull;
          notify_fire(b, adv);
          if (b->playing && !b->loop && adv >= b->size) b->playing = 0;
        }
        if (p) S32(p, b->playing ? 1u | (b->loop ? 2u : 0u) : 0u); return 0;
      }
      st = b->voice >= 0 ? audio_voice_status(b->voice) : 0u;
      if (!(st & 1)) st = 0;                                        /* a sound that was stopped does not loop either */
      if (p) S32(p, st); return 0;
    }
    case 11: {                                                      /* Lock */
      u32 off = A(1), bytes = A(2), p1 = A(3), n1 = A(4), p2 = A(5), n2 = A(6);
      if (A(7) & 1) { u32 pos = b->voice >= 0 && audio_active() ? audio_voice_position(b->voice) : 0; off = pos % b->size; }      /* from where it plays */
      if (off > b->size) off = b->size; if (A(7) & 2 || bytes > b->size) bytes = b->size;
      u32 first = bytes > b->size - off ? b->size - off : bytes, rest = p2 ? bytes - first : 0;                          /* the end, and on from the start */
      if (p1) S32(p1, b->data + off); if (n1) S32(n1, first);
      if (p2) S32(p2, rest ? b->data : 0); if (n2) S32(n2, rest); return 0;
    }
    case 12: {                                                      /* Play */
      u32 now = pk_clock_read(), flags = A(3) & 1;
      if (!audio_active()) {
        b->playing = 1; b->loop = flags; b->start_pos = 0; b->start_ms = now;
        b->notify_done = 0; b->notify_cycle = 0; return 0;
      }
      b->loop = flags;
      int fresh = b->voice < 0;
      if (fresh) voice_new(b);
      voice_start(b, fresh);
      return 0;
    }
    case 13: {                                                      /* SetCurrentPosition */
      u32 p = A(1);
      if (!audio_active()) { b->start_pos = p; b->start_ms = pk_clock_read(); b->notify_done = 0; b->notify_cycle = 0; return 0; }
      if (p > b->size) p = b->size;
      b->paused_pos = p;
      if (b->voice >= 0) audio_voice_seek(b->voice, pos_fp(b, p), p);
      return 0;
    }
    case 14: {                                                      /* SetFormat */
      u32 f = A(1); if (f) {
        b->avg_bytes = L32(f + 8); b->freq = L32(f + 4); b->channels = L16(f + 2); b->bits = L16(f + 14);
      }
      if (audio_active() && b->voice >= 0) audio_voice_format(b->voice, b->data, b->size, b->freq, b->channels, b->bits, audio_voice_position(b->voice));
      return 0;
    }
    case 15: b->volume = A(1); voice_update(b); return 0;
    case 16: b->pan = A(1); voice_update(b); return 0;
    case 17: b->frequency = A(1); if (!audio_active()) b->freq = A(1); voice_update(b); return 0;
    case 18: {                                                      /* Stop */
      if (!audio_active()) { b->playing = 0; return 0; }
      if (b->voice >= 0) audio_voice_stop(b->voice);
      return 0;
    }
    case 19: return 0;                                              /* Unlock */
    default: pk_die("DirectSound method %s is not written yet", sbuffer_methods[k].name); return 0;
  }
}
static u32 notify_call(C *c, int k) {
  if (k < 3) return com_basic(c, &notify_kind, k);
  pk_mark_sound_thread();
  u32 count = A(1), arr = A(2);
  if (k != 3) pk_die("DirectSoundNotify method %d is not written yet", k);
  SoundBuffer *b = (SoundBuffer *)(M + ((Notify *)(M + A(0)))->buffer);
  if (count > 8) pk_die("%u sound notifications (only 8 are written)", count);
  for (u32 i = 0; i < count; i++) { b->notify_off[i] = L32(arr + 8u * i); b->notify_event[i] = L32(arr + 8u * i + 4u); }
  b->notify_n = count; b->notify_done = 0; b->notify_cycle = 0;
  if (audio_active() && b->voice >= 0) audio_voice_set_notify(b->voice, b->notify_off, b->notify_event, b->notify_n);
  return 0;
}
static void sbuffer_gone(u32 obj) {
  SoundBuffer *b = (SoundBuffer *)(M + obj);
  if (!audio_active() || b->voice < 0) { pk_guest_free(b->data); return; }
  audio_voice_remove(b->voice);
  if (nretired == retired_room) {
    retired_room = retired_room ? 2 * retired_room : 256; retired = realloc(retired, (size_t)retired_room * sizeof *retired);
    if (!retired) pk_die("out of memory");
  }
  retired[nretired++] = (Retired){b->data, b->voice};
}
static void reap(void) {
  int j = 0;
  for (int i = 0; i < nretired; i++) {
    if (audio_voice_dead(retired[i].slot)) { pk_guest_free(retired[i].data); audio_voice_free(retired[i].slot); }
    else retired[j++] = retired[i];
  }
  nretired = j;
}
