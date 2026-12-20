// DP_ScanCreatures's entries and DP_GetRaidTargets (src/modules/scan_lua.h, 1.3) in the real Lua
// 5.0.3 (tests/lua50, 32-bit like the client): the fields, the filter by name and entry, the target
// cleared, and the Lua heap: what a scan allocates once the tables are there, collections included.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

#include "../src/modules/scan_lua.h"

using namespace scanlua;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-74s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static uint64_t g_allocated;
extern "C" void *dp_test_realloc(void *b, size_t os, size_t s) {
    if (s > os) g_allocated += s - os;
    return realloc(b, s);
}

struct StockApi {
    static int type(lua_State *L, int i) { return lua_type(L, i); }
    static int next(lua_State *L, int i) { return lua_next(L, i); }
    static double tonumber(lua_State *L, int i) { return lua_tonumber(L, i); }
    static const char *tostring(lua_State *L, int i) { return lua_tostring(L, i); }
    static void settop(lua_State *L, int i) { lua_settop(L, i); }
    static void pushnil(lua_State *L) { lua_pushnil(L); }
    static void pushboolean(lua_State *L, bool b) { lua_pushboolean(L, b); }
    static void pushnumber(lua_State *L, double v) { lua_pushnumber(L, v); }
    static void pushstring(lua_State *L, const char *s) { lua_pushstring(L, s); }
    static void newtable(lua_State *L) { lua_newtable(L); }
    static void gettable(lua_State *L, int i) { lua_gettable(L, i); }
    static void settable(lua_State *L, int i) { lua_settable(L, i); }
};

static Creature g_world[4];
static int g_nworld;
static Filter g_filter;
// scan(out [, names]) -> n: the loop of luaScanCreatures over g_world.
static int l_scan(lua_State *L) {
    lua_settop(L, 3);
    const bool filter = lua_type(L, 2) == LUA_TTABLE;
    if (filter) g_filter.read<StockApi>(L, 2);
    int n = 0;
    for (int i = 0; i < g_nworld; i++) {
        if (filter && !g_filter.hasEntry(g_world[i].entry) && !g_filter.hasName(g_world[i].name)) continue;
        pushCreature<StockApi>(L, ++n, g_world[i]);
    }
    lua_settop(L, 0);
    lua_pushnumber(L, n);
    return 1;
}
static uint64_t g_marks[8];
static int l_marks(lua_State *L) { return raidTargets<StockApi>(L, g_marks); }

static bool run(lua_State *L, const char *code) {
    if (luaL_loadbuffer(L, code, strlen(code), "test") || lua_pcall(L, 0, 0, 0)) {
        printf("  lua error: %s\n", lua_tostring(L, -1));
        lua_settop(L, 0);
        return false;
    }
    return true;
}
static bool isTrue(lua_State *L, const char *expr) {
    char code[1024];
    snprintf(code, sizeof code, "RESULT = (%s) and 1 or 0", expr);
    if (!run(L, code)) return false;
    lua_getglobal(L, "RESULT");
    const bool ok = lua_tonumber(L, -1) == 1;
    lua_settop(L, 0);
    return ok;
}
// Calls the global f(out) (out: a global table), from C so that nothing else allocates.
static void call(lua_State *L, const char *f, const char *out) {
    lua_getglobal(L, f);
    lua_getglobal(L, out);
    lua_call(L, 1, 0);
}

int main() {
    printf("test_scan_lua\n");
    char ref[24];
    bool same = true;
    for (uint64_t g : {0ull, 1ull, 0xF13000300A01B2C3ull, 0xFFFFFFFFFFFFFFFFull, 0x00000000000ABCDEull}) {
        snprintf(ref, sizeof ref, "0x%016llX", (unsigned long long)g);
        same = same && strcmp(ref, GuidText(g).s) == 0;
    }
    check("a GUID's text = \"0x%016llX\"", same);

    lua_State *L = lua_open();
    luaopen_base(L);
    lua_settop(L, 0);
    lua_register(L, "scan", l_scan);
    lua_register(L, "marks", l_marks);
    const uint64_t A = 0xF130002C5A000001ull, B = 0xF130002C5A000002ull, P = 0x00000000000ABCDEull;
    g_world[0] = {A, P, "Lava Surger", 12101, 50, 100, false, true, 1, 2, 3, 1.5f};
    g_world[1] = {B, 0, "Firewalker", 11666, 0, 80, true, false, 4, 5, 6, 0.25f};
    g_world[2] = {B + 1, A, "", 11667, 10, 80, false, false, 7, 8, 9, 0};
    g_nworld = 3;

    run(L, "OUT = {} N = scan(OUT)");
    check("every field of a creature with a target",
          isTrue(L, "N == 3 and OUT[1].guid == '0xF130002C5A000001' and OUT[1].entry == 12101 and OUT[1].name == 'Lava Surger' and "
                    "OUT[1].dead == false and OUT[1].combat == true and OUT[1].hp == 50 and OUT[1].hpMax == 100 and "
                    "OUT[1].x == 1 and OUT[1].y == 2 and OUT[1].z == 3 and OUT[1].facing == 1.5 and "
                    "OUT[1].target == '0x00000000000ABCDE'"));
    check("without a target: target nil", isTrue(L, "OUT[2].target == nil and OUT[2].dead == true and OUT[2].entry == 11666"));
    run(L, "T1 = OUT[1]");
    g_world[0].target = 0;
    run(L, "scan(OUT)");
    check("the target lost: cleared in the same table", isTrue(L, "OUT[1] == T1 and OUT[1].target == nil"));
    g_world[0].target = B;
    run(L, "scan(OUT)");
    check("a new target: set again", isTrue(L, "OUT[1] == T1 and OUT[1].target == OUT[2].guid"));
    run(L, "K = 0 for k in pairs(T1) do K = K + 1 end");
    check("12 fields, no other", isTrue(L, "K == 12"));

    check("filter by name, as before", isTrue(L, "scan({}, { ['Lava Surger'] = true }) == 1 and scan({}, { ['lava surger'] = true }) == 0"));
    check("an empty filter keeps nothing", isTrue(L, "scan({}, {}) == 0"));
    check("filter by entry", isTrue(L, "scan(OUT, { [11666] = true }) == 1 and OUT[1].name == 'Firewalker'"));
    check("mixed filter: name or entry", isTrue(L, "scan(OUT, { ['Lava Surger'] = true, [11666] = true }) == 2"));
    check("both match: listed once", isTrue(L, "scan({}, { ['Firewalker'] = true, [11666] = true }) == 1"));
    check("an entry written as text is a name", isTrue(L, "scan({}, { ['11666'] = true }) == 0"));
    check("a creature whose name is not known: by entry only",
          isTrue(L, "scan({}, { [''] = true }) == 0 and scan({}, { [11667] = true }) == 1"));
    check("the filter is left as it was", isTrue(L, "(function() local f = { a = 1, [2] = 3 } scan({}, f) return f.a == 1 and f[2] == 3 end)()"));

    // --- Garbage ---
    run(L, "OUT = {}");
    for (int i = 0; i < 3; i++) call(L, "scan", "OUT");
    uint64_t before = g_allocated;
    for (int i = 0; i < 1000; i++) {
        call(L, "scan", "OUT");
        if (i % 10 == 9) lua_setgcthreshold(L, 0); // a full collection
    }
    check("1000 scans, 100 collections, one creature without a target: 0 bytes", g_allocated == before);
    // Two creatures that swap their targets: both strings stay held by one of the entries, or were until now.
    for (int i = 0; i < 1000; i++) {
        g_world[0].target = i & 1 ? P : B;
        call(L, "scan", "OUT");
    }
    uint64_t mid = g_allocated;
    printf("    a target changed at every scan (1000), no collection: %u bytes\n", (unsigned)(mid - before));
    check("a target changed, its text not yet collected: one string made at most", mid - before <= 64);
    for (int i = 0; i < 1000; i++) {
        g_world[0].target = i & 1 ? P : 0;
        call(L, "scan", "OUT");
        lua_setgcthreshold(L, 0);
    }
    printf("    worst case, the target lost or given back at every scan with a collection after each (1000): %.0f bytes a scan\n",
           (g_allocated - mid) / 1000.0);
    check("  the table does not grow", g_allocated - mid < 1000 * 700);

    // --- DP_GetRaidTargets ---
    check("marks: none", isTrue(L, "(function() M = { 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'kept' } return marks(M) == 0 end)()"));
    check("  the 8 slots are false, what follows is kept",
          isTrue(L, "(function() for i = 1, 8 do if M[i] ~= false then return false end end return M[9] == 'kept' end)()"));
    g_marks[0] = P, g_marks[7] = A;
    check("marks: star and skull", isTrue(L, "marks(M) == 2 and M[1] == '0x00000000000ABCDE' and M[8] == '0xF130002C5A000001' and M[2] == false and M[7] == false"));
    check("bad arguments: 0", isTrue(L, "marks() == 0 and marks(nil) == 0 and marks('x') == 0 and marks(5) == 0"));
    for (int i = 0; i < 3; i++) call(L, "marks", "M");
    before = g_allocated;
    for (int i = 0; i < 1000; i++) {
        call(L, "marks", "M");
        if (i % 10 == 9) lua_setgcthreshold(L, 0);
    }
    check("1000 calls, 100 collections: 0 bytes", g_allocated == before);

    lua_close(L);
    printf("test_scan_lua: %s\n", g_failures ? "FAILED" : "ok");
    return g_failures != 0;
}
