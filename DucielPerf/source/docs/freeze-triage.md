# Freeze triage, 15-23 Nov 2026

All 1,960 reports in `Logs\ducielperf_freezes.log` (freeze watchdog,
threshold 1000 ms until 18 Nov, then 150 ms), classified by their dominant
cost: frame counters when the report has them, else the main thread's time
by category and the stack frames present in at least half the samples. The
classifier is `tools/freeze_triage.pl` (local, git-ignored):
`perl tools/freeze_triage.pl Logs/ducielperf_freezes.log`, with
`RECENT=<date>` for the grouping below.

## Since 20 Nov (current settings), by group

| Group | Freezes | Total | >= 500 ms | Longest |
|---|---|---|---|---|
| Login / `/reload` UI load | 15 | 90.5 s | 15 | 9.6 s |
| Disk checks (`stat`), at game start (see 1) | 96 | 68.7 s | 96 | 1.2 s |
| Network packet handlers (and the Lua they run) | 104 | 50.1 s | 38 | 1.5 s |
| Lua garbage collection | 103 | 40.6 s | 41 | 0.8 s |
| Loading screen's own frame (not visible as a freeze) | 69 | 24.3 s | 5 | 1.5 s |
| Addon Lua (pfUI, aux, AutoMarker, pfQuest, PerfLog...) | 89 | 20.9 s | 3 | 1.0 s |
| DucielPerf's start-up DLL list | 70 | 17.1 s | 0 | 0.3 s |
| Terrain streaming (transport arrivals) | 8 | 3.3 s | 3 | 0.7 s |
| Other (mostly asset decompression, Lua) | 156 | 104.7 s | 69 | 3.6 s |

Over all nine days, by the main thread's time inside freezes: Lua VM 238 s,
file I/O 142 s (none of it inside a loading screen; most of it at game start,
see 1), engine 131 s, waiting/sleeping 88 s (77 s of it in loading screens),
other DLLs 81 s (ClassicAPI 43 s, DucielPerf 26 s, nampower 15 s). "Outside a
loading screen" includes the login and character screens: the classifier
cannot tell them from normal play.

## 1. Disk checks at game start (not in normal play)

97 of the 100 file-I/O freezes since 20 Nov outside loading screens have the
same samples: `FindFirstFileW` / `NtOpenFile` / `NtQueryDirectoryFileEx` /
`NtClose` under the C runtime's `stat()` (0x74094D, `FindFirstFileA` at
0x7409BC). Example, 21 Nov 12:44:20: 680 ms, 70% of the frame in file I/O,
no Lua running.

- `stat` has one caller: 0x646D90, the client's "is this file on disk"
  check (both its branches, `[0xC53F14]` set or not, end in a `stat`).
- 0x646D90 is called from 0x646A04 and eight times from 0x648180, which
  builds candidate paths for a file from Storm's base path (0xC52418), with
  `.bz` and `.MPQ` variants (0x84CB44, 0x865B8C), and stats each one before
  the MPQs are used.
**What they really are (measured 23 Nov with 0.9.44's `diskCheck` counter).**
One frame at the login screen, 01:00:44, 677 ms: `diskCheck` 428.5 ms in
**22,340 calls, every one of them on a file that exists** (the `diskcache`
log line: "22338 found", 0 missing; again 22,340 found at the `/reload`).
So 0x646D90 is not called for files read from the MPQs, only for loose files
on disk, and at start-up the client checks some 22,000 of them in one frame
(probably the folder walk benilla describes at the first file open, 0x646EA0,
over the install's loose files: AddOns, WTF, Logs...; which folders was not
checked). Where the report has the process id (since 22 Nov), there are 1-3
such freezes per game process: a start-up cost on the login screen, about
0.4-1.2 s per game start, not a hitch in normal play. The earlier reading of
them as in-world freezes was wrong.

**A `diskcache` (remembering missing files) does not help here**: none are
missing. It was dropped before release (kept on the local branch
`attic/diskcache-0.9.44`); 0.9.44 ships only the `diskCheck` counter and a
per-folder tally in `Logs\ducielperf.log` at each login screen and UI load.
To reduce the start-up walk, read that tally first (which folders, how many
files), then either
fewer loose files (e.g. old Logs/Screenshots/WDB) or a lazy listing as
benilla does.

## 2. Login and `/reload`

15 frames of 4.5-9.6 s since 20 Nov (one per login or `/reload`; the info
log's "UI load" lines say 6-15 s): Lua compiling and running every addon's
files (Lua VM ~30%, ClassicAPI.dll 15-18%, `LuaMemoryRealloc`). Already on
the roadmap ("Phase 3: Lua allocator and incremental GC, including the
`/reload` freeze fix"); a larger project.

## 3. Network packet handlers

104 freezes, 38 over 500 ms, up to 1.5 s, usually with the Lua run by the
events they fire (PerfLog, pfUI, FrameXML, RaidUI, RollFor). Which packets
is not in the reports; a per-opcode counter would tell.

## 4. Lua garbage collection

103 freezes, none over 0.8 s since 20 Nov (`gcdefer`, `allocidx` and
`weakfix` already in place).

## 5. DucielPerf's own start-up cost

70 frames of 150-335 ms since 20 Nov, two or three per game start, on the
login screen. First read as the session info log listing every DLL with
its file version on the main thread; 0.9.45 moved that to a background
thread, and in game it takes about 1 ms, so it was not the cause.

**What they are (23 Nov, 0.9.45):** the 249 ms frame's main thread is in
MinHook's thread freeze (`Thread32Next`, `NtSuspendThread`, section
map/unmap of the Toolhelp snapshot). With `framestats=1` the counter hooks
wait for the second rendered frame and were then switched on one by one,
each `MH_EnableHook` pausing every other thread. 0.9.46 queues them and
applies them together (`MH_ApplyQueued`, one pause); `Logs\ducielperf.log`
says how many and how long.

## Not worth acting on

- Loading-screen frames (24 s): the loading screen is on screen; see
  docs/terrain-load-analysis.md.
- Individual addons (21 s, none over 1 s): pfUI, aux-addon, AutoMarker,
  pfQuest, and the PerfLog diagnostic addon itself.
