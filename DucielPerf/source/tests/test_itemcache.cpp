// Test for the item cache walk behind DP_GetCachedItemIds (src/modules/itemcache_core.h).
// A hand-built table in the client's layout (32-bit pointers: built for x86), bounds on a
// broken table, the client code bytes in the real WoW.exe, and a table holding every id of the
// real WDB\itemcache.wdb when found (WOW_EXE / WOW_WDB, else D:/OctoWoW/...).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include <algorithm>
#include <set>
#include <vector>

#include "../src/modules/itemcache_core.h"

using namespace itemcache;

static_assert(sizeof(void *) == 4, "the walk reads 32-bit client pointers: build for x86");

static int g_failures;

static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static uint32_t rd32(uint32_t a) {
    uint32_t v;
    memcpy(&v, (const void *)(uintptr_t)a, 4);
    return v;
}
static uint8_t rd8(uint32_t a) { return *(const uint8_t *)(uintptr_t)a; }
static void wr32(uint32_t a, uint32_t v) { memcpy((void *)(uintptr_t)a, &v, 4); }
static uint32_t va(const void *p) { return (uint32_t)(uintptr_t)p; }

// The client's DBCache<ItemStats_C> as GetRecord reads it: buckets of { linkOffset, prev, next },
// records of 0x204 bytes with the hash link at +4 (its next at +8), loaded at +0x1F0. A list ends
// on a pointer with bit 0 set (the sentinel | 1), or 0 in a bucket never used.
struct FakeCache {
    uint8_t obj[0x40] = {};
    std::vector<uint8_t> buckets;
    std::vector<std::vector<uint8_t>> recs;
    uint32_t mask;
    explicit FakeCache(uint32_t m, size_t reserve = 0) : buckets((size_t)(m + 1) * BUCKET_SIZE), mask(m) {
        recs.reserve(reserve);
        wr32(va(obj) + OFF_BUCKETS, va(buckets.data()));
        wr32(va(obj) + OFF_MASK, m);
        for (uint32_t b = 0; b <= m; b++) {
            uint32_t bk = va(&buckets[b * BUCKET_SIZE]);
            wr32(bk, 4);                               // link offset
            wr32(bk + 4, 0);                           // prev (not read)
            wr32(bk + 8, (b & 2) ? 0 : ((bk + 4) | 1)); // empty: 0 (fresh) or the sentinel | 1
        }
    }
    uint32_t cache() const { return va(obj); }
    // Adds a record at the head of its bucket's list.
    uint32_t add(uint32_t id, bool loaded) {
        recs.emplace_back(0x204, 0);
        uint32_t r = va(recs.back().data());
        wr32(r + REC_ID, id);
        *(uint8_t *)(uintptr_t)(r + REC_LOADED) = loaded ? 1 : 0;
        uint32_t bk = va(&buckets[(id & mask) * BUCKET_SIZE]);
        uint32_t head = rd32(bk + 8);
        wr32(r + 4 + 4, head ? head : ((bk + 4) | 1));
        wr32(bk + 8, r);
        return r;
    }
};

static std::vector<uint32_t> ids(const FakeCache &c, Walk *w, uint32_t lo = 1, uint32_t hi = 0xFFFFFFFFu) {
    std::vector<uint32_t> out;
    *w = walk(c.cache(), rd32, rd8, [&](uint32_t id) { out.push_back(id); }, lo, hi);
    std::sort(out.begin(), out.end());
    return out;
}

static std::vector<uint8_t> readFile(const char *path) {
    std::vector<uint8_t> d;
    FILE *f = fopen(path, "rb");
    if (!f) return d;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    d.resize(n > 0 ? n : 0);
    if (n > 0 && fread(d.data(), 1, n, f) != (size_t)n) d.clear();
    fclose(f);
    return d;
}

int main() {
    printf("test_itemcache\n");

    // --- Hand-built table.
    {
        FakeCache c(7);
        for (uint32_t id : {1u, 9u, 17u, 25000u, 99999u, 100001u, 6u}) c.add(id, true);
        c.add(3, false); // asked, no answer yet
        c.add(11, false);
        Walk w;
        std::vector<uint32_t> got = ids(c, &w);
        check("loaded ids, pending ones left out", got == std::vector<uint32_t>({1, 6, 9, 17, 25000, 99999, 100001}));
        check("counts: 7 loaded, 2 pending, ok", w.loaded == 7 && w.pending == 2 && w.ok);
        got = ids(c, &w, 1, 99999);
        check("range 1..99999 (aux's)", got == std::vector<uint32_t>({1, 6, 9, 17, 25000, 99999}));
        check("range: every loaded record still counted", w.loaded == 7);
        got = ids(c, &w, 9, 17);
        check("range 9..17", got == std::vector<uint32_t>({9, 17}));
    }
    {
        FakeCache c(15);
        Walk w;
        check("empty table: no ids", ids(c, &w).empty() && w.ok && w.loaded == 0);
        wr32(c.cache() + OFF_MASK, 0xFFFFFFFFu);
        c.add(0, true); // in bucket 0, but mask -1 means the walk must not read the buckets
        check("no table yet (mask -1): no ids, ok", ids(c, &w).empty() && w.ok);
        wr32(c.cache() + OFF_MASK, 15);
        wr32(c.cache() + OFF_BUCKETS, 0);
        check("no bucket array: no ids, ok", ids(c, &w).empty() && w.ok);
    }
    {
        FakeCache c(3);
        uint32_t r = c.add(5, true);
        wr32(r + 8, r); // a list that loops on itself
        Walk w;
        std::vector<uint32_t> got = ids(c, &w);
        check("looping list: stops, not ok", !w.ok && w.loaded == MAX_RECORDS);
        wr32(r + 8, 0);
        wr32(c.cache() + OFF_MASK, MAX_MASK + 1);
        got = ids(c, &w);
        check("mask too large: nothing read, not ok", !w.ok && got.empty() && w.loaded == 0);
    }

    // --- The client code that reads this layout.
    const char *exe = getenv("WOW_EXE") ? getenv("WOW_EXE") : "D:/OctoWoW/WoW.exe";
    std::vector<uint8_t> img = readFile(exe);
    if (img.size() < 0x500000) {
        printf("  (%s not found: real-client checks skipped)\n", exe);
    } else {
        // .text: file offset == VA - 0x400000.
        auto fromFile = [&](uint32_t a, uint8_t *out, size_t n) {
            if (a < 0x400000 || a - 0x400000 + n > img.size()) return false;
            memcpy(out, &img[a - 0x400000], n);
            return true;
        };
        check("WoW.exe: item cache lookup bytes as expected", layoutKnown(fromFile));
        img[0x55BB9A - 0x400000 + 2] ^= 0x10; // [eax+0x1E0]
        check("one byte changed: layout refused", !layoutKnown(fromFile));
    }

    // --- Every id of the real itemcache.wdb in a client-size table.
    const char *wdbPath = getenv("WOW_WDB") ? getenv("WOW_WDB") : "D:/OctoWoW/WDB/itemcache.wdb";
    std::vector<uint8_t> wdb = readFile(wdbPath);
    if (wdb.size() < 28 || memcmp(wdb.data(), "BDIW", 4) != 0) {
        printf("  (%s not found: real cache check skipped)\n", wdbPath);
    } else {
        std::vector<uint32_t> all;
        for (size_t p = 20; p + 8 <= wdb.size();) {
            uint32_t id, len;
            memcpy(&id, &wdb[p], 4);
            memcpy(&len, &wdb[p + 4], 4);
            if (id == 0 && len == 0) break;
            all.push_back(id);
            p += 8 + (size_t)len;
        }
        FakeCache c(0xFFFF, all.size());
        for (uint32_t id : all) c.add(id, true);
        std::sort(all.begin(), all.end());
        std::vector<uint32_t> inAux;
        for (uint32_t id : all)
            if (id >= 1 && id <= 99999) inAux.push_back(id);
        LARGE_INTEGER f, t0, t1;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);
        Walk w;
        std::vector<uint32_t> got = ids(c, &w, 1, 99999);
        QueryPerformanceCounter(&t1);
        char line[128];
        snprintf(line, sizeof line, "itemcache.wdb: %u records, %u in 1..99999", (unsigned)all.size(), (unsigned)inAux.size());
        check(line, got == inAux && w.loaded == all.size() && w.ok);
        printf("  (walk and sort of %u records: %.2f ms on the host)\n", (unsigned)all.size(),
               (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart);
    }

    printf(g_failures ? "test_itemcache: %d FAILED\n" : "test_itemcache: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
