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

    // --- 1.2: narrow ranges read only their buckets; paging (collect).
    {
        // 255 + 1 buckets; ids spread over 1..5000 plus far ones, the top id, pending records.
        FakeCache c(255, 2000);
        std::vector<uint32_t> loaded;
        uint32_t s = 12345;
        auto rnd = [&]() { return s = s * 1103515245u + 12345u, s >> 8; };
        std::set<uint32_t> used;
        for (int i = 0; i < 1500; i++) {
            uint32_t id = 1 + rnd() % 5000;
            if (!used.insert(id).second) continue;
            bool ld = rnd() % 10 != 0;
            c.add(id, ld);
            if (ld) loaded.push_back(id);
        }
        for (uint32_t id : {70000u, 1000000u, 0xFFFFFFFEu, 0xFFFFFFFFu}) c.add(id, true), loaded.push_back(id);
        std::sort(loaded.begin(), loaded.end());
        auto ref = [&](uint32_t lo, uint32_t hi) {
            std::vector<uint32_t> r;
            for (uint32_t id : loaded)
                if (id >= lo && id <= hi) r.push_back(id);
            return r;
        };
        // Full collects (maxCount 0) over ranges narrower and wider than the table, wrapping.
        bool same = true, fewer = true;
        std::vector<uint32_t> out;
        Walk all = walk(c.cache(), rd32, rd8, [](uint32_t) {});
        for (int i = 0; i < 400; i++) {
            uint32_t lo = 1 + rnd() % 5100, width = (i & 1) ? rnd() % 300 : rnd() % 6000;
            uint32_t hi = lo + width;
            Page p = collect(c.cache(), rd32, rd8, lo, hi, 0, out);
            same = same && p.ok && p.next == 0 && out == ref(lo, hi);
            Walk w = walk(c.cache(), rd32, rd8, [](uint32_t) {}, lo, hi);
            if (width < 255) fewer = fewer && w.loaded + w.pending < all.loaded + all.pending;
        }
        check("400 ranges (narrow, wide, wrapping): the ids of the range", same);
        check("ranges narrower than the table read fewer records", fewer);
        Page p = collect(c.cache(), rd32, rd8, 1, 0xFFFFFFFFu, 0, out);
        check("whole range: every loaded id, top id included", p.ok && out == loaded);
        p = collect(c.cache(), rd32, rd8, 0xFFFFFFFFu, 0xFFFFFFFFu, 0, out);
        check("range 0xFFFFFFFF..0xFFFFFFFF", out == std::vector<uint32_t>({0xFFFFFFFFu}));
        p = collect(c.cache(), rd32, rd8, 10, 9, 0, out);
        check("minId > maxId: no ids, next 0", out.empty() && p.next == 0 && p.ok);
        p = collect(c.cache(), rd32, rd8, 10, 9, 5, out);
        check("minId > maxId, paged: no ids, next 0", out.empty() && p.next == 0 && p.ok);

        // Paging: the pages put end to end give the range's ids; every page but the last ones is
        // full; next is past the last id returned with no id between.
        auto pages = [&](uint32_t lo, uint32_t hi, uint32_t maxCount, int *calls) {
            std::vector<uint32_t> all, page;
            *calls = 0;
            bool good = true;
            for (uint32_t from = lo;;) {
                Page q = collect(c.cache(), rd32, rd8, from, hi, maxCount, page);
                ++*calls;
                good = good && q.ok && page.size() <= maxCount;
                for (uint32_t id : page) good = good && id >= from && id <= hi;
                all.insert(all.end(), page.begin(), page.end());
                if (!q.next) break;
                uint32_t last = page.empty() ? from - 1 : page.back();
                good = good && q.next > last && q.next <= hi && ref(last + 1, q.next - 1).empty();
                good = good && page.size() == maxCount; // only the last page can be short
                if (*calls > 100000 || !good) return false;
                from = q.next;
            }
            return good && all == ref(lo, hi);
        };
        bool paged = true;
        int calls = 0, worst = 0;
        for (int i = 0; i < 300 && paged; i++) {
            uint32_t lo = 1 + rnd() % 5100, hi = (i % 3 == 0) ? 0xFFFFFFFFu : lo + rnd() % 8000;
            uint32_t maxCount = (i % 5 == 0) ? 1 : 1 + rnd() % 700;
            paged = pages(lo, hi, maxCount, &calls);
            size_t n = ref(lo, hi).size();
            worst = std::max(worst, calls - (int)((n + maxCount - 1) / maxCount));
        }
        check("300 paged ranges: pages = the range's ids, next exact", paged);
        check("at most one empty page more than ceil(n / maxCount)", worst <= 1);
        check("maxCount 1 over the whole range", pages(1, 0xFFFFFFFFu, 1, &calls) && calls == (int)loaded.size());
        p = collect(c.cache(), rd32, rd8, 1, 0xFFFFFFFFu, 3, out);
        check("first page of 3: the 3 smallest, next = the 4th",
              out == std::vector<uint32_t>(loaded.begin(), loaded.begin() + 3) && p.next == loaded[3]);
        p = collect(c.cache(), rd32, rd8, 0xFFFFFFFEu, 0xFFFFFFFFu, 1, out);
        check("page at the top id: next 0xFFFFFFFF", out == std::vector<uint32_t>({0xFFFFFFFEu}) && p.next == 0xFFFFFFFFu);
        p = collect(c.cache(), rd32, rd8, 0xFFFFFFFFu, 0xFFFFFFFFu, 1, out);
        check("last page: next 0", out == std::vector<uint32_t>({0xFFFFFFFFu}) && p.next == 0);
        p = collect(c.cache(), rd32, rd8, 1000001, 0xFFFFFFFDu, 10, out);
        check("empty sparse range up to 2^32: no ids, next 0", out.empty() && p.next == 0 && p.ok);
        p = collect(c.cache(), rd32, rd8, 1, 0xFFFFFFFFu, 100000, out);
        check("maxCount above the count: every id, next 0", out == loaded && p.next == 0);
    }
    {
        // Paged reads on a client-size table (mask 0xFFFF): a page from a dense range reads in
        // proportion to its ids, a narrow full range too.
        FakeCache c(0xFFFF, 60000);
        for (uint32_t id = 1; id <= 100000; id += 2) c.add(id, true);
        uint32_t read = 0;
        auto rd8n = [&](uint32_t a) {
            read++;
            return rd8(a);
        };
        std::vector<uint32_t> out;
        Page p = collect(c.cache(), rd32, rd8n, 1, 99999, 500, out);
        check("dense range, page of 500: 500 ids, next 1001", out.size() == 500 && out[499] == 999 && p.next == 1001);
        check("  ... read under 5,000 of 50,000 records", read < 5000);
        read = 0;
        p = collect(c.cache(), rd32, rd8n, 20001, 25000, 0, out);
        check("range 20001..25000: 2,500 ids, under 6,000 records read", out.size() == 2500 && read < 6000);
        read = 0;
        p = collect(c.cache(), rd32, rd8n, 1, 99999, 0, out);
        check("range 1..99999: 50,000 ids, every record read once", out.size() == 50000 && read == 50000);
        read = 0;
        p = collect(c.cache(), rd32, rd8n, 90001, 0xFFFFFFFFu, 100000, out);
        check("paged to 2^32: 5,000 ids, next 0, about 2 walks", out.size() == 5000 && p.next == 0 && read < 110000);
    }
    {
        FakeCache c(3);
        uint32_t r = c.add(5, true);
        c.add(2, true);
        wr32(r + 8, r); // a list that loops on itself
        std::vector<uint32_t> out;
        Page p = collect(c.cache(), rd32, rd8, 1, 0xFFFFFFFFu, 10, out);
        check("looping list, paged: not ok, next 0", !p.ok && p.next == 0 && out.size() <= 10);
        wr32(c.cache() + OFF_MASK, 0xFFFFFFFFu);
        p = collect(c.cache(), rd32, rd8, 1, 0xFFFFFFFFu, 10, out);
        check("no table yet, paged to 2^32: no ids, next 0", p.ok && out.empty() && p.next == 0);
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
        check("WoW.exe: lua_newtable, luaH_new, lua_rawseti as expected", tableKnown(fromFile));
        img[0x6F3C90 - 0x400000] = 0xE9; // a detour on lua_newtable
        check("a detour on lua_newtable: presized table refused", !tableKnown(fromFile));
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
        std::vector<uint32_t> pagesAll, page;
        int calls = 0;
        for (uint32_t from = 1;; calls++) {
            Page p = collect(c.cache(), rd32, rd8, from, 99999, 5000, page);
            pagesAll.insert(pagesAll.end(), page.begin(), page.end());
            if (!p.next || calls > 100) break;
            from = p.next;
        }
        check("itemcache.wdb: 1..99999 in pages of 5,000 = the same ids", pagesAll == inAux);
    }

    printf(g_failures ? "test_itemcache: %d FAILED\n" : "test_itemcache: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
