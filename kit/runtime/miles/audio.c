/* A mixer of our own, on a thread of its own. It writes ahead into a ring from which Core Audio's callback only copies, so that
   callback never waits for anybody. PK_WAV=<file> writes the mix to a file instead; PK_HIDDEN=1 keeps time and makes no sound.
   PK_MUTE=1 goes all the way to the device, but gives it silence, and says at the end how that went. */
#define _DARWIN_C_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <pthread.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <math.h>
#include <sys/stat.h>
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include "audio.h"

#define STREAMS 8
#define SRING (1u << 17)             /* frames of a stream decoded ahead: 3 s at 44100 */
#define ORING (1u << 14)             /* frames of the mix waiting for the device */
#define CHUNK 4096u

enum { SILENT, WAVFILE, DEVICE };
enum { S_MEMORY, S_DOUBLE, S_STREAM };

typedef struct {
  int used, status, kind, ch, bits, flags, rate, volume, pan, loops;
  const u8 *data; u32 frames; u8 *owned;
  struct { const u8 *p; u32 bytes; int full, last; } buf[2];
  int cur, told, dry, ends, stream;
  u64 pos;                             /* frames, 32.32 */
  float gl, gr, last_l, last_r;
  char name[96];
} Voice;

typedef struct {
  int used, closing, open, failed, eof, rewind, loops;
  u32 gen;
  char path[4096];
  i16 *ring; u32 head, tail;           /* frames, counting up; always two channels */
  int ch, rate;
} Stream;

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work = PTHREAD_COND_INITIALIZER, filled = PTHREAD_COND_INITIALIZER;
static Voice vo[PK_VOICES];
static Stream st[STREAMS];
static void (*on_end)(void);
static int mode, mix_rate = 22050, mono_out, opened, ended_any;
static _Atomic int held; static float master = 1;    /* held: the sound fades out, then nothing moves on */
static float tail_l, tail_r;           /* what is left of sounds that were cut off; it dies away quickly, so there is no click */
static u64 t0_ms, mixed;               /* frames mixed since t0 (not used with a device) */
static int wav_fd = -1; static u32 wav_bytes, wav_rate;
static u64 st_frames, st_clipped, st_dry, st_dry_ring; static int st_peak;

static i16 oring[ORING * 2];
static _Atomic u32 ohead, otail, oasked;
static _Atomic int odirty; static int mute;
static _Atomic u32 otaken, oempty, ocalls, oloud; static _Atomic int ounits;     /* for the report of PK_MUTE */

static u64 real_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000ull; }
static u64 game_ms(int in_game) {
  if (!pk_clock_fixed()) return real_ms();
  return in_game ? pk_clock_read() : 5000000u + pk_clock_pictures() * pk_clock_rate();
}

/* ---- reading sound files ---- */
typedef struct { const u8 *mem; int fd; SInt64 base, size; } Src;
typedef struct { Src src; AudioFileID af; ExtAudioFileRef ef; int ch, rate; } Dec;
static OSStatus src_read(void *u, SInt64 at, UInt32 n, void *out, UInt32 *got) {
  Src *s = u; *got = 0;
  if (at < 0 || at >= s->size) return noErr;
  if (n > s->size - at) n = (UInt32)(s->size - at);
  if (s->mem) { memcpy(out, s->mem + s->base + at, n); *got = n; }
  else { ssize_t r = pread(s->fd, out, n, s->base + at); if (r > 0) *got = (UInt32)r; }
  return noErr;
}
static SInt64 src_size(void *u) { return ((Src *)u)->size; }
static u32 le32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
/* MP3 data inside a WAV file is handed over without the WAV around it; other WAV files whole. The name's ending is not trusted. */
static AudioFileTypeID look(Src *s) {
  u8 h[24]; UInt32 got;
  src_read(s, 0, 12, h, &got);
  if (got < 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return kAudioFileMP3Type;
  int mp3 = 0;
  for (SInt64 at = 12; at + 8 <= s->size; ) {
    src_read(s, at, 8, h, &got); if (got < 8) break;
    u32 n = le32(h + 4);
    if (!memcmp(h, "fmt ", 4)) { src_read(s, at + 8, 2, h + 8, &got); mp3 = got == 2 && h[8] == 0x55 && !h[9]; }
    else if (!memcmp(h, "data", 4) && mp3) {
      SInt64 left = s->size - at - 8;
      s->base += at + 8; s->size = n < left ? n : left; return kAudioFileMP3Type;
    }
    at += 8 + (SInt64)n + (n & 1);
  }
  return kAudioFileWAVEType;
}
static AudioStreamBasicDescription pcm16(int rate, int ch) {
  AudioStreamBasicDescription f = {0};
  f.mSampleRate = rate; f.mFormatID = kAudioFormatLinearPCM; f.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
  f.mChannelsPerFrame = (UInt32)ch; f.mBitsPerChannel = 16; f.mFramesPerPacket = 1; f.mBytesPerFrame = f.mBytesPerPacket = (UInt32)ch * 2;
  return f;
}
static void dec_close(Dec *d) {
  if (d->ef) ExtAudioFileDispose(d->ef);
  if (d->af) AudioFileClose(d->af);
  if (d->src.fd >= 0) close(d->src.fd);
  d->ef = 0; d->af = 0; d->src.fd = -1;
}
static int dec_open(Dec *d) {              /* d->src is filled in */
  AudioFileTypeID type = look(&d->src);
  if (AudioFileOpenWithCallbacks(&d->src, src_read, 0, src_size, 0, type, &d->af)) { dec_close(d); return 0; }
  AudioStreamBasicDescription f; UInt32 n = sizeof f;
  if (ExtAudioFileWrapAudioFileID(d->af, false, &d->ef) || ExtAudioFileGetProperty(d->ef, kExtAudioFileProperty_FileDataFormat, &n, &f)) { dec_close(d); return 0; }
  d->ch = f.mChannelsPerFrame > 1 ? 2 : 1; d->rate = (int)f.mSampleRate;
  AudioStreamBasicDescription c = pcm16(d->rate, d->ch);
  if (d->rate <= 0 || ExtAudioFileSetProperty(d->ef, kExtAudioFileProperty_ClientDataFormat, sizeof c, &c)) { dec_close(d); return 0; }
  return 1;
}
static u32 dec_read(Dec *d, i16 *out, u32 frames) {
  AudioBufferList b = {1, {{(UInt32)d->ch, frames * (u32)d->ch * 2, out}}};
  UInt32 n = frames;
  return ExtAudioFileRead(d->ef, &n, &b) ? 0 : n;
}
i16 *pk_decode(const u8 *file, u32 size, u32 *frames, int *channels, int *rate) {
  Dec d = {{file, -1, 0, size}, 0, 0, 0, 0};
  if (!dec_open(&d)) return 0;
  i16 *all = 0; u32 have = 0, room = 0;
  for (;;) {
    if (room - have < CHUNK) {
      room = room ? room * 2 : 65536;
      i16 *p = room <= (1u << 25) ? realloc(all, (size_t)room * (size_t)d.ch * 2) : 0;
      if (!p) { free(all); dec_close(&d); return 0; }
      all = p;
    }
    u32 n = dec_read(&d, all + have * (u32)d.ch, CHUNK);
    if (!n) break;
    have += n;
  }
  *frames = have; *channels = d.ch; *rate = d.rate; dec_close(&d);
  if (!have) { free(all); return 0; }
  return all;
}

/* The helper thread: opens, decodes ahead and lets go of streams, so that nobody else waits for the disk. */
static void *reader(void *arg) {
  (void)arg;
  static Dec dec[STREAMS]; static u32 gen[STREAMS]; static i16 tmp[CHUNK * 2];
  for (int i = 0; i < STREAMS; i++) dec[i].src.fd = -1;
  pthread_mutex_lock(&mx);
  for (;;) {
    int busy = 0;
    for (int i = 0; i < STREAMS; i++) {
      Stream *s = &st[i];
      if (!s->used) continue;
      if (s->closing) { pthread_mutex_unlock(&mx); dec_close(&dec[i]); pthread_mutex_lock(&mx); free(s->ring); memset(s, 0, sizeof *s); continue; }
      if (s->failed) continue;
      if (!s->open) {
        pthread_mutex_unlock(&mx);
        int fd = open(s->path, O_RDONLY); struct stat sb; int ok = 0;
        if (fd >= 0 && !fstat(fd, &sb)) { dec[i].src = (Src){0, fd, 0, sb.st_size}; ok = dec_open(&dec[i]); }
        else if (fd >= 0) close(fd);
        pthread_mutex_lock(&mx);
        if (ok) { s->ch = dec[i].ch; s->rate = dec[i].rate; s->open = 1; gen[i] = s->gen; }
        else { fprintf(stderr, "sound: cannot read %s\n", s->path); s->failed = 1; }
        busy = 1; pthread_cond_broadcast(&filled); continue;
      }
      if (gen[i] != s->gen || (s->eof && s->loops != 1)) {             /* from the start again: restarted, or looping */
        if (gen[i] == s->gen) { if (s->loops > 1) s->loops--; }
        gen[i] = s->gen; s->eof = 0; s->rewind = 1;
      }
      if (s->eof || SRING - (s->head - s->tail) < CHUNK) continue;
      int rw = s->rewind; u32 g = s->gen; s->rewind = 0;
      pthread_mutex_unlock(&mx);
      if (rw) ExtAudioFileSeek(dec[i].ef, 0);
      u32 n = dec_read(&dec[i], tmp, CHUNK);
      pthread_mutex_lock(&mx);
      busy = 1;
      if (s->gen != g || s->closing) continue;
      for (u32 k = 0; k < n; k++) {
        u32 at = (s->head + k) & (SRING - 1);
        s->ring[2 * at] = tmp[k * (u32)s->ch]; s->ring[2 * at + 1] = tmp[k * (u32)s->ch + (u32)s->ch - 1];
      }
      s->head += n;
      if (!n) { s->eof = 1; if (rw) s->loops = 1; }                    /* an empty file must not loop */
      pthread_cond_broadcast(&filled);
    }
    if (!busy) {
      struct timespec ts = {0, 20000000};
      pthread_cond_timedwait_relative_np(&work, &mx, &ts);
    }
  }
  return 0;
}

/* ---- the mix ---- */
/* Miles' two curves: volume is linear, and pan keeps one side full while the other goes down to nothing. */
static void gains(const Voice *v, float *l, float *r) {
  int p = v->pan, a = p < 63 ? 2 * p : 128, b = p <= 64 ? 128 : (127 - p) * 2;
  if (mono_out) a = b = 128;
  int gl = v->volume * b / 8, gr = v->volume * a / 8;
  *l = (float)(gl >= 0x7f0 ? 0x7ff : gl) / 2048; *r = (float)(gr >= 0x7f0 ? 0x7ff : gr) / 2048;
}
static inline void get(const Voice *v, const u8 *p, u32 i, float *l, float *r) {
  int a, b;
  if (v->bits == 16) {
    i16 s; p += (size_t)i * (size_t)v->ch * 2;
    memcpy(&s, p, 2); a = s; if (v->ch > 1) memcpy(&s, p + 2, 2); b = s;
  } else {
    p += (size_t)i * (size_t)v->ch;
    a = v->flags & 1 ? (i8)p[0] * 256 : (p[0] - 128) * 256;
    b = v->ch > 1 ? (v->flags & 1 ? (i8)p[1] * 256 : (p[1] - 128) * 256) : a;
  }
  if (v->flags & 2 && v->ch > 1) { *l = (float)b; *r = (float)a; } else { *l = (float)a; *r = (float)b; }
}
static u32 frames_of(const Voice *v, u32 bytes) { return bytes / (u32)(v->ch * v->bits / 8); }
static void cut(Voice *v) { tail_l += v->last_l; tail_r += v->last_r; v->last_l = v->last_r = 0; }

/* The next frame of a voice at the mixer's rate. 0: silent this time (ended, or waiting for data). */
static int next(Voice *v, float *l, float *r) {
  float l1, r1; u32 i = (u32)(v->pos >> 32); float f = (float)(u32)v->pos / 4294967296.0f;
  u64 step = ((u64)(u32)v->rate << 32) / (u32)mix_rate;
  if (v->kind == S_STREAM) {
    Stream *s = &st[v->stream];
    u32 have = s->head - s->tail;
    if (!s->open || !have || (have < 2 && !s->eof)) {
      if (s->failed || (s->open && s->eof && !have && s->loops == 1)) v->status = PK_V_DONE;
      else if (s->open) st_dry++;
      return 0;
    }
    if (v->rate <= 0) { v->rate = s->rate; step = ((u64)(u32)v->rate << 32) / (u32)mix_rate; }
    u32 a = s->tail & (SRING - 1), b = (s->tail + (have > 1)) & (SRING - 1);
    *l = s->ring[2 * a]; *r = s->ring[2 * a + 1]; l1 = s->ring[2 * b]; r1 = s->ring[2 * b + 1];
    *l += (l1 - *l) * f; *r += (r1 - *r) * f;
    v->pos = (u32)v->pos + step;
    u32 adv = (u32)(v->pos >> 32); v->pos = (u32)v->pos;
    s->tail += adv < have ? adv : have;
    return 1;
  }
  const u8 *p; u32 n;
  if (v->kind == S_DOUBLE) {
    if (!v->buf[v->cur].full) {
      if (!v->buf[v->cur ^ 1].full) return 0;
      v->cur ^= 1; v->pos = (u32)v->pos; i = 0;
    }
    p = v->buf[v->cur].p; n = frames_of(v, v->buf[v->cur].bytes);
  } else { p = v->data; n = v->frames; }
  if (!n) { v->status = PK_V_DONE; return 0; }
  if (i >= n) i = n - 1;
  get(v, p, i, l, r);
  if (f > 0) {
    u32 j = i + 1; if (j >= n) j = v->kind == S_MEMORY && v->loops != 1 ? 0 : i;
    get(v, p, j, &l1, &r1); *l += (l1 - *l) * f; *r += (r1 - *r) * f;
  }
  v->pos += step;
  if ((u32)(v->pos >> 32) >= n) {
    u64 over = v->pos - ((u64)n << 32);
    if (v->kind == S_DOUBLE) {
      int o = v->cur ^ 1;
      v->buf[v->cur].full = 0; v->ends++; ended_any = 1; v->pos = over;
      if (v->buf[o].full) v->cur = o;
      else { v->dry = 1; if (v->buf[o].last) v->status = PK_V_DONE; else st_dry_ring++; }
    } else if (v->loops != 1) {
      if (v->loops) v->loops--;
      v->ends++; ended_any = 1;                                        /* Miles announces every pass */
      v->pos = over % ((u64)n << 32);
    } else { v->status = PK_V_DONE; v->pos = 0; v->ends++; ended_any = 1; }
  }
  return 1;
}

/* adds what is left of a cut sound from frame i on; what does not fit goes to the next piece */
static void fade(float *sum, u32 i, u32 n, float l, float r) {
  float decay = 1.0f - 1.0f / ((float)mix_rate * 0.002f);
  for (; i < n && (l != 0 || r != 0); i++) {
    sum[2 * i] += l; sum[2 * i + 1] += r;
    l *= decay; r *= decay;
    if (fabsf(l) < 1) l = 0;
    if (fabsf(r) < 1) r = 0;
  }
  tail_l += l; tail_r += r;
}
static void mix(i16 *out, u32 frames) {
  float ramp = 1.0f / ((float)mix_rate * 0.005f);
  for (u32 done = 0; done < frames; ) {
    u32 n = frames - done; if (n > 512) n = 512;
    float sum[1024] = {0}, left = tail_l, right = tail_r;
    tail_l = tail_r = 0; fade(sum, 0, n, left, right);
    for (int k = 0; k < PK_VOICES; k++) {
      Voice *v = &vo[k];
      if (!v->used || v->status != PK_V_PLAYING) continue;
      float tl, tr; gains(v, &tl, &tr);
      u32 i = 0; int waits = 0;
      for (; i < n && v->status == PK_V_PLAYING; i++) {
        float l, r;
        if (v->gl != tl) v->gl = v->gl < tl ? fminf(v->gl + ramp, tl) : fmaxf(v->gl - ramp, tl);
        if (v->gr != tr) v->gr = v->gr < tr ? fminf(v->gr + ramp, tr) : fmaxf(v->gr - ramp, tr);
        if (!next(v, &l, &r)) { waits = 1; break; }
        if (mono_out) l = r = (l + r) * 0.5f;
        v->last_l = l * v->gl; v->last_r = r * v->gr;
        sum[2 * i] += v->last_l; sum[2 * i + 1] += v->last_r;
      }
      if (waits || v->status != PK_V_PLAYING) { fade(sum, i, n, v->last_l, v->last_r); v->last_l = v->last_r = 0; }
    }
    if (held || master < 1) for (u32 i = 0; i < n; i++) {              /* 30 ms */
      float step = 1.0f / ((float)mix_rate * 0.03f);
      master = held ? fmaxf(master - step, 0) : fminf(master + step, 1);
      sum[2 * i] *= master; sum[2 * i + 1] *= master;
    }
    for (u32 i = 0; i < 2 * n; i++) {
      long x = lrintf(sum[i]);
      if (x > 32767) x = 32767, st_clipped++;
      if (x < -32768) x = -32768, st_clipped++;
      if (labs(x) > st_peak) st_peak = (int)labs(x);
      out[2 * done + i] = (i16)x;
    }
    done += n;
  }
  st_frames += frames;
}

/* ---- without a device: the mix follows the clock ---- */
static void wav_head(void) {
  u8 h[44] = "RIFF....WAVEfmt ";
  u32 v[] = {36 + wav_bytes, 16, 1 | 2 << 16, wav_rate, wav_rate * 4, 4 | 16 << 16};
  memcpy(h + 4, &v[0], 4); memcpy(h + 16, &v[1], 20); memcpy(h + 36, "data", 4); memcpy(h + 40, &wav_bytes, 4);
  if (pwrite(wav_fd, h, 44, 0) != 44) perror("sound: PK_WAV");
}
static void catch_up(int in_game) {
  u64 now = game_ms(in_game);
  if (now < t0_ms) return;
  u64 due = (now - t0_ms) * (u64)mix_rate / 1000;
  static i16 buf[CHUNK * 2];
  int wrote = 0;
  while (mixed < due) {
    /* with a pretend clock the runs must be alike, so here (never with a device) the mix waits for the helper thread */
    if (pk_clock_fixed()) for (int i = 0; i < PK_VOICES; i++) {
      Voice *v = &vo[i];
      if (!v->used || v->kind != S_STREAM || v->status != PK_V_PLAYING) continue;
      Stream *s = &st[v->stream];
      while (!s->failed && !(s->eof && s->loops == 1) && (!s->open || s->head - s->tail < CHUNK)) { pthread_cond_signal(&work); pthread_cond_wait(&filled, &mx); }
    }
    if (mixed >= due) break;                                           /* another thread did it while this one waited */
    u32 n = due - mixed > 512 ? 512 : (u32)(due - mixed);
    mix(buf, n); mixed += n;
    if (wav_fd >= 0 && wav_bytes < 0xf0000000u) {
      if (pwrite(wav_fd, buf, n * 4, 44 + (off_t)wav_bytes) == (ssize_t)(n * 4)) wav_bytes += n * 4;
      wrote = 1;
    }
  }
  if (wrote) wav_head();                /* the file is whole even if the program is killed */
}

/* ---- the device ---- */
void pk_audio_pull(i16 *out, u32 frames) {                             /* nothing here may lock, allocate, read or write */
  u32 t = atomic_load_explicit(&otail, memory_order_relaxed), h = atomic_load_explicit(&ohead, memory_order_acquire);
  atomic_store_explicit(&oasked, frames, memory_order_relaxed);
  u32 n = h - t < frames ? h - t : frames, at = t & (ORING - 1), first = n < ORING - at ? n : ORING - at;
  memcpy(out, oring + 2 * at, first * 4);
  memcpy(out + 2 * first, oring, (n - first) * 4);
  memset(out + 2 * n, 0, (frames - n) * 4);
  if (mute) {
    for (u32 i = 0; i < 2 * n; i++) if (out[i]) { oloud++; break; }
    if (n < frames && h) oempty++;
    otaken += n; ocalls++; memset(out, 0, frames * 4);
  }
  atomic_store_explicit(&otail, t + n, memory_order_release);
}
static OSStatus render(void *u, AudioUnitRenderActionFlags *fl, const AudioTimeStamp *ts, UInt32 bus, UInt32 frames, AudioBufferList *io) {
  (void)u; (void)fl; (void)ts; (void)bus;
  pk_audio_pull(io->mBuffers[0].mData, frames);
  return noErr;
}
static AudioUnit unit_new(int rate) {
  AudioComponentDescription d = {kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0, 0};
  AudioComponent comp = AudioComponentFindNext(0, &d);
  AudioUnit u = 0; if (!comp || AudioComponentInstanceNew(comp, &u)) return 0;
  AudioStreamBasicDescription f = pcm16(rate, 2);                      /* the unit converts to whatever the device wants */
  AURenderCallbackStruct cb = {render, 0};
  UInt32 most = 4096;
  if (AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f) ||
      AudioUnitSetProperty(u, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb) ||
      AudioUnitSetProperty(u, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &most, sizeof most) ||
      AudioUnitInitialize(u)) { AudioComponentInstanceDispose(u); return 0; }
  return u;
}
static void unit_drop(AudioUnit u) { AudioOutputUnitStop(u); AudioUnitUninitialize(u); AudioComponentInstanceDispose(u); }
int pk_audio_probe(int rate) { AudioUnit u = unit_new(rate); if (!u) return 0; unit_drop(u); return 1; }
static const AudioObjectPropertyAddress default_out = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
static AudioDeviceID default_device(void) {
  AudioDeviceID d = 0; UInt32 n = sizeof d;
  return AudioObjectGetPropertyData(kAudioObjectSystemObject, &default_out, 0, 0, &n, &d) ? 0 : d;
}
static OSStatus device_changed(AudioObjectID id, UInt32 n, const AudioObjectPropertyAddress *a, void *u) {
  (void)id; (void)n; (void)a; (void)u; atomic_store(&odirty, 1); return noErr;
}
/* PK_AUDIO_TEST: all of the device's way except the device itself; a test takes the sound with pk_audio_pull. */
static void *mixer(void *arg) {
  (void)arg;
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  AudioUnit unit = 0; AudioDeviceID dev = 0; int rate = 0, test = getenv("PK_AUDIO_TEST") != 0;
  u64 look_at = 0, moved_at = 0; u32 seen = 0;
  static i16 buf[512 * 2];
  if (mode == DEVICE && !test) AudioObjectAddPropertyListener(kAudioObjectSystemObject, &default_out, device_changed, 0);
  for (;;) {
    if (mode == DEVICE && !test) {
      u64 now = real_ms(); u32 t = atomic_load(&otail);
      if (t != seen) seen = t, moved_at = now;
      if (held && master == 0) {                                        /* the device may rest as well */
        if (unit && atomic_load(&ohead) == t) { unit_drop(unit); unit = 0; }
        look_at = 0;
      } else if (atomic_exchange(&odirty, 0) || now >= look_at || rate != mix_rate) {
        look_at = now + 1000;
        AudioDeviceID d = default_device();
        if (unit && (d != dev || rate != mix_rate || now - moved_at > 3000)) { unit_drop(unit); unit = 0; }
        rate = mix_rate;
        if (!unit && d) {
          atomic_store(&ohead, atomic_load(&otail));                   /* nobody takes from the ring now: empty it */
          unit = unit_new(rate);
          if (unit && AudioOutputUnitStart(unit)) { unit_drop(unit); unit = 0; }
          dev = d; moved_at = now; if (unit) ounits++;
        }
      }
    }
    pthread_mutex_lock(&mx);
    if (mode != DEVICE) catch_up(0);
    else if (held && master == 0) { t0_ms = game_ms(0); mixed = 0; }
    else if (unit || test) {
      u32 want = (u32)mix_rate / 25, asked = atomic_load(&oasked) * 2;
      if (asked > want) want = asked;
      if (want > ORING / 2) want = ORING / 2;
      u32 h = atomic_load_explicit(&ohead, memory_order_relaxed);
      while (h - atomic_load_explicit(&otail, memory_order_acquire) < want) {
        mix(buf, 256);
        for (u32 i = 0; i < 256; i++) memcpy(oring + 2 * ((h + i) & (ORING - 1)), buf + 2 * i, 4);
        h += 256; atomic_store_explicit(&ohead, h, memory_order_release);
      }
      t0_ms = game_ms(0); mixed = 0;
    } else catch_up(0);                                                /* no device: sounds still take their time */
    pthread_cond_signal(&work);
    int woke = ended_any; ended_any = 0;
    pthread_mutex_unlock(&mx);
    if (woke && on_end) on_end();
    usleep(5000);
  }
  return 0;
}
static void report(void) {
  pthread_mutex_lock(&mx);
  if (mode != DEVICE) catch_up(0);
  if (mute) fprintf(stderr, "sound: the device asked %u times (%u with sound) and took %.2f s; %u times there was too little; opened %d times\n",
                    ocalls, oloud, (double)otaken / mix_rate, oempty, ounits);
  fprintf(stderr, "sound: %.2f s mixed at %d Hz, peak %d, %llu samples clipped, %llu waits for a stream's file, %llu times double buffers ran dry\n",
          (double)st_frames / mix_rate, mix_rate, st_peak, st_clipped, st_dry, st_dry_ring);
  pthread_mutex_unlock(&mx);
}
static void thread(void *(*fn)(void *)) {
  pthread_t t; if (pthread_create(&t, 0, fn, 0)) pk_die("cannot create a sound thread");
  pthread_detach(t);
}
void pk_audio_open(int rate, int channels) {
  pthread_mutex_lock(&mx);
  mono_out = channels == 1;
  if (!opened) {
    opened = 1; mix_rate = rate;
    const char *w = getenv("PK_WAV"), *h = getenv("PK_HIDDEN");
    mode = w && *w ? WAVFILE : h && strcmp(h, "0") && !getenv("PK_AUDIO_TEST") && !getenv("PK_MUTE") ? SILENT : DEVICE;
    if (mode == WAVFILE) {
      wav_fd = open(w, O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (wav_fd < 0) pk_die("cannot write %s", w);
      wav_rate = (u32)rate; wav_head(); atexit(report);
    }
    mute = mode == DEVICE && getenv("PK_MUTE") != 0; if (mute) atexit(report);
    t0_ms = game_ms(1); mixed = 0;
    thread(reader); thread(mixer);
  } else if (rate != mix_rate && wav_fd < 0) { mix_rate = rate; t0_ms = game_ms(1); mixed = 0; }   /* a WAV file keeps its rate */
  pthread_mutex_unlock(&mx);
}
void pk_audio_hold(int on) { held = on; }
void pk_audio_on_end(void (*wake)(void)) { on_end = wake; }
static void lock(void) {                  /* without a device, what has passed is mixed before anything changes */
  pthread_mutex_lock(&mx);
  if (opened && mode != DEVICE) catch_up(1);
}
static void unlock(void) {
  int woke = ended_any; ended_any = 0;
  pthread_mutex_unlock(&mx);
  if (woke && on_end) on_end();
}
void pk_audio_update(void) { lock(); unlock(); }

/* ---- voices ---- */
#define VOICE(fail) if (i < 0 || i >= PK_VOICES) return fail; lock(); Voice *v = &vo[i]
static void say(const Voice *v, const char *what) {
  if (wav_fd >= 0 && v->name[0]) fprintf(stderr, "sound %7.2f %s %s (volume %d, pan %d, loops %d)\n", (double)st_frames / mix_rate, what, v->name, v->volume, v->pan, v->loops);
}
static void drop_data(Voice *v) { free(v->owned); v->owned = 0; v->data = 0; v->frames = 0; }
static void reset(Voice *v) {
  cut(v); drop_data(v); memset(v->buf, 0, sizeof v->buf);
  v->buf[1].last = 1;                                                  /* one buffer alone ends the sound */
  v->status = PK_V_DONE; v->kind = S_MEMORY; v->ch = 1; v->bits = 8; v->flags = 0; v->rate = 11025; v->volume = 127; v->pan = 64; v->loops = 1;
  v->cur = 0; v->told = -2; v->dry = 1; v->ends = 0; v->pos = 0; v->gl = v->gr = 0; v->name[0] = 0;
}
int pk_voice_new(void) {
  lock();
  int i = 0; while (i < PK_VOICES && vo[i].used) i++;
  if (i < PK_VOICES) { reset(&vo[i]); vo[i].used = 1; }
  unlock();
  return i < PK_VOICES ? i : -1;
}
void pk_voice_free(int i) { VOICE(); reset(v); v->used = 0; unlock(); }
void pk_voice_init(int i) { VOICE(); reset(v); unlock(); }
int pk_voice_status(int i) { VOICE(PK_V_FREE); int s = v->used ? v->status : PK_V_FREE; unlock(); return s; }
void pk_voice_type(int i, int ch, int bits, int flags) { VOICE(); v->ch = ch; v->bits = bits; v->flags = flags; unlock(); }
void pk_voice_rate(int i, int rate) { VOICE(); if (rate > 0 && rate < 1000000) v->rate = rate; unlock(); }
void pk_voice_volume(int i, int x) { VOICE(); v->volume = x < 0 ? 0 : x > 127 ? 127 : x; unlock(); }
int pk_voice_get_volume(int i) { VOICE(0); int x = v->volume; unlock(); return x; }
void pk_voice_pan(int i, int x) { VOICE(); v->pan = x < 0 ? 0 : x > 127 ? 127 : x; unlock(); }
void pk_voice_loops(int i, int n) { VOICE(); v->loops = n; if (v->kind == S_STREAM) st[v->stream].loops = n; unlock(); }
int pk_voice_get_loops(int i) { VOICE(0); int n = v->loops; unlock(); return n; }
void pk_voice_name(int i, const char *name) { VOICE(); snprintf(v->name, sizeof v->name, "%s", name); unlock(); }
void pk_voice_memory(int i, const u8 *data, u32 bytes, u8 *owned) {
  if (i < 0 || i >= PK_VOICES) { free(owned); return; }
  lock(); Voice *v = &vo[i];
  cut(v); drop_data(v);
  v->kind = S_MEMORY; v->data = data; v->frames = frames_of(v, bytes); v->owned = owned; v->pos = 0;
  if (v->status == PK_V_PLAYING) v->status = PK_V_DONE;
  unlock();
}
static void begin(Voice *v) {
  gains(v, &v->gl, &v->gr); v->status = PK_V_PLAYING;                   /* a sound starts at full strength, as recorded */
}
void pk_voice_start(int i) {
  VOICE();
  if (v->used && v->kind == S_MEMORY && v->frames) { cut(v); v->pos = 0; begin(v); say(v, "start"); }
  unlock();
}
void pk_voice_stop(int i) { VOICE(); if (v->status == PK_V_PLAYING) { v->status = PK_V_STOPPED; cut(v); } unlock(); }
void pk_voice_resume(int i) {
  VOICE();
  if ((v->status == PK_V_STOPPED || v->status == PK_V_DONE) && v->used && (v->kind == S_DOUBLE || v->frames)) begin(v);
  unlock();
}
int pk_voice_end(int i) {
  VOICE(0);
  int was = v->used && v->status != PK_V_DONE;
  if (was) { say(v, "end"); cut(v); v->status = PK_V_DONE; v->loops = 1; v->dry = 1; }
  unlock();
  return was;
}
void pk_voice_load(int i, int n, const u8 *data, u32 bytes) {
  if (n < 0 || n > 1) return;
  VOICE();
  if (v->kind != S_DOUBLE) { drop_data(v); v->kind = S_DOUBLE; v->pos = 0; }
  v->buf[n].p = data; v->buf[n].bytes = bytes; v->buf[n].last = !bytes; v->buf[n].full = bytes >= (u32)(v->ch * v->bits / 8); v->dry = 0;
  if (bytes && v->status != PK_V_PLAYING) begin(v);
  unlock();
}
int pk_voice_ready(int i) {
  VOICE(-1);
  int r;
  if (v->told == -2) { v->buf[1].last = 0; v->told = -1; r = 0; }
  else if (v->told == -1) { v->told = v->cur; r = 1; }
  else if (v->told == v->cur) r = -1;
  else { v->told = v->cur; r = v->cur ^ 1; }
  unlock();
  return r;
}
int pk_voice_info(int i, u32 pos[2], u32 len[2]) {
  VOICE(0);
  for (int k = 0; k < 2; k++) {
    len[k] = v->buf[k].bytes;
    pos[k] = v->kind == S_DOUBLE && k == v->cur && v->buf[k].full ? (u32)(v->pos >> 32) * (u32)(v->ch * v->bits / 8) : 0;
  }
  int d = v->dry;
  unlock();
  return d;
}
int pk_voice_take_ends(int i) { VOICE(0); int n = v->ends; v->ends = 0; unlock(); return n; }

/* ---- streams ---- */
int pk_stream_open(int i, const char *path) {
  VOICE(0);
  int k = 0; while (k < STREAMS && st[k].used) k++;
  i16 *ring = k < STREAMS ? malloc(SRING * 4) : 0;
  if (ring) {
    Stream *s = &st[k];
    memset(s, 0, sizeof *s); s->used = 1; s->ring = ring; s->loops = 1;
    snprintf(s->path, sizeof s->path, "%s", path);
    v->kind = S_STREAM; v->stream = k; v->rate = 0;
    pthread_cond_signal(&work);
  }
  unlock();
  return ring != 0;
}
void pk_stream_start(int i) {
  VOICE();
  if (v->used && v->kind == S_STREAM) {
    Stream *s = &st[v->stream];
    if (v->status != PK_V_DONE || s->tail) { cut(v); s->gen++; s->head = s->tail = 0; s->eof = 0; s->loops = v->loops; }
    v->pos = 0; begin(v); say(v, "stream start"); pthread_cond_signal(&work);
  }
  unlock();
}
void pk_stream_close(int i) {
  VOICE();
  if (v->used && v->kind == S_STREAM) { say(v, "stream close"); st[v->stream].closing = 1; pthread_cond_signal(&work); }
  reset(v); v->used = 0;
  unlock();
}
