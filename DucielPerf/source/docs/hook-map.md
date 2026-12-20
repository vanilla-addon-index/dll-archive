# Hook map: who patches what, and what it costs (P17, 28 Nov 2026)

Task P17 (§4.9 of `docs/wow-1.12-performance-horizons.md`). The game was not
running, so sections 1-4 are built from what exists offline: the DLL files in
`D:\OctoWoW`, the other DLLs' logs, the repo's own docs, and the 2,914 freeze
reports written since ClassicAPI.dll was last replaced (23 Nov 08:41) in
`Logs\ducielperf_freezes.log`. The runtime part (live prologue and IAT scan,
per-DLL time in a city, a raid and a `/reload`) is the two debug commands of
section 5, built (0.9.67 work, tested on a test program) but **not yet run in
the game**: their results go in section 6.

## 1. Who can patch, and how

From each DLL's imports and embedded strings (scanner:
`hookscan.py`, kept outside the repo).

| DLL | Patching code | Pauses all threads per hook? | Known patches (from repo docs and logs) |
|---|---|---|---|
| ClassicAPI | MinHook (own copy) | yes (Toolhelp + `SuspendThread`) | 0x764330 (UI update callback), 0x76B2C0 `CSimpleFrame::OnLayerUpdate` (RunnerHook), call site 0x765799, several 0x76B2C0 call sites; replaces Lua globals (`tinsert`, `UpdateAddOnMemoryUsage`...) |
| ducielperf | MinHook | yes, but batched since 0.9.46 (`hooks: 22 changes applied at once in 1.0 ms`) | ~many: framestats counters, methodcache (0x7020B0 / resolvers), packet stats (0x537AA0), 0x483460 timing, 0x482EA0 worldmarkers... |
| nampower | hadesmem detours (until 4.x; **MinHook since 5**, see section 8) | yes | `OnChatMessage` patch at 0x49DB9F (its log); hook init takes **1.5 s** (22:46:36.513 -> 38.051 on 27 Nov) |
| perf_boost | hadesmem detours | yes | 0x483460 scene (detour), 0x68414D (6-byte jump to 0x1001FDC0) |
| SuperWoWhook | own detours (`WriteProcessMemory`) | yes | not documented; static refs to 0x49DB9F, 0x768ED0 |
| VanillaHelpers, VanillaMultiMonitorFix, AuctionQueryThrottle | `VirtualProtect` + Toolhelp/`SuspendThread` (MinHook-like) | yes | few targets (30 / 4 / 30 static refs) |
| UnitXP_SP3 | `VirtualProtect` only (UPX-packed); **MinHook since v91**, 21 hooks, not packed (section 8) | no | 2 static refs |

Six DLLs carry their own thread-pausing hook engine. Each pause walks every
thread (DucielPerf measured ~250 ms for one-by-one enables, see
freeze-triage §5). DucielPerf has fixed its own; the others pause once per
hook at start-up (nampower's 1.5 s init is the visible one).

### Static scan: why it is not the map

Each DLL's code and data were searched for WoW.exe `.text` addresses that
are a function start or a call instruction. Result: ClassicAPI 1,510,
ducielperf 724, SuperWoW 278, nampower 218, perf_boost 90. These are
mostly functions the DLLs *call* (the Lua C API at 0x6F3xxx is in every
list), plus ASCII text that looks like addresses. 340 addresses appear in
two or more DLLs. Only the live bytes tell a hook from a call, hence
section 5. Candidate overlaps worth checking first at runtime (known hook of
one DLL, referenced by another):

| Address | What | DLLs |
|---|---|---|
| 0x483460 | world scene | perf_boost (detour), ducielperf (timing) — known, works |
| 0x76B2C0 | `CSimpleFrame::OnLayerUpdate` | ClassicAPI (RunnerHook), ducielperf (framestats chains through it) — known, works |
| 0x765799 | 2nd layout pass call site | ClassicAPI (patched call), ducielperf (times it) — known |
| 0x7020B0 / 0x702000 | frame `__index` / method table lookup | ClassicAPI, ducielperf (methodcache) |
| 0x537AA0 | `NetClient::ProcessMessage` | ClassicAPI, ducielperf (packet stats) |
| 0x49DB9F | chat message handler | nampower (patch), SuperWoW |
| 0x768ED0 | layout pending pass | ClassicAPI, SuperWoW, ducielperf |

## 2. Main-thread time by module in freezes (23-27 Nov)

Self time = watchdog samples whose instruction pointer is in the module
(20 ms each). 2,914 reports, 838 s sampled (frames >= 150 ms).

| Module | All freezes | Frames 0.15-3 s | `/reload` / login (>= 3 s) |
|---|---|---|---|
| WoW.exe | 197.8 s | 189.7 s | 8.2 s |
| ntdll (waits, heap, I/O) | 175.7 s | 169.8 s | 5.9 s |
| **ducielperf** | **69.7 s** | 68.4 s | 1.3 s |
| **ClassicAPI** | **65.7 s** | 60.4 s | 5.3 s |
| nampower | 10.6 s | 10.6 s | 0.1 s |
| UnitXP_SP3 | 2.6 s | | |
| VanillaHelpers | 0.4 s | | |
| SuperWoWhook, perf_boost | ~0 | | |

(The `/reload` column under-counts: those reports list only the top
instruction addresses.)

Per day, ClassicAPI is 5-15% of sampled freeze time, ducielperf 2-10%,
except **27 Nov: ducielperf 42.9 s of 438 s**, the benchmark day
(replay loops, logins). About half of ducielperf's freeze time is in frames
with > 20 ms of `decompress` (its libdeflate replacement doing the engine's
inflate work: replaced work, not overhead); the rest is not attributed
(no symbols for the builds of that day). The ClassicAPI 43 s quoted in §4.9
came from the triage's category count over 15-23 Nov, mostly with the
previous ClassicAPI build; the figures here count instruction-pointer
samples with the current build only, so they are not directly comparable.

City / raid / `/reload` outside freezes: **not measured**; the watchdog
only samples frames over the threshold. Needs section 5's sampler.

## 3. ClassicAPI's time: which functions

ClassicAPI.dll has no symbols; functions were found by prologue and named
from their registration code where possible. Its freeze time is almost all
**below its own Lua C functions** (`luaD_precall` -> ClassicAPI), not in
its engine hooks:

| Self time | Where (ClassicAPI.dll+) | What it is |
|---|---|---|
| 8.2 s | 0xC4861 (hot 0xC48DE) | string hash / compare (SSE `pcmpeqb`, calls `strlen`-like 0x149FF0 and 0x28A17); reached from 0xD7027 -> 0x6936B -> 0x68F10 |
| 7.5 + 2.4 + 2.3 + 0.9 s | 0x28A17..0x28D0F | string helpers called by the above |
| 4.2 + 0.7 s | 0x149FB0, 0x14A000 | CRT `strlen` / `memchr` |
| 4.2 + 0.9 s | 0x7E0D7, 0x7E06F | identifier scanner (`_`, `a-z`, `A-Z`); 143 reports, all with no Lua running, beside file I/O and decompress: a parser at load time |
| 4.7 + 3.5 s | 0x6DFC4, 0x6E87D | not identified |
| 3.3 s | 0x30613 | under PerfLog.lua and pfUI `panel.lua` (see below) |

Inclusive (on the stack): 0xD7027 (a generic C-function trampoline: every
ClassicAPI Lua function goes through it, `call [esi]`), 0x6936B, 0x68F10
(wrappers over the client's Lua API 0x6F3xxx). So the cost is per call of
ClassicAPI's Lua functions, paid in name hashing.

Lua callers seen in those reports (Lua line at >= 20% of a report):

- **`tinsert` / `table.insert` replaced by ClassicAPI** (C function
  ClassicAPI+0xD6D39, registered next to `"insert"` / `"tinsert"` from
  `src\table\...`): pfQuest `database.lua` (27 reports on the hottest page).
  The client's own `tinsert` is a plain C function; ClassicAPI's version goes
  through the trampoline and string hashing per call.
- **`UpdateAddOnMemoryUsage`** (ClassicAPI+0x10E59): PerfLog.lua and pfUI
  `modules/panel.lua` (memory display). Walks every addon's memory.
- aux-addon `core/cache.lua` (via the client's 0x7FBCF0) on the same
  pages.

The methodcache misses of the 23 Nov handoff (~1 million, ClassicAPI
animation methods, vtable outside WoW.exe) are the same family: ClassicAPI's
own classes resolve methods by name, and DucielPerf's methodcache does not
store vtables outside WoW.exe.

## 4. Ranked problems

Re-ranked 28 Nov after the first in-game run (section 6): a new first row
(ClassicAPI's per-frame cost in a raid) and UnitXP_SP3, which the freeze
logs did not show. **30 Nov: rows 0 and 0b are measured and explained in
section 7** (0: pfUI's region-owned animation groups turn on a walk of every
region; 0b: UnitXP's time is the client's math functions it replaced).

| # | Problem | Evidence | DucielPerf can | Upstream (ClassicAPI / other) | Or |
|---|---|---|---|---|---|
| 0 | ClassicAPI's per-frame animation-group update (ClassicAPI+0x108880: walks a list at frame `+0x1B8` every frame) | 8.7% of the main thread in BWL (87 ms/s), 3.3% in Stormwind; this loop alone 2.1% of raid samples | Count the entries walked per frame (a read of the list, no hook) to know if it walks idle groups | Keep a list of playing groups only, not every group of every frame | |
| 0b | UnitXP_SP3 steady cost | 2.5-3.2% own code in city and raid (hot +0x1EDB0), and 8.6% in or under it in Stormwind (client code it calls), about 86 ms/s; UPX-packed | Unpack in memory and see which client functions it calls every frame (read-only) | Depends on the function (likely a per-frame scan of units or line-of-sight checks) | Check its settings: turn off features not used |
| 1 | ClassicAPI Lua functions pay a name hash per call (trampoline 0xD7027 -> 0xC4861) | 60 s self in 0.15-3 s freezes since 23 Nov; 314 reports | Nothing safe in its code. Measure per function first (section 5) | Cache the resolved function per closure (upvalue / light userdata) instead of looking it up by name per call; propose with the numbers | |
| 2 | ClassicAPI's `tinsert` replacement | pfQuest `database.lua` bulk inserts | Could restore the client's `tinsert` for `t[#t+1]`-style calls when ClassicAPI's extra behaviour is not needed — needs reading what its version adds first | Fast path for the 2-argument append | pfQuest: build tables with `t[n]=v` |
| 3 | `UpdateAddOnMemoryUsage` called by PerfLog and pfUI panel | 3.3 s, PerfLog/pfUI lines | — | — | PerfLog (own addon): call it less often; pfUI: memory panel off / longer interval |
| 4 | Six hook engines each pausing every thread at start | nampower init 1.5 s; DucielPerf's own was 250 ms before batching | Nothing (their code) | nampower/SuperWoW: batch enables (one pause), as DucielPerf 0.9.46 | Login-screen cost only |
| 5 | ClassicAPI method lookups miss DucielPerf's methodcache (vtables outside WoW.exe) | ~1 M misses (23 Nov) | Allow ClassicAPI's vtables in methodcache if its resolvers have the same shape (to check: pure function of vtable + name, tables fixed after load) | Its own per-class cache | |
| 6 | ClassicAPI identifier parser at load | 4.2 s, no Lua running, beside I/O | — | Cache parse results (what file it parses: to find) | Start-up / reload cost |
| 7 | ducielperf's own freeze time (27 Nov: 43 s) | half with libdeflate decompress | Map the rest with a symbol file per release (keep the `.pdb` that `build.sh` deletes, or a linker map) | — | Mostly replaced work |
| 8 | `ducielperf.dll+0x2C903` next to `IsBadReadPtr` in Afflican's 0.9.41 reloads | 22% of stacks | In 0.9.41, `wow::isReadablePtr` (the only `IsBadReadPtr`) has **no callers**, so 0x2C903 is probably a stale return address the stack scan picked up, or `IsBadReadPtr` came from another DLL. Build v0.9.41 with a map to check | — | Low priority (old version) |
| 9 | 18 functions hooked by 2-3 DLLs, nampower always outermost (section 6), incl. `SceneEnd` under nampower + ducielperf, `UnitGUID` under nampower + ClassicAPI, the Lua protection check under three | `/dperf hooks`, 28 Nov | Run `/dperf hooks` after each DLL update and compare; keep DucielPerf's detours chaining (they do) | nampower: document its hook list | Works today; a risk, not a cost (~7 ms/s for all stubs) |

## 5. The debug commands (built; first in-game run in section 6)

Both are read-only (nothing is patched), run on a background thread, and
write to `Logs\ducielperf_reports.log` with a one-line summary in the chat
and in `Logs\ducielperf.log`. Code: `src/modules/hookmap.cpp`, pure parts in
`hookmap_core.h`; tests `tests/test_hookmap.cpp` (decoding, diff runs,
counter) and `tests/test_hookmap_live.cpp` (the real scan and sampler on the
test program: a MinHook detour plus a second hook chained by hand must show
as `[2 trampolines] then <first detour> OVERLAP`; a redirected import and a
redirected `.rdata` pointer must be found; Windows' own API-set forwarding
must not be).

### `/dperf hooks`

For every module of the process (WoW.exe, the DLLs, drivers, Windows):

1. **Code.** Executable sections in memory against the module's file on disk,
   with the file's relocations applied for the load address. Each differing
   run is a patch: the jump or call written there (`E9`, `E8`, `EB`,
   `FF 25 [ptr]`, `push/ret`, `mov eax/jmp eax`) is followed through stubs in
   unnamed memory (MinHook relays, hadesmem stubs; up to 4 hops) to the module
   it lands in. A section where more than 1/8 of the bytes differ (a packed
   DLL unpacking itself) is listed as "not compared".
2. **Trampolines and overlaps.** Every executable range outside Windows'
   modules is searched for a `jmp` back to a patch + 1..16: the end of a
   hook's copy of the overwritten prologue. Their count is how many hooks the
   function has; a copy that starts with a jump into a DLL names the earlier
   hook (`then <module+offset>`). Two trampolines, or an earlier hook in
   another module, is marked `OVERLAP`.
3. **Pointers.** Non-executable sections: dwords that pointed into the
   module's own code in the file and now lead into another DLL (vtables,
   function tables, callback slots).
4. **Imports.** Import address table entries that differ from
   `GetProcAddress` and lead into a non-Windows module.

Report layout: per module, `N code patches, N redirected pointers, N
redirected imports`, then one line per patch:
`WoW.exe 0x76B2C0   5 bytes  jmp  -> ClassicAPI.dll+0x1234  [2 trampolines]  then ducielperf.dll+0x5678  OVERLAP`;
then patches by destination module. Takes a few seconds (it reads every
module's file).

### `/dperf modsample [seconds] [label]`

Samples the main thread every ~1 ms (high-resolution waitable timer; about
650 samples a second on the test machine) for 1-600 s, default 60. Each
sample: suspend, read EIP and the top 4 KB of the stack, resume; nothing else
while the thread is stopped. The label defaults to the zone and group size.
Report:

- self time by module (where EIP is), in % and ms per second;
- the innermost non-Windows, non-WoW DLL on the stack (a stack scan, not an
  unwind: stale return addresses can count), i.e. time spent in or under
  each DLL;
- the 40 most sampled 16-byte code lines outside Windows (for ClassicAPI:
  the per-function numbers section 3 lacks outside freezes).

It keeps running across a `/reload` (the DLL writes the report), so
`/dperf modsample 30` then `/reload` measures the reload. `/dperf modsample 0`
stops early. Cost while running: one suspend/resume of the main thread per
millisecond (a few % of a core).

### To do in the game

1. `/dperf hooks` once in the world (after all DLLs have hooked).
2. `/dperf modsample 60` standing in Stormwind.
3. `/dperf modsample 120` in a raid (or the replay benchmark).
4. `/dperf modsample 30`, then `/reload` at once.
5. Fill section 6 from `Logs\ducielperf_reports.log` and re-rank section 4.

## 6. Runtime results (28 Nov: first run 00:30-00:36, second 00:51)

`/dperf hooks` once in the world, then `/dperf modsample` in Stormwind (60 s),
Blackwing Lair with 37 players (120 s), and 30 s across a `/reload` (the UI
load took 2.0 s of it). Reports in `Logs\ducielperf_reports.log`.

**What the first version got wrong, fixed since (same day):** the stack scan
of `modsample` read nothing in the game, so its "innermost DLL" column only
repeated self time; the hooks report hit its total cap (2,048) because the
NVIDIA driver `nvoglv32.dll` rewrites its own code (948 runs), printed only
200 of WoW.exe's 1,091 patches, listed WoW.exe's import table (bound to
addresses in the file) as redirected pointers, called many Windows DLLs
"not Windows" (a name list instead of the folder), and could not name the
owner of hooks that go through a detour library's stub (shown as
`0x18xx0000 (unnamed memory)`). Self time, the hot addresses, the overlap
list and the ClassicAPI pointer lines below are not affected.

### Main-thread time by module (self time, ms per second of wall time)

| Module | Stormwind | BWL raid (37) | 30 s with a `/reload` |
|---|---|---|---|
| WoW.exe | 712 | 598 | 684 |
| d3d9.dll (DXVK) | 90 | 109 | 91 |
| **ClassicAPI** | **33** | **87** | **48** |
| ducielperf | 60 | 66 | 61 |
| Windows (ntdll, ucrtbase, kernel*) | 63 | 90 | 72 |
| **UnitXP_SP3** | **32** | **25** | **26** |
| nampower | 2.1 | 7.9 | 3.2 |
| perf_boost | 1.8 | 1.5 | 2.1 |
| SuperWoWhook | 0.5 | 1.8 | 0.5 |
| hook stubs (unnamed memory) | 2.4 | 4.8 | 2.7 |
| VanillaHelpers, fmod, AcSpecfc | < 0.5 each | | |

- **ClassicAPI is the largest other DLL and grows with the raid:** 3.3% of
  the main thread in the city, **8.7% in the raid** (87 ms per second, about
  4.5 ms of a 50 fps frame). Its hottest code is ClassicAPI.dll+0x108880..
  0x1088A0 (2.1% of all samples in the raid): a loop over a list at frame
  `+0x1B8` calling an update with the elapsed time for each entry, i.e. its
  per-frame animation-group update. Next: +0x1F620..0x1F640 (0.9%), and
  +0xC48D0 (0.3%, the string hashing of section 3).
- **The `/reload` sample** (2.0 s UI load inside 30 s) has ClassicAPI at 48
  vs 33 ms/s in the same place without one: roughly 0.4 s of ClassicAPI
  during the reload (an estimate from the difference).
- **UnitXP_SP3 takes a steady 25-32 ms/s (2.5-3.2%)**, hot spot
  UnitXP_SP3.dll+0x1EDB0; nobody had looked at it. Its code is UPX-packed
  (not compared by `/dperf hooks`).
- ducielperf's own 6% includes work it took over from the client
  (decompression, merged UI batches, Lua strings); hot spots +0x70190,
  +0x781F0, +0x3ECF0, +0x76F70 (to map with a symbol file).
- nampower, perf_boost, SuperWoW and their stubs: under 1% each.

### Hooks (second run, 00:51, fixed build: complete for WoW.exe)

WoW.exe: **1,091 code patches**, 9 redirected pointers, no redirected
imports. By destination: ClassicAPI 504, ducielperf 237, **nampower 60**
and **perf_boost 13** (through detour-library stubs in unnamed memory: all
of nampower's call one dispatcher, nampower.dll+0x45B60, so the report names
the DLL but not its per-hook function), SuperWoW 57, UnitXP_SP3 31,
VanillaHelpers 11, AuctionQueryThrottle 1, 8 inside WoW.exe itself; 6 stubs
not named, 36 byte changes (not jumps). 486 patches have a trampoline (506
trampolines). Outside WoW.exe: 4 patches in `d3dx9_43.dll`, 3 in `USER32.dll`,
1 each in `ntdll.dll` and `WS2_32.dll`; `nvoglv32.dll` (the NVIDIA driver)
rewrites its own code (capped at 2,048 runs, not hooks); `fmod.dll` and
`UnitXP_SP3.dll` are UPX-packed (not compared).

**18 functions hooked by two or three DLLs. In every one, nampower's detour
is the outermost (installed last)**; the earlier hook is named by its
trampoline:

| Address | Function | Under nampower |
|---|---|---|
| 0x42A320 | Lua protection check (before Lua -> C calls) | ClassicAPI+0xC520, perf_boost |
| 0x490250 | `Player_LoadScriptFunctions` (once per UI load) | ClassicAPI+0xC533, perf_boost |
| 0x46ABB0 | `Glue_LoadScriptFunctions` (once) | ClassicAPI+0xC523 |
| 0x488C10 | (not named) | perf_boost |
| 0x515970 | `UnitGUID` lookup by unit token | ClassicAPI+0xFFE62 |
| 0x5A17A0 | `SceneEnd` (once per frame) | **ducielperf+0xC250** (framestats) |
| 0x4BBEC0 | `SetRaidTarget` | SuperWoW+0x3A10 |
| 0x4B4AB0 | (not named) | SuperWoW+0x2E90 |
| 0x52B650 | (not named) | ClassicAPI+0xF9211 |
| 0x612320, 0x6123F0, 0x612450 | (not named, one area) | ClassicAPI+0x21BF9, +0x21B98, +0x21C78 |
| 0x6E1A00 | (not named) | ClassicAPI+0xD1E5D |
| 0x6E8E40 | (not named) | SuperWoW+0x3930 |
| 0x702140 | (FrameScript area) | ClassicAPI+0xC3D2 |
| 0x703D90, 0x7053B0 | (FrameScript area) | SuperWoW+0x5390, +0x5400 |
| 0x7A1390 | (UI area) | SuperWoW+0x36A0 |

All chain correctly today (the game runs, and DucielPerf's `SceneEnd` timing
under nampower's detour matches its other counters). The risk is order: a
DLL that does not call its trampoline, or one hooked again after
`/reload`, breaks the others silently. The cost is small: all stub and
nampower/perf_boost self time together is about 7 ms per second.

**ClassicAPI also redirects 7 pointers in WoW.exe's read-only data** (vtable
or function-table slots, invisible to a prologue scan): 0x808438 (was
0x504350), 0x80B954 (0x5F58C0), 0x80BC90 (0x5F3070), 0x80BDBC (0x5F6820), and
three adjacent slots 0x81C44C-0x81C454 (0x767D80, 0x7A2F90, 0x7A3070: UI
frame code). **SuperWoW** redirects two `.data` slots (0x85040C, 0x850414).
A Windows compatibility shim (`AcSpecfc.DLL`) runs in the process (5 ms per
minute of main thread).

### Stormwind again with the fixed sampler (00:51, 60 s)

Self time matches the first run (WoW.exe 68.5%, DXVK 9.6%, ducielperf 6.3%,
ClassicAPI 3.6%, UnitXP 2.9%). The stack was read in every sample, and a game
DLL was found below the current code in 77% of them. "In or under" each DLL
(the nearest DLL return address on the stack):

| DLL | In or under | Own (self) |
|---|---|---|
| ClassicAPI | 34.8% | 3.6% |
| ducielperf | 30.5% | 6.3% |
| d3d9 (DXVK) | 22.9% | 9.6% |
| **UnitXP_SP3** | **8.6%** | 2.9% |
| nampower | 1.3% | 0.2% |
| perf_boost | 1.2% | 0.2% |
| DivxDecoder, fmod, SuperWoW, VanillaHelpers | < 0.5% each | |

How to read it: almost everything the main thread does runs inside some
DLL's detour. ClassicAPI wraps the UI update callback and every frame's
`OnUpdate` (0x764330, 0x76B2C0), so its 35% is "the UI update and render,
addon scripts included, run inside ClassicAPI's hooks", not ClassicAPI's
cost; ducielperf's 30% is the world render under framestats' timing
detours. The column is useful where a DLL calls into the client on its own:
**UnitXP_SP3: 2.9% of its own code plus another 5.7% of client code it
calls**, about 86 ms per second in the city in all, which makes it the
largest other-DLL cost outside the raid. (A heuristic: a stale UnitXP return
address left in the 16 KB window would also count; to confirm by looking at
which client functions run under it.)

## 7. ClassicAPI and UnitXP_SP3 per frame (P26, 30 Nov 2026)

Measured with the raid replay benchmark (`2026-11-26_195731.bin`, BWL, fight 1
of the recording: window 80.4-256.2 s, 176 s, 37 players), cursor held,
**6 runs** (02:15-02:40, three game sessions of two runs: the first of each
cold, the second warm; the first two sessions, asked for three runs with
`netplay_session=1`, ended by themselves during their third run, ~25 s before
the window's end, without a crash report: those runs are not counted), plus one cold run each of fights 2 and 4, with
`/dperf modsample` over each window (`netplay_modsample=1`) and the new
read-only counters below. The measuring adds work (the counters' lookups, the
callback wrappers), so the frame times of these runs (avg 10.56-11.54 ms) are
not a baseline. ClassicAPI.dll is the build of 23 Nov (3,267,072 bytes);
UnitXP_SP3.dll of 23 Sep (185,344 bytes).

| Module, self time (modsample, 6 runs) | ms per second | share of main thread |
|---|---|---|
| ClassicAPI | 114.8-117.6 | 11.5-11.8% |
| UnitXP_SP3 | 15.9-17.4 | 1.6-1.7% |

(Live in BWL on 28 Nov: 87 and 25 ms/s; the replay's raid frames and the
fight's addon messages make ClassicAPI's share larger here.)

New in DucielPerf for this (branch `feat/p26-classicapi-unitxp`, all default off,
nothing in ClassicAPI or UnitXP is patched or called):

- `capi_count=1` (`src/modules/capianim.cpp`, `capianim_core.h`, tested by
  `tests/test_capianim.cpp`): in DucielPerf's own `CSimpleFrame::OnLayerUpdate`
  detour (outside ClassicAPI's), walks the same region list ClassicAPI walks
  and checks each region against a copy of ClassicAPI's group map, rebuilt once
  a frame by reading the map. Counters `capiWalk`, `capiHits`, `capiMap`,
  `capiGroups`, and a log line every 2000 frames. Checks ClassicAPI's bytes at
  four places first (other build: off, logged).
- `capi_cbtime=1` (DucielPerf.lua, with `DucielPerf_Clock`,
  `DucielPerf_FuncSource`): wraps `TriggerEvent` of `EventRegistry` and
  `pfUI.events` and each callback in them; the benchmark writes the table to
  `Logs\ducielperf_reports.log` at each window's end.
- `capi_dump=1`: writes UnitXP_SP3.dll's mapped (unpacked) image to
  `Logs\UnitXP_SP3.mem` at the first frame. (Reading it from another process
  is refused: the game runs elevated.)
- `netplay_modsample=1`: a modsample over each benchmark window; the report
  now also lists the 60 hottest lines of ClassicAPI and of UnitXP_SP3.

### 7.1 ClassicAPI's animation-group update (ClassicAPI+0x108845)

**What it is.** ClassicAPI detours `CSimpleFrame::OnLayerUpdate` (0x76B2C0,
called for every shown frame every frame). After the original it:

1. if its group map is not empty (`std::unordered_map<object*,
   std::vector<Group*>>` at +0x289AEC, size at +0x289AF4): looks the frame
   itself up (+0x109712);
2. if **any** map entry is owned by a region (a Texture or FontString, count at
   +0x289B2C), walks the frame's whole region list (frame +0x1B8) and looks
   **every region** up the same way.

A lookup is an FNV-1a hash of the pointer and a bucket walk
(+0x1F610..0x1F670). A hit copies the vector of groups (a heap allocation and
free) and calls each group's update (+0x19B9A), which returns early for a group
that is not playing (`[g+0x98] == 0`; paused: bit 2 of `[g+0x9C]`).

**Numbers per frame (6 runs, the same in each to within 3%):**

| | per frame |
|---|---|
| frames updated (OnLayerUpdate calls) | 1,140-1,154 |
| regions looked up | **3,670-3,762** |
| lookups that hit | 51.8 (1 group each) |
| of those, playing | 2-5 |
| map entries / owned by regions | 272-282 / **101-106** |
| groups in the map / playing | 272-282 / 102-107 |

So about **4,850 lookups a frame, 99% of them misses**; about 50 hits copy a
vector to update a group that is stopped. Most of the ~100 playing groups are
on hidden frames (looping pulses and glows), which get no OnLayerUpdate and are
never reached. Idle groups are walked: yes, every region of every shown frame,
whether or not it has a group, as soon as one region anywhere has one.

**Cost.** modsample: the loop's own lines (+0x108880..0x1088A0) 2.0% of the
main thread and the hash and find (+0x1F610..0x1F670) 1.1%: **about 3.1%,
~55 ms per second, ~0.6 ms per frame at 91 fps**, ~125 ns per lookup. This is
the "hottest loop" of section 6.

**What creates the region-owned groups: pfUI** (the other loaded addons'
groups are on frames, e.g. LibDBIcon's buttons; nameplates are not involved):

| pfUI | owner |
|---|---|
| `api/unitframes.lua:2299` `f.feedback = f.feedbackText:CreateAnimationGroup()` | the hit indicator FontString of **every unit frame** (player, target, party, 40 raid, pets...): most of the ~100 |
| `modules/actionbar.lua:188` `button.animation.tex:CreateAnimationGroup()` | a Texture per action button with a press animation |
| `modules/actionbar.lua:1117` (proc pulse), `minimap.lua:114` (highlight), `tracking.lua:38` (icon), `gui.lua:486`, `unlock.lua:870`, `totems.lua:626` | Textures / FontStrings |

pfUI already owns its glow pulse by a Frame (`unitframes.lua:2235`, "a hidden
glow costs nothing"). If **no** group were owned by a region, ClassicAPI would
skip step 2 entirely: ~3,700 of the ~4,850 lookups a frame, about two thirds
of the 0.6 ms.

- **DucielPerf can:** nothing safe. The walk is ClassicAPI's code and its gate
  is ClassicAPI's data; skipping it means patching ClassicAPI.
- **The player can:** nothing in pfUI's settings removes these groups (they
  are created unconditionally). A **pfUI change** does: give each of those
  animations a small Frame as owner (a Frame holding the FontString or
  Texture, animating the Frame's alpha / scale, as the glow does), so
  `+0x289B2C` stays 0. Worth an A/B in the replay before and after (expected:
  up to ~0.4 ms a frame).
- **For ClassicAPI's author:**

  > ClassicAPI+0x108845 (the OnLayerUpdate detour) looks up every region of
  > every shown frame in the group map every frame once any region owns an
  > animation group. In a 37-player raid replay: 1,150 frames and 3,700
  > regions a frame, 4,850 lookups, 52 hits, 2-5 playing groups among them;
  > 3.1% of the main thread (~55 ms/s, 0.6 ms a frame at 91 fps). Suggestions:
  > keep the playing groups in their own list and update only those (a group
  > on a hidden region does not need the walk to find it); or index groups by
  > the region's parent frame so the walk only visits frames that have any;
  > and update through the map's vector by reference instead of copying it per
  > hit.

### 7.2 GlobalCallbackRegistry.lua:25

**What it is.** ClassicAPI's `!!!ClassicAPI\Util\GlobalCallbackRegistry.lua`
(embedded in the DLL, gzip at file offset 0x233F68) backports 3.3.5's
`EventRegistry`. Line 25 is the `OnEvent` script of the registry's hidden
event frame, which forwards to `TriggerEvent` and from there to every
callback. **pfUI makes its own registry from it** (`pfUI.lua:61`:
`pfUI.events = CreateFromMixins(EventRegistry)`, then `:OnLoad()`), so its
event frame runs the same closure: scripttime puts **all of pfUI's
`pfUI.events` callbacks on this one ClassicAPI line**. pfUI registers about 50 events
there from 71 places (`COMBAT_LOG_EVENT_UNFILTERED` x3, `PARTY_MEMBERS_CHANGED` x3,
`CHAT_MSG_ADDON`, `UNIT_TARGET`, ...). ClassicAPI's own `EventRegistry` had no
events in these windows; it shows in 7.2.1, carrying pfUI's addon hooks.

**Per run (176 s, 5 runs with `capi_cbtime`):** dispatch 1,281 ms (7.3 ms/s,
~0.08 ms a frame), of which the callbacks 560 ms:

| event | calls | ms | callback (ms) |
|---|---|---|---|
| `CHAT_MSG_ADDON` | 49,162 | 573 | `modules/updatenotify.lua:15` 56 (1.1 us: a prefix check) |
| `libpredict:heals` | 1,744 | 202 | `api/unitframes.lua:1832` 176 |
| `UNIT_TARGET` | 3,354 | 144 | `api/unitframes.lua:537` 101 |
| `COMBAT_LOG_EVENT_UNFILTERED` | 4,770 | 96 | `totems.lua:930` 8, `combopoints.lua:85` 8 |
| `PARTY_MEMBERS_CHANGED` | 66 | 91 | `modules/totems.lua:970` 89 (**1.3-2.0 ms each**) |
| `aggro:changed` | 400 | 74 | `api/unitframes.lua:556` 65 |
| `SPELLS_CHANGED` | 5 | 14 | `modules/totems.lua:984` (**2.7-3.3 ms each**) |
| `INSTANCE_ENCOUNTER_ENGAGE_UNIT` | 2 | 11 | `modules/boss.lua:63`: **17.5 ms** at the pull in a cold session |

**Why one call can take 4-16 ms:**

- **15.9 ms (and 14-17 ms in other runs of 27 Nov):** the pull (also 16.5 and
  15.6 ms at the pulls of fights 2 and 4). `INSTANCE_ENCOUNTER_ENGAGE_UNIT` runs pfUI's boss `Refresh`, which builds the
  five boss unit frames on the first boss (`CreateUnitFrame` x5; creation was
  moved from login to here by a "(Duciel)" change to save 19 ms per
  `/reload`). Measured: 16.9-17.5 ms in the cold runs, ~0.2 ms once built.
- **4.3 ms beside the inspect `LoadAddOn`:** pfUI's skins of the inspect and
  talent frames, run through ClassicAPI's `EventUtil` (7.2.1).
- **1-3 ms, many times a fight:** pfUI's totems module (`ScanGroup` scans the
  auras of every group unit on each `PARTY_MEMBERS_CHANGED`; `UpdateList` on
  `SPELLS_CHANGED`). It runs for every class; the character measured is a
  paladin.
- The registry itself: ~10 us per dispatch (`TriggerEvent`'s table lookups,
  `securecallfunction`, deferred-callback bookkeeping; my wrapper adds part of
  it). `CHAT_MSG_ADDON` comes ~280 times a second in a raid and reaches pfUI
  only to compare a prefix: 3.3 ms/s for nothing.

- **DucielPerf can:** nothing needed in the DLL; the cost is pfUI's Lua.
- **The player can:** disable pfUI's **totems** module on a non-shaman
  (`/pfui`, Modules) — removes the 1.3-3 ms calls; keep pfUI's boss frames
  (they are worth it) but see the pfUI change below.
- **pfUI changes (your fork):** build the boss frames during the loading screen
  when entering a raid instance (`PLAYER_ENTERING_WORLD` with
  `IsInInstance() == "raid"`), or one per frame; register `CHAT_MSG_ADDON` for
  `updatenotify` on a plain frame (or only while not in a raid); totems:
  return early when the player is not a shaman, or scan only the unit that
  changed.
- **For ClassicAPI's author:** nothing is wrong in the registry; a note that
  its `OnEvent` is shared by every registry made from `EventRegistry`, so
  profilers name ClassicAPI for other addons' callbacks (a per-instance
  closure with the instance's name in a chunk name would make it visible).

#### 7.2.1 The 4.3 ms beside `LoadAddOn`

One cold run of the 27 Nov window (fight 4 of the recording, 1226.5-1329.6 s:
`Replays\bench.txt` second line `3`; 30 Nov 02:4x) reproduces it: at
1258.425 s, a 45 ms frame with OctoTurtleBridge.lua:83 21.3 ms and line 25
**5.1 ms in 5 calls**. The callback timing names them: two `ADDON_LOADED`
dispatches of ClassicAPI's own `EventRegistry`, 2.4 and 2.6 ms, every
callback made at `!!!ClassicAPI\Util\EventUtil.lua:102`, the wrapper that
`EventUtil.ContinueOnAddOnLoaded` registers (17 of them wait on
`ADDON_LOADED`; ~1 us each when the name does not match). The ones that match
are **pfUI's**: `pfUI.api.HookAddon` (`api/api.lua:533`) is built on
`EventUtil.ContinueOnAddOnLoaded`, and pfUI hooks `Blizzard_InspectUI`
(`skins/blizzard/inspect.lua:27`, `modules/turtle-wow.lua:270`) and
`Blizzard_TalentUI` (`skins/blizzard/talents.lua:5`). **The 4-5 ms is pfUI
skinning the inspect and talent frames** in the frame where OctoTurtleBridge
loads them. P21's fix (load both UIs at `PLAYER_ENTERING_WORLD`, during the
loading screen) moves the skins there too; without it, pfUI could skin each
frame at its first `OnShow` instead of at load.

### 7.3 UnitXP_SP3

*Before v91 (the build of 23 Sep). Since v91 UnitXP no longer replaces the
math functions below and is not packed: see section 8.*

**Unpacked** from memory (`capi_dump=1`, `Logs\UnitXP_SP3.mem`, base
0x68AD0000 in that session; UPX 4.22, LZMA). It installs **36 detours in
WoW.exe** with its own installer (+0x389E0; target, detour and the slot for the
original are pushed in front of each call):

- **~25 client math functions replaced by UnitXP's own** (its messages call
  them `dotProduct`, `crossProduct`, `transformAABox`, `operator_multiply_1..6`,
  `matrix_scale_1`...): 0x7BCA80 vector x matrix (+0x1EDB0), 0x7BCAE0, 0x7BCB40,
  0x7BC6A0, 0x7BDB00, 0x7BDC40, 0x7BDCA0, 0x7BDD00, 0x7BDFC0, 0x7BE490 (matrix
  multiply, scale, translate), 0x511BC0, 0x5B7BB0, 0x67BAF0, 0x5F8CF0,
  0x5132F0, 0x6DC470, 0x7FB020, 0x5A4F60, 0x4549F0, 0x637480 (vector and
  matrix products, dot / cross products, box transform)
- frame hooks: 0x482D70 (CGWorldFrame draw callback), 0x5A17A0 (`SceneEnd`),
  0x5A4810, 0x5A1680 (world render), 0x453620 (camera update), 0x602630;
  nameplates 0x7C29F0 (+0x20E00), 0x6086E0; 0x672130 (weather type), 0x672170
  (world intersect), 0x41F9B0 (world text), 0x6C73F0, 0x517350, 0x599900,
  0x592430, 0x42A320 (Lua protection check).

**Where its time goes (modsample hot lines, 6 runs):** ~90% of UnitXP's own
time is in the math replacements: +0x1EDB0..0x1EEB0 (0x7BCA80 and
0x7BCAE0's) alone ~0.45% of the main thread, +0x1F170..0x1F850 and
+0x201C0..0x203B0 most of the rest. Those functions do the client's work (the
original 0x7BCA80 is 20 x87 instructions; UnitXP's version converts each float
to double and back with SSE2): **this is replaced client work, not added
work**; the cost of having it is the detour jump per call. The nameplate
detour (+0x20E00..0x20FB0) is ~0.1% (~2 ms/s). The 4% "in or under UnitXP" of
the stack column is its frame hooks wrapping the client's world render and
camera update, not its code.

Settings: the saved UnitXP settings of the account have only
`modernNameplateDistance` on; nothing in the math replacements reads a setting
(they are installed at load).

- **DucielPerf can:** nothing (unhooking would change UnitXP's behaviour). The
  16-32 ms/s of section 6 should be read as client math moved into UnitXP.
- **The player can:** `modernNameplateDistance` off saves ~2 ms/s at most;
  the rest has no setting.
- **For UnitXP's author:**

  > UnitXP_SP3 replaces ~25 WoW.exe math functions (0x7BCA80 vector x matrix
  > the hottest). In a 37-player raid replay its own code is 1.6-1.7% of the
  > main thread (16-17 ms/s; 25-32 ms/s live), ~90% of it in these
  > replacements, which convert each float to double and back. If the reason
  > is precision, a float SSE version with the same operation order would keep
  > the results and cost less; if it is speed, the x87 originals are about as
  > short. A setting to leave the client's math unhooked would let players
  > compare.

### 7.4 ClassicAPI under the Lua collector

**What it is.** ClassicAPI detours five functions of the client's Lua core:
0x6F7260 (`freeobj`, called by the GC sweep for every dead object), 0x6F7B20
(links every new GC object), 0x6F9D90 (new string), 0x6F9E30, 0x6F7BD0. Each
detour calls a list of **object listeners** (+0x267AE0: `{onCreate, onFree,
next}`), four of them:

| listener | on create | on free | what |
|---|---|---|---|
| +0x30A51 | | compare with 2 slots | cheap |
| **+0x6E87D / +0x6E97B** | insert object -> current addon into a **flat hash map** (+0x231D88; hash +0x28A17, SSE group probe) when an addon context is set | **erase the object from the map** | per-addon memory for `UpdateAddOnMemoryUsage` / `GetAddOnMemoryUsage` |
| +0xC4640 | | only while two of its tables are not empty | cheap |
| +0xD643B | same | erase from a second map, only while it is not empty | cheap |

So **every Lua object the GC frees pays a hash and an erase in ClassicAPI's
owner map**; every object created while an addon's code runs pays an insert.
This is most likely the third of the old 65-71 ms collection that was inside
ClassicAPI (docs/bench-spikes.md): it is ClassicAPI's only code on the
collector's path. The map's header (+0x10 / +0x14) went from 32,768 /
419,430 to 65,536 / 838,860 within the first run and to 131,072 / 1,677,721
after the second (rehash by doubling: hundreds of thousands to over a million
live tracked objects). With `gcdefer` the dead objects stay longer, so the map
and the eventual collection's erase work grow with the deferral. The hash
(+0x28A20..0x28C40) is ~1.4% of the main thread in the steady state (creates,
and other users of the same hash).

- **DucielPerf can:** nothing safe: the listener is ClassicAPI's memory
  accounting; skipping it would make `UpdateAddOnMemoryUsage` wrong or leave
  stale entries. `gcdefer` already moves the collection out of fights.
- **The player can:** nothing switches the tracking off; addons that call
  `UpdateAddOnMemoryUsage` often (PerfLog, pfUI's memory panel) only make
  reading it more frequent.
- **For ClassicAPI's author:**

  > ClassicAPI tracks every Lua object's owning addon in a hash map: an insert
  > on each create (ClassicAPI+0x6E87D) and an erase on each free (+0x6E97B, from
  > the `freeobj` detour). A full collection of ~34 MB in a raid spent a third
  > of its 65-71 ms in ClassicAPI; the map grew past 1.6 million slots in two
  > replay runs. Suggestions: charge memory per addon by size at allocation
  > (the owner in a block header or a size counter per addon) instead of per
  > object; or track only while some addon has asked for memory usage
  > (`UpdateAddOnMemoryUsage` turns it on, a timeout turns it off).

### 7.5 Ranking after P26

| # | Cost (raid replay) | Fix | By |
|---|---|---|---|
| 1 | ClassicAPI region walk: ~0.6 ms/frame (3.1%) | region-owned animation groups -> Frame-owned (pfUI), or playing-group list (ClassicAPI) | pfUI change now; ClassicAPI author |
| 2 | ClassicAPI owner map under the GC and on every create | memory accounting by size / on demand | ClassicAPI author |
| 3 | boss frames built at the pull: 16-18 ms spike | build at instance entry | pfUI change |
| 3b | pfUI skins of the inspect / talent UI at their mid-fight `LoadAddOn`: 4-5 ms | P21 (load at entry), or skin at first show | server team / pfUI change |
| 4 | totems module on a paladin: 1.3-3 ms per roster / spell change | disable the module | player |
| 5 | `CHAT_MSG_ADDON` through pfUI's registry: 3.3 ms/s | plain frame for updatenotify | pfUI change |
| 6 | UnitXP: client math moved into UnitXP, ~16 ms/s | none needed (replaced work); a float version | UnitXP author |

## 8. nampower 5 and UnitXP v94 (14 Dec 2026)

Deployed on 14 Dec 2026 at 01:30 (backups of the old ones in
`D:\OctoWoW\dll-backups\*.20261214-013004`). Checked on the DLL files
(`D:\OctoWoW\dll`), not in a running game: both carry MinHook's
instruction-length table (hde32; the old nampower did not), and their hook
records in `.data` give the targets below (scripts outside the repo, in
`C:\tmp\claudex\classicapi125-fix\tools`: `hookrecs.py`, `refctx.py`).

**UnitXP_SP3 v94** (482,304 bytes, PE date 11 Dec 2026): MinHook, no UPX
(plain `.text`/`.rdata`/`.data` sections; the build of 23 Sep was 185,344
bytes, UPX). **21 hooks**, each record named by UnitXP itself. None of the
~20 math replacements of section 7.3 (0x7BCA80, 0x7BCAE0, 0x7BC6A0...) is
left: their time in sections 6 and 7 is back in the client. The interpolation
0x5B7BB0 is still hooked.

| Address | UnitXP's name | Also hooked by |
|---|---|---|
| 0x402350 | `InitializeGlobal` | |
| 0x41F9B0 | `EventPostClose` | |
| 0x420F70 | `ContextUpdateFrameTime` | |
| 0x42A320 | `CheckFunctionPointer` (Lua protection check) | ClassicAPI, perf_boost, nampower |
| 0x4586B0 | `SetWeatherAmbience` | |
| 0x482D70 | `CGWorldFrame::RenderCallback` | ducielperf (framestats) |
| 0x511BC0 | `CCamera::OnFrame` | ducielperf |
| 0x517350 | `Script::UnitXP` | |
| 0x51C760 | `ScanAddOns` | ClassicAPI, nampower 5 |
| 0x592430 | `CGxDevice::PresentFrame` | |
| 0x599900 | the D3D resource release | |
| 0x5A1680 | `CGxDeviceD3d::BeginFrame` | |
| 0x5A17A0 | `CGxDeviceD3d::EndScene` (`SceneEnd`) | ducielperf (framestats) |
| 0x5A4810 | `TgaSave` | |
| 0x5B7BB0 | `CosineInterpolate` | |
| 0x6086E0 | `CGUnit_C::UpdateNamePlate` | |
| 0x648620 | `SFile::Load` | ClassicAPI, nampower 5, ducielperf (files) |
| 0x648A30 | `SFileExistsEx` | ClassicAPI, nampower 5, ducielperf (loadtime, 1.2) |
| 0x672170 | `TraceWorldSegment` (world intersect) | |
| 0x67BAF0 | `SetWeather` | |
| 0x6C73F0 | `PLAYERNAMEDESC::AddWorldText` | |

**nampower 5.0.2** (457,216 bytes, PE date 13 Dec 2026; 4.x was 1,058,816):
MinHook, about 55 hook records. Against the 4.x build it replaced:

- no longer hooks `SceneEnd` 0x5A17A0 nor `SetCVar` 0x488C10 (the Lua
  function: the `SetCVar` entry of WoW.exe's script table at 0x83DEF0; in
  section 6 it is the "(not named)" 0x488C10 under nampower);
- hooks `UIRenderRoot` 0x764330 (the UI update callback, also ClassicAPI's
  `UIRenderRoot_h` and DucielPerf framestats' 0x765650 under it),
  `SFileExistsEx` 0x648A30, `SFile::Load` 0x648620 and `ScanAddOns`
  0x51C760 (all also hooked by ClassicAPI and UnitXP v94);
- still hooks `SetRaidTarget` 0x4BBEC0 (its `NP_EnableLocalSetRaidTarget`)
  and still names the chat handler 0x49DB9F;
- replaces `Region:GetName` 0x7A1390, with two `VirtualQuery` per call: since
  1.2 its `VirtualQuery` import leads to ducielperf.dll (`np_ptrcheck`,
  [nampower-ptrcheck.md](nampower-ptrcheck.md)).

**What DucielPerf does about them (1.2).** Two DucielPerf hooks checked
the client's first bytes and found another DLL's jump instead (0x648A30 already
went to ClassicAPI in the dump of 14 Dec 01:21, before nampower 5 and UnitXP
v94; 0x4BBEC0 to a nampower 4 stub):
`perf: UI load timing: no file check split (unexpected bytes)` (0x648A30) and
`worldmarkers: SetRaidTarget 0x4BBEC0 has unexpected bytes (another DLL?)`.
Both now accept a prologue that starts with a jump out of WoW.exe followed by
padding and the client's bytes (`src/modules/prologue_core.h`), hook on top of
it, and log `... already detoured by another DLL (jump to ...)`. MinHook copies
that jump into the trampoline: ours runs, then theirs, then the client's, in
either load order. For `SetRaidTarget`, chaining rather than leaving it to
nampower: DucielPerf's solo icons do not depend on nampower's
`NP_EnableLocalSetRaidTarget` setting nor on the order in `dlls.txt`. Solo, the
outer detour sets the icon and returns; in a group both pass the call to the
game's. Host test: `tests/test_prologue.cpp`.

## Tools used (outside the repo)

- `hookscan.py`: static scan of DLLs for WoW.exe references, imports and
  hook-engine markers.
- `freezemods.py`: self time by module and ClassicAPI function in the freeze
  log.
- `tools/dis.sh` with `WOW_EXE=D:/OctoWoW/dll/ClassicAPI.dll` for the
  ClassicAPI disassembly.
- P26: ClassicAPI's embedded Lua, extracted from the gzip stream at file
  offset 0x233F68 (a size list, then the files in the order of the
  `!!!ClassicAPI\...` names in `.rdata`); a list of a recording's fight
  windows from `netrec::makePlan` (index = `Replays\bench.txt` second line).
