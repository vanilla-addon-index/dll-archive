# ducielperf

A client DLL for the WoW 1.12.1 (build 5875) client used by OctoWoW, written in
C++: performance fixes, diagnostics to find the cause of low FPS and freezes,
and a few gameplay helpers. It started as a focused rewrite of parts of
[WeirdUtils](https://codeberg.org/MarcelineVQ/WeirdUtils) (public domain).

**Details are in the [wiki](https://git.duciel.dev/duciel/DucielPerf/wiki)**:
every setting, how each feature works, measurements, tests.

## Features

Current version: **1.3** (released 19 Dec 2026). Every feature can be switched in
game (minimap button or `/dperf`): the settings window opens on a simple view with
one switch per group (Faster loading, Faster addons, Smoother interface, Raids and
big pulls, Long view distance, Windows scheduling, Game bug fixes); Expert mode
(`/dperf expert`) shows every setting one by one. Most apply at once. Options
marked "off" are off by default.

**Performance**

| Feature | What it does | Wiki |
|---|---|---|
| Faster game data | MPQ decompression with libdeflate, an MPQ file-lookup cache, a shorter start-up file walk (no .git or backup folders), faster Lua string matching and interning, plain-text `gsub` without the pattern matcher | [Settings](https://git.duciel.dev/duciel/DucielPerf/wiki/Settings) |
| Garbage-free strings | `table.concat`, `string.rep`, `gsub`, `format`... build their result without temporary strings | [Garbage-free strings](https://git.duciel.dev/duciel/DucielPerf/wiki/Garbage-free-strings) |
| Garbage collector | No 100+ ms Lua collections in combat or while loading (postponed to after) | [Garbage collector](https://git.duciel.dev/duciel/DucielPerf/wiki/Garbage-collector) |
| Loading screens | A 140 MB zone load: 2.3-4.5 s -> about 1 s | [Loading screens](https://git.duciel.dev/duciel/DucielPerf/wiki/Loading-screens) |
| Logout and /reload | SavedVariables written in large chunks (an 8 MB file: seconds -> milliseconds) | [SavedVariables saving](https://git.duciel.dev/duciel/DucielPerf/wiki/SavedVariables-saving) |
| Opening panels and popups | No more 150-975 ms freezes when a panel, popup or timer opens | [Frame raising](https://git.duciel.dev/duciel/DucielPerf/wiki/Frame-raising) |
| Nameplates and unit frames | Faster UI layout queue (100 nameplates: 46-49 -> 60 FPS) | [UI layout queue](https://git.duciel.dev/duciel/DucielPerf/wiki/UI-layout-queue) |
| Addon frame calls | `frame:Show()`, `bar:SetValue()`... find their method once per frame type instead of on every call | [Settings](https://git.duciel.dev/duciel/DucielPerf/wiki/Settings) |
| Big pulls | Hidden unit frames stop receiving health/aura events; repeated group updates merged (off) | [Hidden unit frames](https://git.duciel.dev/duciel/DucielPerf/wiki/Hidden-unit-frames), [Group updates](https://git.duciel.dev/duciel/DucielPerf/wiki/Group-updates) |
| Damage and heal numbers | Shorter life, cap, faster placement, many hits merged into one number (all off) | [Damage numbers](https://git.duciel.dev/duciel/DucielPerf/wiki/Damage-numbers) |
| UI drawing | UI pieces with the same texture drawn with one draw call instead of one each (pfUI in Stormwind: 1,400 -> 160 draw calls, UI drawing 1.4 -> 0.7 ms per frame) | [UI draw merge](https://git.duciel.dev/duciel/DucielPerf/wiki/UI-draw-merge) |
| Long view distance | Only the map chunks in view updated: far clip 2200 for about a third of the map update's cost | [Long far clip](https://git.duciel.dev/duciel/DucielPerf/wiki/Long-far-clip) |
| Models far away | Distant and off-screen models animated less often | [Model animation LOD](https://git.duciel.dev/duciel/DucielPerf/wiki/Model-animation-LOD) |
| Model animation on more cores | Model skeletons rebuilt by 3 threads beside the main thread instead of the game's single helper (raid: model animation 1.10 -> 0.98 ms per frame) | [Model animation LOD](https://git.duciel.dev/duciel/DucielPerf/wiki/Model-animation-LOD) |
| Others' gear swaps | A raid member's gear set swap or transmog no longer refreshes your own inventory UI once per slot (that frame 34 -> ~10 ms) | [Gear changes](https://git.duciel.dev/duciel/DucielPerf/wiki/Gear-changes) |

**Raids and dungeons**

| Feature | What it does | Wiki |
|---|---|---|
| World boss lockouts | Azuregos, Kazzak, the dragons, Dark Reaver, Concavius... listed in the Raid Info window with the time left until the weekly reset (`worldboss`; `/dperf wb`) | [World boss lockouts](https://git.duciel.dev/duciel/DucielPerf/wiki/World-boss-lockouts) |
| Queued instance reset | A refused "Reset all instances" (someone still inside, offline or zoning) is retried until it works, 10 minutes at most (`reset_queue`; `/dperf reset`) | [Reset and PvP menu](https://git.duciel.dev/duciel/DucielPerf/wiki/Reset-and-PvP-menu) |
| PvP toggle | "Enable PvP" / "Disable PvP" in your portrait's menu (`pvp_menu`) | [Reset and PvP menu](https://git.duciel.dev/duciel/DucielPerf/wiki/Reset-and-PvP-menu) |
| Script profiling warning | A login warning when ClassicAPI's `scriptProfile 1` is on (every Lua call about 20 times slower; raid replay: script time -28% with it off) | [Lua interpreter](https://git.duciel.dev/duciel/DucielPerf/wiki/Lua-interpreter) |

**Diagnostics**

| Feature | What it does | Wiki |
|---|---|---|
| Frame counters, freeze watchdog | Where each frame's time goes (`/dperf wr`, `/dperf ft`); a report with stacks for every long frame (off) | [Frame counters and watchdog](https://git.duciel.dev/duciel/DucielPerf/wiki/Frame-counters-and-watchdog) |
| Allocation tracking | Lua garbage per addon (off; used by PerfLog) | [Allocation tracking](https://git.duciel.dev/duciel/DucielPerf/wiki/Allocation-tracking) |
| Session info log | `Logs\ducielperf_info.log`: settings, game, DLLs, PC, addons, loading times, freezes. Players just send their Logs folder (`/dperf report`) | [Session info log](https://git.duciel.dev/duciel/DucielPerf/wiki/Session-info-log) |
| World replays | Record a fight, watch it again in your own game (pause, rewind, speed, first-person freecam, your actions shown), or replay the marked fight run after run as a benchmark, or a night of benchmarks over several recordings (`tools\bench-campaign.ps1`). What addons write during a replay goes to `Replays\Sandbox\`, not into their files. Nothing is sent to the server (`/replay`) | [World replays](https://git.duciel.dev/duciel/DucielPerf/wiki/World-replays) |

**Gameplay**

| Feature | What it does |
|---|---|
| World Markers | Up to 5 animated ground markers (`/wm 1-5`, `/cwm`, key bindings, or the settings window), synced to the group |
| Interact | Key bindings to interact with the nearest NPC/object and to loot every corpse nearby |
| Clickthrough | Smarter mouse targeting: lootable corpses first, then objects, then NPCs. Off in battlegrounds |
| Transmog fix | No frame drops from the server's transmog durability updates |
| Exit error fix | No "Memory Invalid Block, SGroupPtr" error or 0x76710E crash when the game closes |
| Hide Vampirism heals | The server's heal message for every Vampirism proc dropped: no combat log line, addon event or heal number (`vamp_hide`, off) |
| Text freeze fixes | No freeze when a text with `\|01` or `\|02` is shown, or when the cursor moves past a colour code at the end of an edit box (both found through [benilla](https://github.com/samwhosung/benilla)'s list of client bugs) |
| Default UI fixes | A chat frame no longer stays faded after the mouse leaves and comes back quickly; an action button loses the old key's label once its key is unbound (stances, self buffs) |
| Escape keeps resurrections and summons | Pressing Escape (to close a window, drop the target...) no longer refuses a resurrection or closes a summon: the request stays until you answer or its time runs out (`esc_requests`, on) |
| Lua weak-table leak fix | Tables that were once weak are freed like any other (Lua 5.0.3 fix the game never got) |
| Larger text cache | Names over heads no longer jitter sideways or lose letters in crowds |
| World models (for addons) | Models and ground rings in the world, used by [DucielAggro](https://git.duciel.dev/duciel/DucielAggro); see the [wiki](https://git.duciel.dev/duciel/DucielPerf/wiki/World-models) |
| Target circle shows the facing | The circle under your target has a tip where it looks and fades behind it, in the game's own style (`circle_facing`, on); see the [wiki](https://git.duciel.dev/duciel/DucielPerf/wiki/World-models) |
| Creatures and players around you (for addons) | The creatures in one call with their entry, target and facing, who wears each raid target icon, and the players around you with their distance (`DP_ScanCreatures`, `DP_GetRaidTargets`, `DP_ScanPlayers`); see the [wiki](https://git.duciel.dev/duciel/DucielPerf/wiki/World-models) |
| World icons (for addons) | A spell icon over a unit, a game object or a point, always facing you; see the [wiki](https://git.duciel.dev/duciel/DucielPerf/wiki/World-icons) |
| Nested addons | Load-on-demand packs kept inside their parent addon's folder (BigWigs raid modules) load without folder links; see the [wiki](https://git.duciel.dev/duciel/DucielPerf/wiki/Nested-addons) |
| Addon folders with the wrong case | An addon in a folder written without the right capitals (`pfquest` instead of `pfQuest`) works like any other: many compare their name exactly and don't start, or give errors, otherwise. Nothing is renamed on disk (`addoncase`, on); see the [wiki](https://git.duciel.dev/duciel/DucielPerf/wiki/Addon-folder-names) |
| Cached item ids (for addons) | `DP_GetCachedItemIds()`: the ids of the items the client's cache holds, so aux builds its item list from about 26,000 `GetItemInfo` calls instead of 100,000 at login ([aux patch](docs/patches/aux-cached-item-ids.diff)); see the [wiki](https://git.duciel.dev/duciel/DucielPerf/wiki/Cached-item-ids) |
| Area drawings (for addons) | Filled circles, cones and rectangles laid over the ground, and the spell areas (Rain of Fire...) with their position and radius, for boss mods; a shape can hold its spell's icon, and an addon can be told when a spell area comes or goes. Needs [ClassicAPI](https://github.com/brues-code/ClassicAPI)'s `ClassicAPI.dll` (without it they show solid green); see the [wiki](https://git.duciel.dev/duciel/DucielPerf/wiki/Area-drawings) |

For compatibility with existing addons (e.g. AutoMarker), the DLL keeps
WeirdUtils' Lua names: the `WeirdUtils` version table, `GetWeirdUtilsVersion()`,
and the `WeirdUtils_WorldMarkers` / `WeirdUtils_Interact` addon names.

## What's new

**1.3** (2026-12-19): for addon authors only, nothing changes for a player on their
own. `DP_ScanCreatures` also gives each creature's entry, target and facing, and
filters by entry; `DP_GetRaidTargets` says who wears each raid target icon;
`DP_ScanPlayers` gives the players around you with their distance in one call;
`DP_SetAreaCallback` tells an addon when a spell area comes or goes. Checked on a
private test client only, not on OctoWoW's server nor in a raid.

**1.2** (2026-12-19): the circle under your target shows where it looks
(`circle_facing`), Escape no longer refuses a resurrection or closes a summon
(`esc_requests`), addons in a folder with the wrong capitals start normally
(`addoncase`), cheaper nampower 5.0.2 pointer checks (`np_ptrcheck`), all on by
default. Fixes: the freeze at the first world load with ClassicAPI 1.25, the crash
when the graphics restart with the frame counters on, replay freezes and the zoom
after a replay. For addon authors: spell icons in the world (`DP_SpawnIcon`) and in
ground shapes (`icon`), paging for `DP_GetCachedItemIds`.

**1.1** (2026-12-14): ground shapes for addon authors such as DucielAggro: line of sight (`los`, `zCut`, `DP_LineOfSight`, `DP_UnitLineOfSight`), merged shapes (`merge`), edge rays on rocky ground (`lift`), shapes no longer left flat in busy frames, and halos (`fadeIn`). Without these fields nothing changes: same files, byte for byte. Host tests only so far, in-game checks are owed.

**1.0.1** (2026-12-10): a crash report written before the game's own
(`Logs\ducielperf_crash.log`), a network journal that says who ended a session when
you leave the world (`Logs\ducielperf_net.log`), the list of cached items for aux
(`DP_GetCachedItemIds`, so it no longer probes 100,000 item ids at login), who
allocates memory in freezes (`allocstats`), and benchmark runs that all start from
the same camera (checked in a benchmark night).

**1.0** (2026-12-09): the simple / Expert settings window, world boss lockouts in
the Raid Info window, queued instance reset, PvP toggle in the portrait menu, a
login warning for script profiling, a replay sandbox (replays no longer write into
your addons' files), benchmark campaigns for measuring, and every default checked
against two nights of 40-man raid replay benchmarks (none changed).

Every version, with what was measured: [What's new](https://git.duciel.dev/duciel/DucielPerf/wiki/Whats-new).
Each release's full notes: [CHANGELOG.md](CHANGELOG.md).

## Install

1. Download `ducielperf.dll` from the
   [v1.3 release](https://git.duciel.dev/duciel/DucielPerf/releases/tag/v1.3)
   (the octowow.st mirror carries a copy) and copy it to `<WoW>\dll\`.
2. In `<WoW>\dlls.txt`, add `dll\ducielperf.dll` and remove the DLLs it replaces:
   `dll\weirdutils.dll`, `dll\worldmarkers.dll`, `transmogfix.dll` and `dll\Interact.dll`.
3. For area drawings on the ground (boss mods), also install
   [ClassicAPI](https://github.com/brues-code/ClassicAPI) and keep `ClassicAPI.dll` in
   `dlls.txt`: the client needs it to load the palettized textures ducielperf generates
   for the drawings (without it they show solid green, and some palettized game textures
   can crash). The `!!!ClassicAPI` addon alone is not enough. ducielperf warns at login
   when the DLL is missing.
4. Start the game. The DucielPerf minimap button (or `/dperf`) opens the settings.

Requires the WoW 1.12.1 (build 5875) client of OctoWoW. It works beside
VanillaFixes (the [OS scheduling](https://git.duciel.dev/duciel/DucielPerf/wiki/OS-scheduling)
settings take its changes into account). To update, close the game and copy the
new DLL over the old one; your settings are kept.

More: [Install](https://git.duciel.dev/duciel/DucielPerf/wiki/Install).

## Compatibility with other mods

Checked on 14 Dec 2026 against DucielPerf 1.1, by comparing each mod's
hooks with DucielPerf's. "In game" means the mod runs beside DucielPerf
every day on the developer's setup; "code" means read from its source,
release notes or DLL only, not tried in the game.

| Mod | Verdict | Checked |
|---|---|---|
| perf_boost | Compatible (they add up: it hides far units, DucielPerf makes what is drawn cheaper) | in game |
| VanillaHelpers (isfir) | Compatible | in game |
| perf_monitor | Compatible, with notes: a profiler; don't measure with it and DucielPerf's counters at once | code |
| VanillaHelpers64 (paokkerkir) | Compatible, with notes: the same 32-bit client plus a 64-bit texture server; replaces VanillaHelpers, work in progress on its side | code |
| athei/wow-mods: wow_turbo | Conflict: it replaces about 20 of the client functions DucielPerf hooks, for the same features (MPQ, Lua strings, method lookup, GC, glyph cache, transmog). Use one or the other | code |
| athei/wow-mods: wow_translate | Not applicable on Windows (needs Wine on macOS) | code |
| ImpulseBooster | No conflict (an addon, no hooks), but made for TBC: on 1.12.1 it can leave the frame cap off | code |
| LeviFix | Unknown: its repository is not readable without an octowow.st account | - |

Details, shared addresses and what to turn off:
[Compatibility](https://git.duciel.dev/duciel/DucielPerf/wiki/Compatibility).

## Settings

Settings live in `<WoW>\ducielperf.cfg`, shared by every character, and are
changed from the settings window (minimap button, `/ducielperf` or `/dperf`).
Every key and its default: [Settings](https://git.duciel.dev/duciel/DucielPerf/wiki/Settings).

### Recommended game setting: `shadowLOD 0`

Type `/console shadowLOD 0` once (the game saves it in `WTF\Config.wtf`). It
is a game setting, not a DucielPerf one: it turns off the blob shadows under
units and doodads, and with them the doodad shadow setup the game runs for
every doodad, every frame. Measured in Stormwind (Trade District, same spot,
`/dperf wr 5`, [docs/world-render-analysis.md](docs/world-render-analysis.md)):

| | far clip 2200 | far clip 1000 |
|---|---|---|
| doodad shadow setup, `shadowLOD 1` (default) | 2.36 ms/frame | 1.08 ms/frame |
| doodad shadow setup, `shadowLOD 0` | - | 0.00 ms/frame |
| world render, 1 -> 0 | - | 9.31 -> 8.11 ms/frame |

So 1-2.4 ms per frame back on the main thread in a city, depending on the far
clip. (The fps in that run, 59.2 -> 60, hit the 60 fps cap and understates
the gain.) `/console shadowLOD 1` brings the shadows back.

How to measure the render path yourself (DXVK HUD, dxvk.conf options, Windows
Performance Recorder, Tracy): [docs/measuring.md](docs/measuring.md).

## Reporting a problem

Type `/dperf report` in game: it lists the files from your `Logs` folder to
send (close the game first). They describe your setup (addons, DLLs,
settings), so nothing else needs to be asked.

## Build

Git Bash and Zig (used only as a C/C++ compiler) at `tools/zig/zig.exe` or on `PATH`:

```
./build.sh               # build/ducielperf.dll
tests/run_tests.sh       # host-side tests (no game needed)
```

Details, every test and the source layout: [Building and tests](https://git.duciel.dev/duciel/DucielPerf/wiki/Building-and-tests).
How the code is organized (start-up, modules, adding a setting or a perf part,
build variants, `ducielperf.cfg` keys outside the settings window):
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md). Analyses with client addresses and measurements are in [docs/](docs).

## Roadmap

- Phase 3 (maybe): Lua allocator and incremental GC, including the `/reload`
  freeze fix.
- World Markers extensions.

## License

Public domain ([Unlicense](LICENSE)), like WeirdUtils. Third-party code keeps
its own license: MinHook (BSD 2-clause), libdeflate (MIT), Lua 5.0.3 (MIT,
tests only).
