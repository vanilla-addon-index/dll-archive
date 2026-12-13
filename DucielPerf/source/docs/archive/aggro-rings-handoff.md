# Handoff: `models` module (world models for addons) and the DucielAggro addon

From a separate Claude session, written to feed into the main ducielperf conversation.

## Where things stand

- **Branch:** `feat/aggro-rings` (made from master). **Nothing is committed**; everything below is in the working tree.
- **Built and installed:** `build/ducielperf.dll` (19:01) is copied to `D:\OctoWoW\dll\ducielperf.dll`.
  - The game was running, so the old file was renamed `ducielperf.dll.old-aggro1`. The new build loads at the next game start.
  - `ducielperf.dll.bak-0.9.14` is the last release build.
- **Tests:** `tests/run_tests.sh` all passes, including the new `test_ringmodel`. `./build.sh` builds with no warnings.
- **Not bumped:** the version number, README and CHANGELOG.
- **Not in this module:** the hitbox-circle setting and the `DucielPerf.lua` / `drive_ui.lua` changes came from the main conversation (`renderCircleDetour`, `g_hitbox_circle`, `DESC_SCALE_X` / `BOUNDING_RADIUS` / `COMBAT_REACH`). They share files with this work.

### Check: `src/modules/models.cpp` was rebuilt after an accident

A broken edit script in my session emptied `models.cpp`. The file is untracked, so git had no copy. I rebuilt it from Claude Code's file history: the 15:24 snapshot in `~/.claude/file-history/327327b9-…/1c8635f6f33880ed@v1`, plus that session's 4 `Edit` calls replayed in order.

The result matched, line for line, every part of the file I had read earlier (407 lines, hitbox-circle code included). Then I re-applied this session's changes, listed below.

**If your conversation changed `models.cpp` after 15:24 local time other than through those Edit calls (a Bash/sed edit, for example), check that the change is still there.**

## The `models` module

### Files

| File | What it is |
|---|---|
| `src/modules/models.cpp` (new) | The module |
| `src/modules/ringmodel.h` (new) | Ring M2/BLP generator; header-only, no game calls, testable on the host |
| `tests/test_ringmodel.cpp` (new) | Tests for the generated files; added to `run_tests.sh` |
| `modules.h` | `MOD_MODELS` |
| `dllmain.cpp` | `"models"` module name, install and remove |
| `scripts.cpp` | `models::registerLua()` |
| `files.cpp` | `findEmbeddedFile` falls back to `models::findGeneratedFile` |
| `worldmarkers.cpp` | Its world update/cleanup detours also call `models::onWorldUpdate/onWorldCleanup` |
| `settings.cpp` | The `models` feature setting |

When worldmarkers is active, `models::install(true)` doesn't hook the world functions itself; worldmarkers' detours call it instead.

### Lua API

The DLL never spawns anything on its own. Addons call these:

| Function | What it does |
|---|---|
| `DP_SpawnModel(path, x, y, z [, facing])` | Spawns a model; returns an id, or nil |
| `DP_SetModelPosition(id, x, y, z [, facing])` | Moves a model (and stops it following a unit) |
| `DP_AttachModel(id, unit or "0x…" GUID [, zOffset [, followFacing]])` | Follows the unit every frame. **New:** `followFacing` (true or non-zero) also turns the model with the unit. The model is freed when the unit disappears. |
| `DP_RemoveModel(id)`, `DP_RemoveAllModels()`, `DP_ModelExists(id)` | |
| `DP_RingModelPath(radius, r, g, b [, a])` | Returns `Spells\DPRing_<radius>_<RRGGBBAA>.m2` (radius 0.5–100, one decimal) |
| `DP_DRingModelPath(front, back, r, g, b [, a])` | **New.** Returns `Spells\DPRingD_<front>_<back>_<RRGGBBAA>.m2` |
| `DP_GetNearbyCreatures(range)` | Table of `"0x%016llX"` GUIDs for units within range |
| `DP_UnitWorldPosition(unit)` | Returns `x, y, z, facing, boundingRadius`. **New:** the last two values. Facing is read from movement +0x1C (`MOVEMENT_FACING` in models.cpp); bounding radius from `DESC_UNIT_BOUNDING_RADIUS`. |

The D ring (`back` 0 to `front`):
- `front` radius over the half facing +x (the model's facing direction), `back` over the other half.
- Two straight bars along the y axis join them.
- `back` < 0.05 draws a half-disc outline.

### Limits and behaviour

- At most 128 models and 2048 generated files.
- Generated files are built when the client first asks for the path (virtual file hook) and kept for the session.
- Zombie check every 1 s: entities the game culled (refcount ≤ 1) are recreated.
- Models are tied to the current map; `removeAll()` runs on Lua reload.

### `ringmodel.h` after this session

- Shapes are now lists of `Strip`s (pairs of outer and inner points). `shapeModel()` writes the M2.
- `ringModel(radius)` is one closed arc. `dRingModel(front, back)` is two arcs plus two bars; the bars' inner corners are clipped to stay inside the front arc.
- Band width 0.7 yd, 128 segments, lifted 0.15 yd. Material 0x17 with alpha blend.
- Colour comes from a static colour track, so one generated BLP serves every ring: `Spells\DPRing.blp`, 64×4, 8-bit alpha.
- `test_ringmodel` checks circles and D rings: array bounds, triangle indices, max radius, and that nothing behind the mob is outside `back`.

## DucielAggro addon (outside the ducielperf repo)

- **Location:** `D:\OctoWoW\Interface\AddOns\DucielAggro`, pushed to https://git.duciel.dev/duciel/DucielAggro (`main`, latest 49f3e0a).
- **Needs:** this DLL and SuperWoW.

### Aggro radius

Tortoise core, `Creature::GetAttackDistance`:
- 18 − (player level − mob level). The difference is capped at −25; the result is at least 5.
- World bosses and `??` mobs count as player level + 3.
- Centre to centre; line of sight ignored.
- A creature's own `detection_range` is never sent to the client, so 18 is assumed.

### Stealth (new)

Tortoise core, `Unit::CanDetectStealthOf`, a creature detecting a player:
- Range = 5/6 + (5 × mob level + mob detect bonus − stealth) × yardsPerLevel / 5.
  - yardsPerLevel = 5/6, doubled when the mob is more than 3 levels above.
  - Kept between 0 and 30.
  - 9 yards less when the player is outside the 180° in front of the mob.
- Under 1.5 yards the mob always detects. These distances are edge to edge (both bounding radii).

Stealth values, read from Spell.dbc in `patch-O.mpq`:
- Stealth rank 4 and Prowl rank 3: 300 at level 60 (5 per level).
- Master of Deception ranks: +3 / 6 / 9 / 12 / 15.
- Feral Instinct ranks: +5 / 10 / 15 / 12 / 15.

The addon (options "Stealth: show detection range" and "Extra stealth from items"):
- Uses 5 × level + those talents + the extra value; the mob's detect bonus is assumed 0.
- Draws D rings: front = min(aggro, max(range, 1.5) + both bounding radii); back = the same with range − 9.
- Rings attach with `followFacing`.
- With an older DLL (no `DP_DRingModelPath`) it draws a circle of the front radius.

### Detect range auras (addon only, no DLL change)

`GetAttackDistance` also adds:
- `SPELL_AURA_MOD_DETECT_RANGE` on the mob, only while the mob's level is at most the spell's MaxTargetLevel:
  - Mind Soothe 453 / 8192 / 10953 and Soothe Animal 2908 / 8955 / 9901: −10 yd, level caps 40 / 55 / 70.
  - Calm Elements 45529: −10 yd, level cap 70.
- `SPELL_AURA_MOD_DETECTED_RANGE` on the player: Advanced Camouflage 52823, −7 yd.

The 5-yard minimum applies after these. The addon reads spell ids from SuperWoW's extra return values (`UnitBuff` → tex, stacks, id; `UnitDebuff` → tex, stacks, type, id). Stealth is detected by spell id too, because Advanced Camouflage uses the Stealth icon.

### Other addon features

- Red / orange / faint colours.
- The `maxRings` limit keeps the mobs closest to their aggro edge.
- Skips mobs you can't attack, player-controlled units, and mobs in combat.
- Minimap button (placed once, so pfUI's button collector keeps it) and an options panel.
- `/daggro debug` and `/daggro reset`.

The Spell.dbc reader (`spelldump.cpp`) is in that session's scratchpad. It reads MPQs with zlib-compressed sectors only, using libdeflate (build with `-DLIBDEFLATE_ASSEMBLER_DOES_NOT_SUPPORT_AVX512VNNI`).

## Not verified in game

- The D ring and `followFacing`: whether `FN_SET_UNIT_POSITION`'s facing argument actually rotates the spawned entity, and whether movement +0x1C is the facing. If the D points the wrong way or doesn't turn, check those two first.
- `DP_UnitWorldPosition`'s bounding radius values.
- How accurate the stealth radii are on Tortoise: live config values, mobs with hidden detection bonuses, and Shadowmeld, whose Spell.dbc value differs slightly (5 × level − 5).

## Open choices

- Commit `feat/aggro-rings`.
- Bump the version and README/CHANGELOG (the `models` module and its Lua API are new user-facing features).
- Whether `DP_GetNearbyCreatures` should skip units owned by players (SUMMONEDBY / CREATEDBY / CHARMEDBY). The addon only uses `UnitCanAttack` and `UnitPlayerControlled` for now.

## 0.9.21: pointers above 2 GB and DP_UnitLevel

### 1. `isValidPtr` / `isReadablePtr` rejected memory above 2 GB (core, affects every module)

- **Change (`game.h`):** the upper bound goes from `0x7F000000` to `0xFFFE0000`.
- **Why:**
  - WoW.exe has the large-address-aware flag (PE characteristics 0x012F), and clients run at 1.1–1.4 GB private memory.
  - Once a client has used enough memory, the game places objects above 0x7F000000.
  - `getObjectByGUID` then returned 0 for the local player and for mobs, so `DP_GetNearbyCreatures` came back empty and `DP_UnitWorldPosition` gave nothing.
- **Symptom the user saw:** with two clients next to the same mob, one drew the aggro ring and the other didn't ("0 creatures", "position none"). Zoning in and out of an instance "fixed" it once, because objects were reallocated lower.
- **Worth checking:** any other feature that went through these checks (worldmarkers, interact, perf counters…) may have failed silently in the same way on high-memory clients.

### 2. New Lua function `DP_UnitLevel(unit or "0x…" GUID)` (models module)

- Reads UNIT_FIELD_LEVEL (descriptor index 0x22, `DESC_UNIT_LEVEL` in models.cpp) and returns the level the server sent.
- The client's `UnitLevel` returns −1 (`??`) for units 10+ levels above the player. DucielAggro uses this to get skull mobs' real aggro radius.

### State (2026-11-20)

- `./build.sh` and `tests/run_tests.sh` pass (including `test_wr`).
- The build is installed at `D:\OctoWoW\dll\ducielperf.dll` (11:02). The previously loaded DLL was renamed `ducielperf.dll.old-aggro2`.
- That build still reported itself as 0.9.20; 0.9.21 is the same source with the version bumped. The stale 0.9.20 build without these fixes was renamed `ducielperf.dll.0.9.20-noaggro.old`.
- DucielAggro is pushed (3de016f) and falls back cleanly without `DP_UnitLevel` (it uses your level + 10, at most 63).
