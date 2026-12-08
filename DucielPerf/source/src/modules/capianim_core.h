// capianim (docs/hook-map.md section 7): read-only counts of ClassicAPI's
// per-frame animation-group update. No game access here (tests/test_capianim.cpp).
//
// ClassicAPI.dll (build of 23 Nov 2026) detours CSimpleFrame::OnLayerUpdate
// (0x76B2C0) with ClassicAPI+0x108845. After the original it:
//   - if its group map is not empty ([+0x289AF4] = size): looks the frame up and
//     updates the frame's own groups (+0x109712);
//   - if [+0x289B2C] > 0 (map entries owned by a region, not a frame): walks the
//     frame's region list at frame+0x1B8 (link: +4 next, +8 object; a pointer
//     with bit 0 set ends it) and looks every region up the same way.
// A lookup is an FNV-1a hash of the pointer and a std::unordered_map find
// (map object +0x289AEC: +4 list head (sentinel), +8 size; node: +0 next,
// +8 key, +0xC std::vector<Group*> begin, +0x10 end). On a hit the vector is
// copied (a heap allocation) and each group updated; a group is playing when
// [g+0x98] != 0 and bit 2 of byte [g+0x9C] is clear (ClassicAPI+0x19A0B).
#pragma once
#include <stdint.h>
#include <string.h>

namespace capianim {

// The map's keys, rebuilt once a frame; open addressing, power-of-two size.
struct KeySet {
    static constexpr uint32_t SLOTS = 1u << 15;   // 32768
    static constexpr uint32_t MAX_KEYS = SLOTS / 2;
    uint32_t key[SLOTS];
    uint16_t groups[SLOTS];
    uint16_t playing[SLOTS];
    uint32_t n;
    bool overflow;

    void clear() {
        memset(key, 0, sizeof key);
        n = 0;
        overflow = false;
    }
    static uint32_t slotOf(uint32_t k) { return (k * 2654435761u) >> 17; } // 15 bits
    bool insert(uint32_t k, uint32_t g, uint32_t p) {
        if (!k) return false;
        if (n >= MAX_KEYS) { overflow = true; return false; }
        for (uint32_t i = slotOf(k);; i = (i + 1) & (SLOTS - 1)) {
            if (key[i] == k) return false;
            if (!key[i]) {
                key[i] = k;
                groups[i] = (uint16_t)(g > 0xFFFF ? 0xFFFF : g);
                playing[i] = (uint16_t)(p > 0xFFFF ? 0xFFFF : p);
                n++;
                return true;
            }
        }
    }
    // -1 when absent, else the slot.
    int find(uint32_t k) const {
        if (!k) return -1;
        for (uint32_t i = slotOf(k);; i = (i + 1) & (SLOTS - 1)) {
            if (key[i] == k) return (int)i;
            if (!key[i]) return -1;
        }
    }
};

// Memory reader: the game passes a direct read, the tests a fake address space.
// Returns false when the address cannot be read.
using Read32 = bool (*)(uint32_t va, uint32_t *out);

struct MapStats {
    uint32_t entries;   // nodes walked
    uint32_t groups;    // groups in all vectors
    uint32_t playing;   // of those, playing
    uint32_t bad;       // nodes or groups that could not be read (walk stopped)
};

// Walks the map's node list from the sentinel and fills `set`.
inline MapStats readMap(Read32 rd, uint32_t head, uint32_t size_hint, KeySet &set, uint32_t max_nodes = 100000) {
    MapStats s = {};
    set.clear();
    uint32_t node = 0;
    if (!head || !rd(head, &node)) { s.bad++; return s; }
    for (uint32_t i = 0; node && node != head && i < max_nodes && i <= size_hint + 16; i++) {
        uint32_t key = 0, b = 0, e = 0, next = 0;
        if (!rd(node + 8, &key) || !rd(node + 0xC, &b) || !rd(node + 0x10, &e) || !rd(node, &next) || e < b ||
            e - b > 4 * 4096) {
            s.bad++;
            break;
        }
        uint32_t g = (e - b) / 4, p = 0;
        for (uint32_t j = 0; j < g; j++) {
            uint32_t grp = 0, st = 0, fl = 0;
            if (!rd(b + 4 * j, &grp) || !grp || !rd(grp + 0x98, &st) || !rd(grp + 0x9C, &fl)) { s.bad++; continue; }
            if (st && !(fl & 4)) p++;
        }
        set.insert(key, g, p);
        s.entries++;
        s.groups += g;
        s.playing += p;
        node = next;
    }
    return s;
}

struct WalkStats {
    uint32_t regions;      // links walked (what ClassicAPI looks up)
    uint32_t hits;         // of the lookups (frame + regions), found in the map
    uint32_t hit_groups;   // groups in the found vectors (each copied and updated)
    uint32_t hit_playing;  // of those, playing
};

// One frame's OnLayerUpdate, as ClassicAPI+0x108845 does it after the original.
inline void walkFrame(Read32 rd, uint32_t frame, bool map_nonempty, bool region_walk, const KeySet &set,
                      WalkStats &w, uint32_t max_links = 4096) {
    if (!map_nonempty) return;
    auto look = [&](uint32_t obj) {
        int i = set.find(obj);
        if (i >= 0) {
            w.hits++;
            w.hit_groups += set.groups[i];
            w.hit_playing += set.playing[i];
        }
    };
    look(frame);
    if (!region_walk) return;
    uint32_t link = 0;
    if (!rd(frame + 0x1B8, &link)) return;
    for (uint32_t i = 0; link && !(link & 1) && i < max_links; i++) {
        uint32_t obj = 0, next = 0;
        if (!rd(link + 8, &obj) || !rd(link + 4, &next)) return;
        link = next;
        if (!obj) continue; // ClassicAPI skips these without a lookup
        w.regions++;
        look(obj);
    }
}

} // namespace capianim
