// Ground effect query cache (docs/m2-draw.md "Ground effects"): the
// client's world query 0x6723B0, as called by the type 1 M2 callback's work
// 0x6D7480 (spell ground effects drawn on the terrain / map objects under a
// model), returns the same triangles frame after frame while the effect's box
// and the world under it do not change. Pure code here (tests/test_fxcache.cpp);
// the hook is fxcache.cpp.
//
// The query's result, as 0x6D7480 reads it: a batch table (0x20 bytes per
// batch at 0xC62550, count at 0xC5A474), each batch with +0x04 a vertex
// array (float[3] per vertex), +0x0C a u16 index list, +0x14 its length; +0x00
// must be non-zero. The arrays live in the WMO group / terrain chunk data and
// in the collision system's pools, which other queries reuse: a cache entry
// keeps its own copy of every index and of the vertices they use, and on a hit
// the batch table is written again with pointers to those copies.
#pragma once

#include <stdint.h>
#include <string.h>

namespace fxcache {

constexpr uint32_t BATCH_SIZE = 0x20;
constexpr uint32_t MAX_BATCHES = 98;  // the table holds (0xC63190 - 0xC62550) / 0x20
constexpr uint32_t MAX_BYTES = 512 * 1024; // indices + vertices of one entry

struct Key {
    uint8_t box[24]; // min xyz, max xyz (the query reads nothing else of it)
    uint32_t flags;
    bool operator==(const Key &o) const { return !memcmp(box, o.box, 24) && flags == o.flags; }
};

struct Entry {
    Key key;
    uint32_t world;    // map object list signature when stored
    int64_t stamp;     // time stored (caller's clock)
    uint32_t ret;      // the query's return value (al)
    uint32_t nbatch;
    uint8_t batches[MAX_BATCHES][BATCH_SIZE]; // as the client wrote them, pointers replaced
    uint8_t *data;     // indices then vertices, per batch
    uint32_t used, cap;
    bool valid;
};

inline uint16_t rd16(const uint8_t *p) {
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}
inline uint32_t rd32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
inline void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

// Bytes a copy of the table needs (0 when it cannot be cached).
inline uint32_t bytesNeeded(const uint8_t *table, uint32_t n) {
    if (n > MAX_BATCHES) return 0;
    uint32_t total = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *b = table + i * BATCH_SIZE;
        const uint8_t *verts = (const uint8_t *)(uintptr_t)rd32(b + 4);
        const uint16_t *idx = (const uint16_t *)(uintptr_t)rd32(b + 0xC);
        const uint32_t cnt = rd16(b + 0x14);
        if (!verts || !idx || !cnt) continue;
        uint32_t maxi = 0;
        for (uint32_t k = 0; k < cnt; k++) {
            uint16_t v;
            memcpy(&v, idx + k, 2);
            if (v > maxi) maxi = v;
        }
        total += ((cnt * 2 + 3) & ~3u) + (maxi + 1) * 12;
        if (total > MAX_BYTES) return 0;
    }
    return total;
}

// Copies the client's table into e (e.data must hold bytesNeeded bytes).
inline void store(Entry &e, const uint8_t *table, uint32_t n) {
    e.nbatch = n;
    e.used = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *b = table + i * BATCH_SIZE;
        uint8_t *c = e.batches[i];
        memcpy(c, b, BATCH_SIZE);
        const uint8_t *verts = (const uint8_t *)(uintptr_t)rd32(b + 4);
        const uint8_t *idx = (const uint8_t *)(uintptr_t)rd32(b + 0xC);
        const uint32_t cnt = rd16(b + 0x14);
        if (!verts || !idx || !cnt) continue;
        uint8_t *ci = e.data + e.used;
        memcpy(ci, idx, cnt * 2);
        e.used += (cnt * 2 + 3) & ~3u;
        uint32_t maxi = 0;
        for (uint32_t k = 0; k < cnt; k++) {
            uint16_t v = rd16(ci + 2 * k);
            if (v > maxi) maxi = v;
        }
        uint8_t *cv = e.data + e.used;
        memcpy(cv, verts, (maxi + 1) * 12);
        e.used += (maxi + 1) * 12;
        wr32(c + 4, (uint32_t)(uintptr_t)cv);
        wr32(c + 0xC, (uint32_t)(uintptr_t)ci);
    }
}

// The table as the client's 0x6D7480 would get it from the query.
inline void load(const Entry &e, uint8_t *table, uint32_t *count) {
    memcpy(table, e.batches, e.nbatch * BATCH_SIZE);
    *count = e.nbatch;
}

// Does a fresh query's table give what the entry gives? Same batches in the
// same order, same fields other than the two pointers, and the same
// triangles (the vertices each index points to, bit for bit).
inline bool same(const Entry &e, const uint8_t *table, uint32_t n) {
    if (n != e.nbatch) return false;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *b = table + i * BATCH_SIZE, *c = e.batches[i];
        for (uint32_t off = 0; off < BATCH_SIZE; off += 4)
            if (off != 4 && off != 0xC && rd32(b + off) != rd32(c + off)) return false;
        const uint8_t *bv = (const uint8_t *)(uintptr_t)rd32(b + 4), *cv = (const uint8_t *)(uintptr_t)rd32(c + 4);
        const uint8_t *bi = (const uint8_t *)(uintptr_t)rd32(b + 0xC), *ci = (const uint8_t *)(uintptr_t)rd32(c + 0xC);
        const uint32_t cnt = rd16(b + 0x14);
        if (!bv != !cv || !bi != !ci) return false;
        if (!bv || !bi || !cnt) continue;
        for (uint32_t k = 0; k < cnt; k++) {
            const uint16_t x = rd16(bi + 2 * k), y = rd16(ci + 2 * k);
            if (memcmp(bv + 12 * x, cv + 12 * y, 12)) return false;
        }
    }
    return true;
}

// Signature of the map object list (0xCA7DA4 walk, as 0x6AD330 walks it):
// every object's address, flags byte +0xD, root +0x118 and placement matrix
// +0xD4 (0x40 bytes). Anything that moves, loads or unloads changes it.
inline uint32_t worldSignature(uint32_t head, uint32_t linkBase, bool (*readable)(uint32_t)) {
    uint32_t h = 2166136261u, steps = 0;
    auto mix = [&](const void *p, uint32_t n) {
        for (uint32_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 16777619u;
    };
    uint32_t obj = head;
    while (obj && !(obj & 1) && steps++ < 4096) {
        if (readable && !readable(obj)) return 0;
        const uint8_t *o = (const uint8_t *)(uintptr_t)obj;
        mix(&obj, 4);
        mix(o + 0xD, 1);
        mix(o + 0x118, 4);
        mix(o + 0xD4, 0x40);
        obj = rd32((const uint8_t *)(uintptr_t)(linkBase + obj + 4));
    }
    return h;
}

struct Stats {
    uint32_t calls, hits, misses, stores, tooBig, checks, stale, expired, worldChanges;
};

} // namespace fxcache
