// Item cache walk (DP_GetCachedItemIds, 1.0.1), pure logic: tested by tests/test_itemcache.cpp
// on a hand-built table and against the real WoW.exe's bytes. The Lua side is itemcache.cpp.
//
// The client keeps every item record it knows in DBCache<ItemStats_C> at 0xC0E2A0, filled at
// start-up from WDB\itemcache.wdb and then by the server's item query answers. GetItemInfo
// (0x48E070) is a lookup there: DBCache::GetRecord (0x55BA30) with no callback, so it never asks
// the server and returns the record's ItemStats_C (record + 0x18) only when the record is loaded.
//
// Layout read by GetRecord (0x55BA4F .. 0x55BAA4, 0x55BB9A) and its list step 0x55B630:
//   cache + 0x1C  bucket array; bucket i at + i * 12: { linkOffset, sentinel link { prev, next } }
//   cache + 0x24  bucket mask (-1: no table yet); a record's bucket is id & mask
//   bucket's first record: bucket + 8 (the sentinel's next); a record's next: [record +
//   linkOffset + 4]; a pointer with bit 0 set (the sentinel's own address | 1) or 0 ends the list
//   record + 0x000  item id
//   record + 0x018  ItemStats_C (0x1D4 bytes)
//   record + 0x1F0  loaded (byte): set when the data came from itemcache.wdb (0x55C568) or from the
//                   server's answer (0x55BEFB, 0x55BCF6). A record made for a query that has no
//                   answer yet is in the table with loaded 0. A "no such item" answer deletes the
//                   record (0x55BECD).
// So "loaded records" = exactly the ids for which GetItemInfo returns something now.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>

namespace itemcache {

constexpr uint32_t CACHE = 0xC0E2A0;
constexpr uint32_t OFF_BUCKETS = 0x1C;
constexpr uint32_t OFF_MASK = 0x24;
constexpr uint32_t BUCKET_SIZE = 12;
constexpr uint32_t REC_ID = 0x000;
constexpr uint32_t REC_LOADED = 0x1F0;
// More buckets or records than this: not the table we know (the cache holds ~50,000 items).
constexpr uint32_t MAX_MASK = (1u << 24) - 1;
constexpr uint32_t MAX_RECORDS = 1u << 22;

// The client code that reads this layout; checked before the first walk (another client build,
// or a patch over it: DP_GetCachedItemIds then returns nil and callers keep probing).
struct Bytes {
    uint32_t va;
    const uint8_t *b;
    size_t n;
};
// 0x55BA4F: mov eax,[edi+24h]; cmp eax,-1; jz; mov ecx,[edi+1Ch]; and eax,ebx;
//           lea eax,[eax+eax*2]; lea eax,[ecx+eax*4+4]; mov eax,[eax+4]; test al,1
static const uint8_t k_lookup[] = {0x8B, 0x47, 0x24, 0x83, 0xF8, 0xFF, 0x74, 0x55, 0x8B, 0x4F, 0x1C, 0x23, 0xC3,
                                   0x8D, 0x04, 0x40, 0x8D, 0x44, 0x81, 0x04, 0x8B, 0x40, 0x04, 0xA8, 0x01};
// 0x55BA88: cmp [eax],ebx (the record's id)
static const uint8_t k_id[] = {0x39, 0x18};
// 0x55BB9A: mov cl,[eax+1F0h] (loaded)
static const uint8_t k_loaded[] = {0x8A, 0x88, 0xF0, 0x01, 0x00, 0x00};
// 0x55B630: list step, link = record ? record + [list] : list + 4
static const uint8_t k_step[] = {0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x08, 0x85, 0xD2, 0x74, 0x08,
                                 0x8B, 0x01, 0x03, 0xC2, 0x5D, 0xC2, 0x04, 0x00, 0x8D, 0x41, 0x04};
// 0x48E180: GetItemInfo's lookup: mov ecx,0C0E2A0h; call 0x55BA30
static const uint8_t k_getiteminfo[] = {0xB9, 0xA0, 0xE2, 0xC0, 0x00, 0xE8, 0xA6, 0xD8, 0x0C, 0x00};
static const Bytes k_checks[] = {
    {0x55BA4F, k_lookup, sizeof k_lookup},
    {0x55BA88, k_id, sizeof k_id},
    {0x55BB9A, k_loaded, sizeof k_loaded},
    {0x55B630, k_step, sizeof k_step},
    {0x48E180, k_getiteminfo, sizeof k_getiteminfo},
};

// read(va, out, n): copies n bytes at the client address va (the DLL reads memory directly, the
// tests read WoW.exe's file).
template <class Read, size_t N>
bool bytesKnown(Read &&read, const Bytes (&checks)[N]) {
    for (const Bytes &c : checks) {
        uint8_t got[96];
        if (c.n > sizeof got || !read(c.va, got, c.n) || memcmp(got, c.b, c.n) != 0) return false;
    }
    return true;
}
template <class Read>
bool layoutKnown(Read &&read) {
    return bytesKnown(read, k_checks);
}

// 1.2: the result table is made at its final size (lua::createtable) and filled with
// lua_rawseti. The client code lua::createtable stands in for, and the entry and exit of the two
// functions it calls; another build or a detour there: the table is made as before (lua_newtable,
// lua_settable per id).
// 0x6F3C90 lua_newtable, whole: G = L+10h; nblocks +28h >= GCthreshold +24h: call 0x6F7340;
// top = [L+8]; tt 5, taint [0CEEAC0h]; luaH_new(L, 0, 0) (call 0x6FA4F0); top += 10h
static const uint8_t k_newtable[] = {
    0x56, 0x8B, 0xF1, 0x8B, 0x46, 0x10, 0x8B, 0x48, 0x28, 0x3B, 0x48, 0x24, 0x57, 0x72, 0x07, 0x8B, 0xCE,
    0xE8, 0x9A, 0x36, 0x00, 0x00, 0x8B, 0x7E, 0x08, 0xC7, 0x07, 0x05, 0x00, 0x00, 0x00, 0x8B, 0x15, 0xC0,
    0xEA, 0xCE, 0x00, 0x89, 0x57, 0x04, 0x6A, 0x00, 0x33, 0xD2, 0x8B, 0xCE, 0xE8, 0x2D, 0x68, 0x00, 0x00,
    0x89, 0x47, 0x08, 0x8B, 0x46, 0x08, 0x83, 0xC0, 0x10, 0x5F, 0x89, 0x46, 0x08, 0x5E, 0xC3};
// 0x6FA4F0 luaH_new: push ebp; mov ebp,esp; push ebx/esi/edi; push 14Fh (its source line)
static const uint8_t k_hnew[] = {0x55, 0x8B, 0xEC, 0x53, 0x56, 0x57, 0x68, 0x4F, 0x01, 0x00, 0x00};
static const uint8_t k_ret4[] = {0xC2, 0x04, 0x00};
// 0x6F3F60 lua_rawseti: push ebp; mov ebp,esp; test edx,edx (the index); ...
static const uint8_t k_rawseti[] = {0x55, 0x8B, 0xEC, 0x85, 0xD2, 0x56, 0x57, 0x8B};
// 0x6F3FC9: n = [ebp+8]; luaH_setnum(L, t, n) (call 0x6FAD80)
static const uint8_t k_rawseti_set[] = {0x8B, 0x4D, 0x08, 0x8B, 0x7E, 0x08, 0x8B, 0x50, 0x08, 0x51,
                                        0x8B, 0xCE, 0x83, 0xEF, 0x10, 0xE8, 0xA3, 0x6D, 0x00, 0x00};
static const Bytes k_table_checks[] = {
    {0x6F3C90, k_newtable, sizeof k_newtable}, {0x6FA4F0, k_hnew, sizeof k_hnew},
    {0x6FA554, k_ret4, sizeof k_ret4},         {0x6F3F60, k_rawseti, sizeof k_rawseti},
    {0x6F3FC9, k_rawseti_set, sizeof k_rawseti_set}, {0x6F4017, k_ret4, sizeof k_ret4},
};
template <class Read>
bool tableKnown(Read &&read) {
    return bytesKnown(read, k_table_checks);
}

struct Walk {
    uint32_t loaded = 0;   // records with data (the ids given to onId)
    uint32_t pending = 0;  // records waiting for the server's answer (left out)
    bool ok = true;        // false: a bound was passed (not the table we know); ids so far kept
};

// Buckets read ahead of the walk (1.2): the head record of bucket b + PREFETCH_AHEAD is asked
// from memory (its id line and its loaded byte's line) while bucket b is read. In the game the
// records are cold (loaded from itemcache.wdb at start-up, 0x204 bytes each, ~26 MB for 51,538
// items): every freeze sample inside DP_GetCachedItemIds (13 from 10 to 13 Dec) was on the record
// read (cmp byte [rec+1F0h] right after mov eax,[rec]), none in Lua.
constexpr uint32_t PREFETCH_AHEAD = 8;

inline void prefetch(uint32_t addr) {
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch((const void *)(uintptr_t)addr);
#else
    (void)addr;
#endif
}

// Calls onId(id) for every loaded record of the table at `cache` whose id is in [minId, maxId],
// in table order. rd32(addr) and rd8(addr) read the client's memory. Only the buckets that can
// hold an id of the range are read (1.2): a record's bucket is id & mask, so a range narrower
// than the table (maxId - minId < mask) reads its maxId - minId + 1 buckets from minId & mask, and
// costs in proportion to its width, not to the cache's size. Wider ranges read every bucket.
// Walk counts the records read (in or out of the range).
template <uint32_t Ahead = PREFETCH_AHEAD, class Rd32, class Rd8, class OnId>
Walk walk(uint32_t cache, Rd32 &&rd32, Rd8 &&rd8, OnId &&onId, uint32_t minId = 1, uint32_t maxId = 0xFFFFFFFFu) {
    Walk w;
    if (minId > maxId) return w;
    uint32_t mask = rd32(cache + OFF_MASK);
    uint32_t buckets = rd32(cache + OFF_BUCKETS);
    if (mask == 0xFFFFFFFFu || buckets == 0) return w; // no table yet: nothing cached
    if (mask > MAX_MASK) {
        w.ok = false;
        return w;
    }
    uint32_t first = 0, count = mask + 1;
    if (maxId - minId < mask) first = minId & mask, count = maxId - minId + 1;
    uint32_t seen = 0;
    for (uint32_t k = 0; k < count; k++) {
        if (Ahead && k + Ahead < count) {
            uint32_t ahead = rd32(buckets + ((first + k + Ahead) & mask) * BUCKET_SIZE + 8);
            if (ahead != 0 && (ahead & 1) == 0) prefetch(ahead), prefetch(ahead + REC_LOADED);
        }
        uint32_t bucket = buckets + ((first + k) & mask) * BUCKET_SIZE;
        uint32_t linkOffset = rd32(bucket);
        uint32_t rec = rd32(bucket + 8);
        while (rec != 0 && (rec & 1) == 0) {
            if (++seen > MAX_RECORDS) {
                w.ok = false;
                return w;
            }
            uint32_t id = rd32(rec + REC_ID);
            if (rd8(rec + REC_LOADED) != 0) {
                w.loaded++;
                if (id >= minId && id <= maxId) onId(id);
            } else {
                w.pending++;
            }
            rec = rd32(rec + linkOffset + 4);
        }
    }
    return w;
}

// --- Paging (1.2): DP_GetCachedItemIds(minId, maxId, maxCount) ----------------------------
// A paged call looks at the ids from minId upward in windows, PAGE_WINDOW ids first and twice as
// many each step, until it has maxCount ids; a window reads only its own buckets (see walk). Once
// a window would be as wide as the table, the rest of the range is read in one walk of every
// bucket and the smallest ids kept. So one call reads at most one table's worth of buckets in
// windows plus one whole walk, whatever the range (the window doubles: about 20 steps up to 2^32),
// and a call over a dense range (aux's 1..99999) reads in proportion to maxCount.
constexpr uint32_t PAGE_WINDOW = 4096;

struct Page {
    uint32_t next = 0; // 0: the range has no other cached id; else the id to resume from (no cached
                       // id between the last one returned and next; the next page may be empty)
    bool ok = true;    // false: as Walk::ok (ids so far kept, next 0)
};

// Ranges up to this many ids are sorted with a bitmap (aux's 1..99999: 12.5 KB, one pass over
// the ids and one over the bits, ~12x faster than std::sort on 26,439 ids); wider ones, or a few
// ids in a wide range, by std::sort.
constexpr uint32_t BITMAP_IDS = 1u << 22;

// Sorts out[start..], ids of [lo, hi] (a broken table's repeated ids are dropped).
template <class Vec>
void sortIds(Vec &out, size_t start, uint32_t lo, uint32_t hi) {
    size_t n = out.size() - start;
    if (n < 2) return;
    if (n < 64 || hi - lo >= BITMAP_IDS || ((size_t)(hi - lo) >> 5) > n * 8) { // few ids in a wide range
        std::sort(out.begin() + start, out.end());
        return;
    }
    static Vec bits; // kept between calls (main thread only)
    size_t words = ((size_t)(hi - lo) >> 5) + 1;
    bits.assign(words, 0);
    for (size_t i = start; i < out.size(); i++) {
        uint32_t d = out[i] - lo;
        bits[d >> 5] |= 1u << (d & 31);
    }
    size_t k = start;
    for (size_t w = 0; w < words; w++)
        for (uint32_t m = bits[w]; m; m &= m - 1) out[k++] = lo + (uint32_t)(w << 5) + (uint32_t)__builtin_ctz(m);
    out.resize(k);
}

// The loaded ids of [minId, maxId], ascending, into out (cleared first): all of them when maxCount
// is 0, else at most maxCount.
template <class Rd32, class Rd8, class Vec>
Page collect(uint32_t cache, Rd32 &&rd32, Rd8 &&rd8, uint32_t minId, uint32_t maxId, uint32_t maxCount, Vec &out) {
    Page p;
    out.clear();
    if (minId > maxId) return p;
    auto push = [&](uint32_t id) { out.push_back(id); };
    if (maxCount == 0) {
        p.ok = walk(cache, rd32, rd8, push, minId, maxId).ok;
        sortIds(out, 0, minId, maxId);
        return p;
    }
    uint32_t mask = rd32(cache + OFF_MASK);
    uint64_t width = PAGE_WINDOW;
    for (uint32_t lo = minId;;) {
        size_t start = out.size();
        if (mask != 0xFFFFFFFFu && width > mask) {
            // The rest at once: every bucket is read anyway.
            p.ok = walk(cache, rd32, rd8, push, lo, maxId).ok;
            size_t need = maxCount - start;
            if (out.size() - start > need) {
                std::nth_element(out.begin() + start, out.begin() + start + need, out.end());
                p.next = out[start + need];
                out.resize(start + need);
            }
            sortIds(out, start, lo, maxId);
            if (!p.ok) p.next = 0;
            return p;
        }
        uint32_t hi = (uint64_t)maxId - lo < width ? maxId : (uint32_t)(lo + width - 1);
        p.ok = walk(cache, rd32, rd8, push, lo, hi).ok;
        sortIds(out, start, lo, hi);
        if (out.size() > maxCount) {
            p.next = p.ok ? out[maxCount] : 0;
            out.resize(maxCount);
            return p;
        }
        if (!p.ok || hi == maxId) return p;
        if (out.size() == maxCount) {
            p.next = hi + 1;
            return p;
        }
        lo = hi + 1;
        width *= 2;
    }
}

} // namespace itemcache
