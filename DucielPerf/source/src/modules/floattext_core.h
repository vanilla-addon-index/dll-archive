// Floating combat text settings (0.9.12): pure logic, testable on a fake
// table (tests/test_floattext.cpp). See docs/floating-combat-text-analysis.md.
//
// ft_life_ms: the client's per-type table at 0xCE8828 (0x1C bytes per type:
// +0 rise (float), +4 fade-in end, +8 fade-out start, +0xC lifetime, all ms,
// int32, read live by every number's update). Only type 0 is changed: normal
// hits, every DoT tick (and miss/absorb text). Crits (type 2) are direct hits
// only in 1.12 and keep their 1500 ms.
#pragma once

#include <stdint.h>

namespace ftext {

// Vanilla values of type 0 (build 5875, filled by 0x6C79A0 at startup).
constexpr int32_t VANILLA_FADE_IN = 150, VANILLA_FADE_OUT = 760, VANILLA_LIFE = 1500;
constexpr int LIFE_MIN = 300, LIFE_MAX = 3000;

// The 3 int32 at row+4 (fade-in end, fade-out start, lifetime).
struct LifeState {
    bool applied;     // our values are in the table
    int32_t saved[3]; // the table's values before we wrote ours
    int32_t wrote[3]; // what we wrote (checked before restoring or rewriting)
};

inline int clampLife(int ms) {
    if (ms <= 0) return 0;
    return ms < LIFE_MIN ? LIFE_MIN : ms > LIFE_MAX ? LIFE_MAX : ms;
}

// Fade-out starts at the same fraction of the life as in the client (760 of
// 1500); the fade-in stays 150 ms unless that would reach the fade-out.
inline void lifeValues(int life, int32_t out[3]) {
    int32_t fade_out = (int32_t)((int64_t)VANILLA_FADE_OUT * life / VANILLA_LIFE);
    int32_t fade_in = VANILLA_FADE_IN < fade_out ? VANILLA_FADE_IN : fade_out / 2;
    out[0] = fade_in;
    out[1] = fade_out;
    out[2] = life;
}

enum LifeResult {
    LIFE_OK,         // table holds what was asked (ours, or the client's for 0)
    LIFE_UNEXPECTED, // the table did not hold the values we expected: nothing written
};

// Makes the table hold `ms` (0 = the client's values). f[0..2] = row+4..row+0xC.
inline LifeResult setLife(volatile int32_t *f, int ms, LifeState &st) {
    ms = clampLife(ms);
    if (st.applied && (f[0] != st.wrote[0] || f[1] != st.wrote[1] || f[2] != st.wrote[2])) {
        st.applied = false; // somebody else changed it: leave it alone
        return LIFE_UNEXPECTED;
    }
    if (ms == 0) {
        if (st.applied) {
            for (int i = 0; i < 3; i++) f[i] = st.saved[i];
            st.applied = false;
        }
        return LIFE_OK;
    }
    if (!st.applied) {
        if (f[0] != VANILLA_FADE_IN || f[1] != VANILLA_FADE_OUT || f[2] != VANILLA_LIFE) return LIFE_UNEXPECTED;
        for (int i = 0; i < 3; i++) st.saved[i] = f[i];
    }
    int32_t v[3];
    lifeValues(ms, v);
    // Main thread only (settings and the numbers' update both run there).
    for (int i = 0; i < 3; i++) f[i] = v[i];
    for (int i = 0; i < 3; i++) st.wrote[i] = v[i];
    st.applied = true;
    return LIFE_OK;
}

// ft_cap: a DoT tick (or its absorb/resist text) is not created while `cap`
// or more numbers are alive. Direct hits, crits and misses always are (each
// unit still shows at most 4: the client's own limit).
inline bool capDrops(int cap, bool periodic, uint32_t live) {
    return cap > 0 && periodic && live >= (uint32_t)cap;
}

} // namespace ftext
