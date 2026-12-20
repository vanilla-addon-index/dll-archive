# nampower's pointer checks (`np_ptrcheck`, 1.2)

Freezes of 15-18 Dec 2026 (`dplog freezes --since 2026-12-15`): 513, 178.5 s.
`NtQueryVirtualMemory` called by nampower.dll is 22.8 s of it (12.8%). An old
problem: 40.7 s on 27 Nov, 63.3 s on 10 Dec.

## The cause, from the installed DLL

nampower.dll 5.0.2 (457,216 bytes, link time 0x6B1E095B, sha256
`d27c2de1...21a933`), disassembled; names from its 5.0.0 sources, whose code is
the same at these places.

| Offset in the freeze reports | What it is |
|---|---|
| +0xB00C | in `IsReadableMemory` (+0xAFD0): the return address of its `VirtualQuery` call (`call ebx`, ebx = import slot +0x46018) |
| +0x1C11B, +0x1C130 | in `Region_GetNameHook` (+0x1C0A0): after its two calls of `IsReadableMemory`, the frame object (4 bytes) and its vtable (20 bytes). They are the only callers |
| +0x1DAB2 | in `SendUnitSignalHook` (+0x1D960, its hook of 0x515E50): after the client's `SignalEvent` (0x703F50) for the token `player`. The trigger, upstream: it costs nothing itself |

The chain: a unit update (`SMSG_UPDATE_OBJECT`: 36.0 s of the 38 s of server
messages in the 67 freezes where the query is at least 20%) -> nampower signals
the unit event for `player` -> the interface's and addons' handlers -> each
`frame:GetName()`, `getglobal(this:GetName().."...")` in
`ItemButtonTemplate.lua`, `ActionButton.lua`, `PaperDollFrame.lua`,
`SuperAPI.lua:134` -> `Region:GetName` 0x7A1390, which nampower replaces -> two
`VirtualQuery`. The Lua part of the reports agrees: these lines are sampled "in C
function WoW.exe 0x7A1390".

**Why so slow.** `VirtualQuery` also returns the size of the region of pages with
the same state, and the kernel finds it by walking the region's pages. One check
(host, Windows 11, pages in memory, nampower's own code):

| Region holding the address | `VirtualQuery` | `np_ptrcheck` | `ReadProcessMemory` |
|---|---|---|---|
| 4 KB | 0.39 us | 0.46 us | 0.38 us |
| 64 KB | 0.56 us | 0.51 us | 0.38 us |
| 1 MB | 4.4 us | 0.47 us | 0.37 us |
| 4 MB | 17 us | 0.46 us | 0.38 us |
| 16 MB | 69 us | 0.47 us | 0.38 us |
| 64 MB | 282 us | 0.47 us | 0.38 us |

The size of the regions the game's frames are in was not measured; the game's
gain is to be read from the counters below.

## What DucielPerf does

`src/modules/perf_ptrcheck.cpp`, `ptrcheck_core.h`. nampower's import of
`VirtualQuery` points to DucielPerf. For the call of `IsReadableMemory` only
(recognised by its return address), it asks Windows about **the page** instead of
the region: `QueryWorkingSetEx`.

- In memory, with a readable protection and no guard: answered, as a region of
  one page. nampower's loop goes on to the next page by itself when the range
  crosses one.
- Anything else (freed, reserved, decommitted, no access, guard, execute only, a
  page never touched or paged out, an address outside the process): `VirtualQuery`
  answers, as before.

**Nothing is remembered.** Each check asks for the page's state at that moment,
so a region freed or protected since the last check is refused at once: the check
protects exactly as much as nampower's. The time between the check and the use of
the pointer is nampower's, unchanged.

Not done, and why:

- *A cache of regions*: it would answer "readable" for a region freed since, the
  crash the check is there to avoid. Invalidating it would need hooks on every
  way to free or protect memory (allocators, `NtUnmapViewOfSection`, other DLLs),
  to save about 0.4 us a check.
- *Always yes for WoW.exe's own sections* (most vtables): the same 0.4 us, for an
  answer that no longer looks.
- *A protected read* (`ReadProcessMemory`, or a read under an exception handler):
  as fast or faster, but reading a guard page uses the guard up, and an
  exception handler would show every refused pointer to the other DLLs' handlers.

**Left alone** (the log says which): nampower absent (nothing logged), a build
whose link time, image size and 127 bytes of `IsReadableMemory` are not those
above, or an import that another DLL already redirected. After a nampower
update, expect `perf: nampower pointer checks unchanged: nampower.dll is not a
known build (link time ..., image ...)` until the build is read and added to
`k_builds`. nampower.dll itself, on disk, is never changed.

## Setting, counters

`np_ptrcheck` (default 1, group *Raids and big pulls*, live): 0 = `VirtualQuery`
as before, still counted; -1 in `ducielperf.cfg` = the import is not touched.

- Frame counters, in every freeze report and `DucielPerf_GetFrameStats`:
  `npPtrCheck` (checks, one per page, and their time, setting on or off) and
  `npPtrFast` (calls = those answered without `VirtualQuery`).
- `ducielperf.log` and `ducielperf_info.log`, at each login screen and UI load:
  `nampower pointer checks before the UI load: N, M without VirtualQuery
  (np_ptrcheck on)`.
- `/dperf hooks` lists nampower's `VirtualQuery` import as redirected to
  ducielperf.dll.

## Tests

`tests/test_ptrcheck.cpp` runs the module on an image holding nampower's own
`IsReadableMemory`, then on a copy of the installed nampower.dll (mapped, not run;
skipped when absent or another build). Every answer is compared with the one given
with the setting off: freed, reserved, decommitted and unmapped regions,
protections changed between two checks, guard pages (still guarded after),
ranges over two regions, a page out of the working set, 40,000 random page
states; nampower absent, loaded after ducielperf, another build, changed code,
import already redirected; nampower's other `VirtualQuery` call (its MinHook)
untouched; the cost per check.

## To check in the game

1. `ducielperf.log`: `perf: nampower 5.0.2 pointer checks: on`.
2. Log in, swap a gear set, `/reload`: buttons, tooltips, nameplates as before.
   After the `/reload`, the log line has nearly all checks "without VirtualQuery".
3. The gain: with `framestats=1` and the watchdog on, do the same thing (a gear
   swap, a replay going back) with `np_ptrcheck=0`, then 1, and compare
   `npPtrCheck` (ms / calls) in the freeze reports.
4. After a few evenings: `dplog freezes --since <date>`, `NtQueryVirtualMemory`
   under nampower should be nearly gone (12.8% before).
