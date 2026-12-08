# Benchmark spikes and run-to-run variance (P19), 27 Nov 2026

The raid replay benchmark (`Replays\2026-11-26_195731.bin`, BWL, 103 s window)
averages 10.4 ms, p99 ~18 ms, has one 62-68 ms frame in every run, and a
run-to-run spread of 4.06% (cv of `avg_ms`, 11 runs, target < 3%). This branch
makes the benchmark say what its slow frames are and what moves between runs.

## 0. Results of the 18 runs of 27 Nov, 13:06-13:56 (this build)

With raid frames, names and target now in the replay (docs/netreplay.md), the
average is 12.4-13.8 ms (was 9.7-11.0 without them), p99 24-26 ms.

**Settled by 5 more runs (14:11-14:20) with each call of 0x481790 timed: the
swing is the world mouse pick.** `wfPick` (0x481190 and its result handlers: what
is under the cursor, run every frame while the cursor is over the 3D world) is
**0.85 ms a frame** with the cursor over the game and **0.02 ms** when it is
not; every other call of 0x481790 is 0.000-0.001 ms. The low runs are the runs
in which the cursor went to the other screen (14:11: the whole window on the
other screen, 0.02 ms; 14:20: left the game window partway, 0.75 ms; same for
the low runs of 13:15-13:42, whose cursor ended at negative x). Parking the
cursor at the start was not enough: `netplay_cursor=1` now **holds** it at the
top centre of the game window from the preroll to the window's end, and the
summary says in how many frames it had to put it back (a run where it did is
not comparable). The top centre is over the world (sky), so the benchmark
keeps paying the pick, as live play does with the cursor over the world.

**Result with the cursor held (6 runs, 14:59-15:10): average 13.19-13.33 ms,
cv 0.44% (0.41% without the first run; target < 3%, was 4.06%)**, p99
24.7-25.2 ms, `wfPick` 0.78-0.79 ms in every run, cursor put back in 0 frames,
no crash. The three slowest frames are unchanged (77-79 ms at 1312.26 s).

**With `gcdefer_group` (6 runs, 15:33-15:49): max frame 44.8-47.8 ms (was
72-84 ms), no collection inside the window, average 13.22-13.33 ms (cv
0.30%), p99 24.7-25.9 ms.** The slowest frame is now the inspect UI load at
1258.42 s, then the gear swap at 1315.13 s.

The pick itself is a live cost worth a look: 0.85 ms of a 13 ms raid frame,
every frame the cursor is over the world (more over a crowd). Doing it at a
lower rate, or only when the cursor or the camera moved, is a candidate
optimization (it feeds mouseover, the cursor shape and SuperWoW / addons'
mouseover units: to check what depends on it being per frame).

**Built: `mousepick_ms`** (0.9.65, default 50 since the release, was 0 = off; `perf_mousepick.cpp`,
`mousepick_core.h`). Only the per-frame call (0x48184A, redirected) gives the
previous answer again while the cursor has not moved, no mouse button is down,
the previous pick is younger than `mousepick_ms` and the object it found still
exists; the other caller (0x481F00, a pick kept at frame +0x358) always picks.
The answer is the client's own (its 48-byte result and return value), so the
cursor shape, the mouseover unit and ground targeting are what the last real
pick gave. `wfPick` bytes = picks answered again. Live: `DucielPerf_MousePick(ms)`
(0-500; returns ms, picks done, picks reused). Expected at 50 ms in the replay:
about a third of the picks, `wfPick` ~0.8 -> ~0.25 ms. To check in game: units
under a still cursor while they or the camera move (mouseover, tooltip, cursor
shape), clicks on moving units, ground-targeted spells (Blizzard, Flamestrike,
Consecration's circle under a still cursor).

**Measured, `mousepick_ms=50`, 6 runs 16:18-16:29 vs the 6 runs of 15:33-15:49
(`gcdefer_group`, same build otherwise): `wfPick` 0.78 -> 0.18-0.19 ms,
`uiUpdate` 2.25 -> 1.59-1.65 ms, average frame 13.27 -> 12.88 ms (-0.39 ms,
-2.9%; runs 2-6, cv 0.37%), p99 24.1-25.1 ms, cursor put back in 0 frames.** In-game check (27 Nov, normal play with
`mousepick_ms=50`): mouseover, tooltip, cursor shape, clicks on moving units and
ground-targeted spells looked right. Still off by default: P20 decides the
defaults of the 0.9.65 features.

**Crash, 14:18:32 (1 of 23 runs, during the catch-up, before the window).**
Access violation in DXVK (`d3d9.dll` -> `ucrtbase` memcpy from address 0)
under the client's text batch draw (0x5C1EF0 -> 0x5C8F40), called from
uimerge's replacement of the UI batch draw 0x76FB00. uimerge is installed even
with `uimerge=0` and then draws entry by entry; it calls 0x5C1EF0 exactly as
the client does (after the state pop, ECX = the batch's strings), so it is not
shown to be the cause. If it comes back: run with `uimerge=-1` (not installed)
to rule it in or out. Error log: `Errors\2026-11-27 14.18.32 Crash.txt`.

(Before these runs:) **The run-to-run swing is CGWorldFrame's own per-frame update, not the cursor.**
13 runs have `uiUpdate` 2.1-2.4 ms, 5 have 1.41-1.49 ms. The difference is in
the frame-class update of the WorldFrame (0x481790, outside its OnUpdate
script): **0.85 ms in the high runs, 0.07 ms in the low ones**; everything else
moves by less than 0.05 ms (pfUI +0.03, OnUpdate scripts +0.03, packets +0.05).
The cursor hypothesis below is wrong: a run with the cursor parked at the top
centre for the whole window (13:52) is high, and the cursor position does not
sort the runs. 0x481790 runs, after its OnUpdate script, a mouse pick (only
with the cursor over the world) and then a fixed chain of calls (0x4B1060,
0x5143E0/0x5143F0, 0x493230, 0x492130, 0x4923B0, 0x4ADE60, 0x4AA090): one of
them costs 0.8 ms per frame in some game processes and not in others. The
build after these runs times each call (`wf*` counters); the next runs name it.

**The spikes are in the recording and the same every run** (the three slowest
frames of all 18 runs are at 1312.26, 1258.42 and 1315.13 s, within 20 ms):

| Frame | Time | What | Fix |
|---|---|---|---|
| 1312.26 s | 72-84 ms | A full Lua garbage collection, 65-71 ms, ~34 MB freed, run from inside `WorldFrame:OnUpdate`'s script (the allocation that crossed the threshold). A third of its samples are inside ClassicAPI.dll (its frames under the collector), 14% freeing memory. gcdefer lets it through here: **the player's own combat flag drops at 1307.16 s while the raid fights on until ~1326.6 s** (the fight mark ends at 1329.6 s, 3 s after the last member), and 5 s later the collection held back since the pull runs. **Fixed: `gcdefer_group=1`** (default): the fight lasts while the player or any party / raid member in range is in combat. | Stock Lua 5.0 collects everything at once. Short term: do not end the deferral on the player's flag alone (the group still in combat), and run the deferred collection at a dead moment (loading screen, release, a pause of 2+ s without combat messages). Long term: the incremental GC of roadmap phase 3. Find what ClassicAPI does under the collector (a finalizer or a free hook: 35% of the samples). |
| 1258.42 s | 42-58 ms | `SMSG_MESSAGECHAT` (an addon message `TW_CHAT_MSG_WHISPER` with `INSTalent` / `INSTransmogs`): OctoTurtleBridge.lua (patch-5.mpq, FrameXML) calls `EnsureInspectUI()`, which **loads Blizzard_InspectUI and Blizzard_TalentUI with `LoadAddOn` in the middle of the fight**: 21 ms, plus 4 ms in ClassicAPI's GlobalCallbackRegistry. | Load both at `PLAYER_ENTERING_WORLD` (during the loading screen), or only when an inspect or talent frame is opened; the message can be kept until then. A Lua change in patch-5. |
| 1315.13 s | 35-40 ms | One `SMSG_COMPRESSED_UPDATE_OBJECT` of 3 value blocks: a raid member changes 6 visible equipment slots at once (a gear set swap: item ids in `PLAYER_VISIBLE_ITEM_*`). The update handler rebuilds that player's model attachments and character textures: 26 ms, almost no Lua. | Engine side: the same in live play. A DucielPerf option could spread a player's appearance rebuild over frames, or delay it for players outside the view; not started. |

Other recurring frames in the top 12 of every run:

- **pfUI's unit frame flusher** (`pfUI\api\unitframes.lua:1759`, an OnUpdate
  that flushes every queued unit frame at once): 11-13 ms in single frames
  (1251, 1285 s) when many raid frames are queued together. Fix in pfUI: a
  per-frame budget (flush N frames, keep the rest for the next frame).
- **`SMSG_GROUP_LIST`** at 1263.0 s: 18 ms for one message (2.4 ms of it pfUI's
  flusher), the client's roster rebuild and the events after it.
- **Object create bursts** (`SMSG_COMPRESSED_UPDATE_OBJECT` of 12-21 blocks,
  10-12 ms each, often two frames in a row, around 1244-1257 s).

The p99 frames (1677 frames of 16 ms or more, 22% of a run, 18.4 ms on
average) are the fight's busy moments, not spikes: per such frame +2.3 ms UI
render, +2.2 ms GPU, +1.1 ms `wrModels`, +0.7 ms `wrM2Animate`, +1.8 ms server
messages (object updates 1.4 ms) and +0.75 ms OnUpdate Lua. In the Lua of
those frames the same handlers come back: ChronicleCompanion's advanced
logging (`core.lua:319`, 1.3-2 ms), **!!PerfLog** (`PerfLog.lua:2289`, 1-2 ms:
a diagnostic addon, off for benchmarks and raids), BigWigs' AceEvent dispatch,
pfUI's unit frames and combat log, PallyPower, Rinse.

Sections 1-6 below were written before these runs.

## 1. What the 11 runs of 27 Nov already show

From `Replays\Results\bench_runs.csv` (03:16-03:39, 6 runs with
`ui_update_ms` > 1 = "high", 5 below = "low"):

| per frame, ms | high (6) | low (5) | difference |
|---|---|---|---|
| `avg_ms` | 10.693 | 9.976 | **+0.717** |
| `ui_update_ms` | 1.457 | 0.772 | **+0.685** |
| `ui_onupdate_ms` (the OnUpdate scripts) | 0.668 | 0.625 | +0.043 |
| `packet_ms` | 0.459 | 0.417 | +0.042 |
| `world_render_ms` | 6.098 | 6.170 | -0.072 |
| p99 / max | 18.89 / 65.5 | 17.52 / 63.7 | +1.4 / +1.8 |

- **The swing is not OnUpdate Lua.** `uiUpdate - uiOnUpdate` is 0.14-0.16 ms in
  every low run and 0.55-1.03 ms in the high ones (not two values: a range).
  `uiOnUpdate` moves by 0.04 ms only. So the extra time is in the part of
  CSimpleTop::OnLayerUpdate (0x765650) that is not a frame's OnUpdate script:
  a frame class's own update (12 classes override the per-frame update, among
  them WorldFrame 0x481790, Minimap 0x4EB040, Model 0x76D7F0, and a
  fade/timer one at 0x7CB950 that looks like the tooltip), frame deletion,
  ClassicAPI's code at the 0x765799 call, or 0x7660D0.
- **It explains all of the excess spread**: `avg_ms - ui_update_ms` has a cv
  of 1.48% over the 11 runs; within each group `avg_ms` has a cv of 1.9-2.0%.
  Remove the swing and the benchmark is already under the 3% target.
- High runs also have a little more OnUpdate script time and packet time
  (+0.04 ms each): extra Lua in handlers of server messages and in OnUpdate,
  as when a unit tooltip is shown (UNIT_* events for "mouseover", the
  tooltip's and the unit frame addons' hooks).
- `scripttime` was on, but its tallies were never written: the benchmark ends
  the process (`netplay_exit=1`) and `ducielperf.log` is rewritten each
  session, so there was no per-addon data per run. Now there is (below).

**Working hypothesis for the swing: the mouse cursor** (ruled out by the runs of
13:06-13:56, section 0). Nothing in the replay
moves it, and between runs it is wherever it was left at login (where the
Enter World button was clicked, or anywhere if the mouse was touched). Over
the 3D world it picks units every frame (world mouseover in WorldFrame's
update, a unit tooltip rebuilt and faded, UPDATE_MOUSEOVER_UNIT and UNIT_*
"mouseover" events); over an action button it shows that button's tooltip;
over empty sky it does almost nothing. That gives a per-run amount that is
continuous, not two fixed values, and touches OnUpdate and packet time a
little, as measured. Not proven: the next runs (with the class split and the
cursor position in the summary) settle it.

## 2. What the benchmark reports now (0.9.65, this branch)

All in `Replays\Results\bench_<date>.txt` after the existing counter table,
and one line per value in **`Replays\Results\bench_parts.csv`** (new, long
format: `date,file,kind,name,ms_per_frame,calls_per_frame`, kinds `counter`,
`addon`, `uiclass`, `spike`, `slow_ms`), so runs compare in one query.

1. **`uiUpdate` split** (new counters, framestats, with `wr_counters` on):
   `uiUpdLayout1` (0x7656BA, first resize-pending pass), `uiUpdTail`
   (0x765799: ClassicAPI redirects this call to its own code, which is timed
   through), `uiUpdFinal` (0x7660D0 at 0x7657BE), `uiUpdLoop` (derived: the
   rest = frames destroyed + every frame's OnLayerUpdate), and
   `uiClassUpdate`: the 12 frame classes' own OnLayerUpdate overrides
   (prologue detours, byte-checked like the other UI hooks), outermost,
   with per-class time, calls and the OnUpdate script part inside each.
2. **Script time by addon over the window** (`scripttime`, every frame script,
   exclusive), ms and runs per frame: the per-run, per-addon answer to "which
   addon". Also per addon inside the spike frames.
3. **The cursor** in the game window at the window's start and end.
4. **Frames of `netplay_spike_ms` (16) or more**: how many, and per counter the
   mean in those frames vs the mean of all frames (what a spike frame has
   more of), the server messages in them by opcode (ms and messages per such
   frame, longest single one).
5. **The `netplay_slow_n` (12) slowest frames in full**: time, the recording
   time and window offset, frame index, messages fed; every counter of 0.3 ms
   or more (with models / textures / GC / M2 counts); the opcodes fed at that
   frame's end and at the frame before (a message's handlers run in the frame
   it is fed, its consequences often in the next one); and the frame's slowest
   scripts (exclusive ms, runs, addon, file:line).
6. **Watchdog reports of frames of `netplay_wd_ms` (45) or more** in
   `Logs\ducielperf_freezes.log`, in the usual format (main thread time by
   category, EIP, callers on the stack, Lua lines, other threads) with a line
   giving the recording time and window frame. During the window the
   watchdog polls every ms and samples every `netplay_wd_sample_ms` (2) from
   half the threshold, so the 62-68 ms frame gets ~20 samples: this is what
   names "first-time M2 setup" or a specific engine function when no counter
   does. The sampling only runs in frames already past 22 ms (~0.2% of
   frames) and pauses the main thread ~0.1 ms per sample: it lengthens those
   frames a little, not the average.

New settings (`ducielperf.cfg`): `netplay_slow_n=12` (0-32),
`netplay_spike_ms=16`, `netplay_wd_ms=45` (0: no reports; needs `watchdog=1`),
`netplay_wd_sample_ms=2`, `netplay_cursor=1` (below).

## 3. Making the benchmark deterministic

`netplay_cursor=1` (default): when the catch-up ends and the 5 s preroll
starts, the cursor is put at the top centre of the game window (2 px down:
sky or far terrain in a raid, no unit, rarely a UI frame). The replay is the
same every run, so the same cursor point gives the same mouseover sequence
every run; the summary says where the cursor was at the window's start and
end (if it moved, the mouse was touched: discard that run).

If the next runs show the swing is in a class that does not depend on the
cursor (e.g. a Model frame or ClassicAPI's tail), the fix is chosen from that
number instead: the per-class and per-addon lines name it.

Expected result, if the hypothesis holds: every run in the low mode, cv of
`avg_ms` around 1.5-2% (the 1.48% above), and a benchmark a little faster than
live play over the world with the cursor on units (see section 5).

## 4. The spikes: what to look for, and the fix for each class

The 62-68 ms frame comes back at the same place every run, so it is in the
recording, not in the replaying client. Classes, the line of the report that
identifies each, and the fix to propose:

| Class | Identified by | Fix |
|---|---|---|
| Object creates (players, pets, adds, corpses entering range) | `packet` large; `SMSG_UPDATE_OBJECT` / `SMSG_COMPRESSED_UPDATE_OBJECT` in the slow frame's messages; `modelOpen`/`modelProcess` calls | The create handler builds the unit and its model at once. A per-frame budget for model instantiation of units out of view (queue, create the next frame) is a client-side fix; inflate is only part of it (P13 stays parked unless `decompress` shows). |
| First-time model / texture setup | `modelProcess`, `textureLoad` / `textureDone` with bytes; watchdog EIP in 0x71D640 (processLoadedModelData), skin / batch setup, `d3d9.dll` (texture create, shader compile) | Each benchmark run is a new process, so every model and texture is new to it: these spikes are real at the first sight of a model in a session (a boss phase, a spell effect). A prewarm at the world entry (load the instance's boss / add / spell models once, invisible) or a time-sliced processLoadedModelData. DXVK shader compiles: the state cache (`dxvk.conf`, docs/measuring.md). |
| Addon Lua in event handlers | slow frame's scripts (addon, file:line), `packet` time with few messages | Fix in that addon (BigWigs bar creation, pfUI raid frame rebuilds, RollFor / PallyPower / ShaguDPS parsing); P14 coalescing (UNIT_AURA, UNIT_HEALTH bursts) or P15 C APIs when it is text parsing or tooltip scans. |
| Lua garbage collection | `gc` in the counters (bytes freed) | `gcdefer` already defers; a collection in the window means the heap grew past `gcdefer_mb`: raise it for raids, or the incremental GC of P11/roadmap phase 3. |
| UI layout / batch rebuilds | `uiLayout`, `uiResize` calls, `uiBatch` | layoutqueue is on; `uimerge` (off) removes most UI draw calls; incremental batch rebuild was a no-go (P8). |
| World streaming | `wmAreas`, `wmChunkCreate`, `wmAreaWait` | Not expected inside a raid instance. |

p99 frames (~18 ms) are 1% of the frames: section 4 of the report compares
them as a group with all frames. A p99 that sits above the average by
`wrModels` / `wrM2Animate` is the raid's normal heavy frames (more models in
view), not spikes, and belongs to P18 / P12.

## 5. Where the replay differs from live play

Could **hide** spikes (live is worse):

- **Target and raid frames: fixed in this branch** (docs/netreplay.md, "Names,
  target and clock"). Before it, the 27 Nov runs had no target and **no raid
  frames** (the members had no names in the replaying client): their health,
  power and aura updates, the biggest part of a raid's UI work, were missing.
  Those runs are not comparable with runs of this build: expect a higher
  average and `uiUpdate` / `packet` time.
- **No mouseover** (with `netplay_cursor=1`): no world unit picking under the
  cursor, no unit tooltip, no UPDATE_MOUSEOVER_UNIT. Live play has them most of
  the time. This is the trade made for determinism; with the cursor over the
  crowd the measured cost was up to ~0.7-0.9 ms per frame.
- **No input and no own casts on the client side.** Sends are blocked: no
  cast bar start from a key press, no client-side GCD, no UI_ERROR_MESSAGE,
  no action button feedback; the player's spells appear only through the
  server's SPELL_START / SPELL_GO / cooldown messages that were recorded.
- **Camera.** Only position and facing follow the recording; pitch and zoom are
  the replaying client's and the camera never turns on its own. Live, turning
  brings models and textures into view and makes them animate (m2animlod,
  frustum), which a still camera does not.
- **Warm caches.** OS file cache and WDB are warm after run 1, so loads cost
  decode and setup, not disk reads. Queries are answered from WDB.
- **Smaller Lua heap.** Each run starts from a fresh login; a live raid after
  hours has a bigger heap and more garbage, so GC is rarer in the replay
  (`gc` 0.006 ms per frame).
- **No addon messages sent.** CHAT_MSG_ADDON from others is replayed, but the
  addons' own sends are dropped, so nothing comes back from them.

Could **create** spikes or noise (the replay is worse):

- **The save state at the window start.** Every object of the world is created
  in one go 5 s before the window (preroll). Model and texture loads that take
  longer than the preroll land in the window's first seconds. The slow-frame
  list gives the window offset: spikes clustered at +0-5 s mean the preroll is
  too short (`netplay_preroll_s=10`).
- **Packets fed at SceneEnd.** The replay feeds at the end of a frame (the
  netrec hook before the client's SceneEnd), live messages are handled where
  the client polls the network; the work is in the same frame count but at a
  different place in it.
- **Every run is a cold process.** First-time model, texture and shader setup
  happen in every run (in live play once per session). They are real costs,
  but a live session that has already seen the fight has fewer.
- **The replaying character's own state** (bags, auras of the logged-in
  character when it is not the recorded one) is not the recorded player's.

## 6. Next runs

1. Copy `build\ducielperf.dll` to `D:\OctoWoW\dll\` (game closed).
2. `ducielperf.cfg`: keep `framestats=1`, `wr_counters=1`, `scripttime=1`,
   `watchdog=1`. To test the hypothesis first, run **6 runs with
   `netplay_cursor=0`**, moving the cursor before each login to a different
   place (over the world, over the action bar, over the sky), then **6 runs
   with `netplay_cursor=1`** (DucielReplay *Benchmark*, runs 6, first run
   discarded).
3. Then:

```powershell
$p = Import-Csv D:\OctoWoW\Replays\Results\bench_parts.csv
$p | Where-Object { $_.kind -in 'uiclass','addon' -or $_.name -like 'uiUpd*' } | Group-Object kind,name |
  ForEach-Object { $v = $_.Group | ForEach-Object { [double]$_.ms_per_frame }
    [pscustomobject]@{ name = $_.Name; min = ($v | Measure-Object -Minimum).Minimum; max = ($v | Measure-Object -Maximum).Maximum } } |
  Where-Object { $_.max - $_.min -gt 0.05 } | Sort-Object { $_.max - $_.min } -Descending
```

   lists what moves between runs by more than 0.05 ms (the culprit is at the
   top), and `bench_<date>.txt`'s "slowest frames" and the freezes log's
   `netplay:` reports name the 62-68 ms frame.
