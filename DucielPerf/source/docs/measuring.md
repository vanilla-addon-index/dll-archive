# Measuring: DXVK HUD, dxvk.conf, WPR/WPA and Tracy

How to get numbers for the render path (horizons §4.5) and the measurement
enablers (horizons §5, points 2, 3 and 5) on this install: WoW 1.12.1 in
`D:\OctoWoW`, DXVK **v2.7.1-1-gplasync** as `d3d9.dll` (x86, gcc 15.2.0 build,
from `WoW_d3d9.log`), NVIDIA RTX 3070, driver 610.74.

Every DXVK statement below was checked in the v2.7.1 source (tag `v2.7.1` of
doitsujin/dxvk) and in the gplasync patch `dxvk-gplasync-2.7.1-1.patch`;
file names are given so they can be checked again after an update.

| Question | Tool | Section |
|---|---|---|
| How many draws, render passes, submissions per frame? Does the main thread wait on DXVK or on the GPU? | DXVK HUD | 1 |
| Which dxvk.conf options change frame pacing or the 32-bit memory? | dxvk.conf | 2 |
| Which thread runs where, who wakes whom, page faults, loader, other DLLs | WPR + WPA | 3 |
| Per-frame zoomable view of DucielPerf's own sections | Tracy (Tracy build) | 4 |

---

## 1. DXVK HUD

### Turning it on for this install

The game is started by `Octowow.bat` -> `maximize-wow.ps1` -> `VanillaFixes.exe`
-> `WoW.exe`, so an environment variable has to be set before that chain.
Two ways:

- **dxvk.conf (simplest, stays until removed):** add to `D:\OctoWoW\dxvk.conf`

  ```
  dxvk.hud = fps,frametimes,drawcalls,submissions,cs,pipelines,memory,gpuload
  ```

  `dxvk.hud` "behaves like the DXVK_HUD environment variable if the environment
  variable is not set" (dxvk.conf, 2.7.1). Remove the line, or comment it out,
  when done: the HUD draws every frame and costs a little itself.
- **Environment, one session only** (PowerShell in `D:\OctoWoW`):

  ```powershell
  $env:DXVK_HUD = 'fps,frametimes,drawcalls,submissions,cs,pipelines,memory,gpuload'; .\Octowow.bat
  ```

Check `WoW_d3d9.log` after the start: the `Effective configuration` block lists
every dxvk.conf option DXVK accepted (a misspelt key is not listed).

`scale=0.8` shrinks the HUD; `full` enables every item (too much to read).

### What each item means (DXVK 2.7.1, `src/dxvk/hud/dxvk_hud_item.cpp`)

| HUD line | What it counts | What to read from it in WoW |
|---|---|---|
| `Draw calls: N (M)` | Vulkan draw calls per frame (`CmdDrawCalls`); `(M)`, shown only when larger, adds the draws DXVK merged into those calls (`CmdDrawsMerged`) | Main input for batching / instancing (horizons §4.5). Compare with `/dperf wr`'s model and doodad counts at the same spot |
| `Render passes` | render passes per frame | Stable in WoW (world, UI); a jump means a render target switch per object (glow, shadows) |
| `Barriers` | pipeline barriers per frame | Mostly texture uploads; spikes during streaming |
| `Queue submissions` | command buffers submitted per frame (max over the update interval) | Normally 1-3; higher = DXVK flushed early (large uploads, CS sync) |
| `Queue syncs: n (x ms)` | times the CPU waited for the GPU, and how long | Non-zero = GPU-bound or an app readback. In Stormwind this should be 0: the client is CPU-bound |
| `CS chunks` / `CS syncs: n (x ms)` / CS load | (`cs`) work chunks the main thread handed to the `dxvk-cs` thread; times the main thread **waited** for that thread | **The DXVK cost the main thread pays.** CS syncs > 0 every frame = a lock/readback (e.g. `Lock` on a busy buffer). CS load near 100 % = the CS thread is the bottleneck, not WoW |
| `Graphics pipelines` / `Graphics shaders` | total pipelines and shaders compiled so far | Grows while new zones and effects appear; a step at the same time as a hitch is pipeline compilation (gplasync compiles asynchronously, see 2.3) |
| `Vidmem heap n` / `Sysmem heap n: A MB (p %) U MB used` | (`memory`) device memory allocated / used per Vulkan heap, `p` = share of the driver budget | VRAM and pinned host memory, **not the process address space** (see 1.2) |
| `GPU load` | estimated GPU busy share ("may be inaccurate", README) | Low (<50 %) at low fps = CPU-bound, as measured |
| `frametimes` graph | frame time graph with min/max | Pacing: compare limiters (2.2) on it |

### 1.1 A reading at the reference spot

Use the spot of `docs/world-render-analysis.md` (Stormwind Trade District,
x -8846.2 y 646.9, same camera) so the numbers line up with `/dperf wr 5`:

1. Stand still 10 s (pipelines stop growing).
2. Note draw calls, render passes, submissions, CS syncs, queue syncs, GPU load.
3. Run `/dperf wr 5` at the same time; doodads/M2 counts give draws per object.
4. Repeat with `farclip` 1000 and `shadowLOD 0` (the 0.9.20 table runs 3 and 4).

A raid fight is the same reading with 40 players in view. Draw calls rising
with the player count, with CS load and GPU load low, says batching / fewer
state calls is the lever; CS syncs per frame say a DXVK-side wait is.

### 1.2 Memory: what the HUD does not show

WoW.exe is large address aware (PE characteristics 0x12F): 4 GB of address
space shared by the client, every DLL, and DXVK (which runs in-process). The
HUD's `memory` line is Vulkan heap memory. Host-visible allocations are
mapped into the 4 GB, but the HUD does not separate them, and it shows
nothing of the client's own heaps or DXVK's CPU-side data.

For the address space use one of:

- Process Explorer: `Virtual Size` and `Private Bytes` columns for WoW.exe.
- VMMap (Sysinternals) on WoW.exe: `Free` row = what is left. Its largest free
  block is what fails first (fragmentation).
- WPR with this profile (section 3): `VirtualAlloc` with stacks shows who
  reserves address space (DXVK, the client, the other DLLs) over time.

`allocations` (HUD) lists DXVK's chunk suballocation per memory type: useful
only for DXVK's own fragmentation.

---

## 2. dxvk.conf options worth testing

Current `D:\OctoWoW\dxvk.conf` (effective config in `WoW_d3d9.log`):
`d3d9.enableDialogMode = True`, `dxvk.enableGraphicsPipelineLibrary = Auto`,
`dxvk.trackPipelineLifetime = True`, `dxvk.numCompilerThreads = 4`,
`dxvk.allowFse = True`, `d3d9.dpiAware = False`, plus the built-in
`dxvk.hideIntegratedGraphics = True`.

Test one option at a time, same spot, same time of day, `/dperf wr 5` and HUD
frametimes before and after. `D:\OctoWoW\dxvk.conf` is read at game start
only.

### 2.1 `d3d9.maxFrameLatency`

How many frames the CPU may queue ahead of presentation.
`src/d3d9/d3d9_swapchain.cpp` (`GetActualFrameLatency`):
effective latency = min(application latency, `d3d9.maxFrameLatency` if set,
back buffer count + 1). The application value for D3D9 is
`DefaultFrameLatency = 3` (`d3d9_device.h`) unless the game calls
`SetMaximumFrameLatency`, which 1.12 does not (it is a D3D9Ex call). `0` (the
default) means "no extra cap". Supported values 0-16.

| Value | Expect |
|---|---|
| 0 (default) | up to 3 frames queued: smoothest when the GPU is the limit, most input lag |
| 1 | the main thread waits in `Present` until the previous frame was presented: lowest input lag. When CPU-bound (Stormwind, raids) costs little throughput. **Recommended first test.** |
| 2 | middle ground if 1 shows uneven frame times |

Where the wait shows: `SyncFrameLatency` blocks the main thread inside
Present, so DucielPerf counts it as `present` / swap time
(`docs/ui-frame-cost-analysis.md`: Present on DXVK includes frame pacing).
Compare world and UI sections, not `present`, between runs. In WPA (3.3) the
main thread's wait is readied by `dxvk-frame` or `dxvk-queue`.

### 2.2 `d3d9.maxFrameRate` vs the client's limiter

There is **no frame-rate CVar in WoW.exe 1.12.1** (no `maxFPS` string in the
binary). On this install the in-game cap comes from **ClassicAPI.dll**
(`src\gx\MaxFps.cpp`, CVars `maxFPS`, `maxFPSBk`, `maxFPSLoading`,
`useMaxFPS`, `useMaxFPSBk`), plus vsync (`gxVSync`, not set in Config.wtf,
so its default; 59-60 fps in the 0.9.20 Stormwind runs is that cap at 60 Hz).

DXVK's limiter (`d3d9.maxFrameRate`, `src/util/util_fps_limiter.cpp`,
`src/util/util_sleep.cpp`, `src/dxvk/dxvk_presenter.cpp`):

- `-1` off, `0` default (limits to the refresh rate only when vsync is on and
  the display mode differs from the game's), `n` = cap at n fps.
- It runs on DXVK's presenter side, not on the main thread: with
  `VK_KHR_present_wait` (supported here: `presentWait : 1` in
  `WoW_d3d9.log`) on the `dxvk-frame` thread, "to align it as closely with
  scanout as we can". The main thread is held back through the frame-latency
  wait (2.1), so the cap and `maxFrameLatency` work together.
- It sleeps with `NtDelayExecution` after raising the timer resolution to the
  maximum (`NtSetTimerResolution`), then busy-waits the last part: accurate
  to well under a millisecond.

Test protocol (60 fps cap on a 60 Hz screen is not a test: use e.g. 100 or
your refresh rate minus 3, with vsync off):

1. A: ClassicAPI `maxFPS N`, `useMaxFPS 1`, `d3d9.maxFrameRate` unset.
2. B: ClassicAPI `useMaxFPS 0`, `d3d9.maxFrameRate = N`.
3. Same spot, HUD `frametimes`: compare the min/max spread and the shape of the
   graph, and `/dperf wr 5`'s slowest frame. Optionally with
   `d3d9.maxFrameLatency = 1` on both.

Never both limiters at once: they beat against each other. Background fps
(`maxFPSBk`) has no DXVK equivalent; keep ClassicAPI for that if wanted.

`dxvk.latencySleep = True` (DXVK's own latency reduction) "will not have any
effect in games with built-in frame rate limiters", and NVIDIA's
`VK_NV_low_latency2` path is not used in 32-bit applications by default
(`dxvk.disableNvLowLatency2 = Auto`). Only worth a try in run B, with no other
limiter.

### 2.3 32-bit memory options in this DXVK version

What exists in 2.7.1 for address space and memory (from `dxvk.conf`,
`src/d3d9/d3d9_options.cpp`, `src/dxvk/dxvk_options.cpp` and the gplasync
patch). Several 32-bit savings are **built in, not options**: smaller
host-visible chunks (`dxvk_memory.cpp`: chunk size /16 on 32-bit instead of
/4), 4x instead of 16x staging memory in flight (`d3d9_device.cpp`), a 4 MB
descriptor heap (`dxvk_descriptor_heap.cpp`), at most 16 compiler workers
(`dxvk_pipemanager.cpp`). Nothing to set for those.

| Option | Default | What it does (source) | Test? |
|---|---|---|---|
| `dxvk.trackPipelineLifetime` | Auto = on for 32-bit (off on RADV) | frees pipeline libraries aggressively "to save memory and address space"; no effect without GPL | Already `True`. Keep |
| `dxvk.numCompilerThreads` | 0 = all cores, capped at 16 on 32-bit | shader compiler threads (each one: a stack and compiler state in the 4 GB) | Already 4. 2-3 saves a little more address space, at the cost of longer compile bursts when entering new zones |
| `d3d9.textureMemory` | 100 (MB) | only compiled into 32-bit Windows builds (`D3D9_ALLOW_UNMAPPING`, `d3d9_mem.h`): how much managed / system-memory texture data stays **mapped** in the address space; above it, least recently used textures are unmapped down to 3/4 of the limit (`UnmapTextures`, `d3d9_device.cpp`). "Does not impact actual memory consumption or texture quality" | Only if address space runs out: lower (e.g. 64) = less mapped, more remapping. dxvk.conf: "do not change this unless you have a very good reason" |
| `dxvk.enableGraphicsPipelineLibrary` | Auto | GPL compiles at shader load instead of draw time; gplasync README: GPL "can increase VRAM usage" | `False` to compare memory; expect more stutter unless async covers it |
| `dxvk.enableAsync` (gplasync) | **true** in the 2.7.1-1 patch (`getOption<bool>("dxvk.enableAsync", true)`); `DXVK_ASYNC=0` disables it | draws with a not-yet-compiled pipeline are skipped while it compiles in the background (the README's "enabled with DXVK_ASYNC=1" is older than the code). The patch's state cache option is gone since v2.7-1 | Leave on; turn off only to see whether a glitch comes from async |
| `dxvk.enableMemoryDefrag` | Auto | video memory defragmentation; gplasync README: "might cause some graphical glitching when combined with async", try `False` if glitches appear after a long session | Only for long-session glitches |
| `d3d9.maxAvailableMemory` | 4096 (MB) | the value reported by `GetAvailableTextureMem`; changes no allocation | No |
| `dxvk.maxMemoryBudget` | 0 | caps the VRAM budget; "*only* intended to be a debug option, expect severe performance degradation" | No |

After any change, compare address space (1.2) after the same 30-minute
session, not only the HUD.

---

## 3. Windows Performance Recorder / Analyzer

Profile: [docs/wpr/ducielperf.wprp](wpr/ducielperf.wprp) (checked with
`wpr -profiledetails` on WPR 10.0.26100). It records, for every process:
context switches and ready-thread events with stacks, 1 kHz CPU samples with
stacks, thread priority and ideal processor changes, CPU configuration,
hard faults (with stacks) and all page faults, VirtualAlloc with stacks,
working set, image loads, disk and file I/O (stacks on reads), DPC/ISR, and
the GPU queue and present (DxgKrnl, DXGI). The keyword, stack and provider
names are those of Windows' built-in CPU, GPU, DiskIO, FileIO and
VirtualAllocation profiles.

`wpr.exe` ships with Windows (10.0.26100 here). **WPA is not installed on
this machine**: get "Windows Performance Analyzer" from the Microsoft Store
(or the Windows ADK, Windows Performance Toolkit only).

### 3.1 Recording

Elevated PowerShell (ETW kernel tracing needs admin), game already in the world:

```powershell
wpr -start D:\ducielperf\docs\wpr\ducielperf.wprp!DucielPerf -filemode
```

Play the scene 20-60 s. Mark moments so they are easy to find
(`wpr -marker` puts a named event on the timeline):

```powershell
wpr -marker "pull"
```

```powershell
wpr -stop D:\traces\wow-stormwind.etl
```

For freezes that cannot be planned, start without `-filemode` (ring buffer
in memory, keeps the last tens of seconds) and run `wpr -stop` right after the
freeze; DucielPerf's freeze report (`Logs\ducielperf_freezes.log`) gives the
time and the stack to look for. A frame that does not end is reported while it
lasts (1.2, after 4, 15 and 60 s: `still frozen` in the header), so a game that
had to be killed leaves one too, with every thread's stack.

Keep recordings short: CSwitch, ReadyThread and sampling stacks on every
thread of the system make hundreds of MB per minute. `wpr -cancel` drops a
recording.

### 3.2 Opening it

1. Open the `.etl` in WPA. Trace -> Configure Symbol Paths: add the Microsoft
   symbol server (`srv*C:\symbols*https://msdl.microsoft.com/download/symbols`)
   for Windows DLLs, then Trace -> Load Symbols. WoW.exe, DXVK and the other
   DLLs have no PDBs here (DucielPerf is linked with `-s`): their frames show
   as `module!0x...` offsets, which is enough to tell modules apart and to
   look an address up with `tools/dis.sh`.
2. Filter to WoW.exe: right-click it in any table -> Filter To Selection.

### 3.3 The views

**Threads on one timeline:** Computation -> CPU Usage (Precise) ->
"Timeline by Process, Thread". Add the columns `New Thread Id`,
`New Thread Name`, `New Thread Start Module`, `New Thread Start Function`,
`Cpu`, `Ready (us)`, `Waits (us)`, `Readying Process`, `Readying Thread Id`,
`Ready Thread Stack`, `New Thread Stack`. Telling WoW.exe's threads apart:

| Thread | How to recognise it |
|---|---|
| Main | start module WoW.exe, the highest CPU time of the process; the thread that runs `d3d9.dll` calls |
| Async loader | start function WoW.exe 0x443360 (`docs/loading-screen-analysis.md`); many short runs with `Sleep(1)` waits |
| Network | WoW.exe thread sitting in `select` (loop at 0x5BCE70) |
| DXVK | named by DXVK (`SetThreadDescription`, `src/util/util_env.cpp`): `dxvk-cs` (turns the main thread's D3D9 calls into Vulkan), `dxvk-submit`, `dxvk-queue`, `dxvk-frame` (present wait and the frame limiter), `dxvk-shader-*` (compiler threads, 4 here), `dxvk-descriptor` |
| FMOD | start module fmod.dll |
| Other DLLs | start module ClassicAPI.dll, nampower.dll, UnitXP_SP3.dll, ducielperf.dll (watchdog, Lua cache writer, info log), ... |

**Who waits on whom:** select the main thread, sort by `Waits (us)`, group by
`Readying Thread Id`. Long waits readied by `dxvk-frame` / `dxvk-queue` =
frame latency or limiter (2.1, 2.2); by `dxvk-cs` = a CS sync (HUD `CS syncs`);
by the loader = the loading-screen polling; by a thread of another DLL = a
lock held in that DLL. `Ready (us)` = time the thread was runnable but had no
CPU: high values on the main thread mean CPU contention (other threads, other
programs), not WoW work.

**CPU placement (P/E cores, migration):** same table, group by thread, then
by `Cpu`. A main thread spread over many CPUs migrates; on a hybrid Intel
CPU find which CPU numbers are efficiency cores (Trace -> System
Configuration lists the processors from the `CpuConfig` events; the CPU's
documentation gives the P/E numbering if it is not shown there) and how
much of the main thread ran on them. Horizons §4.8 lists the fixes (CPU sets, EcoQoS opt-out).
`IdealProcessor` and `ThreadPriority` events show changes made by Windows or
by a DLL.

**CPU samples:** Computation -> CPU Usage (Sampled) -> "Utilization by
Process, Thread, Stack": where the main thread's time goes by module
(WoW.exe vs d3d9.dll vs ClassicAPI.dll vs ducielperf.dll ...). This is the
system-wide check of DucielPerf's own counters, and the per-DLL hook cost of
horizons §4.9.

**Page faults:** Memory -> Hard Faults (by process, thread, file, with
stacks): hard faults on the main thread during play = reading MPQ data or
paged-out memory on the frame path. Soft faults (from `AllFaults`) are in
the memory page fault tables; many on the main thread right after a zone
change are normal (new allocations being touched).

**Address space and commit:** Memory -> VirtualAlloc Commit LifeTimes /
Virtual Memory Snapshots, grouped by the allocation stack's module: who
reserves and commits (d3d9.dll vs WoW.exe vs the others), and when.

**Loader and DLLs:** System Activity -> Images: every DLL loaded into
WoW.exe with its time, base and size (a late load during play, e.g. a
driver component, is a hitch candidate).

**GPU:** Video -> GPU Utilization: the GPU queue packets from DXVK's
submissions, next to the CPU timeline. Gaps on the GPU while the main
thread is busy = CPU-bound (expected).

**Disk/file I/O:** Storage -> File I/O and Disk Usage, filtered to WoW.exe:
which MPQ reads happen during play and on which thread.

### 3.4 With DucielPerf's numbers

Match times by `wpr -marker` or by the time in `Logs\ducielperf_reports.log`
(`/dperf wr 5`). WPR sees modules and threads but not the client's sections
(world update, M2 animate, ...); DucielPerf sees sections on the main thread
but not the other threads: use both on the same run. Tracy (section 4) is
built without system tracing, so it can run during a WPR recording.

---

## 4. Tracy

### 4.1 Evaluation: built

Tracy (wolfpld/tracy) **0.15.0**, client only, fits the Zig build cleanly:

- `public/TracyClient.cpp` is one translation unit and compiles with Zig 0.16.0 for
  `x86-windows-gnu`, `-O2 -std=c++17 -fno-exceptions -fno-rtti` (the flags of
  DucielPerf's own code). Under `-Wall` it gives one warning (an unused
  private field); the build gives it `-Wno-everything` like the other
  third-party code (MinHook, libdeflate).
- It links with two more import libraries, `ws2_32` and `secur32`
  (`GetUserNameExA`, sent to the profiler in the session info). No dbghelp
  (call stacks are off).
- The release DLL is unchanged: Tracy is in the DLL only with
  `./build.sh tracy`. In the normal build every Tracy call is an empty
  inline function: same size as master's DLL (1,165,312 bytes at 0.9.64).
  The Tracy build is 1,325,056 bytes (+160 KB).
- Tests: `tests/test_sitetimer_tracy.cpp` runs every site timer case (every
  calling convention, an x87 result in st0 crossing the exit stub, recursion
  past the shadow stack, another thread, switching a site back) with the
  Tracy client running and zones really queued, then the counter zone rules
  (an end that is not the newest zone's, a wrong start time, no zone open,
  more than 64 open). It passes, with the rest of
  `tests/run_tests.sh`.

Why the build is separate, with the cfg key on top, and not in every release:
the Tracy client brings a listening socket, two threads and 158 KB, which
players gain nothing from. A cfg key alone would still ship all of that.

Client settings (`build.sh`, `TRACY_DEFS`), and why:

| Define | Why |
|---|---|
| `TRACY_MANUAL_LIFETIME` + `TRACY_DELAYED_INIT` | nothing runs at DLL load (no threads under the loader lock); started by DucielPerf at the first SceneEnd, only with `tracy=1` |
| `TRACY_TIMER_QPC` | QueryPerformanceCounter time, the site timer's own clock; avoids Tracy's invariant-TSC check, which ends the process with a message box when it fails |
| `TRACY_ON_DEMAND` | nothing is collected until a profiler connects |
| `TRACY_ONLY_LOCALHOST`, `TRACY_NO_BROADCAST` | listens on 127.0.0.1:8086 only, no UDP announce on the network |
| `TRACY_NO_CRASH_HANDLER` | DucielPerf's watchdog and the other DLLs keep their exception handling |
| `TRACY_NO_SAMPLING`, `TRACY_NO_CALLSTACK`, `TRACY_NO_SYSTEM_TRACING`, `TRACY_NO_CODE_TRANSFER`, `TRACY_NO_VSYNC_CAPTURE` | no ETW session, no admin need, no conflict with a WPR recording: the system view is WPR's job |

### 4.2 What it shows

- One Tracy frame per rendered frame (`FrameMark` in the SceneEnd hook, after
  `fstats::onFrameEnd`): frame time graph, frame-by-frame zoom.
- Main thread (`WoW main`), zones nested as the client nests the calls:
  - **site timer** calls while they are timing: the world render / world
    update sections of `/dperf wr` (wr_counters, plus the per-chunk calls with
    wr_deep), named like the report (`wrScene`, `wrDoodadShadow`, `wmPass3`,
    ...). When several call sites feed one counter, each zone is
    `counter/site` (`wrModels/M2_Draw0`, `wrWorldPrep/Prep_View2`, ...), so
    Tracy's statistics keep them apart; the report's line is their sum. The
    callee's address (e.g. `0x6D78F0`) is the zone's function field, as the
    docs name each site.
  - **framestats detours**, named like the counters: `packet`, `uiUpdate`,
    `uiOnUpdate`, `uiLayout`, `uiResize`, `uiLayoutQueue`, `uiRender`,
    `uiBatch`, `worldRender`, `worldUpdate`, `chatBubbles`, `gc`, `fileRead`,
    `fileFind`, `decompress`, `modelOpen`, `modelProcess`, `textureLoad`,
    `textureDone`, `diskCheck`, and the floating text parts (`ftPass`,
    `ftUpdate`, `ftRender`, `ftSpawn`, ...). These follow the frame counters
    (`framestats=1`, counting on).
  - `present`: the whole GxScenePresent call (EndScene, the GPU sync, D3D9
    Present, with the frame mark inside it), where DXVK's frame latency and
    frame limiter waits show (2.1, 2.2).

How the detour zones are made: `fstats::begin(Counter)` (`framestats.h`)
opens a zone named after the counter, and `fstats::end` closes it only when
the newest open counter zone has the same counter and start time, so a
call that does not reach its `end` cannot unbalance the zones. The two
counted calls without a matching `end` (roster coalescing, the floating text
screen rectangle) keep plain `begin()` and have no zone.

Not shown:

- Lua: script time is counted through other hooks (scripttime, luacalls),
  not through `begin`/`end`; Lua handlers run inside `packet`, `uiOnUpdate`
  and the other zones that call them, without zones of their own.
- Other threads: the DXVK, loader and FMOD threads are not instrumented. WPR
  shows them; Tracy shows the main thread's sections.

### 4.3 Using it

1. `./build.sh tracy`, then copy `build\ducielperf.dll` over
   `D:\OctoWoW\dll\ducielperf.dll` (keep the release one aside; a plain
   `./build.sh` makes it again).
2. In `D:\OctoWoW\ducielperf.cfg`: `tracy=1`, with `framestats=1` and
   `wr_counters=1` (the site and detour zones exist only while the frame
   counters count; `present` and the frame marks always).
   `Logs\ducielperf.log` says `tracy: on ...` at start and
   `tracy: client started` at the first frame.
3. Get the Tracy profiler **0.15.x** for Windows (the Tracy GitHub release).
   Other versions refuse the connection (protocol version). Start it,
   connect to `127.0.0.1`.
4. Leave `wr_deep` off while profiling, except for counts: ~90,000 timed calls
   a frame (world-render-analysis 0.9.20) are ~180,000 Tracy events a frame.

Cost: with `tracy=0` in a Tracy build, one predictable branch per timed call
and per frame. With `tracy=1` and no profiler connected, a few more instructions
per zone (`active` is false). Connected: Tracy's queue write per zone begin and end, on top
of the site timer's two QPC reads.

## Benchmark loop (0.9.66)

A replay benchmark run is one game session: after the world entry the DLL replays the
recording, writes `Replays\Results\bench_<date>.txt` / `bench_runs.csv` / `bench_parts.csv`,
ends the game (`netplay_exit=1`) and counts `netplay_runs` down (the last run sets
`netplay=0`). `tools\bench-loop.ps1` relaunches the game (through `maximize-wow.ps1`) until
`netplay` is 0; `netplay_autologin=1` (set by the script) has the DLL pass the login and
character screens as Enter does, with what the login screen already holds (saved account,
the AutoLogin glue add-on): `AccountLogin_Login()` once the login screen has been up for a
second with an account name, `CharacterSelect_EnterWorld()` once the character list has been
up for a second; no dialog over either. Logged as `netplay: autologin: ...` in
`Logs\ducielperf.log`.

```powershell
powershell -ExecutionPolicy Bypass -File tools\bench-loop.ps1 -Runs 6
powershell -ExecutionPolicy Bypass -File tools\bench-loop.ps1 -Runs 6 -Set wr_m2=0
```

The recording and fight are the ones last chosen with DucielReplay's *Benchmark* button
(`Replays\bench.txt`). The script stops when a session ends without using a run (login
failed), or when one lasts more than `-TimeoutMin` (15) minutes, leaving the game open.
