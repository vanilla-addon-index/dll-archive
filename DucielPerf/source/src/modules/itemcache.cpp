// DP_GetCachedItemIds (1.0.1): the ids of the items the client's item cache holds, for addons
// that build an item list (aux probed GetItemInfo("item:" .. id) for every id 1..99999 at each
// login, 351 freeze samples). Read-only: it walks the client's own DBCache<ItemStats_C> (the data
// GetItemInfo reads, see itemcache_core.h) and never asks the server anything.
//
// Lua:
//   DP_GetCachedItemIds([minId [, maxId]]) -> ids, n
//     ids: a new table { id1, id2, ..., idn }, ascending, of every item id with a loaded record
//     (GetItemInfo("item:" .. id) returns its name now), optionally kept to minId..maxId
//     (inclusive). Items the client asked the server about and has no answer for yet are left
//     out. nil when the client's code is not the one this was written for (callers then keep
//     their own loop).
//   DP_GetCachedItemIds(minId, maxId, maxCount) -> ids, n, nextId   (1.2, paging)
//     the same, at most maxCount ids (the smallest of the range); nextId: where to resume
//     (DP_GetCachedItemIds(nextId, maxId, maxCount)), nil when the range has no other id. A
//     maxCount below 1 means no limit (nextId nil). minId and maxId as above (nil: 1, every id).
//
// 1.2, the cost of one call: a range narrower than the cache's table reads only the records that
// can be in it (itemcache_core.h walk), the records are read ahead (prefetch), the result table is
// made at its final size and filled with lua_rawseti (no growth, no rehash, no garbage arrays).
#include "itemcache.h"

#include <windows.h>

#include <vector>

#include "../core/core.h"
#include "../core/lua.h"
#include "itemcache_lua.h"

namespace itemcache {
namespace {

int g_known = -1; // layoutKnown(), checked once
int g_table = -1; // tableKnown(), checked once

bool readMem(uint32_t va, uint8_t *out, size_t n) {
    memcpy(out, (const void *)(uintptr_t)va, n);
    return true;
}

bool known() {
    if (g_known < 0) {
        g_known = layoutKnown(readMem);
        if (!g_known) log_write("itemcache: unknown client code at the item cache lookup, DP_GetCachedItemIds returns nil");
    }
    return g_known != 0;
}

bool tableOk() {
    if (g_table < 0) {
        g_table = tableKnown(readMem);
        if (!g_table) log_write("itemcache: unknown client code at lua_newtable/luaH_new/lua_rawseti, the id table grows as before");
    }
    return g_table != 0;
}

struct ClientApi {
    static bool isnumber(lua_State L, int i) { return lua::isnumber(L, i); }
    static double tonumber(lua_State L, int i) { return lua::tonumber(L, i); }
    static void settop(lua_State L, int i) { lua::settop(L, i); }
    static void pushnil(lua_State L) { lua::pushnil(L); }
    static void pushnumber(lua_State L, double d) { lua::pushnumber(L, d); }
    static void newtable(lua_State L) { lua::newtable(L); }
    static void settable(lua_State L, int i) { lua::settable(L, i); }
    static void createtable(lua_State L, int n) { lua::createtable(L, n); }
    static void rawseti(lua_State L, int i, int n) { lua::rawseti(L, i, n); }
};

int __fastcall luaGetCachedItemIds(lua_State L) {
    if (!known()) {
        lua::settop(L, 0);
        lua::pushnil(L);
        return 1;
    }
    static std::vector<uint32_t> ids; // kept between calls: no allocation once grown
    return getCachedItemIds<ClientApi>(
        L, CACHE, [](uint32_t a) { return rd<uint32_t>(a); }, [](uint32_t a) { return rd<uint8_t>(a); }, ids,
        tableOk());
}

} // namespace

void registerLua() { lua::registerFunction("DP_GetCachedItemIds", &luaGetCachedItemIds); }

} // namespace itemcache
