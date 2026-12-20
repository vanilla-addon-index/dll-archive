// DP_GetCachedItemIds's Lua side (1.2), written once for two Lua APIs: the client's (itemcache.cpp,
// lua.h) and the stock Lua 5.0.3 of the host tests (tests/test_itemcache_lua.cpp), so the call
// forms are tested in a real Lua. Api provides, as the C API with the same names:
//   isnumber(L, i), tonumber(L, i), settop(L, i), pushnil(L), pushnumber(L, d),
//   newtable(L), settable(L, i), createtable(L, narray), rawseti(L, i, n)
#pragma once

#include <vector>

#include "itemcache_core.h"

namespace itemcache {

template <class Api, class L>
uint32_t argId(L l, int i, uint32_t def) {
    if (!Api::isnumber(l, i)) return def;
    double v = Api::tonumber(l, i);
    if (v <= 0) return 0;
    if (v >= 4294967295.0) return 0xFFFFFFFFu;
    return (uint32_t)v;
}

// The ids as a new table at index 1 (the stack is empty). presized: made at its final size and
// filled with rawseti; else as 1.0.1 (an empty table, then settable per id: it grows as it fills).
template <class Api, class L>
void pushIds(L l, const std::vector<uint32_t> &ids, bool presized) {
    int n = (int)ids.size();
    if (presized) {
        Api::createtable(l, n);
        for (int i = 0; i < n; i++) {
            Api::pushnumber(l, (double)ids[i]);
            Api::rawseti(l, 1, i + 1);
        }
        return;
    }
    Api::newtable(l);
    for (int i = 0; i < n; i++) {
        Api::pushnumber(l, (double)(i + 1));
        Api::pushnumber(l, (double)ids[i]);
        Api::settable(l, 1);
    }
}

// DP_GetCachedItemIds([minId [, maxId [, maxCount]]]) on the table at `cache`: ids, n (two
// results, as 1.0.1, when argument 3 is not a number), or ids, n, nextId|nil. ids: kept between
// calls by the caller (no allocation once grown).
template <class Api, class L, class Rd32, class Rd8>
int getCachedItemIds(L l, uint32_t cache, Rd32 &&rd32, Rd8 &&rd8, std::vector<uint32_t> &ids, bool presized) {
    uint32_t minId = argId<Api>(l, 1, 1), maxId = argId<Api>(l, 2, 0xFFFFFFFFu);
    bool paged = Api::isnumber(l, 3);
    uint32_t maxCount = paged ? argId<Api>(l, 3, 0) : 0;
    Page p = collect(cache, rd32, rd8, minId, maxId, maxCount, ids);
    Api::settop(l, 0);
    pushIds<Api>(l, ids, presized);
    Api::pushnumber(l, (double)ids.size());
    if (!paged) return 2;
    if (p.next)
        Api::pushnumber(l, (double)p.next);
    else
        Api::pushnil(l);
    return 3;
}

} // namespace itemcache
