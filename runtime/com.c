/* COM objects, their method tables and the call log. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "win.h"
#include "com.h"
u32 dsound_queryinterface(u32 obj, u32 iid);

static FILE *log_file;
static u32 log_buf[65536];
static int log_n;
static u32 serial;
static u32 tables[COM_KINDS];

int win_com_method(const char *name) {
  int n = (int)(sizeof com_methods / sizeof com_methods[0]);
  for (int i = 0; i < n; i++) if (!strcmp(com_methods[i].name, name)) return i;
  return -1;
}
int win_com_argc(int id) { return id >= 0 && id < (int)(sizeof com_methods / sizeof com_methods[0]) ? com_methods[id].argc : 0; }
static void log_put(u32 v) {
  if (!log_file) return;
  log_buf[log_n++] = v;
  if (log_n == (int)(sizeof log_buf / sizeof log_buf[0])) { fwrite(log_buf, 4, (size_t)log_n, log_file); log_n = 0; }
}
static void log_flush(void) {
  if (log_file && log_n) { fwrite(log_buf, 4, (size_t)log_n, log_file); log_n = 0; }
  if (log_file) fflush(log_file);
}
void com_init(void) {
  const char *p = getenv("R3_COMLOG");
  if (p && *p) { log_file = fopen(p, "wb"); if (!log_file) r3_die("cannot open COM log %s", p); }
}
static int kind_of(int id) {
  int k = 0;
  while (k + 1 < COM_KINDS && id >= com_first[k + 1]) k++;
  return k;
}
static u32 method_table(int kind) {
  if (tables[kind]) return tables[kind];
  int n = com_first[kind + 1] - com_first[kind];
  u32 t = r3_guest_alloc((u32)n * 4, 1); if (!t) r3_die("out of guest memory for a method table");
  for (int i = 0; i < n; i++) S32(t + 4u * (u32)i, win_token("com", com_methods[com_first[kind] + i].name));
  tables[kind] = t; return t;
}
u32 com_new(int kind, u32 size) {
  if (size < sizeof(ComHeader)) size = sizeof(ComHeader);
  u32 o = r3_guest_alloc(size, 1); if (!o) return 0;
  ComHeader *h = (ComHeader *)(M + o);
  h->vtable = method_table(kind); h->kind = (u32)kind; h->refs = 1; h->bound = 0;
  return o;
}
u32 com_ref(u32 obj) {
  if (!obj) return 0;
  ComHeader *h = (ComHeader *)(M + obj);
  return ++h->refs;
}
static void com_destroy(u32 obj) {
  int kind = (int)((ComHeader *)(M + obj))->kind;
  if (kind == COM_SOUNDBUFFER && dsound_release_buffer(obj)) return;
  if (kind == COM_DEVICE || kind == COM_TEXTURE || kind == COM_SURFACE || kind == COM_BUFFER) d3d8_released(obj, kind);
  r3_guest_free(obj);
}
/* When the game leaves a level, it releases each texture until the answer is 0, also one that the device still uses. So the use by the device
   is counted apart and not shown in the answer, and the object lives until both are over. */
void com_bind(u32 obj) { if (obj) ((ComHeader *)(M + obj))->bound++; }
void com_unbind(u32 obj) {
  if (!obj) return;
  ComHeader *h = (ComHeader *)(M + obj);
  if (--h->bound == 0 && !h->refs) com_destroy(obj);
}
u32 com_release(u32 obj) {
  if (!obj) return 0;
  ComHeader *h = (ComHeader *)(M + obj);
  if (h->refs <= 1) {
    h->refs = 0;
    if (!h->bound) com_destroy(obj);
    return 0;
  }
  return --h->refs;
}

static void log_more(C *c, int id, int after);
static void log_before(C *c, int id, u32 ser) {
  u32 sp = c->r[4];
  log_put(0xC0000000u | (u32)id); log_put(ser); log_put((u32)r3_current_tid()); log_put(r3_clock_read()); log_put(L32(sp));
  int argc = com_methods[id].argc;
  for (int i = 0; i < argc; i++) log_put(L32(sp + 4u + 4u * (u32)i));
  log_more(c, id, 0);
}
static void log_more(C *c, int id, int after) {
  u32 sp = c->r[4];
  int n = (int)(sizeof com_extra / sizeof com_extra[0]);
  for (int i = 0; i < n; i++) {
    if (com_extra[i].method != id || com_extra[i].after != after) continue;
    u32 p = L32(sp + 4u + 4u * (u32)com_extra[i].arg);
    if (p <= 0xffffu) continue;
    log_put(0xE0000000u | ((u32)com_extra[i].arg << 16) | com_extra[i].count);
    for (int j = 0; j < com_extra[i].count; j++) log_put(L32(p + 4u * (u32)j));
  }
}
static void log_after(C *c, int id, u32 ser, u32 r) {
  log_put(0xD0000000u | (u32)id); log_put(ser); log_put(r);
  log_more(c, id, 1);
  if (id == com_first[COM_SURFACE] + 10) {
    u32 w, h, fmt, sum;
    if (d3d8_take_unlock(&w, &h, &fmt, &sum)) {
      log_put(0xE0FF0004u); log_put(w); log_put(h); log_put(fmt); log_put(sum);
    }
  }
}

static u32 dispatch(C *c, int id, int kind, int index) {
  u32 obj = A(0);
  if (index == 0) {
    u32 out = A(2);
    if (kind == COM_SOUNDBUFFER) { u32 q = dsound_queryinterface(obj, A(1)); if (q) { if (out) S32(out, q); return 0; } }
    com_ref(obj); if (out) S32(out, obj); return 0;
  }
  if (index == 1) return com_ref(obj);
  if (index == 2) return com_release(obj);
  switch (kind) {
    case COM_D3D: case COM_DEVICE: case COM_TEXTURE: case COM_SURFACE: case COM_BUFFER: case COM_CUBE:
      return d3d8_call(c, id);
    case COM_INPUT: case COM_INPUTDEVICE:
      return dinput_call(c, id);
    case COM_SOUND: case COM_SOUNDBUFFER: case COM_NOTIFY:
      return dsound_call(c, id);
    default:
      r3_die("unknown COM object kind %d", kind); return 0;
  }
}
u32 com_call(C *c, int id) {
  int kind = kind_of(id), index = id - com_first[kind];
  int silent = kind == COM_NOTIFY;                  /* not in the recording */
  u32 ser = silent ? 0 : ++serial;
  if (log_file && !silent) log_before(c, id, ser);
  u32 r = dispatch(c, id, kind, index);
  if (log_file && !silent) log_after(c, id, ser, r);
  if (id == com_first[COM_DEVICE] + 15) {
    int last = r3_clock_present();
    if (last) { log_flush(); if (log_file) { fclose(log_file); log_file = 0; } exit(0); }
  }
  return r;
}
