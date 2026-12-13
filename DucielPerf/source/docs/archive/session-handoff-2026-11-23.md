# Handoff: session of 22-23 Nov 2026 (benilla ideas, terrain loading, freeze triage)

Written at the end of a Claude session so the next one (or anyone) can pick
up where it stopped. Client: WoW.exe 1.12.1 build 5875 as shipped by OctoWoW
(`D:\OctoWoW`); repository `D:\ducielperf`, remote `octowow`
(`https://git.duciel.dev/duciel/DucielPerf.git`, branch `main`; the local
branch is `master`, tracking `octowow/main`). The wiki is its own repository
in `wiki/` (remote `origin`, branch `main`).

## Where things stand

- **Pushed** (`main` = `9c14f58`): 0.9.42 `hangfix`, 0.9.43 `uifixes`, the
  terrain diagnostic (`ca736df`) and its removal (`9c14f58`) with
  `docs/terrain-load-analysis.md`. Wiki `main` = `2996f5e` (0.9.43 rows).
- **Update (later on 23 Nov): 0.9.44 decided and pushed.** `diskcache` was
  dropped: it remembered paths that 0x646D90 found missing, and in game
  (`/reload` in Stormwind) all 22,338 and 22,340 checks were on files that
  exist, so it never answered anything. It is kept on the local, unpushed
  branch `attic/diskcache-0.9.44` (`a76f5aa`). 0.9.44 now ships only the
  `diskCheck` frame counter and a per-folder tally
  (`src/modules/perf_diskcheck.cpp`, `diskcheck_core.h`,
  `tests/test_diskcheck.cpp`): at each login screen and UI load,
  `Logs\ducielperf.log` lists the checks since the previous one and the 12
  folders with the most checks. That is the first half of step 4 below.
- **Installed in the game:** the earlier 0.9.44 build with `diskcache`
  (`D:\OctoWoW\dll\ducielperf.dll`); the new build is in `build/`, to copy in
  when the game is closed. Backups next to it: `ducielperf-0.9.41.dll.bak`,
  `-0.9.42.dll.bak`, `-0.9.43.dll.bak`.
- **Tests:** `./build.sh` and `tests/run_tests.sh` pass.

### Waiting on in-game checks

- 0.9.43 `uifixes`: chat background fades in again after leaving and
  re-entering a chat frame quickly; unbinding the key of a stance or
  self-buff button clears its label. Not yet tried; the wiki says so.
- 0.9.42 `hangfix`: tried 23 Nov, both freezes gone (wiki updated).

## What was done and found

### benilla (Rust rewrite of the client) as a source of ideas

github.com/samwhosung/benilla; its `docs/DEVIATIONS.md` lists 1.12.1 client
bugs with addresses, and github.com/samwhosung/benilla-re documents the
client by address. Used so far:

- 0.9.42 `hangfix`: `|01` / `|02` grammar-escape loop (0x7716F0) and the
  edit box cursor skip loop (0x77BB30). Details: `src/modules/texthang_core.h`.
- 0.9.43 `uifixes`: of benilla's four FrameXML fixes, two still apply to
  OctoWoW's own FrameXML (its `patch-4.mpq` replaces the stock files): chat
  fade `oldAlpha`, stale key labels. OctoWoW already fixed friendly
  nameplates and the durability frame.
- Not done, on purpose: the XML template inheritance loop (0x6EE390; only a
  broken addon, and the stack overflow remains), the transport path loop
  (0x5F62BC; broken DBC only), benilla's terrain wait cap (see below).
- Left: small out-of-bounds / missing-return fixes (0x48C00D, 0x4F990F,
  0x5ABC7C, `IsInInstance` 0x48A7A9...), none known to cause trouble on
  OctoWoW; check each against OctoWoW's files first.

### Terrain loading (docs/terrain-load-analysis.md)

Normal loading screens already load everything the first frame needs. A
boat or zeppelin arrival loads around map coordinates (0, 0) first (the
server gives a transport-relative position), about 330 ms of loading screen
wasted; its 289 ms first frame runs under the loading screen (ended by
0x60A920 once the transport's model is loaded), so no visible freeze. The
area wait 0x698689 must not be capped (0x69868E has no null check). Nothing
to fix there for now.

### Freeze triage (docs/freeze-triage.md)

All 1,960 watchdog reports (15-23 Nov) classified. Since 20 Nov, in order of
total time: login / `/reload` (one 5-10 s frame each: roadmap Phase 3),
start-up disk checks (0.4-1.2 s once per game start, corrected above),
network packet handlers (104 freezes, 38 over 0.5 s, packets unknown), Lua
GC (none over 0.8 s), loading-screen frames (not visible), addon Lua,
DucielPerf's start-up DLL list.

## Suggested next steps

1. Done: 0.9.44 is the counter and folder tally (above).
2. **DucielPerf's own start-up freezes** (70 frames of 150-335 ms since
   20 Nov, two or three per game start on the login screen). 0.9.45 moved
   the info log's DLL list to a background thread: it takes 1 ms, not the
   cause. The real cause is MinHook pausing all threads once per hook when
   framestats switches its counter hooks on at the second frame; 0.9.46
   applies them in one batch. To check in game: the "hooks: N changes
   applied at once" line and no ~250 ms freeze right after the login screen.
3. **Network packet handlers:** add a per-opcode counter to the `packet`
   counter (NetClient::ProcessMessage 0x537AA0) to see which messages
   (and which addons' event handlers) make the 0.5-1.5 s frames.
4. **Start-up disk walk** (measured with 0.9.45, 23 Nov): about 22,350
   checks, all found, ~420 ms, at the login screen **and again at the
   in-world UI load**. It is every file under the game folder (19,750 on
   disk): `Interface` 10,382 (`AddOns\OctoSim` alone 6,320, ~130 ms),
   `WTF` 3,491, and folders the game never uses: `_claude_sync` 3,290,
   `_backup` 852, `.tmp.driveupload` 410, `Errors`, `Documentation`,
   `Screenshots`. Moving the non-game folders out of the game folder saves
   about a fifth (~90 ms per UI load) at no risk. Code option: skip such
   folders in the walk (0x646EA0), or a lazy listing (benilla
   `crates/benilla-formats/src/loose.rs`).
5. Login / `/reload` (roadmap Phase 3): the largest single freezes.

## Tools (local, git-ignored)

- `tools/freeze_triage.pl`: classifier for `Logs\ducielperf_freezes.log`.
  `perl tools/freeze_triage.pl <log>` prints groups; environment variables
  `RECENT=<date>`, `DATES=1`, `CATS=1`, `STACKS=<regex>`, `OTHER=<date>`,
  `FR=<date>`, `FIO=1`, `FIO2=1`, `DISKLIST=1` print the breakdowns used in
  the triage; a second argument (regex) lists the reports of matching groups.
- `tools/mpqcat/mpqcat.exe` (source `mpqcat.cpp`, built with the repo's Zig
  and libdeflate, 64-bit): read-only MPQ extractor,
  `mpqcat <archive> "Interface\FrameXML\File.lua" <out>`; prints `absent`
  (exit 2) when the archive lacks the file. Check archives from the highest
  priority down: `patch-O.mpq`, `patch-5` .. `patch-1`, `patch.MPQ`,
  `interface.MPQ`. Zlib only. In Git Bash, quote the archive path with single
  quotes (backslashes).
- `tools/dis.sh <hex address> [bytes]`: disassemble WoW.exe (existing).

## Later on 23 Nov: 0.9.48-0.9.56

- 0.9.48: server message time by opcode (frame counters, freeze reports,
  every 15 minutes). Waiting for Wednesday's raid to read it.
- 0.9.49-0.9.51, 0.9.54, 0.9.55: UI load time report in `ducielperf.log`
  when the world shows: phases, addons (own time, files, compile, scripts),
  slowest files, slowest script handlers by `file:line`.
- 0.9.52 `loadbar` and 0.9.53 `luacache`: login 15.5 s -> 6.0 s; raid
  profile `/reload` 3.0-3.1 s (0.71 s Blizzard UI, 1.97 s addons, 0.36 s
  after them). Slowest handlers: pfUI module loading 613 ms, PerfLog 0.4 s,
  AutoMarker config parse 240 ms (prompts sent to those conversations).
- 0.9.56 `scripttime`: script handler time in play, by function and addon,
  read from Lua (`DucielPerf_GetScriptStats`...). Meant to replace
  PerfLog's Lua wrappers (prompt sent to the PerfLog conversation). Staged as
  `dll\ducielperf.dll.new`, `scripttime=1` added to `ducielperf.cfg`.
- Another user's logs (Afflican, 0.9.41): 5-6 s `/reload` freezes;
  `ducielperf.dll+0x2C903` on up to 22% of the reload stacks next to
  `IsBadReadPtr` / `NtQueryVirtualMemory`, not yet mapped (needs a 0.9.41
  build with symbols). Methodcache misses on ClassicAPI animation methods
  (vtable outside WoW.exe, about 1 million).
