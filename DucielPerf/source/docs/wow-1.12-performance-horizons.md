# WoW 1.12.1 client: bottlenecks and how far performance can go

Analysis written 26 Nov 2026 for the OctoWoW client (`D:\OctoWoW\WoW.exe`,
build 5875) and the DucielPerf work (`D:\ducielperf`, 0.9.63). Its goal is
not to repeat what DucielPerf already does but to map **every kind of
lever**: in-process hooks, code generation, threading, OS scheduling, data
and assets, the network path, out-of-process tools, and the measurement
setup that makes the rest safe.

Confidence tags used below:

- **measured**: from DucielPerf's own readings (docs/ and wiki/).
- **read**: checked in WoW.exe for this analysis (addresses given).
- **expected**: general knowledge of the engine / the platform, to verify
  before building on it.

---

## 1. Summary

The 1.12 client is a **single-threaded, CPU-bound, 2004-compiled** program
running on hardware 20 years newer. Almost everything that costs time runs
one after the other on the main thread: network message handlers, Lua
events and OnUpdate, UI layout and batching, world update (terrain chunk
loop, WMO bucketing), M2 animation of every model, culling, and the
submission of every draw call. The GPU (RTX 3070 here) is idle most of the
frame; DXVK already moves the driver work to its own thread.

So the big wins come from three directions, in this order:

1. **Do less work** (algorithms): the chunk loop over the whole far-clip
   square, all models animated every frame, one draw per UI region, the
   layout queue's O(n^2) scan, events delivered to frames that ignore them.
   DucielPerf has done much of this already; several large items remain.
2. **Do the remaining work faster** (code generation): the hot engine code is
   **x87 floating point with no SSE** (read: 0 `xmm` instructions in
   0x714260, 0x718960, 0x6AFAD0; across all of `.text` ~71,000 x87
   instructions vs ~5,000 SSE, and the SSE is confined to one hand-written
   block at 0x750000-0x75F000 plus ~90 near 0x71A000). Rewriting a handful of
   hot leaf functions with a modern compiler (SSE2/AVX2 is allowed in a
   32-bit process) can give 2-4x on those functions.
3. **Do it on other cores** (threading): M2 animation, the chunk loop and
   packet decoding are data-parallel or can be moved ahead of the main
   thread. This is the only lever that scales with the 8-16 cores players
   have, but it is the riskiest.

Around these three sit cheaper wins that need no reverse engineering at all
(OS scheduling, DXVK settings, MPQ layout, asset audits) and one enabler that
pays for everything else: **a reproducible raid benchmark** (packet
record/replay), so that a change can be measured without waiting for
Wednesday's raid.

### Top opportunities, ranked by (gain x confidence) / effort

| # | Lever | Kind | Expected gain (raid / city) | Effort | Risk |
|---|---|---|---|---|---|
| 1 | Packet record/replay benchmark | tooling | enables everything below | medium | none (offline) |
| 2 | Main thread on a P-core, no power throttling, 1 ms timer | OS | 0-30% on hybrid Intel CPUs, stutter on all | very low | very low |
| 3 | Chunk loop limited to the view (circle/frustum, not the 139x139 square) | algorithm | 2-3 ms at far clip 2200 (measured cost 3.7 ms) | medium | medium |
| 4 | M2 animation LOD + skip off-screen models | algorithm | 30-60% of `wrM2Animate` (2.5 ms city, more in raids) | medium | medium (visual) |
| 5 | SIMD rewrite of hot math (bones, culling, chunk update) | codegen | 2-4x on those functions | medium-high | medium |
| 6 | Parallel M2 animation (worker pool) | threading | `wrM2Animate` / N cores | high | high |
| 7 | UI quad batching (one draw per texture run) | algorithm/render | `uiRender` base cost, big with pfUI | medium | medium |
| 8 | Replace Storm/CRT allocator with mimalloc or rpmalloc | memory | 5-15% engine-wide (expected), fewer GC/alloc spikes | medium | medium |
| 9 | Event dispatch index + C-side replacements for Lua hot paths (tooltip scans, combat log parsing) | Lua/API | large in raids (Lua is the #1 freeze bucket) | medium | low (opt-in API) |
| 10 | MPQ repack (merged patch chain, fast codec) | data | loading and streaming hitches | low-medium | low |
| 11 | Asset audit of OctoWoW's HD models/textures | data | per-model render and animate cost | low | low |
| 12 | Hook consolidation across the 7-9 injected DLLs | ecosystem | ClassicAPI alone 43 s of freeze time (measured) | social | low |

---

## 2. What is already covered (so it is not proposed again)

DucielPerf: libdeflate MPQ decompression, MPQ lookup cache, start-up walk
skip, Lua string fast paths and garbage-free string builders, GC deferral,
allocator index (`allocidx`), weak-table fix, compiled Lua cache, loading bar
throttle, loading-screen sleep fix, SavedVariables writer, frame raising,
layout queue, method cache, hidden unit frame event filter, roster
coalescing, floating text caps, far-chunk throttle, WMO sort reuse, frame
counters, watchdog, per-opcode packet times, script handler time.

Other DLLs in `dlls.txt`: perf_boost (scene hook, render distance limits),
nampower (spell queueing, extra events), SuperWoW, UnitXP, ClassicAPI,
VanillaHelpers, VanillaMultiMonitorFix, AuctionQueryThrottle; VanillaFixes
(launcher: timer/CPU fixes) and DXVK 2.7.1 gplasync as `d3d9.dll`.
WoW.exe is already Large Address Aware (read: characteristics 0x12F).

What the measurements say (measured): in 40-man fights the frame is
**CPU-bound in `worldRender`** (12-14 ms of a 28 ms frame), Lua < 3 ms on
average but Lua is the **largest freeze bucket** (238 s over 9 days), the
UI costs ~3.4 ms of draw, and present is < 1 ms. In Stormwind at far clip
2200: `wmPass3` 3.7 ms, `wrModels` 3.0 ms, `wrM2Animate` 2.5 ms, doodad
shadows 2.4 ms.

---

## 3. The client's shape: threads and where a frame goes

Threads in a running client (read for imports; expected for roles):

| Thread | Work | Notes |
|---|---|---|
| Main | message pump, network message *handlers*, Lua, UI, world update, scene, D3D calls | everything that matters |
| Async loader (0x443360) | file reads for the loading screens and streaming | one thread (measured, loading-screen-analysis) |
| Network | `select` loop at 0x5BCE70, `recv` in 4 KB reads (0x5B6AB2, len 0x1000) | read: only receive/queue; handlers run on main |
| FMOD | sound mixing | own threads |
| DXVK CS thread + 4 compiler threads | turns D3D9 calls into Vulkan, compiles pipelines | already parallel to the main thread |

The main thread frame, in order (from DucielPerf's docs): packets -> Lua
events -> OnUpdate -> UI layout -> world update (`wuMap`, chunk loop) ->
scene (cull, terrain, WMO, liquid, doodads, **M2 advance + animate every
model**, M2 draw passes, particles, ribbons) -> world text -> UI render ->
present.

Consequence: any work removed from the main thread or made cheaper on it is
frame time; work on other threads is free until those threads saturate
(they are nowhere near).

---

## 4. Bottlenecks and levers by category

### 4.1 CPU, algorithmic: do less work

**a) Chunk loop over the whole far-clip square** (measured). `wmPass3`
(0x6984F0) visits every map chunk of the square around the camera every
frame: 19,321 chunks at far clip 2200, of which 9,292 reach the frustum
sort, 58,703 WMO references processed per frame. The cost grows with the
square of the far clip. The chunk throttle (0.9.23) spreads far chunks over
4 frames; the larger step is to change *which* chunks are visited:

- iterate the circle (21% fewer chunks) or better the frustum's footprint
  (a 90-100 degree FOV covers about a quarter of the circle) for the
  per-frame render update;
- keep a separate, slow sweep (e.g. 1/16 of the square per frame) for what
  the loop does to chunks outside the view (streaming timestamps, unload
  timers). Reading 0x6AFAD0 to split "render bookkeeping" from "lifetime
  bookkeeping" is the prerequisite;
- the 58,703 WMO references are big city WMOs referenced by hundreds of
  chunks: a per-frame "already bucketed" stamp on the WMO turns that into
  one visit per WMO (candidate 5 in world-render-analysis).

Expected: `wmPass3` 3.7 -> under 1 ms at far clip 2200, i.e. long view
distance for the price of far clip 1000.

**Built in 0.9.65 as `chunkcull`** (default off; docs/far-clip.md, "chunkcull":
0x6AFAD0 split into render and lifetime work, frustum-footprint cull, tiles
skipped whole, 1-in-8 lifetime sweep with exact timer ages, WMO stamp,
`chunkcull_verify` check mode). Not measured in game yet.

**b) Every M2 model animated every frame** (measured: ~240 models, 2.5 ms in
Stormwind; more in raids with 40 player models plus spell effects).
0x707680 animates every model in the scene, visible or not, near or far.
Classic engine fixes, in increasing risk:

- **skip models outside the frustum** (keep advancing their time so they
  resume in phase; recompute bones the frame they come into view);
- **animation LOD**: models beyond N yards get bones every 2nd/4th frame,
  with the time advanced by the skipped amount (DucielPerf's unbuilt
  `m2animlod`);
  Built (with the frustum skip) in 0.9.65, default off, not yet measured in
  game: [m2-animlod.md](m2-animlod.md). Particle / ribbon capping is not
  separable by call (same function as the draw-list linking), see there;
- **cap particle emitter updates** for off-screen or far models.

The care point is attachment points: weapons, spell effects and nameplates
read bone matrices of the parent; a skipped parent must keep its last
matrices valid (they are, if nothing is freed).

**c) UI: one draw call per textured region** (measured, ui-frame-cost
candidate C). The batch is already sorted by texture but each entry is a
draw. Merging consecutive same-texture, same-blend entries into one dynamic
vertex buffer draw is how every modern UI renderer works. With pfUI-style
setups (hundreds of regions) this is the bulk of the base UI cost.
Second half: the whole-level batch rebuild (one plate changes -> every
frame of that strata/level rebuilds). A per-frame dirty range instead of a
per-level dirty bit removes the combat-time spikes.
*Status (26 Nov 2026, docs/ui-batch-merge.md):* the merge is built (`uimerge`,
off by default; in game: UI draw calls down 84-88%, `uiDraw` -0.65 ms per
frame in Stormwind, picture identical); the incremental rebuild is a
no-go for now: `uiBatch` measured 0.03-0.13 ms per frame on the 100-plate
pull, the combat spike there was the layout queue (fixed in 0.9.5).

*Status (30 Nov 2026, docs/event-dispatch.md): the unit filter exists in ClassicAPI
(`frame:RegisterUnitEvent`, used by pfUI); coalescing of `UNIT_AURA`, `UNIT_HEALTH`, power and
`BAG_UPDATE` built (`coalesce_*`, off), with `/dperf events` to measure deliveries. Not run in game.*

**d) Event dispatch.** In 1.12 an event is delivered by walking the frames
registered for it and calling into Lua for each (expected; DucielPerf's
hidden-unit-frame filter already prunes some). Two general fixes:

- index registrations by (event, unit) for unit events so `UNIT_HEALTH
  raid17` only reaches frames that watch raid17 (needs an opt-in API:
  `RegisterUnitEvent`-style, like later clients);
- coalesce bursty events per frame (DucielPerf does it for roster; apply
  the same to `UNIT_AURA`, `UNIT_HEALTH`, `BAG_UPDATE`,
  `PLAYER_TARGET_CHANGED` storms).

### 4.2 CPU, code generation: do the same work faster

**Finding (read):** the hot engine code is x87.

| Function | Role (from DucielPerf docs) | x87 ops in first 1.5 KB | SSE ops |
|---|---|---|---|
| 0x714260 | M2 per-model animate | 40 | 0 |
| 0x718960 | M2 per-model animate (bones) | 88 | 0 |
| 0x6AFAD0 | per-chunk update in the chunk loop | 86 | 0 |
| whole `.text` | | ~71,000 | ~5,000, all in 0x750000-0x75F000 and ~90 near 0x71A000 |

The 0x750000 block is likely a CPU-dispatched math library (vertex
transforms / skinning; expected, check which paths it serves). Everything
else, notably bone matrix building, quaternion interpolation, culling and
the chunk/WMO bookkeeping, runs on the x87 stack with spills to memory.

**Lever: selective recompilation.** For a hot leaf function:

1. decompile it (Ghidra; benilla-re's names help), rewrite it in C/C++ with
   the same inputs/outputs and struct layouts;
2. compile with Zig/clang `-O2 -msse2` or `-mavx2` (both legal in 32-bit
   mode; AVX2 has only 8 ymm registers there but still beats x87 by far;
   dispatch on CPUID and keep an SSE2 path);
3. detour the original, and validate by **differential testing**: in a
   debug build, run old and new on the same input every Nth call and compare
   outputs bit-for-bit (or within an epsilon for floats), logging the first
   mismatch. This is the safety net for every rewrite in this document.
   Built: shadow calls, [shadowcall.md](shadowcall.md) (`shadow_<name>=2`, no cost when off).

Good first targets: the bone matrix / quaternion slerp inner loop under
0x718960, the per-chunk frustum test in 0x6AFAD0, AABB-vs-frustum tests used
by doodads/WMOs, and the CRT `memcpy`/`memset`/`strlen` that the 2004 CRT
implements with `rep movsd` (694 sites in `.text`; modern CPUs are fast at
`rep movsb` (ERMS) but the old CRT's alignment prologues are slow for
small sizes).

Note on precision: x87 computes in 80-bit (or 53/24-bit depending on the
FPU control word, which D3D9 sets to single precision unless
`D3DCREATE_FPU_PRESERVE`; DXVK behaves the same). SSE single precision gives
almost the same results as x87 in 24-bit mode; check the control word the
client runs with before trusting a bit-exact comparison.
Checked (read, then measured in game; [shadowcall.md](shadowcall.md)): the client passes
`D3DCREATE_FPU_PRESERVE` (CreateDevice at 0x599627, flags 0x22/0x52), so the
main thread stays at the default 0x027F, **53-bit**: bit-exact ports compute
in double and round to float where the client stores; float ports are off by
1-2 ulps. Measured: 0x027F at the first frame (logged by the DLL).

**Lua VM.** The Lua 5.0 core in WoW.exe (`luaV_execute`, `luaH_get`,
`luaS_newlstr`, the GC mark/sweep) is 2004 MSVC output. Recompiling the 5.0
sources (already in DucielPerf's tests) with the client's struct layouts and
Blizzard's changes, then swapping the hot functions, is a well-bounded
project:

- `luaV_execute` with computed-goto dispatch and modern register allocation:
  typically 1.3-2x on interpreter-bound code (expected);
- `luaH_getstr` / `luaH_get` and the string hash: inline, branch-light;
- must match every `TObject`/`Table`/`TString` layout and every place the
  engine pokes Lua internals directly; the differential harness above
  applies (run both VMs on the same chunk in a test process: DucielPerf's
  `luarun.exe` is a start).

### 4.3 CPU, threading: do it on other cores

Rule for any of these: a function can move to a worker only if its **write
set** is private to its item (one model, one chunk) and its **read set** is
not written by anyone during the parallel section. Find both with Ghidra
(global and `this`-relative stores), then prove it with a run where the
worker version and the serial version are compared (4.2's harness).

**a) M2 animate in parallel** (0x707680, per model 0x714260 / 0x718960 /
0x7192B0). Per-model bone work is the textbook parallel loop. Hazards
(expected, to check): shared scratch buffers or static locals in the
animate code, the Storm allocator (if bones allocate), lazy loading of
animation data on first use (`.anim` files are not separate in 1.12, but
sequences may still be resolved lazily), and callbacks from attached
effects. Plan: run the loop on N workers with the main thread waiting
(fork-join), so nothing else runs concurrently; only the per-model work
needs to be safe. With 4 workers, a 2.5-5 ms section becomes ~0.8-1.5 ms.

**b) Chunk loop in parallel** (0x6984F0 / 0x6AFAD0). Per-chunk distance /
frustum / LOD is independent; the bucketing into shared lists is not.
Split: parallel compute into per-thread lists, serial merge. Less attractive
than 4.1a (do less) if that lands first.

**c) Packet pre-processing on the network thread.** Handlers must stay on
the main thread (they touch object manager and Lua). But the costly
pre-steps do not need the main thread: zlib inflate of
`SMSG_COMPRESSED_UPDATE_OBJECT` (expected to be the largest packets in a
raid; DucielPerf already has libdeflate), and parsing the update blocks into
a ready-to-apply form. Move inflate to the receive thread at 0x5BCE70's
loop, hand the main thread a decompressed packet.

**d) Pipelining the frame** (world update of frame N+1 while frame N is
drawn) is how modern engines use cores, but it requires double-buffered
game state; not realistic as a patch. Listed so it is not chased.

**e) The DXVK side is already threaded.** Its CS thread does the Vulkan
translation; the remaining cost on the main thread is the client's own work
per draw call (state setup in CGxDevice, constant upload). Fewer draws (4.1c,
4.5) is the way to reduce it, not more threads.

### 4.4 Memory

- **Allocator.** The client allocates through Storm's `SMemAlloc` family (and
  the CRT heap; `HeapAlloc`/`HeapCreate` are imported). These are 2004-era
  locked heaps. Redirecting them to **mimalloc** or **rpmalloc** (both build
  for 32-bit Windows) is a single, engine-wide change; typical gains in old
  engines are 5-15% of CPU time spent in allocation plus less fragmentation
  (expected). Care: every free must reach the allocator that allocated
  (hook before the first allocation, i.e. from a launcher/`dlls.txt` loaded
  at process start; fall back to the original for blocks you did not
  allocate, by address range). It also removes "Memory Invalid Block" class
  errors at exit if done fully.
- **Lua allocator** (DucielPerf roadmap Phase 3): a size-class pool for Lua
  (most Lua objects are 16-64 bytes) on top of the above makes GC sweeps and
  `/reload` cheaper.
- **Address space.** 32-bit LAA = 4 GB. DXVK runs in-process and keeps
  staging/system copies of managed textures; OctoWoW's HD assets (patch-3
  2.0 GB, patch-4 1.4 GB) make address-space exhaustion and fragmentation
  the likely cause of long-session crashes and hitches (expected). Check
  with VMMap after a long raid; DXVK options to try are its
  managed-texture unmapping and memory limits for 32-bit games (see the
  DXVK README for the version in use).
- **Working set and page faults.** After alt-tab or a long idle, Windows may
  trim the working set; the next frames fault pages back in. A floor via
  `SetProcessWorkingSetSizeEx` (min ~1-1.5 GB) avoids those hitches
  (expected; cheap to test).

### 4.5 Rendering / GPU path

The GPU is not the limit in the measured cases; the render cost is CPU time
per object and per draw.

- **Measure draws first:** `DXVK_HUD=fps,frametimes,drawcalls,submissions,
  pipelines,memory,gpuload` (environment variable, no code). Draw counts per
  frame in a raid tell whether batching is worth it.
- **Redundant state filtering:** a cache in front of
  `SetRenderState`/`SetTexture`/`SetTransform` drops calls that set the same
  value again. DXVK filters some internally but the client still pays for
  its own call chain; measure CGxDevice's call count first.
- **Instancing for doodads.** The same tree/grass/lamp M2 drawn 50 times is
  50 draws today. Hardware instancing needs a vertex shader path and changes
  in the M2 draw lists (0x70B360); large but contained to static doodads.
- **Far terrain LOD.** With 4.1a, long far clip costs the drawing of far
  chunks at full detail. A pre-baked low-poly mesh for chunks beyond N yards
  (generated offline from the ADTs) would make 2000+ yard views cheap.
  Big project.
- **GPU profiling is possible through DXVK:** RenderDoc and Nsight Graphics
  can capture the Vulkan stream DXVK produces. Useful only once the CPU side
  stops dominating.
- **Shadows:** `shadowLOD 0` is a free 1-2.4 ms in Stormwind (measured);
  worth making a recommended default, or making the doodad shadow setup
  cheaper (it is per doodad per frame).

### 4.6 I/O and data

- **MPQ layout.** OctoWoW ships 16 archives (9 GB), and every lookup walks
  the patch chain from `patch-O` down (DucielPerf caches lookups). An
  offline **repack** that merges the patch chain into one archive with only
  the final version of each file removes the chain walk and the dead copies
  (patch-3 + patch.MPQ alone are 4 GB, much of it superseded). Can be a
  local tool players run (the server's files stay as shipped).
- **Faster codec.** Since DucielPerf owns MPQ decompression, a repacked
  archive could use a custom compression type (LZ4 or zstd at high level
  decode 3-10x faster than zlib, expected) decoded only by the DLL. Gains
  appear in streaming hitches and loading screens.
- **Prefetch.** Warm the OS file cache for the ADT tiles ahead of the
  player's movement direction on a low-priority thread (just read the file
  ranges; the game reads them later from RAM). Helps flying/taxi/boat
  streaming hitches without touching the loader.
- **Loose files.** The start-up walk checks ~22,000 loose files (measured);
  addon folders are most of it. Already handled by `walkskip` for non-game
  folders; a lazy listing (benilla's approach) removes the rest.
- **Asset audit (no client code).** HD models and textures in OctoWoW's
  patches cost per frame: bone count (animate cost), batch count (draws),
  particle emitters, texture sizes without mipmaps. A small offline scanner
  over the MPQs (DucielPerf has `mpqcat`) that ranks M2s by bones x batches x
  emitters would show which models make raids slow (player armour sets,
  spell effects, boss models). Fixing a few assets can be cheaper than any
  engine change, and the server team can ship it.

### 4.7 Network and events

- **TCP_NODELAY is already set** (read: `setsockopt(s, IPPROTO_TCP=6,
  TCP_NODELAY=1, ...)` at 0x5BCA7F in the world-socket code, also
  conditionally at 0x43DDBE). Client-side Nagle is not a latency source.
- **Receive path:** 4 KB `recv` calls (read: 0x5B6AB2). In a 40-man burst
  that is many syscalls; a 64 KB buffer is a trivial change but a small
  gain. The real cost is in handlers (measured: 104 freezes from packet
  handlers, mostly the Lua they trigger).
- **Combat log.** In 1.12 the client formats every combat event into a
  localized sentence (`CHAT_MSG_SPELL_*`), fires it to every listening
  frame, and addons parse it back with `string.find` patterns (expected,
  well known). A DLL-side structured event (source, target, spell id,
  amount; nampower/SuperWoW already have parts of this) lets addons skip
  both formatting and parsing. Gains depend on addon adoption, so it is a
  lever for addons you control (DucielAggro, PerfLog, pfUI forks).
- **Tooltip scanning.** Vanilla addons read buffs, item stats and spell
  ranks by setting a hidden `GameTooltip` and reading its font strings
  (expected). Each scan is a full tooltip layout. C functions that return
  the same data directly (buff spell id/name/stacks/time, item stats) are
  among the highest-value Lua-side changes in raids.
- **Out-of-process proxy (option, check the server's rules first).** A
  local proxy between client and server can coalesce or reorder
  low-importance packets without touching the client. In practice the
  in-client hook at 0x537AA0 is simpler and safer; mentioned as a horizon.

### 4.8 OS and scheduling (no reverse engineering)

All of these can live in DucielPerf's start-up code or in the launcher.

- **Hybrid CPUs (Intel 12th gen+):** the main thread can land on an
  E-core, halving its speed. Set the main thread's ideal processor to a
  P-core (`SetThreadSelectedCpuSets` with the efficiency class from
  `GetSystemCpuSetInformation`), and leave loader/DXVK compiler threads
  free.
- **Power throttling / EcoQoS:** opt out with
  `SetProcessInformation(ProcessPowerThrottling, ...)` and the thread
  variant, so Windows never moves the game to efficiency mode when it is in
  the background or on battery.
- **Timer resolution:** the client sleeps in its frame limiter and the
  loader (`Sleep` imported; 0x429D50). On Windows 11 the default timer
  resolution is coarse for background or non-requesting processes;
  `timeBeginPeriod(1)` (and `PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION`)
  makes those sleeps accurate, which smooths frame pacing.
- **MMCSS:** `AvSetMmThreadCharacteristics("Games")` on the main thread
  raises its scheduling class while it is the foreground game.
- **Frame pacing with DXVK:** `d3d9.maxFrameLatency = 1` reduces input lag
  when CPU-bound; a DXVK frame limiter (`d3d9.maxFrameRate`) paces better
  than the client's `Sleep`-based one.

Gains here are uneven (large on hybrid laptops, small on a desktop Ryzen),
but each is a few lines and fully reversible.

### 4.9 The DLL ecosystem

Seven DLLs from `dlls.txt` plus VanillaHelpers and the launcher patch the
same process; several hook the same functions (scene, Lua C API, event
dispatch). Measured: ClassicAPI accounts for 43 s of main-thread time inside
freezes, nampower 15 s. Each MinHook enable suspends all threads (DucielPerf
had to batch its own). Options: per-DLL hook-time accounting in the freeze
reports (already partly there), upstream fixes to ClassicAPI's hot paths
(the method cache misses on its vtables, see the 23 Nov handoff), and in
the long run fewer, merged DLLs.

---

## 5. Measurement horizons (the enablers)

1. **Packet record and replay.** Log the decrypted world stream (opcode,
   payload, timestamp) at the handler entry in a real raid; replay it
   offline into the client with the network layer stubbed (feed the
   handlers from the log at the recorded times). The result is a
   deterministic 40-man fight that runs on demand, so every change above
   gets an A/B number in minutes instead of a week. Hard parts: the login
   handshake (start replay once in world), and client-originated state
   (target, movement) that the stream expects; for render/Lua benchmarks a
   fixed camera path is enough.
2. **System-wide sampling:** Windows Performance Recorder / WPA with stack
   walking shows every thread (main, DXVK CS, loader, FMOD, the other DLLs)
   on one timeline with context switches, which is where E-core placement,
   lock waits and page faults become visible. Free and needs no code.
3. **Instrumented timeline:** Tracy (builds for 32-bit Windows) driven by
   DucielPerf's existing counter hooks gives a zoomable per-frame view of the
   same sections `/dperf wr` reports, plus the worker threads once 4.3 lands.
4. **Differential testing harness** (4.2): run original and replacement on
   the same input, compare, log. Makes rewrites and threading verifiable.
5. **DXVK HUD and Vulkan tools** (4.5) for the draw/GPU side.

---

## 6. Moonshots (listed so their cost is known)

| Idea | Why it is tempting | Why it is hard |
|---|---|---|
| Replace Lua 5.0 with LuaJIT + 5.0 compatibility layer | 5-50x on addon code | different object layout, `arg` varargs, `table.getn`, `gfind`, and the engine pokes Lua internals; every C API function in WoW.exe would need porting |
| Replace the renderer behind CGxDevice with a modern batched Vulkan/D3D11 one | instancing, GPU culling, one draw per material | the M2/WMO/terrain code issues state and draws directly; rewriting is months |
| Full reimplementation (benilla, Rust) | 64-bit, threads, modern everything | a whole client; useful today as documentation (benilla-re) |
| 64-bit helper process (asset cache, decoding) via shared memory | more RAM for assets | the OS file cache already does most of it; shared-memory windows eat the same 32-bit address space |

---

## 7. Suggested order

1. Cheap and certain: OS scheduling (4.8), DXVK HUD reading, `shadowLOD 0`
   recommendation, asset audit scan (4.6).
2. Enabler: packet record/replay (5.1) and the differential harness (5.4).
3. Algorithmic: chunk loop limited to the view (4.1a), M2 off-screen skip
   and animation LOD (4.1b), UI quad batching (4.1c).
4. Codegen: SIMD bones and culling (4.2), then the Lua VM hot functions.
5. Memory: allocator swap (4.4), then Lua pool (Phase 3).
6. Threading: parallel M2 animate (4.3a), packet inflate on the network
   thread (4.3c).
7. Ecosystem and addon APIs: structured combat events, tooltip-free buff and
   item APIs, unit-event registration (4.1d, 4.7).

Each step should land behind a `ducielperf.cfg` switch with a frame counter,
as DucielPerf already does, so its gain is measured before it is on by
default.
