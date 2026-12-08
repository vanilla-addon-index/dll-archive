// test_luavm: the rebuilt Lua VM (src/modules/luavm_core.h) against the reference VM
// (stock Lua 5.0.3 lvm.c with the client's taint macros, tests/luavm_ref.c), both in
// one 32-bit stock Lua 5.0.3 whose layouts are the client's (docs/luavm.md).
//
//   test_luavm selftest <dir>        tests/luavm/opcodes.lua under both VMs (results,
//                                    taint words, owner, line-hook trace) and the table
//                                    lookups against luaH_get / getstr / getnum
//   test_luavm corpus <name> <files|@list>...
//                                    load real addon code on a stub WoW API under both
//                                    VMs, then call every global function; compare every
//                                    result, error message, owner and a digest of all
//                                    globals (values and taint words); then time the
//                                    loads under each VM
//   test_luavm bench                 microbenchmarks (src/modules/luavm_bench.h): time per VM
//                                    and ratio
//
// The allocator is deterministic (luavm_ref.c), so both runs see the same addresses.
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

extern unsigned luavm_cur, luavm_on;
extern size_t luavm_arena_peak;
void luavm_arena_reset(void);
size_t luavm_arena_reserved(void);
extern size_t luavm_arena_used;
void *luavm_ref_execute(lua_State *L);
const void *luavm_h_index(lua_State *L, const void *t, void *key, int loop);
const void *luavm_h_getnotable(lua_State *L, const void *t, void *key, int loop);
void luavm_h_arith(lua_State *L, void *ra, const void *rb, const void *rc, int op);
int luavm_h_callbintm(lua_State *L, const void *p1, const void *p2, void *res, int event);
int luavm_h_lessequal(lua_State *L, const void *l, const void *r);
void luavm_h_traceexec(lua_State *L);
int luavm_h_gcdue(lua_State *L);
void luavm_h_forerror(lua_State *L, int which);
extern const void *const luavm_nilobject;
unsigned luavm_taintof(lua_State *L, int idx);
void luavm_settaintof(lua_State *L, int idx, unsigned t);

// Stock 5.0.3 (C linkage).
const void *luaV_tonumber(const void *obj, void *n);
void luaV_settable(lua_State *L, const void *t, void *key, void *val);
void luaG_aritherror(lua_State *L, const void *p1, const void *p2);
void luaV_concat(lua_State *L, int total, int last);
int luaV_equalval(lua_State *L, const void *t1, const void *t2);
int luaV_lessthan(lua_State *L, const void *l, const void *r);
void *luaD_precall(lua_State *L, void *func);
void luaD_poscall(lua_State *L, int wanted, void *first);
void luaD_call(lua_State *L, void *func, int nresults);
void luaD_callhook(lua_State *L, int event, int line);
void *luaS_newlstr(lua_State *L, const char *s, size_t l);
void *luaH_new(lua_State *L, int narray, int lnhash);
void *luaH_setnum(lua_State *L, void *t, int key);
const void *luaH_get(const void *t, const void *key);
const void *luaH_getstr(const void *t, const void *key);
const void *luaH_getnum(const void *t, int key);
void *luaF_newLclosure(lua_State *L, int nelems, void *e);
void *luaF_findupval(lua_State *L, void *level);
void luaF_close(lua_State *L, void *level);
void luaC_collectgarbage(lua_State *L);
}

#include "../src/modules/luavm_bench.h"
#include "../src/modules/luavm_core.h"

using luavm::LClosure;
using luavm::LState;
using luavm::Table;
using luavm::TObj;
using luavm::TString;
using luavm::UpVal;

namespace {

lua_State *S(LState *L) { return (lua_State *)L; }

struct HostP {
    static const TObj *nilObject() { return (const TObj *)luavm_nilobject; }
    static uint32_t *cur() { return &luavm_cur; }
    static const uint32_t *on() { return &luavm_on; }
    static bool gcDue(LState *L) { return luavm_h_gcdue(S(L)) != 0; }
    static void collect(LState *L) { luaC_collectgarbage(S(L)); }
    static const TObj *index(LState *L, const TObj *t, TObj *key, int loop) {
        return (const TObj *)luavm_h_index(S(L), t, key, loop);
    }
    static const TObj *getnotable(LState *L, const TObj *t, TObj *key, int loop) {
        return (const TObj *)luavm_h_getnotable(S(L), t, key, loop);
    }
    static void settable(LState *L, const TObj *t, TObj *key, TObj *val) { luaV_settable(S(L), t, key, val); }
    static void arith(LState *L, TObj *ra, const TObj *rb, const TObj *rc, int op) {
        luavm_h_arith(S(L), ra, rb, rc, op);
    }
    static const TObj *tonumber(const TObj *obj, TObj *n) { return (const TObj *)luaV_tonumber(obj, n); }
    static int callBinTM(LState *L, const TObj *p1, const TObj *p2, TObj *res, int event) {
        return luavm_h_callbintm(S(L), p1, p2, res, event);
    }
    static void arithError(LState *L, const TObj *p1, const TObj *p2) { luaG_aritherror(S(L), p1, p2); }
    static void concat(LState *L, int total, int last) { luaV_concat(S(L), total, last); }
    static int equalval(LState *L, const TObj *a, const TObj *b) { return luaV_equalval(S(L), a, b); }
    static int lessthan(LState *L, const TObj *a, const TObj *b) { return luaV_lessthan(S(L), a, b); }
    static int lessequal(LState *L, const TObj *a, const TObj *b) { return luavm_h_lessequal(S(L), a, b); }
    static TObj *precall(LState *L, TObj *func) { return (TObj *)luaD_precall(S(L), func); }
    static void poscall(LState *L, int wanted, TObj *first) { luaD_poscall(S(L), wanted, first); }
    static void call(LState *L, TObj *func, int nresults) { luaD_call(S(L), func, nresults); }
    static void callhook(LState *L, int event, int line) { luaD_callhook(S(L), event, line); }
    static void traceexec(LState *L) { luavm_h_traceexec(S(L)); }
    static const TString *newlstr(LState *L, const char *s, size_t l) {
        return (const TString *)luaS_newlstr(S(L), s, l);
    }
    static Table *newtable(LState *L, int narray, int lnhash) { return (Table *)luaH_new(S(L), narray, lnhash); }
    static TObj *setnum(LState *L, Table *t, int key) { return (TObj *)luaH_setnum(S(L), t, key); }
    static LClosure *newLclosure(LState *L, int nup, TObj *e) { return (LClosure *)luaF_newLclosure(S(L), nup, e); }
    static UpVal *findupval(LState *L, TObj *level) { return (UpVal *)luaF_findupval(S(L), level); }
    static void close(LState *L, TObj *level) { luaF_close(S(L), level); }
    static void forError(LState *L, int which) { luavm_h_forerror(S(L), which); }
};

int g_vm; // 0: reference, 1: new

} // namespace

extern "C" void *luaV_execute(lua_State *L) {
    return g_vm ? (void *)luavm::execute<HostP>((LState *)L) : luavm_ref_execute(L);
}

namespace {

double now() {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

std::string readFile(const std::string &path) {
    std::string s;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return s;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    return s;
}

uint64_t fnv(const void *p, size_t n, uint64_t h = 1469598103934665603ull) {
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

// --- Functions given to the test Lua code ------------------------------------------------

std::vector<std::string> *g_out; // events of the current run
uint64_t g_ticks, g_budget;
std::vector<std::string> *g_trace; // line hook trace (selftest)
uint32_t g_lookups, g_lookup_bad;

int l_out(lua_State *L) { // out(...): one event line, values joined with tabs
    std::string s;
    int n = lua_gettop(L);
    for (int i = 1; i <= n; i++) {
        if (i > 1) s += '\t';
        size_t len;
        if (lua_type(L, i) == LUA_TNUMBER) {
            char b[40];
            snprintf(b, sizeof b, "%.17g", lua_tonumber(L, i));
            s += b;
        } else if (lua_isstring(L, i)) {
            const char *p = lua_tostring(L, i);
            len = lua_strlen(L, i);
            s.append(p, len);
        } else {
            s += lua_typename(L, lua_type(L, i));
        }
    }
    if (g_out) g_out->push_back(s);
    if (getenv("LUAVM_VERBOSE")) printf("[vm %d] %s\n", g_vm, s.c_str());
    return 0;
}
int l_mk(lua_State *L) { // mk(v, t): v with taint word t
    lua_settop(L, 2);
    unsigned t = (unsigned)lua_tonumber(L, 2);
    lua_pop(L, 1);
    luavm_settaintof(L, 1, t);
    return 1;
}
int l_tw(lua_State *L) { // tw(v): the taint word v arrived with
    lua_pushnumber(L, luavm_taintof(L, 1));
    return 1;
}
int l_owner(lua_State *L) {
    lua_pushnumber(L, luavm_cur);
    return 1;
}
int l_setowner(lua_State *L) {
    luavm_cur = (unsigned)luaL_checknumber(L, 1);
    return 0;
}
int l_tainton(lua_State *L) {
    luavm_on = lua_toboolean(L, 1) ? 1 : 0;
    return 0;
}
// lookupcheck(t, k): the inlined lookups against stock luaH_get / getstr / getnum.
int l_lookupcheck(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_settop(L, 2);
    LState *LS = (LState *)L;
    const TObj *t = LS->base, *k = LS->base + 1;
    const Table *h = (const Table *)t->v.p;
    g_lookups++;
    bool bad = luavm::get<HostP>(h, k) != (const TObj *)luaH_get(h, k);
    if (k->tt == luavm::T_STRING)
        bad |= luavm::getStr<HostP>(h, (const TString *)k->v.p) != (const TObj *)luaH_getstr(h, k->v.p);
    if (k->tt == luavm::T_NUMBER && k->v.n >= -2e9 && k->v.n <= 2e9) {
        int n = (int)k->v.n;
        if ((double)n == k->v.n) bad |= luavm::getNum<HostP>(h, n) != (const TObj *)luaH_getnum(h, n);
    }
    if (bad) g_lookup_bad++;
    lua_pushboolean(L, !bad);
    return 1;
}
int l_clock(lua_State *L) {
    lua_pushnumber(L, now());
    return 1;
}

void budgetHook(lua_State *L, lua_Debug *) {
    if (++g_ticks > g_budget) luaL_error(L, "budget exceeded");
}
void lineHook(lua_State *L, lua_Debug *ar) {
    if (!g_trace) return;
    lua_getinfo(L, "Sl", ar);
    char b[160];
    snprintf(b, sizeof b, "%d %s:%d", ar->event, ar->short_src, ar->currentline);
    g_trace->push_back(b);
}

int atPanic(lua_State *L) {
    printf("lua panic (error outside pcall, vm %d, arena %u of %u MB): %s\n", g_vm, (unsigned)(luavm_arena_used >> 20),
           (unsigned)(luavm_arena_reserved() >> 20), lua_tostring(L, -1) ? lua_tostring(L, -1) : "?");
    return 0;
}

lua_State *newState() {
    lua_State *L = lua_open();
    lua_atpanic(L, atPanic);
    luaopen_base(L);
    luaopen_table(L);
    luaopen_string(L);
    luaopen_math(L);
    lua_settop(L, 0);
    lua_register(L, "out", l_out);
    lua_register(L, "mk", l_mk);
    lua_register(L, "tw", l_tw);
    lua_register(L, "owner", l_owner);
    lua_register(L, "setowner", l_setowner);
    lua_register(L, "tainton", l_tainton);
    lua_register(L, "lookupcheck", l_lookupcheck);
    lua_register(L, "clock", l_clock);
    return L;
}

void freshRun(int vm) {
    g_vm = vm;
    luavm_arena_reset();
    srand(1);
    luavm_cur = 0;
    luavm_on = 0;
    g_ticks = 0;
}

// --- Digest of a table graph (values and taint words) -------------------------------------
struct Digest {
    uint64_t hash = 1469598103934665603ull;
    uint64_t lines = 0;
    std::vector<std::string> text; // the first lines, for reports
    void add(const std::string &s) {
        hash = fnv(s.data(), s.size(), hash);
        hash = fnv("\n", 1, hash);
        if (text.size() < 400000) text.push_back(s);
        lines++;
    }
};

std::string repr(lua_State *L, int i) {
    char b[64];
    switch (lua_type(L, i)) {
    case LUA_TNIL: return "nil";
    case LUA_TBOOLEAN: return lua_toboolean(L, i) ? "true" : "false";
    case LUA_TNUMBER: {
        double d = lua_tonumber(L, i);
        uint64_t u;
        memcpy(&u, &d, 8);
        snprintf(b, sizeof b, "n:%.17g/%016llx", d, (unsigned long long)u);
        return b;
    }
    case LUA_TSTRING: {
        size_t n = lua_strlen(L, i);
        const char *p = lua_tostring(L, i);
        if (n <= 120) return "s:" + std::string(p, n);
        snprintf(b, sizeof b, "s#%u:%016llx", (unsigned)n, (unsigned long long)fnv(p, n));
        return b;
    }
    default:
        snprintf(b, sizeof b, "%s:%p", lua_typename(L, lua_type(L, i)), lua_topointer(L, i));
        return b;
    }
}

// Walks every table reachable from the value on top of the stack (breadth first, keys
// sorted), with taint words. Tainting is off meanwhile, so the API's copies show the
// stored words unchanged.
void digestFrom(lua_State *L, Digest &d) {
    unsigned on = luavm_on, cur = luavm_cur;
    luavm_on = 0;
    luavm_cur = 0;
    lua_newtable(L); // seen: table -> id
    int seen = lua_gettop(L);
    lua_pushvalue(L, seen - 1);
    std::vector<int> queue; // registry refs
    int nextId = 1;
    lua_pushvalue(L, -1);
    lua_pushnumber(L, nextId++);
    lua_rawset(L, seen);
    queue.push_back(luaL_ref(L, LUA_REGISTRYINDEX));
    for (size_t qi = 0; qi < queue.size(); qi++) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, queue[qi]);
        int t = lua_gettop(L);
        struct E {
            std::string k, line;
        };
        std::vector<E> es;
        lua_pushnil(L);
        while (lua_next(L, t)) {
            std::string k = repr(L, -2);
            char tk[16], tv[16];
            snprintf(tk, sizeof tk, "%x", luavm_taintof(L, -2));
            snprintf(tv, sizeof tv, "%x", luavm_taintof(L, -1));
            std::string v;
            if (lua_type(L, -1) == LUA_TTABLE) {
                lua_pushvalue(L, -1);
                lua_rawget(L, seen);
                if (lua_isnil(L, -1)) {
                    lua_pop(L, 1);
                    lua_pushvalue(L, -1);
                    lua_pushnumber(L, nextId);
                    lua_rawset(L, seen);
                    char b[24];
                    snprintf(b, sizeof b, "T%d", nextId++);
                    v = b;
                    lua_pushvalue(L, -1);
                    queue.push_back(luaL_ref(L, LUA_REGISTRYINDEX));
                } else {
                    char b[24];
                    snprintf(b, sizeof b, "T%d", (int)lua_tonumber(L, -1));
                    v = b;
                    lua_pop(L, 1);
                }
            } else {
                v = repr(L, -1);
            }
            es.push_back({k, k + "/" + tk + " = " + v + "/" + tv});
            lua_pop(L, 1);
        }
        std::sort(es.begin(), es.end(), [](const E &a, const E &b) { return a.k < b.k; });
        char h[32];
        snprintf(h, sizeof h, "T%u {", (unsigned)(qi + 1));
        d.add(h);
        for (auto &e : es) d.add(e.line);
        lua_pop(L, 1);
    }
    for (int r : queue) luaL_unref(L, LUA_REGISTRYINDEX, r);
    lua_settop(L, seen - 1);
    luavm_on = on;
    luavm_cur = cur;
}

// --- The stub WoW environment for corpus runs -----------------------------------------
// Unknown globals are `stub`: indexing it gives stub, calling it gives a new object (a
// real table that keeps its fields, so `f = CreateFrame(...); f.x = 1; function
// f:OnEvent() end` works and its functions can be called later). Unknown fields of an
// object are stub too; arithmetic and comparisons on them give stub / false.
const char *k_stub_env = R"(
local stub
local mt, objmt = {}, {}
local function s() return stub end
local function f() return false end
mt.__index = s
mt.__newindex = function(t, k, v) end
mt.__call = function() return setmetatable({}, objmt) end
mt.__add, mt.__sub, mt.__mul, mt.__div, mt.__pow, mt.__unm, mt.__concat = s, s, s, s, s, s, s
mt.__lt, mt.__le = f, f
objmt.__index = s
objmt.__add, objmt.__sub, objmt.__mul, objmt.__div, objmt.__pow, objmt.__unm, objmt.__concat = s, s, s, s, s, s, s
objmt.__lt, objmt.__le = f, f
stub = setmetatable({}, mt)
setmetatable(_G, { __index = s })
)";

std::string callResult(lua_State *L, int status, int base) {
    std::string s = status ? "ERR " : "ok";
    if (status) {
        const char *m = lua_tostring(L, -1);
        s += m ? m : "(non-string error)";
    } else {
        for (int i = base; i <= lua_gettop(L); i++) s += " " + repr(L, i);
    }
    char b[32];
    snprintf(b, sizeof b, " owner=%x", luavm_cur);
    return s + b;
}

struct RunResult {
    std::vector<std::string> events;
    Digest digest;
    double loadSeconds = 0;
    uint64_t ticks = 0;
    size_t peak = 0;
    int loadErrors = 0, calls = 0, callErrors = 0;
};

// One corpus run: the files in order, then every Lua function reachable from _G (three
// tables deep), each on an instruction budget, with tainting on.
void corpusRun(int vm, const std::vector<std::string> &files, const std::vector<std::string> &src, bool check,
               RunResult &r) {
    freshRun(vm);
    lua_State *L = newState();
    if (luaL_loadbuffer(L, k_stub_env, strlen(k_stub_env), "=stub") || lua_pcall(L, 0, 0, 0)) {
        printf("stub env failed: %s\n", lua_tostring(L, -1));
        exit(2);
    }
    // Checked runs: a budget hook every 100 instructions. Timing runs: a cheap safety net
    // every 1,000,000 (a main chunk that loops forever on stub values).
    lua_sethook(L, budgetHook, LUA_MASKCOUNT, check ? 100 : 1000000);
    luavm_on = check ? 1 : 0;
    double t0 = now();
    for (size_t i = 0; i < files.size(); i++) {
        luavm_cur = check ? (unsigned)(i + 1) : 0;
        g_ticks = 0;
        g_budget = check ? 20000000 : 2000; // 2e9 instructions
        if (check && getenv("LUAVM_LOAD_BUDGET")) g_budget = strtoull(getenv("LUAVM_LOAD_BUDGET"), nullptr, 10);
        std::string name = "@" + files[i];
        int st = luaL_loadbuffer(L, src[i].data(), src[i].size(), name.c_str());
        if (!st) st = lua_pcall(L, 0, 0, 0);
        if (st) r.loadErrors++;
        if (check) r.events.push_back(files[i] + ": " + callResult(L, st, 1));
        lua_settop(L, 0);
    }
    r.loadSeconds = now() - t0;
    if (check) {
        // Every Lua function reachable from _G through string keys, up to three tables
        // deep (pfUI.api.x, BigWigs modules...), each once, sorted by path.
        std::vector<std::pair<std::string, int>> fns; // (path, registry ref)
        lua_newtable(L); // seen tables and functions
        int seen = lua_gettop(L);
        struct Q {
            int ref;
            std::string path;
            int depth;
        };
        std::vector<Q> q;
        lua_pushvalue(L, LUA_GLOBALSINDEX);
        q.push_back({luaL_ref(L, LUA_REGISTRYINDEX), "", 0});
        for (size_t qi = 0; qi < q.size(); qi++) {
            lua_rawgeti(L, LUA_REGISTRYINDEX, q[qi].ref);
            int t = lua_gettop(L);
            lua_pushnil(L);
            while (lua_next(L, t)) {
                bool fn = lua_type(L, -1) == LUA_TFUNCTION && !lua_iscfunction(L, -1);
                bool tab = lua_type(L, -1) == LUA_TTABLE && q[qi].depth < 3;
                if (lua_type(L, -2) == LUA_TSTRING && (fn || tab)) {
                    lua_pushvalue(L, -1);
                    lua_rawget(L, seen);
                    bool was = !lua_isnil(L, -1);
                    lua_pop(L, 1);
                    if (!was) {
                        lua_pushvalue(L, -1);
                        lua_pushboolean(L, 1);
                        lua_rawset(L, seen);
                        std::string path = q[qi].path + (q[qi].path.empty() ? "" : ".") + lua_tostring(L, -2);
                        lua_pushvalue(L, -1);
                        int ref = luaL_ref(L, LUA_REGISTRYINDEX);
                        if (fn) fns.push_back({path, ref});
                        else q.push_back({ref, path, q[qi].depth + 1});
                    }
                }
                lua_pop(L, 1);
            }
            lua_settop(L, seen);
        }
        lua_settop(L, 0);
        std::sort(fns.begin(), fns.end());
        if (fns.size() > 40000) fns.resize(40000);
        for (size_t i = 0; i < fns.size(); i++) {
            luavm_cur = 0x10000 + (unsigned)i;
            g_ticks = 0;
            g_budget = 20000; // 2e6 instructions
            lua_rawgeti(L, LUA_REGISTRYINDEX, fns[i].second);
            int st = lua_pcall(L, 0, LUA_MULTRET, 0);
            r.calls++;
            if (st) r.callErrors++;
            r.events.push_back(fns[i].first + "(): " + callResult(L, st, 1));
            lua_settop(L, 0);
        }
        lua_sethook(L, nullptr, 0, 0);
        lua_pushvalue(L, LUA_GLOBALSINDEX);
        digestFrom(L, r.digest);
        lua_settop(L, 0);
    }
    r.ticks = g_ticks;
    lua_close(L);
    r.peak = luavm_arena_peak;
}

bool compareRuns(const char *what, const RunResult &a, const RunResult &b) {
    bool ok = true;
    size_t n = std::min(a.events.size(), b.events.size());
    for (size_t i = 0; i < n; i++)
        if (a.events[i] != b.events[i]) {
            printf("  %s: event %u differs\n    ref: %s\n    new: %s\n", what, (unsigned)i, a.events[i].c_str(),
                   b.events[i].c_str());
            ok = false;
            break;
        }
    if (a.events.size() != b.events.size()) {
        printf("  %s: %u events vs %u\n", what, (unsigned)a.events.size(), (unsigned)b.events.size());
        ok = false;
    }
    if (a.digest.hash != b.digest.hash || a.digest.lines != b.digest.lines) {
        printf("  %s: digest differs (%llu vs %llu lines)\n", what, (unsigned long long)a.digest.lines,
               (unsigned long long)b.digest.lines);
        size_t m = std::min(a.digest.text.size(), b.digest.text.size());
        for (size_t i = 0; i < m; i++)
            if (a.digest.text[i] != b.digest.text[i]) {
                printf("    line %u\n    ref: %s\n    new: %s\n", (unsigned)i, a.digest.text[i].c_str(),
                       b.digest.text[i].c_str());
                break;
            }
        ok = false;
    }
    return ok;
}

std::vector<std::string> expandArgs(int argc, char **argv, int from) {
    std::vector<std::string> files;
    for (int i = from; i < argc; i++) {
        if (argv[i][0] == '@') {
            std::string list = readFile(argv[i] + 1);
            size_t p = 0;
            while (p < list.size()) {
                size_t e = list.find('\n', p);
                if (e == std::string::npos) e = list.size();
                std::string f = list.substr(p, e - p);
                while (!f.empty() && (f.back() == '\r' || f.back() == ' ')) f.pop_back();
                if (!f.empty()) files.push_back(f);
                p = e + 1;
            }
        } else {
            files.push_back(argv[i]);
        }
    }
    return files;
}

int cmdCorpus(const char *name, const std::vector<std::string> &files) {
    std::vector<std::string> src;
    size_t bytes = 0;
    for (auto &f : files) {
        src.push_back(readFile(f));
        // A DucielPerf compiled-Lua cache file (_ducielperf_cache\lua\*.luac): a 24-byte
        // header, then the chunk the game compiled (with ClassicAPI's parser), stock format.
        if (src.back().size() > 28 && !memcmp(src.back().data(), "DPLC", 4) && !memcmp(src.back().data() + 24, "\x1BLua", 4))
            src.back().erase(0, 24);
        bytes += src.back().size();
    }
    RunResult ref, neu;
    corpusRun(0, files, src, true, ref);
    corpusRun(1, files, src, true, neu);
    bool ok = compareRuns(name, ref, neu);
    if (getenv("LUAVM_EVENTS"))
        for (auto &e : ref.events) printf("  %s\n", e.c_str());
    // Timing: the loads only, no hook, tainting off; best of 3 per VM, alternating.
    // Skipped when a checked load hit its budget (it would only time the budget).
    double best[2] = {1e9, 1e9};
    bool budget = false;
    for (auto &e : ref.events) budget |= e.find("budget exceeded") != std::string::npos && e.find("(): ") == std::string::npos;
    for (int rep = 0; rep < (budget ? 0 : 3); rep++)
        for (int vm = 0; vm < 2; vm++) {
            RunResult t;
            corpusRun(vm, files, src, false, t);
            best[vm] = std::min(best[vm], t.loadSeconds);
        }
    printf("%-10s %s  %u files %.1f MB, %d load errors, %d calls (%d errors), %llu digest lines, peak %.0f MB; "
           "load ref %.1f ms, new %.1f ms (x%.2f)\n",
           name, ok ? "SAME" : "DIFFERENT", (unsigned)files.size(), bytes / 1048576.0, ref.loadErrors, ref.calls,
           ref.callErrors, (unsigned long long)ref.digest.lines, ref.peak / 1048576.0, best[0] * 1000,
           best[1] * 1000, best[0] / best[1]);
    return ok ? 0 : 1;
}

// selftest: opcodes.lua under both VMs, plain, with tainting on, and with a line hook.
int cmdSelftest(const std::string &dir) {
    std::string src = readFile(dir + "/opcodes.lua");
    if (src.empty()) {
        printf("selftest: %s/opcodes.lua not found\n", dir.c_str());
        return 1;
    }
    int bad = 0;
    for (int mode = 0; mode < 4; mode++) { // 0 plain, 1 tainting on, 2 line hook, 3 count hook
        std::vector<std::string> out[2], trace[2];
        for (int vm = 0; vm < 2; vm++) {
            const char *only = getenv("LUAVM_ONLY");
            if (only && atoi(only) != vm) continue;
            freshRun(vm);
            g_out = &out[vm];
            g_trace = mode >= 2 ? &trace[vm] : nullptr;
            g_lookups = g_lookup_bad = 0;
            lua_State *L = newState();
            if (mode == 1) {
                luavm_on = 1;
                luavm_cur = 7;
            }
            if (mode == 2) lua_sethook(L, lineHook, LUA_MASKLINE | LUA_MASKCALL | LUA_MASKRET, 0);
            if (mode == 3) lua_sethook(L, lineHook, LUA_MASKCOUNT, 7);
            int st = luaL_loadbuffer(L, src.data(), src.size(), "@opcodes.lua");
            if (!st) st = lua_pcall(L, 0, 0, 0);
            char b[64];
            snprintf(b, sizeof b, "end owner=%x", luavm_cur);
            out[vm].push_back(st ? std::string("ERR ") + lua_tostring(L, -1) : std::string(b));
            lua_close(L);
            if (g_lookup_bad) {
                printf("selftest: %u of %u lookups differ from luaH_get (vm %d)\n", g_lookup_bad, g_lookups, vm);
                bad++;
            }
            g_out = nullptr;
            g_trace = nullptr;
        }
        const char *names[4] = {"plain", "taint", "linehook", "counthook"};
        bool same = out[0] == out[1] && trace[0] == trace[1];
        bool finished = out[0].size() >= 2 && out[0][out[0].size() - 2] == "done";
        if (!finished) {
            printf("selftest %s: opcodes.lua did not finish: %s\n", names[mode],
                   out[0].empty() ? "" : out[0].back().c_str());
            bad++;
        }
        if (!same) {
            bad++;
            for (size_t i = 0; i < std::max(out[0].size(), out[1].size()); i++) {
                std::string a = i < out[0].size() ? out[0][i] : "(none)", b = i < out[1].size() ? out[1][i] : "(none)";
                if (a != b) {
                    printf("selftest %s: line %u\n  ref: %s\n  new: %s\n", names[mode], (unsigned)i, a.c_str(),
                           b.c_str());
                    break;
                }
            }
            for (size_t i = 0; i < std::max(trace[0].size(), trace[1].size()); i++) {
                std::string a = i < trace[0].size() ? trace[0][i] : "(none)",
                            b = i < trace[1].size() ? trace[1][i] : "(none)";
                if (a != b) {
                    printf("selftest %s: hook event %u\n  ref: %s\n  new: %s\n", names[mode], (unsigned)i, a.c_str(),
                           b.c_str());
                    break;
                }
            }
        }
        printf("selftest %-8s %s (%u results, %u hook events, last: %s)\n", names[mode], same ? "SAME" : "DIFFERENT",
               (unsigned)out[0].size(), (unsigned)trace[0].size(), out[0].empty() ? "" : out[0].back().c_str());
    }
    printf("selftest: %u lookups checked against luaH_get\n", g_lookups);
    return bad ? 1 : 0;
}

// bench: each entry of DucielPerf_LuaVmBenchList (src/modules/luavm_bench.h, also run in
// game) under both VMs, best of 5.
int cmdBench() {
    std::string src = k_luavm_bench;
    struct B {
        std::string name;
        double t[2];
        std::string sum[2];
    };
    std::vector<B> bs;
    for (int vm = 0; vm < 2; vm++) {
        freshRun(vm);
        lua_State *L = newState();
        if (luaL_loadbuffer(L, src.data(), src.size(), "@bench.lua") || lua_pcall(L, 0, 0, 0)) {
            printf("bench: %s\n", lua_tostring(L, -1));
            return 1;
        }
        lua_getglobal(L, "DucielPerf_LuaVmBenchList");
        int n = luaL_getn(L, 1);
        for (int i = 1; i <= n; i++) {
            lua_rawgeti(L, 1, i);
            lua_rawgeti(L, -1, 1);
            std::string name = lua_tostring(L, -1);
            lua_pop(L, 1);
            if (vm == 0) bs.push_back({name, {1e9, 1e9}, {}});
            for (int rep = 0; rep < 5; rep++) {
                lua_rawgeti(L, -1, 2);
                double t0 = now();
                if (lua_pcall(L, 0, 1, 0)) {
                    printf("bench %s: %s\n", name.c_str(), lua_tostring(L, -1));
                    return 1;
                }
                double t = now() - t0;
                bs[i - 1].t[vm] = std::min(bs[i - 1].t[vm], t);
                bs[i - 1].sum[vm] = repr(L, -1);
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
        }
        lua_close(L);
    }
    int bad = 0;
    double geo = 0;
    printf("%-22s %10s %10s %7s\n", "benchmark", "ref ms", "new ms", "speedup");
    for (auto &b : bs) {
        bool same = b.sum[0] == b.sum[1];
        if (!same) bad++;
        printf("%-22s %10.2f %10.2f %6.2fx%s\n", b.name.c_str(), b.t[0] * 1000, b.t[1] * 1000, b.t[0] / b.t[1],
               same ? "" : "  RESULT DIFFERS");
        geo += log(b.t[0] / b.t[1]);
    }
    printf("%-22s %21s %6.2fx (geometric mean)\n", "all", "", exp(geo / bs.size()));
    return bad ? 1 : 0;
}

} // namespace

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc >= 3 && !strcmp(argv[1], "selftest")) return cmdSelftest(argv[2]);
    if (argc >= 4 && !strcmp(argv[1], "corpus")) return cmdCorpus(argv[2], expandArgs(argc, argv, 3));
    if (argc >= 2 && !strcmp(argv[1], "bench")) return cmdBench();
    printf("usage: test_luavm selftest <dir> | corpus <name> <files|@list>... | bench <bench.lua>\n");
    return 2;
}
