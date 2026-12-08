// Lua garbage collector fixes (pure logic, no game access; tested by
// tests/test_luagc.cpp).
//
// 1. (0.9.40) Weak-table leak. The client's Lua is 5.0.2. Its sweeplist
//    (0x6F7210) decides "dead" by comparing the whole mark byte with the
//    limit, but traversetable keeps a table's weak mode (KEYWEAK 0x02,
//    VALUEWEAK 0x04) in that same byte. A table that was ever traversed while
//    weak (setmetatable(t, {__mode = "k"})) therefore never tests dead: it
//    and everything only it references stay in memory until the game closes,
//    and every later collection walks past them again. Lua 5.0.3 fixed this
//    by masking the weak bits out of the dead test; the client never got the
//    fix. sweepList below is the client's sweeplist with that mask, nothing
//    else changed (same unlink order, survivors lose bit 0 only, weak bits
//    kept on survivors, as upstream). Found by wow_turbo
//    (github.com/athei/wow-mods, MIT, commit cc26b6c).
//
// GC object header (all collectable Lua 5.0 objects): +0 next, +4 tag,
// +5 mark byte (bit 0 reachable, 0x02/0x04 weak mode on tables, 0x10 fixed).
// limit: 0 for a normal collection; 0x100 when lua_close frees everything.
#pragma once

#include <stdint.h>

namespace luagc {

constexpr uint8_t WEAK_BITS = 0x06;

struct SweepCount {
    uint32_t freed;   // objects freed (sweeplist's return value)
    uint32_t zombies; // of them, freed only thanks to the mask (5.0.2 kept them)
};

// rd32(a) / wr32(a, v) / rd8(a) / wr8(a, v) access the client's memory;
// freeObj(o) is the client's freeobj(L, o). Returns sweeplist's count.
template <class Mem, class Free>
uint32_t sweepList(Mem &m, uint32_t anchor, int32_t limit, Free freeObj, SweepCount *c = nullptr) {
    uint32_t count = 0;
    uint32_t p = anchor;
    for (uint32_t curr; (curr = m.rd32(p)) != 0;) {
        uint8_t mark = m.rd8(curr + 5);
        if ((int32_t)(mark & ~WEAK_BITS) > limit) {
            m.wr8(curr + 5, (uint8_t)(mark & 0xFE)); // unmark
            p = curr;                                // &curr->next (next is at +0)
        } else {
            count++;
            if (c && (int32_t)mark > limit) c->zombies++;
            m.wr32(p, m.rd32(curr)); // unlink
            freeObj(curr);
        }
    }
    if (c) c->freed += count;
    return count;
}

} // namespace luagc
