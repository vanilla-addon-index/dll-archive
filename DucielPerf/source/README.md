# ducielperf

A client DLL for the WoW 1.12.1 (build 5875) client used by OctoWoW, written in
C++: performance fixes, diagnostics to find the cause of low FPS and freezes,
and a few gameplay helpers. It started as a focused rewrite of parts of
[WeirdUtils](https://codeberg.org/MarcelineVQ/WeirdUtils) (public domain).

**Details are in the [wiki](https://octowow.st/git/Hapto/DucielPerf/wiki)**:
every setting, how each feature works, measurements, tests.

## Features

Every feature can be switched in game (minimap button or `/dperf`); most
apply at once. Options marked "off" are off by default.

**Performance**

| Feature | What it does | Wiki |
|---|---|---|
| Faster game data | MPQ decompression with libdeflate, an MPQ file-lookup cache, a shorter start-up file walk (no .git or backup folders), faster Lua string matching and interning, plain-text `gsub` without the pattern matcher | [Settings](https://octowow.st/git/Hapto/DucielPerf/wiki/Settings) |
| Garbage-free strings | `table.concat`, `string.rep`, `gsub`, `format`... build their result without temporary strings | [Garbage-free strings](https://octowow.st/git/Hapto/DucielPerf/wiki/Garbage-free-strings) |
| Garbage collector | No 100+ ms Lua collections in combat or while loading (postponed to after) | [Garbage collector](https://octowow.st/git/Hapto/DucielPerf/wiki/Garbage-collector) |
| Loading screens | A 140 MB zone load: 2.3-4.5 s -> about 1 s | [Loading screens](https://octowow.st/git/Hapto/DucielPerf/wiki/Loading-screens) |
| Logout and /reload | SavedVariables written in large chunks (an 8 MB file: seconds -> milliseconds) | [SavedVariables saving](https://octowow.st/git/Hapto/DucielPerf/wiki/SavedVariables-saving) |
| Opening panels and popups | No more 150-975 ms freezes when a panel, popup or timer opens | [Frame raising](https://octowow.st/git/Hapto/DucielPerf/wiki/Frame-raising) |
| Nameplates and unit frames | Faster UI layout queue (100 nameplates: 46-49 -> 60 FPS) | [UI layout queue](https://octowow.st/git/Hapto/DucielPerf/wiki/UI-layout-queue) |
| Addon frame calls | `frame:Show()`, `bar:SetValue()`... find their method once per frame type instead of on every call | [Settings](https://octowow.st/git/Hapto/DucielPerf/wiki/Settings) |
| Big pulls | Hidden unit frames stop receiving health/aura events; repeated group updates merged (off) | [Hidden unit frames](https://octowow.st/git/Hapto/DucielPerf/wiki/Hidden-unit-frames), [Group updates](https://octowow.st/git/Hapto/DucielPerf/wiki/Group-updates) |
| Damage and heal numbers | Shorter life, cap, faster placement, many hits merged into one number (all off) | [Damage numbers](https://octowow.st/git/Hapto/DucielPerf/wiki/Damage-numbers) |
| UI drawing | UI pieces with the same texture drawn with one draw call instead of one each (pfUI in Stormwind: 1,400 -> 160 draw calls, UI drawing 1.4 -> 0.7 ms per frame) | [UI draw merge](https://octowow.st/git/Hapto/DucielPerf/wiki/UI-draw-merge) |
| Long view distance | Only the map chunks in view updated: far clip 2200 for about a third of the map update's cost | [Long far clip](https://octowow.st/git/Hapto/DucielPerf/wiki/Long-far-clip) |
| Models far away | Distant and off-screen models animated less often | [Model animation LOD](https://octowow.st/git/Hapto/DucielPerf/wiki/Model-animation-LOD) |
| Model animation on more cores | Model skeletons rebuilt by 3 threads beside the main thread instead of the game's single helper (raid: model animation 1.10 -> 0.98 ms per frame) | [Model animation LOD](https://octowow.st/git/Hapto/DucielPerf/wiki/Model-animation-LOD) |
| Others' gear swaps | A raid member's gear set swap or transmog no longer refreshes your own inventory UI once per slot (that frame 34 -> ~10 ms) | [Gear changes](https://octowow.st/git/Hapto/DucielPerf/wiki/Gear-changes) |

**Diagnostics**

| Feature | What it does | Wiki |
|---|---|---|
| Frame counters, freeze watchdog | Where each frame's time goes (`/dperf wr`, `/dperf ft`); a report with stacks for every long frame (off) | [Frame counters and watchdog](https://octowow.st/git/Hapto/DucielPerf/wiki/Frame-counters-and-watchdog) |
| Allocation tracking | Lua garbage per addon (off; used by PerfLog) | [Allocation tracking](https://octowow.st/git/Hapto/DucielPerf/wiki/Allocation-tracking) |
| Session info log | `Logs\ducielperf_info.log`: settings, game, DLLs, PC, addons, loading times, freezes. Players just send their Logs folder (`/dperf report`) | [Session info log](https://octowow.st/git/Hapto/DucielPerf/wiki/Session-info-log) |
| World replays | Record a fight, watch it again in your own game (pause, rewind, speed, first-person freecam, your actions shown), or replay the marked fight run after run as a benchmark. Nothing is sent to the server (`/replay`) | [World replays](https://octowow.st/git/Hapto/DucielPerf/wiki/World-replays) |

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
| Lua weak-table leak fix | Tables that were once weak are freed like any other (Lua 5.0.3 fix the game never got) |
| Larger text cache | Names over heads no longer jitter sideways or lose letters in crowds |
| World models (for addons) | Models and ground rings in the world, used by [DucielAggro](https://octowow.st/git/Hapto/DucielAggro); see the [wiki](https://octowow.st/git/Hapto/DucielPerf/wiki/World-models) |
| Nested addons | Load-on-demand packs kept inside their parent addon's folder (BigWigs raid modules) load without folder links; see the [wiki](https://octowow.st/git/Hapto/DucielPerf/wiki/Nested-addons) |
| Area drawings (for addons) | Filled circles, cones and rectangles laid over the ground, and the spell areas (Rain of Fire...) with their position and radius, for boss mods. Needs [ClassicAPI](https://github.com/brues-code/ClassicAPI)'s `ClassicAPI.dll` (without it they show solid green); see the [wiki](https://octowow.st/git/Hapto/DucielPerf/wiki/Area-drawings) |

For compatibility with existing addons (e.g. AutoMarker), the DLL keeps
WeirdUtils' Lua names: the `WeirdUtils` version table, `GetWeirdUtilsVersion()`,
and the `WeirdUtils_WorldMarkers` / `WeirdUtils_Interact` addon names.

## What's new

| Version | Change |
|---|---|
| 0.9.68 | World replays: *Leave* goes back to live play without closing the game (a logout to the character screen); all benchmark runs in one game session with A/B of a live setting (`netplay_session=1`, `Replays\bench.txt` third line `key=a,b`, `tools\bench-loop.ps1 -OneSession -AB`); *Benchmark* starts its first run at once, Escape stops it; loot windows replayed; units you control (mind control, Razorgore's orb) recorded and replayed (not yet checked in game) |
| 0.9.67 | Large texture crash fix (`texguard`, on: textures over 512x512 no longer overflow the shared decode buffer); Vampirism heal log lines hidden (`vamp_hide`, off: hundreds of combat log lines a second in AoE pulls); `/dperf hooks` and `/dperf modsample` (who patches what, main-thread time by DLL) |
| 0.9.66 | On by default: model bones on 3 threads (`m2anim_threads`), other players' gear changes without your inventory refresh (`visibleitem_skipui`: a 34 ms gear swap frame -> ~10 ms); `scripttime` also times scripts without arguments (roster and target events); benchmark loop (`tools\bench-loop.ps1`, `netplay_autologin`) and new frame counters (`wr_m2`, `ap*`, `m2*`) |
| 0.9.65 | On by default: merged UI draw calls (`uimerge`), only the map chunks in view updated (`chunkcull`), distant models animated less often (`m2animlod`), the world mouse pick reused under a still cursor (`mousepick_ms` 50); the GC waits while any group member is in combat (`gcdefer_group`); World replays (the DucielReplay addon: record a fight, watch it again in your own game or replay it run after run as a benchmark); login warnings for a missing `ClassicAPI.dll` or a loaded `weirdperformance.dll` |
| 0.9.64 | OS scheduling at start (`os_*` settings): main thread kept on performance cores on hybrid CPUs, no power throttling (EcoQoS) for the game and its main thread, VanillaFixes' lost timer flag restored, optional MMCSS and memory floor |
| 0.9.63 | Area drawing patterns: warning stripes, dashed edges and fading fills in one shape (`stripes`, `dash`, `fillEnd`...), and ground shapes that follow a unit (`DP_AttachGroundShape`) |
| 0.9.62 | Raid target icons hidden while their unit is out of sight (`raid_icons_walls` off by default; `/dperf raidicons` switches) |
| 0.9.61 | Markers when not in a group (`solo_markers`, on): world markers can be placed solo, and raid target icons set solo are shown to you alone |
| 0.9.60 | Ground shapes no longer drop into a gap or climb a wall top at their edge (a thin curtain, visible with `onTop`): a sample may differ from its neighbour by about 45 degrees plus a yard, beyond that the shape goes on flat |
| 0.9.59 | `DP_GetGameObjects` / `DP_ScanGameObjects` (game objects with state and flags, `/dperf go [watch]`), `SetWorldMarkersOnTop` (world markers through walls), shape spec `onTop` (shapes through walls) |
| 0.9.58 | World models: pool of 512 (was 128), per-addon cap `models_addon_cap` (50%), spawns return `nil` and a reason, `DP_ModelExists` adds drawn / respawn wait / culls, `DP_GetModelStats` adds refusals, peak and per-addon counts |
| 0.9.57 | `scripttime`: a function is charged to the addon whose folder its file is in (pfQuest's handlers showed as pfUI's) |
| 0.9.56 | Script handler time in play (`scripttime`, off by default): every frame script is charged to its function (`file:line`) and addon by the DLL, read from Lua by PerfLog (`DucielPerf_GetScriptStats`...) instead of wrapping handlers in Lua |
| 0.9.55 | UI load time: the slowest script handlers by function (`file:line` where it is defined) |
| 0.9.54 | UI load time: scripts credited to the addon whose code they are, and a split of the load into Blizzard UI / addons / after the addons |
| 0.9.53 | Compiled Lua cache (`luacache`): big addon files (pfQuest's databases...) are compiled once and kept in `_ducielperf_cache`; later logins and `/reload` load them about 30 times faster (UI load 7.0 -> 6.0 s at login, 4.9 s at `/reload`) |
| 0.9.52 | Fewer loading screen redraws (`loadbar`): the game redrew the loading screen after every addon file and waited for the screen refresh each time (seconds per login with many addons); now at most every 50 ms: a login with 38 addons went from 15.5 s to 7.1 s |
| 0.9.51 | UI load time: each addon's line also gives its time in the TOC file loader and in file checks |
| 0.9.50 | UI load time: each addon's line also gives the event handlers and OnLoad scripts run while it loads |
| 0.9.49 | UI load time by addon: after each login or `/reload`, `Logs\ducielperf.log` lists which addons and files took the load time (code, compiling, SavedVariables, XML) |
| 0.9.48 | Server messages by opcode: freeze reports name the server messages of a slow frame and the time each took, and `Logs\ducielperf.log` lists the slowest opcodes (with `framestats=1`) |
| 0.9.47 | Shorter start-up file walk (`walkskip`): the game no longer checks every file in folders it never reads (`.git` inside addons, `_backup`-style folders, Screenshots, Logs...) at the login screen and every UI load |
| 0.9.46 | No hook-switching freeze on the login screen: the frame counter hooks switched on at the second frame are applied together, with one pause of the game's threads instead of one per hook (a 150-350 ms freeze per game start) |
| 0.9.45 | Session info log: its login screen block (DLL list with versions, PC details) is built on a background thread (it turned out to take only about 1 ms) |
| 0.9.44 | Disk check counter: frame counter `diskCheck` (the game checking a loose file on disk), and `Logs\ducielperf.log` lists the folders with the most checks at each login screen and UI load, to find what makes the 0.4-1.2 s login-screen freeze |
| 0.9.43 | Default UI fixes (`uifixes`): chat frames fade in again after a quick re-hover, and unbound stance/self-buff buttons lose their old key label |
| 0.9.42 | Text freeze fixes (`hangfix`): `SetText` on a text with `\|01` / `\|02`, and the edit box cursor reaching the end of the text inside a colour code or link, no longer freeze the game |
| 0.9.41 | Fast Lua memory frees (`allocidx`): the Lua allocator finds the chunk owning a block through an index instead of checking every chunk (faster garbage collections) |
| 0.9.40 | Lua weak-table leak fix (`weakfix`): once-weak tables are freed again (Lua 5.0.3 fix) |
| 0.9.39 | `DP_ScanAreaEffects` for boss mods that poll; GPU time per frame (`gpuFrame`), `DucielPerf_GetSystemStats`, process id and character in freeze reports |
| 0.9.35-0.9.37 | `/dperf guid` and `/dperf lua` (where the game's object lookups and Lua-to-C calls spend their time); faster method cache hits |
| 0.9.34 | Plain-text `string.gsub` / `string.gfind` (no special character in the pattern) search the text directly instead of running the pattern matcher |
| 0.9.33 | Frame method lookup cache: addon calls like `frame:SetValue()` skip the game's class table search (idea from wow_turbo) |
| 0.9.32 | Larger text cache: no name jitter or missing letters in crowds (idea from [wow_turbo](https://github.com/athei/wow-mods)) |
| 0.9.31 | Ground shapes are freed when unused (no per-raid budget for boss mods); fix for a crash when closing the game |
| 0.9.30 | Area drawings and models spawned at a spot are drawn exactly there (they were shifted by up to a terrain grid cell); `/dperf ground` |
| 0.9.29 | Models attached with followFacing turn with a mob that faces its target; slow periods (long low-FPS stretches) in the session info log, with GPU memory; limits on the per-frame world model work |
| 0.9.28 | Nested addon folders: BigWigs raid packs load without junctions; area shapes take a `rotation`; `DP_UnitTarget` for boss mods |
| 0.9.27 | Area drawings for boss mods: filled shapes on the ground, spell areas with position and radius |
| 0.9.26 | Session info log (`Logs\ducielperf_info.log`) and `/dperf report`, with options to leave out names and PC details |
| 0.9.25 | The two loading-screen options are one: "Faster loading screens" |
| 0.9.24 | Heal numbers (SuperWoW's, vampirism included) merge like damage numbers; two-column settings window |
| 0.9.23 | Long far clip: city buildings sorted once per frame, far map chunks updated every 4th frame (both off) |
| 0.9.22 | Merge repeated group updates (off); the hidden quest log ignores group updates |

Every version, with what was measured: [What's new](https://octowow.st/git/Hapto/DucielPerf/wiki/Whats-new).
Each release's full notes: [CHANGELOG.md](CHANGELOG.md).

## Install

1. Copy `ducielperf.dll` (from a [release](https://octowow.st/git/Hapto/DucielPerf/releases)) to `<WoW>\dll\`.
2. In `<WoW>\dlls.txt`, add `dll\ducielperf.dll` and remove the DLLs it replaces:
   `dll\weirdutils.dll`, `dll\worldmarkers.dll`, `transmogfix.dll` and `dll\Interact.dll`.
3. For area drawings on the ground (boss mods), also install
   [ClassicAPI](https://github.com/brues-code/ClassicAPI) and keep `ClassicAPI.dll` in
   `dlls.txt`: the client needs it to load the palettized textures ducielperf generates
   for the drawings (without it they show solid green, and some palettized game textures
   can crash). The `!!!ClassicAPI` addon alone is not enough. ducielperf warns at login
   when the DLL is missing.
4. Start the game. The DucielPerf minimap button (or `/dperf`) opens the settings.

More: [Install](https://octowow.st/git/Hapto/DucielPerf/wiki/Install).

## Settings

Settings live in `<WoW>\ducielperf.cfg`, shared by every character, and are
changed from the settings window (minimap button, `/ducielperf` or `/dperf`).
Every key and its default: [Settings](https://octowow.st/git/Hapto/DucielPerf/wiki/Settings).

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

Details, every test and the source layout: [Building and tests](https://octowow.st/git/Hapto/DucielPerf/wiki/Building-and-tests).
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
