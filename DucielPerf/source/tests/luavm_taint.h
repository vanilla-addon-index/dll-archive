/* Forced into every Lua 5.0.3 core file of test_luavm: the client's taint-aware
   object macros (docs/luavm.md section 3), so the stock code on the host keeps a
   taint word in TObject+4 and an owner like the client. The owner and "tainting
   on" are luavm_cur / luavm_on (tests/luavm_ref.c). */
#ifndef LUAVM_TAINT_H
#define LUAVM_TAINT_H

#include <string.h>
#include "lobject.h"

extern unsigned luavm_cur, luavm_on;
void *luavm_arena_realloc(void *b, size_t os, size_t s);
void luavm_arena_free(void *b, size_t os);

#define LUAVM_TW(o) (((unsigned *)(o))[1])

static TObject *luavm_setnil_(TObject *o) {
  o->tt = LUA_TNIL;
  LUAVM_TW(o) = luavm_cur;
  return o;
}

#undef setnvalue
#undef chgnvalue
#undef setpvalue
#undef setbvalue
#undef setsvalue
#undef setuvalue
#undef setthvalue
#undef setclvalue
#undef sethvalue
#undef setnilvalue
#undef setobj
#undef setobjs2s
#undef setobj2s
#undef setsvalue2s
#undef setobjt2t
#undef setobj2t
#undef setobj2n
#undef setsvalue2n

#define LUAVM_SETV(obj, T, field, x) \
  { TObject *i_o=(obj); i_o->tt=(T); LUAVM_TW(i_o)=luavm_cur; i_o->value.field=(x); }

#define setnvalue(obj,x) LUAVM_SETV(obj, LUA_TNUMBER, n, x)
#define chgnvalue(obj,x) { TObject *i_o=(obj); LUAVM_TW(i_o)=luavm_cur; i_o->value.n=(x); }
#define setpvalue(obj,x) LUAVM_SETV(obj, LUA_TLIGHTUSERDATA, p, x)
#define setbvalue(obj,x) LUAVM_SETV(obj, LUA_TBOOLEAN, b, x)
#define setsvalue(obj,x) LUAVM_SETV(obj, LUA_TSTRING, gc, cast(GCObject *, (x)))
#define setuvalue(obj,x) LUAVM_SETV(obj, LUA_TUSERDATA, gc, cast(GCObject *, (x)))
#define setthvalue(obj,x) LUAVM_SETV(obj, LUA_TTHREAD, gc, cast(GCObject *, (x)))
#define setclvalue(obj,x) LUAVM_SETV(obj, LUA_TFUNCTION, gc, cast(GCObject *, (x)))
#define sethvalue(obj,x) LUAVM_SETV(obj, LUA_TTABLE, gc, cast(GCObject *, (x)))
#define setnilvalue(obj) ((void)luavm_setnil_(obj))

/* setobj / setobj2t: the whole 16 bytes; a set taint word becomes the owner while
   tainting is on. */
#define setobj(obj1,obj2) \
  { const TObject *o2=(obj2); TObject *o1=(obj1); memcpy(o1, o2, 16); \
    if (LUAVM_TW(o1) && luavm_on) luavm_cur = LUAVM_TW(o1); }
/* setobj2s / setobjs2s: as setobj, and an unset taint word takes the owner. */
#define setobj2s(obj1,obj2) \
  { const TObject *o2=(obj2); TObject *o1=(obj1); memcpy(o1, o2, 16); \
    if (LUAVM_TW(o1)) { if (luavm_on) luavm_cur = LUAVM_TW(o1); } \
    else LUAVM_TW(o1) = luavm_cur; }
#define setobjs2s setobj2s
#define setsvalue2s setsvalue
#define setobjt2t setobj
#define setobj2t setobj
#define setobj2n setobj
#define setsvalue2n setsvalue

#endif
