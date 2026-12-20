// The Lua side of DP_ScanCreatures's entries and of DP_GetRaidTargets (1.3), written once for two
// Lua APIs, as itemcache_lua.h: the client's (models.cpp, lua.h) and the stock Lua 5.0.3 of the
// host tests (tests/test_scan_lua.cpp). Api provides, as the C API with the same names: type, next,
// tonumber, tostring, settop, pushnil, pushboolean, pushnumber, pushstring, newtable, gettable,
// settable.
//
// Garbage: a field written again costs nothing (the field names are the table's own keys, and a
// string that a table still holds is found again, not made). Two things are not free:
//  - a GUID no Lua value holds any more, once the collector has freed it: the string is made again.
//    An entry keeps the GUIDs it was last given, so only a creature's new target can cost one.
//  - a field set to nil. Lua 5.0 adds the key for it when it is missing, and the collector drops
//    the keys without a value: clearing `target` at every scan would use up the table's free nodes
//    and reallocate it (a rehash) every few collections. So clearField writes nil only over a
//    value, and a creature without a target costs nothing however long that lasts.
#pragma once

#include <stdint.h>
#include <string.h>

#include <vector>

namespace scanlua {

constexpr int TNIL = 0, TNUMBER = 3, TSTRING = 4, TTABLE = 5; // as Lua 5.0, client and stock

// "0x%016llX".
struct GuidText {
    char s[19];
    explicit GuidText(uint64_t g) {
        s[0] = '0', s[1] = 'x', s[18] = 0;
        for (int i = 17; i >= 2; i--, g >>= 4) s[i] = "0123456789ABCDEF"[g & 15];
    }
};

template <class Api, class L> void set(L l, const char *k, double v) {
    Api::pushstring(l, k);
    Api::pushnumber(l, v);
    Api::settable(l, -3);
}
template <class Api, class L> void setText(L l, const char *k, const char *v) {
    Api::pushstring(l, k);
    Api::pushstring(l, v);
    Api::settable(l, -3);
}
template <class Api, class L> void setFlag(L l, const char *k, bool v) {
    Api::pushstring(l, k);
    Api::pushboolean(l, v);
    Api::settable(l, -3);
}
template <class Api, class L> void clearField(L l, const char *k) {
    Api::pushstring(l, k);
    Api::gettable(l, -2);
    const bool there = Api::type(l, -1) != TNIL;
    Api::settop(l, -2);
    if (!there) return;
    Api::pushstring(l, k);
    Api::pushnil(l);
    Api::settable(l, -3);
}

// DP_ScanCreatures's third argument: a table whose keys are names (exact) or entries (numbers, as
// DP_ScanGameObjects). A creature is kept when its name or its entry is there. The names are the
// table's own strings: valid while it is on the stack.
struct Filter {
    std::vector<const char *> names;
    std::vector<double> entries;
    void clear() { names.clear(), entries.clear(); }
    template <class Api, class L> void read(L l, int t) {
        clear();
        Api::pushnil(l);
        while (Api::next(l, t)) {
            const int k = Api::type(l, -2);
            if (k == TSTRING) names.push_back(Api::tostring(l, -2)); // no conversion: a string
            if (k == TNUMBER) entries.push_back(Api::tonumber(l, -2));
            Api::settop(l, -2); // the value; the key stays for next
        }
    }
    bool hasEntry(uint32_t entry) const {
        for (double e : entries)
            if (e == (double)entry) return true;
        return false;
    }
    bool hasName(const char *name) const {
        if (*name)
            for (const char *n : names)
                if (strcmp(n, name) == 0) return true;
        return false;
    }
};

struct Creature {
    uint64_t guid, target; // target 0: none
    const char *name;
    uint32_t entry, hp, hpMax;
    bool dead, combat;
    float x, y, z, facing;
};

// out[n] = c, with out at index 1 (the table already there, or a new one).
template <class Api, class L> void pushCreature(L l, int n, const Creature &c) {
    Api::pushnumber(l, n);
    Api::gettable(l, 1);
    if (Api::type(l, -1) != TTABLE) {
        Api::settop(l, -2);
        Api::pushnumber(l, n);
        Api::newtable(l);
        Api::settable(l, 1);
        Api::pushnumber(l, n);
        Api::gettable(l, 1);
    }
    setText<Api>(l, "guid", GuidText(c.guid).s);
    set<Api>(l, "entry", c.entry);
    setText<Api>(l, "name", c.name);
    setFlag<Api>(l, "dead", c.dead);
    setFlag<Api>(l, "combat", c.combat);
    set<Api>(l, "hp", c.hp);
    set<Api>(l, "hpMax", c.hpMax);
    set<Api>(l, "x", c.x);
    set<Api>(l, "y", c.y);
    set<Api>(l, "z", c.z);
    set<Api>(l, "facing", c.facing);
    if (c.target)
        setText<Api>(l, "target", GuidText(c.target).s);
    else
        clearField<Api>(l, "target");
    Api::settop(l, -2);
}

// DP_GetRaidTargets(out) -> n: out[1..8] = the GUID wearing each raid target icon (guids[0..7], the
// client's table), or false; n icons are worn. out not a table: 0.
template <class Api, class L> int raidTargets(L l, const uint64_t *guids) {
    int n = 0;
    if (Api::type(l, 1) == TTABLE) {
        for (int i = 0; i < 8; i++) {
            Api::pushnumber(l, i + 1);
            if (guids[i]) {
                n++;
                Api::pushstring(l, GuidText(guids[i]).s);
            } else {
                Api::pushboolean(l, false);
            }
            Api::settable(l, 1);
        }
    }
    Api::settop(l, 0);
    Api::pushnumber(l, n);
    return 1;
}

} // namespace scanlua
