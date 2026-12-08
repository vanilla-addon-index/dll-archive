// Test for the Lua allocator chunk index (src/modules/allocidx_core.h): every
// lookup against the client's linear scan, on fake pools with random chunk
// layouts, chunks added and chunk arrays moved; the freelist push.
#include <stdio.h>
#include <string.h>

#include <vector>

#include "../src/modules/allocidx_core.h"

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// Fake client memory: a sparse 32-bit space (map of 4 KB pages).
struct Mem {
    std::vector<std::vector<uint8_t>> pages = std::vector<std::vector<uint8_t>>(1 << 20);
    uint8_t *at(uint32_t a) {
        auto &p = pages[a >> 12];
        if (p.empty()) p.assign(4096, 0);
        return &p[a & 0xFFF];
    }
    uint32_t rd32(uint32_t a) {
        uint32_t v;
        memcpy(&v, at(a), 4);
        return v;
    }
    void wr32(uint32_t a, uint32_t v) { memcpy(at(a), &v, 4); }
};

static uint32_t g_seed = 99;
static uint32_t rnd(uint32_t n) {
    g_seed = g_seed * 1103515245u + 12345u;
    return (g_seed >> 8) % n;
}

static allocidx::Index<Mem> g_idx;

int main() {
    printf("test_allocidx\n");
    Mem m;
    // Class table at 0x100000, classes at 0x101000 + 0x40*c, chunk arrays at 0x200000 + 0x10000*c,
    // descriptors at 0x300000.., chunk payloads 128 KB each at random free places in 0x10000000-0x7FF00000.
    const uint32_t TBL = 0x100000;
    uint32_t nextDesc = 0x300000;
    std::vector<uint32_t> bases;
    auto addChunk = [&](int c) {
        uint32_t cl = m.rd32(TBL + 4 * c), cnt = m.rd32(cl + 4), arr = m.rd32(cl + 8);
        uint32_t base;
        for (;;) { // a free 128 KB slot
            base = 0x10000000 + rnd(0x3000) * 0x20000;
            bool used = false;
            for (uint32_t b : bases) used |= b == base;
            if (!used) break;
        }
        bases.push_back(base);
        uint32_t d = nextDesc;
        nextDesc += 0x20;
        m.wr32(d, base);
        m.wr32(d + 8, 0x20000);
        m.wr32(arr + 4 * cnt, d);
        m.wr32(cl + 4, cnt + 1);
    };
    for (int c = 0; c < allocidx::CLASSES; c++) {
        uint32_t cl = 0x101000 + 0x40 * c;
        m.wr32(TBL + 4 * c, cl);
        m.wr32(cl + 8, 0x200000 + 0x10000 * c);
        m.wr32(cl + 0x10, 16u << c);
    }
    for (int i = 0; i < 1500; i++) addChunk((int)rnd(allocidx::CLASSES));

    // Lookups against the linear scan: inside chunks, at their edges, outside.
    auto compareAll = [&](int n) {
        if (!g_idx.fresh(m, TBL)) g_idx.rebuild(m, TBL);
        long bad = 0, probes = 0;
        for (int i = 0; i < n; i++) {
            uint32_t p;
            switch (rnd(4)) {
            case 0: p = bases[rnd((uint32_t)bases.size())] + rnd(0x20000); break; // inside
            case 1: p = bases[rnd((uint32_t)bases.size())]; break;                 // first byte
            case 2: p = bases[rnd((uint32_t)bases.size())] + 0x20000; break;       // one past the end
            default: p = 0x08000000 + rnd(0x7FFFFFFF); break;                      // anywhere
            }
            uint32_t cls = 0, desc = 0, pr = 0;
            bool found = allocidx::linearFind(m, TBL, p, &cls, &desc, &pr);
            probes += pr;
            const allocidx::Span *s = g_idx.find(p);
            if (found != (s != nullptr) || (found && (s->desc != desc || s->cls != cls))) bad++;
        }
        printf("    %d lookups over %d chunks: %ld differences (the client's scan probed %ld chunks per lookup)\n", n,
               g_idx.n, bad, probes / n);
        return bad == 0;
    };
    check("1500 chunks: index = client's scan", compareAll(200000));
    check("not rebuilt while nothing changed", g_idx.fresh(m, TBL) && g_idx.rebuilds == 1);

    for (int i = 0; i < 300; i++) addChunk((int)rnd(allocidx::CLASSES));
    check("chunks added: seen as stale", !g_idx.fresh(m, TBL));
    check("1800 chunks after growth: index = client's scan", compareAll(100000));

    // A class's chunk array moved (the client reallocates it as it grows).
    uint32_t cl3 = m.rd32(TBL + 12), old = m.rd32(cl3 + 8), cnt3 = m.rd32(cl3 + 4);
    for (uint32_t i = 0; i < cnt3; i++) m.wr32(0x280000 + 4 * i, m.rd32(old + 4 * i));
    m.wr32(cl3 + 8, 0x280000);
    check("chunk array moved: seen as stale", !g_idx.fresh(m, TBL));
    check("after the move: index = client's scan", compareAll(50000));

    // Freelist push as the client's (0x6FAFBE).
    uint32_t d = nextDesc - 0x20, p = m.rd32(d) + 0x40;
    m.wr32(d + 4, 0xAAAA0000);
    m.wr32(d + 0x10, 7);
    allocidx::freeInChunk(m, d, p);
    check("free: block links the old head, becomes the head, count + 1",
          m.rd32(p) == 0xAAAA0000 && m.rd32(d + 4) == p && m.rd32(d + 0x10) == 8);

    printf(g_failures ? "test_allocidx: %d FAILED\n" : "test_allocidx: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
