# Cached item ids for addons: `DP_GetCachedItemIds` (1.0.1, paging 1.2)

Code: `src/modules/itemcache.cpp` (registration, client checks), `src/modules/itemcache_lua.h`
(the Lua function, shared with the tests), `src/modules/itemcache_core.h` (the walk, paging),
`tests/test_itemcache.cpp` (walk, paging, client bytes), `tests/test_itemcache_lua.cpp` (the call
forms in the real Lua 5.0.3, and the measure below). Patch for aux: [patches/aux-cached-item-ids.diff](patches/aux-cached-item-ids.diff).

## Why

aux builds its item list (names, auctionable items) at every login by asking
`GetItemInfo("item:" .. id)` for every id from 1 to 99999 (`core/cache.lua`,
`scan_wdb`), 500 ids a frame. Only the items the client's cache holds answer:
the loop is mostly misses, and it shows in 351 freeze samples
(feature-gaps report, L2). The client cannot ask the server for many items at
once (ClassicAPI TODO #112), but it can say which ones it already has.

## The function

```lua
local ids, n = DP_GetCachedItemIds([minId [, maxId]])
local ids, n, nextId = DP_GetCachedItemIds(minId, maxId, maxCount) -- 1.2, paging
```

- `ids`: a new table `{ id1, id2, ..., idn }` in ascending order, every item id
  whose record is loaded in the client's item cache, kept to `minId..maxId`
  (inclusive; default every id). `n`: its size.
- Exactly the ids for which `GetItemInfo("item:" .. id)` returns something at
  the time of the call. Items the client has asked the server about and got no
  answer for yet are **left out** (their record exists, without data). Items the
  server said do not exist are not in the cache at all.
- Items that arrive later (a tooltip, a loot, a chat link) are not in a table
  already returned: call again for a fresh list.
- `nil` when the client code that reads the cache is not the expected one
  (another client build, or something patched over it); callers then keep
  their own loop. Logged once in `Logs\ducielperf.log`.
- Read-only. It reads the data `GetItemInfo` reads, already on the client; it
  never asks the server and shows nothing the client does not already have.
- Registered in every in-game Lua state; no setting.

Paging (1.2): with a third argument (a number), at most `maxCount` ids, the
smallest of the range, and a third result `nextId`: where to resume
(`DP_GetCachedItemIds(nextId, maxId, maxCount)`), `nil` when the range has no
other id. No cached id lies between the last id returned and `nextId`; the last
page can be empty. `maxCount` below 1: no limit (`nextId` nil). `maxId` nil:
every id. Without a third argument (or `nil`), the call is the 1.0.1 one: two
results, the same table.

## Cost of one call (1.2)

Where the time went in the game: 13 freeze reports from 10 to 13 Dec have one
20 ms sample in the call (aux's `DP_GetCachedItemIds(1, 99999)` at login, in
frames of 300-880 ms whose time is mostly elsewhere: loading, virtual memory,
other addons). Each sample's instruction is in the DLL's walk, on the record
read (`mov eax,[rec]; cmp byte [rec+1F0h],0`, rebuilt 12 Dec DLL +0x2B3CF):
the records are cold (51,538 of 0x204 bytes, about 26 MB, read once at
start-up from `itemcache.wdb`). None was in Lua or its GC: Lua 5.0's
`lua_settable` never starts a collection (only `lua_newtable`'s check at the
start, the same in both versions), and the array part grows by `realloc`,
which leaves no garbage for the collector.

So a call now:
- reads only the buckets that can hold an id of its range when the range is
  narrower than the table (a record's bucket is `id & mask`; OctoWoW's table
  has 65,536 buckets): aux's 5,000-id slices read about 5,000 buckets and
  their records instead of the whole cache;
- reads the records ahead (the head record of the bucket 8 further, its id
  line and its loaded-byte line) while it reads one bucket;
- sorts with a bitmap of the range when it is at most 2^22 ids wide (12.5 KB
  for 1..99999) instead of `std::sort`;
- makes the table at its final size (`lua_newtable` step by step with
  `luaH_new(L, n, 0)`, `lua::createtable`) and fills it with `lua_rawseti`: no
  growth, no rehash, no unused slots. The client's bytes of `lua_newtable`
  (whole), `luaH_new` and `lua_rawseti` are checked first (`itemcache::tableKnown`);
  another build or a detour there: the table grows as in 1.0.1.

A paged call looks at the ids from `minId` upward in windows of 4,096 ids,
twice as wide each step, until it has `maxCount` ids; once a window would be as
wide as the table, the rest of the range is read in one walk and the smallest
ids kept. A page therefore costs in proportion to `maxCount` on a dense range,
and at most one table's worth of buckets plus one walk on any range (up to
2^32).

Measured on the host (`tests/test_itemcache_lua.cpp`: the ids of the real
`itemcache.wdb`, 53,490 records, 26,439 in 1..99999, records 0x204 bytes in
a shuffled order, CPU caches flushed before each run, real Lua 5.0.3 32-bit;
best of 31 runs):

| | 1.0.1 | 1.2 |
|---|---|---|
| walk of the whole cache, cold | 1.75 ms | 1.24 ms (read-ahead) |
| sort of 26,439 ids | 0.64 ms (`std::sort`) | 0.05 ms (bitmap) |
| Lua table of 26,439 ids | 0.69 ms, 512 KB (98 KB of unused slots) | 0.18 ms, 413 KB |
| whole call `DP_GetCachedItemIds(1, 99999)`, cold | 3.2-3.3 ms | 2.0-2.2 ms |
| `DP_GetCachedItemIds(40001, 45000)` (1,388 ids, one of aux's slices), cold | 1.8 ms | 0.27 ms |
| a page of 1,000 ids (`(1, 99999, 1000)`), cold | | 0.19-0.27 ms |

The game's cost per record is higher than the host's (the in-game samples:
cache misses and, with a trimmed working set, page faults on the 26 MB of
records), which is what the narrow ranges and the pages bound: a caller that
spreads its calls (aux's slices, or pages) pays in proportion to what it asks.

## The client's item cache

`DBCache<ItemStats_C>` at **0xC0E2A0**, filled at start-up from
`WDB\itemcache.wdb` (0x55C4xx: each file record read into a new record, loaded
flag set at 0x55C568) and then by the server's item query answers (0x55BEFB;
0x55BCF6 for the other add path). A "no such item" answer deletes the record
(0x55BECD after the callbacks).

`GetItemInfo` (0x48E070) calls `DBCache::GetRecord` (0x55BA30) with no
callback (`mov ecx,0xC0E2A0; call 0x55BA30` at 0x48E180): it never queries the
server and returns `record + 0x18` (the `ItemStats_C`) only when the record is
loaded.

Layout, as `GetRecord` reads it (0x55BA4F..0x55BAA4, 0x55BB9A) with the list
step 0x55B630:

| Where | What |
|---|---|
| cache + 0x1C | bucket array; bucket *i* at + *i* * 12: `{ linkOffset, sentinel { prev, next } }` |
| cache + 0x24 | bucket mask (-1: no table yet); a record's bucket is `id & mask` |
| bucket + 8 | first record (the sentinel's next) |
| record + linkOffset + 4 | next record; a pointer with bit 0 set (the sentinel's address \| 1) or 0 ends the list |
| record + 0x000 | item id |
| record + 0x018 | `ItemStats_C` (0x1D4 bytes) |
| record + 0x1F0 | loaded (byte) |

The DLL checks those instructions' bytes (5 places, `itemcache::k_checks`)
before the first walk, and bounds the walk (mask below 2^24, at most 2^22
records) so a table it does not know cannot make it loop.

## aux

[patches/aux-cached-item-ids.diff](patches/aux-cached-item-ids.diff) (aux-addon-ClassicAPI,
`core/cache.lua`; since 1.2 the sliced version, the same as duciel's aux fork from f930ecc,
14 Dec 2026): when `DP_GetCachedItemIds` exists, `scan_wdb` asks it for one slice of
5,000 ids at a time (`DP_GetCachedItemIds(id, id + 4999)`, at most one call per scan step) and
calls `GetItemInfo` only for the ids returned, instead of every id; the frame and
"100 new items" budgets are unchanged. With 1.2 each slice reads only its own
part of the cache (0.27 ms a call on the host instead of 1.8 ms). The 1.0.1
version of the patch (one call for 1..99999) still works the same. Without the function (no DLL, an older
one) or when it returns nil, the old loop runs. Ascending order keeps aux's
"first id wins" rule for items sharing a name, so the result is the same.
Only difference: an item that reaches the cache during the scan (it takes about
a second) waits for the next login, where the old loop could still catch it if
its id was not passed yet.

Apply it (aux checkout in the game folder):

```
cd Interface\AddOns\aux-addon
git apply <ducielperf>\docs\patches\aux-cached-item-ids.diff
```

If an older version of the patch is applied, `git checkout core/cache.lua` first.

## Measured

Host, aux's real `core/cache.lua` (patched) in plain Lua 5.0.3, `GetItemInfo`
answering from the ids of the real `itemcache.wdb` (51,538 records, 26,439 in
1..99999), frame time budget off (500 ids a step):

| | `GetItemInfo` calls | scan steps (frames) | Lua time of the scan |
|---|---|---|---|
| usual login (every name known), old loop | 99,999 | 200 | ~165 ms |
| usual login, `DP_GetCachedItemIds` | 26,439 | 53 | ~55 ms (the DLL's list: a few ms of it) |
| first login (empty aux data), old loop | 99,999 | 315 | |
| first login, `DP_GetCachedItemIds` | 26,439 | 180 | |

Same `item_ids` (name to id, digest compared) and auctionable list both ways.
The client's own `GetItemInfo` costs more than the mock (string parse, cache
lookup, and for a hit the item link built), so in the game the saving follows
the calls: about 74% fewer for OctoWoW's cache today; a smaller cache saves more.

In the game (the DLL deployed), in one frame each:

```
/run local c,g=DucielPerf_Clock,GetItemInfo local t=c() for i=1,99999 do g("item:"..i) end DEFAULT_CHAT_FRAME:AddMessage(format("probe %d ms",c()-t))
/run local c,g=DucielPerf_Clock,GetItemInfo local t=c() local d,n=DP_GetCachedItemIds(1,99999) local m=c() for i=1,n do g("item:"..d[i]) end DEFAULT_CHAT_FRAME:AddMessage(format("list %.1f ms, %d ids %d ms",m-t,n,c()-m))
```

For aux's whole scan, compare the frames after login with `/dperf ft` or the
freeze watchdog before and after the patch.
