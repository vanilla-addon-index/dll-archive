// Lua VM rewrite (docs/luavm.md): the client's luaV_execute (0x6F8720) and its
// table lookups, rebuilt from the disassembly with computed-goto dispatch and
// `pc` / `base` / `k` in registers. No game dependency: the client's helpers
// come in through a policy class P (perf_luavm.cpp for the game, the host test
// for stock Lua 5.0.3, whose 32-bit layouts are the same).
//
// The client's VM is stock Lua 5.0.2 code built with Blizzard's taint-aware
// object macros; every copy and every new value below follows the rule the
// client applies at that site (docs/luavm.md section 3):
//   rcopy  setobj2s / setobjs2s: copy; a set taint word becomes the owner
//          while tainting is on, an unset one takes the owner
//   scopy  setobj / setobj2t:   copy; a set taint word becomes the owner
//          while tainting is on (the destination keeps the source's word)
//   stamp  set*value, chgnvalue: the destination's taint word = the owner
// The owner and "tainting on" stay in memory (P::cur, P::on): the engine and
// the helpers read and write them.
//
// `pc` lives in a register; ldebug reads the interpreter's pc through
// ci->u.l.pc (error lines, hooks, tracebacks), which points at `slot` here, and
// `slot` is written before every call that can reach such code (SAVEPC).
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <emmintrin.h>

namespace luavm {

// --- Layouts (32-bit; client = stock 5.0 plus the taint word in TObject's padding) ----

enum : int { T_NIL = 0, T_BOOLEAN = 1, T_LIGHTUD = 2, T_NUMBER = 3, T_STRING = 4, T_TABLE = 5, T_FUNCTION = 6 };
enum : int { CI_C = 1, CI_HASFRAME = 2, CI_CALLING = 4, CI_SAVEDPC = 8, CI_YIELD = 16 };
enum : int { MASK_CALL = 1, MASK_LINE = 4, MASK_COUNT = 8 };
enum : int { TM_ADD = 5, TM_SUB = 6, TM_MUL = 7, TM_DIV = 8, TM_POW = 9, TM_UNM = 10 };
enum : int { MAXSTACK = 250, LFIELDS_PER_FLUSH = 32, MAXARG_sBx = 0x1FFFF };
enum : int { OP_GETUPVAL = 4, OP_CALL = 25, OP_SETLIST = 31 };

union Value {
    void *p;
    double n;
    int b;
    uint32_t w[2];
};
struct TObj {
    int tt;
    uint32_t taint;
    Value v;
};
struct Node {
    TObj key;
    TObj val;
    Node *next;
    uint32_t pad_;
};
struct Table {
    void *next;
    uint8_t tt, marked, flags, lsizenode;
    Table *metatable;
    TObj *array;
    Node *node;
    Node *firstfree;
    void *gclist;
    int sizearray;
};
struct TString {
    void *next;
    uint8_t tt, marked, reserved, pad_;
    uint32_t hash;
    uint32_t len;
};
struct Proto {
    void *next;
    uint8_t tt, marked, pad_[2];
    TObj *k;
    const uint32_t *code;
    Proto **p;
    int *lineinfo;
    void *locvars;
    void *upvalues;
    void *source;
    int sizeupvalues, sizek, sizecode, sizelineinfo, sizep, sizelocvars, lineDefined;
    void *gclist;
    uint8_t nups, numparams, is_vararg, maxstacksize;
};
struct UpVal {
    void *next;
    uint8_t tt, marked, pad_[2];
    TObj *v;
    TObj value;
};
struct LClosure {
    void *next;
    uint8_t tt, marked, isC, nupvalues;
    void *gclist;
    Proto *p;
    TObj g;
    UpVal *upvals[1];
};
struct CallInfo {
    TObj *base;
    TObj *top;
    int state;
    const uint32_t *savedpc;
    const uint32_t **pc;
    int tailcalls;
};
struct LState {
    void *next;
    uint8_t tt, marked, pad_[2];
    TObj *top;
    TObj *base;
    uint8_t *G;
    CallInfo *ci;
    TObj *stack_last;
    TObj *stack;
    int stacksize;
    CallInfo *end_ci;
    CallInfo *base_ci;
    uint16_t size_ci, nCcalls;
    uint8_t hookmask, allowhook, hookinit, pad2_;
    int basehookcount;
    int hookcount;
    void *hook;
    TObj gt;
    void *openupval;
};

static_assert(sizeof(TObj) == 16 && offsetof(TObj, v) == 8, "TObject");
static_assert(sizeof(Node) == 40 && offsetof(Node, next) == 0x20, "Node");
static_assert(offsetof(Table, lsizenode) == 7 && offsetof(Table, array) == 0xC && offsetof(Table, node) == 0x10 &&
                  offsetof(Table, sizearray) == 0x1C,
              "Table");
static_assert(offsetof(TString, hash) == 8, "TString");
static_assert(offsetof(Proto, k) == 8 && offsetof(Proto, code) == 0xC && offsetof(Proto, p) == 0x10 &&
                  offsetof(Proto, nups) == 0x44,
              "Proto");
static_assert(offsetof(UpVal, v) == 8, "UpVal");
static_assert(offsetof(LClosure, p) == 0xC && offsetof(LClosure, g) == 0x10 && offsetof(LClosure, upvals) == 0x20,
              "LClosure");
static_assert(sizeof(CallInfo) == 0x18 && offsetof(CallInfo, savedpc) == 0xC && offsetof(CallInfo, pc) == 0x10,
              "CallInfo");
static_assert(offsetof(LState, top) == 8 && offsetof(LState, base) == 0xC && offsetof(LState, ci) == 0x14 &&
                  offsetof(LState, hookmask) == 0x30 && offsetof(LState, hookcount) == 0x38 &&
                  offsetof(LState, gt) == 0x40 && offsetof(LState, openupval) == 0x50,
              "lua_State");

// --- Table lookups (luaH_getnum 0x6FA700, luaH_getstr 0x6FA760, luaH_get 0x6FA7A0,
// the generic lookup 0x6FA800 with luaO_rawequalObj 0x6F58B0 inlined). Pure: no taint,
// no allocation, no errors. A miss returns the client's luaO_nilobject (callers compare
// the pointer). ---------------------------------------------------------------------------

inline Node *nodeAt(const Table *t, uint32_t i) { return &t->node[i]; }
inline uint32_t sizeMask(const Table *t) { return (1u << t->lsizenode) - 1; }
// hashmod: n % ((sizenode - 1) | 1), unsigned (the client's `div`).
inline Node *hashMod(const Table *t, uint32_t n) { return nodeAt(t, n % (sizeMask(t) | 1)); }

// hashnum (0x6FA260): n + 1 (normalises -0), then the two words of the double added.
inline Node *hashNum(const Table *t, double n) {
    double m = n + 1.0;
    uint32_t a[2];
    memcpy(a, &m, 8);
    return hashMod(t, a[0] + a[1]);
}

// luaH_mainposition (0x6FA1A0).
inline Node *mainPosition(const Table *t, const TObj *key) {
    switch (key->tt) {
    case T_BOOLEAN: return nodeAt(t, (uint32_t)key->v.b & sizeMask(t));
    case T_NUMBER: return hashNum(t, key->v.n);
    case T_STRING: return nodeAt(t, ((const TString *)key->v.p)->hash & sizeMask(t));
    default: return hashMod(t, (uint32_t)(uintptr_t)key->v.p); // light userdata and GC objects
    }
}

// luaO_rawequalObj (0x6F58B0): same tag, then numbers by value, nil always, the rest by
// their first value word.
inline bool rawEqual(const TObj *a, const TObj *b) {
    if (a->tt != b->tt) return false;
    if (a->tt == T_NUMBER) return a->v.n == b->v.n;
    if (a->tt == T_NIL) return true;
    return a->v.p == b->v.p;
}

template <class P> inline const TObj *getNum(const Table *t, int key) {
    if ((uint32_t)(key - 1) < (uint32_t)t->sizearray) return &t->array[key - 1];
    double nk = (double)key;
    for (const Node *n = hashNum(t, nk); n; n = n->next)
        if (n->key.tt == T_NUMBER && n->key.v.n == nk) return &n->val;
    return P::nilObject();
}

template <class P> inline const TObj *getStr(const Table *t, const TString *key) {
    const Node *n = nodeAt(t, key->hash & sizeMask(t));
    do {
        if (n->key.tt == T_STRING && n->key.v.p == key) return &n->val;
        n = n->next;
    } while (n);
    return P::nilObject();
}

template <class P> inline const TObj *getAny(const Table *t, const TObj *key) {
    if (key->tt == T_NIL) return P::nilObject();
    for (const Node *n = mainPosition(t, key); n; n = n->next)
        if (rawEqual(&n->key, key)) return &n->val;
    return P::nilObject();
}

template <class P> inline const TObj *get(const Table *t, const TObj *key) {
    if (key->tt == T_STRING) return getStr<P>(t, (const TString *)key->v.p);
    if (key->tt == T_NUMBER) {
        // lua_number2int: the client's _ftol truncates; cvttsd2si is the same, and
        // gives the same 0x80000000 for out-of-range values and NaN.
        int k = _mm_cvttsd_si32(_mm_set_sd(key->v.n));
        if ((double)k == key->v.n) return getNum<P>(t, k);
    }
    return getAny<P>(t, key);
}

// --- The interpreter ----------------------------------------------------------------------

template <class P> struct Taint {
    // setobj2s / setobjs2s
    static inline void rcopy(TObj *d, const TObj *s) {
        TObj o;
        memcpy(&o, s, sizeof o);
        memcpy(d, &o, sizeof o);
        if (o.taint) {
            if (*P::on()) *P::cur() = o.taint;
        } else {
            d->taint = *P::cur();
        }
    }
    // setobj / setobj2t
    static inline void scopy(TObj *d, const TObj *s) {
        TObj o;
        memcpy(&o, s, sizeof o);
        memcpy(d, &o, sizeof o);
        if (o.taint && *P::on()) *P::cur() = o.taint;
    }
    static inline void stamp(TObj *o) { o->taint = *P::cur(); }
};

inline bool isFalse(const TObj *o) { return o->tt == T_NIL || (o->tt == T_BOOLEAN && o->v.b == 0); }

// Instruction fields (stock 5.0: op 0-5, C 6-14, B 15-23, A 24-31, Bx 6-23).
#define LVM_A(i) ((int)((i) >> 24))
#define LVM_B(i) ((int)(((i) >> 15) & 0x1FF))
#define LVM_C(i) ((int)(((i) >> 6) & 0x1FF))
#define LVM_BX(i) ((int)(((i) >> 6) & 0x3FFFF))
#define LVM_SBX(i) (LVM_BX(i) - MAXARG_sBx)
#ifndef LVM_TRACE
#define LVM_TRACE(L, pc, i) ((void)0)
#endif

// luaV_execute (0x6F8720). Returns the first result when the function that started this
// run returns, or nullptr (yield, or a runtime_check failure: as the client).
template <class P> TObj *execute(LState *L) {
    using T = Taint<P>;
    static void *const k_ops[64] = {
        &&op_move,     &&op_loadk,   &&op_loadbool, &&op_loadnil,  &&op_getupval, &&op_getglobal, &&op_gettable,
        &&op_setglobal, &&op_setupval, &&op_settable, &&op_newtable, &&op_self,     &&op_add,       &&op_sub,
        &&op_mul,      &&op_div,     &&op_pow,      &&op_unm,      &&op_not,      &&op_concat,    &&op_jmp,
        &&op_eq,       &&op_lt,      &&op_le,       &&op_test,     &&op_call,     &&op_call,      &&op_return,
        &&op_forloop,  &&op_tforloop, &&op_tforprep, &&op_setlist, &&op_setlist,  &&op_close,     &&op_closure,
        // 35-63: not opcodes; the client's switch skips them
        &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none,
        &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none,
        &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none, &&op_none};
    static_assert(sizeof k_ops / sizeof k_ops[0] == 64, "dispatch table");

    LClosure *cl;
    TObj *k, *base, *ra;
    const uint32_t *pc;
    uint32_t i;
    // What ci->u.l.pc points at. ldebug reads it during calls (error lines, hooks); the
    // freeze watchdog reads it from another thread (the line in its reports), so it is
    // also updated at every jump and return: never more than a basic block behind.
    const uint32_t *volatile slot = nullptr;

// `base` is kept in a register: every handler that calls a helper (which can move the
// stack: a metamethod, the GC shrinking it, a hook) reloads it before the next
// instruction (PROTECT, or RELOAD after the call).
#define SAVEPC() (slot = pc)
#define RELOAD() (base = L->base)
#define PROTECT(x)                                                                                                     \
    do {                                                                                                               \
        SAVEPC();                                                                                                      \
        x;                                                                                                             \
        RELOAD();                                                                                                      \
    } while (0)
#define RB() (base + LVM_B(i))
#define RKB() (LVM_B(i) < MAXSTACK ? base + LVM_B(i) : k + (LVM_B(i) - MAXSTACK))
#define RKC() (LVM_C(i) < MAXSTACK ? base + LVM_C(i) : k + (LVM_C(i) - MAXSTACK))
#define XRA() (L->base + LVM_A(i))
#define JUMP_NEXT() (pc += LVM_SBX(*pc) + 1, SAVEPC())
// Fetch, hooks, decode, dispatch: as the client's loop (0x6F8770), copied into every
// handler so each has its own indirect jump.
#define NEXT()                                                                                                         \
    do {                                                                                                               \
        i = *pc++;                                                                                                     \
        uint8_t hm_ = L->hookmask;                                                                                     \
        if (hm_ & (MASK_LINE | MASK_COUNT)) {                                                                          \
            if (--L->hookcount == 0 || (hm_ & MASK_LINE)) {                                                            \
                SAVEPC();                                                                                              \
                P::traceexec(L);                                                                                       \
                if (L->ci->state & CI_YIELD) {                                                                         \
                    L->ci->savedpc = pc - 1;                                                                           \
                    L->ci->state = CI_YIELD | CI_SAVEDPC;                                                              \
                    return nullptr;                                                                                    \
                }                                                                                                      \
                RELOAD();                                                                                              \
            }                                                                                                          \
        }                                                                                                              \
        ra = base + LVM_A(i);                                                                                          \
        LVM_TRACE(L, pc, i);                                                                                           \
        /* a different (empty) asm statement in each copy: stops clang merging the copies */                          \
        __asm__ volatile("# lvm dispatch %c0" ::"i"(__COUNTER__));                                                     \
        goto *k_ops[i & 0x3F];                                                                                         \
    } while (0)

callentry: // entry point when calling new functions (5.0.2: the pc slot is set here)
    L->ci->pc = (const uint32_t **)&slot;
    if (L->hookmask & MASK_CALL) P::callhook(L, 0, -1);
retentry: // entry point when returning to old functions
    L->ci->state = CI_HASFRAME;
    pc = L->ci->savedpc;
    SAVEPC();
    base = L->base;
    cl = (LClosure *)(base - 1)->v.p;
    k = cl->p->k;
    NEXT();

op_none:
    NEXT();
op_move:
    T::rcopy(ra, RB());
    NEXT();
op_loadk:
    T::rcopy(ra, k + LVM_BX(i));
    NEXT();
op_loadbool:
    ra->tt = T_BOOLEAN;
    T::stamp(ra);
    ra->v.b = LVM_B(i);
    if (LVM_C(i)) pc++;
    NEXT();
op_loadnil: {
    TObj *rb = RB();
    do {
        rb->tt = T_NIL;
        T::stamp(rb);
        rb--;
    } while (rb >= ra);
    NEXT();
}
op_getupval:
    T::rcopy(ra, cl->upvals[LVM_B(i)]->v);
    NEXT();
op_getglobal: {
    TObj *rb = k + LVM_BX(i);
    const TObj *v = getStr<P>((const Table *)cl->g.v.p, (const TString *)rb->v.p);
    if (v->tt != T_NIL) {
        T::rcopy(ra, v);
    } else {
        PROTECT(v = P::index(L, &cl->g, rb, 0));
        T::rcopy(base + LVM_A(i), v);
    }
    NEXT();
}
op_gettable: {
    TObj *rb = RB();
    TObj *rc = RKC();
    const TObj *v;
    if (rb->tt == T_TABLE) {
        v = get<P>((const Table *)rb->v.p, rc);
        if (v->tt != T_NIL) {
            T::rcopy(ra, v);
            NEXT();
        }
        PROTECT(v = P::index(L, rb, rc, 0));
    } else {
        PROTECT(v = P::getnotable(L, rb, rc, 0));
    }
    T::rcopy(base + LVM_A(i), v);
    NEXT();
}
op_setglobal:
    PROTECT(P::settable(L, &cl->g, k + LVM_BX(i), ra)); // the client's settable (ClassicAPI hooks it)
    NEXT();
op_setupval:
    T::scopy(cl->upvals[LVM_B(i)]->v, ra);
    NEXT();
op_settable:
    PROTECT(P::settable(L, ra, RKB(), RKC()));
    NEXT();
op_newtable: {
    int b = LVM_B(i);
    SAVEPC();
    Table *t = P::newtable(L, (b & 7) << (b >> 3), LVM_C(i));
    ra->tt = T_TABLE;
    T::stamp(ra);
    ra->v.p = t;
    if (P::gcDue(L)) PROTECT(P::collect(L));
    NEXT();
}
op_self: {
    TObj *rb = RB();
    TObj *rc = RKC();
    const TObj *v;
    if (rc->tt != T_STRING) return nullptr; // runtime_check
    T::rcopy(ra + 1, rb);
    if (rb->tt == T_TABLE) {
        v = getStr<P>((const Table *)rb->v.p, (const TString *)rc->v.p);
        if (v->tt != T_NIL) {
            T::rcopy(ra, v);
            NEXT();
        }
        PROTECT(v = P::index(L, rb, rc, 0));
    } else {
        PROTECT(v = P::getnotable(L, rb, rc, 0));
    }
    T::rcopy(base + LVM_A(i), v);
    NEXT();
}
#define LVM_ARITH(OPR, TM)                                                                                             \
    {                                                                                                                  \
        TObj *rb = RKB();                                                                                              \
        TObj *rc = RKC();                                                                                              \
        if (rb->tt == T_NUMBER && rc->tt == T_NUMBER) {                                                                \
            double r = rb->v.n OPR rc->v.n;                                                                            \
            ra->tt = T_NUMBER;                                                                                         \
            T::stamp(ra);                                                                                              \
            ra->v.n = r;                                                                                               \
        } else {                                                                                                       \
            PROTECT(P::arith(L, ra, rb, rc, TM));                                                                      \
        }                                                                                                              \
        NEXT();                                                                                                        \
    }
op_add:
    LVM_ARITH(+, TM_ADD)
op_sub:
    LVM_ARITH(-, TM_SUB)
op_mul:
    LVM_ARITH(*, TM_MUL)
op_div:
    LVM_ARITH(/, TM_DIV)
#undef LVM_ARITH
op_pow:
    PROTECT(P::arith(L, ra, RKB(), RKC(), TM_POW));
    NEXT();
op_unm: {
    const TObj *rb = RB();
    TObj temp;
    if (rb->tt != T_NUMBER) {
        SAVEPC();
        rb = P::tonumber(rb, &temp); // writes only temp
    }
    if (rb) {
        double r = -rb->v.n;
        ra->tt = T_NUMBER;
        T::stamp(ra);
        ra->v.n = r;
    } else {
        temp.tt = T_NIL;
        T::stamp(&temp);
        if (!P::callBinTM(L, RB(), &temp, ra, TM_UNM)) P::arithError(L, RB(), &temp);
        RELOAD();
    }
    NEXT();
}
op_not: {
    int res = isFalse(RB());
    ra->tt = T_BOOLEAN;
    T::stamp(ra);
    ra->v.b = res;
    NEXT();
}
op_concat: {
    int b = LVM_B(i), c = LVM_C(i);
    PROTECT(P::concat(L, c - b + 1, c)); // may move the stack
    T::rcopy(base + LVM_A(i), base + b);
    if (P::gcDue(L)) PROTECT(P::collect(L));
    NEXT();
}
op_jmp:
    pc += LVM_SBX(i);
    SAVEPC();
    NEXT();
op_eq: {
    // equalobj: same tag and luaV_equalval (0x6F8330). Its cases without a metamethod
    // are done here: nil, booleans, light userdata, numbers, strings (interned),
    // functions, threads, and tables / userdata that are the same object. Different
    // tables or userdata go to the client's function (__eq).
    TObj *rb = RKB();
    TObj *rc = RKC();
    int r;
    if (rb->tt != rc->tt) {
        r = 0;
    } else if ((rb->tt != T_TABLE && rb->tt != 7) || rb->v.p == rc->v.p) {
        r = rawEqual(rb, rc) ? 1 : 0;
    } else {
        PROTECT(r = P::equalval(L, rb, rc) ? 1 : 0);
    }
    if (r != LVM_A(i)) pc++;
    else JUMP_NEXT();
    NEXT();
}
op_lt: {
    // luaV_lessthan (0x6F8190): two numbers are compared here; strings (strcoll) and
    // metamethods go to the client's function.
    TObj *rb = RKB();
    TObj *rc = RKC();
    int r;
    if (rb->tt == T_NUMBER && rc->tt == T_NUMBER) r = rb->v.n < rc->v.n;
    else PROTECT(r = P::lessthan(L, rb, rc));
    if (r != LVM_A(i)) pc++;
    else JUMP_NEXT();
    NEXT();
}
op_le: { // luaV_lessequal (0x6F99E0): as LT
    TObj *rb = RKB();
    TObj *rc = RKC();
    int r;
    if (rb->tt == T_NUMBER && rc->tt == T_NUMBER) r = rb->v.n <= rc->v.n;
    else PROTECT(r = P::lessequal(L, rb, rc));
    if (r != LVM_A(i)) pc++;
    else JUMP_NEXT();
    NEXT();
}
op_test: {
    TObj *rb = RB();
    if (isFalse(rb) == LVM_C(i)) {
        pc++;
    } else {
        T::rcopy(ra, rb);
        JUMP_NEXT();
    }
    NEXT();
}
op_call: { // OP_CALL and OP_TAILCALL
    int b = LVM_B(i);
    int nresults = LVM_C(i) - 1;
    if (b != 0) L->top = ra + b; // else the previous instruction set top
    SAVEPC();
    TObj *first = P::precall(L, ra);
    if (first) {
        if (first > L->top) { // yield
            (L->ci - 1)->savedpc = pc;
            (L->ci - 1)->state = CI_SAVEDPC;
            return nullptr;
        }
        P::poscall(L, nresults, first); // a C function: adjust its results
        if (nresults >= 0) L->top = L->ci->top;
        RELOAD();
        NEXT();
    }
    if ((i & 0x3F) == OP_CALL) {
        (L->ci - 1)->savedpc = pc; // where to return
        (L->ci - 1)->state = CI_SAVEDPC | CI_CALLING;
    } else { // tail call: the new frame replaces the previous one
        base = (L->ci - 1)->base; // precall may have moved the stack
        ra = base + LVM_A(i);
        if (L->openupval) P::close(L, base);
        int aux;
        for (aux = 0; ra + aux < L->top; aux++) T::rcopy(base + aux - 1, ra + aux);
        L->top = base + aux;
        (L->ci - 1)->top = base + aux;
        (L->ci - 1)->savedpc = L->ci->savedpc;
        (L->ci - 1)->tailcalls++;
        (L->ci - 1)->state = CI_SAVEDPC;
        L->ci--;
        L->base = L->ci->base;
    }
    goto callentry;
}
op_return: {
    CallInfo *ci = L->ci - 1; // the previous frame
    int b = LVM_B(i);
    if (b != 0) L->top = ra + b - 1;
    if (L->openupval) {
        SAVEPC();
        P::close(L, base);
    }
    L->ci->state = CI_SAVEDPC;
    L->ci->savedpc = pc;
    if (!(ci->state & CI_CALLING)) return ra; // the caller was not this run
    int nresults = LVM_C(*(ci->savedpc - 1)) - 1;
    P::poscall(L, nresults, ra);
    if (nresults >= 0) L->top = L->ci->top;
    goto retentry;
}
op_forloop: {
    const TObj *plimit = ra + 1;
    const TObj *pstep = ra + 2;
    if (ra->tt != T_NUMBER) PROTECT(P::forError(L, 0));
    if (plimit->tt != T_NUMBER) { // luaV_tonumber writes into ra+1 / ra+2 only
        SAVEPC();
        if (!(plimit = P::tonumber(plimit, ra + 1))) P::forError(L, 1);
    }
    if (pstep->tt != T_NUMBER) {
        SAVEPC();
        if (!(pstep = P::tonumber(pstep, ra + 2))) P::forError(L, 2);
    }
    double step = pstep->v.n;
    double idx = ra->v.n + step;
    double limit = plimit->v.n;
    if (step > 0 ? idx <= limit : idx >= limit) {
        pc += LVM_SBX(i); // jump back
        SAVEPC();
        T::stamp(ra); // chgnvalue: the tag stays
        ra->v.n = idx;
    }
    NEXT();
}
op_tforloop: {
    int nvar = LVM_C(i) + 1;
    TObj *cb = ra + nvar + 2; // call base
    T::rcopy(cb, ra);
    T::rcopy(cb + 1, ra + 1);
    T::rcopy(cb + 2, ra + 2);
    L->top = cb + 3; // function and 2 arguments (state and index)
    PROTECT(P::call(L, cb, nvar));
    L->top = L->ci->top;
    ra = base + LVM_A(i) + 2; // final position of the first result
    cb = ra + nvar;
    do { // move the results into place
        nvar--;
        T::rcopy(ra + nvar, cb + nvar);
    } while (nvar > 0);
    if (ra->tt == T_NIL) pc++; // break the loop
    else JUMP_NEXT();          // jump back
    NEXT();
}
op_tforprep: // for compatibility only
    if (ra->tt == T_TABLE) {
        T::rcopy(ra + 1, ra);
        SAVEPC();
        const TString *s = P::newlstr(L, "next", 4); // allocates, never moves the stack
        T::rcopy(ra, getStr<P>((const Table *)L->gt.v.p, s));
        RELOAD(); // defensive: other DLLs hook string creation
    }
    pc += LVM_SBX(i);
    SAVEPC();
    NEXT();
op_setlist: { // OP_SETLIST and OP_SETLISTO
    if (ra->tt != T_TABLE) return nullptr; // runtime_check
    Table *h = (Table *)ra->v.p;
    int bc = LVM_BX(i);
    int n;
    if ((i & 0x3F) == OP_SETLIST) {
        n = (bc & (LFIELDS_PER_FLUSH - 1)) + 1;
    } else {
        n = (int)(L->top - ra) - 1;
        L->top = L->ci->top;
    }
    bc &= ~(LFIELDS_PER_FLUSH - 1);
    SAVEPC();
    for (; n > 0; n--) T::scopy(P::setnum(L, h, bc + n), ra + n); // tables grow, the stack does not
    RELOAD();
    NEXT();
}
op_close:
    PROTECT(P::close(L, ra));
    NEXT();
op_closure: {
    Proto *p = cl->p->p[LVM_BX(i)];
    int nup = p->nups;
    SAVEPC();
    LClosure *ncl = P::newLclosure(L, nup, &cl->g);
    ncl->p = p;
    for (int j = 0; j < nup; j++, pc++) {
        if ((*pc & 0x3F) == OP_GETUPVAL) ncl->upvals[j] = cl->upvals[LVM_B(*pc)];
        else ncl->upvals[j] = P::findupval(L, base + LVM_B(*pc)); // OP_MOVE
    }
    ra->tt = T_FUNCTION;
    T::stamp(ra);
    ra->v.p = ncl;
    if (P::gcDue(L)) PROTECT(P::collect(L));
    NEXT();
}

#undef SAVEPC
#undef RELOAD
#undef PROTECT
#undef RB
#undef RKB
#undef RKC
#undef XRA
#undef JUMP_NEXT
#undef NEXT
}

#undef LVM_A
#undef LVM_B
#undef LVM_C
#undef LVM_BX
#undef LVM_SBX

} // namespace luavm
