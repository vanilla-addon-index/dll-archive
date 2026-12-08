// Lua small-block allocator: chunk index (pure logic, no game access; tested by
// tests/test_allocidx.cpp).
//
// Lua's allocations go through SmallBlockPool::Realloc (0x6FAE90,
// __fastcall(pool, ptr; size) -> ptr, ret 4; its only caller is luaM_realloc).
// The pool has 6 size classes (element sizes from the table at 0x811D34);
// each class has chunks of 128 KB (0x20000) cut into elements kept on a
// freelist. To free or resize a block, the client finds the chunk that owns
// it by scanning every chunk of every class, one by one:
//   for class in 0..5: for chunk in class.chunks: if base <= p < base+size: found
// With a 150-300 MB Lua heap that is 1,000-2,500 chunks, so each free probes
// hundreds or thousands of them; the garbage collector's sweep frees every
// dead object that way. Here the chunks are kept in a sorted index and found
// by binary search; what happens next is the client's code, unchanged.
// Idea from wow_turbo (github.com/athei/wow-mods, MIT, 181580a / e63b012).
//
// Layout (from the client's code):
//   pool +0x10 -> pointer to the class table (6 class pointers), 0 until first use
//   class:  +0x04 chunk count, +0x08 chunk array (descriptor pointers), +0x10 element size
//   chunk:  +0x00 payload base, +0x04 freelist head, +0x08 payload size, +0x10 free count
#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace allocidx {

constexpr int CLASSES = 6;
constexpr int MAX_SPANS = 16384; // 2 GB of 128 KB chunks: more than a 32-bit process holds

struct Span {
    uint32_t base, end, desc, cls;
};

template <class Mem> struct Index {
    Span spans[MAX_SPANS];
    int n = 0;
    uint32_t table = 0;           // class table the index was built from
    uint32_t count[CLASSES] = {}; // chunk count per class at build time
    uint32_t array[CLASSES] = {}; // chunk array per class at build time
    uint32_t rebuilds = 0;
    bool overflow = false;

    static int cmp(const void *a, const void *b) {
        uint32_t x = ((const Span *)a)->base, y = ((const Span *)b)->base;
        return x < y ? -1 : x > y;
    }

    // True when the index still describes the pool's chunks.
    bool fresh(Mem &m, uint32_t tbl) {
        if (tbl != table) return false;
        for (int c = 0; c < CLASSES; c++) {
            uint32_t cl = m.rd32(tbl + 4 * c);
            if (m.rd32(cl + 4) != count[c] || m.rd32(cl + 8) != array[c]) return false;
        }
        return true;
    }

    void rebuild(Mem &m, uint32_t tbl) {
        n = 0;
        overflow = false;
        table = tbl;
        for (int c = 0; c < CLASSES; c++) {
            uint32_t cl = m.rd32(tbl + 4 * c);
            count[c] = m.rd32(cl + 4);
            array[c] = m.rd32(cl + 8);
            for (uint32_t i = 0; i < count[c]; i++) {
                if (n >= MAX_SPANS) {
                    overflow = true;
                    continue;
                }
                uint32_t d = m.rd32(array[c] + 4 * i);
                uint32_t base = m.rd32(d);
                spans[n++] = Span{base, base + m.rd32(d + 8), d, (uint32_t)c};
            }
        }
        qsort(spans, (size_t)n, sizeof(Span), &cmp);
        rebuilds++;
    }

    // The span owning p, or nullptr. Only meaningful when !overflow.
    const Span *find(uint32_t p) const {
        int lo = 0, hi = n - 1, best = -1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (spans[mid].base <= p) best = mid, lo = mid + 1;
            else hi = mid - 1;
        }
        if (best < 0 || p >= spans[best].end) return nullptr;
        return &spans[best];
    }
};

// The client's scan, for check mode: class and descriptor owning p, probes made.
template <class Mem> bool linearFind(Mem &m, uint32_t tbl, uint32_t p, uint32_t *cls, uint32_t *desc, uint32_t *probes) {
    *probes = 0;
    for (uint32_t c = 0; c < CLASSES; c++) {
        uint32_t cl = m.rd32(tbl + 4 * c), cnt = m.rd32(cl + 4), arr = m.rd32(cl + 8);
        for (uint32_t i = 0; i < cnt; i++) {
            ++*probes;
            uint32_t d = m.rd32(arr + 4 * i), base = m.rd32(d);
            if (base <= p && p < base + m.rd32(d + 8)) {
                *cls = c, *desc = d;
                return true;
            }
        }
    }
    return false;
}

// The client's free of a block owned by chunk desc (0x6FAFBE): freelist push.
template <class Mem> void freeInChunk(Mem &m, uint32_t desc, uint32_t p) {
    m.wr32(p, m.rd32(desc + 4));
    m.wr32(desc + 4, p);
    m.wr32(desc + 0x10, m.rd32(desc + 0x10) + 1);
}

} // namespace allocidx
