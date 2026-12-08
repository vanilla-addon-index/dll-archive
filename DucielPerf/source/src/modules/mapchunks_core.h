// Map chunk pass (wmPass3) savings: the rules, shared by the DLL
// (perf_mapchunks.cpp) and the test (tests/test_mapchunks.cpp).
// Why and how: docs/far-clip.md.
//
// 1. WMO depth sorting (setting wmosort). In wmPass3 every map chunk inside
//    the frustum's bounding box calls 0x6816F0 for each WMO it references:
//    unlink the WMO from its depth bucket, link it at the bucket's tail. The
//    bucket depends only on the WMO's own position and the camera, so the
//    same big city WMO is moved into the same bucket hundreds of times a
//    frame (58,703 calls at far clip 2200 in Stormwind). The final lists are
//    the WMOs in the order of their LAST move. WmoDefer records the moves
//    and replays each WMO's last move once, in that order: the same lists.
//    A flush in the middle (buffer full) keeps that true: each WMO's final
//    move is then in the last segment where it appears.
//
// 2. Far chunk throttle (setting chunkthrottle). A chunk whose box lies
//    outside the frustum's bounding box (in X/Y, with a margin) is not
//    depth-sorted, nor are its liquid layers (they lie inside the chunk's
//    cell): its update only refreshes its distance / LOD and ages its
//    "unseen" timers (resources released after 1 s / 5 s). Such a chunk is
//    updated on one frame out of K (round robin by chunk index), with the
//    frame time of those K frames added up so its timers age as before.
//    Every chunk that touches the box is updated every frame.
#pragma once

#include <stdint.h>
#include <string.h>

namespace mapchunks {

// ---------------------------------------------------------------------------
// 1. WMO moves
// ---------------------------------------------------------------------------

struct WmoDefer {
    uint32_t *seq = nullptr; // recorded WMO pointers, in call order
    uint32_t *out = nullptr; // flush scratch
    uint32_t *keys = nullptr, *gens = nullptr; // "seen" set (generation-stamped)
    uint32_t cap = 0, n = 0, mask = 0, gen = 0;
    // statistics
    uint64_t recorded = 0, replayed = 0, flushes = 0;

    // Buffers from the caller: seq/out cap entries, keys/gens 2*cap (power of two).
    void init(uint32_t *s, uint32_t *o, uint32_t *k, uint32_t *g, uint32_t c) {
        seq = s;
        out = o;
        keys = k;
        gens = g;
        cap = c;
        mask = 2 * c - 1;
        memset(gens, 0, 2 * c * sizeof(uint32_t));
    }

    // Returns false when it cannot record (no buffers): the caller moves at once.
    template <class Move> bool record(uint32_t wmo, Move move) {
        if (!cap) return false;
        if (n == cap) flush(move);
        seq[n++] = wmo;
        recorded++;
        return true;
    }

    bool seen(uint32_t wmo) {
        uint32_t h = (wmo >> 2) * 2654435761u;
        for (uint32_t i = h & mask;; i = (i + 1) & mask) {
            if (gens[i] != gen) {
                gens[i] = gen;
                keys[i] = wmo;
                return false;
            }
            if (keys[i] == wmo) return true;
        }
    }

    // Replay each recorded WMO's last move, in the order of those last moves.
    template <class Move> void flush(Move move) {
        if (!n) return;
        flushes++;
        if (++gen == 0) { // generation wrapped: clear the set
            memset(gens, 0, (mask + 1) * sizeof(uint32_t));
            gen = 1;
        }
        uint32_t k = 0;
        for (uint32_t i = n; i-- > 0;)
            if (!seen(seq[i])) out[k++] = seq[i];
        n = 0;
        for (uint32_t j = k; j-- > 0;) move(out[j]);
        replayed += k;
    }
};

// ---------------------------------------------------------------------------
// 2. Far chunk throttle
// ---------------------------------------------------------------------------

constexpr uint32_t K = 4;          // a far chunk is updated one frame out of K
constexpr float MARGIN = 2.0f;     // yards around the frustum box

struct Box {
    float min[3], max[3];
};

// The chunk's X/Y footprint misses the frustum's bounding box (with MARGIN).
inline bool outsideXY(const Box &chunk, const Box &frustum) {
    return chunk.min[0] > frustum.max[0] + MARGIN || chunk.min[1] > frustum.max[1] + MARGIN ||
           chunk.max[0] < frustum.min[0] - MARGIN || chunk.max[1] < frustum.min[1] - MARGIN;
}

struct Throttle {
    uint32_t frame = 0;  // wmPass3 calls
    float dt[K] = {};    // frame time of the last K passes
    float dtSum = 0;     // their sum: the time a far chunk's timers must age when it is updated
    // statistics
    uint64_t updated = 0, skipped = 0, caughtUp = 0;

    void beginPass(float frameTime) {
        frame++;
        dt[frame % K] = frameTime;
        dtSum = 0;
        for (uint32_t i = 0; i < K; i++) dtSum += dt[i];
    }

    // Is (cx, cy)'s turn this frame? Neighbouring chunks get different turns.
    bool due(uint32_t cx, uint32_t cy) const { return ((cx + 2 * cy) % K) == frame % K; }
};

} // namespace mapchunks
