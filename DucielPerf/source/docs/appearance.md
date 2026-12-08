# Appearance rebuilds and object creates in message handlers (P22), 27 Nov 2026

The slowest frames left in the raid replay benchmark (`Replays\2026-11-26_195731.bin`, BWL, 103 s
window, cursor held; docs/bench-spikes.md) after `gcdefer_group` were engine work inside server
message handlers: a raid member's gear set swap at 1315.13 s (35-40 ms), object create bursts
around 1244-1257 s (10-12 ms) and `SMSG_GROUP_LIST` at 1263.0 / 1275.3 s (14-18 ms). This branch
names the functions with timed call sites and removes the gear swap spike.

## 1. What runs, and what it costs

### Counters (0.9.66, `ap*`, with `wr_counters`)

Site timers at the calls below (rare calls: a few per second). All nested in `packet`.

| Counter | Calls timed | What |
|---|---|---|
| `apItem` | 0x5DEE30 at 0x5E283D | one slot of another (or the local) player's visible item change |
| `apItemUi` | 0x4FCA20, 0x4F60C0, 0x4C7EE0 (0x5DEE70/75/7A) | local inventory state recomputed (below) |
| `apItemComp` | 0x478BD0, 0x478960 | character component (skin + armour texture layers): the slot's item set, component marked dirty |
| `apItemWeapon` | 0x60BA00 | hand items |
| `apItem47A310` | 0x47A310 | sheath / hand attach points on the model |
| `apItemAttach` | 0x5ED700 | item record (ItemDisplayInfo via the item cache 0xC0E2A0) and its models / geosets |
| `apItemRanged`, `apItemEvent` | 0x611CF0 + 0x5FD9E0, 0x491A50 | ranged slot, the change event |
| `apCreateObj` | 0x614E90 at 0x465D79 | object allocated or reused for a create block |
| `apCreateRefresh` | 0x465330 at 0x465D8E | create block for an object that exists (refreshed in place) |
| `apCreatePlayer` / `apCreateUnit` / `apCreateOther` | 0x5DEBE0, 0x5FB880, 0x5F7C40 / 0x5D5420 / 0x5D6260 | per-type init (player, unit, game object / dynamic object / corpse) |
| `apPlayerInit`, `apInit*` | the calls of 0x5DEBE0 and of the unit init 0x5FB880 | unit init split (model 0x60AFB0 .. 0x612A30) |
| `apGroupEvents`, `apGroup4E8`, `apGroup4BA`, `apGroupOther` | calls of the `SMSG_GROUP_LIST` handler 0x5E6A40 | its Lua events, 0x4E8xxx, 0x4BA5F0 / 0x4BA550, the rest |
| `apItemUiSkipped` | none | calls skipped by `visibleitem_skipui` |

### The visible item path

`PLAYER_VISIBLE_ITEM_*` has a field callback (0x5E2810, registered at 0x5E2F3F for 14 of the 19
slots: not neck, rings, trinkets). The values update (0x466590) compares each changed field with
the object's shadow copy and runs the callbacks (dispatch 0x4655DC) with the GUID and a pointer to
the old value, once per changed slot, inside the message handler. The callback calls CGPlayer_C
0x5DEE30, which:

1. calls 0x4FCA20, 0x4F60C0 and 0x4C7EE0: they take nothing about the player that changed (ECX is
   0 or left over) and recompute the **local** player's inventory state from the active player
   object (0x468550 -> 0x468460): a list at 0xBDE000 rebuilt and walked, a similar pass while
   [0xBDCFB8] is set, inventory alert states (durability);
2. per slot kind: armour slots set the character component's item (0x478960 marks the component
   dirty: the texture is composited later, not here), hands 0x60BA00, ranged 0x611CF0, then
   0x47A310 (attach points) and 0x5ED700 (item record and models);
3. fires the change event (0x491A50).

**Measured (2 runs, 21:49 / 21:51, instrumented build, feature off):** the 1315.13 s frame is
33.0 ms, `packet` 26.0 ms, `apItem` 24.36 ms in 8 slot calls, of which **`apItemUi` 24.12 ms**
(24 calls). Everything that changes the other player's look (component, weapons, attach points,
item models, event) is **0.24 ms for the 8 slots**. No model or texture load (`modelOpen`,
`modelProcess`, `textureLoad` under 0.3 ms in that frame): the item models were already loaded,
the texture compositing happens later in the frame's world render (`wrTexCache` under 0.3 ms).

So the spike is not the appearance rebuild at all: it is the local player's inventory state
recomputed 3 times per slot because someone else changed gear. **With scripttime fixed (section
5) it shows as Lua:** the gear swap frame has 26.5 ms of scripts, all the local player's UI
answering the events those calls fire: `DurabilityFrame:OnEvent` 2.05 ms / 8 runs, then each
paper doll slot button (`CharacterFinger1Slot`, `CharacterMainHandSlot`, `CharacterTrinket0Slot`
...) and pfUI's bag slots ~0.8 ms / 10 runs each. That cost depends on the local
character (the 0xBDE000 list), so it is the same in live play.

### Object creates

`apCreateObj`, `apCreateUnit`, `apCreatePlayer`, `apCreateOther` are each under 0.0005 ms per
frame over the window (not written to `bench_parts.csv`), i.e. a few ms in all over 103 s: the
creates of this window are cheap. The frames at 1244-1257 s that P19 listed as create bursts are
now pfUI's unit frame flusher (`pfUI\api\unitframes.lua:1759`, 9-14 ms of script in single frames;
a pfUI-side budget fix, docs/bench-spikes.md), with 1-3 ms of `SMSG_COMPRESSED_UPDATE_OBJECT`.

### `SMSG_GROUP_LIST`

Handler 0x5E6A40, 14.0-14.6 ms in the 1275.34 s frame (2 runs, 22:30 / 22:32, second split):

| Part | ms | What |
|---|---|---|
| `apG703E50` | **7.2** | `PARTY_MEMBERS_CHANGED` (event 0xDA) dispatched with 0x703E50 at 0x5E6C66: the addons' handlers |
| `apGroup4BA` | **5.5** | 0x4BA5F0 (and 0x4BA550): the client's roster rebuild, in its own body (its events, 0x55F080 / 0x55F870, 0x4B5390, 0x60C4F0 and lookups are each under 0.3 ms) |
| `apGroup4E8` | 1.5-1.8 | 0x4E84A0 / 0x4E82D0 / 0x4E8250 / 0x4E86F0, once per member |
| rest | ~0.5 | packet reads, lookups |

The 7.2 ms is Lua, though scripttime gave the frame only 0.5 ms of scripts. `groupdiag=1`
(`perf_groupdiag.cpp`, diagnostic, default off) times each registered frame of that one dispatch
and logs it by owning addon (the script record's +4; none = the Blizzard UI and XML strings
without an addon). In the window: no owner 5.1 ms over 86 handlers (the slowest 2.3 ms),
`!!!ClassicAPI` 1.0 ms over 2, `pfUI` 0.7 ms over 23. (The first `PARTY_MEMBERS_CHANGED` of a
session, during the catch-up, is 88 ms, 85 ms of it pfUI building the raid frames: outside the
window.)

With scripttime fixed (section 5) the frame's scripts are 15.9 ms (were 0.5): PallyPower's
`[string "PallyPowerFrame:OnEvent"]` 4.6 ms / 4 runs, pfUI `api\unitframes.lua:1449` 3.9 ms /
401 runs, `Blizzard_RaidUI.lua:27` 3.4 ms / 5, ClassicAPI's `GlobalCallbackRegistry.lua:25`
1.2 ms / 2: addon-side fixes (PallyPower and pfUI rebuilding on every roster event).

**scripttime blind spot.** Events without arguments go 0x703E50 -> 0x702690 -> 0x704D50, which
calls the Lua handler itself; only events with arguments (0x703F50 -> 0x704002) and frame
scripts go through the script runner 0x702710 that scripttime hooks. So every argument-less
event's handlers (the roster events, `PLAYER_TARGET_CHANGED`, `UPDATE_MOUSEOVER_UNIT` and the
rest of 0x703E50's ~250 call sites) are missing from scripttime and from the benchmark's per-addon
and slow-frame script lists. They show up as engine time in the message handler that fired them.

Not changed here (see 4).

## 2. The lever: `visibleitem_skipui`

By measured share the three local-inventory calls are 99% of the gear swap frame's handler time,
so spreading the appearance rebuild over frames, delaying it out of view or caching composited
textures would each act on the remaining 0.24 ms. Instead, with `visibleitem_skipui=1` the three
call sites (0x5DEE70, 0x5DEE75, 0x5DEE7A) go to stubs that skip the call while the visible item
callback runs for a player other than the local player (`perf_visibleitem.cpp`). The local
player's own changes are untouched; the other player's model, weapons, textures and the event are
untouched. Setting `visibleitem_skipui` (default 0; -1 = not installed), live in the settings
panel or with `DucielPerf_VisibleItemSkipUi(0|1)` (returns on, callbacks for other players, calls
skipped).

Why it is safe: the three functions take no argument about the changed player and read only the
active player and global UI state, so for another player's change they compute what they
computed before. The target, party and raid members are not special-cased: nothing about them is
skipped either, only the recompute of the local player's own state.

## 3. Results

Same build (instrumented, 0.9.66 branch), 0.9.66 defaults otherwise (`m2animlod`, `chunkcull`,
`uimerge`, `mousepick_ms` 50, `m2anim_threads` 3), cursor held, `netplay_wd_ms` 45, 6 runs each way
21:57-22:21 with `tools\bench-loop.ps1`, first run of each side ignored (runs 2-6 below).

| | `visibleitem_skipui=0` | `visibleitem_skipui=1` |
|---|---|---|
| average frame | 8.366-8.421 ms, mean **8.394** | 8.303-8.403 ms, mean **8.351** (-0.04 ms, -0.5%, inside run noise) |
| p99 | 17.88-18.35 ms, mean **18.15** | 17.83-18.69 ms, mean **18.20** (unchanged) |
| max (the inspect UI load at 1258.4 s, P21) | 42.6-44.8 ms | 40.5-44.5 ms |
| **gear swap frame, 1315.13 s** | **31.6-36.1 ms** (mean 33.6), #2-#4 of the slowest | **not in the 12 slowest in any run** (under 22.8-24.1 ms, the #12 of each run) |
| longest `SMSG_COMPRESSED_UPDATE_OBJECT` | 25.2-29.4 ms (the gear swap) | 14.0-14.2 ms (another message) |
| `apItem` over the window | 0.005 ms/frame | under 0.0005 ms/frame (not written) |
| `SMSG_GROUP_LIST` frame, 1275.34 s | 25.7-27.1 ms | 26.1-27.5 ms (not targeted) |

From the instrumented runs the gear swap frame with the skip should be about 33.6 - 24.1 = 9-10 ms
(the benchmark lists only the 12 slowest frames, so the exact value is not reported). p99 does not
move: one frame in 12,300 is not a percentile; the gain is the removed spike, which in live play
comes back at every gear set swap or transmog of anyone in range (a raid swapping resistance or
threat sets between pulls, transmog changes in a city).

The baseline runs of 21:35-21:46 (0.9.66 release DLL, `netplay_wd_ms` 25: the watchdog samples
from 12.5 ms and lengthens those frames, so not used for the A/B) had average 8.73-8.93 ms and the
gear swap at 34.7 ms; the watchdog wrote no report for it (it only samples while WoW is the
foreground window, which the benchmark loop does not ensure), which is why the `ap*` site timers
were added instead.

**In game (checked 27 Nov 2026, default on since 0.9.66):** watch someone swap a gear set, change a transmog, shift
to a druid form, mount and dismount, with the setting on: their look must change as before
(the skipped calls never touch their model). Your own gear swap, durability warnings (the armour
figure) and an open trade skill / craft window must update as before (your own changes are not
skipped). `DucielPerf_VisibleItemSkipUi()` returns on, callbacks for other players, calls skipped.

## 5. scripttime: scripts without arguments (0.9.66)

The client has two script runners with the same record (+0 function ref, +4 owning addon):
0x702710 (scripts with arguments: OnUpdate's elapsed, events with arguments through 0x703F50)
and 0x702690 (scripts without: events without arguments from 0x703E50, and 25 callers in the
frame classes), which calls the Lua function through 0x704D50, not 0x702710. scripttime hooked
only 0x702710; it now hooks 0x702690 too (`perf_loadtime.cpp`, `script0Detour`, same charging,
also in the UI load tally), so those runs reach `/dperf`, PerfLog and the benchmark's per-addon
and slow-frame lists. Cost: 2 replay runs after it, 8.465 / 8.420 ms against 8.30-8.42 ms
before (the first run of a series runs high; within run noise). Earlier benchmark reports
under-count the Blizzard UI, pfUI and PallyPower in frames with roster or inventory events.

## 4. Still open

- `SMSG_GROUP_LIST` (14 ms): 7.2 ms of addon handlers for `PARTY_MEMBERS_CHANGED` (5.1 ms in
  86 unnamed frames, to name by their handler's source), 5.5 ms of client roster rebuild
  (0x4BA5F0's own body). A lever: dispatch that event one frame later (an extension of
  `rostercoalesce`), which would split the 26 ms frame into two of ~19 ms and ~15 ms.
- pfUI's unit frame flusher (9-14 ms frames): pfUI side.
- The inspect UI load at 1258.4 s (P21, server team's patch-5 Lua).
