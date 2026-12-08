// DucielReplay's poll garbage (1.0): bytes allocated per DucielReplay_Status call and per
// second of the addon's polling, counted in real Lua 5.0.3 (32-bit, as the client; lmem.c
// built with l_realloc -> dp_test_realloc, as test_strbuf).
//
//   1. DucielReplay_Status (src/modules/netrec_status.h, the DLL's own code over this Lua):
//      a new table per call (no argument: as every call before 1.0) against the caller's
//      table refilled (0 bytes once it holds every key), and the refilled table's fields.
//   2. The DucielReplay addon run on the mock WoW API (the scripts given on the command line,
//      the last one tests/addon/replay_garbage.lua) with this DucielReplay_Status: bytes and
//      polls per second idle, recording in a raid, window shown, watching, benchmarking.
//
//   test_replaystatus.exe [--report] [scripts...]   --report: numbers only, no limits (to
//   measure an older addon: git show <rev>:assets/addons/DucielReplay/DucielReplay.lua).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

// --- Allocation counter -------------------------------------------------------------------
static uint64_t g_allocated;
extern "C" void *dp_test_realloc(void *b, size_t os, size_t s) {
    if (s > os) g_allocated += s - os;
    if (s == 0) {
        free(b);
        return nullptr;
    }
    return realloc(b, s);
}

// --- The game's Lua API names (src/core/lua.h) over real Lua 5.0 ----------------------------
namespace lua {
constexpr int TNIL = LUA_TNIL;
constexpr int TTABLE = LUA_TTABLE;
inline int type(lua_State *L, int i) { return lua_type(L, i); }
inline void settop(lua_State *L, int i) { lua_settop(L, i); }
inline void pop(lua_State *L, int n) { lua_settop(L, -n - 1); }
inline void newtable(lua_State *L) { lua_newtable(L); }
inline void pushstring(lua_State *L, const char *s) { lua_pushstring(L, s); }
inline void pushnumber(lua_State *L, double v) { lua_pushnumber(L, v); }
inline void pushboolean(lua_State *L, bool b) { lua_pushboolean(L, b ? 1 : 0); }
inline void pushnil(lua_State *L) { lua_pushnil(L); }
inline void settable(lua_State *L, int i) { lua_settable(L, i); }
inline void gettable(lua_State *L, int i) { lua_gettable(L, i); }
} // namespace lua

#include "../src/modules/netrec_status.h"

static int g_failures;
static bool g_report;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// --- The status the DLL would report ---------------------------------------------------------
static netrec_status::View g_view;
static char g_rec[16] = "off", g_play[16] = "idle", g_rec_file[64], g_play_file[64], g_msg[64], g_bench_file[64];
static double g_marks[32];
static uint32_t g_calls;

static void resetView() {
    memset(&g_view, 0, sizeof g_view);
    strcpy(g_rec, "off"), strcpy(g_play, "idle");
    g_rec_file[0] = g_play_file[0] = g_msg[0] = g_bench_file[0] = 0;
    g_view.rec = g_rec, g_view.recFile = g_rec_file, g_view.markName = "", g_view.play = g_play;
    g_view.msg = g_msg, g_view.playFile = g_play_file, g_view.speed = 1, g_view.marks = g_marks;
    for (int i = 0; i < 32; i++) g_marks[i] = 10.0 * (i + 1);
}

static int l_status(lua_State *L) {
    g_calls++;
    netrec_status::push(L, g_view);
    return 1;
}

// ReplayTest_Set(key, value): the view's fields the scenarios change.
static int l_set(lua_State *L) {
    const char *k = luaL_checkstring(L, 1);
    auto str = [&](char *out, size_t n) { snprintf(out, n, "%s", lua_isstring(L, 2) ? lua_tostring(L, 2) : ""); };
    bool b = lua_toboolean(L, 2) != 0;
    double v = lua_isnumber(L, 2) ? lua_tonumber(L, 2) : 0;
    if (!strcmp(k, "rec")) str(g_rec, sizeof g_rec);
    else if (!strcmp(k, "play")) str(g_play, sizeof g_play);
    else if (!strcmp(k, "recFile")) str(g_rec_file, sizeof g_rec_file);
    else if (!strcmp(k, "playFile")) str(g_play_file, sizeof g_play_file);
    else if (!strcmp(k, "replaying")) g_view.replaying = b;
    else if (!strcmp(k, "watch")) g_view.watch = b;
    else if (!strcmp(k, "freecam")) g_view.freecam = b;
    else if (!strcmp(k, "markOpen")) g_view.markOpen = b;
    else if (!strcmp(k, "plan")) g_view.plan = b;
    else if (!strcmp(k, "marks")) g_view.n_marks = (int)v;
    else if (!strcmp(k, "t")) g_view.t = v;
    else if (!strcmp(k, "len")) g_view.len = v;
    else if (!strcmp(k, "recSecs")) g_view.recSecs = v;
    else if (!strcmp(k, "recMB")) g_view.recMB = v;
    else if (!strcmp(k, "recSerial")) g_view.recSerial = v;
    else if (!strcmp(k, "bench")) g_view.bench = v;
    else if (!strcmp(k, "eventSeq")) g_view.eventSeq = v;
    else if (!strcmp(k, "listSeq")) g_view.listSeq = v;
    else luaL_error(L, "ReplayTest_Set: unknown key %s", k);
    return 0;
}
static int l_calls(lua_State *L) {
    lua_pushnumber(L, g_calls);
    return 1;
}
static int l_allocated(lua_State *L) {
    lua_pushnumber(L, (lua_Number)g_allocated);
    return 1;
}
static int l_report(lua_State *L) {
    lua_pushboolean(L, g_report);
    return 1;
}
static int l_check(lua_State *L) {
    check(luaL_checkstring(L, 2), lua_toboolean(L, 1) != 0);
    return 0;
}

static lua_State *newState() {
    lua_State *L = lua_open();
    luaopen_base(L), luaopen_table(L), luaopen_string(L), luaopen_math(L);
    lua_settop(L, 0);
    lua_register(L, "DucielReplay_Status", &l_status);
    lua_register(L, "ReplayTest_Set", &l_set);
    lua_register(L, "ReplayTest_Calls", &l_calls);
    lua_register(L, "ReplayTest_Allocated", &l_allocated);
    lua_register(L, "ReplayTest_Report", &l_report);
    lua_register(L, "ReplayTest_Check", &l_check);
    return L;
}

// st = DucielReplay_Status(arg) from C: arg a table (index 1 of a fresh call frame) or none.
static uint64_t callStatus(lua_State *L, int ref) {
    uint64_t a0 = g_allocated;
    lua_getglobal(L, "DucielReplay_Status");
    if (ref != LUA_NOREF) lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    lua_call(L, ref != LUA_NOREF ? 1 : 0, 1);
    lua_settop(L, 0);
    return g_allocated - a0;
}

static bool fieldIs(lua_State *L, int t, const char *k, int type) {
    lua_pushstring(L, k);
    lua_gettable(L, t);
    bool ok = lua_type(L, -1) == type;
    lua_pop(L, 1);
    return ok;
}
static double fieldNum(lua_State *L, int t, const char *k) {
    lua_pushstring(L, k);
    lua_gettable(L, t);
    double v = lua_tonumber(L, -1);
    lua_pop(L, 1);
    return v;
}

static void testStatus() {
    printf("DucielReplay_Status:\n");
    lua_State *L = newState();
    resetView();
    lua_setgcthreshold(L, 1000000); // KB: no collection while counting
    const int N = 1000;
    // A recording in progress (the busiest idle status: strings set).
    strcpy(g_rec, "on"), strcpy(g_rec_file, "2026-12-05_101010.bin"), g_view.recSecs = 65, g_view.recMB = 3.5;
    uint64_t fresh = 0;
    for (int i = 0; i < N; i++) fresh += callStatus(L, LUA_NOREF);
    printf("  new table per call (no argument, as before 1.0): %.0f bytes per call\n", (double)fresh / N);
    check("a new table per call allocates (what is measured is real)", fresh / N > 1000);
    lua_newtable(L);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    uint64_t first = callStatus(L, ref);
    uint64_t reused = 0;
    for (int i = 0; i < N; i++) {
        g_view.recSecs = 65 + i * 0.1, g_view.recMB = 3.5 + i * 0.001;
        reused += callStatus(L, ref);
    }
    printf("  the caller's table: %llu bytes the first call, then %.2f bytes per call\n", (unsigned long long)first,
           (double)reused / N);
    check("refilled table: no bytes per call once it holds every key", reused == 0);

    // A watch replay: plan, marks, seeking on and off, benchFile there and not: still nothing
    // after a first round of each.
    g_view.plan = true, g_view.t = 12, g_view.len = 100, g_view.n_marks = 3;
    strcpy(g_rec, "off");
    for (int round = 0; round < 2; round++) {
        for (int s = 0; s < 2; s++) {
            g_view.seeking = s != 0, g_view.seekTo = 40;
            g_view.benchFile = s ? g_bench_file : nullptr;
            callStatus(L, ref);
        }
    }
    uint64_t toggles = 0;
    for (int i = 0; i < N; i++) {
        g_view.seeking = (i & 1) != 0;
        g_view.benchFile = (i & 2) ? g_bench_file : nullptr;
        g_view.n_marks = 1 + (i % 3);
        g_view.t = 12 + i * 0.1;
        toggles += callStatus(L, ref);
    }
    printf("  watching, keys coming and going: %.2f bytes per call\n", (double)toggles / N);
    check("keys coming and going: no bytes per call", toggles == 0);

    // Fields of the refilled table.
    g_view.seeking = true, g_view.n_marks = 3, g_view.benchFile = g_bench_file;
    strcpy(g_bench_file, "b.bin");
    callStatus(L, ref);
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    int t = lua_gettop(L);
    check("returned table holds rec, t, seekTo, benchFile",
          fieldIs(L, t, "rec", LUA_TSTRING) && fieldNum(L, t, "t") > 12 && fieldNum(L, t, "seekTo") == 40 &&
              fieldIs(L, t, "benchFile", LUA_TSTRING));
    lua_pushstring(L, "marks");
    lua_gettable(L, t);
    lua_rawgeti(L, -1, 3);
    check("marks[3]", lua_tonumber(L, -1) == 30);
    lua_settop(L, 0);
    g_view.seeking = false, g_view.n_marks = 1, g_view.benchFile = nullptr;
    callStatus(L, ref);
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    t = lua_gettop(L);
    check("seekTo and benchFile gone with what they show", fieldIs(L, t, "seekTo", LUA_TNIL) &&
                                                               fieldIs(L, t, "benchFile", LUA_TNIL));
    lua_pushstring(L, "marks");
    lua_gettable(L, t);
    lua_rawgeti(L, -1, 2);
    check("marks cut to the new count", lua_isnil(L, -1) && luaL_getn(L, -2) == 1);
    lua_settop(L, 0);
    g_view.plan = false;
    callStatus(L, ref);
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    t = lua_gettop(L);
    check("no plan: t, len, marks gone", fieldIs(L, t, "t", LUA_TNIL) && fieldIs(L, t, "len", LUA_TNIL) &&
                                             fieldIs(L, t, "marks", LUA_TNIL));
    lua_settop(L, 0);
    // Not a table: a new one (other callers, older addons).
    lua_getglobal(L, "DucielReplay_Status");
    lua_pushnumber(L, 5);
    lua_call(L, 1, 1);
    check("a number argument: a new table", lua_istable(L, -1));
    lua_close(L);
}

// --- The addon's poll ---------------------------------------------------------------------------
static void testAddon(int n, char **scripts) {
    printf("The DucielReplay addon's poll (%s):\n", scripts[n - 2]);
    lua_State *L = newState();
    resetView();
    for (int i = 0; i < n; i++) {
        if (luaL_loadfile(L, scripts[i]) || lua_pcall(L, 0, 0, 0)) {
            printf("  ERROR: %s\n", lua_tostring(L, -1));
            g_failures++;
            break;
        }
    }
    lua_close(L);
}

int main(int argc, char **argv) {
    int first = 1;
    if (argc > 1 && strcmp(argv[1], "--report") == 0) g_report = true, first = 2;
    if (!g_report) testStatus();
    if (argc - first >= 2) testAddon(argc - first, argv + first);
    if (g_failures) {
        printf("test_replaystatus: %d FAILED\n", g_failures);
        return 1;
    }
    printf("test_replaystatus: all passed\n");
    return 0;
}
