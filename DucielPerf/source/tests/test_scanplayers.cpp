// DP_ScanPlayers's Lua side (src/modules/scanplayers_lua.h, 1.3) in the real 32-bit Lua 5.0.3:
// arguments, range, filter by name and GUID, reuse of the tables, and no Lua allocation once the
// tables are filled.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

#include "../src/modules/scanplayers_lua.h"

using namespace scanplayers;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-72s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static uint64_t g_allocated; // lmem.c is built with l_realloc -> dp_test_realloc
extern "C" void *dp_test_realloc(void *b, size_t os, size_t s) {
    if (s > os) g_allocated += s - os;
    if (s == 0) { free(b); return nullptr; }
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

struct Fake {
    Player p;
    std::string name;
};
static std::vector<Fake> g_world; // g_world[0] = you
static bool g_in_world = true;
static int g_names_asked;
struct FakeSource {
    size_t i = 0;
    bool begin(Player *me) {
        if (g_in_world) *me = g_world[0].p;
        return g_in_world;
    }
    bool next(Player *p) {
        if (i >= g_world.size()) return false;
        *p = g_world[i++].p;
        return true;
    }
    const char *name() const { g_names_asked++; return g_world[i - 1].name.c_str(); }
};
static Filter g_filter;
static int __cdecl luaScan(lua_State *L) {
    FakeSource s;
    return scan<StockApi>(L, s, g_filter);
}

static bool run(lua_State *L, const char *code) {
    if (luaL_loadbuffer(L, code, strlen(code), "test") || lua_pcall(L, 0, 0, 0)) {
        printf("  lua error: %s\n", lua_tostring(L, -1));
        lua_settop(L, 0);
        return false;
    }
    return true;
}
static bool yes(lua_State *L, const char *expr) {
    if (!run(L, (std::string("RESULT = (") + expr + ") and 1 or 0").c_str())) return false;
    lua_pushstring(L, "RESULT");
    lua_gettable(L, LUA_GLOBALSINDEX);
    const bool ok = lua_tonumber(L, -1) == 1;
    lua_settop(L, 0);
    return ok;
}

int main() {
    printf("test_scanplayers\n");
    lua_State *L = lua_open();
    luaopen_base(L);
    lua_settop(L, 0);
    lua_register(L, "Scan", luaScan);
    g_world = {{{0x10, 100, 200, 10, 1.5f, false}, "Me"},
               {{0x11, 103, 204, 10, 1.5f, false}, "Five"},           // 5 yd
               {{0x00000000ABCDEF12ull, 100, 200, 22, 1.0f, true}, "Above"}, // 12 yd up, dead
               {{0x13, 130, 240, 10, -1.f + 1.f, false}, "Fifty"},    // 50 yd
               {{0x14, 160, 280, 10, 1.5f, false}, "Hundred"},        // 100 yd
               {{0x15, NAN, 0, 0, 1.5f, false}, "Nowhere"}};

    check("default range 50, inclusive; you and an unknown position are out",
          yes(L, "Scan(out or {}) == 3") && run(L, "out = {} n = Scan(out)") &&
              yes(L, "n == 3 and out[1].name == 'Five' and out[2].name == 'Above' and out[3].name == 'Fifty' and out[4] == nil"));
    check("fields: guid, dist, reach, dead, x, y, z",
          yes(L, "out[1].guid == '0x0000000000000011' and out[1].dist == 5 and out[1].reach == 3 and out[1].dead == false "
                 "and out[1].x == 103 and out[1].y == 204 and out[1].z == 10") &&
              yes(L, "out[2].guid == '0x00000000ABCDEF12' and out[2].dist == 12 and out[2].reach == 2.5 and out[2].dead == true"));
    check("range", yes(L, "Scan(out, 11.9) == 1 and Scan(out, 12) == 2 and Scan(out, 100) == 4 and Scan(out, 0) == 0"));
    check("entries past n left as they are", yes(L, "Scan(out, 100) == 4 and Scan(out, 6) == 1 and out[4].name == 'Hundred'"));
    check("the tables are reused", yes(L, "(function() local a = out[1] return Scan(out, 6) == 1 and out[1] == a end)()"));
    check("out[n] not a table: replaced", yes(L, "(function() local t = { 7, false } return Scan(t) == 3 and t[2].name == 'Above' end)()"));

    check("filter by name", yes(L, "Scan(out, 100, { Above = true, Hundred = 1, above = true, Me = true }) == 2 and out[2].name == 'Hundred'"));
    check("filter by GUID, either case", yes(L, "Scan(out, 100, { ['0x0000000000000011'] = true, ['0xabcdef12'] = true }) == 2"));
    check("filter by both, number keys passed over", yes(L, "Scan(out, 100, { 'Five', ['0x13'] = true, Five = true }) == 2"));
    check("an empty filter keeps nobody", yes(L, "Scan(out, 100, {}) == 0"));
    g_names_asked = 0;
    check("out of range or not a GUID of the filter: the name is not even read",
          yes(L, "Scan(out, 10) == 1") && g_names_asked == 1 && yes(L, "Scan(out, 100, { ['0x11'] = true }) == 1") && g_names_asked == 2);

    check("bad arguments: 0, no error",
          yes(L, "Scan() == 0 and Scan(5) == 0 and Scan('x', 10) == 0 and Scan({}, '10') == 0 and Scan({}, {}) == 0 "
                 "and Scan({}, 10, 'Five') == 0 and Scan({}, 10, true) == 0 and Scan({}, -1) == 0 and Scan({}, 0/0) == 0"));
    check("nil range and filter: the defaults", yes(L, "Scan({}, nil, nil) == 3"));
    g_in_world = false;
    check("not in the world: 0", yes(L, "Scan({}) == 0"));
    g_in_world = true;

    // 40 players who move, with and without a filter: not one byte once the tables are filled,
    // collections included (they free the strings nothing holds).
    g_world.resize(1);
    for (int i = 1; i <= 40; i++) {
        char name[16];
        snprintf(name, sizeof name, "Raider%02d", i);
        g_world.push_back({{0x100u + i, 100.0f + i, 200, 10, 1.5f, false}, name});
    }
    run(L, "raid, pool = {}, {} Scan(pool) for i = 1, 40 do raid[pool[i].name] = true end");
    uint64_t worst = 0;
    for (int round = 0; round < 50; round++) {
        for (size_t i = 1; i < g_world.size(); i++) g_world[i].p.x += 0.1f * (round & 1 ? -1 : 1), g_world[i].p.dead = round & 1;
        lua_setgcthreshold(L, 0);
        for (int filtered = 0; filtered < 2; filtered++) {
            lua_pushcfunction(L, luaScan);
            for (const char *g : {"pool", "raid"}) {
                lua_pushstring(L, g);
                lua_gettable(L, LUA_GLOBALSINDEX);
                if (g[0] == 'p') lua_pushnumber(L, 60);
                if (!filtered) break;
            }
            const uint64_t before = g_allocated;
            lua_call(L, filtered ? 3 : 2, 1);
            if (round && g_allocated - before > worst) worst = g_allocated - before;
            if (lua_tonumber(L, -1) != 40) worst = ~0ull;
            lua_settop(L, 0);
        }
    }
    check("40 moving players, with and without a filter: no allocation", worst == 0);

    check("parseGuid", parseGuid("0x00000000000003E8") == 1000 && parseGuid("0XfF") == 255 && !parseGuid("0x") && !parseGuid("0x1G") &&
                           !parseGuid("0x11112222333344445") && !parseGuid("Bob") && !parseGuid(""));
    lua_close(L);
    printf("test_scanplayers: %s\n", g_failures ? "FAILED" : "ok");
    return g_failures != 0;
}
