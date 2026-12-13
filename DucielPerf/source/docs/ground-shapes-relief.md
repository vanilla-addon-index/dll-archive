# Ground shapes on rocky ground: edges laid under each vertex (1.1)

Reported by DucielAggro on 11 Dec 2026: in Molten Core (bumpy rocks), parts of the edge of
ground shapes of 20-23 yards went under the ground (`fill` 0, so only the edge shows).
`onTop` is not an answer: the rings would show through walls and mobs.

## Why

A draped shape lies on a grid of ground samples (`ringmodel::sampleGround`, at most 33 x
33, `step` apart: about 1.4 yards for a ring of 20-23), its vertices at the grid's
bilinear height plus 0.2 yard (`DRAPE_LIFT`). A rock between two samples, higher than
0.2 yard above that bilinear surface, covers the edge.

## The fix (`DP_GetModelStats().drapeVersion` 2)

- The fill's vertices keep the grid's heights (a big shape's fill costs no more rays).
- Each edge-band vertex (`v[fillVerts..]`; every vertex of a shape without fill) casts
  one ray of its own (`drapeMeshEdges`, `edgeRay`) at the nearest point of a 0.25-yard
  world lattice (`EDGE_SNAP`, at most 0.18 yard from the vertex): the same points again
  for a shape fitted a little further or a fit cut short and made again next frame.
- The ray keeps the grid's rules: from `1.5 + 1.2 step` above the grid's height there
  down to `1 + step` below; a hit further away is a wall top or a drop and is ignored.
- The vertex is **raised** by (ray height - grid height) when that is over 0.05 yard
  (`EDGE_RAISE_MIN`), never lowered: flat ground and uniform slopes give exactly the old
  heights, so the same files (host test).
- Those rays have their own cache (`g_edge_ground`, off the grid's cells, so a new spot
  does not push the grid's cells out), the same ray budget (a fit cut short is made
  again next frame).
- **Only for a still shape.** A unit's ground shape fitted on the move uses the grid's
  heights only (fit key suffix `~`): a moving ring asks ~250 new edge rays per yard
  against ~20-60 for the grid. Once its unit has moved less than 0.1 yard for 250 ms
  (`EDGE_STILL_MOVE`, `EDGE_STILL_MS`) it is fitted again with its edges (the grid's rays
  from the cache). Shapes not attached (`DP_SpawnGroundShape`) always have them.
- Since `drapeVersion` 3 an attached shape's **first** fit is the grid's only too, even
  for a still unit: it leaves the flat shape sooner, and its edges come with the fit made
  250 ms later, after the first fits of the others (see below).

## First fits no longer starved (`drapeVersion` 3)

Reported by DucielAggro on 11 Dec 2026 with main 6286fdc and three game clients open: on
Garr's pack (22 rings of 22-23 yards, `fill` 0, `merge`), `groundShapes` 5 and 17 rings
drawn flat at the mob's height, under the rocks, for minutes (and never cut: a flat shape's
first fit cuts it). Over 5 minutes `groundRefits` 18, `groundFitsPending` 628,
`groundRaysRefused` 14069, `lastUpdateMs` 3.79; 22 specs forced to fit again: +0 fits in 5 s.

Why: the fits ran last in the world update, within its 3 ms from the update's start
(`REFIT_BUDGET_MS`). The work before them (each unit's position, entities, the merged
shapes' group) took about 3 ms there on most frames, so the fits hardly ever started; the
shapes waiting longest went first, flat or already fitted alike; and a first fit cast the
edges' rays too (~570 rays for a ring of 23 instead of ~270).

The fix (`src/modules/fitsched_core.h`, shared with the host test):

- The fits always have `GROUND_RAY_MS` (2 ms) from **their own start**; past it, more start
  only while the update is under its 3 ms. Their share of a frame is the same as before (the
  ray budget and one fit's own work); what changes is that the work before them no longer
  takes it away.
- **Shapes never fitted** (shown flat) go before the others (moved, turned, changed, edges
  due), the longest waiting first in each.
- An attached shape's first fit is **the grid's only** (fit key `~`); its edges come with
  the fit made once its unit has stood still 250 ms.
- A fit cut short by the ray budget 4 times in a row (`PENDING_TURNS`) goes behind the
  others waiting (its rays stay in the cache): one long fit cannot keep the others waiting.

`DP_GetModelStats`: `drapeVersion` 3, `groundShapesFlat` (ground shapes still shown flat),
`groundFitsYielded` (fits sent behind the others), `preFitMs` / `preFitMaxMs` (the update's
time before its fits on the last frame with fits waiting, and the worst).

Host test `testStarvedFits` (test_shapemerge, gsim with the frame's time simulated: the work
before the fits, 10 µs a ground ray cast, 0.2 ms a fit's own work, the ray caches and
budget as models.cpp's): 22 rings made in one frame, 8 on mobs walking at 1-1.5 yards/s
within 10 yards, 14 still 10-110 yards away, on hills.

| Work before the fits | Fitted at 1 s, before -> after | All fitted (frames at 60 fps) | Frame mean / worst, before -> after | Fits' share, worst | Rays |
|---|---|---|---|---|---|
| 3.0-3.8 ms | 0 -> 22 | never -> 27 (0.43 s) | 3.39 / 3.97 -> 3.73 / 5.98 ms | 0 -> 2.19 ms | 0 -> 8947 |
| 0.5-1.0 ms | 22 -> 22 | 60 -> 27 | 1.19 / 3.27 -> 1.13 / 3.19 ms | 2.14 -> 2.19 ms | 11248 -> 8947 |

With a heavy update the frame gains the fits' share (about 2 ms) while shapes wait for a
fit, as a light frame always had it; once all are fitted nothing changes. With a light
update the shapes are fitted twice as fast, with fewer rays (the edges cast once, at the
stop). After the walkers stop, all 22 have their edges and their group's cut.

## Spec field `lift` (optional)

Yards above the ground, 0.1-5, rounded to a tenth; 0 or absent: 0.2 (the old files, the
old path). Another value adds `_H<lift>` to the file name. `zCut` and the merged shapes'
cut measure from the ground, not from the lifted vertex. An older DLL ignores the field.

## Numbers (host, `rays.cpp` on a bumpy function)

| Shape | First fit: grid + edge rays | Per 1-yard move (cached grid), grid + edge |
|---|---|---|
| ring 23, no fill | 273 + 294 (269 unique points) | 57 + 251 (not cast: on the move) |
| ring 23, fill 0.2 | 854 + 294 | 22 + 251 (not cast) |
| cone 20/90, fill | 235 + 168 | 17 + 149 (not cast) |

So: about +270 rays on the first fit of a ring, 0 more on the move, one more fit at each
stop (~294 edge rays, the grid from the cache). The ray budget per frame is unchanged.

Host test `checkBumpyEdges` (test_ringmodel): a rolling floor with 400 random bumps
(0.3-1.1 yard high, sides at most ~40 degrees), the true ground sampled every 0.1 yard:

| Case | Edge vertices under the ground (+0.02), before -> after | Edge sides under it, before -> after |
|---|---|---|
| ring 23, no fill | 17 -> 0 (worst 0.24 yard) | 6.2% -> 1.6% |
| ring 23, fill 0.2 | 14 -> 0 (worst 0.28) | 4.8% -> 0.7% |
| ring 20, no fill | 6 -> 0 (worst 0.12) | 2.3% -> 0.0% |
| dashed 21 | 17 -> 0 | 5.1% -> 0.8% |

## Limits

- Every edge vertex is above the ground; between two vertices (0.3-0.7 yard apart) a
  sharp point of rock can still cross a side (0-1.6% of the edge's length in the test).
- A moving unit's shape has the old heights until its unit stands still for 250 ms.
- A fill's inside keeps the grid's heights (rocks may still show through a filled disc).

## In-game checklist (needs the user)

1. `/run P(DP_GetModelStats().drapeVersion)`: 3 (2: before the first fits' fix).
2. Molten Core, Garr's pack (still rings of 20-23 yards, `fill` 0): no edge part under
   the rocks a moment after the pack stands still; flat ground: rings do not float.
3. `groundEdgeRaysCast` grows at each stop, not while walking; `groundRaysRefused` stays
   as before.
4. A spec with `lift = 0.5`: the ring sits higher; `lift` absent: same as before.
5. Garr's pack, three clients open: within a second or so of the pack's rings appearing,
   `/run local s=DP_GetModelStats() P(s.groundShapesFlat, s.groundShapes, s.models, s.preFitMs, s.lastUpdateMs, s.maxUpdateMs, s.groundFitsYielded)`
   gives `groundShapesFlat` 0 and `groundShapes` about `models` (22); `preFitMs` shows the
   update's time before its fits (about 3 ms or more confirms the diagnosis);
   `maxUpdateMs` no more than about `preFitMaxMs` + 3 ms.
