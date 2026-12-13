# Cached item ids for addons: `DP_GetCachedItemIds` (1.0.1)

Code: `src/modules/itemcache.cpp` (Lua), `src/modules/itemcache_core.h` (the walk),
`tests/test_itemcache.cpp`. Patch for aux: [patches/aux-cached-item-ids.diff](patches/aux-cached-item-ids.diff).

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

Cost: the walk and sort of OctoWoW's whole cache (51,538 records) take about
2.5 ms on the host (`tests/test_itemcache.cpp`), plus one Lua table of `n`
numbers. Meant to be called once (at login), not every frame.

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
`core/cache.lua`, 14 lines): when `DP_GetCachedItemIds` exists, `scan_wdb`
walks `DP_GetCachedItemIds(1, 99999)` instead of every id; the frame and
"100 new items" budgets are unchanged. Without the function (no DLL, an older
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

The same change is the `ducielperf-cached-item-ids` branch of that checkout.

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
