// A unit argument of the DP_ Lua functions (1.0), shared by models.cpp and
// tests/test_unitarg.cpp: a "0x%016llX" GUID string (SuperWoW style) or a unit
// token ("player", "pet", "target"...) the game resolves. The game's side
// (token -> GUID, GUID -> position) is passed in, so the rules are testable
// without the game.
#pragma once

#include <stdint.h>
#include <stdlib.h>

namespace unitarg {

// "0x..." / "0X...": true, *guid = the hex number (0 if it is not one).
inline bool parseGuid(const char *s, uint64_t *guid) {
    if (!s || s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) return false;
    *guid = strtoull(s + 2, nullptr, 16);
    return true;
}

// The GUID of a unit argument: a GUID string as is, else tokenGuid(s) (0: none).
template <class TokenFn> uint64_t resolve(const char *s, TokenFn tokenGuid) {
    if (!s || !*s) return 0;
    uint64_t g;
    if (parseGuid(s, &g)) return g;
    return tokenGuid(s);
}

// The centre of a scan (DP_GetNearbyCreatures(range [, unit])): without a unit, the
// player's position and true; with one, its position (position(guid, &out) -> found)
// and true, or the player's position and false when it is not found.
template <class V, class PosFn> bool centre(bool given, uint64_t guid, PosFn position, const V &player, V *out) {
    if (given && guid && position(guid, out)) return true;
    *out = player;
    return !given;
}

} // namespace unitarg
