/* test_luavm: the reference VM (stock Lua 5.0.3 lvm.c with the client's taint
   macros, tests/luavm_taint.h, forced in by the build), the static helpers the new
   VM needs exported, the taint globals, and a deterministic allocator.

   Deterministic allocator: one reserved range for the process, size classes
   with free lists, reset between runs. The same sequence of allocations gives the
   same addresses, so two runs (reference VM, new VM) of the same code see the same
   pointers: same `pairs` order over table keys, same tostring(table). */
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define luaV_execute luaV_execute_ref
#include "lvm.c"
#undef luaV_execute

unsigned luavm_cur, luavm_on;

/* --- Exports for the new VM's host policy (tests/test_luavm.cpp) ------------------- */
StkId luavm_ref_execute(lua_State *L) { return luaV_execute_ref(L); }
const TObject *luavm_h_index(lua_State *L, const TObject *t, TObject *key, int loop) {
  return luaV_index(L, t, key, loop);
}
const TObject *luavm_h_getnotable(lua_State *L, const TObject *t, TObject *key, int loop) {
  return luaV_getnotable(L, t, key, loop);
}
void luavm_h_arith(lua_State *L, StkId ra, const TObject *rb, const TObject *rc, int op) {
  Arith(L, ra, rb, rc, (TMS)op);
}
int luavm_h_callbintm(lua_State *L, const TObject *p1, const TObject *p2, StkId res, int event) {
  return call_binTM(L, p1, p2, res, (TMS)event);
}
int luavm_h_lessequal(lua_State *L, const TObject *l, const TObject *r) { return luaV_lessequal(L, l, r); }
void luavm_h_traceexec(lua_State *L) { traceexec(L); }
int luavm_h_gcdue(lua_State *L) { return G(L)->nblocks >= G(L)->GCthreshold; }
void luavm_h_forerror(lua_State *L, int which) {
  static const char *const msg[3] = {"`for' initial value must be a number", "`for' limit must be a number",
                                     "`for' step must be a number"};
  luaG_runerror(L, msg[which]);
}
const TObject *const luavm_nilobject = &luaO_nilobject;
/* The taint word of stack slot idx (1-based, or negative) of L. */
unsigned luavm_taintof(lua_State *L, int idx) {
  TObject *o = idx > 0 ? L->base + (idx - 1) : L->top + idx;
  return LUAVM_TW(o);
}
void luavm_settaintof(lua_State *L, int idx, unsigned t) {
  TObject *o = idx > 0 ? L->base + (idx - 1) : L->top + idx;
  LUAVM_TW(o) = t;
}

/* --- Deterministic allocator ------------------------------------------------------- */

#define ARENA_SIZE ((size_t)1200 << 20)
#define COMMIT_STEP ((size_t)4 << 20)
#define NSMALL 64 /* 16-byte classes up to 1 KB */
#define NLARGE 32 /* power-of-two classes above */
static char *g_arena, *g_bump, *g_committed;
static size_t g_arena_size;
static void *g_small[NSMALL + 1], *g_large[NLARGE];
size_t luavm_arena_used, luavm_arena_peak;
size_t luavm_arena_reserved(void) { return g_arena_size; }

static int classOf(size_t s, size_t *rounded) {
  if (s <= 16 * NSMALL) {
    size_t c = (s + 15) / 16;
    if (c == 0) c = 1;
    *rounded = c * 16;
    return (int)c;
  } else {
    int b = 11;
    while (((size_t)1 << b) < s) b++;
    *rounded = (size_t)1 << b;
    return 1000 + b;
  }
}
static void **listOf(int c) { return c < 1000 ? &g_small[c] : &g_large[c - 1000]; }

void luavm_arena_reset(void) {
  if (!g_arena) { /* one reservation for the whole process: every run starts at its base */
    for (g_arena_size = ARENA_SIZE; !g_arena && g_arena_size >= ((size_t)256 << 20); g_arena_size -= (size_t)64 << 20)
      g_arena = (char *)VirtualAlloc(NULL, g_arena_size, MEM_RESERVE, PAGE_READWRITE);
    if (!g_arena) {
      fprintf(stderr, "arena: cannot reserve address space\n");
      exit(3);
    }
  }
  if (g_committed > g_arena) VirtualFree(g_arena, (size_t)(g_committed - g_arena), MEM_DECOMMIT); /* zero again */
  g_bump = g_committed = g_arena;
  memset(g_small, 0, sizeof g_small);
  memset(g_large, 0, sizeof g_large);
  luavm_arena_used = luavm_arena_peak = 0;
}

static void *arenaAlloc(size_t s) {
  size_t r;
  int c = classOf(s, &r);
  void **l = listOf(c);
  if (*l) {
    void *p = *l;
    *l = *(void **)p;
    return p;
  }
  if (g_bump + r > g_arena + g_arena_size) return NULL;
  while (g_bump + r > g_committed) {
    if (!VirtualAlloc(g_committed, COMMIT_STEP, MEM_COMMIT, PAGE_READWRITE)) return NULL;
    g_committed += COMMIT_STEP;
  }
  void *p = g_bump;
  g_bump += r;
  return p;
}

void luavm_arena_free(void *b, size_t os) {
  size_t r;
  if (!b) return;
  int c = classOf(os, &r);
  void **l = listOf(c);
  *(void **)b = *l;
  *l = b;
  luavm_arena_used -= r;
}

void *luavm_arena_realloc(void *b, size_t os, size_t s) {
  size_t ro = 0, rn;
  int co = b ? classOf(os, &ro) : -1;
  int cn = classOf(s, &rn);
  if (b && co == cn) return b;
  void *p = arenaAlloc(s);
  if (!p) return NULL;
  luavm_arena_used += rn;
  if (luavm_arena_used > luavm_arena_peak) luavm_arena_peak = luavm_arena_used;
  if (b) {
    memcpy(p, b, os < s ? os : s);
    luavm_arena_free(b, os);
  }
  return p;
}
