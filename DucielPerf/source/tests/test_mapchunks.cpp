// Test for the map chunk pass savings (src/modules/mapchunks_core.h).
//
// WMO moves: fake depth buckets (lists) hold WMOs; a move unlinks a WMO and
// links it at the tail of its own bucket, as 0x6816F0 does. Random passes
// (many moves of few WMOs, starting from random lists) are applied directly
// and through WmoDefer (record, then flush); every list must end up the
// same, also with a tiny buffer that forces flushes in the middle.
//
// Throttle: the X/Y box test, every chunk due exactly once per K frames,
// neighbours on different frames, and the frame-time sum.
#include <stdio.h>
#include <stdlib.h>

#include <algorithm>
#include <vector>

#include "../src/modules/mapchunks_core.h"

using namespace mapchunks;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static uint32_t g_seed = 99;
static uint32_t rnd(uint32_t n) {
    g_seed = g_seed * 1103515245u + 12345u;
    return (g_seed >> 8) % n;
}

// Buckets as ordered lists of WMO ids; bucketOf[w] fixed for the pass.
struct World {
    std::vector<std::vector<uint32_t>> lists;
    std::vector<int> bucketOf;
    void move(uint32_t w) {
        int b = bucketOf[w];
        if (b < 0) return; // beyond the last bucket: the client returns before unlinking (0x681762)
        for (auto &l : lists) {
            auto it = std::find(l.begin(), l.end(), w);
            if (it != l.end()) l.erase(it);
        }
        lists[b].push_back(w);
    }
};

static World *g_target;
static void moveTarget(uint32_t w) { g_target->move(w / 4); } // ids are stored x4 (pointer-like)

static bool runCase(uint32_t cap, int nwmo, int nmoves, uint64_t *recorded, uint64_t *replayed) {
    World a;
    a.lists.resize(32);
    a.bucketOf.resize(nwmo);
    for (int w = 0; w < nwmo; w++) {
        a.bucketOf[w] = rnd(10) == 0 ? -1 : (int)rnd(32);
        if (rnd(2)) a.lists[rnd(32)].push_back(w); // linked somewhere from earlier frames
    }
    World b = a;
    std::vector<uint32_t> mem(6 * cap);
    WmoDefer d;
    d.init(mem.data(), mem.data() + cap, mem.data() + 2 * cap, mem.data() + 4 * cap, cap);
    g_target = &b;
    for (int i = 0; i < nmoves; i++) {
        uint32_t w = rnd(nwmo);
        a.move(w);
        d.record(w * 4, &moveTarget);
    }
    d.flush(&moveTarget);
    *recorded += d.recorded;
    *replayed += d.replayed;
    return a.lists == b.lists;
}

int main() {
    printf("test_mapchunks\n");

    // --- WMO moves
    int bad = 0, cases = 0;
    uint64_t rec = 0, rep = 0;
    for (int i = 0; i < 400; i++, cases++)
        if (!runCase(4096, 1 + rnd(300), rnd(20000), &rec, &rep)) bad++;
    char line[160];
    snprintf(line, sizeof line, "%d random passes: same bucket lists (%llu moves -> %llu replayed)", cases,
             (unsigned long long)rec, (unsigned long long)rep);
    check(line, bad == 0);
    bad = 0;
    for (int i = 0; i < 400; i++)
        if (!runCase(1u << (2 + rnd(4)), 1 + rnd(60), rnd(3000), &rec, &rep)) bad++;
    check("tiny buffers (flushes in the middle): same bucket lists", bad == 0);
    {
        // A city-like frame: 58,703 moves of 300 WMOs.
        uint64_t r1 = 0, r2 = 0;
        bool same = runCase(65536, 300, 58703, &r1, &r2);
        snprintf(line, sizeof line, "city frame: 58703 moves of 300 WMOs -> %llu replayed", (unsigned long long)r2);
        check(line, same && r2 <= 300);
    }
    {
        // Many generations: the seen set must reset correctly.
        bool ok = true;
        std::vector<uint32_t> mem(6 * 64);
        WmoDefer d;
        d.init(mem.data(), mem.data() + 64, mem.data() + 128, mem.data() + 256, 64);
        int count = 0;
        auto cnt = [&](uint32_t) { count++; };
        for (int pass = 0; pass < 5000; pass++) {
            count = 0;
            for (int i = 0; i < 40; i++) d.record(4 * (1 + i % 7), cnt);
            d.flush(cnt);
            if (count != 7) ok = false;
        }
        check("5000 passes: each WMO replayed once per pass", ok);
    }

    // --- Throttle
    Box f = {{100, 100, -50}, {200, 200, 50}};
    Box inside = {{150, 150, 0}, {183, 183, 10}};
    Box touching = {{199, 120, 0}, {232, 153, 10}};
    Box nearEdge = {{201, 120, 0}, {234, 153, 10}}; // within the 2-yard margin
    Box away = {{210, 120, 0}, {243, 153, 10}};
    Box behind = {{20, 20, 0}, {53, 53, 10}};
    Box zOnly = {{150, 150, 500}, {183, 183, 600}}; // above the box: still kept (X/Y only)
    check("box test: inside / touching / within margin are kept",
          !outsideXY(inside, f) && !outsideXY(touching, f) && !outsideXY(nearEdge, f) && !outsideXY(zOnly, f));
    check("box test: beyond the side and behind are far", outsideXY(away, f) && outsideXY(behind, f));

    Throttle t;
    bool once = true, neighbours = true;
    for (uint32_t cx = 0; cx < 64; cx++)
        for (uint32_t cy = 0; cy < 64; cy++) {
            int n = 0;
            for (uint32_t k = 0; k < K; k++) {
                t.frame = k;
                if (t.due(cx, cy)) n++;
            }
            if (n != 1) once = false;
            t.frame = 0;
            for (uint32_t k = 0; k < K; k++) {
                t.frame = k;
                if (t.due(cx, cy) && (t.due(cx + 1, cy) || t.due(cx, cy + 1))) neighbours = false;
            }
        }
    check("every chunk due exactly once per K frames", once);
    check("neighbouring chunks due on different frames", neighbours);

    Throttle u;
    float dts[] = {0.016f, 0.020f, 0.033f, 0.010f, 0.050f, 0.017f};
    bool sums = true;
    for (int i = 0; i < 6; i++) {
        u.beginPass(dts[i]);
        float want = 0;
        for (int j = i; j >= 0 && j > i - (int)K; j--) want += dts[j];
        if (u.dtSum < want - 1e-6f || u.dtSum > want + 1e-6f) sums = false;
    }
    check("time added on a far chunk's turn = the last K frame times", sums);

    printf(g_failures ? "test_mapchunks: %d FAILED\n" : "test_mapchunks: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
