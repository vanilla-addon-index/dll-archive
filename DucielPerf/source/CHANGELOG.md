# Changelog

Newest first. Each entry is the text of that release (its notes for
versions without a release page); the wiki's
[What's new](https://git.duciel.dev/duciel/DucielPerf/wiki/Whats-new) has the per-feature
summary. Versions not listed were internal builds.

## Unreleased (after 1.3)

### Fixed: crash ERROR #132 at 0x004648AC when leaving the world
- OctoWoW's `WoW.exe` of 18 Dec 2026 keeps the changes of the items others wear in a queue, and reads it once more after the world is gone: if one was waiting, the game crashed. Seen when a replay lost its connection; a normal logout could do it too, with or without ducielperf.dll. The queue is now emptied when the world is left or changed. Nothing to set; on another `WoW.exe` the fix does nothing and the log says so.
- Checked in a test client, with an entry added to the queue on purpose: a logout and a connection lost during a replay crash 1.3 with the same stack, and no longer crash. The crash without that help was not reproduced (three tries).

### Fixed: quick skips in a replay could end in a disconnection
- Each +30 s skip sent the server a ping, because the pings followed the replay's clock: 12 in 8 seconds. Servers close the connection of a player who pings too often, most likely what happened before that crash (not proven: OctoWoW's limit is not known). Pings now stay 30 s apart during skips, at x2 and on pause.
- A replay whose connection is lost now ends, as with *Leave*. It went on behind the login screen and dropped the server's messages.

[docs/item-queue.md](docs/item-queue.md)

## 1.3 (2026-12-19)

For addon authors only: nothing changes on screen or in the settings for a player. Checked on a private test client; nothing was tried on OctoWoW's server nor in a real raid, in particular monsters' and other players' spell areas and the raid target icons in a group.

### For addon authors: the players around you in one call
- **`DP_ScanPlayers(out [, range [, filter]])`** -> n: the players within `range` yards (default 50) into `out[1..n]` = `{ guid, name, dist, reach, dead, x, y, z }`, reusing the tables already there. `filter`: a table whose keys are names or GUIDs, to keep only the raid. You are never listed. For proximity windows, which measured each raid member apart, ten times a second. `dist` is centre to centre; `max(0, dist - reach)` is the edge-to-edge distance UnitXP_SP3's `distanceBetween` gives by default.
- In the recording of a 33-player raid on the private test client (19 Dec 2026), 31 players in sight: 21 us a scan (20-32), against 119 us (113-157) for one UnitXP_SP3 call per member; no Lua memory. Distances equal to UnitXP_SP3's within 0.00002 yard over 73,000 comparisons, from under 5 to over 100 yards; `dead` as `UnitIsDeadOrGhost`. Not checked on OctoWoW's server.

### For addon authors: creatures by entry, with their target and facing
- **`DP_ScanCreatures`** fills three more fields: `entry` (the creature's number, the same in every client language), `target` (`"0x..."` GUID, as `DP_UnitTarget`; nil without one) and `facing` (the one its model shows, radians 0 to 2 pi, 0 = +x). Its third argument also takes entries as keys, alone or mixed with names: a creature is kept when its name or its entry is there. Same arguments, fields and result otherwise. `DP_GetModelStats().scanVersion` is 2 (nil before).
- Nothing allocated when nothing changes, garbage collections included (real Lua 5.0.3, 1,000 scans); a creature's new target can cost one 35-byte string, when nothing in Lua holds that GUID any more. Cost of a scan of 44 creatures on the private test client (19 Dec 2026): 28.3 us, 28.0 with 1.2; 0.85 us against 0.80 when the filter keeps none. Checked there: entries of 15 kinds of creatures, the target the same as `DP_UnitTarget` and cleared when lost, the facing following the player around a monster, behind the camera too. Not in a raid.

### For addon authors: who wears the raid target icons
- **`DP_GetRaidTargets(out)`** -> n: the GUID wearing each of the 8 icons in `out[1..8]` (star ... skull), false for a free one, in one call instead of a `GetRaidTargetIndex` per unit. Reads only. Checked on the private test client (19 Dec 2026) with the icons you set outside a group: the same as `GetRaidTargetIndex` after setting, moving and removing them on a player and a monster, also once it was dead, gone, or on another map. Icons sent by the server in a group, and leaving the group: not checked (one player only).

### For addon authors: told when a spell area comes or goes
- **`DP_SetAreaCallback(func [, filter])`, `DP_RemoveAreaCallback(func)`**: `func("add", guid, spellId, caster, radius, x, y, z, facing)` in the frame a spell area (Rain of Fire, Blizzard, fire patches...) appears, before it is drawn, and `func("remove", guid, spellId)` when it ends, goes out of range or the map changes: no more scan 4 times a second. `filter`: a table whose keys are spell ids, as `DP_ScanAreaEffects`, which is unchanged. Areas already there are told too. Several addons can subscribe; an error in one's function is reported once and stops neither it nor the others; /reload and logout end every subscription.
- Called in the same frame as a scan made every frame sees the area, for 40 areas out of 40, coming and going; a scan 4 times a second was 127 ms later on average, 234 ms at worst. A circle drawn from the function is on screen in that very frame. Cost with a subscriber: 0.4 us a frame, plus about 30 us each time the objects are read (once a second and when an area comes; 260 objects); nothing before the first subscription.
- Checked on the private test client (19 Dec 2026) with the player's own Flamestrike, Blizzard, Flare and Consecration: normal end, out of range and back, /reload, map change and logout with an area there, a function in error, two subscribers with one filter, subscribing, leaving and changing a filter from inside the function. Not in a raid, nor with a monster's or another player's areas.

[docs/area-callbacks.md](docs/area-callbacks.md)

## 1.2 (2026-12-19)

### The target circle shows where the unit looks
- **`circle_facing`** (on, live, options window > Features, under *World models for addons*): the circle under your target has a tip where it looks, and fades behind it. It is the game's own circle (same colours, glow, size and ground), turned to the facing the model shows instead of to the camera, so it follows a monster that turns or runs. Off, the game's circle is untouched.
- 5 us a frame more than the game's circle on the main thread, nothing measurable on the GPU; its texture is made once in 3 ms, behind the loading screen or in the click that switches it on. Checked on the private test client (19 Dec 2026), not on OctoWoW's server nor in a raid.

[docs/facing-marks.md](docs/facing-marks.md)

### Fixes
- **No more crash when the graphics restart while the frame counters are on** (ERROR #132 in `ducielperf.dll`, reading address 0, seen on the private test client on 19 Dec 2026; in every version since 0.9.38): changing a video option that restarts the graphics (`RestartGx`) gives the game a new Direct3D device, and the GPU time measurement then used a query slot it had just emptied. The counters are off by default; PerfLog turns them on when it loads, and `framestats=1` does too. Checked on the same client: three restarts in a row with the counters on, no crash, and GPU times still measured.
- **Addon folders with the wrong case** (`addoncase`, on; a player's `Interface\AddOns\pfquest\updatenotify.lua:37: attempt to compare nil with number`, again and again): the game names an addon after its folder as written on disk, and pfQuest, like many addons, compares that name exactly (`arg1 == "pfQuest"`), so in a folder `pfquest` it loaded but never started. An addon whose folder differs from its .toc only by case now gets the .toc's name, unless its own code uses the folder's. Nothing on disk is renamed; enabled addons, saved settings and dependencies are kept; two folders that differ only by case are left alone. One line per corrected name in `Logs\ducielperf.log`. A .toc put in lower case too can't be recognised. Applies at the next login. [docs/addon-folder-case.md](docs/addon-folder-case.md)
- **The camera zooms normally after a replay** (reported on 18 Dec 2026): after watching a replay with pauses, then *Leave*, one wheel notch went from first person to the maximum distance, or back, until the game was restarted; after jumping ahead or playing at x2, a notch did nothing for a while. The client's clock keeps the offset it took during the replay, but the camera's update was given the PC's time, so each zoom counted the pauses' length as time spent zooming (the freecam was not the cause). The camera now has its own clock, which starts again from the client's at every frame: zoom, view changes and easing take their normal time during a replay (paused, x0.5 to x4) and after it. Also, with the freecam on, the release of a movement key held when it was switched on reaches the game (the key stayed pressed for it). [docs/netreplay.md](docs/netreplay.md)
- **No more freeze at the start of a second replay** (two on 18 Dec 2026, the game killed both times): after a replay with time skipped ahead or played faster, *Leave*, then another replay in the same game, the game stood still for exactly as long as the first replay's clock had run ahead of the PC's: minutes. Each replay put the client's clock (`OsGetAsyncTimeMs`) back to the PC's in the middle of the click's frame, and the client's main loop (0x420C00) sleeps until its next event's time, computed from the clock read at the start of that frame, without handling its window's messages. The clock now goes on from where it is, from one replay to the next. Same steps in the test client: ahead by 99.7 s, frozen for 99.6 s before; ahead by 98.7 s, the replay plays after 0.9 s now.
- **DucielReplay's list shows the zone a recording started in**, not the one it ended in: a raid recording that ran while the player left the instance was listed as "Burning Steppes", "Blackrock Mountain", "Orgrimmar"... instead of the raid. The zone still given in the first moment after a loading screen (the one left, replaced 0.1 s later) and empty ones are not taken. Recordings already made are listed right too (read once more in the background at the first opening of the window). A recording started by hand outside the instance keeps the outside zone. Host tests; not yet checked in the game. [docs/netreplay.md](docs/netreplay.md)
- **No more freeze at the first world load with ClassicAPI 1.25.0 or later** (reported on 14 Dec 2026; DucielPerf 0.9.65-1.1, ClassicAPI 1.24.5 fine): ClassicAPI 1.25 takes the UI update's call at 0x765799 again at every UI load (`TakeAfterUpdate`: glue screen, world entry, /reload) and keeps what the call points to as the function its hook calls next. Since the second frame that was DucielPerf's timer for `uiUpdTail`, which itself called ClassicAPI's hook: after the world entry each called the other, forever, one core busy, the loading screen never left (a dump showed one frame of 38.7 s and the timer's 64 nested calls all on that call). The site timer now checks, on every call to a site it times through another DLL's redirect, timing on or off, whether the call points to that redirect directly instead of to it; if so it calls the client's function (0x768ED0) from then on: call -> ClassicAPI's hook -> our timer -> the client, each once a frame. `ducielperf.log` says so once (`framestats: wrui_Tail: call at 0x00765799 taken back by another DLL (... ClassicAPI.dll+0x...) ... (no loop)`) and the site is never chained again in that session. Host test (`tests/test_sitetimer.cpp`): a fake DLL taking the call back as ClassicAPI does loops without the guard and runs once per call with it, timing on and off. Checked in the game on 14 Dec 2026 (ClassicAPI 1.25.0): the world load finishes, and the log line came at world entry (`0x68DE8DAB in ClassicAPI.dll+0x118DAB`); /reload not yet tried.
- **Hooks shared with other DLLs** (14 Dec 2026, with ClassicAPI 1.25, nampower 5.0.2 and UnitXP v94): two hooks checked the client's first bytes and left themselves off when another DLL had detoured the function first: `perf: UI load timing: no file check split (unexpected bytes)` (0x648A30, `SFileExistsEx`: detoured by ClassicAPI, nampower 5 and UnitXP v94) and `worldmarkers: SetRaidTarget 0x4BBEC0 has unexpected bytes (another DLL?): no raid target icons outside a group` (nampower). They now accept a first instruction that jumps out of WoW.exe followed by padding and the client's bytes, hook on top (MinHook moves that jump into its trampoline: ours, then theirs, then the client's, whatever the order in `dlls.txt`) and log `... already detoured by another DLL (jump to 0x... (X.dll+0x...)), timed through it` / `chained`. For `SetRaidTarget`, chained rather than left to nampower's `NP_EnableLocalSetRaidTarget`: the solo icons then work whatever that setting and the load order; solo the outer detour sets the icon, in a group both pass the call on. Host test `tests/test_prologue.cpp` (the bytes of both functions as found in a dump, a real chain through another DLL's detour with MinHook). `docs/hook-map.md` section 8: nampower 5 (MinHook; no longer `SceneEnd` nor `SetCVar` 0x488C10; now 0x764330, 0x648A30, 0x648620, 0x51C760) and UnitXP v94 (MinHook, 21 hooks, no UPX, no math replacements), checked on the DLL files. In the game (14 Dec 2026) the log shows both hooks installed on top of another DLL's; the solo icons themselves have not been tried with nampower 5.
- **World replays: no freeze when going back** (DucielReplay's bar: *-10 s*, *-30 s*, *< Mark*, a click behind the time shown, or more than 2 minutes ahead): the save state a rewind starts from was read from the recording, entry to target, inside the click (`DucielReplay_Control`), 160-300 ms for the raid recordings of December: 36 freezes and 6 s in the week of 7-14 Dec 2026 (`DucielReplay.lua:605` on the Lua stack, `WorldTracker` and zlib in the samples). The click now only starts the reading; the replay stands still ("rewinding to ...") while it goes on a slice per frame within `netplay_seek_budget_ms` (100 ms), then the loading screen comes as before. Same save state record for record (host test against the old reading, in slices of 1, 64 and all records); a seek clicked meanwhile starts it again for the new target, *Leave* drops it. Watching replays only: benchmarks build theirs at once as before, behind their loading screen.

### Escape keeps resurrections and summons
- **`esc_requests`** (on, Features tab, live): Escape pressed to close a window or drop the target also refused the resurrection on screen, or closed the summon with no way to accept it. These requests now stay, and Escape does what it normally does besides: other popups, menus, cast, windows, target, game menu. *Decline* / *Cancel*, *Accept* and the time limit are unchanged, and so is every other popup (group, trade, duel...). Covers the client's three resurrection requests, the summon, and the battleground spirit healer's countdown. In the DucielPerf addon (Lua only): the popups' definitions are not changed, so addons that alter or skin them (pfUI) keep working. Not covered: an addon with its own window for these requests. Off: the game's behaviour.

### For addon authors: spell icons in the world
- **`DP_SpawnIcon(spec, x, y [, z])`, `DP_AttachIcon(spec, unit)`, `DP_UpdateIcon(id, spec)`**: a spell icon, always facing the camera, above a point, a unit (token or GUID) or a game object (GUID), alone or with a ground shape. The spec is a spell id, a texture path, or a table: `spell` or `texture`, `size` (1 yard), `alpha`, `height`, `float` (slow movement up and down, off), `duration`, `onTop` (through walls, off), `untilDeath` (off). Above a unit the icon stays over its name, plate and raid icon. It follows its target and is removed when the client no longer knows it; /reload and logout remove all. Ids work with `DP_RemoveModel`, `DP_ModelExists`, `DP_SetModelPosition`, `DP_AttachModel`. New refusal `"no texture"`; `DP_GetModelStats`: `icons`, `iconVersion` (1).
- An icon is a small generated model (billboard bone, floating on a global sequence) in the ground shapes' pool: no new hook, nothing with no icon, about 4.5 us an icon a frame on a target (62 icons: 0.31 ms, measured in the game on 18 Dec 2026). Checked on the private test client: the three anchors, floating, death, map change, /reload, logout; not in a 40-man raid.

[docs/world-icons.md](docs/world-icons.md)

### For addon authors: a spell's icon in a ground shape
- **`icon` in the spec of `DP_SpawnGroundShape`, `DP_AttachGroundShape` and `DP_UpdateGroundShape`**: the spell's icon (a spell id or a texture path) laid on the ground inside the shape and cut with it, so a zone shows which spell it is (Rain of Fire...). Optional: `iconAlpha` (0.6), `iconSize` (1 = the largest circle the shape holds), `iconFade`, `iconBlend = "add"`, `iconTint` (in the shape's colour, as light), `iconFace` (upright for you when the shape is made or updated; on), `iconRotation`. An icon the game does not have: the shape without it. `DP_GetModelStats()`: `shapeIconVersion` (1), `shapeIcons`, `shapeIconsMissing`.
- A second batch of the same model: no new hook, and a shape without an icon keeps the same file. Measured on the private test client (19 Dec 2026): 40 shapes of 8 yards, 3.93 ms a frame with icons, 3.78 ms without; 40 on a running player, 0.37 ms of update a frame against 0.30. Not checked in a real raid.

[docs/ground-shapes-icon.md](docs/ground-shapes-icon.md)

### For addon authors: `DP_GetCachedItemIds`, cheaper calls and paging
- **A call costs in proportion to what it asks** (13 freeze reports from 10 to 13 Dec 2026 had one 20 ms sample inside aux's `DP_GetCachedItemIds(1, 99999)` at login, each on the DLL's read of the client's item records, none in Lua): a range narrower than the client's item table (65,536 ids for OctoWoW's) now reads only the records that can be in it, so aux's 5,000-id slices each cost 0.27 ms instead of 1.8 ms on the host (cold memory, the ids of the real `itemcache.wdb`); the records are read ahead, the ids sorted with a bitmap, and the result table made at its final size and filled with raw sets (no table growth). A whole-range call: 3.2 ms to 2.1 ms on the host. The ids returned and the two-result call `DP_GetCachedItemIds(minId, maxId)` are unchanged.
- **Paging: `DP_GetCachedItemIds(minId, maxId, maxCount)`** -> ids, n, nextId: at most `maxCount` ids, the smallest of the range, and where to resume (`nil` when the range has no other id). One page costs in proportion to `maxCount` on a dense range, and at most about one walk of the cache on any range.
- The aux patch ([docs/patches/aux-cached-item-ids.diff](docs/patches/aux-cached-item-ids.diff)) is now the sliced version of duciel's aux fork (one 5,000-id slice per scan step).

[docs/item-cache.md](docs/item-cache.md)

### Less CPU
- **nampower's pointer checks without the walk through memory** (`np_ptrcheck`, on, group *Raids and big pulls*; nampower 5.0.2 only): nampower replaces `frame:GetName()` and checks the frame's address and its vtable with `VirtualQuery` each time. Windows answers with the size of the whole memory region, which it walks: 0.4 us for a page, 17 us in 4 MB, 69 us in 16 MB. When many units or gear slots update at once (and when a replay goes back), the interface asks thousands of names: 22.8 s of the 178.5 s of freezes of 15-18 Dec 2026 (12.8%). DucielPerf now answers that check by asking Windows about the one page (`QueryWorkingSetEx`): about 0.5 us whatever the region, on nampower's own code. Nothing is remembered: memory freed or protected since the last check is refused at once, and any page that is not in memory and readable still goes to `VirtualQuery`. nampower absent, of another build, or already redirected by another DLL: nothing is changed (the log says so). Live; `np_ptrcheck=-1` leaves nampower alone. New frame counters `npPtrCheck` (checks, time) and `npPtrFast` (those without `VirtualQuery`) in the freeze reports, and a line in `ducielperf.log` and `ducielperf_info.log` at each login screen and UI load. Host tests; the gain in the game is not measured yet. [docs/nampower-ptrcheck.md](docs/nampower-ptrcheck.md)

### Loading
- **The UI load's final garbage collection behind the loading screen** (`gcload`): the collections skipped while the UI loads end in one full collection; it ran at the next allocation check, already in the world, as a separate hitch of about 200 ms 0-1 s after the loading screen (43 in the week of 7-13 Dec 2026, 9.2 s, every build). It now runs at the end of the first frame drawn in the world, before that frame is shown, so the loading screen still covers it, and only at the point the client's own checks use: the client's current Lua state, no Lua function running (SceneEnd is reached from the main loop), no collection under way, the collector enabled; otherwise the next check collects, as before (a /reload in combat still leaves it to `gcdefer`). `ducielperf.log` says which: `gcload: ... final collection Y ms before the world showed` (or `at the next check`). Host tests; not yet checked in the game.

### Logs (nothing else changes in the game)
- **A freeze is reported while it lasts** (freeze watchdog): after 4 s, 15 s and 60 s, then no more, so a game that is killed leaves its report. `still frozen, report 1 of 3` in the header; on top of the usual samples, the main thread's registers and stack at that moment, the stack of every other thread, and the last replay step. Written without the heap, the loader lock or any lock of the logs (the stuck thread may hold them) and flushed to the disk, with one line in `ducielperf_info.log`. Also when the game is no longer the window in front; not for a minimized client that still answers. Loading screens draw frames of their own: they do not count as one long frame.
- **The steps of a replay's start and of *Leave* in `ducielperf_info.log`**, with the process id: file, number of the replay in this game, how far the client's clock is ahead, objects removed, world entry, map load, caught up. `ducielperf.log` is replaced at every launch, so it was gone after a kill.
- **World Markers key bindings**: no more "Binding header WORLDMARKERS is defined more than once" in `Logs\FrameXML.log`.
- **Network journal: "game closed by this client (no logout)"**: without a logout request or `SMSG_LOGOUT_COMPLETE`, a world exit whose last message sent is `CMSG_CANCEL_TRADE` (0x11C, which the client sends when it closes: quit, Alt-F4) less than 1 s before the end now reads so instead of "left the world without SMSG_LOGOUT_COMPLETE (disconnect?)"; every other case stays "disconnect?". Such a block also gets a `last message sent:` line. Replayed over the whole journal of 7-13 Dec 2026: the 10 "disconnect?" read "game closed", the 64 logouts unchanged. The journal now names the movement messages (`MSG_MOVE_*`, 0x0B5-0x0ED), `CMSG_CANCEL_TRADE` and some 30 other common ones (loot, trade, channels, attack, `SMSG_CAST_RESULT`...). Host tests from real journals.
- **Disk checks in `ducielperf_info.log`**: at the login screen and at each UI load, one line with the game's disk checks since the last one (count, time, folders, walkskip) and the 6 folders with the most checks (calls, ms), to decide what `walkskip` should skip next; until now only in `ducielperf.log`, which each process overwrites. The account folders count as one (`wtf\account\*`), a folder outside the game folder as `(outside the game folder)`: the info log never names the account. The walkskip list is unchanged.
- **Info log: `m2animlod` no longer "restart needed"**: the settings line, written when the DLL loads, read `m2animlod=0 (saved 1, restart needed)` at every start (145 of 145), because m2animlod installs itself at the first frames; it now shows the value it will have.

## 1.1 (2026-12-14)

### Area drawings (ground shapes)
- **Ground shapes cut by the line of sight** (for DucielAggro's aggro rings): a circle or cone spec with `los = true` stops, direction by direction, where the mob at its point stops seeing a player standing there: the segment from the mob's head (z + its collision height) to the player's (ground + their collision height), as the server tests its aggro (vmaps without the terrain: a mob sees through a hill). Computed in the DLL: up to 64 directions in world axes (one every 2.5 yards of rim, at least 24; `losRays` 16-96), one ray each when nothing is in the way, a confirmation ray and a short search when something is, one more ray at the middle where two neighbours differ much (shadow edges stay sharp). Every ray counts in the frame's ground-ray budget (2 ms): a computation cut short goes on next frame, the flat shape meanwhile. An LRU cache of 256 points (map, point, heights, radius, flags) means a mob standing still never casts again, and the player moving changes nothing. The mesh's outer edge follows the radii (straight along a wall between two cut directions, the arc elsewhere), the fill and the dashed band with it; a cone's sides end inside the outline. Options: `losFrom`, `losTo` (the eye and target heights; by default the attached unit's and the local player's collision heights, refit when they change, e.g. mounting), `losFlags` (default 0x100011: M2 and WMO collision and entities, no terrain; to be confirmed in the game). A shape with `los` is refused on a rectangle.
- **`zCut`** (any shape): the parts of the draped shape more than `zCut` yards above or below its point are not drawn (alpha 0), for the server's 3-yard height limit on aggro.
- **`DP_LineOfSight(x1, y1, z1, x2, y2, z2 [, flags])`** -> visible, fraction, hit x, y, z, and **`DP_UnitLineOfSight(unitA, unitB [, flags])`** -> visible, fraction (head to head); `DP_UnitWorldPosition` returns a 6th value, the unit's collision height. Segments are limited to 150 yards and the flags to 0x120133 (the call that crashed for UnitXP_SP3 with longer rays and the camera's flag are refused). `DP_GetModelStats` gets `losFits`, `losRays`, `losCacheHits`, `losPending`, `losMs`, `losCacheEntries`.
- **Merged ground shapes** (`merge = "<group>"`, a string or a number, any shape): the ground shapes of one addon with the same group draw their union, for a pack's overlapping aggro rings: each leaves out its edge (outline, dashes, stripes) inside the others and its fill inside those spawned before it, so an overlap has one edge and is filled once (in the oldest shape's colour). The draped mesh is cut in the DLL (triangles inside dropped, those across the border cut to 1/128 of an edge, against circles, donuts, cones, rects, the line of sight outline and `zCut`), again only when a shape of the group near it comes, goes, moves or changes (bounding circles; at most 2 cuts alone per frame, no ground ray). `DP_GetModelStats()`: `mergeShapes`, `mergeCuts`, `mergeRecuts`, `mergeRecutsSame`, `mergeWaiting`, `mergeMs`. Host bench, 40 circles of 8-20 yards in a dense pack: +0.001 ms per frame standing still, +0.10-0.14 ms on average with 8 to 20 of them walking or running (p99 +0.18-0.31 ms), neighbours cut again 150-250 ms after a move. Without `merge`: the same files, byte for byte, and the same time. Host tests (`tests/test_shapemerge.cpp`: 2 and 3 circles, a cone and a circle, a shape cut by the line of sight, `zCut`, a group of one, other groups), not yet in the game: [docs/ground-shapes-merge.md](docs/ground-shapes-merge.md) has the checklist.
- **Merged shapes, crash fixed** (found in the game on 11 Dec 2026, DucielAggro with `merge = "aggro"`): a merged ring entirely inside the others of its group (a small ring inside a big one) lost all its triangles, and its model file had a view with a batch and no triangle; the game's M2 draw list reads a per-batch array that it only allocates for a view with triangles (0x71D88D), so ERROR #132 at 0x707CE2 reading 0. Now such a shape keeps one triangle of no area (nothing drawn), no model file is ever written without triangles, and every cut is checked before its file is made (16-bit counts, indices in range): a cut that would not be a model the game can draw leaves the shape whole, counted in `DP_GetModelStats().mergeWhole` and logged ("models: merged shape ... drawn whole"). Host tests: the crash's case (291 vertices, 0 triangles), a ring inside a ring, a cone inside a circle, 150 random packs of circles, donuts, cones and rects, a cut past 65,535 indices drawn whole.
- **Merged shapes, order and timing** (reported by DucielAggro on 11 Dec 2026: in Molten Core, right after a /reload, rings with `merge` stayed whole until each left and rejoined its group through `DP_UpdateGroundShape`): a shape told its group only when it was fitted, so a move under the fit's `move` yards, two moves before a fit, going away and back, or a `zCut`, hole or angle change that kept the reach left the neighbours' cuts made against where it had been, for good. Now a shape also tells its group when it settles (still 150 ms after moving) and whenever anything the others test of it changes, and a settled shape whose own cut was made elsewhere is cut again: at rest, every cut is the one the group as drawn gives, whatever the order and timing (host tests: 5 timings of a pack giving the same files, 80 random histories). Marks only go to the shapes a change can reach (their mesh as fitted, not the ones all inside an older plain circle): on the host bench, about half fewer cuts finding the same result (75.7 to 56.8/s with the cap, 207 to 105/s without, 8 walking), neighbours cut again 125-151 ms after a move instead of 156-250. `DP_GetModelStats()` gets `mergeMarks` and `mergeSettles`.
- **Merged shapes, cuts alone never stall** (reported by DucielAggro on 11 Dec 2026 with the build after d17fb46: Garr's pack in Molten Core, 22 still rings all marked and none cut for a minute, `mergeWaiting` 22): the cuts alone (a neighbour changed, no ground ray) were queued with the fits, so the update's budget spent before its fits (3 ms) or a fit cut short by the ray budget, sorted first, kept them waiting for good. They now have their own queue after the fits, the shape marked first cut first, at least one a frame and a second within the update's budgets, independent of the fits' timing; a failed one waits 1 s. Host test: that pack with the budget spent and a fit always cut short drains to 0. Host bench: within noise of before (+0.17-0.19 ms per frame with 8 to 20 moving, under 0.2). `DP_GetModelStats().mergeVersion` = 2 tells an addon the fix is in (absent before).
- **Ground shapes on rocky ground: the edge stays above it** (reported by DucielAggro on 11 Dec 2026: in Molten Core, parts of 20-23-yard rings without fill went under the rocks): a draped shape lay on a grid of ground samples about 1.4 yards apart, and a rock between two samples covered the edge. Each edge vertex of a still shape now casts one ray of its own (on a 0.25-yard world lattice, own cache, same ray budget) and is raised to the ground there when that is more than 0.05 yard above the grid, never lowered: flat ground and uniform slopes keep the same heights and files, no visible floating. A unit's shape on the move keeps the grid's heights and gets its edges once the unit has stood still for 250 ms. Cost: about +270 rays on the first fit of a 23-yard ring (grid 273), none on the move, one more fit at each stop (~294 edge rays, the grid from the cache). Host test on a bumpy floor (400 bumps): edge vertices under the ground 6-17 -> 0 per shape, edge length under it 2-6% -> 0-1.6%. New optional spec field `lift` (yards above the ground, 0.1-5, default 0.2; another value adds `_H` to the file name). `DP_GetModelStats()`: `drapeVersion` = 2 (absent before), `groundEdgeRaysCast`, `groundEdgeRaysCached`. See docs/ground-shapes-relief.md.
- **Ground shapes no longer stay flat when the frame is busy** (reported by DucielAggro on 11 Dec 2026 with main 6286fdc and three game clients open: on Garr's pack in Molten Core, 17 of 22 rings stayed flat at the mob's height, under the rocks, and uncut, for minutes; `groundShapes` 5): the fits ran last in the world update within its 3 ms from the update's start, and the work before them (units, entities, the merged shapes' group) took about 3 ms there, so they hardly ever started. Now the fits always have their 2 ms ray budget from their own start (more only while the update is under 3 ms), shapes never fitted go first, an attached shape's first fit is the grid's only (its edges come with the fit at its unit's stop, 250 ms later), and a fit cut short 4 times in a row lets the others go first. Host test with 3-3.8 ms of work before the fits: 0 -> 22 rings fitted at 1 s (all in 0.43 s); the fits' share of a frame is unchanged (2.2 ms at worst, as in a light frame before), so a busy frame gains it only while shapes wait for a fit. `DP_GetModelStats`: `drapeVersion` 3, `groundShapesFlat`, `groundFitsYielded`, `preFitMs`, `preFitMaxMs`. [docs/ground-shapes-relief.md](docs/ground-shapes-relief.md)
- **Halos: the fill's fade from the contour (`fadeIn = <yards>`)** (for DucielAggro's halos on aggro rings): with `fillEnd`, the alpha is `fillEnd` on the shape's final contour and goes down to `fill` (usually 0) `fadeIn` yards inside, instead of from the shape's point: along the outer edge, the line of sight walls, a donut's hole, a cone's or rect's sides. With `merge`, it is measured from the group's outline, after the cut (the depth inside the union, at each fill vertex): one glow along the pack's outline, each piece in the colour of the ring whose edge it is, the inside clear, no ghost arc and no mosaic at hidden edges even with different colours (before: a red ring's band inside a pale ring drawn pale, a jump of 0.39 at a hidden edge; now under 0.02). A `zCut` border has no band; near where two outlines cross, the older ring fills the overlap (its colour for a yard or two). File suffix `_F`; an older DLL ignores the field; without `fadeIn` the same files, byte for byte. Host bench: halos merged +0.06-0.13 ms per frame (8 to 20 moving), under the filled rings' cost; the other cases unchanged. `DP_GetModelStats()`: `fadeVersion` 1 (absent before), `mergeFades`. Host tests only so far: [docs/ground-shapes-fade.md](docs/ground-shapes-fade.md) has the checklist.
- Without `los`, `zCut` and `merge`, nothing changes: same specs, same file names, same meshes. Checked on the host (`tests/test_losradii.cpp`: walls, a pillar, floors, cones, the budget, the cache, the meshes, the file names), not yet in the game: [docs/ground-shapes-los.md](docs/ground-shapes-los.md) has the checklist.

## 1.0.1 (2026-12-10)

### Bug reports (diagnostics)
- **Crash report** (`crashlog`, on): when the game crashes, `Logs\ducielperf_crash.log` gets a report before the game's own (ERROR #132 and its minidump still come as before): ducielperf's version and link time, the exception and its address, the DLL it is in with the offset (WoW.exe, ClassicAPI, nampower, SuperWoW, ducielperf...), the registers and the code bytes there, the call stack (frame chain and the return addresses found on the stack, each as DLL+offset), the running Lua functions (file:line), the last 64 network messages and the loaded DLLs with their link times. It is written from a detour of the game's own crash filter, so only a crash the game reports gets one, and it reads memory without risking a second crash (no allocation, no lock). Checked on the host with the real DLL and a real crash, not yet in the game.
- **Network message journal** (`netlog`, on): the last 1024 messages received from the server and sent to it (time, message, size) are kept in memory, at no measurable cost (no file per message). When you leave the world (logout, logout by the server, disconnect) they go to `Logs\ducielperf_net.log` with what the logout messages say: was `CMSG_LOGOUT_REQUEST` sent, did `SMSG_LOGOUT_RESPONSE` come before `SMSG_LOGOUT_COMPLETE`, how long after `CMSG_PLAYER_LOGIN`; `ducielperf_info.log` gets one line ("world left: logged out by the server: this client did not ask..."). The `CMSG_LOGOUT_CANCEL` the game sends by itself when its 20 s logout popup closes, just after `SMSG_LOGOUT_COMPLETE`, does not count: before 10 Dec it made every logout with the wait read "logged out by the server" (41 of the 58 world exits of 9-10 Dec; replayed with the fix, all 41 read "logout asked by this client"). A cancel the server acknowledged (`SMSG_LOGOUT_CANCEL_ACK`) and then a logout reads "logged out by the server"; a cancel it did not acknowledge, or a refused request, then a logout, reads "unclear". `/dperf netlog` writes it at once; the crash report has its last 64 messages. Made for the benchmark night of 4 Dec, when games were sent back to the character screen 2.7 s after entering the world and nothing said who asked. Needs the replay hooks (`replay=1`, the default). In the game on 9-10 Dec: 58 world exits written (logouts with and without the wait, disconnects); no kick yet.

[docs/crash-report-netlog.md](docs/crash-report-netlog.md)

### Measuring
- **Allocations in freezes** (`allocstats`, off, Expert mode): with the freeze watchdog on, each report in `Logs\ducielperf_freezes.log` ends with who allocated memory during the frame, on the main thread: page commits, reservations and releases (`NtAllocateVirtualMemory` / `NtFreeVirtualMemory`: `VirtualAlloc`, heaps growing, VanillaHelpers' or Storm's regions) over the whole frame, and heap calls (`HeapAlloc`, `malloc`, `new`) and the game's allocator (`SMemAlloc`, `SMemReAlloc`) from a third of the watchdog threshold on. Calls, bytes and time per path, per module (WoW.exe, its Lua code apart, each DLL) and for the 12 slowest call sites (module+offset; a commit made inside `SMemAlloc` names who called it), with the frame's page faults and commit change and the session's totals so far. `/dperf allocstats [on|off]` prints the session's totals and writes them to the same file; `tools/allocstats.py` sums a whole log (a game session or a benchmark night, `--sessions` per game process). Made to find who is behind the 788 freezes spent for 30% or more in `NtAllocateVirtualMemory` before deciding on committing memory ahead. Measurement only; on the host a heap call costs 0-10 ns more while no frame is long, ~80 ns more inside one (it hooks ntdll's allocation functions while on, hence off by default). Benchmark night of 10 Dec (n4, on): 254 freezes (184 s), allocating took 4.2% of their time (7.8 s, mostly the game's own `SMemAlloc` from WoW.exe), and none spent 30% of its frame allocating.

[wiki: Allocations in freezes](https://git.duciel.dev/duciel/DucielPerf/wiki/Allocations-in-freezes)

### Benchmark replays (fixes, for measuring)
- **The same camera in every run of a benchmark session** (`netplay_camera`, on): in one game session (`netplay_session=1`) the frame time went round a cycle of the run's number (Firemaw: about 24 runs, +-1.4 ms around 7.2 ms, in the nights of 5 and 8-9 Dec), in what is drawn. The game's camera outlives a run's world rebuild, so each run started from where the one before left the view. At the end of every benchmark run's catch-up (before the preroll), the first run included, the camera's distance, angles relative to the player and their easing are now put back to what they were at that moment in the session's first run. Watch replays are not touched. The camera is logged at that moment and at the window's start and end (`ducielperf.log`, the run's summary), and `bench_runs.csv` gets `cam_yaw_deg`, `cam_pitch_deg`, `cam_dist`, `cam_moved`, `cam_reset`. Checked in the benchmark night of 10 Dec (n4, 4 games of 25 Firemaw runs): yaw, pitch and distance were the same at every run's start within each game, and the cycle went from +-1.4 ms (R2 0.96) to +-0.03 ms (R2 0.11), noise.
- **No more effects piling up from run to run** (`netplay_fxflush`, on): finished spell effects whose model left with a run's world were never freed, and the game walked them every frame (`wuModelLists`, a little more each run). They are released when each benchmark run's world is cleared; `bench_runs.csv` gets `fx_finished` and `fx_released`. Live play is unchanged. Night n4: `fx_finished` at each run's end stayed flat (33 to 41 over the 25 runs of each game).

[docs/netreplay.md](docs/netreplay.md), [docs/bench-campaign.md](docs/bench-campaign.md)

### Defaults checked (benchmark night of 10 Dec)
- Kept on: `framelevel`, `layoutqueue` and `uifixes`, switched off one at a time on Firemaw now that the camera no longer drifts: no difference seen (each within +-0.01 ms of 8.07 ms, 15-16 runs each). No default changes in 1.0.1.

### New for addon authors: `DP_GetCachedItemIds([minId [, maxId]])`
- Returns the ids of the items the client's item cache holds (a table in ascending order, and its size), read from the cache `GetItemInfo` reads: exactly the ids `GetItemInfo` answers for now. Items asked from the server without an answer yet are left out. Read-only, nothing asked from the server; nil if the client's code is not the expected one. For aux, which probes `GetItemInfo` for every id 1..99999 at each login (351 freeze samples): a 14-line patch for aux ([docs/patches/aux-cached-item-ids.diff](docs/patches/aux-cached-item-ids.diff)) walks the list instead, with the old loop kept when the function is missing. With OctoWoW's cache (51,538 items, 26,439 in aux's range): 26,439 `GetItemInfo` calls instead of 99,999, 53 steps instead of 200, the same result (aux's real code in Lua 5.0 on the host: about 165 -> 55 ms). Not yet checked in the game.

[docs/item-cache.md](docs/item-cache.md)

## 1.0 (2026-12-09)

### Settings window
- A simple view with one checkbox per group of settings (Faster loading, Faster addons, Smoother interface, Raids and big pulls, Long view distance, Windows scheduling, Game bug fixes), and an Expert mode with every setting one by one. `/dperf group` and `/dperf expert`.

### New
- **World boss lockouts in the Raid Info window** (`worldboss`, on): the server locks you out of a world boss (Azuregos, Lord Kazzak, the dragons, Dark Reaver of Karazhan, Concavius, any other) until the weekly reset but only says so in the chat. Its "You are now locked out of *boss* until the next weekly reset." (and "You are already locked out of...", for a lock not known yet) is recorded per character in `WTF\ducielperf_worldboss.txt`, written at once, and the Raid Info window lists the locks after your raid saves, with `-` as the ID and the time left. They end at the next weekly reset: Wednesday 02:00 UTC, the raids' one (checked in recordings of 26 Nov - 4 Dec), learned again from your 7-day raid saves if the server moves it. Other addons still see only the server's saves; nothing is recorded during a replay. `/dperf wb` lists them and the next reset, `/dperf wb remove <boss>` / `clear` forgets them. [docs/worldboss-lockouts.md](docs/worldboss-lockouts.md)
- **Queued instance reset** (`reset_queue`, on): "Reset all instances" (your portrait's menu, stock or pfUI, or `/dperf reset`) fails while someone of the group is still inside, offline or zoning in ("Cannot reset *instance*. There are players still inside the instance."). The reset now stays queued: one chat line says so, it is tried again every 5 s and at once after a group change or a loading screen, until it works ("queued reset done"), you are no longer the leader, you enter an instance, you cancel it (the menu entry, which reads "Cancel queued reset", or `/dperf reset cancel`) or 10 minutes have passed. The retries' refusals are kept out of the chat; resets made by other addons are left alone. An offline member is refused by the server itself as long as they are in the group: one line names the offline members, and the reset is tried again only when one comes back or leaves the group (same 10 minutes), not every 5 s. [docs/queued-reset-pvp-menu.md](docs/queued-reset-pvp-menu.md)
- **PvP toggle in your portrait's menu** (`pvp_menu`, on): right-clicking your own portrait (player frame, pfUI's too) shows "Enable PvP" or "Disable PvP", as `/pvp`. After turning it off you stay flagged five more minutes: the entry reads "PvP: turning off..." until the flag drops, and clicking it keeps you flagged. The text follows the PvP flag you asked for (ClassicAPI's `GetPVPDesired`, or the client's "You are now flagged for PvP..." messages), so it reads "Disable PvP" at once, also in a sanctuary; in pfUI's menu (ClassicAPI's copy of it) the texts are now updated too (they stayed "Enable PvP" and "Reset all instances").
- **Warning when script profiling is on**: ClassicAPI's `scriptProfile 1` (saved in `WTF\Config.wtf`) puts a hook on every Lua call and return, for every addon: a Lua call costs about 220 ns instead of 11. DucielPerf now says so at login, with the command to turn it off (`/console scriptProfile 0`, then `/reload`). Raid replay, same hour: script time -28%, p99 frame time -10% with it off. Replay benchmark reports get a `Lua hook:` line. [docs/luavm-callpath.md](docs/luavm-callpath.md)

### New, off by default
- **Unit and bag event merging** (`coalesce_aura`, `coalesce_health`, `coalesce_power`, `coalesce_bags`): repeated events of one unit or bag in a frame reach addons at most twice. `/dperf events` shows which frames each event reaches and whether they do anything. Not yet checked in play.
- **Rebuilt Lua interpreter and table lookups** (`luavm`, `luahget`): the same results, faster in `/dperf luavm bench` (1.46x geometric mean), but a 40-man raid replay ran 8.7% slower with both on (benchmark night of 8-9 Dec). They stay off.
- **Faster particle vertices** (`shadow_particlefill`) and **ground effect query cache** (`fxcache`): no difference measured in a 40-man raid replay (Nefarian, 5 Dec: +0.6% and +0.5%, inside the noise). They stay off.

### Changed
- Power events of hidden unit frames are muted too (`hiddenunitevents`), where the frame registered them.
- `DP_GetNearbyCreatures(range [, unit])`: the scan can be centred on a unit (a token such as `"pet"` or `"target"`, or a `"0x..."` GUID, resolved as `DP_UnitWorldPosition` does), e.g. the creature you control with Eyes of the Beast or Mind Control. It returns the table and `ok`: true without `unit` or when it was found, false when it was not (the scan is then centred on you, as before) or out of the world. Only creatures are listed (pets and controlled creatures included, the centre one at distance 0); players never, your own body included. Same cost per call.
- `gcdefer` / `gcload` always collect once the Lua heap reaches 400 MB (the game stops at 500 MB).
- DucielReplay records raids and dungeons by itself (two checkboxes).
- `/dperf help` is one short line per command (the single message overflowed the chat).
- Diagnostics used only for investigations (`/dperf modsample`, `callprobe`, `groupdiag`, `capi_*`) are now in diag builds only (`./build.sh diag`).
- The separate `uilayoutfix.dll` test build is gone: its fix has been the `layoutqueue` setting since 0.9.5.

### Benchmark campaigns (tools, for measuring)
- **A night of replay benchmarks without anyone at the computer** (`tools\bench-campaign.ps1`, [docs/bench-campaign.md](docs/bench-campaign.md)): a JSON file lists segments, each a recording and the part of it to measure (a marked fight, or a time window `"start": "65:27", "end": "68:22"` on DucielReplay's clock), with its own experiments (sets of settings to compare, runs, games) and settings. The games go through the segments in turns, forward then backward, so each experiment has games early and late in the night; the rows are tagged `<segment>.<experiment>` and the report (`tools\bench-analyze.py`) has a part per segment. Example: `tools\campaign-night.json`, five recordings (Razorgore, Vael and Nefarian of 3 Dec, Firemaw and Hakkar of 26 Nov), about 7 h.
- The night goes on through failures: a game logged out to the character screen at each world entry is killed within 15 s instead of after 15 min (seen from 05:10 to 09:30 on 4 Dec: three of the four recordings made no run), a failed game passes to the next experiment and only repeated failures wait (2 to 30 min), a window the DLL refuses skips its segment at once, an error in the script is logged and counted as a failed game. Started again, the campaign carries on from the rows already in `bench_runs.csv`, a game cut short included.
- **Warm-up and order of the variants** (the 5 Dec night's Firemaw and Razorgore results were wrong: the frame time falls for ~15 min in each game, from 8.2 to 5.8 ms on Firemaw, and the variants kept the same places in both games, so `gcdefer=0`, `weakfix=0` and `uifixes=0` looked 17-22% faster): `warmup_s` (or `warmup_runs`) leaves out the first runs of each game, made into runs from the spacing of earlier runs (900 s: 9 runs on Firemaw, 5 on Razorgore, after which no position effect is left); the variants' order changes from game to game (`game_order`: `rotate`, a Latin square, by default; `reverse`, `shuffle`, `same`). The report shows the position effect inside the games (flagged from 1%), the warm-up runs against the plateau and each variant's mean place.
- **Frozen addon profile** (`"addons"`): the bench character's loaded addons, their versions and a hash of their code are checked against a reference (`-SaveAddonProfile`, or an `AddOns.txt`) before the night and before each game; a mismatch stops the campaign (`on_mismatch`: `refuse`) or is logged (`warn`). Each game's fingerprint goes to `campaign_<name>\games.csv` and the report.
- **A reference segment every night** (`"reference": true`, one variant `["base"]` allowed): the report shows its base runs night by night. Rows count from the campaign's first start, so a segment can keep its name from night to night.
- **Logged out at each world entry, the campaign pauses** (`kick_pause_min`, 30, 60, 60 min) and then tries the same experiment again, instead of going through every experiment as on 4 Dec (05:10-09:14, all of them burnt); a failure of the experiment's own only when the kicks go on after the last pause.
- `pfui_ab` (`ducielperf.cfg` only, nothing in the DLL reads it): bits read by a pfUI copy with DucielPerf changes, so a benchmark can switch those changes live.
- DLL: `Replays\bench.txt`'s second line takes `@start-end` or `@start+length` (seconds) besides the fight number; several sets of settings switched live between runs in balanced order (`variants: base | k=v | k=v k2=w`, up to 16 of 16 keys); `bench_runs.csv` gets the main thread's and the process's CPU per frame, other programs' load, focus and cursor flags, the run's number in the game, a tag, the world load time and the window's start; "benchmark not started: ..." in `ducielperf.log` when the window cannot be replayed.

### Defaults checked against the benchmark nights (5 Dec and 8-9 Dec)
Each setting switched away from its 1.0 default in turn, in replays of 40-man raids (`tools\bench-campaign.ps1`); the figures are how much longer the frame took that way.
- Kept on, confirmed: `gcdefer` (+11% off), `luastrings` (+9%), `allocidx` (+9%) and `methodcache` (+3%) on Razorgore (Lua and addon messages); `uimerge` (+21%) on Firemaw; `chunkcull` (+6%), `chunkcull_3d` (+9%) and `m2animlod` (+3%) outdoors in Zul'Gurub (Hakkar); `m2anim_threads=0` +2% on Vael; with the loading settings off the world load took 5.4 s instead of 2.6 s.
- Kept on, no measurable difference in these fights: `framelevel`, `layoutqueue`, `visibleitem_skipui`, `uifixes`, `weakfix` (fixes, or gains on other frames such as gear swaps).
- Kept off: `luavm` + `luahget` (+8.7%), `chunkthrottle` (+7%), `wmosort` (+8%), `ft_merge` and `ft_projcache` (+1.5% each on Nefarian), `shadow_particlefill` and `fxcache` (no difference).

### Lower cost of the DLL itself
- `luavm` and `luahget` off cost nothing: the game's Lua interpreter and table lookups are no longer detoured unless one of them is switched on.
- `m2animlod` / `m2anim_threads`: the per-model counters no longer use locked operations shared by every thread; the effects, lighting and animation time call sites are redirected only while the frame counters are on.
- `chunkcull`: the draw check call sites are redirected only while `chunkcull_verify` is on, and the depth-plane log lines every 10 seconds are in diag builds only.
- DucielReplay no longer makes garbage while nothing happens: it was the second-largest garbage source of all addons, about 44 KB/s in every session even without a recording or a replay (a new 5 KB status table ten times a second). The addon now reuses one table (`DucielReplay_Status(t)` fills `t`; without an argument it still returns a new one), polls once a second when its window is hidden and nothing is recorded or played (ten times a second again at once after a command, when the window opens, or within a second when the DLL starts a recording), and builds its texts again only when they change: 0 bytes/s idle or recording with the window hidden, about 0.1 KB/s with the window or the replay bar shown. [docs/netreplay.md](docs/netreplay.md)
- The mouse pick reuse (`mousepick_ms`) reads the mouse buttons only when it can reuse the pick; the window list is read only when the system stats are asked for, not once a second; DucielReplay's live world tracking (`replay_live`) no longer allocates for each party, aura duration and raid target message.

### Fixes
- **Replays no longer write into your addons' files** (`replay_sandbox`, on): addons log a replayed fight as if it were played, so every benchmark run appended the fight again to ChronicleCompanion's real raid log of that date (`CustomData\Chronicle_<char>_<zone>_<date>.txt`, past 1 GB of repeated lines), and PerfLog and MessageBox wrote theirs too. While a replay runs, and for the whole of a benchmark game, everything written into `CustomData\` (nampower's `WriteCustomFile`), `Imports\` (`ExportFile`) and the combat and chat logs now goes to `Replays\Sandbox\` with the same names; appends start a new file there, nothing is copied. Addons still read their own real files (config, journals) when the sandbox has none. The sandbox is emptied when the next replay or benchmark game starts. Each file redirected is named once in `ducielperf.log`. Already-damaged logs are not repaired. [docs/netreplay.md](docs/netreplay.md)
- Opening the DucielReplay window froze the game for up to 0.6 s once per game: the list read every recording in full (636 MB for 10 recordings). The recordings are now read by a background thread, only new or changed ones, and what is known is kept in `Replays\list.cache` for the next game; a recording being read shows "reading..." until then. The list takes under 1 ms (6 ms the first time in a game).
- Crash (ERROR #132, writing 0x3F800024) 5 seconds after leaving a replay of a fight: `gcdefer` kept a pointer to the Lua state that the logout had freed. A `/reload` in combat wrote into freed memory the same way when the fight ended.
- Trades in a replay showed an empty window on your side (items, money, "accepted"): the game never receives that side from the server, it only sends it. It is now recorded with each change, so **only new recordings** have it; the other player's side and the end of the trade replay from older ones too.

## 0.9.68 (2026-11-30)

### World replays (new in 0.9.68)
- **Leave a replay without closing the game**: *Leave* on the replay bar stops the replay and logs out to the character screen; enter the world again to play, record or watch in the same game. The logout writes no SavedVariables (the addons hold the replayed world), so what addons changed earlier in that game is not saved, as with *Close game*. The server decides the logout as usual: at once in a city or an inn, else after 20 seconds, refused while your real character is in combat.
- ***Benchmark* starts at once**: the first (warm-up) run starts in the game you are in. **Escape** stops a benchmark: it turns it off and closes the game (the cursor is held on the game window during a run, so the buttons cannot be reached).
- **All benchmark runs in one game** (`netplay_session=1`, `tools\bench-loop.ps1 -OneSession`): the world is rebuilt from the same save state between runs. With a `key=a,b` line in `Replays\bench.txt` (`bench-loop.ps1 -AB uimerge=0,1`), a setting that applies at once alternates between runs, in a new `variant` column of `bench_runs.csv`. Runs in one game are warm and drift from run to run: compare the variants of one session with each other, not with per-login results.
- **Loot windows** open in a replay.
- **Units you control** (mind control, Razorgore's orb, possessed units) are recorded every frame and moved in the replay. Only recordings made with 0.9.68 have them; not yet checked in game.

Wiki: [World replays](https://git.duciel.dev/duciel/DucielPerf/wiki/World-replays), [What's new](https://git.duciel.dev/duciel/DucielPerf/wiki/Whats-new).

## 0.9.67 (2026-11-30)

### Fixes (new in 0.9.67)
- **Large texture crash fix** (`texguard`, on): the game decodes every texture into one shared buffer sized for 512x512. A larger texture was written past its end, which crashed the game (access violations at 0x4492E5 for TGA and 0x5A87F1 for BLP; three player crash dumps on 29 November, with an older `ClassicAPI.dll`). Such a texture is now decoded in a buffer of its own. When ClassicAPI has already enlarged the shared buffer, the fix does nothing. Textures with a side above 4096 are logged and left to the game. Applies at the next start.

### Gameplay (new in 0.9.67, off by default)
- **Hide Vampirism heals** (`vamp_hide`): the server now sends a heal message for every Vampirism proc ("X's Vampirism heals X for 1"). That is one message per hit per Vampirism item, for every player nearby: hundreds a second in AoE pulls. Each one becomes a combat log line, an event that every combat log addon handles, and a green heal number with SuperWoW, and the game starts to lag. With this setting on, these messages are dropped before the game handles them: no line, no event, no number. Other heals are untouched and your health is not affected, but damage meters that read the combat log no longer count Vampirism healing. Switch it in the settings window (Features) or with `vamp_hide=1` in `ducielperf.cfg`; it takes effect at once. [Settings](https://git.duciel.dev/duciel/DucielPerf/wiki/Settings)

### Diagnostics (0.9.67)
- **DLL hooks and time by module**: `/dperf hooks` lists every patch in the game's code and the DLL it leads to, functions hooked by several DLLs, and redirected tables and imports. `/dperf modsample [s]` samples the main thread about 800 times a second and reports time by DLL and the busiest code. Read-only; the report goes to `Logs\ducielperf_reports.log`. Measured in game: WoW.exe carries 1,091 patches from 6 DLLs, and 18 functions are hooked by 2-3 DLLs, all chaining correctly. [DLL hooks](https://git.duciel.dev/duciel/DucielPerf/wiki/DLL-hooks)

Wiki: [What's new](https://git.duciel.dev/duciel/DucielPerf/wiki/Whats-new), [Settings](https://git.duciel.dev/duciel/DucielPerf/wiki/Settings), [DLL hooks](https://git.duciel.dev/duciel/DucielPerf/wiki/DLL-hooks).

## 0.9.66 (2026-11-27)

### Performance (new in 0.9.66, on by default)
- **Other players' gear changes without your inventory refresh** (`visibleitem_skipui`): when someone in range swapped a gear set or changed a transmog, the game recomputed *your own* inventory state three times per changed slot, and your durability figure, character frame slots and bag addon answered each time: 24 ms of a 34 ms frame for a 6-slot swap in a 40-man raid, while the other player's new look took 0.24 ms. That recompute is now skipped for other players; their models, weapons and textures update as before, and your own gear changes run everything as before. Raid replay: that frame 31.6-36.1 ms -> ~10 ms (no longer among the 12 slowest). Checked in play: others' gear swaps, transmogs, forms and mounts; your own gear, bags, durability, character frame, inspect. [Gear changes](https://git.duciel.dev/duciel/DucielPerf/wiki/Gear-changes)
- **Model bones on more threads** (`m2anim_threads`, 3): the game rebuilds model skeletons on its main thread and one helper thread. The root models are now shared between 3 DucielPerf threads and the main thread, each taken once, running the game's own code with the same rounding (a check mode compared every byte of every model with serial runs: identical). Raid replay: model animation 1.10 -> 0.98 ms per frame, main-thread bones 0.29 -> 0.17 ms. Played in a city and a raid over a long session. Without the key in `ducielperf.cfg` it uses at most one thread per CPU beside the main thread; `m2anim_threads=0` gives the work back to the game's helper. [Model animation LOD](https://git.duciel.dev/duciel/DucielPerf/wiki/Model-animation-LOD)

Both can be switched back in `ducielperf.cfg` (`visibleitem_skipui=0` or `-1`, `m2anim_threads=0`); `visibleitem_skipui` also in the settings window. [Settings](https://git.duciel.dev/duciel/DucielPerf/wiki/Settings)

### Diagnostics (0.9.66)
- **scripttime times scripts without arguments**: the game runs events without arguments (`PARTY_MEMBERS_CHANGED`, the roster and target events...) through a second script runner that scripttime did not see. They now show in `/dperf`, PerfLog and the benchmark reports; earlier reports under-count the Blizzard UI, pfUI and PallyPower in frames with roster or inventory events.
- New frame counters: `wr_m2` (the M2 draw pass split by entry type, particle emitters and D3D calls), `ap*` (work inside server messages: visible item updates, object creates, the group list), `m2Bones` / `m2Skip` / `m2Effects` / `m2JobWait` (model animation on the main thread). `groupdiag` (off): each handler of the group list's `PARTY_MEMBERS_CHANGED` timed by addon.
- **Benchmark loop**: `tools\bench-loop.ps1` restarts the game after each replay benchmark run until a set is done; with `netplay_autologin` the login and character screens are passed while a benchmark is queued. An A/B of any setting is two calls (`-Set key=value`). [World replays](https://git.duciel.dev/duciel/DucielPerf/wiki/World-replays)

Where a 40-man raid frame stands now (replay benchmark, 0.9.66 defaults): 8.35 ms on average (was 12.8 before 0.9.65), frames of 16 ms or more 1.5% (was 18%). The slow frames left are mostly addon Lua inside server message handlers.

Wiki: [What's new](https://git.duciel.dev/duciel/DucielPerf/wiki/Whats-new), [Settings](https://git.duciel.dev/duciel/DucielPerf/wiki/Settings), [Gear changes](https://git.duciel.dev/duciel/DucielPerf/wiki/Gear-changes), [Model animation LOD](https://git.duciel.dev/duciel/DucielPerf/wiki/Model-animation-LOD).

## 0.9.65 (2026-11-27)

Everything since 0.9.62 (0.9.63, 0.9.64 and 0.9.65).

### Performance (new in 0.9.65, on by default)
- **Merged UI draw calls** (`uimerge`): the game draws every textured UI piece with its own draw call, every frame. Pieces that follow each other with the same texture and blend mode are now drawn with one call, same vertices, same order. Stormwind with pfUI (about 1,400 UI pieces): 1,400 -> 160 draw calls per frame, UI drawing 1.4 -> 0.7 ms, +6-15% fps; the picture was identical on the whole check list (alpha, blend modes, text, minimap, model frames, scroll frames...). `/dperf uimerge 0` switches it off live, `uimerge=-1` in `ducielperf.cfg` leaves the game's code alone. [UI draw merge](https://git.duciel.dev/duciel/DucielPerf/wiki/UI-draw-merge)
- **Only the map chunks in view updated** (`chunkcull`): with a long view distance the game updated every map chunk around you each frame (19,321 at far clip 2200), also behind you. Chunks in view now get the full update, the others only their memory timers. Far clip 2200, map update: Stormwind 2.9 -> 0.9-1.7 ms depending on the camera, Elwynn 1.4-2.0 ms, Tanaris 0.7-1.4 ms; far clip 1000: 0.3 ms. A check mode compared it with what the game draws over thousands of frames, looking down and with a level camera: nothing drawn was left out. [Long far clip](https://git.duciel.dev/duciel/DucielPerf/wiki/Long-far-clip)
- **Distant models animated less often** (`m2animlod`): beyond 40 / 80 yards a model's skeleton is rebuilt every 2nd / 4th frame, outside the view every 8th, and moved with the camera in between, so weapons, riders, spell effects and nameplates stay on it. Never your character, mount, target, pet or party. Orgrimmar: model animation 1.19 -> 1.04 ms; a 40-man raid: -4.5% (most players are within 40 yards there). [Model animation LOD](https://git.duciel.dev/duciel/DucielPerf/wiki/Model-animation-LOD)
- **Mouse pick reused** (`mousepick_ms`, 50): while the cursor is over the world the game cast a ray through the world every frame to find what is under it. While the cursor has not moved and no mouse button is down, the last answer is reused for up to 50 ms (a unit walking under a still cursor is seen at most 50 ms later). 40-man raid replay: 0.78 -> 0.19 ms per frame, the frame 2.9% shorter. `mousepick_ms=0` in `ducielperf.cfg` for the game's way. [Mouse pick](https://git.duciel.dev/duciel/DucielPerf/wiki/Mouse-pick)
- **Garbage collection in group fights** (`gcdefer_group`): the fight lasts while any party or raid member near you is in combat, not only you, so a 65-71 ms collection no longer lands mid-fight when you drop combat for a moment. Raid replay: worst frame 72-84 -> 45-48 ms.

All of them can be switched back in the settings window or `ducielperf.cfg`: [Settings](https://git.duciel.dev/duciel/DucielPerf/wiki/Settings).

### Performance (0.9.64)
- **OS scheduling**, applied when the game starts; one setting each, a restart to change, and every decision written to `Logs\ducielperf.log` with the CPU found:
  - `os_pcores` (on): on hybrid CPUs (Intel 12th gen and later) the main thread is kept on the performance cores, so Windows never moves it to an efficiency core. Nothing changes on other CPUs, or when another tool already chose the cores.
  - `os_nothrottle` (on): Windows never slows the game as a background or battery-saving app (EcoQoS), for the process and the main thread. VanillaFixes means to do the process part but its second call undoes its first: its 0.5 ms timer could be ignored while the game is minimized. The setting restores it at the first frame (log: `control 1 -> control 5`).
  - `os_timer` (1): `timeBeginPeriod(1)`, only without VanillaFixes (it already asks for 0.5 ms); 2 = always.
  - `os_mmcss` (off): the main thread registered with the Windows multimedia scheduler as a game.
  - `os_wsmin_mb` (0 = off): keep at least this much of the game's memory in RAM while it is in the background.

  Run in game (Ryzen 5 3600XT, 32 GB, VanillaFixes, 60 fps cap): no difference beyond noise there, as expected for a desktop with free cores and RAM. The gains are for hybrid CPUs and laptops; the P-core part has not been run on a hybrid CPU yet.
- **Less internal work**: hooks are switched by walking only the game's own threads (about 22 ms less per batch of hooks), `ducielperf.cfg` is read once at start instead of once per setting, the world model update stops at the last model in use instead of scanning all 512 slots, and `string.find` / `string.gsub` read their arguments without extra Lua API calls.

### World replays (new in 0.9.65)
- The **DucielReplay** addon (minimap button, `/replay`) records what the server sends while you play (plus your position, movement keys and actions, never chat) and replays it later in your own game. **Nothing recorded is ever sent back to the server**: during a replay live messages are dropped and everything the game would send is blocked except its keep-alive ping; close the game to go back to live play.
- **Watch** a fight again: pause (the game's clock stops: cooldowns, auras, animations), speed, seek both ways, first-person freecam. Raid frames show names, your recorded target is set, and the game clock and Lua `date()` / `time()` give the recording's time.
- **Record** starts at once, anywhere (or at every login, `netrec`); boss fights are marked by themselves, by hand, or by a boss mod (`/replay mark start <name>`). About 1.6 MB for 2 minutes in a city.
- **Benchmark** the marked fight once per login: the cursor is held still and the report gives the frame times, the slowest frames and what ran in them; run-to-run spread 0.3-0.4% on a 40-man raid recording.
- [World replays](https://git.duciel.dev/duciel/DucielPerf/wiki/World-replays)

### For boss mods
- **Patterns in area drawings** (0.9.63): shape specs take `stripes` (yards wide), `stripeGap`, `stripeAngle` (0 across the facing, 45 diagonal: the default) and `stripeFill` for warning stripes across the fill, cut exactly at the shape's sides; `dash` and `dashGap` for a dashed edge; `fillEnd` for a fill that fades from the point (or the centre) to the far end. One model each, flat (`DP_ShapeModelPath`) or laid over the ground. For Onyxia's Deep Breath, whose faint band was hard to see on the lair floor. A spec without these fields gives the same file as before. A pattern too big for one mesh (65,535 vertices) is drawn as a plain fill instead.
- **Ground shapes that follow a unit** (0.9.63): `DP_AttachGroundShape(spec, unit [, turn [, interval [, move]]])`, for fights on uneven ground where a flat shape floats or sinks. The shape is fitted to the ground again when the unit has moved a yard (or turned 8 degrees, with `turn`), at most every 100 ms by default; in between, the last fit follows the unit. Ground rays are remembered for 15 s on a grid aligned to the world, so a fit a yard further casts about 5% of them.
- **Ground shapes fitted in the world update** (0.9.65): spawning one returns at once; the shape shows flat until it is fitted, with a ray budget per frame. `DP_UpdateGroundShape(id, spec)` gives a shape a new spec (colour, size) without removing it; `DP_ScanCreatures(out [, range [, names]])` lists the creatures near you.

Area drawing patterns, attached ground shapes and the world-update fitting: not yet run in game with a boss mod.

### Setup warnings (0.9.65)
- At login, a warning when `ClassicAPI.dll` is not loaded (the game then can't load the textures DucielPerf generates: ground drawings show solid green, and some game textures can crash it) or when `weirdperformance.dll` is (its Lua garbage collector never frees what DucielPerf postpones; `gcdefer` / `gcload` stay off with it).

### Diagnostics (0.9.65)
- `/dperf ui [s] ab`: the UI counters with `uimerge` off then on. `/dperf wr` splits model animation (bones, effects, lighting...), shows the map chunk cull, and has new counters for world models and ground fitting.
- Shadow calls: a check mode for client functions replaced by DucielPerf (`shadow_<name>`, results in `Logs\ducielperf_diff.log`).

Wiki: [What's new](https://git.duciel.dev/duciel/DucielPerf/wiki/Whats-new), [Settings](https://git.duciel.dev/duciel/DucielPerf/wiki/Settings), [World replays](https://git.duciel.dev/duciel/DucielPerf/wiki/World-replays), [Area drawings](https://git.duciel.dev/duciel/DucielPerf/wiki/Area-drawings), [World models](https://git.duciel.dev/duciel/DucielPerf/wiki/World-models).

## 0.9.62 (2026-11-23)

Everything since 0.9.53.

### For boss mods
- **Game objects**: `DP_GetGameObjects([range [, filter]])` and `DP_ScanGameObjects(out [, range [, filter]])` (no garbage) list the doors, traps and devices near you (Blackwing Lair's Suppression Devices, for example) with their entry, name, position, facing, state, flags and the other fields the server sends. The filter is an entry, a name or a table of them. `/dperf go [name]` lists them in the chat and `/dperf go watch [name]` prints every change, to see what disarming a trap changes.
- **World markers through walls**: `SetWorldMarkersOnTop(true)` draws the world markers (ground circle and icon) through walls, terrain and the boss, for fights like Firemaw; `SetWorldMarkersOnTop(false)` draws them normally again. A login or `/reload` turns it off.
- **Raid target icons no longer through walls** (`raid_icons_walls`, off): the skull, cross... over a marked unit are hidden while it is out of sight (behind a wall, a building, a hill) and come back when you see it. `/dperf raidicons` switches back to the game's way (always shown).
- **Markers when not in a group** (`solo_markers`, on): outside a group you can place world markers, and raid target icons (skull, cross...) are set for you alone (the server only shares them in a group; joining one replaces them with the group's).
- **Shapes through walls**: area drawing specs take `onTop = true` for the same. Checked in game.
- **Ground shapes without curtains**: where a shape met a wall top, a crate or a drop (a canal under the street), one ground sample could pull its edge yards up or down into a thin curtain, visible through walls. A sample may now differ from its neighbour by about 45 degrees plus a yard; beyond that the shape goes on flat over the edge.

World markers on top and game objects: not yet run in game.

### World models (area drawings, aggro rings)
- **A bigger model pool**: 128 -> 512 models shared by every addon (BigWigs area drawings, DucielAggro rings, world markers...). In raids some area drawings were missing; when the pool was full, spawns failed and nothing said so. A free slot costs nothing per frame; the per-frame work grows only with the models alive, and at most 4 are still created per frame.
- **Per-addon cap** (`models_addon_cap`, 50%, live): no single addon may hold more than this share of the pool, so one addon drawing rings on every mob of a big pack can't stop the boss drawings. It is a safety net, not a split: below the cap any addon takes any free slot. A model belongs to the addon whose folder holds the Lua code that spawned it; code outside an addon folder only meets the pool limit. 0 = no cap.
- **Why a spawn failed**: `DP_SpawnModel` and `DP_SpawnGroundShape` return `nil` plus a reason: `"pool full"`, `"addon cap"`, `"not in game"`, `"ground shapes full"`, `"bad spec"` (unknown shape name: no longer a Lua error), `"bad path"`. `DP_AttachModel` returns `1`, or `nil, "no model"` / `nil, "no unit"`. Addons that only check `if id` keep working. Refusals are written to `Logs\ducielperf.log` (at most every 10 s per reason) with the addons holding the pool, and each `/reload` or login logs the peak and the refusals so far.
- **Drawn or waiting**: `DP_ModelExists(id)` also returns whether the model is drawn now, the seconds before a culled model is made again (the game culls far models; they come back at once, then after 1, 2, 4, 8, 16 s if it keeps happening) and how many times it was culled.
- `DP_GetModelStats()` adds `capacity`, `addonCap`, `peak`, `refusals[reason]` and `byAddon[name] = { models, drawn, refused, spawned }`.

Not yet run in game.

### Diagnostics
- **Script handler time in play** (`scripttime`, off by default, live). Every frame script (OnEvent, OnUpdate, OnShow...) is timed by the DLL and charged to its function (`file:line`) and addon: exclusive time, runs, slowest run. PerfLog 1.16 reads it (`DucielPerf_GetScriptStats`, `DucielPerf_GetScriptOwners`, `DucielPerf_GetScriptWorst`) instead of wrapping every handler in Lua, which cost about 0.25 s per `/reload` and a little on every handler call. The session's 15 slowest functions go to `Logs\ducielperf.log` at the next `/reload` or login. A function belongs to the addon whose folder its file is in.
- **UI load time**: the report after each login or `/reload` now splits the load into phases (Blizzard UI, addons, after the addons), credits scripts to the addon whose code they are, and lists the slowest script handlers by `file:line`.

Wiki: [What's new](https://git.duciel.dev/duciel/DucielPerf/wiki/Whats-new), [Settings](https://git.duciel.dev/duciel/DucielPerf/wiki/Settings), [World models](https://git.duciel.dev/duciel/DucielPerf/wiki/World-models), [Area drawings](https://git.duciel.dev/duciel/DucielPerf/wiki/Area-drawings).

## 0.9.53 (2026-11-23)

Everything since 0.9.39.

### Faster logins and /reload
- **Fewer loading screen redraws** (`loadbar`, on). While the UI loads, the game redrew the whole loading screen after every addon file and waited for the next screen refresh each time (13-19 ms per file with vsync): one addon with 177 files lost 3.3 s that way. The loading screen is now redrawn at most every 50 ms; the bar still moves. Measured with 38 addons loaded: **UI load 15.5 s -> 7.1 s**.
- **Compiled Lua cache** (`luacache`, on). Every login and `/reload` compiled every addon file again: 1.8 s per load here, 1.1 s of it pfQuest's databases. Big addon files (32 KB or more; not SavedVariables) are now compiled once and kept compiled in `_ducielperf_cache\lua\`; later loads read them about 30 times faster. A file is kept only after loading it back gave exactly the same code, a changed file is compiled again, and files unused for 30 days are deleted. Addons still cannot load precompiled code themselves. Measured: compiling 1.8 -> 0.7 s, **UI load 7.0 -> 6.0 s at login, 4.9 s at `/reload`** (the first load after installing fills the cache, about 55 MB here).
- **Shorter start-up file walk** (`walkskip`, on). At the login screen and at every UI load the game checks every file in its folder. Folders it never reads are now left out: any folder starting with `.` (`.git` inside addons...) and, in the game folder, folders starting with `_` and `Screenshots`, `Logs`, `Errors`, `Documentation`. Measured: 22,350 -> 10,795 files, 427 -> 215 ms per walk (twice per login).
- **No freeze when the frame counters start** (with `framestats=1`). Their hooks were switched on one by one on the login screen, each one pausing all the game's threads: a 150-350 ms freeze per game start. They are now switched on together: 10 hooks in 23-35 ms.

### Performance
- **Faster Lua memory frees** (`allocidx`, on). Lua's allocator found the block owner by checking every memory chunk in turn (1,000-2,500 chunks with a large UI); it now uses an index. Measured: the collection after login 272-284 ms -> 130 ms; 3.2 million frees checked against the game's own search, 0 differences.
- **Lua weak-table leak fix** (`weakfix`, on). The game's Lua 5.0.2 never freed a table that had once been weak, nor anything only it referenced; the Lua 5.0.3 fix is applied. This UI leaves none behind; it protects against addons that do.

### Fixed
- **Two text freezes** (`hangfix`, on, next start): `SetText` on a text containing `|01` or `|02`, and an edit box cursor reaching the end of the text inside a colour code or link, froze the game for good. Checked in game: no freeze.
- **Default UI fixes** (`uifixes`, on): a chat frame stayed faded after leaving and re-entering it quickly, and unbinding the key of a stance or self-buff button left its old key label. Not yet checked in game.

### Diagnostics
- **UI load time by addon**: after each login or `/reload`, `Logs\ducielperf.log` lists the addons that took the most load time (their `.lua` files and compiling, SavedVariables, scripts run while loading, the rest) and the 12 slowest files. Config key `loadtime` (on).
- **Server messages by opcode** (with `framestats=1`): freeze reports name the server messages handled in a slow frame and the time each took, and `Logs\ducielperf.log` lists the slowest message types at each login screen, UI load and every 15 minutes.
- **Disk check counter** `diskCheck` (with `framestats=1`), and the folders the start-up file walk checks most, in `Logs\ducielperf.log`.
- **Session info log**: its login screen block (DLL list, PC details) is written from a background thread.

Wiki: [What's new](https://git.duciel.dev/duciel/DucielPerf/wiki/Whats-new), [Settings](https://git.duciel.dev/duciel/DucielPerf/wiki/Settings), [Frame counters and watchdog](https://git.duciel.dev/duciel/DucielPerf/wiki/Frame-counters-and-watchdog).

## 0.9.39 (2026-11-22)

Everything since 0.9.30.

### Performance
- **Frame method lookup cache** (`methodcache`, on). Every `frame:Method()` call in every addon made the game search the frame's class method tables again. The answer is now kept after the first search, and only when it came from the game's own tables. Measured in Stormwind: 99.7% of lookups served from the cache, 1.5 million checked against the game's search with 0 differences, 99 ns per call instead of 127.
- **Plain-text `string.gsub` / `string.gfind`** (`strlit`, on). A pattern with no special character (`gsub(s, ",", "")`) is searched directly instead of running Lua's pattern matcher at every position; anything else runs the game's code. 137,000 cases tested against real Lua 5.0 with identical results.
- **Larger text cache** (`glyphcache`, on, next start). Each font's letter textures are 4 times larger, so in crowds names no longer jitter sideways or lose letters.

### Boss mods and area drawings
- **Ground shapes are freed when unused.** A shape's memory is released 10 s after its last model is removed, and the 1024 limit counts only shapes kept, not every shape drawn in the session. In game: 3000 shapes drawn and removed, 0 failures, memory flat. Boss mods no longer need a per-raid budget.
- **`DP_ScanAreaEffects(out [, range [, filter]]) -> n`**: `DP_GetAreaEffects` into the addon's own table, with an optional spell id filter, for addons that poll. No Lua garbage once the table is filled.

### Fixed
- **A crash when closing the game** ("ERROR #132 ACCESS_VIOLATION at 0x76710E"): the game's exit cleanup of the UI layout queue could read an already freed frame. The "Exit error fix" setting (on) now skips that cleanup too.

### Diagnostics
- **GPU time per frame**: new frame counter `gpuFrame` (with `framestats=1`), from D3D9 timestamp queries that are never waited for. If the driver doesn't support them, the session info log says so once. With `present`, it tells whether a slowdown comes from this client's scene or from something else using the GPU.
- **`DucielPerf_GetSystemStats([t])`**, sampled once a second: `wowClients` (game clients running), `foreground`, `minimized`, and the GPU timer state.
- **Slow periods** in the session info log now give the GPU time per frame and the number of game clients running.
- **Freeze reports** (`Logs\ducielperf_freezes.log`) give the process id and, with `info_names` on, the character on each header line, so reports from several clients sharing the file can be told apart.
- **`/dperf lua [seconds]`**: times every C function the Lua VM calls (game API, frame methods, DLL functions) and shows which addons call the slowest ones.
- **`/dperf guid [seconds]`**: measures the game's object lookups by GUID.

Wiki: [What's new](https://git.duciel.dev/duciel/DucielPerf/wiki/Whats-new), [Area drawings](https://git.duciel.dev/duciel/DucielPerf/wiki/Area-drawings), [Frame counters and watchdog](https://git.duciel.dev/duciel/DucielPerf/wiki/Frame-counters-and-watchdog).

## 0.9.38 (2026-11-22)

### New (diagnostics, to tell GPU-bound slowdowns apart)
- GPU time per frame: new frame counter `gpuFrame` (appended after `rosterCoalesced`): time = GPU ms of a frame, calls = frames measured, from D3D9 timestamp queries around the frame's commands. Results are read a few frames later and never waited for. Active with the frame counters on (`framestats=1`). If the timestamp queries are not supported, the session info log says so once ("GPU timer: not available").
- `DucielPerf_GetSystemStats([t])`, sampled once a second: `wowClients` (processes with a WoW game window, this one included), `foreground`, `minimized`, `gpuTimer` (1 working, 0 not available, -1 not tried), `gpuLastMs`, `gpuMeasured`, `gpuDisjoint`, `gpuSkipped`. GPU load and clocks are not read (they need a vendor SDK).
- Slow-period lines in the info log also give the GPU time per frame and how many WoW clients were running.
- `Logs\ducielperf_freezes.log`: each report's header line ends with the process id and, once in the world with `info_names` on, the character ("pid 13608  Hapoto of N'Zoth"), so reports from several clients sharing the file can be told apart.

Not yet tested in game.

## 0.9.31 (2026-11-22)

### Changed
- Ground shapes (`DP_SpawnGroundShape`) are freed when unused: each file is kept while a model uses it and freed 10 s after the last one is removed. The 1024 limit now counts the shapes kept, not every shape drawn in the session, so a boss mod can draw and remove shapes through a whole raid. New files always get a new name. `DP_GetModelStats` reports shapes in use, waiting, made and freed, the memory held and the game's address space; `/dperf shapetest [n]` draws and removes n shapes (default 3000) to check it.

### Fixed
- A crash when closing the game: "ERROR #132 ACCESS_VIOLATION at 0x76710E". At exit the client walks the UI's layout queue (frames waiting for a layout pass) to unlink them, and could read a frame that was already freed. The "Exit error fix" setting (`exitfix`, on by default) now skips that walk, as it already skips the SGroupPtr free; both only tidy up memory in a process that is ending.

Tested in game: `/dperf shapetest` drew and removed 3000 ground shapes with 0 failures, 20 in use, about 200 waiting, memory held under 10 MB and the game's address space unchanged. The exit fix is not tested yet (the crash was seen once).

## 0.9.30 (2026-11-22)

Includes 0.9.29.

### Fixed: boss mod drawings
- **Cones turn with the boss.** A cone attached to a boss with `followFacing` (Onyxia's Tail Sweep, breath cones) kept the direction of the boss's last movement. A mob that turns in place to face its target is turned only on screen by the game, so the DLL now uses the direction toward its target for a still NPC. `DP_UnitWorldPosition` returns the same facing.
- **Areas are drawn exactly where they belong.** Ground shapes and models placed at a spot (Acid Bomb pools, Flamestrike) could be drawn up to a few yards away: the game snaps a new model to its terrain grid, and only models attached to a unit were moved back. The exact position is now applied right after creation.

### New: slow periods in the session info log
- When FPS stays under 20 for 10 seconds, `Logs\ducielperf_info.log` gets a line with:
  - where the frame time went (with `framestats=1`);
  - the game's graphics card memory against its budget;
  - free RAM and the game's 4 GB address space;
  - the window state (full screen, maximized).
- One more line every minute while it lasts, and one when FPS is back above 30. Loading screens and the game in the background are left out.
- The freeze watchdog only reports single long frames; this catches long stretches of low FPS.

### Changed: world models
- At most 4 models are created per frame; the others wait for the next frames.
- A model the game keeps hiding (out of range) is recreated later and later instead of every second.
- A slow model update is logged. `/dperf status` has a "World models" line, and addons get `DP_GetModelStats()`.

### New commands
- `/dperf facing`: once a second, your target's facing and the direction toward its own target.
- `/dperf ground`: your height and your target's against the ground under you, and the nearest spell area's.

Wiki: [Area drawings](https://git.duciel.dev/duciel/DucielPerf/wiki/Area-drawings), [World models](https://git.duciel.dev/duciel/DucielPerf/wiki/World-models), [Session info log](https://git.duciel.dev/duciel/DucielPerf/wiki/Session-info-log).

## 0.9.29 (2026-11-21)

### New
- Slow periods in the session info log (`Logs\ducielperf_info.log`, also `Logs\ducielperf.log`): when FPS stays under 20 for 10 s, a line with where the frame time went (with `framestats=1`), the game's graphics card memory against its budget and how much spilled into system memory, free RAM, the game's 32-bit address space and the window state. A line every minute while it lasts, and one when FPS is back to 30. Loading screens and the game in the background are left out. The freeze watchdog only sees single long frames.
- World models (rings and shapes for addons): at most 4 models are created per frame (the others wait for the next frames), and a model the game keeps culling is respawned after 1, 2, 4, 8 then 16 s instead of every second. A model update of 20 ms or more is logged. `DP_GetModelStats()` and a "World models" line in `/dperf status`.

### Fixed
- Models attached with `followFacing` (boss cones) did not turn when a mob turned in place to face its target: the client turns it only on screen and its movement facing stays where it last moved. A still NPC with a target now faces it, for `followFacing` and for the facing of `DP_UnitWorldPosition`. `/dperf facing` prints the facing and the direction toward the target's target.
- The info log showed `nestedaddons=0 (saved 1, restart needed)` while the option was on.

Not yet tested in game.

## 0.9.28 (2026-11-21)

### New: nested addon folders (BigWigs raid modules without links)
- Load-on-demand packs kept inside their parent addon's folder, like the BigWigs raid modules (`BigWigs\Raids\MC\BigWigs_MC.toc`), are listed and loaded like normal addons. The folder links made by `link-lod-addons.bat` are no longer needed.
- A pack is a file `<Addon>_<Name>.toc` one or two folders inside a top-level addon.
- Packs show in the AddOns list and work with `LoadAddOn`, `GetAddOnInfo`, `GetAddOnMetadata` and `ADDON_LOADED`. Their on/off state and SavedVariables are kept, the same as with the links.
- A real top-level folder of the same name (an existing link or a copy) wins, so nothing is loaded twice. Existing links can stay; remove them whenever you like.
- Setting `nestedaddons` ("Nested addon folders", Features tab): **on by default**. It applies at the next login. `/dperf status` shows how many packs were added.
- Wiki: [Nested addons](https://git.duciel.dev/duciel/DucielPerf/wiki/Nested-addons).

### New for addon authors: `DP_UnitTarget(unit)`
- The GUID of any known unit's current target, from what the server sends with the unit. It's read-only and needs no one to target that unit.
- For boss mods: where a caster's spell will land, even when nobody targets the caster (Blackwing Technician bombs, Death Talon Hatcher Flamestrike).
- Takes a GUID (`"0x..."`) or a unit token. Returns a `"0x..."` GUID, or nil.
- Wiki: [World models](https://git.duciel.dev/duciel/DucielPerf/wiki/World-models), [Area drawings](https://git.duciel.dev/duciel/DucielPerf/wiki/Area-drawings).

## 0.9.27 (2026-11-21)

### New: area drawings for boss mods
For addon authors; the DLL draws nothing on its own.
- `DP_SpawnGroundShape(spec, x, y [, z [, facing]])`: a filled circle, donut, cone or rectangle laid over the ground and buildings at a spot. It follows slopes, stairs and floors, and skips ceilings and upper floors.
- `DP_ShapeModelPath(spec)`: the same shapes flat, for `DP_SpawnModel` / `DP_AttachModel` (a zone that follows a player or turns with a boss).
- `DP_GetAreaEffects([range])`: the spell areas the client knows (Rain of Fire, Blizzard, fire patches...), with spell id, caster, position and the server's radius.
- `DP_GroundHeight(x, y [, z])`.
- Spec fields: `shape`; sizes `radius`, `inner`, `angle`, `length`, `back`, `width`; colour `r, g, b`; `fill` and `edge` opacity; `rotation` in degrees relative to the facing (a cone behind a boss is `rotation = 180`).
- Existing rings are unchanged.
- Wiki: [Area drawings](https://git.duciel.dev/duciel/DucielPerf/wiki/Area-drawings).

### New: session info log and `/dperf report`
- The DLL writes `Logs\ducielperf_info.log`. To report a problem, a player sends their Logs folder and nothing else needs to be asked.
- It records the ducielperf and game settings, the DLLs loaded with their versions, PC details, the character and every addon with its version, and loading screen times, freezes and setting changes.
- `/dperf report` lists the files to send.
- Privacy settings (Diagnostics tab, on by default, live): `infolog`, `info_names` (character name and realm), `info_pc` (PC details). The account name is never written, nor any path outside the WoW folder.

### New: heal numbers merge like damage numbers
- With "Merge damage numbers above" (`ft_merge`) on, SuperWoW's heal numbers landing within 0.1 s become one number with the total and the hit count, e.g. "312 (24 hits)".
- Covers vampirism heals, direct heals and HoT ticks. Crits merge separately.
- New setting `ft_mergeheals` ("Merge heal numbers too", Features tab, on by default, live).

### New: long view distance (far clip 2200)
Both off by default, live.
- `wmosort` ("Sort city buildings once per frame"): each building is placed in the depth lists once per frame instead of once per map chunk (58,703 placements a frame in the Stormwind Trade District).
- `chunkthrottle` ("Update far map chunks less often"): map chunks outside the camera's view box are updated one frame out of four, with their timers kept right.
- `DucielPerf_GetMapChunkStats([t])` and `/dperf status` show what they save.

### Changed
- "Faster loading screens" and "Faster loading-screen wait" are now one setting, "Faster loading screens" (`loadsleep`, on by default). The old `loadwait` key is no longer read.
- Settings window: wider, with two columns on tabs that have many settings.
- The documentation moved to the [wiki](https://git.duciel.dev/duciel/DucielPerf/wiki).

## 0.9.26 (2026-11-21)

### New
- Session info log: the DLL writes `Logs\ducielperf_info.log`, so a player can report a problem by sending their Logs folder and nothing else needs to be asked. One block per game start: ducielperf settings; the game (WoW.exe, Config.wtf settings); the DLLs loaded in the game with their versions; PC details (Windows, CPU, RAM, graphics card, screen); then on entering the world the client build, the character (race, class, level, zone, group) and every addon with its version and state; while playing, loading screen times, freezes and setting changes.
- `/dperf report` lists the files to send.
- Privacy: "Session info log" (`infolog`), "Info log: character name and realm" (`info_names`) and "Info log: PC details" (`info_pc`), Diagnostics tab, all on by default and live. The account name is never written, nor any path outside the WoW folder.
- Documentation moved to the wiki; the README is a short overview with links.

Also in this version (not yet tested in game): one "Faster loading screens" option (0.9.25), merged heal numbers and the two-column settings window (0.9.24), the long far clip settings (0.9.23).

Not yet tested in game.

## 0.9.25 (2026-11-21)

### Changed
- "Faster loading screens" and "Faster loading-screen wait" are now one setting, "Faster loading screens" (`loadsleep`, Performance tab, default on, live). It removes both 1 ms pauses from loading screens: the file loader's pause after every file, and the loading screen's pause between its "is loading done?" checks. The old `loadwait` key in ducielperf.cfg is no longer read.

Also in this version (from 0.9.23 and 0.9.24, not yet tested in game): merged heal numbers (`ft_mergeheals`), the two-column settings window, and the long far clip settings (`wmosort`, `chunkthrottle`).

Not yet tested in game.

## 0.9.24 (2026-11-21)

### New
- Heal numbers merge like damage numbers. SuperWoW shows heals as green numbers; with "Merge damage numbers above" (`ft_merge`) on, heals landing within 0.1 s now become one number with the total and the hit count, e.g. "312 (24 hits)", instead of a stack of small numbers. This covers the server's new vampirism heals ("X's Vampirism heals X for 2"), direct heals and HoT ticks; they cannot be told apart, so they merge into one total. Crits merge separately. New setting `ft_mergeheals` ("Merge heal numbers too", Features tab, default on, live).
- Settings window: wider, and a tab with more settings than fit shows them in two columns (the Performance tab had started to overflow). The "restart needed" / "next start" tag now follows each setting's label.

Also in this version (from 0.9.23, not yet tested in game): `wmosort` and `chunkthrottle`, for players with a long far clip. See docs/far-clip.md.

Not yet tested in game.

## 0.9.23 (2026-11-21)

New, for players who keep a long view distance (far clip 2200)
- New setting `wmosort` ("Sort city buildings once per frame", Performance tab, default off, live). Each frame the game puts every building (WMO) into its depth slot once for every map chunk that references it: 58,703 times a frame in the Stormwind Trade District at far clip 2200. Now each building's last placement is replayed once, which leaves exactly the same depth lists.
- New setting `chunkthrottle` ("Update far map chunks less often", default off, live). Map chunks outside the camera's view box (about half of the 19,321 chunks the game updates every frame at far clip 2200) are updated one frame out of four instead of every frame, with the time of those four frames so their timers age the same. Chunks near the view are updated every frame as before.
- `DucielPerf_GetMapChunkStats([t])` and two lines in `/dperf status` show what they save.
- Why and how: docs/far-clip.md, with the test steps.

Not yet tested in game.

## 0.9.22 (2026-11-20)

### New
- New setting `rostercoalesce` ("Merge repeated group updates", Performance tab, default off, live). In a multibox big pull the server sent ~80 group updates in one frame: 9480 `PARTY_MEMBERS_CHANGED` and 9164 `RAID_ROSTER_UPDATE` dispatches, 479 ms of Lua in a 601 ms frame. With the setting on, `PARTY_MEMBERS_CHANGED`, `RAID_ROSTER_UPDATE`, `PARTY_LEADER_CHANGED` and `PARTY_LOOT_METHOD_CHANGED` reach addons the first time they fire in a frame (as before) and once more at the end of that frame if they fired again, so every addon still sees the final group. These events have no arguments. No other event is touched.
- New frame counter `rosterCoalesced` (calls = repeats dropped, bytes = end-of-frame dispatches, time = their Lua), `DucielPerf_GetRosterCoalesceStats([t])` and a "Group updates merged" line in `/dperf status`.
- `hiddenunitevents`: the hidden quest log no longer gets `PARTY_MEMBERS_CHANGED` (1.6 ms a call in that frame, with the log closed). It refreshes itself when opened.
- Why and how: docs/roster-coalesce.md. Test steps are at its end.

Also in this version (from 0.9.21): object pointers above 2 GB and `DP_UnitLevel`.

Tested in game (2026-11-20): party (invite, kick, leave, promote, loot method), raid (convert, move, kick, offline) and the quest log counts behave normally with the setting on; three multibox big pulls showed no slowdown (worst frame 18-21 ms at the kill). The roster storm itself did not happen again in these pulls, so its fix is not yet measured in game.

## 0.9.21 (2026-11-20)

### New
- Fix (core, every module): object pointers above 2 GB were treated as invalid. WoW.exe is large-address-aware, and once a client has used enough memory the game places objects above 0x7F000000. `getObjectByGUID` then returned 0 for the player and for mobs, so `DP_GetNearbyCreatures` came back empty and `DP_UnitWorldPosition` gave nothing (with two clients next to the same mob, one drew the aggro ring and the other did not). The valid range now goes up to 0xFFFE0000.
- New Lua function `DP_UnitLevel(unit or "0x..." GUID)`: the level the server sent (UNIT_FIELD_LEVEL). The client's `UnitLevel` returns -1 (`??`) for units 10+ levels above you. DucielAggro uses it for skull mobs' real aggro radius and falls back to your level + 10 without it.
- Details: docs/aggro-rings-handoff.md ("0.9.21: pointers above 2 GB and DP_UnitLevel").

Also in this version (from 0.9.20): `/dperf wr` / `/dperf ft` reports go to `Logs\ducielperf_reports.log` with one summary line in the chat (`chat` or `report_chat 1` for the old output), the `wmTailParticles` / `wrDoodadShadow` counters, the `wr_deep` per-chunk counters, and `wr_counters` from the cfg applied at startup. See ducielperf-0.9.20-notes.md.

Tested in game: the 0.9.20 build installed on 2026-11-20 at 11:02 was built from this source with both fixes (it still reported itself as 0.9.20); this release only changes the version string.

## 0.9.20 (2026-11-20)

### New
- `/dperf wr` and `/dperf ft` write their full report to `Logs\ducielperf_reports.log` (appended and written to disk at once, one block per run). Each block starts with a header line: date and time, command, duration, character, zone / subzone, position, fps. The chat gets one summary line. Add `chat` (`/dperf wr 5 chat`) or set `report_chat` to 1 to get the old chat output. At 5 MB the file is renamed to `ducielperf_reports.old.log`. If the file cannot be written, the report is printed in the chat.
- `/dperf wr` prints the far clip and the map chunk rectangle around the camera.
- Measuring only, behind `wr_counters`: `wmTailParticles` (the particle field part of `wmTail`) and `wrDoodadShadow` (the shadow setup of flagged WMO doodads, inside `wrDoodadsWmo`). Behind the new `wr_deep` setting (default off; its timing adds its own cost while on): `wmChunks` (per map chunk update; calls = chunks per frame), `wmChunkSort`, `wmChunkWmo` and `wmChunkLiquid`, all inside `wmPass3`.
- Fix: `wr_counters` from ducielperf.cfg is now applied at startup (before, it only took effect when changed in game).
- Why: docs/world-render-analysis.md ("0.9.19 in game: wmPass3, wmTail and the WMO doodads").

Not yet tested in game.

## 0.9.19 (2026-11-20)

New (measuring only, behind `wr_counters` with the frame counters on)
- `wuMap` broken down (nested inside it): `wmCamera`, `wmLight`, `wmUpdate` (the map update) and inside it `wmAreas` (ADT / chunk streaming, with `wmAreaWait` = synchronous area loads and `wmChunkCreate`), `wmWmoGroups` (which WMO / group the camera is in, with `wmWmoLoad`), `wmPass1`..`wmPass4`, and `wmTail`.
- `wrDoodadsWmo`: the WMO doodad part of `wrDoodads` (still counted in `wrDoodads` too).
- Doodad counts: `wrDoodads` bytes = terrain doodads walked, `wrDoodadsWmo` bytes = WMO doodads shown, per frame. `/dperf wr` prints "doodads per frame: terrain N, WMO M" and the new lines.
- The site timer has 80 slots (64 before).
- Why: docs/world-render-analysis.md ("0.9.18 in game: wuMap, doodads, and what the models are").

Tested in game (Stormwind): no crash, every new counter shows values (worldRender 9.61 ms/frame, `wuMap` 3.52, `wmPass3` 2.60, `wmTail` 0.72, `wrDoodadsWmo` 1.59; 44 terrain / 156 WMO doodads per frame).

## 0.9.18 (2026-11-20)

### Fixed
- The M2 model count (`wrM2Animate` bytes; "M2 models in scene" and "(N models)" in `/dperf wr`) always read 0 in 0.9.17: it was read after the M2 scene's animate call (0x707680), which empties the list it counts. It is now read when advance time (0x7074B0) returns, while the list is still full. It counts the models queued for this frame.

New (measuring only, behind `wr_counters` with the frame counters on, like the 0.9.17 counters)
- worldUpdate broken down: `wuUnits` (per object pass), `wuCamera`, `wuWorld` (CWorld time update), `wuModelLists` (two client model lists, likely spell visuals / missiles), `wuMap` (map area for the camera), `wuOther` (the rest of worldUpdate).
- More parts of the 3D scene: `wrWorldPrep` (CWorldScene setup: frustum, per-view setup, portals, sorting, vertex buffers), `wrTexWait` (texture waits), `wrM2Lights`, `wrNameplates`, and the weather volume (in `wrWeather`). `chatBubbles` is taken out of `wrOther` too, so `wrOther` is only what is still untimed.
- `/dperf wr` prints the new lines (worldUpdate's parts right after `worldUpdate`, `chatBubbles` with the scene parts).
- The site timer has 64 slots (40 before).
- Map of the new parts, and why a distant-model animation LOD was not built (bones are kept in view space, so skipping a model's animation makes it shake when the camera moves): docs/world-render-analysis.md.

Tested in game (Stormwind central square and a calm outdoor spot, `wr_counters 1`, `/dperf wr`): no crash, the model count works again (Stormwind: M2 models avg 238, max 241; outdoors 197) and every new counter shows values (Stormwind, ms/frame: worldRender 10.41, worldUpdate 3.50 of which `wuMap` 2.94, `wrDoodads` 2.22, `wrModels` 1.85, `wrM2Animate` 1.69, `wrWorldPrep` 0.80).

## 0.9.17 (2026-11-20)

### New
- World render counters (frame counters / `framestats`, measuring only): where the 3D scene inside `worldRender` spends its time. `wrScene` is the whole scene; `wrCull`, `wrSky`, `wrTerrain`, `wrWmo`, `wrLiquid`, `wrDoodads`, `wrWorld2`, `wrM2Animate` (bytes = models in the M2 scene), `wrModels`, `wrWeather`, `wrParticulates`, `wrEffects`, `wrTexCache`, `wrDayNight`, `wrScreenFx` are disjoint parts of it and `wrOther` is the rest. Through `DucielPerf_GetFrameStats` like the other counters.
- `/dperf wr [seconds]` (1-30, default 1, with the frame counters on): ms and calls per frame of each part, the model count and the slowest `worldRender` frame's parts.
- docs/world-render-analysis.md: map of the scene (0x483460) and CWorldScene's pass (0x681070) with addresses and confidence.

### How it works
- Each part is timed at its `call` in the client through a site timer thunk (the return address is swapped for an exit stub on a shadow stack), so no prologue is patched: perf_boost's detour of 0x483460 and worldmarkers' of 0x482EA0 stay as they are. Every call site is byte-checked; one with unexpected bytes is logged in ducielperf.log and skipped, and never stops the other counters or settings. The hooks exist only while the frame counters are on.

Tested in game: logs in and enters the world with `wr_counters 1`, and `/dperf wr` prints the parts (no crash). Known issue: the model count (`wrM2Animate` bytes, "M2 models in scene" and "(N models)" in `/dperf wr`) always reads 0: it is read after the M2 scene's animate call (0x707680) has emptied the model list it counts. Fixed in the next build. If `/dperf wr` shows all parts at 0 while `wrScene` is not, another DLL replaced the scene without calling the client's code; ducielperf.log names any site that was not hooked.

### Fixed (0.9.17)
- 0.9.16 (never released) crashed on entering the world: 32 of the 40 site timer thunks pushed the wrong slot number (8..39 were numbered 10-17, 20-27, 30-37), so a timed call jumped to another site's function or to address 0. The thunks are now numbered 0-39, and a test runs every slot.
- New setting `wr_counters` (diagnostics, default 1, live): 0 leaves every world render call site exactly as the game has it.
- A world render call site that another DLL already redirected is logged and left alone instead of being timed through it.

## 0.9.15 (2026-11-20)

### New
- `models` module (on by default, `models=0` in `ducielperf.cfg` turns it off at the next start): a Lua API for addons to place client-side models in the world. Nothing is spawned unless an addon asks.
  - `DP_SpawnModel(path, x, y, z [, facing])`, `DP_SetModelPosition(id, x, y, z [, facing])`, `DP_RemoveModel(id)`, `DP_RemoveAllModels()`, `DP_ModelExists(id)`.
  - `DP_AttachModel(id, unit or "0x…" GUID [, zOffset [, followFacing]])`: the model follows the unit every frame, and turns with it when `followFacing` is set. It is freed when the unit disappears.
  - `DP_RingModelPath(radius, r, g, b [, a])` and `DP_DRingModelPath(front, back, r, g, b [, a])`: paths of generated flat rings (radius 0.5-100 yards). A D ring has radius `front` ahead of the facing and `back` behind. The files are built in memory the first time the game loads them.
  - `DP_GetNearbyCreatures(range)` (GUIDs of the units nearby) and `DP_UnitWorldPosition(unit)` (x, y, z, facing, bounding radius).
  - Limits: 128 models, 2048 generated files. Models are removed on `/reload` and logout.
- `hitbox_circle` setting (Features tab, live, needs `models`): the circle under your target shows its combat reach (1, default) or bounding radius (2) instead of the model size (0).
- Used by the DucielAggro addon (https://git.duciel.dev/duciel/DucielAggro) to draw aggro and stealth detection rings.

### Changed
- Settings window: world markers and Interact moved from the Features tab to a new World tab.

Not yet tested in game: this build has not run in game. An earlier build of the same module (circle rings, `hitbox_circle`) loaded without errors. D rings, `followFacing`, and the facing and bounding radius from `DP_UnitWorldPosition` have not run in game yet. If a D ring points the wrong way or does not turn, the facing argument of 0x698E20 and the movement +0x1C facing are the first things to check.

## 0.9.14 (2026-11-19)

### Changed
- `ft_merge` merges the whole group. When more than N hits of one spell land within 0.1 s, the numbers the group already showed (its first N hits) are now removed, so the group is a single number with the total and the count (`9896 (100 hits)`) instead of that number plus N single numbers next to it. A number whose slot was already reused by another hit is left alone.
- `ft_merge 1`: any 2 or more hits of one spell within 0.1 s merge.

No other changes from 0.9.13. Tested in game with `ft_merge 10` and `ft_merge 1`: the whole group shows as one number, no leftover single numbers.

## 0.9.10 (2026-11-19)

### Changed
- `hiddenunitevents` also unregisters `UNIT_AURA` on hidden unit frames. PerfLog showed ~4,600 `UNIT_AURA` dispatches per debuff tick in a 100-mob pull, mostly to hidden Blizzard/Turtle frames.
  - Turtle_GroupUI `GroupClusterFrame1-8MemberFrame1-5`: `UNIT_HEALTH` and `UNIT_AURA` (was `UNIT_HEALTH` only).
  - New: `PetFrame`, `TargetofTargetFrame`, `PetActionBarFrame`: `UNIT_AURA` only. `PetActionBarFrame` has no `.unit`, so a target can now carry a unit override and it is refreshed for `pet` when shown.
  - `TargetFrame`, `PlayerFrame` and `PartyMemberFrame1-4` are not touched: they got no `UNIT_AURA` in PerfLog (pfUI most likely unregistered it), and registering it again on restore would wake an event pfUI switched off.

No other changes from 0.9.9. Not yet tested in game.

## 0.9.9 (2026-11-19)

### Fixed
- 0.9.8 shipped a stale embedded addon; 0.9.9 contains the hiddenunitevents Lua. The 0.9.8 DLL had the new C++ side (the `hiddenunitevents` setting) but the old embedded DucielPerf.lua, so `/dperf hidden` did nothing and hidden unit frames still got `UNIT_HEALTH`.
- Cause: `src/core/embedded.cpp` pulls the assets in with `.incbin`, and Zig's compile cache does not count those files as inputs. When only an asset changed, it reused the old `embedded.o`. Earlier releases could have had the same issue whenever only an asset changed.
- `build.sh` now passes a hash of all embedded files as `-DDP_ASSETS_HASH` when compiling `embedded.cpp`, so a changed asset gives a new cache key. After linking, `build/check_embedded.exe` checks that every embedded file is in the DLL byte for byte and fails the build otherwise (it rejects the 0.9.8 DLL).

No other changes from 0.9.8. Everything listed for 0.9.8 is in this DLL. Not yet tested in game.

## 0.9.8 (2026-11-19)

### New in 0.9.8 (not yet measured in game)
- `hiddenunitevents` (Performance tab, default on, applies at once): built-in unit frames hidden by your UI stop receiving health events until they are shown again. In an 80-100 mob pull (PerfLog_Hapto_NZoth_20261119_002008) each damage tick fired `UNIT_HEALTH` for ~100 mobs to 54 listening frames, ~5,600 handler calls in one frame; about 50 of those frames were hidden built-in ones (pfUI replaces them).
  - Frames: Turtle_GroupUI's `GroupClusterFrame1-8MemberFrame1-5` and `RaidFrame` (`UNIT_HEALTH`, the event PerfLog saw them handle; Turtle_GroupUI's code is not readable here, so nothing else), and the Blizzard health bars `PlayerFrameHealthBar`, `TargetFrameHealthBar`, `TargetofTargetHealthBar`, `PetFrameHealthBar`, `PartyMemberFrame1-4HealthBar`, `PartyMemberFrame1-4PetFrameHealthBar` (`UNIT_HEALTH`, `UNIT_MAXHEALTH`, what `UnitFrameHealthBar_Initialize` registers).
  - Only frames that exist, have an `OnEvent` script and are not visible (`IsVisible()`) are muted. Visible frames are never touched. What was unregistered is recorded per frame.
  - `OnShow` of the frame and of each hidden parent is wrapped (`GetScript`/`SetScript`, the original runs first). When one is shown, the muted frames that became visible get their events back and their `OnEvent` runs once per event for their unit, so bars are current at once. A once-a-second check also catches frames shown by code that replaced the `OnShow`; checks also run after `PLAYER_ENTERING_WORLD`, `RAID_ROSTER_UPDATE` and `PARTY_MEMBERS_CHANGED` (at most every 0.5 s).
  - Switching it off registers everything again and puts the original `OnShow` scripts back.
  - Status tab line "Hidden unit frames"; `/dperf hidden` or `/run DucielPerf_GetHiddenUnitEventsStats()` lists the muted frames (with a table argument it returns `on, mutedFrames, mutedEvents, knownFramesFound` silently).

### Changed
- Frame counter `worldPlates` renamed `chatBubbles`: 0x4B1460 walks the CGChatBubbleFrame list (objects allocated with `ChatBubbleFrame.cpp`, RTTI `.?AVCGChatBubbleFrame@@`), so it times chat bubble positions, not nameplates. The `worldPlatesMs/Calls/Bytes` fields of `DucielPerf_GetFrameStats` stay (same data) for PerfLog 1.13.0; freeze reports show `chatBubbles`. Nameplate timing is still to be found (candidates in docs/ui-frame-cost-analysis.md).

Tests: new test_hiddenunitevents (embedded addon in real Lua 5.0 on stub frames with real visibility and event registration: muting only the listed events, visible frames and frames without `OnEvent` left alone, events back and bar refreshed on show of the frame or a hidden parent, no double `OnShow` wrapping, the 1 s check, the 0.5 s roster throttle, everything restored when switched off from the window). test_watchdog checks the `chatBubbles` name. All host tests pass.

Not yet tested in game.

## 0.9.7 (2026-11-19)

### Fixed in 0.9.7 (not yet tested in game)
- The `worldUpdate` and `worldPlates` frame counters (new in 0.9.6) stayed at 0, and the log only said `framestats: some UI hooks failed`.
  - `worldUpdate` (0x482EA0): ducielperf's own `worldmarkers` module already detours 0x482EA0 with the same MinHook copy, and MinHook allows one hook per address. Creating the framestats hook returned `MH_ERROR_ALREADY_CREATED`, which `hook_set_enabled` accepted. The function pointer for the original was then never set, so the call failed without any log line.
  - `worldPlates` (0x4B1460): no other loaded DLL (AuctionQueryThrottle, ClassicAPI, nampower, perf_boost, SuperWoWhook, UnitXP_SP3, VanillaMultiMonitorFix, VanillaHelpers) references 0x4B1460, its caller 0x48377B or the per-plate function 0x4B14A0, and its code is hookable. The exact 0.9.6 cause is not known; the new log lines will show it if it still fails.
- Both counters are now timed at their only call instead of at the function's first bytes: `call 0x482EA0` at 0x482E6E and `call 0x4B1460` at 0x48377B. The call's 4-byte target is redirected to the framestats detour, which calls what the call pointed to. The function's own first bytes are left alone, so worldmarkers' detour and any other DLL's detour there keep running (they are inside the counted time).
  - Checked before writing: there must be a `call rel32` (E8) at the call site. If it points to the client's function, it is redirected. If it already points somewhere else (another DLL redirected it), we time through that target and log it. If there is no `call rel32`, nothing is written and the reason is logged with the bytes found.
  - When counting is switched off, the saved target is written back only if the call still points to our detour. If something redirected it on top of ours, it is left alone (logged), and our detour stays usable.
- Hook failures are named: each failing hook logs its own line with the reason (unexpected code, with the 8 bytes found; MinHook error; "address already hooked by another ducielperf module"; bytes at a call site). The summary lines name the hooks: `framestats: some UI hooks failed: <names> (reasons above)` and `framestats: counting on (failed: <names>)`.

Tests: new test_callsite (call targets decoded from the client's bytes; redirect, restore, no extra writes; chaining through another DLL's redirect and restoring it; leaving a redirect made on top of ours; NOPs/jmp refused; and real execution of a patched call in executable memory, alone and chained). test_watchdog checks that framestats redirects both calls (still `call rel32`, nothing else touched), restores them when counting is switched off and redirects them again when it is switched back on. All host tests pass.

Not yet tested in game.

## 0.9.6 (2026-11-18)

### New in 0.9.6 (none of it measured in game yet)
- Faster loading-screen wait (perf part `loadwait`, on by default, live switch in the settings window): the main thread's wait loop on loading screens (0x443D30) polls the file loader with `Sleep(0)` instead of `Sleep(1)` (one byte at 0x443DE2, the `mov ecx,1` before `call 0x429D50` at 0x443DE6). In a 1.4 s Molten Core loading screen, 8% of the main thread's samples were in that sleep. Same byte check as `loadsleep`: written only when all ten bytes are the client's, otherwise logged and left alone; switching it off restores the byte. Only this call site is touched.
- GC deferral while loading: the cap is now a setting, `gcload_mb` (default 384 MB, 64-1024, live; it was a fixed 256 MB). A login at 22:03 on 18 Nov reached +254.1 MB, just under the old cap. The startup line is now `gcload: on (up to +384 MB per load)`; `DucielPerf_GetGCStats(t)` adds `loadCapMb`.
- New frame counters (`DucielPerf_GetFrameStats` keys and the watchdog's "frame counters" line), after `uiBatch`, in this order:
  - `worldRender`: CGWorldFrame's draw callback (0x482D70), which runs inside `uiRender`: world update, 3D scene, nameplate pass.
  - `worldUpdate`: the world frame's per-frame update before the scene (0x482EA0: camera, AFK timer, world objects); inside `worldRender`.
  - `worldPlates`: nameplate screen positions and their layout pass (0x4B1460), at the end of the scene; inside `worldRender`.
  - `uiDraw`: derived, `uiRender` - `worldRender` (never negative; calls = `uiRender` calls): the UI's own render work.
  - `present`: GxScenePresent (0x58A960, the client's wrapper around the D3D device's swap 0x5A1910) from the end of EndScene to its return: the client's optional GPU sync and `IDirect3DDevice9::Present` (DXVK's present, vsync and frame pacing). Counted in the frame that starts at that EndScene.
  - Same deferred enabling and byte checks as the 0.9.4 UI hooks. Addresses and how they were found: docs/ui-frame-cost-analysis.md.
- Settings window: two new rows (Faster loading-screen wait, Loading GC limit); the window is 40 px taller.

Tests: test_loadsleep covers the wait-loop bytes (recognised, patched, restored, never confused with the loader's call, call targets checked); test_watchdog checks the new counter names and order, `uiDraw` derivation, `present` attribution to the next frame, and `gcload_mb` (default, clamping, a lower cap collecting earlier). All host tests pass.

Not yet tested in game.

## 0.9.5 (2026-11-18)

### New in 0.9.5
- Fast UI layout queue (perf part `layoutqueue`, on by default): the uilayoutfix.dll fix is now built into ducielperf. Frames queued for layout (0x7681B0) find their insertion point from their own dependents list instead of a walk of the whole pending list; same frames, same order, same retry counters as the client. Measured with uilayoutfix.dll 0.1.x on a 100-plate pull with pfUI: 46-49 -> 60 FPS, `uiLayoutQueue` 6.2 -> 0.27 ms per frame, 0 mismatches over 4.37 million verified calls.
  - Installed at startup only when the client's code is byte-identical to build 5875 (0x7681B0 may start with another DLL's jump); otherwise logged and left alone. Switchable live in the settings window (`layoutqueue` in `ducielperf.cfg`); `layoutqueue=0` at startup: not installed.
  - `DucielPerf_LayoutQueueVerify([on])`: verify mode (off by default, not saved). It costs as much as the client's own search, for checking only.
  - `DucielPerf_GetLayoutQueueStats([t])`: installed, on, verify, calls, already, none, one, walk, fallback, verified, mismatches. Also shown on the settings window's Status tab.
  - The `uiLayoutQueue` frame counter now measures the fixed function (the layoutqueue detour counts; framestats no longer hooks 0x7681B0 itself while it is installed).
  - Only one fix per process: ducielperf claims `Local\uilayoutfix_<pid>` and `Local\ducielperf_layoutqueue_<pid>`. If uilayoutfix.dll loaded first, ducielperf logs "layoutqueue: uilayoutfix.dll already active, skipped"; if ducielperf loaded first, uilayoutfix.dll (any version) stays inactive.
- uilayoutfix.dll 0.1.2 (standalone reference for ClassicAPI): shares the detour body with ducielperf (src/modules/uilayout_core.h) and logs "ducielperf.dll's layoutqueue is active (same fix); inactive" when ducielperf has it.

Tests: test_uilayout now runs the shared detour body (incl. 100 graphs in verify mode, 0 mismatches) and the double-hook guard in both load orders; test_addon covers the new setting.

Not yet tested in game as part of ducielperf (the fix itself was tested in game as uilayoutfix.dll 0.1.0/0.1.1).

## 0.9.4 (2026-11-18)

### New in 0.9.4
- UI frame counters (diagnostics, with the other frame counters: only while counting is on). They time the client's own UI work each frame, to see where nameplate-heavy fights lose FPS outside Lua:
  - `uiUpdate`: CSimpleTop::OnLayerUpdate (0x765650), all OnUpdate scripts plus layout
  - `uiOnUpdate`: one frame's OnUpdate (0x76B2C0); calls = frames updated
  - `uiLayout`: the resize-pending (layout) pass (0x768ED0)
  - `uiResize`: one frame's rectangle recomputed (0x768D20); calls = frames laid out
  - `uiLayoutQueue`: a frame queued for layout (0x7681B0); each call scans the whole pending list
  - `uiRender`: the UI render pass (0x7657D0), batch rebuilds and draw calls
  - `uiBatch`: one strata level's render batches rebuilt (0x765920); calls = levels rebuilt
- `DucielPerf_GetFrameStats` gains `<name>Ms` / `<name>Calls` / `<name>Bytes` for these names (bytes stay 0); existing keys are unchanged. Watchdog reports list them like the other counters.
- The UI hooks are enabled from the second rendered frame on, only if the code bytes are the client's (or another DLL's jump followed by them). ClassicAPI already detours 0x76B2C0; the two chain.
- All frame-counter hooks: when another DLL has detoured a function on top of ours, ours is left enabled when counting is switched off (removing it would also remove the other DLL's detour).
- docs/ui-frame-cost-analysis.md: what in the client's UI update/layout/render grows with the number of frames.

Not yet tested in game.

## 0.9.3 (2026-11-18)

### New in 0.9.3
- Faster loading screens (`loadsleep`, on by default): the client's file loader thread slept 1 ms after every file it loaded, so zone-change loading screens spent 55-75% of their 2-5 s asleep (~2 ms per texture; disk and decompression under 0.4 s). One byte at 0x4434D3 now makes it Sleep(0). Written only if the code is the client's (otherwise logged and left alone); switching it off restores the byte. Settings window or `loadsleep=0` in `ducielperf.cfg`, applies at once. Expected: 1-3 s less per loading screen. Details in docs/loading-screen-analysis.md.

### Also contains 0.9.2
- GC deferral while loading (`gcload`, on by default): Lua collections are skipped during login and `/reload` while addons and SavedVariables load, and one collection runs on the first frame in the world.

Not yet tested in game.

## 0.9.2 (2026-11-18)

### New in 0.9.2
- GC deferral while loading (`gcload`, on by default): during login and `/reload`, Lua collections are skipped while FrameXML, addons and SavedVariables load (threshold raised by 8 MB per skip, at most +256 MB), and one collection runs on the first frame drawn in the world (60 s safety timeout). Seen on 17/11: each login/reload frame (9-11 s) spent 640-800 ms in ~42 collections. One `gcload:` line per load in `ducielperf.log`; new `DucielPerf_GetGCStats` fields `loadOn`, `loading`, `loadDeferred`, `loadCapHits`, `loadTimeouts`, `loadPeakExtra`. Switch in the settings window or `gcload=0` in `ducielperf.cfg`.
- docs/loading-screen-analysis.md: why zone-change loading screens spend most of their time sleeping on the main thread.

Not yet tested in game.

## 0.9.1 (2026-11-18)

### New in 0.9.1
- GC deferral: combat now counts as ongoing until the in-combat flag has been off for 5 s, so a flag that drops for a moment (Feign Death, Vanish, release/rez) no longer collects mid-fight. Seen on 17/11: 5 collections of 144-162 ms in world-boss fights.

## 0.5.1 (2026-11-18)

### Features
- World Markers, Interact, Clickthrough and Transmog Fix (rewrite of the WeirdUtils modules; keeps WeirdUtils' Lua names for addon compatibility)
- Performance: libdeflate MPQ decompression, MPQ file-lookup cache, Lua string speedups, and garbage-free string building (`table.concat`, `string.rep`, `gsub`, `format`, `lower`/`upper`, `char`), with output byte-identical to the client's
- Fix for exit error #124 "Memory Invalid Block"
- Diagnostics: per-addon Lua allocation tracking, per-frame counters, Lua GC statistics, and a freeze watchdog that writes `Logs\ducielperf_freezes.log`
- Optional startup config `<WoW>\ducielperf.cfg` (`framestats`, `watchdog`, `watchdog_ms`, `strbuf`)

### New in 0.5.1
- Freeze reports name system functions, summarize the main thread's time by category, and sample the game's loader and DXVK threads during long frames
- Allocation tracking puts SavedVariables loading in `SV:<Addon>` buckets
