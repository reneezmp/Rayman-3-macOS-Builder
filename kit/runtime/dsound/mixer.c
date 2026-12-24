/* DirectSound's output half: a Core Audio mixer, and the same mixer writing a WAV file for checks. */
#define _DARWIN_C_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <stdatomic.h>
#include <pthread.h>
#include <unistd.h>
#include <math.h>
#include <time.h>
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include "mixer.h"

#define VOICES 512
#define CMDS 2048
#define NOTIFIES 4096

enum { OFF, REAL, WAV };
enum { CMD_START = 1, CMD_UPDATE, CMD_STOP, CMD_SEEK, CMD_REMOVE, CMD_NOTIFY, CMD_FORMAT };

typedef struct {
  u32 type, voice, flags;
  u32 data, size, rate, channels, bits;
  u64 pos_fp, pos_bytes;
  u32 loop, volume, pan, frequency;
  u32 notify_n, notify_off[8], notify_event[8];
} AudioCmd;

typedef struct {
  _Atomic u32 state;                 /* 0 free, 1 reserved, 2 in use, 3 removing, 4 safe to free */
  _Atomic u32 gen;
  _Atomic u32 status;                /* bit 0 playing, bit 1 looping */
  _Atomic u64 pos_bytes;
  _Atomic u32 done;                  /* commands carried out; the game's side counts in told[] */
  _Atomic u32 want_l, want_r, target_l, target_r, gain_l, gain_r;
  u32 data, size, rate, channels, bits, frequency, loop, notify_n;
  u64 abs_fp, loop_len_fp;
  u64 notify_off_fp[8]; u32 notify_event[8];
  u64 notify_next_fp[8];
  int ramp_left, step_l, step_r;
  u32 stopping, removing;
} Voice;

static Voice voices[VOICES];
/* The game's side: what a voice will be when the mixer has carried out all it was told. The game may ask right after Play. */
static struct { u32 sent, status, pos; } told[VOICES];
static AudioCmd cmds[CMDS];
static _Atomic u32 cmd_head, cmd_tail;
static struct { u32 voice, gen, event; } notifies[NOTIFIES];
static _Atomic u32 notify_head, notify_tail;

static int mode;
static _Atomic u32 output_rate = 44100;
static u32 ramp_samples = 220;
static u32 master_q16 = 65536;

static FILE *wav_file;
static u64 wav_frames, wav_acc;

static _Atomic int device_dirty = 1;
static _Atomic int device_running;

/* A short chime of our own, made from a sine table. The device thread mixes it; the WAV capture never hears it. */
#define CHIME_NOTES 3
static const double chime_freq[CHIME_NOTES] = {880.0, 1108.730523, 1318.510228};
static i16 chime_sine[256];
static _Atomic u32 chime_request;
static int chime_active;
static u32 chime_n, chime_total, chime_note_len;
static double chime_phase;
static pthread_t device_thread;

static u64 now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static void write_le16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void write_le32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void wav_header(void) {
  u8 h[44]; memset(h, 0, sizeof h);
  memcpy(h, "RIFF", 4); write_le32(h + 4, 36); memcpy(h + 8, "WAVEfmt ", 8);
  write_le32(h + 16, 16); write_le16(h + 20, 1); write_le16(h + 22, 2);
  write_le32(h + 24, 44100); write_le32(h + 28, 44100 * 4); write_le16(h + 32, 4); write_le16(h + 34, 16);
  memcpy(h + 36, "data", 4); write_le32(h + 40, 0);
  if (fwrite(h, 1, sizeof h, wav_file) != sizeof h) pk_die("cannot write the WAV header");
}
static _Atomic u32 n_callbacks, n_frames, n_signals, n_limited; static u32 n_starts;
static void audio_numbers(void) {
  fprintf(stderr, "sound: %u pieces, %.1f s at %u Hz, %u starts, %u signals, %u limited samples\n", n_callbacks, (double)n_frames / output_rate, output_rate, n_starts, n_signals, n_limited);
}
static void audio_finish(void) {
  if (!wav_file) return;
  u64 data = wav_frames * 4;
  if (data > 0xfffffff0ull) pk_die("the WAV file is too long");
  u8 h[4]; write_le32(h, (u32)data + 36);
  fseek(wav_file, 4, SEEK_SET); fwrite(h, 1, 4, wav_file);
  write_le32(h, (u32)data); fseek(wav_file, 40, SEEK_SET); fwrite(h, 1, 4, wav_file);
  fclose(wav_file); wav_file = 0;
}
static int is_hidden(void) {
  const char *h = getenv("PK_HIDDEN");
  return (h && strcmp(h, "0"));
}
static u32 gain_db(i32 v) {
  if (v >= 0) return 65536;
  if (v <= -10000) return 0;
  double d = pow(10.0, (double)v / 2000.0) * 65536.0;
  return d >= 65536.0 ? 65536u : (u32)llround(d);
}
static void gains(u32 volume, u32 pan, u32 *out_l, u32 *out_r) {
  i32 v = (i32)volume, p = (i32)pan; if (v > 0) v = 0;
  *out_l = gain_db(p > 0 ? v - p : v); *out_r = gain_db(p < 0 ? v + p : v);
}
static u32 frames_from_bytes(const Voice *v, u32 bytes) {
  u32 fb = (u32)v->channels * (v->bits / 8);
  return fb ? bytes / fb : 0;
}
static void set_format(Voice *v, u32 data, u32 size, u32 rate, u32 channels, u32 bits) {
  v->data = data; v->size = size; v->rate = rate; v->channels = channels; v->bits = bits;
  v->loop_len_fp = (u64)frames_from_bytes(v, size) << 32;
}
static void reset_notify(Voice *v) {
  for (u32 i = 0; i < v->notify_n && i < 8; i++) {
    u64 off = v->notify_off_fp[i];
    if (!v->loop_len_fp) { v->notify_next_fp[i] = UINT64_MAX; continue; }
    if (v->loop) {
      if (off < v->abs_fp) {
        u64 d = v->abs_fp - off;
        off += ((d + v->loop_len_fp - 1) / v->loop_len_fp) * v->loop_len_fp;
      }
      v->notify_next_fp[i] = off;
    } else v->notify_next_fp[i] = off < v->abs_fp ? UINT64_MAX : off;
  }
}
static void set_target(Voice *v, u32 target_l, u32 target_r) {
  v->target_l = target_l; v->target_r = target_r;
  if (target_l == v->gain_l && target_r == v->gain_r) { v->ramp_left = 0; return; }
  v->ramp_left = (int)ramp_samples;
  v->step_l = ((i32)target_l - (i32)v->gain_l) / (i32)ramp_samples;
  v->step_r = ((i32)target_r - (i32)v->gain_r) / (i32)ramp_samples;
}
static void put_notify(u32 slot, u32 i) {
  Voice *v = &voices[slot];
  u32 head = atomic_load_explicit(&notify_head, memory_order_relaxed);
  u32 tail = atomic_load_explicit(&notify_tail, memory_order_acquire);
  if (head - tail >= NOTIFIES) return;
  notifies[head % NOTIFIES].voice = slot;
  notifies[head % NOTIFIES].gen = atomic_load_explicit(&v->gen, memory_order_relaxed);
  notifies[head % NOTIFIES].event = v->notify_event[i];
  atomic_store_explicit(&notify_head, head + 1, memory_order_release);
}
static void notify_after(u32 slot) {
  Voice *v = &voices[slot];
  if (!v->notify_n || v->removing) return;
  for (u32 i = 0; i < v->notify_n && i < 8; i++) {
    u32 guard = 0;
    while (v->notify_next_fp[i] <= v->abs_fp && guard++ < 64) {
      put_notify(slot, i);
      if (v->loop && v->loop_len_fp) v->notify_next_fp[i] += v->loop_len_fp;
      else { v->notify_next_fp[i] = UINT64_MAX; break; }
    }
  }
}
static u32 read_sample(const Voice *v, u64 frame, int right) {
  u32 fb = (u32)v->channels * (v->bits / 8);
  if (!fb) return 0;
  u64 bytes = frame * fb + (u64)(right && v->channels > 1 ? v->bits / 8 : 0);
  if (bytes + v->bits / 8 > v->size) return 0;
  if (v->bits == 16) { i16 s; memcpy(&s, M + v->data + bytes, 2); return (u32)(i32)s; }
  return (u32)(((i32)M[v->data + bytes] - 128) << 8);
}
static void mix_frames(i16 *out, u32 frames) {
  u32 rate = atomic_load_explicit(&output_rate, memory_order_relaxed); if (!rate) rate = 44100;
  if (mode == REAL && atomic_exchange_explicit(&chime_request, 0, memory_order_acq_rel)) {
    chime_active = 1; chime_n = 0;
    chime_total = (u32)(rate * 0.45); if (!chime_total) chime_total = 1;
    chime_note_len = chime_total / CHIME_NOTES; if (!chime_note_len) chime_note_len = 1;
    chime_phase = 0;
  }
  u32 active[VOICES], nactive = 0;
  u64 steps[VOICES];
  for (u32 i = 0; i < VOICES; i++) {
    Voice *v = &voices[i];
    u32 st = atomic_load_explicit(&v->state, memory_order_acquire);
    if (st != 2 && st != 3) continue;
    active[nactive++] = i;
    u32 freq = v->frequency ? v->frequency : v->rate;
    steps[i] = freq ? ((u64)freq << 32) / rate : 0;
  }
  for (u32 f = 0; f < frames; f++) {
    i64 sum_l = 0, sum_r = 0;
    for (u32 a = 0; a < nactive; a++) {
      u32 slot = active[a]; Voice *v = &voices[slot];
      u32 st = atomic_load_explicit(&v->state, memory_order_acquire);
      if (st != 2 && st != 3) continue;
      u32 status = atomic_load_explicit(&v->status, memory_order_relaxed);
      int playing = (status & 1) != 0;
      if (!playing && !v->stopping && !v->removing) continue;
      if (playing) v->abs_fp += steps[slot];
      u64 pos = v->loop && v->loop_len_fp ? v->abs_fp % v->loop_len_fp : v->abs_fp;
      if (!v->loop && pos >= v->loop_len_fp) {
        v->abs_fp = 0;                                         /* a sound that has ended starts again from the beginning */
        atomic_store_explicit(&v->status, status & ~1u, memory_order_relaxed);
        v->gain_l = v->gain_r = 0; v->ramp_left = 0; v->stopping = 0;
        continue;
      }
      u64 nframes = v->loop_len_fp >> 32, idx = pos >> 32, next = idx + 1;
      if (!nframes) continue;
      if (v->loop) { if (next >= nframes) next = 0; }
      else if (next >= nframes) next = nframes - 1;
      u32 frac = (u32)(pos & 0xffffffffull);
      i32 l0 = (i32)read_sample(v, idx, 0), l1 = (i32)read_sample(v, next, 0);
      i32 r0 = (i32)read_sample(v, idx, 1), r1 = (i32)read_sample(v, next, 1);
      i32 l = l0 + (i32)(((i64)(l1 - l0) * frac) >> 32);
      i32 r = r0 + (i32)(((i64)(r1 - r0) * frac) >> 32);
      if (!playing) l = l0, r = r0;
      if (v->ramp_left > 0) {
        v->gain_l = (u32)((i32)v->gain_l + v->step_l);
        v->gain_r = (u32)((i32)v->gain_r + v->step_r);
        if (--v->ramp_left == 0) { v->gain_l = v->target_l; v->gain_r = v->target_r; v->stopping = 0; }
      }
      sum_l += ((i64)l * (i64)v->gain_l) >> 16;
      sum_r += ((i64)r * (i64)v->gain_r) >> 16;
    }
    if (mode == REAL && chime_active) {
      u32 note = chime_n / chime_note_len;
      if (note >= CHIME_NOTES) chime_active = 0;
      else {
        u32 local = chime_n - note * chime_note_len;
        if (local == 0) chime_phase = 0;
        chime_phase += chime_freq[note] / (double)rate;
        if (chime_phase >= 1.0) chime_phase -= 1.0;
        int idx = (int)(chime_phase * 256.0) & 255;
        int wave = chime_sine[idx] + (chime_sine[(idx * 2) & 255] >> 2);
        u32 attack = rate / 200; if (!attack) attack = 1;
        i64 env = ((i64)(chime_note_len - local) * 32768) / (i64)chime_note_len;
        if (local < attack) env = env * (i64)local / (i64)attack;
        i64 cs = ((i64)wave * env) >> 15;
        cs = (cs * 9000) >> 15;
        sum_l += cs; sum_r += cs;
        chime_n++;
      }
    }
    sum_l = (sum_l * (i64)master_q16) >> 16;
    sum_r = (sum_r * (i64)master_q16) >> 16;
    if (sum_l < -32768 || sum_l > 32767 || sum_r < -32768 || sum_r > 32767) n_limited++;
    if (sum_l < -32768) sum_l = -32768; if (sum_l > 32767) sum_l = 32767;
    if (sum_r < -32768) sum_r = -32768; if (sum_r > 32767) sum_r = 32767;
    out[2 * f] = (i16)sum_l; out[2 * f + 1] = (i16)sum_r;
  }
  for (u32 a = 0; a < nactive; a++) {
    u32 slot = active[a]; Voice *v = &voices[slot];
    u32 st = atomic_load_explicit(&v->state, memory_order_acquire);
    u64 at = v->loop && v->loop_len_fp ? v->abs_fp % v->loop_len_fp : v->abs_fp;
    atomic_store_explicit(&v->pos_bytes, (at >> 32) * v->channels * (v->bits / 8), memory_order_relaxed);
    if (st == 2) notify_after(slot);
    if (st == 3 && !v->ramp_left) { v->removing = 0; atomic_store_explicit(&v->state, 4, memory_order_release); }
  }
}
static void process_commands(void) {
  u32 head = atomic_load_explicit(&cmd_head, memory_order_acquire);
  u32 tail = atomic_load_explicit(&cmd_tail, memory_order_relaxed);
  while (tail != head) {
    AudioCmd *c = &cmds[tail % CMDS];
    Voice *v = &voices[c->voice];
    u32 st = atomic_load_explicit(&v->state, memory_order_relaxed);
    if (st == 1 && c->type == CMD_START) {
      atomic_store_explicit(&v->state, 2, memory_order_release);
      st = 2;
    }
    if (st == 2 || st == 3) {
      switch (c->type) {
        case CMD_START: {
          if (c->flags & START_FORMAT) set_format(v, c->data, c->size, c->rate, c->channels, c->bits);
          if (c->flags & START_POS) {
            v->abs_fp = c->pos_fp;
            if (c->loop && v->loop_len_fp) v->abs_fp %= v->loop_len_fp;
            else if (c->pos_fp > v->loop_len_fp) v->abs_fp = v->loop_len_fp;
          }
          v->frequency = c->frequency; v->loop = c->loop;
          v->notify_n = c->notify_n;
          for (u32 i = 0; i < c->notify_n && i < 8; i++) {
            u32 fb = (u32)v->channels * (v->bits / 8);
            v->notify_off_fp[i] = fb ? ((u64)c->notify_off[i] << 32) / fb : 0;
            v->notify_event[i] = c->notify_event[i];
          }
          reset_notify(v);
          gains(c->volume, c->pan, &v->want_l, &v->want_r);
          v->stopping = 0; v->removing = 0;
          atomic_store_explicit(&v->status, (v->loop ? 2u : 0u) | 1u, memory_order_relaxed);
          set_target(v, v->want_l, v->want_r);
          break;
        }
        case CMD_UPDATE:
          v->frequency = c->frequency; v->loop = c->loop;
          gains(c->volume, c->pan, &v->want_l, &v->want_r);
          if (atomic_load_explicit(&v->status, memory_order_relaxed) & 1) set_target(v, v->want_l, v->want_r);
          break;
        case CMD_STOP:
          atomic_store_explicit(&v->status, (atomic_load_explicit(&v->status, memory_order_relaxed) & 2u), memory_order_relaxed);
          v->stopping = 1; set_target(v, 0, 0);
          break;
        case CMD_SEEK:
          v->abs_fp = c->pos_fp;
          if (v->loop && v->loop_len_fp) v->abs_fp %= v->loop_len_fp;
          else if (c->pos_fp > v->loop_len_fp) v->abs_fp = v->loop_len_fp;
          reset_notify(v);
          break;
        case CMD_REMOVE:
          atomic_store_explicit(&v->state, 3, memory_order_release);
          atomic_store_explicit(&v->status, (atomic_load_explicit(&v->status, memory_order_relaxed) & 2u), memory_order_relaxed);
          v->removing = 1; v->stopping = 1; set_target(v, 0, 0);
          if (!v->ramp_left) { v->removing = 0; atomic_store_explicit(&v->state, 4, memory_order_release); }
          break;
        case CMD_NOTIFY:
          v->notify_n = c->notify_n;
          for (u32 i = 0; i < c->notify_n && i < 8; i++) {
            u32 fb = (u32)v->channels * (v->bits / 8);
            v->notify_off_fp[i] = fb ? ((u64)c->notify_off[i] << 32) / fb : 0;
            v->notify_event[i] = c->notify_event[i];
          }
          reset_notify(v);
          break;
        case CMD_FORMAT: {
          u32 old_fb = (u32)v->channels * (v->bits / 8);
          u64 frames_pos = old_fb ? ((c->pos_bytes << 32) / old_fb) : 0;
          set_format(v, c->data, c->size, c->rate, c->channels, c->bits);
          v->abs_fp = frames_pos;
          if (v->loop && v->loop_len_fp) v->abs_fp %= v->loop_len_fp;
          else if (v->abs_fp > v->loop_len_fp) v->abs_fp = v->loop_len_fp;
          reset_notify(v);
          break;
        }
      }
    }
    u64 at = v->loop && v->loop_len_fp ? v->abs_fp % v->loop_len_fp : v->abs_fp;
    atomic_store_explicit(&v->pos_bytes, (at >> 32) * v->channels * (v->bits / 8), memory_order_relaxed);
    atomic_fetch_add_explicit(&v->done, 1, memory_order_release);
    tail++;
  }
  atomic_store_explicit(&cmd_tail, tail, memory_order_release);
}
static int pending(int slot) { return atomic_load_explicit(&voices[slot].done, memory_order_acquire) != told[slot].sent; }
static void refresh(int slot) {
  if (pending(slot)) return;
  told[slot].status = atomic_load_explicit(&voices[slot].status, memory_order_relaxed);
  told[slot].pos = (u32)atomic_load_explicit(&voices[slot].pos_bytes, memory_order_relaxed);
}
static void push_cmd(AudioCmd *c) {
  u32 slot = c->voice; refresh((int)slot);
  if (c->type == CMD_START) n_starts++;
  switch (c->type) {
    case CMD_START: told[slot].status = (c->loop ? 2u : 0u) | 1u; if (c->flags & START_POS) told[slot].pos = (u32)c->pos_bytes; break;
    case CMD_STOP: case CMD_REMOVE: told[slot].status &= ~1u; break;
    case CMD_SEEK: told[slot].pos = (u32)c->pos_bytes; break;
  }
  told[slot].sent++;
  for (;;) {
    u32 head = atomic_load_explicit(&cmd_head, memory_order_relaxed);
    u32 tail = atomic_load_explicit(&cmd_tail, memory_order_acquire);
    if (head - tail < CMDS) {
      cmds[head % CMDS] = *c;
      atomic_store_explicit(&cmd_head, head + 1, memory_order_release);
      return;
    }
    if (mode == WAV) process_commands();
    else { void *rest = pk_rest_begin(); usleep(1000); pk_rest_end(rest); }
  }
}
static u32 find_rate(AudioDeviceID dev) {
  Float64 rate = 44100; AudioObjectPropertyAddress a = {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMaster};
  UInt32 n = sizeof rate;
  if (AudioObjectGetPropertyData(dev, &a, 0, 0, &n, &rate) || rate < 8000 || rate > 400000) rate = 44100;
  return (u32)(rate + 0.5);
}
static AudioDeviceID default_device(void) {
  AudioDeviceID d = kAudioObjectUnknown; AudioObjectPropertyAddress a = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMaster};
  UInt32 n = sizeof d;
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, 0, &n, &d)) return kAudioObjectUnknown;
  return d;
}
static OSStatus render_callback(void *ref, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *ts, UInt32 bus, UInt32 frames, AudioBufferList *io) {
  (void)ref; (void)flags; (void)ts; (void)bus;
  n_callbacks++; n_frames += frames;
  process_commands();
  i16 tmp[1024];
  u32 done = 0;
  while (done < frames) {
    u32 n = frames - done; if (n > 512) n = 512;
    mix_frames(tmp, n);
    if (io->mNumberBuffers == 1) {
      float *d = (float *)io->mBuffers[0].mData;
      for (u32 i = 0; i < n; i++) { d[2 * (done + i)] = (float)tmp[2 * i] / 32768.0f; d[2 * (done + i) + 1] = (float)tmp[2 * i + 1] / 32768.0f; }
    } else {
      float *l = (float *)io->mBuffers[0].mData, *r = (float *)io->mBuffers[1].mData;
      for (u32 i = 0; i < n; i++) { l[done + i] = (float)tmp[2 * i] / 32768.0f; r[done + i] = (float)tmp[2 * i + 1] / 32768.0f; }
    }
    done += n;
  }
  return noErr;
}
static AudioUnit open_output(AudioDeviceID *dev_out, u32 *rate_out) {
  AudioDeviceID dev = default_device(); if (dev == kAudioObjectUnknown) return 0;
  u32 rate = find_rate(dev);
  AudioComponentDescription d = {kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0, 0};
  AudioComponent comp = AudioComponentFindNext(0, &d); if (!comp) return 0;
  AudioUnit unit = 0; if (AudioComponentInstanceNew(comp, &unit)) return 0;
  AudioStreamBasicDescription f; memset(&f, 0, sizeof f);
  f.mSampleRate = rate; f.mFormatID = kAudioFormatLinearPCM; f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
  f.mBytesPerPacket = 8; f.mFramesPerPacket = 1; f.mBytesPerFrame = 8; f.mChannelsPerFrame = 2; f.mBitsPerChannel = 32;
  AURenderCallbackStruct cb = {render_callback, 0};
  UInt32 maxf = 4096;                 /* asleep behind a black screen, or over Bluetooth, the Mac asks for long pieces */
  atomic_store(&output_rate, rate); ramp_samples = rate / 200;
  if (AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f) ||
      AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb) ||
      AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxf, sizeof maxf) ||
      AudioUnitInitialize(unit) || AudioOutputUnitStart(unit)) {
    AudioComponentInstanceDispose(unit); return 0;
  }
  *dev_out = dev; *rate_out = rate;
  return unit;
}
static OSStatus device_changed(AudioObjectID id, UInt32 n, const AudioObjectPropertyAddress *a, void *ref) {
  (void)id; (void)n; (void)a; (void)ref; atomic_store(&device_dirty, 1); return noErr;
}
static void drain_notifications(void) {      /* one reader: the device thread, or the game's main thread with PK_WAV */
  for (;;) {
    u32 head = atomic_load_explicit(&notify_head, memory_order_acquire);
    u32 tail = atomic_load_explicit(&notify_tail, memory_order_relaxed);
    if (tail == head) break;
    u32 slot = notifies[tail % NOTIFIES].voice;
    u32 gen = notifies[tail % NOTIFIES].gen;
    u32 event = notifies[tail % NOTIFIES].event;
    atomic_store_explicit(&notify_tail, tail + 1, memory_order_release);
    if (slot < VOICES && event && atomic_load_explicit(&voices[slot].state, memory_order_acquire) == 2 &&
        atomic_load_explicit(&voices[slot].gen, memory_order_relaxed) == gen) { n_signals++; pk_signal_event(event); }
  }
}
static void *device_loop(void *arg) {
  (void)arg;
  AudioUnit unit = 0; AudioDeviceID dev = kAudioObjectUnknown; u32 rate = 44100;
  u64 next_check = 0, null_next = 0;
  static i16 scratch[2048 * 2];
  for (;;) {
    drain_notifications();
    u64 now = now_ns();
    int dirty = atomic_exchange_explicit(&device_dirty, 0, memory_order_relaxed);
    if (dirty || now >= next_check) {
      next_check = now + 1000000000ull;
      AudioDeviceID d = default_device(); u32 r = d == kAudioObjectUnknown ? 0 : find_rate(d);
      if (unit && (d != dev || r != rate)) {
        AudioOutputUnitStop(unit); AudioUnitUninitialize(unit); AudioComponentInstanceDispose(unit); unit = 0;
        atomic_store(&device_running, 0); null_next = 0;
      }
      if (!unit) {
        AudioUnit u = d == kAudioObjectUnknown ? 0 : open_output(&dev, &rate);
        if (u) { unit = u; atomic_store(&device_running, 1); null_next = 0; }
        else { dev = kAudioObjectUnknown; rate = 44100; atomic_store(&output_rate, 44100); ramp_samples = 220; atomic_store(&device_running, 0); }
      }
    }
    if (!unit) {
      if (!null_next) null_next = now;
      if (now > null_next) {
        u64 fr = ((now - null_next) * 44100ull) / 1000000000ull;
        if (fr > 2048) fr = 2048;
        if (fr) {
          process_commands();
          for (u64 done = 0; done < fr;) {
            u32 n = (u32)(fr - done); if (n > 2048) n = 2048;
            mix_frames(scratch, n); done += n;
          }
          null_next += (fr * 1000000000ull) / 44100ull;
        }
      }
    }
    struct timespec ts = {0, 1000000}; nanosleep(&ts, 0);
  }
  return 0;
}
static void audio_picture(void);
static void audio_init(void) {
  static int done; if (done) return; done = 1;
  for (int i = 0; i < 256; i++) chime_sine[i] = (i16)llround(sin(2.0 * M_PI * (double)i / 256.0) * 32767.0);
  if (pk_clock_fixed()) {
    const char *w = getenv("PK_WAV");
    if (w && *w) {
      if (!pk_clock_rate()) pk_die("PK_WAV needs a clock that moves");
      mode = WAV; pk_sound_paced = 1;
      wav_file = fopen(w, "wb"); if (!wav_file) pk_die("cannot open the WAV file");
      wav_header(); atexit(audio_finish);
      atomic_store(&output_rate, 44100);
    } else mode = OFF;
  } else if (is_hidden() && !getenv("PK_SOUND")) mode = OFF;         /* PK_SOUND: the real device without a window, and numbers at the end */
  else mode = REAL;
  const char *v = getenv("PK_VOLUME");
  if (v && *v) { int n = atoi(v); if (n < 0) n = 0; if (n > 100) n = 100; master_q16 = (u32)((n * 65536 + 50) / 100); }
  if (getenv("PK_SOUND") || mode == WAV) atexit(audio_numbers);
  if (mode != REAL) return;
  AudioObjectPropertyAddress a = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMaster};
  AudioObjectAddPropertyListener(kAudioObjectSystemObject, &a, device_changed, 0);
  pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
  if (pthread_create(&device_thread, &at, device_loop, 0)) pk_die("cannot create the sound thread");
  pthread_attr_destroy(&at);
}
static void __attribute__((constructor)) hook(void) { pk_at_start(audio_init); pk_at_picture(audio_picture); }
int audio_active(void) { return mode != OFF; }
void audio_chime(void) {
  if (mode != REAL) return;
  atomic_store_explicit(&chime_request, 1, memory_order_release);
}
int audio_real(void) { return mode == REAL; }
int audio_voice_new(void) {
  if (!audio_active()) return -1;
  for (int i = 0; i < VOICES; i++) {
    u32 zero = 0;
    if (atomic_compare_exchange_strong_explicit(&voices[i].state, &zero, 1, memory_order_acq_rel, memory_order_relaxed)) {
      atomic_fetch_add_explicit(&voices[i].gen, 1, memory_order_relaxed);
      atomic_store_explicit(&voices[i].status, 0, memory_order_relaxed);
      atomic_store_explicit(&voices[i].pos_bytes, 0, memory_order_relaxed);
      told[i].sent = atomic_load_explicit(&voices[i].done, memory_order_relaxed); told[i].status = told[i].pos = 0;
      voices[i].abs_fp = 0; voices[i].stopping = voices[i].removing = 0; voices[i].ramp_left = 0;
      voices[i].gain_l = voices[i].gain_r = 0; voices[i].want_l = voices[i].want_r = 0;
      atomic_store_explicit(&voices[i].target_l, 0, memory_order_relaxed); atomic_store_explicit(&voices[i].target_r, 0, memory_order_relaxed);
      return i;
    }
  }
  pk_die("too many DirectSound buffers with a voice");
  return -1;
}
static void cmd_start(int slot, u32 flags, u32 data, u32 size, u32 rate, u32 channels, u32 bits, u64 pos_bytes, u32 loop, u32 volume, u32 pan, u32 freq, const u32 *no, const u32 *ne, u32 nn) {
  AudioCmd c; memset(&c, 0, sizeof c); c.type = CMD_START; c.voice = (u32)slot; c.flags = flags;
  c.data = data; c.size = size; c.rate = rate; c.channels = channels; c.bits = bits; c.pos_bytes = pos_bytes; c.pos_fp = channels && bits ? (pos_bytes << 32) / (channels * (bits / 8)) : 0;
  c.loop = loop; c.volume = volume; c.pan = pan; c.frequency = freq; c.notify_n = nn > 8 ? 8 : nn;
  for (u32 i = 0; i < c.notify_n; i++) { c.notify_off[i] = no[i]; c.notify_event[i] = ne[i]; }
  push_cmd(&c);
}
void audio_voice_start(int slot, u32 flags, u32 data, u32 size, u32 rate, u32 channels, u32 bits, u64 pos_bytes, u32 loop, u32 volume, u32 pan, u32 freq, const u32 *no, const u32 *ne, u32 nn) {
  if (slot < 0 || slot >= VOICES) return; cmd_start(slot, flags, data, size, rate, channels, bits, pos_bytes, loop, volume, pan, freq, no, ne, nn);
}
void audio_voice_update(int slot, u32 volume, u32 pan, u32 freq, u32 loop) {
  if (slot < 0 || slot >= VOICES) return;
  AudioCmd c; memset(&c, 0, sizeof c); c.type = CMD_UPDATE; c.voice = (u32)slot; c.volume = volume; c.pan = pan; c.frequency = freq; c.loop = loop; push_cmd(&c);
}
void audio_voice_stop(int slot) {
  if (slot < 0 || slot >= VOICES) return;
  AudioCmd c; memset(&c, 0, sizeof c); c.type = CMD_STOP; c.voice = (u32)slot; push_cmd(&c);
}
void audio_voice_seek(int slot, u64 pos_fp, u32 pos_bytes) {
  if (slot < 0 || slot >= VOICES) return;
  AudioCmd c; memset(&c, 0, sizeof c); c.type = CMD_SEEK; c.voice = (u32)slot; c.pos_fp = pos_fp; c.pos_bytes = pos_bytes; push_cmd(&c);
}
void audio_voice_remove(int slot) {
  if (slot < 0 || slot >= VOICES) return;
  AudioCmd c; memset(&c, 0, sizeof c); c.type = CMD_REMOVE; c.voice = (u32)slot; push_cmd(&c);
}
void audio_voice_set_notify(int slot, const u32 *off, const u32 *ev, u32 n) {
  if (slot < 0 || slot >= VOICES) return;
  AudioCmd c; memset(&c, 0, sizeof c); c.type = CMD_NOTIFY; c.voice = (u32)slot; c.notify_n = n > 8 ? 8 : n;
  for (u32 i = 0; i < c.notify_n; i++) { c.notify_off[i] = off[i]; c.notify_event[i] = ev[i]; }
  push_cmd(&c);
}
void audio_voice_format(int slot, u32 data, u32 size, u32 rate, u32 channels, u32 bits, u64 pos_bytes) {
  if (slot < 0 || slot >= VOICES) return;
  AudioCmd c; memset(&c, 0, sizeof c); c.type = CMD_FORMAT; c.voice = (u32)slot; c.data = data; c.size = size; c.rate = rate; c.channels = channels; c.bits = bits; c.pos_bytes = pos_bytes; push_cmd(&c);
}
u32 audio_voice_position(int slot) { if (slot < 0 || slot >= VOICES) return 0; refresh(slot); return told[slot].pos; }
u32 audio_voice_status(int slot) { if (slot < 0 || slot >= VOICES) return 0; refresh(slot); return told[slot].status; }
int audio_voice_dead(int slot) { return slot >= 0 && slot < VOICES && atomic_load_explicit(&voices[slot].state, memory_order_acquire) == 4; }
void audio_voice_free(int slot) { if (slot >= 0 && slot < VOICES) atomic_store_explicit(&voices[slot].state, 0, memory_order_release); }
/* The WAV capture is a recording of real time: 17 ms per picture, with the sound thread running in between. */
static void pace_wav_picture(void) {
  static u64 next_ns;
  u32 ms = pk_clock_rate(); if (!ms) return;
  u64 step = (u64)ms * 1000000ull;
  u64 now = now_ns();
  if (!next_ns) next_ns = now + step; else next_ns += step;
  if (next_ns > now) {
    u64 ns = next_ns - now;
    struct timespec ts = {(time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull)};
    void *rest = pk_rest_begin();
    nanosleep(&ts, 0);
    pk_rest_end(rest);
  } else next_ns = now + step;
}
static void audio_picture(void) {
  if (mode != WAV) return;
  u32 ms = pk_clock_rate();
  process_commands();
  wav_acc += 44100ull * ms;
  u32 frames = (u32)(wav_acc / 1000ull); wav_acc %= 1000ull;
  static i16 buf[4096];
  u32 done = 0;
  while (done < frames) {
    u32 n = frames - done; if (n > 2048) n = 2048;
    mix_frames(buf, n);
    if (fwrite(buf, sizeof(i16), (size_t)n * 2, wav_file) != (size_t)n * 2) pk_die("cannot write the WAV file");
    done += n;
  }
  wav_frames += frames;
  drain_notifications();
  pace_wav_picture();
}
