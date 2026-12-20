// DP_ScanPlayers's Lua side (1.3), written once for two Lua APIs, as itemcache_lua.h: the client's
// (scanplayers.cpp, lua.h) and the stock Lua 5.0.3 of the host tests (tests/test_scanplayers.cpp).
// Api provides, as the C API with the same names: type, next, tonumber, tostring, settop, pushnil,
// pushboolean, pushnumber, pushstring, newtable, gettable, settable.
#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <vector>

#include "scan_lua.h"

namespace scanplayers {

using scanlua::GuidText;
using scanlua::TNIL;
using scanlua::TNUMBER;
using scanlua::TSTRING;
using scanlua::TTABLE;
constexpr int TNONE = -1;
constexpr double DEFAULT_RANGE = 50; // as DP_ScanCreatures

// "0x" and 1 to 16 hexadecimal digits of either case; 0 for anything else.
inline uint64_t parseGuid(const char *s) {
    if (s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) return 0;
    uint64_t g = 0;
    int n = 0;
    for (const char *p = s + 2; *p; p++, n++) {
        int c = *p | 0x20, d = *p >= '0' && *p <= '9' ? *p - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0 || n == 16) return 0;
        g = g << 4 | (uint64_t)d;
    }
    return g;
}

inline uint32_t hashName(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

// The string keys of a table: player names (exact) or GUIDs. The names are the table's own
// strings: valid while it is on the stack.
struct Filter {
    struct Name {
        uint32_t hash;
        const char *s;
    };
    std::vector<Name> names;
    std::vector<uint64_t> guids;
    void clear() { names.clear(), guids.clear(); }
    template <class Api, class L> void read(L l, int t) {
        clear();
        Api::pushnil(l);
        while (Api::next(l, t)) {
            if (Api::type(l, -2) == TSTRING) { // else tostring would convert the key, and next would fail
                const char *s = Api::tostring(l, -2);
                if (uint64_t g = parseGuid(s)) guids.push_back(g);
                else names.push_back({hashName(s), s});
            }
            Api::settop(l, -2); // the value; the key stays for next
        }
    }
    bool hasGuid(uint64_t g) const {
        for (uint64_t x : guids)
            if (x == g) return true;
        return false;
    }
    bool hasName(const char *name) const {
        if (names.empty() || !*name) return false;
        const uint32_t h = hashName(name);
        for (const Name &n : names)
            if (n.hash == h && strcmp(n.s, name) == 0) return true;
        return false;
    }
};

struct Player {
    uint64_t guid;
    float x, y, z;
    float reach; // UNIT_FIELD_COMBATREACH, never negative
    bool dead;
};

// DP_ScanPlayers(out [, range [, filter]]) -> n. Source: bool begin(Player *me) (false: not in the
// world), bool next(Player *p), and const char *name() of the player next gave. Everything that
// leaves a player out comes before the first push.
template <class Api, class L, class Source> int scan(L l, Source &src, Filter &filter) {
    const int range_type = Api::type(l, 2), filter_type = Api::type(l, 3);
    const bool bad = Api::type(l, 1) != TTABLE ||
                     (range_type != TNIL && range_type != TNONE && range_type != TNUMBER) ||
                     (filter_type != TNIL && filter_type != TNONE && filter_type != TTABLE);
    const double range = range_type == TNUMBER ? Api::tonumber(l, 2) : DEFAULT_RANGE;
    const bool filtered = filter_type == TTABLE;
    int n = 0;
    Player me, p;
    if (!bad && range >= 0 && src.begin(&me)) {
        Api::settop(l, 3);
        if (filtered) filter.read<Api>(l, 3);
        while (src.next(&p)) {
            if (p.guid == me.guid) continue;
            const double dx = (double)p.x - me.x, dy = (double)p.y - me.y, dz = (double)p.z - me.z;
            const double sq = dx * dx + dy * dy + dz * dz;
            if (!(sq <= range * range)) continue;
            const bool by_guid = filtered && filter.hasGuid(p.guid);
            if (filtered && !by_guid && filter.names.empty()) continue;
            const char *name = src.name();
            if (filtered && !by_guid && !filter.hasName(name)) continue;
            Api::pushnumber(l, ++n);
            Api::gettable(l, 1); // out[n]
            if (Api::type(l, -1) != TTABLE) {
                Api::settop(l, 3);
                Api::pushnumber(l, n);
                Api::newtable(l);
                Api::settable(l, 1);
                Api::pushnumber(l, n);
                Api::gettable(l, 1);
            }
            scanlua::setText<Api>(l, "guid", GuidText(p.guid).s);
            scanlua::setText<Api>(l, "name", name);
            scanlua::set<Api>(l, "dist", sqrt(sq));
            scanlua::set<Api>(l, "reach", (double)me.reach + p.reach);
            scanlua::setFlag<Api>(l, "dead", p.dead);
            scanlua::set<Api>(l, "x", p.x);
            scanlua::set<Api>(l, "y", p.y);
            scanlua::set<Api>(l, "z", p.z);
            Api::settop(l, 3);
        }
        filter.clear(); // no pointer into the table kept past the call
    }
    Api::settop(l, 0);
    Api::pushnumber(l, n);
    return 1;
}

} // namespace scanplayers
