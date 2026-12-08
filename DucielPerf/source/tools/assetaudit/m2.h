// M2 (MD20, version 256 = WoW 1.12) header layout and per-frame cost stats.
// Offsets checked against stock and OctoWoW files with `assetaudit verify` (see
// docs/asset-audit.md, "Format check"): every array's element size below matches
// the spacing the exporter left between consecutive arrays in the file.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

namespace m2 {

struct Field { const char *name; uint32_t hdr; uint32_t elem; };

// Header offset of each (count, offset) pair and the element size of what it points at.
// elem = 0: element size not used by the audit (only printed by `verify`).
static const Field kFields[] = {
    {"name", 0x08, 1},
    {"global_loops", 0x14, 4},
    {"sequences", 0x1C, 68},
    {"sequence_lookup", 0x24, 2},
    {"playable_lookup", 0x2C, 4},
    {"bones", 0x34, 108},
    {"key_bone_lookup", 0x3C, 2},
    {"vertices", 0x44, 48},
    {"views", 0x4C, 44},
    {"colors", 0x54, 56},
    {"textures", 0x5C, 16},
    {"transparency", 0x64, 28},
    {"flipbooks", 0x6C, 0},
    {"tex_transforms", 0x74, 84},
    {"replaceable_lookup", 0x7C, 2},
    {"materials", 0x84, 4},
    {"bone_lookup", 0x8C, 2},
    {"texture_lookup", 0x94, 2},
    {"texunit_lookup", 0x9C, 2},
    {"transparency_lookup", 0xA4, 2},
    {"uvanim_lookup", 0xAC, 2},
    {"collision_indices", 0xEC, 2},
    {"collision_positions", 0xF4, 12},
    {"collision_normals", 0xFC, 12},
    {"attachments", 0x104, 48},
    {"attachment_lookup", 0x10C, 2},
    {"events", 0x114, 0},
    {"lights", 0x11C, 0},
    {"cameras", 0x124, 0},
    {"camera_lookup", 0x12C, 2},
    {"ribbons", 0x134, 0},
    {"particles", 0x13C, 0},
};
static const uint32_t kHeaderSize = 0x144;

// Embedded view (skin profile) in v256: indices, triangles, vertex bone props,
// submeshes, texture units (batches), then max bones (u32) = 44 bytes.
static const uint32_t kSubmeshSize = 32;   // pre-BC M2SkinSection (no sortCenter/radius)
static const uint32_t kTexUnitSize = 24;

struct Stats {
    bool ok = false;
    std::string err;
    uint32_t version = 0;
    uint32_t bones = 0, animBones = 0, billboards = 0;
    uint32_t vertices = 0, views = 0, submeshes = 0, batches = 0, triangles = 0;
    uint32_t textures = 0, particles = 0, ribbons = 0, sequences = 0, lights = 0;
    uint32_t transparencyTracks = 0, uvAnims = 0;
    std::vector<std::string> texFiles;        // type-0 (hard-coded) texture names
    uint32_t replaceableTex = 0;              // type != 0, set at runtime from DBCs
    // Element-level checks that confirm the 108/32/24-byte layouts (0 on a good file).
    uint32_t badParents = 0, badSubmeshes = 0, badBatches = 0;
};

inline uint32_t u32(const std::vector<uint8_t> &d, size_t o) { uint32_t v = 0; if (o + 4 <= d.size()) memcpy(&v, &d[o], 4); return v; }
inline uint16_t u16(const std::vector<uint8_t> &d, size_t o) { uint16_t v = 0; if (o + 2 <= d.size()) memcpy(&v, &d[o], 2); return v; }

inline bool arrayOk(const std::vector<uint8_t> &d, uint32_t n, uint32_t ofs, uint32_t elem) {
    return n == 0 || ((uint64_t)ofs + (uint64_t)n * elem <= d.size());
}

// Pre-WotLK animation track (28 bytes): interp u16, global seq i16,
// ranges (n, ofs), timestamps (n, ofs), values (n, ofs).
inline bool trackAnimated(const std::vector<uint8_t> &d, size_t t) {
    return u32(d, t + 12) > 1 || u32(d, t + 20) > 1;  // more than one key
}

inline Stats parse(const std::vector<uint8_t> &d) {
    Stats s;
    if (d.size() < kHeaderSize || memcmp(d.data(), "MD20", 4)) { s.err = "not MD20"; return s; }
    s.version = u32(d, 4);
    if (s.version != 256 && s.version != 257) {   // 257: same layout (stock patch.MPQ has some)
        s.err = "version " + std::to_string(s.version); return s; }
    for (const Field &f : kFields)
        if (f.elem && !arrayOk(d, u32(d, f.hdr), u32(d, f.hdr + 4), f.elem)) { s.err = std::string("bad array ") + f.name; return s; }

    s.sequences = u32(d, 0x1C);
    s.bones = u32(d, 0x34);
    uint32_t bo = u32(d, 0x38);
    for (uint32_t i = 0; i < s.bones; i++) {
        size_t b = bo + (size_t)i * 108;
        uint32_t flags = u32(d, b + 4);
        bool bb = flags & 0x78;  // spherical / cylindrical billboards: recomputed every frame
        bool anim = bb || trackAnimated(d, b + 12) || trackAnimated(d, b + 40) || trackAnimated(d, b + 68);
        s.billboards += bb;
        s.animBones += anim;
        int16_t parent = (int16_t)u16(d, b + 8);
        if (parent < -1 || parent >= (int)s.bones || parent == (int)i) s.badParents++;
        for (int t = 0; t < 3; t++)   // every track's key arrays must lie inside the file
            for (int a = 0; a < 3; a++)
                if (!arrayOk(d, u32(d, b + 12 + t * 28 + 4 + a * 8), u32(d, b + 12 + t * 28 + 8 + a * 8), 1)) { s.badParents++; t = 3; break; }
    }
    s.vertices = u32(d, 0x44);
    s.views = u32(d, 0x4C);
    if (s.views) {
        size_t v = u32(d, 0x50);   // view 0 = highest detail
        if (v + 44 > d.size()) { s.err = "bad view"; return s; }
        s.triangles = u32(d, v + 8) / 3;
        s.submeshes = u32(d, v + 24);
        s.batches = u32(d, v + 32);
        if (!arrayOk(d, s.submeshes, u32(d, v + 28), kSubmeshSize) || !arrayOk(d, s.batches, u32(d, v + 36), kTexUnitSize)) {
            s.err = "bad view arrays"; return s;
        }
        uint32_t nIdx = u32(d, v), nTri = u32(d, v + 8);
        for (uint32_t i = 0; i < s.submeshes; i++) {
            size_t m = u32(d, v + 28) + (size_t)i * kSubmeshSize;
            uint32_t vs = u16(d, m + 4), vc = u16(d, m + 6), is = u16(d, m + 8) | (uint32_t)u16(d, m + 2) << 16, ic = u16(d, m + 10);
            if (vs + vc > nIdx || (is + ic > nTri && (is & 0xFFFF) + ic > nTri)) s.badSubmeshes++;
        }
        uint32_t nTexLookup = u32(d, 0x94);
        for (uint32_t i = 0; i < s.batches; i++) {
            size_t t = u32(d, v + 36) + (size_t)i * kTexUnitSize;
            if (u16(d, t + 4) >= s.submeshes || u16(d, t + 16) >= nTexLookup) s.badBatches++;
        }
    }
    s.textures = u32(d, 0x5C);
    uint32_t to = u32(d, 0x60);
    for (uint32_t i = 0; i < s.textures; i++) {
        size_t t = to + (size_t)i * 16;
        uint32_t type = u32(d, t), len = u32(d, t + 8), ofs = u32(d, t + 12);
        if (type != 0) { s.replaceableTex++; continue; }
        if (!len || (uint64_t)ofs + len > d.size()) continue;
        std::string n((const char *)&d[ofs], len);
        while (!n.empty() && n.back() == '\0') n.pop_back();
        if (!n.empty()) s.texFiles.push_back(n);
    }
    s.transparencyTracks = u32(d, 0x64);
    s.uvAnims = u32(d, 0x74);
    s.lights = u32(d, 0x11C);
    s.ribbons = u32(d, 0x134);
    s.particles = u32(d, 0x13C);
    s.ok = true;
    if (s.badParents || s.badSubmeshes || s.badBatches)
        s.err = "checks: bones " + std::to_string(s.badParents) + " submeshes " + std::to_string(s.badSubmeshes) +
                " batches " + std::to_string(s.badBatches);
    return s;
}

} // namespace m2
