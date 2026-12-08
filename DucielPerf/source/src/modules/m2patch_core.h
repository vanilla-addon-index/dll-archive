// M2 material patch (0.9.59; pure logic, tested by tests/test_m2patch.cpp).
//
// A model drawn "on top" (through walls, terrain and units) is the same model
// with the "no depth test" bit set in every material's render flags. M2 v256
// header: materials (render flags) at 0x84 = count, offset; each material is
// uint16 flags, uint16 blend mode. Flags: 0x01 unlit, 0x02 unfogged, 0x04
// two-sided, 0x08 no depth test, 0x10 no depth write. Particle emitters have no
// such flag: a model's particles stay hidden behind walls.
//
// The game caches models by path, so a patched copy needs its own path.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace m2patch {

constexpr uint16_t UNLIT = 0x01, UNFOGGED = 0x02, TWO_SIDED = 0x04, NO_DEPTH_TEST = 0x08, NO_DEPTH_WRITE = 0x10;
constexpr uint32_t MAGIC_MD20 = 0x3032444D;
constexpr size_t HDR_MATERIALS = 0x84;

inline uint32_t u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

// Materials of an M2 file: count and offset, false when it isn't one we understand.
inline bool materials(const uint8_t *d, size_t n, uint32_t *count, uint32_t *ofs) {
    if (!d || n < HDR_MATERIALS + 8 || u32(d) != MAGIC_MD20) return false;
    *count = u32(d + HDR_MATERIALS);
    *ofs = u32(d + HDR_MATERIALS + 4);
    return *count > 0 && *count < 4096 && *ofs >= HDR_MATERIALS + 8 && (size_t)*ofs + 4u * *count <= n;
}

// ORs `flags` into every material's render flags. Returns the materials changed
// (0: not an M2 we understand, or nothing to change).
inline int orMaterialFlags(uint8_t *d, size_t n, uint16_t flags) {
    uint32_t count, ofs;
    if (!materials(d, n, &count, &ofs)) return 0;
    int changed = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t *p = d + ofs + 4 * i;
        uint16_t f;
        memcpy(&f, p, 2);
        if ((f | flags) == f) continue;
        f |= flags;
        memcpy(p, &f, 2);
        changed++;
    }
    return changed;
}

} // namespace m2patch
