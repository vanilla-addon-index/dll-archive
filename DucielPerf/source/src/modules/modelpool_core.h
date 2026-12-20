// World model pool accounting (0.9.58; pure logic, tested by
// tests/test_modelpool.cpp). Used by models.cpp.
//
// Every addon shares one pool of model slots (MAX_MODELS). A per-addon cap
// on top of it (setting models_addon_cap, percent of the pool, default 50)
// is a safety net: one addon leaking or drawing a ring on every mob of a big
// pack can't take the slots the boss timers need. It is not a split: below
// the cap any addon takes any free slot. Spawns from code that isn't in an
// addon folder have no owner and only meet the pool limit.
//
// The owner is the addon folder of the Lua function that called the spawn
// (its chunk name "@Interface\AddOns\<Name>\..."), as scripttime (0.9.57)
// charges a function to its file's addon.
//
// Each refused spawn gets a reason, returned to the caller and counted.
#pragma once

#include <stdint.h>
#include <string.h>

namespace modelpool {

constexpr int ADDONS = 64, NAME = 48;

enum Reason { R_POOL_FULL, R_ADDON_CAP, R_NOT_IN_GAME, R_GROUND_FULL, R_BAD_SPEC, R_BAD_PATH, R_NO_TEXTURE, R_COUNT };
inline const char *reasonText(int r) {
    static const char *const k[R_COUNT] = {"pool full",          "addon cap", "not in game",
                                           "ground shapes full", "bad spec",  "bad path",
                                           "no texture"};
    return r >= 0 && r < R_COUNT ? k[r] : "?";
}

inline char lowerc(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c == '/' ? '\\' : c; }

// Chunk name "@Interface\AddOns\<Name>\..." -> Name in out (true); else false.
inline bool addonOfChunk(const char *chunk, char *out, int cap) {
    if (!chunk || *chunk != '@') return false;
    const char *p = "interface\\addons\\", *s = chunk + 1;
    int i = 0;
    while (p[i] && lowerc(s[i]) == p[i]) i++;
    if (p[i]) return false;
    s += i;
    int n = 0;
    while (s[n] && s[n] != '\\' && s[n] != '/') n++;
    if (!s[n] || n == 0 || n >= cap) return false; // a file directly in AddOns\, or a name too long
    memcpy(out, s, (size_t)n);
    out[n] = 0;
    return true;
}

struct Addon {
    char name[NAME];
    int models;      // alive now
    uint32_t spawned, refused;
};

struct Pool {
    int capacity = 0;
    int capPct = 50;     // per-addon cap, percent of capacity; 0 = none
    int alive = 0, peak = 0;
    uint32_t refusals[R_COUNT] = {};
    Addon a[ADDONS] = {};
    int n = 0;

    // Index for an addon name (added on first use); -1 for none or a full table
    // (those spawns then only meet the pool limit).
    int addonIndex(const char *name) {
        if (!name || !*name) return -1;
        for (int i = 0; i < n; i++)
            if (strcmp(a[i].name, name) == 0) return i;
        if (n >= ADDONS) return -1;
        size_t k = strlen(name);
        if (k >= (size_t)NAME) k = NAME - 1;
        memcpy(a[n].name, name, k);
        a[n].name[k] = 0;
        return n++;
    }
    // Most models one addon may hold (capacity when there is no cap).
    int addonCap() const {
        if (capPct <= 0 || capPct >= 100) return capacity;
        int c = capacity * capPct / 100;
        return c < 1 ? 1 : c;
    }
    // -1 when a new model for `addon` fits, else the reason.
    int admit(int addon) const {
        if (alive >= capacity) return R_POOL_FULL;
        if (addon >= 0 && a[addon].models >= addonCap()) return R_ADDON_CAP;
        return -1;
    }
    void refuse(int reason, int addon) {
        if (reason >= 0 && reason < R_COUNT) refusals[reason]++;
        if (addon >= 0 && addon < n) a[addon].refused++;
    }
    void added(int addon) {
        if (++alive > peak) peak = alive;
        if (addon >= 0 && addon < n) a[addon].models++, a[addon].spawned++;
    }
    void removed(int addon) {
        if (alive > 0) alive--;
        if (addon >= 0 && addon < n && a[addon].models > 0) a[addon].models--;
    }
};

// Wait (ms) before a culled model's next respawn: at once the first time,
// then 1, 2, 4, 8, 16 s (culls in a row, up to CULLS_MAX).
inline uint32_t respawnDelay(uint8_t culls) { return culls <= 1 ? 0u : 1000u << (culls - 2); }

} // namespace modelpool
