/* Threads, synchronisation objects and time. */
#define _DARWIN_C_SOURCE
#include <pthread.h>
#include <time.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "win.h"
#include "game.h"

#define MAX_THREADS 64
#define MAX_SYNC 128
#define MAX_HANDLES 512

typedef struct {
  int used, id, is_main, started, finished, suspend_count, open_handles;
  pthread_t pt; C c;
  u32 start, param, handle, stack_top, stack_bottom, teb;
  u32 tls[64];
} Thread;
typedef struct { int used, type, owner, count, max, signaled, manual, abandoned; char name[64]; } Sync;
typedef struct { int used; u8 kind; u16 slot; u32 value; } Handle;

static Thread threads[MAX_THREADS];
static Sync syncs[MAX_SYNC];
static Handle handles[MAX_HANDLES];
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t turn = PTHREAD_COND_INITIALIZER, chg = PTHREAD_COND_INITIALIZER;
static u32 next_ticket, serving, changes;
static u64 since;
static Thread *g_cur;
static int next_tid = 1, threads_inited, main_started;
static u64 tls_used;
static u64 start_ns;
static u32 asked[64][2];
static int fixed_clock, clock_rate = 17, picture_limit;
static u32 pictures;
/* The sound thread, and its walk along with the pictures (pk_sound_paced) */
int pk_sound_paced; static int sound_tid;
static pthread_cond_t sound_go = PTHREAD_COND_INITIALIZER, sound_done = PTHREAD_COND_INITIALIZER;
static int sound_waiting, sound_wait_kind, sound_go_flag, sound_done_flag;
static u32 sound_target_pic, sound_wait_handle, sound_wait_timeout;
#ifdef PK_NO_WINDOW
#define pk_sync_finish()
#else
#include "sync.h"
#endif
/* What other parts of the kit want done at certain moments */
#define HOOKS 8
static void (*hooks[3][HOOKS])(void);
static void hook_add(int k, void (*fn)(void)) { for (int i = 0; i < HOOKS; i++) { if (hooks[k][i] == fn) return; if (!hooks[k][i]) { hooks[k][i] = fn; return; } } pk_die("too many parts"); }
static void hook_run(int k) { for (int i = 0; i < HOOKS && hooks[k][i]; i++) hooks[k][i](); }
void pk_at_start(void (*fn)(void)) { hook_add(0, fn); }
void pk_at_picture(void (*fn)(void)) { hook_add(1, fn); }
void pk_at_end(void (*fn)(void)) { hook_add(2, fn); }
int pk_ending;
_Noreturn void pk_leave(int code) { pk_ending = 1; pk_sync_finish(); hook_run(2); fflush(0); exit(code); }
_Noreturn void pk_leave_now(void) { pk_ending = 1; hook_run(2); _exit(0); }

/* This clock stands still while the Mac sleeps, so the game does not jump ahead afterwards. */
static u64 now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static void sleep_ns(u64 ns) { struct timespec ts; ts.tv_sec = (time_t)(ns / 1000000000ull); ts.tv_nsec = (long)(ns % 1000000000ull); nanosleep(&ts, 0); }
static struct timespec abs_after(long ms) {
  struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
  long long n = (long long)ts.tv_nsec + (long long)(ms % 1000) * 1000000ll;
  ts.tv_sec += ms / 1000 + n / 1000000000ll; ts.tv_nsec = (long)(n % 1000000000ll); return ts;
}
static void threads_init(void) {
  if (threads_inited) return;
  threads_inited = 1; start_ns = now_ns();
  const char *ck = getenv("PK_CLOCK"); if (ck) { fixed_clock = 1; clock_rate = atoi(ck); }
  const char *pl = getenv("PK_PICTURES"); if (pl) picture_limit = atoi(pl);
  pthread_mutex_init(&m, 0); pthread_cond_init(&turn, 0); pthread_cond_init(&chg, 0);
}
static Thread *thread_by_handle(u32 h) {
  for (int i = 0; i < MAX_HANDLES; i++)
    if (handles[i].used && handles[i].kind == 1 && handles[i].value == h) {
      u32 slot = handles[i].slot; return slot < MAX_THREADS && threads[slot].used ? &threads[slot] : 0;
    }
  return 0;
}
static Sync *sync_by_handle(u32 h) {
  if (h < 0x6000u || (h & 3u)) return 0; u32 i = (h - 0x6000u) >> 2;
  return i < MAX_SYNC && syncs[i].used ? &syncs[i] : 0;
}
static u32 sync_new(int type) {
  for (u32 i = 0; i < MAX_SYNC; i++) if (!syncs[i].used) {
    memset(&syncs[i], 0, sizeof syncs[i]); syncs[i].used = 1; syncs[i].type = type; return 0x6000u + 4u * i;
  }
  pk_die("too many thread objects"); return 0;
}
static void object_changed(void) { changes++; pthread_cond_broadcast(&chg); }
int pk_signal_event(u32 h) {
  Sync *s = sync_by_handle(h); if (!s || s->type != 2) return 0;
  s->signaled = 1; pthread_mutex_lock(&m); object_changed(); pthread_mutex_unlock(&m); return 1;
}
static void pass_locked(void) { serving++; pthread_cond_broadcast(&turn); }
static void take_locked(Thread *t) {
  for (;;) {
    while (t->suspend_count) pthread_cond_wait(&turn, &m);
    u32 k = next_ticket++;
    while (serving != k) pthread_cond_wait(&turn, &m);
    if (!t->suspend_count) break;
    pass_locked();
  }
  since = now_ns(); g_cur = t; pk_set_current(&t->c, t->id);
}
static void take_baton(Thread *t) { pthread_mutex_lock(&m); take_locked(t); pthread_mutex_unlock(&m); }
static void give_baton(void) {
  pthread_mutex_lock(&m); g_cur = 0; pk_set_current(0, 0); pass_locked(); pthread_mutex_unlock(&m);
}
static void wait_changed(Thread *self) {
  pthread_mutex_lock(&m); u32 c = changes; g_cur = 0; pk_set_current(0, 0); pass_locked();
  while (changes == c) pthread_cond_wait(&chg, &m);
  take_locked(self); pthread_mutex_unlock(&m);
}
static u32 handle_new(int kind, u32 slot) {
  for (int i = 0; i < MAX_HANDLES; i++) if (!handles[i].used) {
    handles[i].used = 1; handles[i].kind = (u8)kind; handles[i].slot = (u16)slot; handles[i].value = 0x4000u + 4u * (u32)i;
    return handles[i].value;
  }
  return 0;
}
static void thread_free(Thread *t) { memset(t, 0, sizeof *t); }
static void finish_thread(Thread *t) {
  pthread_mutex_lock(&m); t->finished = 1; object_changed();
  if (!t->is_main && t->open_handles == 0) thread_free(t);
  pass_locked(); pthread_mutex_unlock(&m);
}
static void *thread_entry(void *arg) {
  Thread *t = arg; if (t->is_main) pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  take_baton(t);
  if (t->is_main) for (int i = 0; pk_library_entry(i); i++) {         /* DllMain(base, 1 = the program starts, 1 = loaded with it) */
    u32 sp = t->c.r[4]; S32(sp - 4, 1); S32(sp - 8, 1); S32(sp - 12, pk_library_base(i)); S32(sp - 16, PK_TOKENS); t->c.r[4] = sp - 16;
    pk_call(&t->c, pk_library_entry(i));
    if (!t->c.r[0]) pk_die("a library of the game did not start");
    t->c.r[4] = sp;
  }
  pk_call(&t->c, t->start);
  if (t->is_main) pk_leave((int)t->c.r[0]);
  finish_thread(t); return 0;
}
static int start_thread(Thread *t) {
  if (t->started) return 1; t->started = 1;
  pthread_attr_t at; pthread_attr_init(&at);
  pthread_attr_setstacksize(&at, t->is_main ? 0x4000000u : 0x800000u);
  int e = pthread_create(&t->pt, &at, thread_entry, t); pthread_attr_destroy(&at);
  if (e) pk_die("cannot create a Mac thread");
  if (!t->is_main) pthread_detach(t->pt);
  return 1;
}
static Thread *thread_new(int is_main, u32 start, u32 param, u32 req_stack) {
  Thread *t = 0;
  for (int i = 0; i < MAX_THREADS; i++) if (!threads[i].used) { t = &threads[i]; break; }
  if (!t) pk_die("too many guest threads");
  int slot = (int)(t - threads);
  asked[slot][0] = asked[slot][1] = 0;
  memset(t, 0, sizeof *t); t->used = 1; t->id = next_tid++; t->start = start; t->param = param; t->is_main = is_main;
  if (is_main) { t->stack_top = PK_STACK_TOP; t->stack_bottom = PK_STACK_LOW; }
  else {
    if (req_stack > 0x200000u) pk_die("guest thread stack too large");
    t->stack_top = PK_STACK_LOW - (u32)(slot - 1) * 0x200000u; t->stack_bottom = t->stack_top - 0x200000u;
    if (t->stack_bottom < PK_STACKS_END) pk_die("too many guest threads");
  }
  t->teb = PK_TEB + 0x1000u * (u32)slot;
  memset(&t->c, 0, sizeof t->c); t->c.cw = 0x27f; t->c.mxcsr = 0x1f80; t->c.fs = t->teb;
  S32(t->teb, 0xffffffffu); S32(t->teb + 4, t->stack_top); S32(t->teb + 8, t->stack_bottom); S32(t->teb + 0x18, t->teb);
  if (is_main) { t->c.r[4] = t->stack_top - 4; S32(t->c.r[4], PK_TOKENS); }
  else { S32(t->stack_top - 4, param); S32(t->stack_top - 8, PK_TOKENS); t->c.r[4] = t->stack_top - 8; }
  t->handle = handle_new(1, (u32)slot); if (!t->handle) pk_die("too many thread handles");
  t->open_handles = 1;
  return t;
}

static Thread *main_thread;
void pk_start_main(u32 entry) {
  threads_init();
  if (main_started) pk_die("the game was started twice"); main_started = 1;
  hook_run(0);
  Thread *t = thread_new(1, entry, 0, 0);
  main_thread = t;
  start_thread(t);
}
void pk_run_main(u32 entry) {
  pk_start_main(entry);
  if (main_thread) pthread_join(main_thread->pt, 0);
}

void pk_check_yield(void) {
  Thread *self = g_cur; if (!self) return;
  pthread_mutex_lock(&m);
  if (self->suspend_count || (next_ticket - serving > 1 && now_ns() - since > 1000000ull)) {
    pass_locked(); take_locked(self);
  }
  pthread_mutex_unlock(&m);
}

int pk_close_aux_handle(u32 h) {
  for (int i = 0; i < MAX_HANDLES; i++)
    if (handles[i].used && handles[i].kind == 1 && handles[i].value == h) {
      u32 slot = handles[i].slot; handles[i].used = 0;
      if (slot < MAX_THREADS && threads[slot].used) {
        Thread *t = &threads[slot]; if (t->open_handles) t->open_handles--;
        if (!t->is_main && t->finished && t->open_handles == 0) thread_free(t);
      }
      return 1;
    }
  Sync *s = sync_by_handle(h);
  if (s) { s->used = 0; return 1; }
  return 0;
}

API(kernel32, InitializeCriticalSection, 1) {
  u32 a = A(0); S32(a + 4, 0); S32(a + 8, 0); S32(a + 12, 0); return 0;
}
API(kernel32, DeleteCriticalSection, 1) {
  u32 a = A(0); S32(a + 4, 0); S32(a + 8, 0); S32(a + 12, 0); return 0;
}
API(kernel32, EnterCriticalSection, 1) {
  u32 a = A(0); Thread *self = g_cur; if (!self) return 0;
  for (;;) {
    u32 owner = L32(a + 12);
    if (!owner) { S32(a + 12, (u32)self->id); S32(a + 8, 1); S32(a + 4, 1); return 0; }
    if (owner == (u32)self->id) { S32(a + 8, L32(a + 8) + 1); S32(a + 4, L32(a + 4) + 1); return 0; }
    wait_changed(self);
  }
}
API(kernel32, LeaveCriticalSection, 1) {
  u32 a = A(0); Thread *self = g_cur; if (!self) return 0;
  if (L32(a + 12) == (u32)self->id) {
    u32 n = L32(a + 8); if (n <= 1) { S32(a + 8, 0); S32(a + 4, 0); S32(a + 12, 0); }
    else { S32(a + 8, n - 1); S32(a + 4, L32(a + 4) - 1); }
    pthread_mutex_lock(&m); object_changed(); pthread_mutex_unlock(&m);
  }
  return 0;
}
API(kernel32, TlsAlloc, 0) {
  for (int i = 0; i < 64; i++) if (!(tls_used >> i & 1)) { tls_used |= 1ull << i; for (int t = 0; t < MAX_THREADS; t++) threads[t].tls[i] = 0; return (u32)i; }
  return 0xffffffffu;
}
API(kernel32, TlsFree, 1) { u32 i = A(0); if (i < 64) tls_used &= ~(1ull << i); return 1; }
API(kernel32, TlsGetValue, 1) { u32 i = A(0); if (!g_cur || i >= 64) return 0; pk_last_error = 0; return g_cur->tls[i]; }
API(kernel32, TlsSetValue, 2) { u32 i = A(0); if (!g_cur || i >= 64) return 0; g_cur->tls[i] = A(1); return 1; }

API(kernel32, CreateMutexA, 3) {
  int owned = A(1) != 0; u32 np = A(2); char name[64] = ""; int existed = 0;
  if (np) { size_t i = 0; for (; i + 1 < sizeof name; i++) { char c = (char)L8(np + (u32)i); if (!c) break; name[i] = c; } name[i] = 0; }
  for (int i = 0; name[0] && i < MAX_SYNC; i++) if (syncs[i].used && syncs[i].type == 0 && !strcasecmp(syncs[i].name, name)) existed = 1;
  u32 h = sync_new(0); Sync *s = sync_by_handle(h);
  s->owner = owned && g_cur ? g_cur->id : 0; s->count = s->owner ? 1 : 0;
  snprintf(s->name, sizeof s->name, "%s", name);
  if (existed) pk_last_error = 183; return h;
}
API(kernel32, ReleaseMutex, 1) {
  Sync *s = sync_by_handle(A(0)); Thread *self = g_cur;
  if (!s || s->type != 0 || !self) { pk_last_error = 6; return 0; }
  if (s->owner != self->id) { pk_last_error = 288; return 0; }
  if (--s->count == 0) { s->owner = 0; pthread_mutex_lock(&m); object_changed(); pthread_mutex_unlock(&m); }
  return 1;
}
API(kernel32, CreateSemaphoreA, 4) {
  int init = (int)A(1), max = (int)A(2);
  if (init < 0 || max < 1 || init > max) { pk_last_error = 87; return 0; }
  u32 h = sync_new(1); Sync *s = sync_by_handle(h); s->count = init; s->max = max; return h;
}
API(kernel32, ReleaseSemaphore, 3) {
  Sync *s = sync_by_handle(A(0)); int rel = (int)A(1), prevp = (int)A(2);
  if (!s || s->type != 1) { pk_last_error = 6; return 0; }
  if (rel <= 0 || s->count + rel > s->max) { pk_last_error = 298; return 0; }
  if (prevp) S32((u32)prevp, (u32)s->count);
  s->count += rel; pthread_mutex_lock(&m); object_changed(); pthread_mutex_unlock(&m); return 1;
}
API(kernel32, CreateEventA, 4) {
  u32 h = sync_new(2); Sync *s = sync_by_handle(h); s->manual = (int)A(1); s->signaled = (int)A(2); return h;
}
API(kernel32, SetEvent, 1) {
  Sync *s = sync_by_handle(A(0)); if (!s || s->type != 2) { pk_last_error = 6; return 0; }
  s->signaled = 1; pthread_mutex_lock(&m); object_changed(); pthread_mutex_unlock(&m); return 1;
}

static int try_object(u32 h, Thread *self, int *abandoned) {
  Thread *t = thread_by_handle(h); if (t) return t->finished;
  Sync *s = sync_by_handle(h); if (!s) return -1;
  if (s->type == 0) {
    if (!s->owner) { s->owner = self->id; s->count = 1; if (s->abandoned) { s->abandoned = 0; *abandoned = 1; } return 1; }
    if (s->owner == self->id) { s->count++; return 1; }
    return 0;
  }
  if (s->type == 1) { if (s->count > 0) { s->count--; return 1; } return 0; }
  if (s->signaled) { if (!s->manual) s->signaled = 0; return 1; } return 0;
}
static int peek_object(u32 h) {
  Thread *t = thread_by_handle(h); if (t) return t->finished;
  Sync *s = sync_by_handle(h); if (!s) return -1;
  if (s->type == 0) return !s->owner || s->owner == sound_tid;
  if (s->type == 1) return s->count > 0;
  if (s->type == 2) return s->signaled;
  return 0;
}
/* A picture wait of the game's sound thread: the main thread lets it run at the next picture it needs. */
static void sound_barrier(Thread *self, int kind, u32 target, u32 handle, u32 timeout) {
  pthread_mutex_lock(&m);
  sound_waiting = 1; sound_wait_kind = kind; sound_target_pic = target;
  sound_wait_handle = handle; sound_wait_timeout = timeout;
  sound_done_flag = 1; pthread_cond_broadcast(&sound_done);
  g_cur = 0; pk_set_current(0, 0); pass_locked();
  struct timespec deadline = abs_after(5000);
  while (!sound_go_flag) {
    if (pthread_cond_timedwait(&sound_go, &m, &deadline)) { sound_waiting = 0; sound_go_flag = 0; break; }
  }
  sound_go_flag = 0;
  take_locked(self); pthread_mutex_unlock(&m);
}
API(kernel32, WaitForSingleObject, 2) {
  u32 h = A(0), timeout = A(1); Thread *self = g_cur; if (!self) return 0xffffffffu;
  if (pk_sound_paced && fixed_clock && self->id == sound_tid) {
    u32 target = timeout == 0xffffffffu ? UINT32_MAX : pictures + (timeout + (u32)clock_rate - 1) / (u32)clock_rate;
    for (;;) {
      int abandoned = 0;
      int r = try_object(h, self, &abandoned);
      if (r == 1) return abandoned ? 0x80u : 0;
      if (r < 0) { pk_last_error = 6; return 0xffffffffu; }
      if (timeout == 0) return 258;
      if (timeout != 0xffffffffu && (i32)(pictures - target) >= 0) return 258;
      sound_barrier(self, 2, target, h, timeout);
    }
  }
  u64 end = timeout == 0xffffffffu ? 0 : now_ns() + (u64)timeout * 1000000ull;
  for (;;) {
    int abandoned = 0;
    int r = try_object(h, self, &abandoned);
    if (r == 1) return abandoned ? 0x80u : 0;
    if (r < 0) { pk_last_error = 6; return 0xffffffffu; }
    if (timeout == 0) return 258;
    u64 now = now_ns(); if (end && now >= end) return 258;
    pthread_mutex_lock(&m); u32 c = changes; g_cur = 0; pk_set_current(0, 0); pass_locked();
    while (changes == c) {
      if (timeout == 0xffffffffu) pthread_cond_wait(&chg, &m);
      else {
        u64 left = end - now; long ms = (long)(left / 1000000ull); if (ms < 1) ms = 1;
        struct timespec ts = abs_after(ms);
        if (pthread_cond_timedwait(&chg, &m, &ts)) break;
      }
      if (end && now_ns() >= end) break;
    }
    take_locked(self); pthread_mutex_unlock(&m);
  }
}
API(kernel32, WaitForMultipleObjects, 4) {
  u32 n = A(0), hp = A(1), all = A(2), timeout = A(3); Thread *self = g_cur;
  if (!self) return 0xffffffffu;
  if (!hp || n < 1 || n > 64) { pk_last_error = 87; return 0xffffffffu; }
  u32 hs[64]; for (u32 i = 0; i < n; i++) hs[i] = L32(hp + 4 * i);
  u64 end = timeout == 0xffffffffu ? 0 : now_ns() + (u64)timeout * 1000000ull;
  for (;;) {
    int abandoned;
    if (!all) {
      for (u32 i = 0; i < n; i++) {
        int r = try_object(hs[i], self, &abandoned);
        if (r == 1) return i;
        if (r < 0) { pk_last_error = 6; return 0xffffffffu; }
      }
    } else {
      int ready = 1;
      for (u32 i = 0; i < n; i++) { int r = peek_object(hs[i]); if (r < 0) { pk_last_error = 6; return 0xffffffffu; } if (!r) { ready = 0; break; } }
      if (ready) {
        for (u32 i = 0; i < n; i++) if (try_object(hs[i], self, &abandoned) != 1) { pk_last_error = 6; return 0xffffffffu; }
        return 0;
      }
    }
    if (timeout == 0) return 258;
    u64 now = now_ns(); if (end && now >= end) return 258;
    pthread_mutex_lock(&m); u32 c = changes; g_cur = 0; pk_set_current(0, 0); pass_locked();
    while (changes == c) {
      if (timeout == 0xffffffffu) pthread_cond_wait(&chg, &m);
      else {
        u64 left = end - now; long ms = (long)(left / 1000000ull); if (ms < 1) ms = 1;
        struct timespec ts = abs_after(ms);
        if (pthread_cond_timedwait(&chg, &m, &ts)) break;
      }
      if (end && now_ns() >= end) break;
    }
    take_locked(self); pthread_mutex_unlock(&m);
  }
}
API(kernel32, Sleep, 1) {
  u32 ms = A(0); Thread *self = g_cur;
  if (!self) { sleep_ns((u64)ms * 1000000ull); return 0; }
  if (pk_sound_paced && fixed_clock && ms && clock_rate > 0) {
    u32 need = (ms + (u32)clock_rate - 1) / (u32)clock_rate;
    if (self->id == sound_tid) { sound_barrier(self, 1, pictures + need, 0, ms); return 0; }
    if (!self->is_main) {
      pthread_mutex_lock(&m); u32 start = pictures; g_cur = 0; pk_set_current(0, 0); pass_locked();
      struct timespec deadline = abs_after(5000);
      while ((u32)(pictures - start) < need) if (pthread_cond_timedwait(&chg, &m, &deadline)) break;
      take_locked(self); pthread_mutex_unlock(&m); return 0;
    }
  }
  if (fixed_clock && pk_game.waits && self->is_main) asked[self - threads][1] += 8;        /* a game that waits for the time to pass gets there */
  pthread_mutex_lock(&m); g_cur = 0; pk_set_current(0, 0); pass_locked(); pthread_mutex_unlock(&m);
  if (ms) sleep_ns((u64)ms * 1000000ull);
  take_baton(self); return 0;
}
/* Let the other guest threads run while this one waits for something outside the game. */
void *pk_rest_begin(void) { Thread *self = g_cur; if (self) give_baton(); return self; }
void pk_rest_end(void *self) { if (self) take_baton(self); }
API(kernel32, ExitProcess, 1) { pk_leave((int)A(0)); return 0; }
API(kernel32, CreateThread, 6) {
  u32 stack = A(1), start = A(2), param = A(3), flags = A(4), idp = A(5);
  Thread *t = thread_new(0, start, param, stack);
  if (idp) S32(idp, t->id);
  t->suspend_count = (flags & 4) ? 1 : 0;
  if (!t->suspend_count) start_thread(t);
  return t->handle;
}
API(kernel32, SetThreadPriority, 2) {
  (void)A(1);
  if (A(0) == 0xfffffffeu) return g_cur ? 1 : 0;
  return thread_by_handle(A(0)) ? 1 : 0;
}
API(kernel32, ResumeThread, 1) {
  u32 h = A(0); Thread *t = h == 0xfffffffeu ? g_cur : thread_by_handle(h);
  if (!t) { pk_last_error = 6; return 0xffffffffu; }
  int old = t->suspend_count;
  if (old > 0) {
    pthread_mutex_lock(&m); t->suspend_count--; object_changed(); pthread_cond_broadcast(&turn);
    if (t->suspend_count == 0 && !t->started) { pthread_mutex_unlock(&m); start_thread(t); return (u32)old; }
    pthread_mutex_unlock(&m);
  }
  return (u32)old;
}
API(kernel32, SuspendThread, 1) {
  u32 h = A(0); Thread *t = h == 0xfffffffeu ? g_cur : thread_by_handle(h);
  if (!t) { pk_last_error = 6; return 0xffffffffu; }
  int old = t->suspend_count;
  if (t == g_cur) {
    pthread_mutex_lock(&m); t->suspend_count++; object_changed(); g_cur = 0; pk_set_current(0, 0); pass_locked();
    while (t->suspend_count > 0) pthread_cond_wait(&turn, &m);
    take_locked(t); pthread_mutex_unlock(&m);
  } else {
    pthread_mutex_lock(&m); t->suspend_count++; object_changed(); pthread_cond_broadcast(&turn); pthread_mutex_unlock(&m);
  }
  return (u32)old;
}
API(kernel32, GetCurrentThreadId, 0) { return g_cur ? (u32)g_cur->id : 0; }
API(kernel32, GetCurrentProcessId, 0) { return 0x1234u; }
API(kernel32, GetCurrentThread, 0) { return 0xfffffffeu; }
API(kernel32, GetCurrentProcess, 0) { return 0xffffffffu; }
API(kernel32, DuplicateHandle, 7) {
  u32 src = A(1), out = A(3);
  Thread *t = src == 0xfffffffeu ? g_cur : thread_by_handle(src);
  if (t) {
    u32 h = handle_new(1, (u32)(t - threads)); if (!h) { pk_last_error = 8; return 0; }
    t->open_handles++; if (out) S32(out, h); return 1;
  }
  if (src == 0xffffffffu) { if (out) S32(out, 0xffffffffu); return 1; }
  pk_last_error = 6; return 0;
}
API(kernel32, InterlockedIncrement, 1) { u32 p = A(0); u32 v = L32(p) + 1; S32(p, v); return v; }
API(kernel32, InterlockedDecrement, 1) { u32 p = A(0); u32 v = L32(p) - 1; S32(p, v); return v; }
API(kernel32, InterlockedExchange, 2) { u32 p = A(0), old = L32(p); S32(p, A(1)); return old; }
API(kernel32, InterlockedCompareExchange, 3) { u32 p = A(0), old = L32(p); if (old == A(2)) S32(p, A(1)); return old; }

void pk_clock_skip(void);
static int clock_slot(Thread *t) { return t ? (int)(t - threads) : 0; }
void pk_mark_sound_thread(void) { if (g_cur && !g_cur->is_main) sound_tid = g_cur->id; }
const char *pk_thread_kind(void) {
  int tid = g_cur ? g_cur->id : pk_current_tid(); if (!tid) return "none";
  if (main_thread && tid == main_thread->id) return "main";
  if (sound_tid && tid == sound_tid) return "sound";
  return "worker";
}
static u32 waited;        /* fixed clock: what waits longer than a picture have added, so that the clock never goes back */
u32 pk_clock_ms(void) {
  if (!fixed_clock) return 5000000u + (u32)((now_ns() - start_ns) / 1000000ull);
  int slot = clock_slot(g_cur);
  if (asked[slot][0] != pictures) { asked[slot][0] = pictures; asked[slot][1] = 0; }
  return 5000000u + waited + pictures * (u32)clock_rate + ++asked[slot][1] / 64;
}
u32 pk_clock_read(void) {
  if (!fixed_clock) return 5000000u + (u32)((now_ns() - start_ns) / 1000000ull);
  int slot = clock_slot(g_cur);
  u32 n = asked[slot][0] == pictures ? asked[slot][1] : 0;
  return 5000000u + waited + pictures * (u32)clock_rate + n / 64;
}
void pk_clock_skip(void) { asked[clock_slot(g_cur)][1] += 64; }     /* fixed clock: nothing to do, a millisecond passes */
int pk_clock_fixed(void) { return fixed_clock; }
u32 pk_clock_rate(void) { return fixed_clock ? (u32)clock_rate : 0; }
u64 pk_start_ns(void) { return start_ns ? start_ns : now_ns(); }
u32 pk_clock_pictures(void) { return pictures; }
int pk_clock_present(void) {
  hook_run(1);
  if (fixed_clock && pk_game.waits && clock_rate > 0) { int slot = clock_slot(g_cur); u32 n = asked[slot][0] == pictures ? asked[slot][1] / 64 : 0; if (n > (u32)clock_rate) waited += n - (u32)clock_rate; }
  pictures++;
  if (fixed_clock && pk_sound_paced) {
    pthread_mutex_lock(&m);
    object_changed();
    if (sound_waiting && g_cur) {
      int ready = 0;
      if (sound_wait_kind == 1) ready = (i32)(pictures - sound_target_pic) >= 0;
      else if (sound_wait_kind == 2) {
        int r = peek_object(sound_wait_handle);
        ready = r != 0 || (sound_wait_timeout != 0xffffffffu && (i32)(pictures - sound_target_pic) >= 0);
      }
      if (ready) {
        Thread *self = g_cur;
        sound_waiting = 0; sound_done_flag = 0; sound_go_flag = 1;
        pthread_cond_broadcast(&sound_go);
        g_cur = 0; pk_set_current(0, 0); pass_locked();
        struct timespec deadline = abs_after(5000);
        while (!sound_done_flag) if (pthread_cond_timedwait(&sound_done, &m, &deadline)) break;
        take_locked(self);
      }
    }
    pthread_mutex_unlock(&m);
  }
  return picture_limit && (int)pictures >= picture_limit;
}
API(kernel32, QueryPerformanceFrequency, 1) { u32 p = A(0); if (p) S64(p, fixed_clock ? 1000000ull : 10000000ull); return 1; }
API(kernel32, QueryPerformanceCounter, 1) {
  u32 p = A(0);
  if (fixed_clock) { if (p) S64(p, (u64)pk_clock_ms() * 1000ull); return 1; }
  if (p) S64(p, 4000000000ull + (now_ns() - start_ns) / 100ull); return 1;
}
API(kernel32, GetTickCount, 0) { return pk_clock_ms(); }
API(winmm, timeGetTime, 0) { return pk_clock_ms(); }
void pk_rdtsc(C *c) { u64 t = now_ns(); c->r[0] = (u32)t; c->r[2] = (u32)(t >> 32); }
