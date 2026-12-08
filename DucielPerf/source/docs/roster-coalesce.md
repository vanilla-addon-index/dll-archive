# Roster event coalescing (`rostercoalesce`, 0.9.22)

Status: built and unit-tested, **not yet tested in game**. Default off.

## The freeze

PerfLog `PerfLog_Hapto_NZoth_20261120_125540_3752.log`, t = 696.5 s
(2026-11-20 13:07:09, also in `Logs\ducielperf_freezes.log`), multibox big pull:

- 601 ms frame: 479 ms of Lua, `packet` 557 ms for 731 packets.
- Dispatches in that frame: `PARTY_MEMBERS_CHANGED` 9480,
  `RAID_ROSTER_UPDATE` 9164, `PARTY_LEADER_CHANGED` 948,
  `PARTY_LOOT_METHOD_CHANGED` 553, plus `CHAT_MSG_COMBAT_HOSTILE_DEATH` 474.
  That is about 80 group updates in one frame, each sent to ~120 registered frames.
- Worst handlers: FrameXML `QuestLogFrame` `PARTY_MEMBERS_CHANGED` 1.6 ms a call
  x 79 (with the quest log closed), `RaidFrame` (~23 ms for its 79
  `PARTY_MEMBERS_CHANGED` / `RAID_ROSTER_UPDATE` / `PARTY_LEADER_CHANGED`),
  then pfUI (537 ms counted for the whole addon) and pfUI-RaidProfile (391 ms).
- Another client (Npok) froze for 388 ms at the same moment.

The watchdog's stacks for that frame show the main thread inside
`0x703F00`: the frame loop of the no-argument event dispatcher (below).

## How the client sends these events (build 5875)

- Event names are a table of string pointers at `0xBE1198`, 4 bytes per id
  (filled by `0x51AB30`). Ids: `PARTY_MEMBERS_CHANGED` 0xDA (218),
  `PARTY_LEADER_CHANGED` 0xDB, `PARTY_MEMBER_ENABLE` 0xDC,
  `PARTY_MEMBER_DISABLE` 0xDD, `PARTY_LOOT_METHOD_CHANGED` 0xDE,
  `QUEST_LOG_UPDATE` 0x134, `RAID_ROSTER_UPDATE` 0x1F3 (499).
- `0x703E50` FrameScript_SignalEvent with no arguments, `__fastcall(ecx = id)`.
  It reads the event's registered-frame list from `[0xCEEF68] + id * 16`,
  sets `event`, and calls each frame's `OnEvent` (`0x702690`).
- `0x703F50` is the same with a format string and arguments (cdecl, variadic);
  each frame goes through `0x702710`.
- The four roster events are only sent through `0x703E50`:
  - `PARTY_MEMBERS_CHANGED`: 0x4E8495, 0x4E85C5, 0x5E6C66 (the caller seen in the freeze stacks).
  - `PARTY_LEADER_CHANGED`: 0x4E82A9, 0x4E82C2.
  - `PARTY_LOOT_METHOD_CHANGED`: 0x4E87FA.
  - `RAID_ROSTER_UPDATE`: 0x4BA57B, 0x4BABEF, 0x4BADA6.
  - `PARTY_MEMBER_ENABLE` / `_DISABLE` go through `0x703F50` with an argument, so they are not touched.
- In 1.12 the arguments of a no-argument event are whatever `arg1..` were
  left at, so no handler can depend on them.

## What 0.9.22 does

`perf_rostercoalesce.cpp` detours `0x703E50`. The rule is in
`rostercoalesce_core.h` and tested in `tests/test_rostercoalesce.cpp`. For each of the four events:

1. The first signal in a frame is dispatched at once. A single roster change
   reaches addons exactly when it did before.
2. Further signals of that event in the same frame are dropped, and the event
   is marked pending.
3. At the end of the frame (the SceneEnd hook, before the client's SceneEnd,
   so before the next frame's packets and OnUpdate scripts), each pending event
   is dispatched once more, in the order of its first drop. Every handler sees
   the final group state.

That makes 2 dispatches per event per frame instead of up to ~80. In the
storm frame above that is ~240 handler calls per event instead of ~9500.

Details:

- Dispatches made during the end-of-frame flush go straight through, which
  covers handlers that raise the same event again.
- The flush calls `0x703E50` itself, not the trampoline. Another DLL's detour
  of it (ClassicAPI or nampower, if any) still sees those dispatches.
- If no frame end comes for 1 s (a client not rendering), the next signal
  counts as the start of a new frame. Nothing is held back longer than that.
- The detour is created the first time the setting is on, from the second
  rendered frame on, after every other DLL has placed its hooks. MinHook chains
  through a jump if one is already there. The prologue must be the client's
  `8B 15 68 EF CE 00 C1 E1 04` or a jump (E9), else nothing is installed and
  the log says why.
- Switching off makes the detour call the client's code directly. Anything
  still pending is sent at the next frame end.
- Only the main thread is affected.
- Counter `rosterCoalesced`: calls = signals dropped, bytes = end-of-frame
  dispatches, time = those dispatches (the Lua they ran).
  `DucielPerf_GetRosterCoalesceStats([t])` gives the totals
  (`installed, on, passed, dropped, trailing`). `/dperf status` prints them.

Why the default is off: the detour sits on the path of every argument-less
event the client sends (251 call sites), and it has not run in game yet. Turn
it on for testing. Once it is confirmed, the next version can make it default on.

### Alternatives not taken

The other option was to drop the duplicates in a frame without a trailing
dispatch. That leaves handlers with the state after the first of ~80 updates
until the next roster event, which can be minutes away. Deferring every
dispatch to the frame end would delay even a lone invite or kick by up to a frame.
First-at-once plus one trailing dispatch keeps single changes exactly as they
were and still bounds the storm.

## `hiddenunitevents`: QuestLogFrame

`QuestLog_OnEvent` (FrameXML, from patch-5.mpq) runs `QuestLog_Update` for
`PARTY_MEMBERS_CHANGED`. That function fills the visible list and counts the
party members on each quest (`IsUnitOnQuest` per member), even with the log
closed. `QuestLog_OnShow` runs `QuestLog_Update` itself. So while the quest log is
hidden, the embedded addon unregisters only `PARTY_MEMBERS_CHANGED` from it,
and registers it again when it is shown (the same `OnShow` wrapper and
once-a-second check as the unit frames). `QUEST_LOG_UPDATE`,
`UNIT_QUEST_LOG_CHANGED` and `QUEST_WATCH_UPDATE` stay, so the quest watch
keeps working.

`RaidFrame` (~23 ms in the storm frame) is not muted for roster events. Blizzard_RaidUI's
pullout frames can be shown while `RaidFrame` is hidden and depend on its
updates. With `rostercoalesce` its cost drops to 2 calls per frame anyway.

## In-game test

1. Install `ducielperf.dll.0.9.22.new` (WoW closed). Check `Logs\ducielperf.log`:
   `ducielperf 0.9.22 loading`, and the perf line ending in
   `roster events unchanged`.
2. Switch it on: settings window, Performance tab, "Merge repeated group
   updates" (or `rostercoalesce=1` in ducielperf.cfg). The log then says
   `rostercoalesce: installed (0x703E50 client's code)` (or
   `already detoured by another DLL, chained`).
3. Party:
   - invite, kick, leave, promote a leader, change the loot method;
   - pfUI party frames, the Blizzard party frames (if shown) and the loot
     method should update at once, as before;
   - `/dperf status`: "Group updates merged", with few or no repeats dropped.
4. Raid: convert to raid, move members between groups, kick one, have one
   go offline and come back. The raid frames (pfUI and Turtle) and the Raid tab
   of the social window should show the final state.
5. Quest log closed, someone joins the party, then open the quest log. The party
   member count next to shared quests should be right. `/dperf hidden` lists
   `QuestLogFrame (PARTY_MEMBERS_CHANGED)` while the log is closed.
6. The multibox big pull with PerfLog running:
   - the freeze frame should lose most of its `PARTY_MEMBERS_CHANGED` /
     `RAID_ROSTER_UPDATE` dispatches (about 2 x 120 per event instead of ~9500);
   - `rosterCoalesced` on the PerfLog X line has the drops (PerfLog has to add
     the column; until then, `/dperf status`);
   - compare the worst frame's Lua ms with the 479 ms above.
7. Switch it off live and repeat step 3: nothing changes, and there are no errors.
