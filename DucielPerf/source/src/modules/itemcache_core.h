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
template <class Read>
bool layoutKnown(Read &&read) {
    for (const Bytes &c : k_checks) {
        uint8_t got[32];
        if (c.n > sizeof got || !read(c.va, got, c.n) || memcmp(got, c.b, c.n) != 0) return false;
    }
    return true;
}

struct Walk {
    uint32_t loaded = 0;   // records with data (the ids given to onId)
    uint32_t pending = 0;  // records waiting for the server's answer (left out)
    bool ok = true;        // false: a bound was passed (not the table we know); ids so far kept
};

// Calls onId(id) for every loaded record of the table at `cache`, in table order. rd32(addr) and
// rd8(addr) read the client's memory. Ids outside [minId, maxId] are counted but not passed.
template <class Rd32, class Rd8, class OnId>
Walk walk(uint32_t cache, Rd32 &&rd32, Rd8 &&rd8, OnId &&onId, uint32_t minId = 1, uint32_t maxId = 0xFFFFFFFFu) {
    Walk w;
    uint32_t mask = rd32(cache + OFF_MASK);
    uint32_t buckets = rd32(cache + OFF_BUCKETS);
    if (mask == 0xFFFFFFFFu || buckets == 0) return w; // no table yet: nothing cached
    if (mask > MAX_MASK) {
        w.ok = false;
        return w;
    }
    uint32_t seen = 0;
    for (uint32_t b = 0; b <= mask; b++) {
        uint32_t bucket = buckets + b * BUCKET_SIZE;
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

} // namespace itemcache
