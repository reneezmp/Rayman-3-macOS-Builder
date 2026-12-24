/* COM objects: a block of guest memory that starts with a pointer to a table of methods.
 * A library describes each interface once as a ComKind. Method 0, 1, 2 are always QueryInterface, AddRef, Release. */
#ifndef PK_COM_H
#define PK_COM_H
#include "win.h"
typedef struct { const char *name; int argc; } ComMethod;       /* argc counts the object itself, which is the first argument */
struct ComKind {
  const char *name; const ComMethod *methods; int n;
  u32 (*call)(C *c, int method);    /* the arguments are A(0) = the object, A(1)... */
  void (*gone)(u32 obj);            /* the last user let go; the memory is freed right after. May be 0 */
  u32 table;                        /* guest address of the method table, made at first use */
  int log;                          /* 1 + the number of method 0 in the log of calls. 0 = not in the log */
  void (*log_more)(C *c, int method, int after);      /* adds what the arguments point at, with com_log. after: the call is done. May be 0 */
  void (*done)(C *c, int method);   /* after each call, when it is in the log. May be 0 */
};
/* refs: held by the game. bound: in use by another object of the kit, which the game must not notice: some games let go of an object until the answer is 0. */
typedef struct { u32 vtable, refs, bound; } ComHeader;          /* an object's own data comes after this */
u32 com_new(ComKind *k, u32 size);  /* zeroed, one reference. size includes the header */
u32 com_ref(u32 obj);
u32 com_release(ComKind *k, u32 obj);
void com_bind(u32 obj); void com_unbind(ComKind *k, u32 obj);   /* 0 is allowed */
u32 com_basic(C *c, ComKind *k, int method);                    /* the usual answers of method 0, 1, 2: the object has one interface only */
u32 com_call(C *c, ComKind *k, int method);

/* The log of calls (PK_COMLOG=<file>) is a file of 32-bit values, to compare with a recording of the original. For each call, in this order:
 *   before: 0xC0000000|method number, serial, thread number, clock in ms, return address, all argc arguments
 *   after:  0xD0000000|method number, serial, result (eax)
 * serial counts all calls, so calls inside calls can be matched. More data follows its part of the call: 0xE0000000|argument number<<16|count, then count values. */
void com_log(u32 value);
void com_log_values(int argument, u32 p, int count);            /* 0xE...: what p points at */
#endif
