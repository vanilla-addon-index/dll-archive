// Tests for the ground effect query cache core (src/modules/fxcache_core.h):
// a copied answer gives the client's 0x6D7480 the same triangles after the
// source arrays change, a changed triangle is seen as stale, the size limit,
// the map object list signature.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/modules/fxcache_core.h"

using namespace fxcache;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static uint8_t g_table[MAX_BATCHES * BATCH_SIZE];
static float g_verts[2][300 * 3];
static uint16_t g_idx[2][600];

static void makeTable(uint32_t n) {
    memset(g_table, 0, sizeof g_table);
    for (uint32_t b = 0; b < n; b++) {
        uint8_t *t = g_table + b * BATCH_SIZE;
        for (int i = 0; i < 300 * 3; i++) g_verts[b][i] = (float)(rand() % 1000) / 7.0f;
        for (int i = 0; i < 600; i++) g_idx[b][i] = (uint16_t)(rand() % 300);
        wr32(t + 0, 0x1234 + b);
        wr32(t + 4, (uint32_t)(uintptr_t)g_verts[b]);
        wr32(t + 8, 0xAB + b);
        wr32(t + 0xC, (uint32_t)(uintptr_t)g_idx[b]);
        uint16_t cnt = (uint16_t)(b ? 600 : 333);
        memcpy(t + 0x14, &cnt, 2);
    }
}

int main() {
    printf("fxcache core:\n");
    makeTable(2);
    static Entry e;
    uint32_t need = bytesNeeded(g_table, 2);
    check("bytes needed: indices and the vertices they use", need > 0 && need < MAX_BYTES);
    e.data = (uint8_t *)malloc(need), e.cap = need;
    store(e, g_table, 2);
    check("stored copy compares equal to its source", same(e, g_table, 2) && e.used <= need);

    // the client's pools are reused: the source arrays change, the copy still gives the old triangles
    static uint8_t saved[sizeof g_table];
    static float savedVerts[2][300 * 3];
    static uint16_t savedIdx[2][600];
    memcpy(saved, g_table, sizeof g_table), memcpy(savedVerts, g_verts, sizeof g_verts), memcpy(savedIdx, g_idx, sizeof g_idx);
    makeTable(2);
    static uint8_t loaded[sizeof g_table];
    uint32_t count = 0;
    load(e, loaded, &count);
    memcpy(g_table, saved, sizeof g_table), memcpy(g_verts, savedVerts, sizeof g_verts), memcpy(g_idx, savedIdx, sizeof g_idx);
    bool tri = count == 2;
    for (uint32_t b = 0; b < 2 && tri; b++) {
        const uint8_t *t = loaded + b * BATCH_SIZE;
        const float *v = (const float *)(uintptr_t)rd32(t + 4);
        const uint16_t *ix = (const uint16_t *)(uintptr_t)rd32(t + 0xC);
        uint16_t cnt = rd16(t + 0x14);
        for (uint32_t k = 0; k < cnt && tri; k++) tri = !memcmp(v + 3 * ix[k], g_verts[b] + 3 * g_idx[b][k], 12);
        tri &= rd32(t) == 0x1234 + b && rd32(t + 8) == 0xAB + b;
    }
    check("after the pools are reused, the loaded table gives the same triangles", tri);

    // a stale answer is seen
    g_verts[1][3 * g_idx[1][17] + 2] += 1.0f;
    check("a moved vertex makes the copy stale", !same(e, g_table, 2));
    g_verts[1][3 * g_idx[1][17] + 2] -= 1.0f;
    check("back as it was: equal again", same(e, g_table, 2));
    check("another batch count is stale", !same(e, g_table, 1));
    wr32(g_table + BATCH_SIZE + 8, 0);
    check("another field value is stale", !same(e, g_table, 2));
    wr32(g_table + BATCH_SIZE + 8, 0xAB + 1);

    // size limit
    check("more than MAX_BATCHES batches: not cached", bytesNeeded(g_table, MAX_BATCHES + 1) == 0);
    check("empty answer: nothing to copy", bytesNeeded(g_table, 0) == 0);

    // map object list signature: objects linked through linkBase + obj + 4
    static uint8_t objs[3][0x200];
    const uint32_t link = 0x180; // next pointer at obj + 0x184 (after the fields hashed)
    for (int i = 0; i < 3; i++) {
        memset(objs[i], 0, sizeof objs[i]);
        wr32(objs[i] + link + 4, i < 2 ? (uint32_t)(uintptr_t)objs[i + 1] : 1); // odd ends the list
    }
    uint32_t s0 = worldSignature((uint32_t)(uintptr_t)objs[0], link, nullptr);
    float m = 2.0f;
    memcpy(objs[1] + 0xD4 + 0x30, &m, 4);
    uint32_t s1 = worldSignature((uint32_t)(uintptr_t)objs[0], link, nullptr);
    wr32(objs[0] + link + 4, (uint32_t)(uintptr_t)objs[2]);
    uint32_t s2 = worldSignature((uint32_t)(uintptr_t)objs[0], link, nullptr);
    check("an object's placement or the list itself changes the signature", s0 != s1 && s1 != s2 && s0 != s2);

    printf(g_failures ? "fxcache: %d FAILED\n" : "fxcache: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
