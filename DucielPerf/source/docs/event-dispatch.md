# Event dispatch: what reaches Lua, and fewer calls per event (P14, §4.1d)

Status (30 Nov 2026): built and unit-tested on branch `feat/p14-event-coalesce`,
**not yet run in game**. Everything new is off by default.

Short version:

- The unit-filtered registration the prompt asked for already exists:
  **ClassicAPI.dll has `frame:RegisterUnitEvent` and `frame:RegisterGUIDEvent`**, and the
  pfUI in `D:\OctoWoW` already uses them for every unit frame. DucielPerf adds no API of its
  own (that would be a second filter on the same events).
- New: a measurement, `/dperf events [s]`, that says per event how many frames it reached and
  whether each one was filtered before Lua, ran and did nothing, or did something.
- New: per-frame coalescing of `UNIT_AURA`, `UNIT_HEALTH`, `UNIT_MANA` / `RAGE` / `ENERGY` /
  `FOCUS` and `BAG_UPDATE`, keyed by event and argument (settings `coalesce_aura`,
  `coalesce_health`, `coalesce_power`, `coalesce_bags`, off).
- Lua side: section 6 (pfUI as the example).

## 1. The dispatch path (build 5875, read)

| Address | What |
|---|---|
| `[0xCEEF68]`, count `[0xCEEF64]` | event table, 16 bytes per event id: +0 name (`char *`), +0xC first registration node. Node: +4 next, +8 frame; a set low bit ends the list. Filled from the names at 0xBE1198 (0x51AB30), built by 0x703D90 (SuperWoW hooks it to add its events). |
| 0x702140 | `CSimpleFrame` register event (walks the list, appends a node). ClassicAPI hooks it. |
| **0x703E50** | signal, no arguments: `__fastcall(ecx = id)`. Sets the global `event`, then for each node whose frame has an `OnEvent` (frame +0xC != 0) calls **0x702690** at **0x703EFB** (`__thiscall(frame, &frame->onEvent)`, ret 4). Detoured by `rostercoalesce`. |
| **0x703F50** | signal with arguments: `cdecl(id, format, ...)`. Same walk; per frame calls the script runner **0x702710**`(frame, &frame->onEvent, format, va)` at **0x704002**. |
| 0x702710 | script runner: fetches the function from the registry, pushes the arguments by `format`, `lua_pcall`. **ClassicAPI detours it** (ClassicAPI+0x68D5E): a list of interceptors runs first, and one returning true swallows the call. Its unit / GUID filter is one of them. DucielPerf's `scripttime` also detours it. |
| 0x6F6050 | `luaD_precall`: every Lua and C function call. |

The formats the client passes (149 call sites of 0x703F50): `"%s"` 31, `"%d"` 37, `"%s%s"` 14,
`"%d%d"` 9, others. Unit events go `"%s"` with the token (`"raid17"`), once per token naming the
unit: a hit on your target who is raid17 fires `UNIT_HEALTH target` and `UNIT_HEALTH raid17`.
`BAG_UPDATE` goes `"%d"` with the bag (0x4F8E8A, 0x4F93BF).

So, per signal, the client walks **every frame registered for the event** and calls the
runner for each one. ClassicAPI's filter stops the unwanted ones *inside* the runner, which
is cheap compared to Lua, but the walk, the runner entry and the interceptor list still run
per registered frame.

## 2. What the other DLLs already offer

| DLL | What | Seen as |
|---|---|---|
| **ClassicAPI** | `frame:RegisterUnitEvent(event, unit1, unit2...)`, `frame:RegisterGUIDEvent(event, guid...)`, `UnregisterGUIDEvent`, `IsEventRegistered`, `RegisterUnitEventCallback` / `UnregisterUnitEventCallback`; events of later clients (`UNIT_AURA_DELTA`, `UNIT_POWER_UPDATE`, `UNIT_MAXPOWER`, `UNIT_CONNECTION`, `UNIT_IN_RANGE_UPDATE`, `COMBAT_LOG_EVENT`). | Method table at ClassicAPI+0x1A5D1C; `RegisterUnitEvent` (+0x6AF1C) registers through the client's own `RegisterEvent` (0x774A40) and stores the filter; the filter runs in its 0x702710 detour. Its own events go through its own dispatcher (+0x5A626), which walks the client's list with the same filter. |
| **nampower** | `NP_EnableUnitEvents{Guid,GuidFiltering,Mouseover,Party,Pet,Raid}`: more unit events (by GUID, for mouseover, party, pet, raid tokens). | String table; these *add* deliveries, they filter nothing. pfUI's comment: "nampower's raw-GUID events reach neither kind of registration". |
| **SuperWoW** | extra events (hooks the event table build 0x703D90), GUID unit strings; no per-unit registration found. | 7 calls of 0x703F50 in SuperWoWhook.dll. |
| perf_boost, UnitXP | nothing on event dispatch. | |

pfUI's own note in `api/unitframes.lua` (`SetGUIDEvent`): moving its frames to these
registrations took unit frame events "from 2000-3000 a second in raids" to "115". That is the
unit filter of §4.1d, done.

**Decision (30 Nov):** no `DP_RegisterUnitEvent`. A second filter would duplicate ClassicAPI's
and fight it over the same registrations. Coalescing (section 4) is independent of it and works
with or without it.

## 3. Measuring: `/dperf events [seconds]`

`/dperf events 30` (1-120 s, default 30) or `DucielPerf_EventStats(1)` / `(0)`; started and
stopped at a frame end. While it runs:

- the two per-frame calls (0x704002, 0x703EFB) go through stubs (callsite redirects, chained if
  another DLL got there first) that time each delivery;
- `luaD_precall` gets a counting detour (one `inc` and a jump);
- the event id comes from 0x703F50's frame (`[ebp+8]`, checked against `[ebp+0xC]` = the format
  it was given) and, for argument-less events, from the 0x703E50 detour (`g_signal0Id`; the
  detour is created for this even with `rostercoalesce` off, which then passes everything).

Each delivery is sorted by the calls made during it:

| `luaD_precall` calls | Meaning |
|---|---|
| 0 | **filtered**: the handler never ran (ClassicAPI's interceptor swallowed it) |
| 1 | **idle**: the handler ran (its own call) and called nothing: it compared `event` / `arg1` and returned |
| 2+ | **worked**: it called something (`QueueUpdate`, `UnitHealth`, `SetValue`...) |

"Idle" is a lower bound of the wasted deliveries: a handler that calls `UnitIsUnit(arg1, unit)`
to find out it has nothing to do counts as worked.

Report (`Logs\ducielperf.log`): totals, then the 40 events with the most deliveries (per second:
signals, deliveries, filtered, idle, worked; ms/s in all deliveries and in the ones that worked)
and, under each, the 6 addons it reached most. The chat gets a one-line summary.
Cost while measuring: two clock reads and a table update per delivery and one increment per Lua
call; nothing when off (no patch in place).

What to look for first (from the newest raid replay, `bench_2026-11-30_024429.txt`: pfUI
`api\unitframes.lua:1449`, the unit frame `OnEvent`, ran up to 1,020 times in one frame,
0.67-2.23 ms):

- if most of those runs are on **non-unit events** (`PARTY_MEMBERS_CHANGED`,
  `RAID_ROSTER_UPDATE`, `RAID_TARGET_UPDATE`, `PARTY_LEADER_CHANGED`...) with pfUI getting
  ~one delivery per unit frame per signal, the fix is in pfUI: section 6.3. (These runs show as
  "worked", not "idle": pfUI's handler calls `QueueUpdate` for each. Look at deliveries per
  signal, not the idle share.)
- if they are **worked on `UNIT_*`** for the same unit many times a frame: coalescing (section 4);
- **filtered** deliveries cost no Lua; many of them only say the client walks long lists.

## 4. Coalescing: the rule

Settings (live, default off): `coalesce_aura` (`UNIT_AURA`), `coalesce_health`
(`UNIT_HEALTH`), `coalesce_power` (`UNIT_MANA`, `UNIT_RAGE`, `UNIT_ENERGY`, `UNIT_FOCUS`),
`coalesce_bags` (`BAG_UPDATE`). Ids are looked up by name in the client's event table (logged:
`eventcoalesce: N events; UNIT_AURA ...`).

Per **key = (event id, arg1)**, within one rendered frame:

1. the first signal is dispatched at once, unchanged;
2. later signals with the same key in that frame are dropped, and the key is marked pending;
3. at the frame end (SceneEnd, before the client's, so before the next frame's packets and
   `OnUpdate`), each pending key is signalled once more through 0x703F50, same format, same
   argument, in the order of its first drop.

What is merged, exactly:

- `arg1` is compared as given: `"%s"` by bytes (case-sensitive), `"%d"` by value. So
  `UNIT_HEALTH target` and `UNIT_HEALTH raid17` stay two keys even when they are the same
  player, and so do a token and a GUID string for the same unit.
- Only signals whose format is exactly `"%s"` (unit classes) or `"%d"` (bags). A DLL signalling
  `UNIT_AURA` with more arguments, or a number, passes untouched.
- Nothing else: other events, `UNIT_MAXHEALTH`, `UNIT_MAXMANA`, `UNIT_DISPLAYPOWER`,
  `PLAYER_AURAS_CHANGED`, `BAG_UPDATE_COOLDOWN`, ClassicAPI's own events (`UNIT_AURA_DELTA`,
  `UNIT_POWER_UPDATE`: they never go through 0x703F50).

Never merged, passed untouched (counted as `skipped`): a string argument of 48 bytes or more, a
signal while the frame already has 256 keys, a signal raised by a handler of the end-of-frame
dispatch, any signal off the main thread. If no frame end comes for 1 s (minimised, loading),
the next signal starts a new frame: nothing waits longer than that.

Why it is safe: these events carry only `arg1`, so the trailing signal is the event the
handler would have seen last. Handlers read the state when they run (`UnitHealth`,
`UnitBuff`, `GetContainerItemInfo`), which at the frame end is the final state. What changes:
the repeat count within a frame, and the intermediate values of that frame, which were never on
screen. The first signal keeps its timing, so a lone change is seen exactly as before.

Where the saving comes from: a dropped signal skips the whole walk of section 1, for every
registered frame, filtered or not. With ClassicAPI that saves the per-frame interceptor runs;
without it, the Lua handler of every frame.

Counters: frame counter `eventCoalesced` (calls = signals dropped, bytes = end-of-frame
signals, time = their dispatch); `DucielPerf_GetEventCoalesceStats([t])` (`installed`, per class
`aura` / `health` / `power` / `bags` on/off and `<class>Passed`, `Dropped`, `Trailing`,
`Skipped`); `/dperf status` line "Unit / bag events merged".

### Follow-up found with it: hidden frames and the power events (0.9.69)

A solo `/dperf events` run (30 Nov) showed each `UNIT_MANA` delivered to ~54 frames owned
by the Blizzard UI, every one running its handler: the Turtle_GroupUI raid members and the
Blizzard mana bars, hidden behind pfUI. `hiddenunitevents` now also mutes the power events on
those frames while hidden, but only the ones `frame:IsEventRegistered` (ClassicAPI) reports, so a
restore never registers an event the frame did not have (wiki/Hidden-unit-frames.md).

### Where it can change behaviour (check in game)

- An addon that **counts** these events or takes a **delta per event** (damage per
  `UNIT_HEALTH`, "buff applied" per `UNIT_AURA`, "item looted" per `BAG_UPDATE`) sees fewer of
  them. Summed deltas stay right (start and end state are the same); per-event counts do not.
  Found in `D:\OctoWoW\Interface\AddOns`: pfUI's `libhealth` (damage taken over health lost
  since the target changed: totals, unaffected). Candidates to look at before turning
  `coalesce_health` on for everyone: MikScrollingBattleText's `MikCombatEventHelper.lua`
  (health / mana warnings), BigWigs boss modules reading `UNIT_HEALTH` for phase
  thresholds (they compare the current value: unaffected), DucielAggro.
- **ClassicAPI's `UNIT_AURA_DELTA`**: how it builds the delta was not read. If it diffs
  aura snapshots, merged `UNIT_AURA` gives one delta covering both changes (fine). If it listens
  to each client `UNIT_AURA`, test `coalesce_aura` with pfUI's aura icons (stacks, timers,
  refreshes) before enabling it.

## 5. Code

- `src/modules/eventcoalesce_core.h`: the rule (pure, `tests/test_eventcoalesce.cpp`, 29
  checks: once per frame, order, case, formats, long arguments, table full, flush re-entry,
  stale frames, bags).
- `src/modules/eventstats_core.h`: the delivery tally (`tests/test_eventstats.cpp`).
- `src/modules/perf_eventcoalesce.cpp`: the 0x703F50 detour (a naked thunk: the decision gets
  a pointer to the arguments, a passing signal jumps into the trampoline with the stack untouched,
  so the variadic arguments are never copied), the end-of-frame signals, the measuring stubs and
  the `luaD_precall` counter. Created lazily at the second rendered frame, prologue checked
  (`55 8B EC 8B 15 68 EF CE 00` or a jump), as `rostercoalesce`.
- `src/modules/perf_rostercoalesce.cpp`: publishes the argument-less event being dispatched
  (`g_signal0Id`) and can create its detour for `/dperf events` without coalescing.
- Frame counter `eventCoalesced` appended last (`test_watchdog` layout checks updated).

## 6. Lua side: what an addon changes (pfUI unit frames as the example)

### 6.1 Register by unit (ClassicAPI), with a fallback

A unit frame that only cares about its own unit asks for that unit. With ClassicAPI the
deliveries for other units stop before Lua; without it, the frame filters itself.

```lua
local UNIT_EVENTS = { "UNIT_HEALTH", "UNIT_MAXHEALTH", "UNIT_AURA", "UNIT_DISPLAYPOWER" }

local function SetFrameUnit(frame, unit)
  if frame.eventunit == unit then return end       -- cheap to call on every refresh
  frame.eventunit = unit
  for i = 1, table.getn(UNIT_EVENTS) do
    local event = UNIT_EVENTS[i]
    if not unit then
      frame:UnregisterEvent(event)
    elseif frame.RegisterUnitEvent then            -- ClassicAPI
      frame:RegisterUnitEvent(event, unit)
    else
      frame:RegisterEvent(event)                   -- plain 1.12: every unit's events
    end
  end
end

frame:SetScript("OnEvent", function()
  if arg1 ~= this.eventunit then return end        -- still needed: the fallback, and arg1 not a string
  ...
end)
```

pfUI already does exactly this: `pfUI.uf:RegisterUnitEvents` / `SetUnitEvent` in
`api/unitframes.lua`, called from `UpdateVisibility` (the one place a frame's unit changes), with
GUID registrations for chained units (`RegisterGUIDEvent`) and `UNIT_TARGET` on every link of a
chain. Nothing to add there.

### 6.2 Make handlers safe for coalescing

With `coalesce_*` on, a handler may get one event where there were several. A handler is safe
when it **reads the state** instead of counting events:

```lua
-- safe: the bar shows UnitHealth at the time of the event
if event == "UNIT_HEALTH" then this.hp:SetValue(UnitHealth(this.eventunit)) end

-- not safe: counts events, or keeps a per-event delta
if event == "UNIT_HEALTH" then hits = hits + 1 end
if event == "BAG_UPDATE" then looted = looted + 1 end
```

pfUI's unit frame handler is already safe: on a unit event it only sets a flag and queues the
frame (`pfUI.uf:QueueUpdate(this, "aura")`), and the flusher (`unitframes.lua:1759`) draws once
from the current state. So `coalesce_*` needs no pfUI change; it only removes the repeated
`OnEvent` runs that set the same flag again.

### 6.3 Events every unit frame registers (the pfUI change worth making)

`unitframes.lua` has each unit frame register the group events itself (`SHOWN_EVENTS`:
`PARTY_MEMBERS_CHANGED`, `PARTY_LEADER_CHANGED`, `RAID_ROSTER_UPDATE`, `PLAYER_UPDATE_RESTING`,
`PARTY_LOOT_METHOD_CHANGED`, `RAID_TARGET_UPDATE`; and `VISIBILITY_EVENTS`). No unit filter
applies to these: with 40 raid + 40 raid pet + party + player/target frames, each such event is
~80-100 `OnEvent` runs, and `rostercoalesce` can only bring a storm down to 2 of them per frame.
Most of these runs only queue an `"indicators"` update. One shared frame can do that for all of
them:

```lua
-- once, in api/unitframes.lua
local GROUP_EVENTS = { "PARTY_LEADER_CHANGED", "PARTY_LOOT_METHOD_CHANGED", "PLAYER_UPDATE_RESTING",
                       "RAID_TARGET_UPDATE" }
local groupframes = {}   -- unit frames that are shown, set by OnShow / OnHide
local fanout = CreateFrame("Frame")
for i = 1, table.getn(GROUP_EVENTS) do fanout:RegisterEvent(GROUP_EVENTS[i]) end
fanout:SetScript("OnEvent", function()
  for frame in pairs(groupframes) do pfUI.uf:QueueUpdate(frame, "indicators") end
end)

-- in pfUI.uf.OnShow / OnHide, instead of (un)registering those events per frame:
groupframes[this] = true      -- OnShow
groupframes[this] = nil       -- OnHide
```

That is one Lua call per event instead of one per frame, and the same work. Keep
`PARTY_MEMBERS_CHANGED` / `RAID_ROSTER_UPDATE` on the frames for now: they also drive
`UpdateVisibility` and the GUID check per frame (`OnEvent`, the `guidTracker` branch); moving
them needs the same loop around that code. Do this only after `/dperf events` in a raid shows
pfUI's deliveries are mostly these events, about one per unit frame per signal (section 3).

### 6.4 Per addon, in short

| Addon pattern | Change |
|---|---|
| unit frames, nameplates, raid frames | `RegisterUnitEvent` / `RegisterGUIDEvent` when present (6.1); handlers that read state (6.2) |
| many frames registering the same global event | one shared frame that fans out (6.3) |
| counters / per-event deltas on `UNIT_*` / `BAG_UPDATE` | count from the state (difference to the last seen value), not per event, or leave that `coalesce_*` off |
