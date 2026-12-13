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
#include "itemcache.h"

#include <windows.h>

#include <algorithm>
#include <vector>

#include "../core/core.h"
#include "../core/lua.h"
#include "itemcache_core.h"

namespace itemcache {
namespace {

int g_known = -1; // layoutKnown(), checked once

bool known() {
    if (g_known < 0) {
        g_known = layoutKnown([](uint32_t va, uint8_t *out, size_t n) {
            memcpy(out, (const void *)(uintptr_t)va, n);
            return true;
        });
        if (!g_known) log_write("itemcache: unknown client code at the item cache lookup, DP_GetCachedItemIds returns nil");
    }
    return g_known != 0;
}

uint32_t argId(lua_State L, int i, uint32_t def) {
    if (!lua::isnumber(L, i)) return def;
    double v = lua::tonumber(L, i);
    if (v <= 0) return 0;
    if (v >= 4294967295.0) return 0xFFFFFFFFu;
    return (uint32_t)v;
}

int __fastcall luaGetCachedItemIds(lua_State L) {
    if (!known()) {
        lua::settop(L, 0);
        lua::pushnil(L);
        return 1;
    }
    uint32_t minId = argId(L, 1, 1), maxId = argId(L, 2, 0xFFFFFFFFu);
    static std::vector<uint32_t> ids; // kept between calls: no allocation once grown
    ids.clear();
    walk(
        CACHE, [](uint32_t a) { return rd<uint32_t>(a); }, [](uint32_t a) { return rd<uint8_t>(a); },
        [](uint32_t id) { ids.push_back(id); }, minId, maxId);
    std::sort(ids.begin(), ids.end());
    lua::settop(L, 0);
    lua::newtable(L);
    for (size_t i = 0; i < ids.size(); i++) {
        lua::pushnumber(L, (double)(i + 1));
        lua::pushnumber(L, (double)ids[i]);
        lua::settable(L, 1);
    }
    lua::pushnumber(L, (double)ids.size());
    return 2;
}

} // namespace

void registerLua() { lua::registerFunction("DP_GetCachedItemIds", &luaGetCachedItemIds); }

} // namespace itemcache
