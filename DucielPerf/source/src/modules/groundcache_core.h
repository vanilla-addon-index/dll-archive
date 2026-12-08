// Ground ray cache for draped shapes (no game dependencies: tests/test_ringmodel.cpp).
//
// A ground shape attached to a moving unit is fitted again and again over almost the
// same ground. The rays are cast on a world-aligned grid (ringmodel::sampleGround), so
// the same cell is probed at the very same x, y each time; this remembers what each
// downward ray found and answers a later ray from it when the answer is certain:
//
//   a ray from top T1 that hit h1 says there is no ground in (h1, T1] and ground at h1:
//   a ray from T2 down to B2 with h1 <= T2 <= T1 hits h1 if h1 >= B2, else nothing.
//   a ray from T1 down to B1 that hit nothing says [B1, T1] is empty: a ray within it
//   hits nothing.
//
// Anything else is cast for real. Entries expire after AGE_MS (doors, moving objects),
// and the whole cache is dropped when it grows past MAX_CELLS or the map changes.
#pragma once
#include <cstdint>
#include <cstring>
#include <unordered_map>

namespace groundcache {

constexpr uint32_t AGE_MS = 15000;
constexpr size_t MAX_CELLS = 32768; // ~3 MB at most
constexpr int SLOTS = 3;           // rays kept per cell (floors, probes from higher up)

struct Sample {
    float top, bottom, hit;
    uint32_t at; // tick when cast; 0 = empty slot
    bool found;
};

struct Cell {
    Sample s[SLOTS];
};

struct Stats {
    uint64_t cast = 0, cached = 0, clears = 0, refused = 0;
};

inline uint32_t bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

struct Cache {
    std::unordered_map<uint64_t, Cell> cells;
    uint32_t map = 0xFFFFFFFFu;
    Stats stats;

    void clear() {
        if (!cells.empty()) stats.clears++;
        cells.clear();
    }
    // A new map: nothing cached applies.
    void setMap(uint32_t m) {
        if (m != map) clear(), map = m;
    }

    // ray(x, y, top, bottom, &z) -> hit, answered from the cache when certain.
    // 0.9.64: may_cast false (the frame's ray budget is spent): a ray the cache cannot
    // answer is not cast, *refused is set, and false is returned (nothing stored).
    template <typename Ray>
    bool ray(float x, float y, float top, float bottom, float *z, uint32_t now, Ray cast, bool may_cast = true,
             bool *refused = nullptr) {
        uint64_t key = (uint64_t)bits(x) << 32 | bits(y);
        auto it = cells.find(key);
        if (it != cells.end()) {
            for (const Sample &s : it->second.s) {
                if (!s.at || now - s.at > AGE_MS) continue;
                if (s.found && s.hit <= top && top <= s.top) {
                    stats.cached++;
                    if (s.hit < bottom) return false;
                    *z = s.hit;
                    return true;
                }
                if (!s.found && s.bottom <= bottom && top <= s.top) {
                    stats.cached++;
                    return false;
                }
            }
        }
        if (!may_cast) {
            stats.refused++;
            if (refused) *refused = true;
            return false;
        }
        float hz = 0;
        bool found = cast(x, y, top, bottom, &hz);
        stats.cast++;
        if (it == cells.end()) {
            if (cells.size() >= MAX_CELLS) clear();
            it = cells.emplace(key, Cell{}).first;
        }
        // Into an empty or expired slot, else over the oldest.
        Sample *slot = &it->second.s[0];
        for (Sample &s : it->second.s) {
            if (!s.at || now - s.at > AGE_MS) {
                slot = &s;
                break;
            }
            if ((int32_t)(s.at - slot->at) < 0) slot = &s;
        }
        *slot = Sample{top, bottom, hz, now ? now : 1, found};
        if (found) *z = hz;
        return found;
    }
};

} // namespace groundcache
