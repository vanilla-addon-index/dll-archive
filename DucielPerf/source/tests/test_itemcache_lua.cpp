// DP_GetCachedItemIds's Lua side (src/modules/itemcache_lua.h, 1.2) in the real Lua 5.0.3
// (tests/lua50, 32-bit like the client): the call forms (the 1.0.1 two-argument form unchanged,
// paging with maxCount and nextId), then a measure of one full-range call before and after 1.2
// on a client-size cache (the ids of the real WDB\itemcache.wdb when found, else 53,490 spread
// ids), records cold in memory as in the game at login.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include <algorithm>
#include <vector>

extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
#include "lgc.h"
#include "lobject.h"
#include "lstate.h"
#include "ltable.h"
}

#include "../src/modules/itemcache_lua.h"

using namespace itemcache;

static_assert(sizeof(void *) == 4, "the walk reads 32-bit client pointers: build for x86");

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// --- Lua heap growth (lmem.c is built with l_realloc -> dp_test_realloc) -------------------
static uint64_t g_allocated;
extern "C" void *dp_test_realloc(void *b, size_t os, size_t s) {
    if (s > os) g_allocated += s - os;
    return realloc(b, s);
}

// --- The stock API under the names itemcache_lua.h uses ---------------------------------------
struct StockApi {
    static bool isnumber(lua_State *L, int i) { return lua_isnumber(L, i) != 0; }
    static double tonumber(lua_State *L, int i) { return lua_tonumber(L, i); }
    static void settop(lua_State *L, int i) { lua_settop(L, i); }
    static void pushnil(lua_State *L) { lua_pushnil(L); }
    static void pushnumber(lua_State *L, double d) { lua_pushnumber(L, d); }
    static void newtable(lua_State *L) { lua_newtable(L); }
    static void settable(lua_State *L, int i) { lua_settable(L, i); }
    // What lua::createtable does in the client: lua_newtable with luaH_new(L, narray, 0).
    static void createtable(lua_State *L, int narray) {
        if (G(L)->nblocks >= G(L)->GCthreshold) luaC_collectgarbage(L);
        sethvalue(L->top, luaH_new(L, narray, 0));
        L->top++;
    }
    static void rawseti(lua_State *L, int i, int n) { lua_rawseti(L, i, n); }
};

static uint32_t rd32(uint32_t a) {
    uint32_t v;
    memcpy(&v, (const void *)(uintptr_t)a, 4);
    return v;
}
static uint8_t rd8(uint32_t a) { return *(const uint8_t *)(uintptr_t)a; }
static void wr32(uint32_t a, uint32_t v) { memcpy((void *)(uintptr_t)a, &v, 4); }
static uint32_t va(const void *p) { return (uint32_t)(uintptr_t)p; }

// The client's DBCache<ItemStats_C> (see test_itemcache.cpp): buckets { linkOffset, prev, next },
// records of 0x204 bytes in one arena, placed in a shuffled order (not the buckets' order).
struct Cache {
    uint8_t obj[0x40] = {};
    std::vector<uint8_t> buckets, arena;
    uint32_t mask;
    Cache(uint32_t m, const std::vector<std::pair<uint32_t, bool>> &recs) : buckets((size_t)(m + 1) * BUCKET_SIZE), mask(m) {
        wr32(va(obj) + OFF_BUCKETS, va(buckets.data()));
        wr32(va(obj) + OFF_MASK, m);
        for (uint32_t b = 0; b <= m; b++) {
            uint32_t bk = va(&buckets[b * BUCKET_SIZE]);
            wr32(bk, 4);
            wr32(bk + 8, (bk + 4) | 1);
        }
        arena.assign(recs.size() * 0x204 + 64, 0);
        std::vector<uint32_t> slot(recs.size());
        for (uint32_t i = 0; i < slot.size(); i++) slot[i] = i;
        uint32_t s = 7;
        for (size_t i = slot.size(); i > 1; i--) {
            s = s * 1103515245u + 12345u;
            std::swap(slot[i - 1], slot[(s >> 8) % i]);
        }
        uint32_t base = (va(arena.data()) + 15) & ~15u;
        for (size_t i = 0; i < recs.size(); i++) {
            uint32_t r = base + slot[i] * 0x204;
            wr32(r + REC_ID, recs[i].first);
            *(uint8_t *)(uintptr_t)(r + REC_LOADED) = recs[i].second ? 1 : 0;
            uint32_t bk = va(&buckets[(recs[i].first & mask) * BUCKET_SIZE]);
            wr32(r + 8, rd32(bk + 8));
            wr32(bk + 8, r);
        }
    }
    uint32_t cache() const { return va(obj); }
};

static Cache *g_cache;
static std::vector<uint32_t> g_ids;
static int __cdecl luaNew(lua_State *L) { return getCachedItemIds<StockApi>(L, g_cache->cache(), rd32, rd8, g_ids, true); }
static int __cdecl luaOld(lua_State *L) { return getCachedItemIds<StockApi>(L, g_cache->cache(), rd32, rd8, g_ids, false); }
// The 1.0.1 function as it was: every bucket, no read-ahead, std::sort, a table grown by settable.
static int __cdecl lua101(lua_State *L) {
    uint32_t minId = argId<StockApi>(L, 1, 1), maxId = argId<StockApi>(L, 2, 0xFFFFFFFFu);
    g_ids.clear();
    walk<0>(g_cache->cache(), rd32, rd8, [&](uint32_t id) { if (id >= minId && id <= maxId) g_ids.push_back(id); });
    std::sort(g_ids.begin(), g_ids.end());
    lua_settop(L, 0);
    pushIds<StockApi>(L, g_ids, false);
    lua_pushnumber(L, (double)g_ids.size());
    return 2;
}

static bool run(lua_State *L, const char *code) {
    if (luaL_loadbuffer(L, code, strlen(code), "test") || lua_pcall(L, 0, 0, 0)) {
        printf("  lua error: %s\n", lua_tostring(L, -1));
        lua_settop(L, 0);
        return false;
    }
    return true;
}
static bool luaTrue(lua_State *L, const char *expr) {
    char code[2048];
    snprintf(code, sizeof code, "RESULT = (%s) and 1 or 0", expr);
    if (!run(L, code)) return false;
    lua_getglobal(L, "RESULT");
    bool ok = lua_tonumber(L, -1) == 1;
    lua_settop(L, 0);
    return ok;
}

// The Lua side of the call forms, in Lua 5.0 (arg.n counts the results, nils included).
static const char *k_lua = R"(
function count(...) return arg.n end
function getn(t) local i = 0 while t[i + 1] do i = i + 1 end return i end
function ceil(a, b) local q = 0 while q * b < a do q = q + 1 end return q end
function list(t, n) local s = "" for i = 1, n do s = s .. t[i] .. "," end return s end
function sameTable(t, n, ref) if getn(t) ~= n then return false end
    for i = 1, n do if t[i] ~= ref[i] then return false end end return true end
-- Every page of [lo, hi] by maxCount, put end to end; checks each page and nextId on the way.
function paged(f, lo, hi, maxCount)
    local all, from, calls = {}, lo, 0
    while true do
        local t, n, nextId = f(from, hi, maxCount)
        calls = calls + 1
        if n > maxCount or getn(t) ~= n or calls > 100000 then return nil end
        for i = 1, n do
            if t[i] < from or t[i] > hi or (i > 1 and t[i] <= t[i - 1]) then return nil end
            all[getn(all) + 1] = t[i]
        end
        if not nextId then return all, calls end
        if n ~= maxCount or (n > 0 and nextId <= t[n]) or nextId > hi then return nil end
        from = nextId
    end
end
)";

static double now() {
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}
// Evicts the records from the CPU caches (as at login: the item cache was loaded at start-up).
static void coldCaches() {
    static std::vector<uint8_t> junk(192u << 20);
    static uint8_t v;
    for (size_t i = 0; i < junk.size(); i += 64) junk[i] = ++v;
}
// The best of the runs: the cost itself, without what other programs on the machine add.
static double best(std::vector<double> v) { return *std::min_element(v.begin(), v.end()); }

static std::vector<uint8_t> readFile(const char *path) {
    std::vector<uint8_t> d;
    FILE *f = fopen(path, "rb");
    if (!f) return d;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    d.resize(n > 0 ? n : 0);
    if (n > 0 && fread(d.data(), 1, n, f) != (size_t)n) d.clear();
    fclose(f);
    return d;
}

int main(int argc, char **argv) {
    printf("test_itemcache_lua\n");
    lua_State *L = lua_open();
    luaopen_base(L);
    lua_settop(L, 0);
    lua_register(L, "DP_GetCachedItemIds", luaNew);
    lua_register(L, "DP_Old", luaOld);
    lua_register(L, "DP_101", lua101);
    check("helpers load", run(L, k_lua));

    // --- Call forms, on a small table: ids 1..2000 every third, pending 5, 50, 4000000000.
    {
        std::vector<std::pair<uint32_t, bool>> recs;
        for (uint32_t id = 1; id <= 2000; id += 3) recs.push_back({id, true});
        recs.push_back({5, false});
        recs.push_back({50, false});
        recs.push_back({4000000000u, true});
        Cache c(255, recs);
        g_cache = &c;
        check("old form f(1, 99999): 2 results", luaTrue(L, "count(DP_GetCachedItemIds(1, 99999)) == 2"));
        check("old form: ids ascending, n = getn, pending left out",
              luaTrue(L, "(function() local t, n = DP_GetCachedItemIds(1, 99999) "
                         "return n == 667 and getn(t) == 667 and t[1] == 1 and t[2] == 4 and t[667] == 1999 end)()"));
        check("old form: presized table = the 1.0.1 table",
              luaTrue(L, "(function() local t, n = DP_GetCachedItemIds(1, 99999) local r, m = DP_Old(1, 99999) "
                         "return n == m and sameTable(t, n, r) end)()"));
        check("f(): every id, the far one too",
              luaTrue(L, "(function() local t, n = DP_GetCachedItemIds() return n == 668 and t[668] == 4000000000 end)()"));
        check("f(10): from 10", luaTrue(L, "(function() local t, n = DP_GetCachedItemIds(10) return n == 665 and t[1] == 10 end)()"));
        check("f(1, 10): 1, 4, 7, 10", luaTrue(L, "list(DP_GetCachedItemIds(1, 10)) == '1,4,7,10,'"));
        check("f(10, 1): empty table, 0", luaTrue(L, "(function() local t, n = DP_GetCachedItemIds(10, 1) return n == 0 and getn(t) == 0 end)()"));
        check("old form with a nil third argument: 2 results", luaTrue(L, "count(DP_GetCachedItemIds(1, 99999, nil)) == 2"));
        check("paged f(1, 99999, 10): 3 results, 10 ids, next 31",
              luaTrue(L, "(function() local t, n, x = DP_GetCachedItemIds(1, 99999, 10) "
                         "return count(DP_GetCachedItemIds(1, 99999, 10)) == 3 and n == 10 and getn(t) == 10 "
                         "and t[10] == 28 and x == 31 end)()"));
        check("paged, last page: nextId nil (3 results)",
              luaTrue(L, "(function() local t, n, x = DP_GetCachedItemIds(1990, 99999, 10) "
                         "return n == 4 and x == nil and count(DP_GetCachedItemIds(1990, 99999, 10)) == 3 end)()"));
        check("paged, page ends on the range's last id: next nil",
              luaTrue(L, "(function() local t, n, x = DP_GetCachedItemIds(1, 10, 4) return n == 4 and x == nil end)()"));
        check("paged, one id more than the page: next = it",
              luaTrue(L, "(function() local t, n, x = DP_GetCachedItemIds(1, 13, 4) return n == 4 and x == 13 end)()"));
        check("paged maxCount 0: no limit, nextId nil",
              luaTrue(L, "(function() local t, n, x = DP_GetCachedItemIds(1, 99999, 0) "
                         "return n == 667 and x == nil and count(DP_GetCachedItemIds(1, 99999, 0)) == 3 end)()"));
        check("paged with maxId nil: up to the top id",
              luaTrue(L, "(function() local t, n, x = DP_GetCachedItemIds(1999, nil, 5) return n == 2 and t[2] == 4000000000 and x == nil end)()"));
        check("pages of 1, 7, 100, 1000 over 1..99999 = the old form's ids",
              luaTrue(L, "(function() local r, m = DP_Old(1, 99999) "
                         "for _, k in {1, 7, 100, 1000} do local a, calls = paged(DP_GetCachedItemIds, 1, 99999, k) "
                         "if not a or not sameTable(a, m, r) or calls < ceil(m, k) or calls > ceil(m, k) + 1 then return false end "
                         "end return true end)()"));
        check("pages over 500..1500 and 1..2^32-1",
              luaTrue(L, "(function() local r, m = DP_Old(500, 1500) local a = paged(DP_GetCachedItemIds, 500, 1500, 33) "
                         "if not a or not sameTable(a, m, r) then return false end "
                         "r, m = DP_Old(1, 4294967295) a = paged(DP_GetCachedItemIds, 1, 4294967295, 50) "
                         "return a and sameTable(a, m, r) end)()"));
        check("fractional and negative arguments: as 1.0.1 (floor, 0)",
              luaTrue(L, "(function() local t, n = DP_GetCachedItemIds(-5, 10.9) local u, k, x = DP_GetCachedItemIds(1, 99999, 2.5) "
                         "return n == 4 and k == 2 and x == 7 end)()"));
        lua_setgcthreshold(L, 0);
    }

    // --- Measure: one full-range call (aux's 1..99999), 1.0.1 against 1.2.
    std::vector<uint32_t> all;
    const char *wdbPath = getenv("WOW_WDB") ? getenv("WOW_WDB") : "D:/OctoWoW/WDB/itemcache.wdb";
    std::vector<uint8_t> wdb = readFile(wdbPath);
    if (wdb.size() >= 28 && memcmp(wdb.data(), "BDIW", 4) == 0) {
        for (size_t p = 20; p + 8 <= wdb.size();) {
            uint32_t id, len;
            memcpy(&id, &wdb[p], 4);
            memcpy(&len, &wdb[p + 4], 4);
            if (id == 0 && len == 0) break;
            all.push_back(id);
            p += 8 + (size_t)len;
        }
    }
    const char *source = "itemcache.wdb";
    if (all.empty()) {
        source = "synthetic";
        for (uint32_t i = 0; i < 53490; i++) all.push_back(1 + (uint32_t)(((uint64_t)i * 2654435761u) % 200000));
        std::sort(all.begin(), all.end());
        all.erase(std::unique(all.begin(), all.end()), all.end());
    }
    std::vector<std::pair<uint32_t, bool>> recs;
    for (uint32_t id : all) recs.push_back({id, true});
    Cache big(0xFFFF, recs);
    g_cache = &big;
    int runs = argc > 1 ? atoi(argv[1]) : 15;
    printf("  measure: %u records (%s), best of %d runs; cold = CPU caches flushed first\n", (unsigned)all.size(),
           source, runs);

    std::vector<uint32_t> out;
    auto walkOld = [&]() { // 1.0.1: every bucket, no read-ahead, then sort
        out.clear();
        walk<0>(big.cache(), rd32, rd8, [&](uint32_t id) { out.push_back(id); }, 1, 99999);
        std::sort(out.begin(), out.end());
    };
    auto walkNew = [&]() { collect(big.cache(), rd32, rd8, 1, 99999, 0, out); };
    auto time = [&](auto &&f, bool cold) {
        std::vector<double> t;
        for (int i = 0; i < runs; i++) {
            if (cold) coldCaches();
            double t0 = now();
            f();
            t.push_back(now() - t0);
        }
        return best(t);
    };
    double wOldW = time(walkOld, false), wOldC = time(walkOld, true);
    double wNewW = time(walkNew, false), wNewC = time(walkNew, true);
    size_t n = out.size();
    std::vector<uint32_t> unsorted;
    auto walkOnly = [&]() {
        unsorted.clear();
        walk(big.cache(), rd32, rd8, [&](uint32_t id) { unsorted.push_back(id); }, 1, 99999);
    };
    auto walkOnly0 = [&]() {
        unsorted.clear();
        walk<0>(big.cache(), rd32, rd8, [&](uint32_t id) { unsorted.push_back(id); }, 1, 99999);
    };
    double wOnly0C = time(walkOnly0, true), wOnlyC = time(walkOnly, true);
    std::vector<double> ts;
    for (int i = 0; i < runs; i++) {
        out = unsorted;
        double t0 = now();
        std::sort(out.begin(), out.end());
        ts.push_back(now() - t0);
    }
    std::vector<double> tb;
    for (int i = 0; i < runs; i++) {
        out = unsorted;
        double t0 = now();
        sortIds(out, 0, 1, 99999);
        tb.push_back(now() - t0);
    }
    printf("    walk alone, cold: %.2f ms without read-ahead, %.2f ms with; sort: std::sort %.2f ms, bitmap %.2f ms\n",
           wOnly0C, wOnlyC, best(ts), best(tb));
    printf("  cache walk + sort, %u ids:      1.0.1 %6.2f ms warm %6.2f ms cold | 1.2 %6.2f ms warm %6.2f ms cold\n",
           (unsigned)n, wOldW, wOldC, wNewW, wNewC);

    // The table alone: the ids already listed, pushed both ways.
    lua_setgcthreshold(L, 1 << 30); // no GC inside the measure: its cost is the garbage, counted
    auto table = [&](bool presized, uint64_t *bytes) {
        std::vector<double> t;
        for (int i = 0; i < runs; i++) {
            lua_settop(L, 0);
            lua_setgcthreshold(L, 0);
            lua_setgcthreshold(L, 1 << 30);
            uint64_t a0 = g_allocated;
            double t0 = now();
            pushIds<StockApi>(L, out, presized);
            t.push_back(now() - t0);
            *bytes = g_allocated - a0;
        }
        lua_settop(L, 0);
        return best(t);
    };
    uint64_t bOld = 0, bNew = 0;
    double tOld = table(false, &bOld), tNew = table(true, &bNew);
    size_t final = 32 + n * sizeof(TObject); // the table and its array, as made presized
    printf("  Lua table of %u ids:            1.0.1 %6.2f ms, %4u KB allocated (%u KB unused slots) | 1.2 %6.2f ms, %4u KB\n",
           (unsigned)n, tOld, (unsigned)(bOld >> 10), (unsigned)((bOld - final) >> 10), tNew, (unsigned)(bNew >> 10));

    // The whole call, as the game runs it (cold records), from Lua.
    auto call = [&](const char *f, const char *args = "1, 99999") {
        char code[128];
        snprintf(code, sizeof code, "local t, n = %s(%s)", f, args);
        std::vector<double> t;
        for (int i = 0; i < runs; i++) {
            lua_setgcthreshold(L, 0);
            lua_setgcthreshold(L, 1 << 30);
            coldCaches();
            double t0 = now();
            run(L, code);
            t.push_back(now() - t0);
        }
        return best(t);
    };
    double cOld = call("DP_101"), cNew = call("DP_GetCachedItemIds");
    printf("  full call f(1, 99999), cold:    1.0.1 %6.2f ms | 1.2 %6.2f ms\n", cOld, cNew);
    cOld = call("DP_101", "40001, 45000"), cNew = call("DP_GetCachedItemIds", "40001, 45000");
    printf("  call f(40001, 45000), cold:     1.0.1 %6.2f ms | 1.2 %6.2f ms\n", cOld, cNew);
    auto page = [&](uint32_t from, uint32_t maxCount) {
        std::vector<double> t;
        for (int i = 0; i < runs; i++) {
            coldCaches();
            double t0 = now();
            collect(big.cache(), rd32, rd8, from, 99999, maxCount, out);
            t.push_back(now() - t0);
        }
        return best(t);
    };
    std::vector<double> t;
    for (int i = 0; i < runs; i++) {
        coldCaches();
        double t0 = now();
        collect(big.cache(), rd32, rd8, 40001, 45000, 0, out);
        t.push_back(now() - t0);
    }
    printf("  f(40001, 45000) (5,000 ids wide, %u found), cold: %.2f ms\n", (unsigned)out.size(), best(t));
    printf("  paged f(1, 99999, 1000), cold:  first page %.2f ms, a page from 50000 %.2f ms\n", page(1, 1000),
           page(50000, 1000));

    lua_close(L);
    printf(g_failures ? "test_itemcache_lua: %d FAILED\n" : "test_itemcache_lua: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
