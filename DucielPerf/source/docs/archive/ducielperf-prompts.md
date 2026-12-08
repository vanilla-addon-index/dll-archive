# Prompts, one conversation each

Each prompt is self-contained. Order and dependencies are at the end.
Status reviews (just below, newest first: 2 Dec, two of 1 Dec, 30 Nov, then three of
27 Nov) change the plan: read them before starting a prompt. P9, P12, P13
and P16 have revised versions, P18-P28 are new (at the end), P14 and P17
have notes.

## Status, 2 Dec 2026 (main = 35b9915)

| Item | State |
|---|---|
| Bench GC fix | **merged 1 Dec** (9a73c4f): 400 MB Lua heap ceiling for `gcdefer` / `gcload`, one collection between in-session benchmark runs |
| P14 event dispatch | **merged 1 Dec** (a91b3c4), all off by default (see the 1 Dec evening table) |
| DucielReplay auto-record | **merged 2 Dec** (35b9915): records raids and dungeons by itself (two checkboxes) |
| P28 pfUI | **measured, not committed**: the pfUI edits are in D:\OctoWoW\Interface\AddOns\pfUI (marked `(Duciel)`); the worktree D:\ducielperf-p28 (`feat/p28-pfui-ab`) holds, uncommitted, the `pfui_ab` setting (bits for the A/B, default 31) and the note for pfUI's author (docs/pfui-p28-note.md / .html). Results: animation groups -0.33 ms a frame (-4.7%, ClassicAPI region lookups 3,700 -> 0); boss frames -11 ms at the pull; inspect / talent skins -3.8 ms in the mid-fight load frame; updatenotify ~2 ms a second; flusher worst frame 6-12 -> 2 ms |
| Reports (old step 5) | **a side project**, outside this plan: the owner of ClassicAPI, nampower and UnitXP_SP3 is no longer reachable. The texts stay in hook-map section 7 and luavm-callpath section 5 |

**Left before the v1.0 review:**

1. Finish P28 in its own worktree: commit the `pfui_ab` setting and the
   note, merge into main, remove the worktree. Keep a copy of the edited
   pfUI somewhere tracked (a git repo or a dated archive): today the
   `(Duciel)` edits exist only in the game folder.
2. The defaults for v1.0 (part of the review): `shadow_particlefill`
   (-0.05 ms, byte-identical) and `fxcache` (-0.1 ms) passed their A/B and
   can go on; `coalesce_*` showed no gain (under 0.05 merges a frame) and
   stays off; `luavm` stays off.

P15, P11 and the P22 follow-up are optional (only for a measured hot spot);
P13, P16, P25 stay parked; P21 stays last, with the server team.

## Status, 1 Dec 2026 evening (main = 8afdb10)

| Item | State |
|---|---|
| P10 Lua VM | **done, merged** (8afdb10). `luavm` / `luahget` (off): the interpreter runs 2x faster on interpreter-bound code (1.46x geometric mean in game), but play shows no gain (docs/luavm.md section 9). The call-path follow-up (docs/luavm-callpath.md) found the real cost: ClassicAPI's script profiler (CVar `scriptProfile` 1) hooks every call and return, about 200 ns each. With `scriptProfile 0`, in the same hour: avg frame -2.8% (7.31 -> 7.10 ms), p99 -10%, script time -28%. DucielPerf now warns at login when it is on, and benchmark reports carry a `Lua hook:` line |
| Bench GC fix | **in progress, uncommitted** on `fix/bench-gc-memory` in D:\ducielperf: in one-session runs the replayed fight never ends, so `gcdefer` never collected and the Lua heap grew toward the 500 MB limit run after run. Fix: one full collection between runs |
| P14 event dispatch | **merged 1 Dec** (all off by default). `/dperf events` checked in game (solo). Found with it: hidden Turtle / Blizzard frames got every `UNIT_MANA` (~51 frames a signal); `hiddenunitevents` now mutes their power events where `IsEventRegistered` (ClassicAPI) reports them: 1 frame a signal. `coalesce_health` A/B in the raid replay (30 Nov, before the GC fix): no change, under 0.05 merges a frame. `coalesce_*` not checked in play |
| P28 pfUI | not started (pfUI has only the on-demand frame changes of 23-26 Nov) |
| Worktrees | the six merged ones removed (callpath, luavm, m2threads, p18, p22, p26) with their local branches; the branches stay on octowow |

**Not only reports are left.** Three pieces of work remain in the DLL or
pfUI: the bench GC fix, P14 in game, and P28. After them come a release
and then the reports.

**New baseline:** about 7.1 ms average frame on the raid replay with
`scriptProfile 0` (it was 8.35 ms in the 0.9.66 runs, which had
profiling on). Compare only runs with the same `Lua hook:` line.

## Status, 1 Dec 2026 (main = 2d7b26d, v0.9.68)

| Item | State |
|---|---|
| P27 world replays, 0.9.68 | **done**: checked in game and released (v0.9.68), with Leave fixes and Escape stopping a benchmark |
| P23 particles, ground effects | **done, merged 1 Dec** (e2fa44a). `shadow_particlefill` (SSE2 port, byte-identical) -0.05 ms a frame (-0.16 in busy frames); `fxcache` -0.1 ms; effects on the workers assessed, not built (~0.2 ms at most). Both off by default |
| P26 ClassicAPI, UnitXP | **done, merged 1 Dec** (5e96c86, branch bc5edf8), docs/hook-map.md section 7. Read-only counters (`capi_count`, `capi_cbtime`, `capi_dump`, `netplay_modsample`), all off |
| P14 event dispatch | **built, not run in game, not merged**: branch `feat/p14-event-coalesce` (pushed). `/dperf events`, `coalesce_aura` / `_health` / `_power` / `_bags` (off); unit-filtered registration already exists in ClassicAPI and pfUI uses it. The 27 Nov targets (pfUI flusher budget, `SPELL_GO` split) still open |
| P10 Lua VM | not started |
| P21 asset report | **last** (needs the server team to make the changes; no patch files kept by us) |

**What P26 found:** DucielPerf can fix none of the three DLL costs safely,
but most of the largest is **pfUI's** doing:

| Cost (raid replay) | Fix | By |
|---|---|---|
| ClassicAPI looks up every region of every shown frame each frame (~4,850 lookups, 99% misses): ~0.6 ms/frame, because pfUI gives animation groups to FontStrings / Textures (hit indicator of every unit frame, action buttons...) | own them by a small Frame instead (pfUI already does so for its glow): up to ~0.4 ms/frame | pfUI change (P28); report to ClassicAPI's author (text in hook-map 7.1) |
| ClassicAPI's owner map under the GC and on every create | memory accounting by size / on demand | ClassicAPI's author |
| pfUI boss frames built at the pull: 16-18 ms spike | build at instance entry | pfUI change (P28) |
| pfUI skins of the inspect / talent UI at their mid-fight `LoadAddOn`: 4-5 ms | skin at first show (P21 removes the load itself) | pfUI change (P28) |
| pfUI totems module on a paladin: 1.3-3 ms per roster / spell change | turn the module off | player setting |
| `CHAT_MSG_ADDON` through pfUI's registry for a prefix check: 3.3 ms/s | plain frame for `updatenotify` | pfUI change (P28) |
| UnitXP_SP3: client math moved into UnitXP, ~16 ms/s | nothing needed (replaced work) | UnitXP's author, optional |

So the next gains are mostly **pfUI changes**, plus P14's flusher budget,
which is also pfUI's. They are new P28, which applies only if you keep a
modified pfUI (the "(Duciel)" change noted in hook-map 7.2 says you do);
otherwise they become a report for pfUI's author, like P21 for the server.

## Status, 30 Nov 2026 (main = 58b8aa2, DP_VERSION 0.9.67)

| Item | State |
|---|---|
| P24 release 0.9.66 | **done** (v0.9.66: `visibleitem_skipui` on, `m2anim_threads` 3, both checked in game) |
| P17 hook map | **done** (docs/hook-map.md, `/dperf hooks`, `/dperf modsample`, run in game 28 Nov). The spike items of its 27 Nov note (`GlobalCallbackRegistry.lua:25`, ClassicAPI under the GC) were not covered: moved to P26 |
| 0.9.67 | released: `texguard` (large texture crash), `vamp_hide`, the P17 commands |
| World replays 0.9.68 | built and unit-tested (Leave, `netplay_session` A/B, Benchmark starts at once, loot windows, controlled units); **not checked in game, not released**: P27 |
| P25 bridge | parked (not performance) |
| Left | P21, P14, P10, new P26 and P27 (P23 done 30 Nov evening, branch `feat/p23-particles`); P15 / P11 only if measured |

**What P17 found that changes the order:** in a 37-player BWL raid
**ClassicAPI takes 87 ms of every second of the main thread (8.7%)**, most
of it one loop (ClassicAPI.dll+0x108880: its animation-group update, every
frame, over a list at frame `+0x1B8`), and **UnitXP_SP3 takes 25-32 ms/s**
of its own code (up to 86 ms/s with the client code it calls in a city).
At 120 fps that is ~0.7 ms and ~0.25-0.7 ms per frame: each larger than
P23's 0.3-0.5 ms and as large as the whole Lua of P10. Neither is
DucielPerf code, so the work is: measure, find what can be switched off
or done by DucielPerf safely, and give their authors the numbers (P26).

## Status after P12, P18 and P22, 27 Nov 2026 night (main = 2e265bc)

| Prompt | State | Result |
|---|---|---|
| P12 Parallel animation | merged, default off (`m2anim_threads`, docs/m2-animlod.md) | 3 workers: `wrM2Animate` -0.12 ms (-10.7%), bit-exact checks. Main-thread bones now 0.17 ms: **nothing left for P9** |
| P18 `wrModels` | merged as measuring only (`wr_m2`, docs/m2-draw.md) | no lever in the P18 list is worth more than ~0.15 ms (the client already filters states, merges batches, caches the sort). What is left: particle vertices 0x7B3A10 ~0.38 ms, ground effects 0x6D7480 ~0.26 ms, type 5 callbacks ~0.18 ms: new P23 |
| P22 Appearance and creates | merged, default off (`visibleitem_skipui`, docs/appearance.md) | the gear swap spike was the *local* inventory refresh run for other players' gear (24 of 24.4 ms); skipped: 33.6 ms -> ~9-10 ms. Creates negligible. `SMSG_GROUP_LIST` = addon handlers 7.2 ms + roster rebuild 5.5 ms, left open. scripttime now also times scripts without arguments. **In-game visual check to do** |

**Baseline now** (0.9.65 defaults + `m2anim_threads=3`, `visibleitem_skipui=0`,
12 runs 22:08-22:48): average **8.35 ms** (120 fps, was 12.8 before 0.9.65),
p99 ~18 ms, max 41-46 ms, frames of 16 ms or more **1.5%** (was 18%).

| Part | ms/frame |
|---|---|
| `worldRender` | 4.14 (`wrModels` 1.92, `wrM2Animate` 1.00 of which effects 0.42, doodads 0.28) |
| `uiUpdate` | 1.38 (Lua 0.96: Blizzard UI 0.28, pfUI 0.26, the rest < 0.1 each) |
| `uiDraw` | 0.95 (uimerge on: 266 quads, was 2,774) |
| `worldUpdate` | 0.66 (`wuMap` 0.38) |
| `packet` | 0.46 |
| `present` | 0.44 |
| `gpuFrame` | 3.26 |

**The average has no big item left**: the largest single lever found is
~0.3 ms (4%). **The slow frames are now almost all addon Lua inside
message handlers** (in the 16 ms+ frames `packet` is +5.2 ms and OnUpdate
Lua +1.9 ms over the average). The 12 slowest frames of the last run:

| ms | What | Fix |
|---|---|---|
| ~29 | OctoTurtleBridge.lua:83 `LoadAddOn` of the inspect / talent UI (19.5 ms) + ClassicAPI GlobalCallbackRegistry (4.3 ms) | P21 (patch-5), P17 |
| ~27 | gear swap: local inventory refresh (`apItemUi` 25 ms) | `visibleitem_skipui=1` after its in-game check |
| ~20 | ClassicAPI GlobalCallbackRegistry.lua:25, 15.9 ms in one frame (4 calls) | P17 |
| 13-16 | pfUI unit frame flusher (unitframes.lua:1759, 9-11 ms, twice) | P14 note: a per-frame budget |
| ~16 | `SMSG_GROUP_LIST`: PallyPower 4.6, pfUI unitframes.lua:1449 3.9 (401 runs), Blizzard_RaidUI 3.4, roster rebuild 5.8 | P14 note |
| ~20 | `SMSG_SPELL_GO`, 19.4 ms for 4 messages | not split yet: P14 / P17 |
| 7-14 | single `SMSG_COMPRESSED_UPDATE_OBJECT` messages (several frames) | not split yet (P22 found creates and gear negligible): P22 follow-up |

**What this changes:**

- **P9 is dropped** (0.17 ms of bones left on the main thread). P12 is done.
- **The order turns from engine to Lua.** Next: P17 (ClassicAPI is in three
  of the twelve slowest frames, and under the old GC), P14 revised for the
  Lua of the slow frames, P10 (Lua VM: ~1 ms average and most of the spikes).
- **Two quick wins need only an in-game check**: `visibleitem_skipui=1` and
  `m2anim_threads=3` as defaults. DP_VERSION is still 0.9.65 on main (the
  `wr_m2` commit says 0.9.66, docs/appearance.md says 0.9.67): a release
  0.9.66 with both, like P20.
- **P21 grows in value**: the patch-5 inspect fix is now the slowest frame.
- P23 (particle vertices, ground effects) is the last engine lever on the
  average, ~0.3-0.5 ms together: worth it, but after the Lua work.

## Status after P19, 27 Nov 2026 evening (main = bda3bfe)

| Prompt | State | Result |
|---|---|---|
| P19 Spikes and variance | merged (`docs/bench-spikes.md`) | benchmark cv **4.06% -> 0.30-0.44%** (the swing was the world mouse pick; `netplay_cursor=1` holds the cursor). Slowest frames named, per-addon script time per run. **`gcdefer_group`** (default on): max frame 72-84 -> 45-48 ms. **`mousepick_ms`** (default off): `wfPick` 0.78 -> 0.19 ms, frame -2.9%, in-game check passed. Replay now has names, target and raid frames |
| P20 Release 0.9.65 | **released** (tag v0.9.65): `uimerge`, `chunkcull`, `m2animlod` on, `mousepick_ms` 50; level camera and Elwynn / Tanaris checked for chunkcull (0 misses over 5,750 frames); uimerge shipped on without the -1 / 1 crash A/B (the hook is installed at any setting) | see the note under P20 |

**New baseline** (the replay now feeds raid frames, names and target, so the
numbers are not comparable with the 10.4 ms of the earlier table). 6 runs
16:18-16:29, `m2animlod=1`, `chunkcull=1`, `mousepick_ms=50`, **`uimerge=0`**:
average **12.84 ms** (78 fps), cv 0.37%, p99 24.5 ms, max 47-51 ms.

| Part | ms/frame |
|---|---|
| `worldRender` | 6.57 |
| - `wrModels` | **3.24**, still the largest single item |
| - `wrM2Animate` | **1.98** |
| - `wrDoodads` | 0.30 |
| `uiDraw` (`uiQuads` 2.33 ms, 2,774 quads) | **2.58**, with `uimerge` off |
| `uiUpdate` (OnUpdate Lua 1.13; pfUI 0.38, Blizzard UI 0.31, Chronicle 0.12, PerfLog 0.10, BigWigs 0.09) | 1.63 |
| `worldUpdate` (`wuMap` 0.45, `wuCamera` 0.20) | 0.77 |
| `packet` | 0.73 |
| `gpuFrame` | 6.58 (half the frame; still not the limit) |

**The spikes are now named** (same frames in every run, so they are in the
recording):

| Frame | Cause | Where it gets fixed |
|---|---|---|
| 72-84 ms | full Lua GC after the player's combat flag dropped, group still fighting | **done**: `gcdefer_group` |
| 42-58 ms | OctoTurtleBridge.lua (patch-5) calls `LoadAddOn` for Blizzard_InspectUI and Blizzard_TalentUI on an addon whisper, mid-fight | server team (patch-5 Lua): added to P21 |
| 35-40 ms | a raid member's gear set swap: 6 visible slots, appearance rebuild 26 ms, no Lua | new P22 |
| 10-18 ms | object create bursts (`SMSG_COMPRESSED_UPDATE_OBJECT` of 12-21 blocks), `SMSG_GROUP_LIST`, pfUI's unit frame flusher (11-13 ms) | P22 (creates); pfUI flusher is a pfUI-side budget fix |

The 16 ms+ frames (18% of frames, 18.3 ms average) are the fight's busy
moments, not spikes: +2.4 ms UI render, +2.2 ms GPU, +1.1 ms `wrModels`,
+0.7 ms `wrM2Animate`, +1.8 ms server messages, +0.75 ms Lua.

**What this changes:**

- **P20 is still open** and grew: `mousepick_ms` and `gcdefer_group` are 0.9.65
  features too, and a DXVK crash (1 in 23 runs) was seen under uimerge's
  replacement of the UI batch draw, with `uimerge=0`. Rule it in or out before
  `uimerge` goes on by default.
- **`uimerge` is the cheapest gain left**: `uiDraw` is now 2.58 ms in the raid
  (raid frames are back). Benchmark runs from now on should use the 0.9.65
  defaults, or P18 / P12 gains get measured against a frame that still has
  2.5 ms of UI draw in it.
- **P18 and P12 are confirmed as the next big work**: models are
  3.24 + 1.98 = 5.2 ms of a 12.8 ms frame, more in the busy frames.
- **Lua is ~1.3 ms a frame spread over many addons**, the biggest being pfUI
  (0.38) and the Blizzard UI (0.31). No single addon or event dominates, so
  P10 (faster VM for everyone) beats P14 / P15 (per-addon changes), but both
  are now below P18 / P12 / P22.
- **GC is no longer a spike** in the replay: P11's Lua pool part drops to
  low priority; its allocator measurement stays useful. A third of the old GC
  samples were inside ClassicAPI under the collector: a P17 item.
- **P13 and P16 stay parked**: the packet spikes are handler work (model and
  appearance builds), not inflate; no file I/O in the spikes.
- Benchmark rule: **cursor held** (`netplay_cursor=1`), first run ignored,
  >= 5 runs; a 0.5% change is now measurable.

## Status, 27 Nov 2026 (main = b1b29fa)

| Prompt | State | Result |
|---|---|---|
| P1 OS scheduling | merged, 0.9.64 (`os_*`) | no gain on a non-hybrid Ryzen (VanillaFixes already sets the timer); value is for hybrid Intel CPUs, not measured on one |
| P2 Measuring | merged (`docs/measuring.md`, `docs/wpr`, Tracy build) | the DXVK HUD reading of a raid is not recorded yet |
| P3 Asset audit | merged (`docs/asset-audit.md`) | all 22 player models are OctoWoW HD: +40% animated bones, +40-50% vertices, same draw calls. HD mounts are worse than stock raid bosses (up to 57 emitters, 366 bones) |
| P4 Replay benchmark | merged (`docs/netreplay.md`) | works on a 40-man BWL recording; run-to-run sd of the average frame is ~4% (target 3%) because `uiUpdate` swings between 0.74 and 1.70 ms (an addon) |
| P5 Shadow calls | merged (`docs/shadowcall.md`) | FPU control word 0x027F (53-bit), demo 7005/7005 bit-exact |
| P6 Chunk cull | merged, default off (`chunkcull`) | Stormwind far clip 2200: `wmPass3` 2.94 -> 0.88 ms, checks clean; level camera and other zones not tried |
| P7 Animation LOD | merged, default off (`m2animlod`) | raid -4.5% of `wrM2Animate` (1.94 -> 1.85 ms), Orgrimmar -13%. **The client already animates half the root models on a job thread** (0x706CD0). WMO prop filter tried and rejected |
| P8 UI draw merge | merged, default off (`uimerge`) | UI draw calls -84-88%, `uiDraw` -0.65 ms, picture identical. Part 2 (incremental rebuild) no-go |

**Where a raid frame goes now** (replay benchmark, BWL 103 s window, 11 runs,
27 Nov, `m2animlod` on, `uimerge` off, uncapped): average 10.4 ms (96 fps),
p99 ~18 ms, **max 62-68 ms in every run** (the same spot each time).

| Part | ms/frame |
|---|---|
| `worldRender` | 6.0 |
| - `wrModels` (M2 draw passes) | **3.0**, the largest single item |
| - `wrM2Animate` | 1.8 |
| - `worldUpdate` (chunk loop etc.) | 0.65 |
| `uiDraw` | 1.6 (0.65 of it is what `uimerge` removes) |
| `uiUpdate` (`uiOnUpdate` 0.65: Lua) | 0.7-1.7, bimodal between runs |
| `packet` (handlers and their Lua) | 0.42 |
| `present` | 0.18 |
| `gpuFrame` | 4.8 (the GPU is not the limit) |

**What this changes:**

- The average raid frame is no longer the main problem (96 fps); the
  **spikes** are (p99 18 ms, a 62-68 ms frame that comes back in every run,
  and the live freezes in `docs/freeze-triage.md`). The replay makes them
  reproducible: new P19.
- **`wrModels` (3.0 ms) was not covered by any prompt**: new P18.
- **P12 got cheaper and safer, P9 got smaller.** The client already runs
  bones for half the roots on a job thread, so the per-root bone path is
  proven thread-safe; extending that job to N threads is mostly plumbing.
  The bones left on the main thread are only ~0.45-0.57 ms, so a SIMD
  rewrite (P9) can save ~0.3 ms at most: do P12 first, P9 only if needed.
- **P13 and P16 are parked.** `packet` is 0.42 ms on average (inflate is a
  part of that) and file reads are ~0 in a raid; they come back only if P19
  finds packets or file I/O in the spikes.
- The three merged gains are **off by default** and not released (DP_VERSION
  is still 0.9.64): new P20 decides defaults and ships them.
- Mounts and HD player models are an **asset** problem the server team can
  fix: new P21 (a report for them, no code).
- Local `master` in `D:\ducielperf` is behind `main` (446f318) and has
  uncommitted work (netrec, scripts, settings, framestats): bring it up to
  date before starting new branches from it.

---

## P1. OS scheduling (§4.8)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.8 first. master has uncommitted work of mine: work on a new branch, leave those files alone, don't push without asking. Every change behind a ducielperf.cfg key with a log line or frame counter showing it applied; ./build.sh and tests/run_tests.sh must pass.

Task: add an "ossched" module applied at DLL start: (1) put the main thread on performance cores on hybrid CPUs (GetSystemCpuSetInformation efficiency class + SetThreadSelectedCpuSets; no-op on non-hybrid CPUs), (2) opt the process and main thread out of power throttling / EcoQoS (SetProcessInformation / SetThreadInformation, including PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION), (3) timeBeginPeriod(1), (4) optional MMCSS "Games" on the main thread, (5) optional working-set floor via SetProcessWorkingSetSizeEx. One cfg key per item, each logged to Logs\ducielperf.log with the CPU topology found. Check first what VanillaFixes already does (timers, affinity) so nothing is applied twice. Then give me an in-game A/B test plan (same spot, /dperf wr 5, each key on/off).
```

## P2. Measurement setup: DXVK HUD, WPR, Tracy (§4.5, §5.2, §5.3)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW, DXVK 2.7.1 gplasync as d3d9.dll). Read docs/wow-1.12-performance-horizons.md §4.5 and §5 first. master has uncommitted work of mine: new branch, leave those files alone, don't push without asking.

Task, in three parts: (1) Write docs/measuring.md: how to read draw calls, submissions, pipelines and memory with DXVK_HUD for this install, plus the dxvk.conf options worth testing (d3d9.maxFrameLatency, d3d9.maxFrameRate vs the client limiter, 32-bit memory options of this DXVK version: check its README/source, don't guess); (2) a Windows Performance Recorder profile and a short WPA how-to to see the main thread, DXVK CS thread, loader and other DLLs on one timeline (context switches, CPU placement, page faults); (3) evaluate adding Tracy (32-bit client) driven by the existing framestats/sitetimer hooks behind a cfg key, off by default: build it if it fits the Zig build cleanly, otherwise write down why not. Also recommend shadowLOD 0 in the README with the measured Stormwind numbers from docs/world-render-analysis.md.
```

## P3. Asset audit scanner (§4.6)

```
Project: D:\ducielperf (DucielPerf, WoW 1.12.1 client in D:\OctoWoW, MPQs in D:\OctoWoW\Data). Read docs/wow-1.12-performance-horizons.md §4.6 and tools/mpqcat first. Work on a new branch; master has uncommitted work of mine, leave it alone; don't push without asking.

Task: build an offline tool (tools/assetaudit, C++ with the repo's Zig, reusing mpqcat's MPQ reader) that resolves the final version of every M2 across the patch chain (patch-O, patch-5..1, patch.MPQ, base archives) and ranks them by per-frame cost drivers: bone count, animated bones, render batches (submeshes x textures), particle emitters, ribbon emitters, vertex count, plus texture sizes and whether BLPs have mipmaps. Flag which archive each comes from (OctoWoW HD patches vs stock). Output a CSV and a short report docs/asset-audit.md with the top 50, grouped by player models, armour/weapons, spell effects, creatures/bosses, doodads. The M2 format is the 1.12 (version 256) one; verify header offsets on known files before trusting the parser.
```

## P4. Packet record and replay benchmark (§5.1)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §5.1, docs/freeze-triage.md and the per-opcode packet counter code (NetClient::ProcessMessage 0x537AA0) first. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Goal: a deterministic, repeatable raid benchmark. Phase 1: a "netrec" cfg key that logs every world packet reaching the handler (time, opcode, decrypted payload) plus the player's position/target per frame to Logs\netrec_<date>.bin, cheap enough for a 40-man raid. Phase 2: a "netplay" mode that, once in world (on any character, standing somewhere), stops processing live packets for the world and feeds the recorded ones to the handlers at their recorded times, with the camera following the recorded player position, then writes the /dperf wr and frame-time summary. Find out first what breaks (GUID collisions with the live player, object manager state, packets the client answers) and propose the smallest design that gives a stable 2-5 minute fight replay; prototype it, measure run-to-run variance (target < 3% on average frame time). Do not send anything recorded back to the server.
```

## P5. Differential testing harness (§4.2, §5.4)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.2 and §5.4 first. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Task: a reusable "shadow call" facility for replacing client functions safely. Given a hooked function, original trampoline and a replacement, in a "diffcheck" mode it runs both on the same inputs every Nth call (copying the inputs/outputs the function touches, declared per function), compares outputs bit-exact or within a per-field epsilon, counts mismatches and logs the first few with inputs to Logs\ducielperf_diff.log. Zero cost when off. Also find the FPU control word the client runs with (x87 precision under D3D9/DXVK) and document what that means for comparing x87 vs SSE results. Ship it with one trivial demo target and host-side tests.
```

## P6. Terrain chunk loop limited to the view (§4.1a)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.1a, docs/world-render-analysis.md (0.9.19/0.9.20 sections, wmPass3 0x6984F0, per-chunk 0x6AFAD0) and docs/far-clip.md (chunkthrottle, wmosort) first. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Goal: far clip 2200 for about the cost of far clip 1000. wmPass3 visits all 139x139 chunks of the far-clip square every frame (3.7 ms measured in Stormwind). Read 0x6AFAD0 fully and split what it does for rendering (distance, frustum, LOD, bucketing) from lifetime bookkeeping (streaming timestamps, unload timers). Then: render work only for chunks in the frustum footprint (or at least the circle), lifetime work on a slow sweep, and a per-frame "already bucketed" stamp for WMOs referenced by many chunks (58,703 refs a frame). Behind a cfg key, with counters for chunks visited / skipped, and the wr counters to compare. Explain any visual risk (popping, chunks missing a bucket) and how it was ruled out.
```

## P7. M2 off-screen skip and animation LOD (§4.1b)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.1b and docs/world-render-analysis.md (M2 scene: advance 0x7074B0 / per model 0x719370, animate 0x707680 / per model 0x714260, 0x718960, 0x7192B0; the unbuilt m2animlod section) first. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Goal: cut wrM2Animate (2.5 ms for ~240 models in Stormwind, more in 40-man raids). (1) skip bone animation of models outside the frustum while still advancing their time; (2) animation LOD: beyond configurable distances, bones every 2nd/4th frame; (3) the same for particle/ribbon updates if they are separable. Never skip the player, the target, or models that others attach to without keeping their matrices valid (weapons, spell effects, nameplate anchors, DucielPerf's own world models). Cfg keys, counters (models animated / skipped / LOD'd), and a visual checklist for in-game testing (mounts, attached effects, models entering view).
```

## P8. UI quad batching and per-frame dirty range (§4.1c)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.1c and docs/ui-frame-cost-analysis.md (OnLayerRender 0x7657D0, batch rebuild, candidate C) and wiki/UI-layout-queue.md first. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Goal: lower the UI's base render cost and its combat spikes. (1) Merge consecutive batch entries with the same texture, blend mode and shader state into one draw from a dynamic vertex buffer (keep exact draw order); (2) investigate replacing the whole-level batch rebuild (one region changes -> every frame on that strata/level is rebuilt and re-sorted) with an incremental update. Measure with DXVK_HUD draw calls and the uiRender/uiBatch counters, with pfUI and 100 nameplates (the 0.9.4 test case). Behind cfg keys, with a visual check list (alpha, text, minimap, model frames, scroll frames clipping).
```

## P9. SIMD rewrite of hot math (§4.2)

> **27 Nov night: dropped.** After P12 the main thread's bones are 0.17 ms per raid frame. The particle vertex part of the SIMD idea moved to P23.

> **27 Nov: lower priority, do after P12.** Main-thread bones are ~0.45-0.57 ms, effects 0.22, lighting 0.16 (docs/m2-animlod.md): ~0.3 ms to gain at most. When starting it, add: "read docs/m2-animlod.md first; skip the bones if P12 already moved them off the main thread".

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.2 first. Use the differential testing harness if it exists on main (P5); if not, build the minimal version you need. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Finding to build on: the hot engine code is x87 only (0x714260, 0x718960, 0x6AFAD0 have no SSE; SSE exists only around 0x750000-0x75F000 and near 0x71A000). Task: profile which leaf functions under M2 animate (bone matrices, quaternion slerp/interp, keyframe search), culling (AABB/sphere vs frustum) and the chunk update take the time (sampling, not guesses); identify what 0x750000-0x75F000 is (dispatched SIMD library? which paths use it?); then rewrite the top 2-3 leaf functions in C++ with SSE2 (and AVX2 dispatched on CPUID), same struct layouts, verified by the diff harness on real game data. Report per-function speedup and frame-time change. Coordinate with any M2 LOD work (P7) touching the same functions: check the branches first.
```

## P10. Lua VM hot functions recompiled (§4.2)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.2 (Lua VM), the existing Lua work (perf_luacalls, perf_strings, perf_methodcache, luaGC, allocidx, tests/luarun) and the Lua 5.0.3 sources in third_party first. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Goal: a faster Lua interpreter without changing semantics. Step 1: locate luaV_execute, luaH_get/luaH_getstr/luaH_set, luaS_newlstr, luaD_call/precall in WoW.exe and map Blizzard's deviations from stock 5.0 (struct layouts, opcodes, hooks, anything the engine reads directly). Step 2: recompile those from the 5.0.3 source adapted to the client's layouts with modern codegen (computed-goto dispatch where possible) and detour them behind a cfg key. Step 3: verify with luarun on a corpus of real addon code (pfUI, pfQuest, BigWigs, FrameXML) comparing results with the original, then in game with scripttime. Report speedup per benchmark and stop at step 1 with a written go/no-go if the deviations make it unsafe.
```

## P11. Allocator swap, then Lua pool (§4.4)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.4, wiki/Garbage-collector.md and the allocidx / alloctrack code first. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Goal: cheaper allocation engine-wide, then for Lua (README roadmap Phase 3). (1) Measure first: share of main-thread time in Storm SMemAlloc/SMemFree/SMemReAlloc and the CRT heap, in a city and a raid (sampling). (2) If worthwhile, route them to mimalloc or rpmalloc (32-bit build with Zig), installed early enough that no block crosses allocators; blocks allocated before the hook are freed by the original (address-range check). (3) A size-class pool for the Lua allocator. (4) Check the 32-bit address space after a long session (VMMap or VirtualQuery walk logged by the DLL): largest free block, DXVK's share. Each part behind a cfg key, with a stress test and the exit path ("Memory Invalid Block" crash fix) checked.
```

## P12. Parallel M2 animation (§4.3a), revised 27 Nov

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.3, docs/m2-animlod.md (job thread, wrM2Animate split) and docs/shadowcall.md first. New branch from octowow/main; my local master may have uncommitted work, leave it alone; push only when I say so.

Finding to build on: the client already animates every other root model on a job thread (0x706CD0 runs 0x707600 -> 0x707662 when [[scene+4]+4] & 4), so the per-root bone path 0x714260 already runs concurrently in the client itself. Goal: extend that split to N workers (cfg key, default off, N configurable), keeping the main thread's own share. Step 1: read 0x706CD0 / 0x707600 and the job system they use (thread, events, the wait), check when the flag is set and whether it is ever off, and list what the job path does differently from the main-thread path (attachments; effects 0x718960 and lighting 0x7192B0 stay on the main thread?). Step 2: N workers over the same per-root call, verified by comparing every bone matrix against a serial run of the same frame; check whether effects (0x718960, 0.22 ms) can join the job too. Measure with the raid replay benchmark (D:\OctoWoW\Replays\2026-11-26_195731.bin, >= 5 runs each way). Expected: most of the ~0.45-0.57 ms of main-thread bones in a raid; report the real number. (27 Nov evening: with raid frames in the replay `wrM2Animate` is 1.98 ms; read docs/bench-spikes.md for the benchmark rules, cursor held.)
```

## P13. Packet decompression on the network thread (§4.3c, §4.7)

> **27 Nov: parked.** `packet` is 0.42 ms per frame on average in the raid replay. Start it only if P19 finds packet handlers (not their Lua) in the spikes.

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.3c and §4.7, and the per-opcode packet counter (0.9.48, NetClient::ProcessMessage 0x537AA0) first. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Goal: less network work on the main thread. (1) From the opcode stats (Logs\ducielperf.log after a raid), confirm how much main-thread time is zlib inflate of SMSG_COMPRESSED_UPDATE_OBJECT vs the handlers and their Lua. (2) If inflate matters: do it with libdeflate on the receive thread (select loop around 0x5BCE70) and hand the main thread a decompressed packet; header decryption order must stay correct. (3) Raise the 4 KB recv size (0x5B6AB2) if it reduces syscalls measurably. Behind cfg keys, with counters. Nothing may change what is sent to the server.
```

## P14. Event dispatch: unit-filtered registration and coalescing (§4.1d)

> **30 Nov: built on `feat/p14-event-coalesce`, not run in game** (docs/event-dispatch.md). The unit-filtered API is ClassicAPI's (`frame:RegisterUnitEvent` / `RegisterGUIDEvent`, used by pfUI): not duplicated. New: `/dperf events` (deliveries per event: filtered / idle / worked, by addon) and `coalesce_aura` / `_health` / `_power` / `_bags` (off). Next: `/dperf events` in a raid, then the pfUI shared-event change (§6.3 there) if pfUI's 1,020 `OnEvent` runs a frame are the group events. The 27 Nov targets (flusher budget, `SPELL_GO` split) are still open.

> **27 Nov night: aim it at the slow frames first.** Read docs/bench-spikes.md and docs/appearance.md, and the "slowest 12 frames" of the newest `D:\OctoWoW\Replays\Results\bench_*.txt`. Targets, with their measured cost: pfUI's unit frame flusher (`pfUI\api\unitframes.lua:1759`, 9-11 ms in one frame: a per-frame budget, as a pfUI patch or a DucielPerf-side spread), `SMSG_GROUP_LIST`'s `PARTY_MEMBERS_CHANGED` handlers (PallyPower 4.6 ms, pfUI `unitframes.lua:1449` 3.9 ms over 401 runs, Blizzard_RaidUI 3.4 ms; `rostercoalesce` is already on and cannot merge a single event), and `SMSG_SPELL_GO` frames (19.4 ms for 4 messages: split them first). For each, say whether the fix belongs in the addon (give the patch) or in the DLL. The unit-filtered API comes after.

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.1d, wiki/Hidden-unit-frames.md and wiki/Group-updates.md, docs/roster-coalesce.md first. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Goal: fewer Lua calls per event in raids. (1) Find the event dispatch path and measure, per event, frames called vs frames that do something (scripttime data helps). (2) Add an opt-in API, e.g. DP_RegisterUnitEvent(frame, event, unit...), so UNIT_* events only reach frames watching that unit (check what nampower/SuperWoW already offer and stay compatible). (3) Per-frame coalescing (cfg keys, off by default) for UNIT_AURA, UNIT_HEALTH/UNIT_MANA bursts, BAG_UPDATE, with exact rules for what is merged. Give me the Lua side changes an addon would make, with pfUI unit frames as the example.
```

## P15. Addon C APIs: buffs, items, combat events without tooltips or text parsing (§4.7)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/wow-1.12-performance-horizons.md §4.7 first. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Goal: remove the two biggest addon Lua costs in raids. (1) Inventory what SuperWoW, nampower, UnitXP and ClassicAPI already expose (in D:\OctoWoW\dll; read their docs/exports) for aura spell ids, durations, item stats and raw combat events, so nothing is duplicated. (2) For the gaps, add C functions: auras of a unit with spell id, name, stacks, remaining time, caster; item info without a tooltip scan; a structured combat event (source, dest, spell id, school, amount, kind) fired instead of or beside CHAT_MSG_SPELL_* text. (3) Measure the cost of a tooltip scan and a combat log pattern parse vs the new calls. Write the API in the wiki style of the repo, and list which of my addons (DucielAggro, PerfLog) and which common ones (pfUI, BigWigs) would gain most.
```

## P16. MPQ repack, faster codec, prefetch (§4.6)

> **27 Nov: parked.** File reads are ~0 ms in a raid and loading screens are ~1 s already. Start it only for taxi/boat streaming hitches, or if P19 finds file I/O in the spikes.

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW, 16 MPQs / 9 GB in Data). Read docs/wow-1.12-performance-horizons.md §4.6, docs/loading-screen-analysis.md, docs/terrain-load-analysis.md and the MPQ code (perf_inflate, perf_filecache, files.cpp) first. New branch; master has uncommitted work of mine, leave it; don't push without asking.

Goal, three parts, measure before each: (1) how much of loading and in-world streaming hitch time is MPQ lookup + decompression vs disk vs parsing, with the current DLL; (2) an offline repack tool that merges the patch chain into one archive holding only the final version of each file (keep the originals untouched, output to a separate file, a cfg switch to use it), with the size saved; optionally a custom compression type (LZ4 or zstd) decoded only by the DLL, with a fallback when the DLL is absent; (3) a low-priority prefetch thread that reads ahead the ADT tiles in the movement direction (taxi, flying, boats) into the OS cache. Report gains per part; drop any part that doesn't pay.
```

## P17. Hook ecosystem: ClassicAPI and the other DLLs (§4.9)

> **27 Nov night: now first in line.** ClassicAPI is in three of the twelve slowest frames of the raid replay: `!!!ClassicAPI\Util\GlobalCallbackRegistry.lua:25` takes 15.9 ms in one frame (4 calls) and 4.3 ms beside OctoTurtleBridge's `LoadAddOn`, and a third of the samples of the old 65-71 ms GC were inside ClassicAPI.dll under the collector (docs/bench-spikes.md). Start with these: what that registry does per call and why it can take 4 ms, and what ClassicAPI does under the collector (finalizer, free hook). Measure in the replay benchmark (cursor held, >= 5 runs).

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW; dlls.txt loads AuctionQueryThrottle, ClassicAPI, nampower, perf_boost, SuperWoWhook, UnitXP_SP3, ducielperf, VanillaMultiMonitorFix, VanillaHelpers). Read docs/wow-1.12-performance-horizons.md §4.9, docs/freeze-triage.md and the 23 Nov handoff (ClassicAPI methodcache misses, ducielperf.dll+0x2C903 in Afflican's reloads) first. Investigation only: no code change without asking.

Task: map who hooks what. At runtime (a DucielPerf debug command) list every patched function prologue in WoW.exe and which module the jump goes to, plus IAT hooks; find overlaps (several DLLs on one function), and per DLL the main-thread time in a city, a raid and a /reload (sampling by module). Then rank the concrete problems (e.g. ClassicAPI's 43 s in freezes: which functions), with for each: a fix DucielPerf can do, a fix to propose upstream, or nothing. Write it as docs/hook-map.md.
```

---

## P18. M2 draw passes: `wrModels` (new, 27 Nov)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW, DXVK 2.7.1 as d3d9.dll). Read docs/ducielperf-prompts.md (status of 27 Nov), docs/world-render-analysis.md (M2 scene: draw 0x708900, sort 0x70B0E0, draw lists 0x70B360), docs/m2-animlod.md (draw-list pass 0x707882), docs/ui-batch-merge.md (how uimerge cut UI draws) and docs/measuring.md first. New branch from octowow/main; my local master may have uncommitted work, leave it alone; push only when I say so.

Context: in the raid replay benchmark (D:\OctoWoW\Replays\2026-11-26_195731.bin, cursor held, see docs/bench-spikes.md) `wrModels` is 3.24 ms per frame, the largest single counter (+1.1 ms in the busy frames), and the GPU is not the limit (gpuFrame 6.6 ms of a 12.8 ms frame). Benchmark with the 0.9.65 defaults (uimerge on if P20 turned it on). Goal: find where those 3 ms go and cut them. Step 1 (measure): split wrModels into sort, per-batch setup (render states, textures, matrices / bone constants, shader selection) and the draw calls themselves, with counts per frame (models, batches, draws, state changes, redundant state changes); read the DXVK HUD draw count in the replay. Step 2: rank the levers by measured share: filtering redundant GxRsSet / SetTexture / constant uploads, a cheaper sort, caching per-batch setup across frames for static doodads, merging batches, SIMD for per-batch transforms, or a worker for the sort. Build the best one behind a cfg key (default off), verify with shadow calls where it replaces client code, and give before/after from >= 5 replay runs each.
```

## P19. Spikes and benchmark variance (new, 27 Nov)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/ducielperf-prompts.md (status of 27 Nov), docs/netreplay.md, docs/freeze-triage.md and the watchdog / framestats docs first. New branch from octowow/main; my local master may have uncommitted work, leave it alone; push only when I say so.

Context: the raid replay benchmark (D:\OctoWoW\Replays\2026-11-26_195731.bin, results in D:\OctoWoW\Replays\Results\bench_runs.csv) averages 10.4 ms but has p99 ~18 ms and a 62-68 ms frame in every run, and a run-to-run sd of ~4% because uiUpdate is bimodal (0.74 vs 1.2-1.7 ms between runs). Goal 1: make the benchmark report its slowest frames with their counters, the replay time and the opcodes fed in them (reuse the watchdog report format); find what the 62-68 ms frame and the p99 frames are (packets and which opcodes, which addon's Lua, GC, texture/model loads, first-time M2 setup) and propose a fix for each class. Goal 2: find which addon makes uiUpdate bimodal (scripttime per addon per run) and either fix the cause or make the benchmark deterministic, to reach the < 3% target. Also say what in the replay differs from live play (no target updates, camera) that could hide or create spikes.
```

## P20. Defaults and release of 0.9.65 (new, 27 Nov)

> **Done, 27 Nov: v0.9.65** (`uimerge`, `chunkcull`, `m2animlod` on, `mousepick_ms` 50). uimerge shipped without the `-1` / `1` benchmark A/B for the 14:18:32 DXVK crash (its hook is installed at any setting); if the crash comes back, that A/B is the first check.

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/ducielperf-prompts.md (status of 27 Nov), docs/ui-batch-merge.md, docs/far-clip.md (chunkcull), docs/m2-animlod.md, the README and wiki/Whats-new.md first. My local master may be behind octowow/main with uncommitted work: check with me before touching it.

Goal: ship what is already built. uimerge, chunkcull and m2animlod are merged but off by default, and DP_VERSION is still 0.9.64. For each, list the checks still open (uimerge: anything left after the Stormwind/Orgrimmar picture checks? chunkcull: level camera and zones other than Stormwind; m2animlod: watch-mode visual check of the raid replay) and give me a short in-game checklist. Once I report back: set the defaults (give me your recommendation per feature first), bump DP_VERSION to 0.9.65, update README and wiki (remove the "next release" marks that apply), build, run the tests, commit, tag v0.9.65 and push.
```

## P21. Asset report for the server team (new, 27 Nov)

> **27 Nov evening: add one Lua item.** OctoTurtleBridge.lua (patch-5.mpq, FrameXML) `EnsureInspectUI()` loads Blizzard_InspectUI and Blizzard_TalentUI with `LoadAddOn` when a `TW_CHAT_MSG_WHISPER` addon message (`INSTalent` / `INSTransmogs`) arrives, mid-fight: a 42-58 ms frame in the raid replay (docs/bench-spikes.md). Proposed change: load them at `PLAYER_ENTERING_WORLD`, or keep the message until an inspect or talent frame opens.

```
Project: D:\ducielperf. Read docs/asset-audit.md and docs/asset-audit-models.csv first. No code.

Goal: a short report for the OctoWoW server team (who ship patch-3/4/5/O) on the models that cost the most per frame and what they could change: the HD mounts (emitters, bones, the 19 MB DragonhawkMountHoly, 1024x1024 glow textures), the raid priest helm and particle weapons, the two 26-batch patch-3 weapons, and the HD player models (+40% animated bones; check from the bone data which added bones are face/fingers that could be dropped). For each: the numbers, why it costs (bones -> CPU animation, batches -> draw calls, emitters -> particles), and a concrete low-risk change (fewer emitters, a reduced mount variant, smaller textures, fewer bones). If possible, measure one case in the raid replay (e.g. the same fight with stock player models) so the report has a frame-time number. Write it as docs/asset-report-server.md, in plain language for non-programmers.
```

## P22. Appearance rebuilds and object create bursts (new, 27 Nov evening)

> **27 Nov night, branch `feat/appearance-defer` (docs/appearance.md):** the gear swap spike is not
> the appearance rebuild (0.24 ms for 8 slots) but the *local* player's inventory state recomputed
> 3 times per slot (0x4FCA20, 0x4F60C0, 0x4C7EE0: 24.1 of 24.4 ms). Built `visibleitem_skipui`
> (default off): skipped for other players' changes; the 1315.13 s frame 33.6 ms -> out of the 12
> slowest (~9-10 ms), p99 unchanged (18.15 / 18.20 ms). Creates in the window are negligible;
> `SMSG_GROUP_LIST` (14 ms): 7.2 ms addon handlers of `PARTY_MEMBERS_CHANGED` (PallyPower 4.6,
> pfUI 3.9, Blizzard_RaidUI 3.4 ms: addon-side), 5.5 ms client roster rebuild 0x4BA5F0; left open.
> **scripttime fixed**: it missed every script without arguments (runner 0x702690); now hooked.
> In-game visual check to do.

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/ducielperf-prompts.md (status after P19), docs/bench-spikes.md, docs/netreplay.md and docs/freeze-triage.md first. New branch from octowow/main; my local master may have uncommitted work, leave it alone; push only when I say so.

Context: in the raid replay benchmark (D:\OctoWoW\Replays\2026-11-26_195731.bin, cursor held) the worst frames left after gcdefer_group are engine work in server message handlers: a raid member's gear set swap at 1315.13 s (one SMSG_COMPRESSED_UPDATE_OBJECT, 6 PLAYER_VISIBLE_ITEM_* slots, 35-40 ms, 26 ms of it rebuilding that player's model attachments and character textures, almost no Lua), object create bursts of 12-21 blocks (10-12 ms, often two frames in a row, ~1244-1257 s) and SMSG_GROUP_LIST at 1263.0 s (18 ms). Goal: take these out of single frames. Step 1: with the benchmark's slowest-frame list and watchdog samples (netplay_wd_ms lowered to 25 if needed), name the functions: the visible-item update path, character texture compositing (skin + armor layers), attachment model loads, unit/model creation, and what in each is first-time setup (file load, texture create, M2 setup) vs per-call work. Step 2: pick the lever by measured share: spread a player's appearance rebuild over frames (one slot per frame, old look kept until done), delay it for players outside the view or beyond N yards, cache composited character textures by item set, or a per-frame budget for model instantiation of new units outside the view. Behind a cfg key (default off), never for the player, target or party; check in game that gear swaps, transmogs, shapeshifts and mounting still look right. Report before/after of those frames' times and of p99 (>= 5 runs each way).
```

## P23. Particle vertices and ground effects (new, 27 Nov night)

> **Done, 30 Nov (branch `feat/p23-particles`, both off by default; docs/m2-draw.md "P23").** (1) `shadow_particlefill`: 0x7B3A10 ported to SSE2, byte-identical (72,645 of 72,645 checks in a raid run), `mpFill` 1.02 -> 0.79 us a call: -0.05 ms a frame, -0.16 ms in the busy frames. (2) Ground effects: the world query is 77% of `mdCbWorld`; `fxcache` (a copy of the answer per box, 250 ms, dropped when a map object moves): `mdCbWorld` 0.283 -> 0.195 ms, frame about -0.1 ms, 0 stale in check mode. (3) The effects pass on the workers: assessed, not built (the largest change, ~0.2 ms at most). Another DLL replaces 0x7BCA80 / 0x7BCB40 in this install: the port calls them.

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/ducielperf-prompts.md (status after P12/P18/P22), docs/m2-draw.md ("Second split" and "Levers, ranked"), docs/shadowcall.md and docs/measuring.md first. New branch from octowow/main; my local master may have uncommitted work, leave it alone; push only when I say so.

Context: with 0.9.65 defaults the raid replay frame is 8.35 ms and no engine item above ~0.4 ms is left. The largest are in the M2 draw pass: the particle vertex builder 0x7B3A10 (~0.38 ms, 279 emitters a frame, 1.4 us each, doubles in busy frames: depth heap 0x7B63A0 / 0x7B64A0 with x87 compares, then 0x7B2A50 per particle), the ground-projected model effects 0x6D7480 (~0.26 ms, 13 calls of 21 us: world query 0x6723B0 and geometry around the camera into a dynamic buffer), and the M2 effects pass 0x718960 on the main thread (`m2Effects` 0.42 ms; docs/m2-animlod.md says why it is not on the workers). Goal: (1) rewrite 0x7B3A10 (one sort of depth keys instead of heap pushes / pops, SSE quads) behind a cfg key, default off, shadow-checked byte for byte against the client's vertex output (the x87 control word is 0x027F); (2) map 0x6D7480 / 0x6723B0 and cache its geometry across frames while the model and the ground under it do not move; (3) only if (1) and (2) pay, see whether the emitter update inside 0x718960 can be made per-thread. Measure each with the raid replay benchmark (cursor held, >= 5 runs each way, `wr_m2=0` for the totals).
```

## P24. Release 0.9.66 (new, 27 Nov night)

> **Done, 27 Nov: v0.9.66** (`visibleitem_skipui` on, `m2anim_threads` 3, at most the CPU count - 1 without the key; both checked in game). The 0.9.67 labels of the P22 branch became 0.9.66.

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/ducielperf-prompts.md (status after P12/P18/P22), docs/appearance.md, docs/m2-animlod.md ("N worker threads"), docs/m2-draw.md, the README and wiki/Whats-new.md first. My local master may be behind octowow/main with uncommitted work: check with me before touching it.

Goal: ship what P12 and P22 built. `m2anim_threads` (3 workers, bit-exact checks, -0.12 ms) and `visibleitem_skipui` (gear swap spike 33.6 -> ~10 ms) are merged but off by default; DP_VERSION on main is 0.9.65 while commits and docs mention 0.9.66 / 0.9.67: settle one version. Give me a short in-game checklist for both (visibleitem_skipui: your own gear, bags, durability, character frame, inspect after others swap gear; m2anim_threads: a city and a raid, models animating normally, no crash over a long session), with your default recommendation. Once I report back: set the defaults, bump DP_VERSION, update README, wiki and release notes, build, run the tests, commit, tag and push.
```

## P25. Bridge: addons and programs outside the game (new, 28 Nov; later)

> **Not a performance prompt, parked until wanted.** Design in docs/bridge.md, wiki page
> wiki/External-programs.md. Decision: no network in the game; addons exchange files in
> `CustomData\` with a companion program. nampower's `WriteCustomFile` / `ReadCustomFile`
> already give Lua those files (ChronicleCompanion + Chronicle Sidekick work this way), so
> step 1 is checking nampower, not writing DLL code. Real time and Google Sheets undecided.

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/bridge.md and wiki/External-programs.md first. New branch from octowow/main; my local master may have uncommitted work, leave it alone; push only when I say so.

Context: addons should exchange data with a companion program outside the game through files in <WoW>\CustomData\ (Bridge_<channel>.out / .ack / .in, Bridge_status), never through network calls from Lua. nampower.dll already exposes WriteCustomFile(name, text, "a"|"w") and ReadCustomFile(name) over CustomData\. Goal, step 1 only: check nampower against the "To check" list of docs/bridge.md (name checks against .. and separators, size limits, main-thread cost of a 1 KB append and a 64 KB read, file sharing while another process reads, a read during a rename-replace) with a small test addon and the frame counters; write the results into docs/bridge.md. Then tell me which gaps, if any, need a DP_Bridge* wrapper in ducielperf, before writing one. The companion itself (Google Sheets, EPGP) is a separate private repo, not part of this prompt.
```

## P26. ClassicAPI and UnitXP_SP3 per-frame cost (new, 30 Nov)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/ducielperf-prompts.md (status of 30 Nov), docs/hook-map.md (sections 3, 4 and 6), docs/bench-spikes.md and docs/measuring.md first. New branch from octowow/main; my local master may have uncommitted work, leave it alone; push only when I say so. Read-only on the other DLLs: no patching of their code without asking.

Context: /dperf modsample in a 37-player BWL raid gave ClassicAPI 87 ms per second of main-thread self time (8.7%), most in one loop at ClassicAPI.dll+0x108880..0x1088A0 (its animation-group update: every frame, a walk of a list at frame +0x1B8 with the elapsed time), and UnitXP_SP3 25-32 ms/s own code (hot +0x1EDB0, UPX-packed; up to 86 ms/s with the client code it calls in Stormwind). In the raid replay, ClassicAPI's GlobalCallbackRegistry.lua:25 took 15.9 ms in one frame and 4.3 ms beside a LoadAddOn, and a third of an old 65-71 ms GC was inside ClassicAPI.dll. Goals: (1) ClassicAPI's loop: count per frame the lists and entries walked and how many are playing (read the structures, no hook into its code), say what in the UI creates them (pfUI, nameplates?) and whether idle groups are walked; (2) GlobalCallbackRegistry: what it dispatches per call and why one call can take 4 ms (scripttime and the slow-frame list of the raid replay benchmark); (3) UnitXP_SP3: unpack it in memory, find which client functions it calls every frame and which of its settings switch that work off; (4) what ClassicAPI does under the Lua collector (finalizer, free hook). For each: the number, a fix DucielPerf can make safely (or none), a setting the player can change, and a short report for the DLL's author with the numbers. Measure with /dperf modsample in a raid or the replay benchmark (cursor held, >= 5 runs). Write it into docs/hook-map.md as section 7.
```

## P27. World replays in game, release 0.9.68 (new, 30 Nov)

```
Project: D:\ducielperf (DucielPerf, DLL for the WoW 1.12.1 client in D:\OctoWoW). Read docs/netreplay.md (the "0.9.68" section), wiki/World-replays.md, the README and wiki/Whats-new.md first. My local master may be behind octowow/main with uncommitted work: check with me before touching it.

Goal: check the world replay work of commit 58b8aa2 in the game and release it. Give me a short in-game checklist: Leave on the replay bar (logout to the character screen, SavedVariables of that logout not written, live play normal after entering the world again), Benchmark starting its first run at once, netplay_session=1 with an A/B line in Replays\bench.txt (both variants in bench_runs.csv's variant column, the world rebuilt between runs) and tools\bench-loop.ps1 -OneSession -AB, a loot window opening in a replay, and a recording with mind control or Razorgore's orb (the controlled unit moving as recorded). Once I report back: fix what failed, set DP_VERSION 0.9.68, move the README's "0.9.68 (next release)" row and the wiki's "not yet checked in game" notes to released, build, run the tests, commit, tag v0.9.68 and push.
```

## P28. pfUI changes from P14 and P26 (new, 1 Dec)

```
Project: the pfUI in D:\OctoWoW\Interface\AddOns\pfUI (my modified copy; the DLL is D:\ducielperf). Read docs/ducielperf-prompts.md (status of 1 Dec), docs/hook-map.md section 7 (7.1 and 7.5), docs/event-dispatch.md (section 6) and docs/bench-spikes.md first. Before editing, tell me how my changes are tracked in that folder (git, a backup) and keep each change small and marked "(Duciel)" like the existing one.

Goal: the pfUI-side fixes measured by P14 and P26, each A/B'd in the raid replay benchmark (D:\OctoWoW\Replays\2026-11-26_195731.bin, cursor held, netplay_session=1 with an A/B line where the change can be switched live, >= 5 runs each way): (1) animation groups owned by Frames instead of FontStrings / Textures (unitframes.lua:2299 hit indicator, actionbar.lua:188 and :1117, minimap.lua:114, tracking.lua:38, gui.lua:486, unlock.lua:870, totems.lua:626), as pfUI's glow already does (unitframes.lua:2235), so ClassicAPI's region-owned count (+0x289B2C, `capi_count`) stays 0: expected up to ~0.4 ms a frame; (2) boss frames built at instance entry instead of at the pull (16-18 ms); (3) skins of the inspect / talent UI applied at first show instead of at LoadAddOn (4-5 ms); (4) updatenotify's CHAT_MSG_ADDON prefix check on a plain frame instead of pfUI's event registry (3.3 ms/s); (5) the unit frame flusher (api/unitframes.lua:1759, 9-11 ms in one frame) with a per-frame budget. Check in game that hit indicators, button presses, proc pulses, boss frames and the inspect / talent skins look as before. Then write a short note for pfUI's author with the numbers, in case the changes go upstream.
```

## Order and dependencies (revised 1 Dec evening; 2 Dec status above supersedes steps 1-5)

Done: P1-P8, P10, P12, P17, P18 (measuring), P19, P20, P22, P23, P24, P26,
P27. Dropped: P9. Parked: P13, P16, P25 (bridge, not performance: when wanted).

1. **Finish `fix/bench-gc-memory`** (in progress) before any further
   one-session A/B: without it, late runs carry a growing Lua heap.
2. **P14 in game** (merged 1 Dec): `/dperf events` in a raid, then decide on
   the `coalesce_*` settings (check `coalesce_aura` against pfUI's aura icons
   first). The `SPELL_GO` split is still to do; the flusher budget moves to
   P28.
3. **P28** (pfUI changes: ~0.4 ms a frame from the animation groups, plus
   three spikes of 4-18 ms). If you would rather not keep more pfUI edits
   (as with the patch files of P21), only its last step remains: the note
   for pfUI's author, with the numbers from docs/hook-map.md section 7.
4. **Release 0.9.69**, like P20 / P24, with what passed: `shadow_particlefill`,
   `fxcache`, `coalesce_*` if they pass, the GC fix. `luavm` stays off (no
   gain in play). The `scriptProfile` login warning is already on main.
5. **Reports to the authors**: moved out of this plan on 2 Dec (a side
   project; their owner is no longer reachable). Texts kept for reference:
   - ClassicAPI: the region lookups (hook-map 7.1), the owner map under the
     GC, and the call hook of `scriptProfile`, about 200 ns a call
     (luavm-callpath section 3): set it only while its profiler window is open.
   - nampower: its detour of the 0x42A320 check could test the address range
     first (luavm-callpath section 5).
   - UnitXP_SP3: optional (hook-map 7).
   - pfUI: the P28 note.
6. P15 only for a measured hot spot (tooltip scans, combat log parsing); P11
   the allocator measurement only; the P22 follow-up (single
   `SMSG_COMPRESSED_UPDATE_OBJECT` of 7-14 ms) if they stay in the slowest
   frames after P14 / P28.
7. **P21 last** (asset report and the patch-5 inspect fix: the server team
   makes the changes).
8. Benchmark every change with the raid replay: cursor held, first run
   ignored, >= 5 runs each way, same defaults on both sides
   (`netplay_session=1` A/B for live settings), the same `Lua hook:` line in
   both reports; each conversation on its own branch or worktree.
