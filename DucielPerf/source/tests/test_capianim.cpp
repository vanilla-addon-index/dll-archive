// Test for capianim_core.h (P26): ClassicAPI's group map read and region walk,
// on a fake 32-bit address space laid out as ClassicAPI's structures.
#include <stdio.h>
#include <string.h>

#include "../src/modules/capianim_core.h"

using namespace capianim;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// Fake memory: 64 KB at 0x100000.
static const uint32_t BASE = 0x100000;
static uint8_t g_mem[0x10000];
static bool rd(uint32_t va, uint32_t *out) {
    if (va < BASE || va + 4 > BASE + sizeof g_mem) return false;
    memcpy(out, g_mem + (va - BASE), 4);
    return true;
}
static void wr(uint32_t va, uint32_t v) { memcpy(g_mem + (va - BASE), &v, 4); }

static KeySet g_set;

int main() {
    printf("test_capianim\n");
    // Groups: 0x108000 playing, 0x108100 stopped, 0x108200 paused (flag 4).
    const uint32_t G1 = BASE + 0x8000, G2 = BASE + 0x8100, G3 = BASE + 0x8200;
    wr(G1 + 0x98, 1), wr(G1 + 0x9C, 0);
    wr(G2 + 0x98, 0), wr(G2 + 0x9C, 0);
    wr(G3 + 0x98, 1), wr(G3 + 0x9C, 4);
    // Vectors.
    const uint32_t V1 = BASE + 0x9000, V2 = BASE + 0x9100;
    wr(V1, G1), wr(V1 + 4, G2);      // region R1: 2 groups, 1 playing
    wr(V2, G3);                      // frame F: 1 group, paused
    // Keys.
    const uint32_t F = BASE + 0x2000, R1 = BASE + 0x3000, R2 = BASE + 0x3100;
    // Map nodes: sentinel H -> N1 -> N2 -> H.
    const uint32_t H = BASE + 0x1000, N1 = BASE + 0x1100, N2 = BASE + 0x1200;
    wr(H, N1);
    wr(N1, N2), wr(N1 + 8, R1), wr(N1 + 0xC, V1), wr(N1 + 0x10, V1 + 8);
    wr(N2, H), wr(N2 + 8, F), wr(N2 + 0xC, V2), wr(N2 + 0x10, V2 + 4);

    MapStats m = readMap(&rd, H, 2, g_set);
    check("map: 2 entries, 3 groups, 1 playing, nothing bad", m.entries == 2 && m.groups == 3 && m.playing == 1 && !m.bad);
    check("key set: both keys, unknown absent", g_set.find(R1) >= 0 && g_set.find(F) >= 0 && g_set.find(R2) < 0);

    // Frame F's region list at +0x1B8: L1(R1) -> L2(null object) -> L3(R2) -> end marker (bit 0).
    const uint32_t L1 = BASE + 0x4000, L2 = BASE + 0x4100, L3 = BASE + 0x4200;
    wr(F + 0x1B8, L1);
    wr(L1 + 4, L2), wr(L1 + 8, R1);
    wr(L2 + 4, L3), wr(L2 + 8, 0);
    wr(L3 + 4, (F + 0x1B4) | 1), wr(L3 + 8, R2);

    WalkStats w = {};
    walkFrame(&rd, F, true, true, g_set, w);
    check("walk: 2 regions looked up (null object skipped)", w.regions == 2);
    check("walk: frame and R1 found, 3 groups, 1 playing", w.hits == 2 && w.hit_groups == 3 && w.hit_playing == 1);

    WalkStats w2 = {};
    walkFrame(&rd, F, true, false, g_set, w2);
    check("no region entries: only the frame is looked up", w2.regions == 0 && w2.hits == 1);
    WalkStats w3 = {};
    walkFrame(&rd, F, false, true, g_set, w3);
    check("empty map: nothing", w3.regions == 0 && w3.hits == 0);

    // A cycle in the list stops at max_links.
    wr(L3 + 4, L1);
    WalkStats w4 = {};
    walkFrame(&rd, F, true, true, g_set, w4, 100);
    check("cyclic list: bounded", w4.regions <= 100);

    // A broken node stops the map read and is counted.
    wr(N1, BASE + 0xFFFFF0);
    MapStats b = readMap(&rd, H, 2, g_set);
    check("unreadable node: counted as bad", b.bad == 1 && b.entries == 1);

    // Key set limits.
    g_set.clear();
    for (uint32_t i = 1; i <= KeySet::MAX_KEYS + 5; i++) g_set.insert(i * 16, 1, 0);
    check("key set: overflow flagged at MAX_KEYS", g_set.overflow && g_set.n == KeySet::MAX_KEYS);
    check("key set: inserted keys found", g_set.find(16) >= 0 && g_set.find(KeySet::MAX_KEYS * 16) >= 0);

    printf(g_failures ? "test_capianim: %d FAILED\n" : "test_capianim: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
