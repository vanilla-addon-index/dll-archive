# DucielAggro garbage fix (prompt for the DucielAggro conversation)

DucielAggro creates far too much garbage. Please fix it. It is a Lua 5.0 addon at D:\OctoWoW\Interface\AddOns\DucielAggro, repo https://git.duciel.dev/duciel/DucielAggro.

The analysis was done on f21cc94. HEAD is now 3de016f ("Real level for skull (??) mobs"), so the line numbers below may have moved a little.

## What was measured

- PerfLog, raid of 19 Nov (`PerfLog_Haptorozoide_NZoth_20261119_183512_4277.log`): the DucielAggroFrame OnUpdate allocated 637 MB in 4.4 h.
  - That is ~6 KB per update(), up to ~64 KB (425 KB/s) with 100+ mobs.
  - ducielperf holds the GC during combat, so the garbage piles up: a 1.5 s freeze after Razorgore.
- CPU: ~0.3 ms per update, several ms with 100+ mobs.
- Still 121 KB/s on 2026-11-20 (221 ms GC after combat).

## Garbage sources

update() runs every 0.15 s; the OnUpdate itself is clean.

1. DucielAggro.lua:232-233: a new 7-field candidate table per candidate per update (the biggest source).
2. DucielAggro.lua:202 and src/modules/models.cpp (ducielperf): DP_GetNearbyCreatures returns a new table of `"0x%016llX"` GUID strings on every call.
3. DucielAggro.lua:242-243: `local keep = {}` is rebuilt every update.
4. DucielAggro.lua:201/232: `local candidates = {}` plus table.insert every update.
5. DucielAggro.lua:239: a new sort closure every update, and it sorts even when count <= maxRings.
6. DucielAggro.lua:228/230: DP_DRingModelPath / DP_RingModelPath per candidate per update.

## CPU costs

- wanted() (172-178) makes up to 7 API calls per mob, and the cheap combat/dead rejects come last.
- mobLevelFor runs several times per mob.
- mobRangeMod makes up to 16 UnitDebuff calls per mob per update.
- refreshPlayerRangeMod makes up to 32 UnitBuff calls per update.

## Fixes, in order

1. Pool the candidate tables (cand[i]) and keep the count in a local.
2. Reuse `keep` (clear it with a pairs loop; Lua 5.0 has no wipe), or stamp rings with r.seen.
3. Use a file-level comparator, and sort only when count > maxRings.
4. In ducielperf: `DP_GetNearbyCreatures(range [, t])` fills a caller table, clears it past the new count, and returns the count.
   - Optionally skip dead and player-owned units in C.
   - Keep the old form working.
5. Throttle and cache:
   - scan every 0.25-0.5 s (less often in combat);
   - cache per GUID for a few seconds: level, classification, reaction, player-controlled, can-attack;
   - mobRangeMod once a second per mob;
   - refreshPlayerRangeMod and isStealthed only on UNIT_AURA / PLAYER_AURAS_CHANGED;
   - UnitAffectingCombat / UnitIsDead first in wanted().
6. Cache ring paths by front/back/colour.
7. mobLevelFor once per mob (DP_UnitLevel exists since ducielperf 0.9.21).

## Constraints and check

- Keep the same shapes, colours, selection (maxRings closest to their aggro edge) and options.
- Check with PerfLog near a big pack: DucielAggro garbage should be close to 0 KB/s with a steady set of mobs.
- Commit and push to octowow.st once tested in game (never GitHub), and say clearly what is untested.
