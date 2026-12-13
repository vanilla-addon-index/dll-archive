# Merged ground shapes (1.1)

For DucielAggro's aggro rings: the circles of a pack overlap, and each draws its whole
edge and fill through the others. With `merge = "<group>"` in their specs, the ground
shapes of one addon with the same group draw their union: one outer edge, one fill.

Code: `src/modules/shapemerge_core.h` (inside tests, the cut), `src/modules/ringmodel.h`
(`Mesh::fillEnd`, `fillVerts`, `ShapeSpec::merge`), `src/modules/shapemerge_group.h` (the
group's bookkeeping: who is cut again, and when), `src/modules/models.cpp` (`seenOf`,
`othersOf`, `mergeJoin`, `mergeLeave`, `fitShape`, `recut`, `storeFile`, the tick's queue).
Host tests and bench: `tests/test_shapemerge.cpp`.

## Rule

- A shape's **edge** (outline, dashes, stripes, the edge band) is left out where it is
  inside any other shape of its group.
- Its **fill** is left out where it is inside a shape of its group spawned before it
  (lower model id). An overlap is filled once, by the oldest shape there: the fill does
  not get darker where rings overlap, and its colour is the oldest one's.
- A group is a string or a number, per addon (two addons using `merge = "aggro"` are not
  merged together). No `merge`, `nil` or `false`: alone, as before.
- "Inside" is the other shape as it is drawn: circle, donut (the hole is outside), cone
  (its facing as shown), rect, the line of sight outline when it has `los` (only once its
  fit is done), and `zCut` (a shape with `zCut` only hides the parts whose ground is
  within `zCut` of its point's height).

## Cut

Done on the draped mesh of each shape, after `zCut`, in the shape's own file:

- each vertex is tested against the shapes of its group whose bounding circle meets its
  own (sorted by distance, the last one that hid a vertex tried first; fill vertices
  only against the older ones);
- a triangle with its 3 vertices hidden is dropped, with none it is kept; a triangle
  across the border is cut where its edges cross it, found by bisection to 1/128 of the
  edge (under 0.02 yard for the ground mesh's 1-2.5-yard steps), against the shape that
  hides the inside vertex (the union if that one does not say). New vertices are shared
  by edge, so the cut leaves no crack;
- a shape all inside its group keeps one triangle of no area: nothing drawn, but its file
  still has a triangle. The game cannot draw a model whose view has a batch and no
  triangle: it allocates the per-batch array `[CM2Shared + 0x150]` only for a view with
  triangles (0x71D88D) and the scene's draw list reads it for every batch (0x707CDC).
  That was the crash of 11 Dec 2026 (ERROR #132 at 0x707CE2 reading 0; the minidump's
  model, `Spells\DPRingG_159`, had 291 vertices and 0 triangles);
- every cut is checked before its file is made (`ringmodel::fileSafe`: triangles, 16-bit
  vertex and index counts, indices in range; `shapemerge::applySafe`): a cut that fails
  the check leaves the shape whole, as without `merge` (`mergeWhole`, the first 10 logged
  "models: merged shape ... drawn whole");
- the result's hash goes in the file key (`...|M<hash>` in the log): the same cut finds
  the same file, a different one makes a new file (the usual `DPRingG_<serial>.m2`).

## When

- **Fit** (spawn, refit after `move`, a spec change): the fit cuts its fresh mesh and
  keeps the mesh before the cut.
- **Cut alone** (`recut`, no ground ray): when a shape of the group near it tells the
  group it changed: it comes, goes, is fitted, or **settles** (still for 150 ms after
  moving: `SETTLE_MS`), and what the others test of it differs from what they last heard:
  its point by 0.05 yard or more (its height too, with `zCut`), its reach, its facing as
  drawn (not for a plain circle), its line of sight outline, its kind and sizes (a new
  `zCut`, hole or angle that keeps the reach). A settled shape whose own cut was made
  elsewhere is cut again too. Same key as before: no new file. A cut alone of a shape
  whose fit is not kept (fitted before it joined) asks for a fit.
- **Cuts alone have their own queue** (`mergeVersion` 2, 11 Dec 2026): after the fits,
  the shape marked first is cut first (`Group::nextCut`), up to 2 a frame
  (`MERGE_RECUTS_PER_FRAME`): the first always, the second only within the update's
  budgets (4 fits and cuts alone, 4 entity creations, 3 ms). A cut alone that fails (no
  file room, entity refused) waits 1 s and keeps its place. Nothing else delays them: not
  the fits' `drape_next` order, not a fit cut short by the ray budget, not an update that
  spent its 3 ms before its fits. Before, they were queued with the fits, and in Molten
  Core (Garr's pack, 22 still rings of 20-23 yards) all 22 stayed marked and uncut for a
  minute (`mergeWaiting` 22, 528 fits cut short): the update's per-model part can take
  the 3 ms by itself, and a fit cut short, sorted first because its `drape_next` never
  moves, stopped the loop every frame. Only a fit cut them, which is why leaving and
  rejoining the group helped. Host test `testRecutStall`: the same pack with the budget
  spent, a fit always cut short, or both: the queue before stays stuck, this one drains
  `mergeWaiting` to 0 and every cut matches a fresh one.
- **At rest the result does not depend on order or timing** (the bug of 11 Dec 2026: rings
  left uncut after a /reload until each left and rejoined its group): before, a shape told
  its group only at its fits, so a move under the fit's `move` yards (a mob drifting
  0.6 yard), two moves before a fit ran (fits cut short by the ray budget), going away and
  back, or a `zCut` or hole change that keeps the reach left its neighbours' cuts (and its
  own) made against where it had been, for good. Host tests: drifts, moves between fits,
  same-reach changes, 5 timings of the same pack giving the same files, 80 random
  histories each checked against a fresh cut of every shape.
- **Only the shapes a change can reach are marked**, tested against their mesh as fitted:
  the mover's area where it was and where it is (for a plain circle that only moved by
  `d`, only the band within `d` of its edge: deeper inside was hidden before and after);
  not a shape when that area lies in its empty middle (no triangle there; its fill counts
  only when the mover comes first); not a shape all inside a plain circle of its group
  that comes first (no hole, `los` or `zCut`): all hidden whatever the mover does.
- Nothing is done for a group whose shapes stand still. Without any merged shape the
  only new work is one test per frame (`g_group.list.empty()`), one per refit and one per
  removal.

## Measured on the host

`tests/test_shapemerge.exe bench [cap]`: 40 circles of 8 to 20 yards in a dense pack
in 30 x 30 yards (the tick replayed with the caps of `models.cpp`: fits, cuts, file builds;
ground rays from a function), 3 runs of 30 s at 60 fps, merged against the same shapes
unmerged:

| Case | Mean extra per frame | p99 extra | Files/s extra | Cuts alone/s (+ same) | Cut lag |
|---|---|---|---|---|---|
| Standing still | +0.002 ms | +0.001 ms | +0 | 0 | - |
| 8 walking, hills | +0.18 ms | +0.35 ms | +58.7 | 59.5 (+56.8) | 149 ms (p95 217) |
| 8 walking, flat | +0.19 ms | +0.53 ms | +72.7 | 59.5 (+56.8) | 149 ms (p95 217) |
| 8 running | +0.19 ms | +0.34 ms | +52.7 | 53.2 (+65.9) | 151 ms (p95 200) |
| 20 running | +0.18 ms | +0.34 ms | +33.7 | 47.6 (+59.9) | 125 ms (p95 167) |
| 8 walk 2 s, stop 2 s | +0.10 ms | +0.35 ms | +34.3 | 34.8 (+33.8) | 148 ms (p95 217) |
| 8 walking, rings without fill | +0.03 ms | +0.07 ms | +22.3 | 23.1 (+92.7) | 146 ms (p95 217) |

Before the narrow marks (11 Dec, every shape whose bounding circle met the mover's was
marked), the same bench gave 42.7 cuts alone/s (+75.7 found the same cut) and a lag of
250 ms (p95 317) for 8 walking, at +0.15 ms per frame: the cap of 2 cuts alone per frame
was spent on cuts that found nothing new. Now about half of those are not made (without
the cap, `bench 1000`: 207 same cuts/s down to 105 for 8 walking, 235 to 121 for 8
running, 278 to 170 without fill, the cuts that change something the same: 116-119/s),
so the freed budget cuts the neighbours that changed sooner: a lag of 125-151 ms instead
of 156-250, for 0.01-0.04 ms more per frame (the extra files: the union is fresher).

With the own queue (11 Dec, same bench, mean of 2 runs, extra per frame before -> after):
8 walking +0.177 -> +0.171 ms, 8 running +0.187 -> +0.178 ms, 20 running +0.175 ->
+0.191 ms, walk/stop +0.090 -> +0.090 ms, rings without fill +0.029 -> +0.028 ms; p99
+0.32-0.49 ms both; lag 139-160 ms (before 125-151).

One cut: ~0.027 ms (1,270 vertices on average: tests ~0.010, triangles ~0.015); with the
file build, a cut alone costs ~0.05 ms, and the cut adds ~0.045 ms to a fit. With a cap
of 1 cut alone per frame: +0.056-0.107 ms mean, lag 204-454 ms. Shapes without `merge`:
the same file bytes (hash of 400 fits with the base commit's `ringmodel.h` and this one)
and the same time within noise.

Not measured on the host: the game's cost for the extra model creations (each new file
is a new entity, counted in `modelCreate` and the frame counter `wuModels`). That is
checklist item 4.

## Lua API

```lua
-- a pack's aggro rings drawn as one
for i, guid in ipairs(pack) do
  ids[i] = DP_AttachGroundShape({ shape = "circle", radius = radii[i], fill = 0.15,
                                  r = 1, g = 0.2, b = 0.1, los = true, zCut = 3,
                                  merge = "aggro" }, guid)
end
```

- `merge = "<group>"`: a string or a number; any shape, with `DP_AttachGroundShape`,
  `DP_SpawnGroundShape` and `DP_UpdateGroundShape` (changing or removing the group cuts the
  old and new neighbours again). The group is not in the file name.
- `DP_GetModelStats()`: `mergeShapes` (merged shapes alive), `mergeCuts` (fits cut),
  `mergeRecuts` (cuts alone that made a new file), `mergeRecutsSame` (cuts alone that
  found the same cut), `mergeWaiting` (shapes waiting for a cut), `mergeMs` (time in cuts),
  `mergeWhole` (cuts not safe to draw, the shape drawn whole; expected 0), `mergeMarks`
  (shapes marked to be cut again), `mergeSettles` (shapes that told their group as they
  settled after a move too small or too quick for a fit to tell it), `mergeVersion` (2:
  cuts alone have their own queue, the 11 Dec fix; absent before).
- Check it exists: `DP_LineOfSight` exists since 1.1, as does `merge`; an older DLL
  ignores the field (each ring drawn whole).

## In-game checklist (needs the user: OctoWoW)

Not run yet. Helper (Lua 5.0: no `print`, no `select`):

```
/run P=function(...) local s="" for i=1,arg.n do s=s..tostring(arg[i]).." " end DEFAULT_CHAT_FRAME:AddMessage(s) end
```

1. **Union:** three rings around you, overlapping:
   `/run local x,y,z=DP_UnitWorldPosition("player") M={} for i=0,2 do M[i+1]=DP_SpawnGroundShape({shape="circle",radius=10,fill=0.2,r=1,g=0.2,b=0.1,merge="t"},x+i*8,y,z) end`
   One outer edge, no edges inside, the fill the same everywhere (no darker lens). Then
   without `merge` for comparison:
   `/run for _,id in ipairs(M) do DP_UpdateGroundShape(id,{shape="circle",radius=10,fill=0.2,r=1,g=0.2,b=0.1}) end`
   (the full circles come back), and back with `merge="t"` (merged again).
2. **Cone and circle, other groups:** `/run local x,y,z,f=DP_UnitWorldPosition("player") C=DP_SpawnGroundShape({shape="cone",radius=15,angle=90,fill=0.2,r=1,g=0.6,b=0,merge="t"},x,y,z,f)`:
   merged with the circles; with `merge="u"` through `DP_UpdateGroundShape`: drawn whole
   over them.
3. **Moving:** on a pack that patrols or with a follower (a pet): attach rings with
   `merge` to the pack's mobs (`DP_GetNearbyCreatures`) and watch them walk: the union
   follows with a lag of a few frames (a quarter of a second at most); no hole and no
   doubled edge staying longer than that. A ring removed (`DP_RemoveModel`) opens the
   others again at once (next frames).
4. **Cost** (the one the host cannot measure): in a dungeon with many mobs,
   `/run local t=DP_GetNearbyCreatures(60) IDS={} for i=1,math.min(40,table.getn(t)) do IDS[i]=DP_AttachGroundShape({shape="circle",radius=8+math.mod(i,13),fill=0.15,r=1,g=0.2,b=0.1,merge="m"},t[i]) end P(table.getn(IDS))`,
   wait, then
   `/run local s=DP_GetModelStats() P(s.mergeShapes,s.mergeCuts,s.mergeRecuts,s.mergeRecutsSame,s.mergeWaiting,s.mergeMs,s.maxUpdateMs)`
   and the frame counters `wuModels` and `groundFit` (`/dperf`), the same pull without
   `merge`: expected within 0.2 ms per frame of each other, no new spikes, `mergeWaiting`
   back to 0 within a second. Remove: `/run for _,id in ipairs(IDS) do DP_RemoveModel(id) end`.
5. **With `los` and `zCut`:** the same rings with `los=true, zCut=3` near pillars and
   stairs: a ring cut by a wall does not hide the others behind that wall; a part out of
   `zCut` does not hide the others there.
6. **A ring all inside another** (the 11 Dec crash): with the helper, a big and a small
   ring at the same spot, the small one spawned second:
   `/run local x,y,z=DP_UnitWorldPosition("player") B=DP_SpawnGroundShape({shape="circle",radius=20,fill=0.2,r=1,g=0.2,b=0.1,merge="t"},x,y,z) S=DP_SpawnGroundShape({shape="circle",radius=8,fill=0.2,r=1,g=0.2,b=0.1,merge="t"},x+2,y,z)`:
   no crash, only the big ring drawn; `/run DP_RemoveModel(B)` brings the small one back.
   Then a pack where DucielAggro draws rings inside others, and
   `/run P(DP_GetModelStats().mergeWhole)`: 0 expected.
7. **Nothing changed without `merge`:** DucielAggro as it is today draws the same rings.
8. **After a /reload** (the 11 Dec report): in Molten Core with a pack's rings merged
   (DucielAggro, `merge = "rings"`, without its leave and rejoin workaround), `/reload`:
   within a second the rings are merged, without any `DP_UpdateGroundShape`;
   `mergeWaiting` back to 0; a mob drifting a little and stopping leaves no doubled edge.
   `/run P(DP_GetModelStats().mergeVersion)`: 2. Garr's pack (22 rings) after a minute:
   `mergeWaiting` 0.

## Limits

- While a shape moves the union lags: its own ring follows it between refits (up to
  `move` yards, 1 by default) while the cut stays where it was made, and its neighbours
  are cut again a few frames later (125-150 ms in the bench). While a mob runs, its edges
  can show a yard inside a neighbour for that long. 150 ms after it stops, every cut is
  exact again.
- Each new cut is a new file and entity; files no longer used are kept for a while
  (10 s of grace) like the other draped files, so a moving pack makes more of them.
- In an overlap the fill colour is the oldest shape's; there is no edge along the inner
  boundary where a younger fill stops.
- A fade (`fillEnd`) is from each shape's point; with `fadeIn` (1.1) it is from the
  group's outline: [ground-shapes-fade.md](ground-shapes-fade.md).
- Groups are per addon; up to the 512 models of the DLL, as before.
