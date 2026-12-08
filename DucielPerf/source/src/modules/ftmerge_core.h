// ft_merge (0.9.13, 0.9.14): damage numbers of one spell that land within a
// short window are shown individually up to a threshold N; when the group gets
// its (N+1)-th hit, the numbers it already showed are removed and the whole
// group shows one number with the sum and the hit count ("9620 (102 hits)").
// N = 1: any group of 2+ hits merges.
// Pure logic, testable without the game (tests/test_ftplace.cpp). The client
// side (creating / rewriting the number) is in framestats.cpp.
//
// A group is one (spell record, periodic or direct, number type, colour)
// within WINDOW_MS of its first hit. Type 0 = normal hit or DoT tick, 2 = crit:
// crits get their own group. Only damage numbers (0x6128B0) are grouped;
// miss / absorb / resist text (0x607140), XP and honor are never merged.
#pragma once

#include <stdint.h>
#include <stdio.h>

namespace ftmerge {

constexpr uint32_t WINDOW_MS = 100; // a Volley wave or a trap's ticks land within 1-5 frames
constexpr int MAX_GROUPS = 16;
constexpr int N_MAX = 1000;
constexpr int MAX_SHOWN = N_MAX; // a group shows at most N numbers before it merges

// A number shown for a hit of the group, before it merged (0.9.14). Checked
// before removal: the same pointer still in the same unit's slot, same type
// and spawn time (a freed number's memory can be reused).
struct Shown {
    uint32_t number, unit, spawn;
};

struct Key {
    uint32_t spell;  // spell record pointer (0 = melee)
    uint32_t colour; // colour pointer given to the number (0 = melee default, 0xC4D8A0 spell, 0xC4D8CC pet melee)
    uint8_t type;    // 0 normal, 2 crit
    uint8_t periodic;
};
inline bool sameKey(const Key &a, const Key &b) {
    return a.spell == b.spell && a.colour == b.colour && a.type == b.type && a.periodic == b.periodic;
}

struct Group {
    bool used;
    Key key;
    uint32_t start; // client time (ms) of the first hit
    uint32_t count; // hits, shown or not
    int64_t sum;    // their amounts
    uint32_t first_unit;  // container (PLAYERNAMEDESC*) of the first hit
    uint32_t target_unit; // container of the player's target, if hit in this group (0 = not yet)
    uint32_t number;      // the merged number (WORLDTEXTSTRING*), 0 = none yet
    uint32_t number_unit; // the container holding it
    uint32_t nshown;      // numbers shown before the group merged (0.9.14)
    Shown shown[MAX_SHOWN];
};

struct State {
    Group g[MAX_GROUPS];
};

inline bool windowOpen(const Group &g, uint32_t now) { return (uint32_t)(now - g.start) <= WINDOW_MS; }

// The group of this hit: the open one with the same key, else a new one (in a
// free or expired entry, else the oldest).
inline Group &groupFor(State &s, const Key &k, uint32_t now) {
    Group *free_g = nullptr, *oldest = nullptr;
    for (int i = 0; i < MAX_GROUPS; i++) {
        Group &g = s.g[i];
        if (g.used && windowOpen(g, now)) {
            if (sameKey(g.key, k)) return g;
            if (!oldest || (int32_t)(g.start - oldest->start) < 0) oldest = &g;
            continue;
        }
        if (!free_g) free_g = &g;
    }
    Group &g = free_g ? *free_g : *oldest; // all MAX_GROUPS open: reuse the oldest
    g.count = 0; // field by field: shown[] is large and needs no clearing
    g.sum = 0;
    g.first_unit = g.target_unit = g.number = g.number_unit = 0;
    g.nshown = 0;
    g.used = true;
    g.key = k;
    g.start = now;
    return g;
}

enum Action {
    SHOW,       // create this hit's number normally (then recordShown)
    MERGE_FIRST, // the group just merged: remove its shown numbers, then create the merged number
    MERGE,      // do not create it: update the group's merged number
};

// Counts one hit (amount > 0) of `unit`. `is_target`: unit is the player's target.
inline Action hit(Group &g, int threshold, uint32_t unit, bool is_target, uint32_t amount) {
    g.count++;
    g.sum += amount;
    if (g.count == 1) g.first_unit = unit;
    if (is_target) g.target_unit = unit;
    if (threshold <= 0 || g.count <= (uint32_t)threshold) return SHOW;
    return g.count == (uint32_t)threshold + 1 ? MERGE_FIRST : MERGE;
}

// A SHOW hit's number was created.
inline void recordShown(Group &g, uint32_t number, uint32_t unit, uint32_t spawn) {
    if (number && g.nshown < (uint32_t)MAX_SHOWN) g.shown[g.nshown++] = Shown{number, unit, spawn};
}

// Where the merged number goes: the target if it was hit in this group, else the first unit.
inline uint32_t anchorUnit(const Group &g) { return g.target_unit ? g.target_unit : g.first_unit; }

// The merged text, always < 0x40 bytes (the number's text buffer).
inline void text(char out[0x40], const Group &g) {
    snprintf(out, 0x40, "%lld (%u hits)", (long long)g.sum, (unsigned)g.count);
}

inline int clampThreshold(int n) { return n <= 0 ? 0 : n > N_MAX ? N_MAX : n; }

} // namespace ftmerge
