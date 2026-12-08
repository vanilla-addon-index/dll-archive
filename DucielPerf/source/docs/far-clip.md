# Long far clip: cheaper map chunk pass (0.9.23)

Two settings, both default off, both live (Performance tab, `/dperf`):
`wmosort` ("Sort city buildings once per frame") and `chunkthrottle`
("Update far map chunks less often"). Code: `src/modules/perf_mapchunks.cpp`,
rules in `src/modules/mapchunks_core.h`, test `tests/test_mapchunks.cpp`.

## Why

At far clip 2200 the map update `wmPass3` (0x6984F0) cost 3.74 ms a frame in
the Stormwind Trade District, against 0.89 ms at far clip 1000
(world-render-analysis.md, 0.9.20 runs). It updates every map chunk of the
square around the camera, 139 x 139 = 19,321 chunks at 2200, through
0x6C1F70 -> 0x6AFAD0, whether the chunk can be seen or not. Per frame there
(`wr_deep` counts): 19,321 chunk updates, 9,292 of them inside the frustum's
bounding box (depth-sorted), and 58,703 WMO moves (0x6816F0).

## What 0x6AFAD0 does per chunk

1. Distance to the camera plane `+0x78`, LOD `+0xB8`.
2. Unseen timers: `+0xAC` and four liquid layer timers `+0x30` grow by the
   frame time `[0xC62510]`; past 1 s / 5 s the chunk's detail doodads, buffers
   and liquid data are released (0x6B2900 / 0x6B28E0 / 0x6B2030, 0x6AE9A0,
   0x68CD50; none of them reads `[0xC62510]`).
3. Only when the chunk's box (`+0x44` min, `+0x50` max) overlaps the
   frustum's bounding box (0xC7CB5C min, 0xC7CB68 max, set by the camera update
   before the map update): depth bucket of the chunk (0x6818B0), then 0x6816F0
   for each WMO it references (`+0xE4`), and its liquid layers' buckets when
   their box overlaps the frustum box (liquid layers lie inside the chunk's
   cell).

0x6AFAD0, 0x6816F0 and 0x6984F0 each have one caller (0x6C1FDF, 0x6AFCE7,
0x6983E4).

## wmosort: replay each WMO's last move

0x6816F0 computes the bucket from the WMO's own position and the camera
(`+0x5C..+0x68`, the camera plane at 0xC7CFB8): the same for every chunk that
references it. It unlinks the WMO and links it at the bucket's tail
(`[bucket + 0x1C]`), or returns at once when the bucket number is 32 or more.
So the bucket lists after the pass are the WMOs in the order of their last
move. During wmPass3 the moves are recorded instead; when the pass returns,
each WMO's last move is replayed once, in that order: the same lists. If the
buffer (65,536 moves) fills, it replays and goes on, which still gives the
same lists. A WMO recorded from a chunk that stays loaded cannot be freed
during the pass: the client itself dereferences it from that chunk on the next
frame.

## chunkthrottle: far chunks every 4th frame

A chunk whose X/Y footprint misses the frustum's bounding box (2-yard margin;
Z is ignored, so the test only ever keeps more chunks) never reaches step 3:
its update only refreshes distance / LOD and ages its timers. Such a chunk is
updated on one frame out of 4 (by its grid index `+0x8C` / `+0x90`, so
neighbours alternate), with `[0xC62510]` temporarily set to the sum of the
last 4 frame times so its timers age as before. A chunk that touches the box
is updated every frame. Effects: the distance / LOD of chunks outside the
view box are up to 3 frames old (they are not drawn), and their resources are
released up to 3 frames later.

## Expected gain (not measured yet)

At 2200 in Stormwind: ~10,000 of the 19,321 chunks are outside the frustum
box, so `chunkthrottle` skips ~7,500 chunk updates a frame; `wmosort` turns
58,703 WMO moves into one per WMO (a few hundred). Rough guess: 1-2.5 ms of
the 3.74 ms `wmPass3`. The rest of the far clip's cost (drawing far terrain,
`wrWorldPrep`, doodads) is not touched.

## In-game test

Far clip 2200 for the test (`/console farclip 2200`), same Stormwind spot as
2026-11-20 (Trade District, x -8846, y 647), camera still:

1. `/dperf wr 5` with both off (baseline).
2. Switch on `wmosort`, `/dperf wr 5`.
3. Switch on `chunkthrottle` too, `/dperf wr 5`.
4. Walk / fly around the city and turn the camera quickly: no missing or
   flickering buildings, terrain or water, nothing popping in.
5. `/dperf status`: the map chunk lines count placements merged and chunks
   skipped.
6. `/console farclip 1000` to go back.

Reports go to `Logs\ducielperf_reports.log`; compare `wmPass3` between runs.

## chunkcull: only the chunks in view (0.9.65)

Setting `chunkcull` (default on since 0.9.65, live; Performance tab, or
`/script DucielPerf_SetSetting("chunkcull", 1)`), check
mode `chunkcull_verify` (default off, live), `chunkcull_stamp` (cfg only,
default 1). Code: `src/modules/perf_mapchunks.cpp`, rules in
`src/modules/chunkcull_core.h`, test `tests/test_chunkcull.cpp`. While on it
takes the place of `chunkthrottle` (the throttle's path is not used in a
culled pass) and works with or without `wmosort`.

Goal: far clip 2200 for about the `wmPass3` cost of far clip 1000 (3.74 ms
-> ~0.9 ms in the Trade District). Not measured in game yet.

### 0x6AFAD0 read in full: render work and lifetime work

0x6AFAD0 (0x6AFAD0..0x6AFDF2, `__thiscall(chunk)`), in order:

| # | Code | What | Kind |
|---|---|---|---|
| 1 | 0x6AFAD6 | `+0x78` = camera plane (0xC7BCB0..0xC7BCBC) . chunk centre `+0x5C` - radius `+0x68` | render |
| 2 | 0x6AFB06 | LOD `+0xB8` = [0x867964], or [0x867968] when `[0xC7B2A4] & 4` and `+0x78` < [0x867960] | render |
| 3 | 0x6AFB36 | `+0xAC += [0xC62510]`; past [0x80A1E8] (5 s) its buffer list `+0x14C` goes to the release queue (0x6AE9A0) | lifetime |
| 4 | 0x6AFB70 | detail doodads `+0xC0`: past [0x7FF9D8] (1 s) 0x6B2900 / 0x6B28E0, past 5 s freed (0x6B2030) and `+0xC0` = 0 | lifetime |
| 5 | 0x6AFBC9 | 4 liquid layers `+0x118..+0x124`: `layer+0x30 += [0xC62510]`, past 5 s released (0x68CD50) | lifetime |
| 6 | 0x6AFC1B | chunk box (`+0x44` min, `+0x50` max) meets the frustum box (0xC7CB5C..0xC7CB70, X, Y and Z): depth bucket of the chunk (0x6818B0, at centre `+0x6C` + offset table [0xC7F294]), then each WMO reference (`+0xE4`, link `+0xDC`, WMO `[ref+4]`, flag `[wmo+0xC]` bit 7 and `[wmo+0x88]` or `[wmo+0x174]`): 0x6816F0 | render |
| 7 | 0x6AFCF9 | each liquid layer, for every chunk (not only those in the box): layer box (0x68DF40); if it meets the frustum box, its bucket (0x681970) | render |

None of the lifetime steps reads what the render steps write, and the render
steps read neither the timers nor `+0xC0` / `+0x14C`. The release functions
read neither the frame time nor the frustum box.

The buckets are intrusive lists (0x6818B0 / 0x6816F0 unlink and link at the
tail). After drawing, the opaque pass 0x681070 calls **0x680390(0xC7BD40),
which unlinks every entry of all 32 buckets**: a chunk or WMO that is not put
into a bucket in a frame is not drawn in that frame. The draw (0x682FA0 per
view, over the 32 buckets) culls again: chunks in 0x6856C0 against the view's
frustum (0x682F40 / 0x686180 on the chunk box `+0x44`), WMO groups in
0x683BF0, doodads in 0x683340 / 0x683700. So step 6 only collects candidates;
the draw decides.

The frustum: the camera update 0x680BC0 (only caller 0x66FE6A, in wuMap,
before the map update) writes the 8 corners to 0xC7BCD8 (0x5C43B0), and the
frustum box 0xC7CB5C is the bounding box of those 8 points (0x7C1450 at
0x680E4B). The render does not recompute them (0x682910 only resets the view
list).

### What chunkcull does

- **Footprint.** At the start of each pass: the 8 corners projected on the
  ground plane, their convex hull, grown by 8 yards. A chunk whose X/Y cell
  (box `+0x44` / `+0x50`, X and Y only) misses that polygon gets no render
  work. Every point of the frustum projects into the polygon whatever its
  height, so such a chunk's box misses the frustum and the draw would have
  dropped it.
- **Lifetime sweep.** A chunk outside the footprint is updated when due (8
  passes since its last update), with the frustum box emptied for that call
  (min +1e30, max -1e30: steps 6 and 7 find nothing) and `[0xC62510]` set to
  the exact time since its last update. A chunk in view is updated every
  pass, also with the exact time since its last update (one frame, or more
  right after it comes into view). The time comes from a per-cell table (grid
  index mod 256: the chunk's address and pass number) and a ring of
  cumulative frame times; another address in the cell, or a gap of 2K passes
  or more, counts as a new chunk and ages by one frame.
- **Tiles.** 0x6C1F70 (walk one ADT tile's chunks) is detoured too. A tile
  whose whole square misses the footprint is not walked, except on its turn
  (`(x + 3y) % 8`, neighbours on different frames), when every chunk in it gets
  its lifetime update. The tile's square comes from its grid index (`+0x88`,
  `+0x8C`), the index -> ground mapping learned from the chunks' own boxes (4
  possible layouts per axis; each chunk eliminates those it contradicts) and
  checked on every chunk visited afterwards, with "chunk index >> 4 = its
  tile's index". Any contradiction stops tile skipping for good (logged);
  chunk culling goes on. Tiles left unwalked also free their chunks that left
  the chunk rectangle on their turn instead of at once (up to 7 frames later).
- **WMO stamp.** In a culled pass, 0x6816F0 runs for the first reference of
  each WMO only; repeats return at once (4096-slot table, a generation per
  pass; past 2048 WMOs every later move goes through, as in the client).
  `chunkcull_stamp 0` keeps every move (then `wmosort` still applies).
- Off for a pass (`cullOff` count) when the corners are not finite or the
  chunk rectangle is wider than 250 chunks (far clip above ~4100): the
  client's own pass runs.

### Visual risks and how each was ruled out

1. **A visible chunk misses its bucket (hole in the terrain).** Only if it is
   culled while part of its box is inside the frustum. Ruled out by geometry:
   the hull of the projected corners contains the projection of every point
   of the frustum (a convex polyhedron is the hull of its vertices), plus 8
   yards. `test_chunkcull` samples 1.2 million points inside 400 random
   frusta (any yaw, pitch up to 86 degrees either way, far 2200) and checks
   that each point's chunk is kept. The remaining assumption, that the corners
   are this frame's frustum, holds by construction (same function, same frame
   as the box the client tests with, which is made from them), and
   `chunkcull_verify` checks every pass that the box is exactly the corners'
   box (`cornerMismatch`).
2. **A visible building misses its bucket.** A WMO is bucketed through the
   chunks that reference it, and with the cull only chunks in view do. A WMO
   whose visible part lies over a chunk in view is referenced by that chunk if
   the ADT references follow the WMO's extent (MCRF: every chunk its box
   overlaps; that is why a Stormwind WMO shows up hundreds of times a frame).
   This cannot be proven from the code, so `chunkcull_verify` checks it in
   game: each WMO that a culled chunk inside the old frustum box would have
   moved, and that no chunk in view moved, is tested with its bounding sphere
   (`+0x5C`, `+0x68`: what 0x6816F0 reads) against the footprint. A hit is
   counted (`wmoMissed`) and the first 8 are logged with their position. Tiles
   skipped whole are not checked (their chunks are not visited); a tile is
   only skipped when its whole square misses the footprint.
3. **Water missing.** Liquid layers lie inside their chunk's cell (0x68DF40
   builds the layer box from the chunk's liquid vertices), so a culled chunk's
   water is outside the footprint too. Not checked by verify; the in-game walk
   along the canals covers it.
4. **Popping when turning.** A chunk that comes into view is updated in that
   same pass, before the draw, with fresh distance and LOD, so it is drawn in
   the right bucket at the right LOD on its first visible frame. Resources:
   its unseen timer has aged by exactly the real time (no early release from
   counting frames twice, unlike `chunkthrottle`'s sum of the last 4 frames),
   and releases come at most 2K-1 = 15 frames late. A chunk out of view was
   not drawn before either (the draw culled it), so its timer was running in
   the client too: what is released and reloaded when you turn around is the
   same as without the cull.
5. **Order inside a depth bucket (stamp).** The client leaves each WMO where
   its *last* move put it; the stamp keeps the *first*. Same bucket (it only
   depends on the WMO and the camera), different order inside a 33-yard
   slice. Opaque WMOs: no difference (depth buffer). Two transparent WMO
   batches in the same slice overlapping on screen could blend in the other
   order; the client's own order is not by depth either (it follows the
   chunk walk). If it ever shows, `chunkcull_stamp 0` with `wmosort 1` gives
   the client's exact order.
6. **Stale distance / LOD of chunks out of view** (up to 15 frames). They are
   not drawn, and the draw recomputes distances for doodads itself (0x683340
   / 0x683700). Whether streaming or doodad loading reads a chunk's `+0x78`
   for priorities was not checked; it would only change load order.

### First in-game run (2026-11-27) and what it changed

Trade District, far clip 2200. The cfg also had `wmosort 1` and
`chunkthrottle 1`, so the "baseline" was already those two:

| | wmPass3 | wuMap |
|---|---|---|
| far clip 1000 | 0.37 ms | 0.47 ms |
| 2200, wmosort + chunkthrottle | 2.60 ms | 2.85 ms |
| 2200, + chunkcull (first build) | 2.15 ms | 2.38 ms |

chunkcull per pass: 9,709 chunks visited (of 19,321), 5,622 in view, 1,709
lifetime, 2,378 skipped; tiles 33 walked, 7.1 swept, 49.9 skipped; object
moves 34,703 kept, 3,023 dropped. Raw: `Logs\ducielperf_reports.log`.

Two findings:

1. **The objects of `+0xE4` are not a few hundred WMOs.** The draw side of
   that bucket list (0x683700) tests each one with its sphere (`+0x5C`,
   `+0x68`, 0x682EF0 / 0x686000) and links it into the M2 scene (0x710B90):
   they are mostly doodads, several thousand distinct ones a frame. The 4,096-
   slot stamp table filled at 2,048 and let every later move through ("kept"
   34,703). Now 65,536 slots (static, 512 KB per table), hash on the high bits.
2. **The check found real misses at the edges** (371,416 over 6,221 frames,
   about 60 a frame, of 11.8 million checked; radii 25-65 in the log). An
   object stands in one chunk but its sphere can reach 25-65 yards further;
   when that chunk is just outside the footprint, the client buckets the object
   through it and the first build did not. Fix: an **edge band** around the
   footprint as wide as the largest object radius seen so far (moved objects'
   `+0x68`, at least 64, at most 256 yards, plus the 8-yard margin). For a
   culled chunk in the band, its object list is walked (read only, the same
   filter as 0x6AFCAB) and every object whose disc reaches the footprint is
   moved (through the stamp). Tiles are only skipped when they miss the band.
   `test_chunkcull` adds 1.2 million objects reaching into random frusta
   (radius up to 56, band 64): each one's chunk is in view or in the band and
   its disc is kept.

The check itself is tighter now: the object's disc (not the square around
it) against the bare ground polygon (no margin), and it reports the largest
radius missed (`missedMaxR`), so a miss beyond the band shows how wide it
must be. Still a superset of the draw (the polygon ignores height), so a
count above 0 is worth a look but not proof of a visible gap.

### Second run (2026-11-27): 0 missed, then the depth cut

Same spot, far clip 2200, the new build (64k stamp, edge band):

| | wmPass3 | wuMap | worldRender | fps |
|---|---|---|---|---|
| stock | 2.94 ms | 3.17 ms | 8.98 ms | 74.1 |
| chunkcull | 1.87 ms | 2.09 ms | 7.68 ms | 80.8 |

Per pass: 8,991 chunks visited, 4,957 in view, 1,798 lifetime, 2,236
skipped; tiles 32 walked, 7.2 swept, 50.8 skipped; object moves 18,573 kept,
26,574 dropped; edge band 83 yards, 583 chunks, 28.9 objects. Check over
5,521 frames: 0 objects missing of 25.7 million checked, 0 view box
mismatches.

**The buckets end at 1,067 yards.** 0x6818B0 / 0x6816F0 / 0x681970 compute
the bucket as round(depth x 0.03 (0x810174) - 0.5 (0x86861C)) and return
without linking at 32 or more. The depth is taken along 0xC7CFB8: the
camera's forward direction made horizontal and unit length (z = 0 from
0x7FFD74, set at 0x680D22), d = -n . camera position. So a chunk whose point
lies 1,066.7 yards or more ahead of the camera along the ground, or an object
whose depth minus radius does, is never put into a bucket and never drawn
through them, whatever the far clip. Half of the 4,957 "in view" chunks at
2200 are beyond it.

**Depth cut** (`chunkcull_depth`, cfg, default 1): the footprint (and the
band) also gets that half-plane as one more edge, plus the same margins. An
extra separating axis keeps the test conservative. `test_chunkcull` checks
that every point of every chunk the cut drops has client bucket 32 or more.
In game, `chunkcull_verify` now checks it exactly: for each chunk inside the
old frustum box that only the cut dropped, it computes the point the client
uses (0x6AFC6C: centre `+0x6C` plus the chunk's offset `+0x83C + 12 x
[0x86B580 + 4 x [0xC7F294]]`) and the client's bucket; any bucket under 32 is
counted ("chunks cut by depth that the game would draw") and logged. The
object check uses the uncut polygon plus the client's own depth rule (depth
of `+0x5C` minus `+0x68`), so it does not depend on the cut either.

What this says about the far clip, from the code (to be confirmed by
eye): beyond ~1,067 yards straight ahead nothing is drawn through these
buckets, so far clip 2200 shows more than 1000 only towards the sides of the
view (where the frustum reaches further at the same forward depth) and in
whatever is drawn outside the buckets (sky, distant fog). A screenshot pair
at 1100 and 2200 from the same spot would settle it.

### Third run (2026-11-27): depth cut checked, band reach cache

Check over 3,780 frames with the depth cut: 0 objects missing of 23.7
million checked, 0 chunks cut by depth that the client would bucket, 0 view
box mismatches. Timing (same spot, m2animlod now also on): `wmPass3` 1.81 ms;
object moves 8,982 kept / 12,227 dropped (half of the previous run: the cut
works on objects), but 5,912 chunks in view (camera direction not recorded,
so not comparable) and the edge band at 227 yards after one object of radius
~219: 2,368 chunks a frame had their object lists walked.

Changes:
- **Reach cache:** per chunk (cell mod 256 + address), the largest reach of
  its objects beyond its cell (radius + centre's distance to the cell),
  measured when its list is walked and trusted for fewer than K passes. A band
  chunk whose cell, grown by that reach, misses the footprint is not walked
  ("cached"). `test_chunkcull`: for objects reaching into random frusta and a
  referencing cell up to 2 chunks away, the cell grown by the reach always
  meets the footprint.
- `chunkcull_depth` is a live setting (Diagnostics tab, with `chunkcull_verify`), and the wr line
  shows whether the cut was on and how many chunks it dropped, for an A/B at
  the same camera.

### Fourth step (2026-11-27): the camera looks down; 3D test

The depth cut dropped nothing in the A/B. The diagnostic log (plane, camera,
corners) showed why: the plane is as read (horizontal unit forward, z = 0),
but the camera sits 58 yards above the character (z 152.6 vs 94.3) and looks
almost straight down. The four far corners lie ~2,200 yards *below* it (z
about -2,050), spread around it, so no corner is more than 1,008 yards ahead:
nothing for the cut to remove. The cut stays, for level cameras.

The same view explains the small gain: flattened on the ground, a frustum
looking down at far clip 2200 is a square ~2,000 yards across (~6,000
chunks), while at ground level, 58 yards down, it covers about +-70 x +-40
yards. The game's draw rejects nearly all of them every frame.

**3D test** (`chunkcull_3d`, Diagnostics tab, default on, live):

- Planes from the same 8 corners (`Frustum3`): far plane and four sides
  (near i, far i, far i+1); the near plane only when the near corners are
  spread (here they are the camera). Unit normals, oriented with the corners'
  centroid inside; build() refuses the corners unless all 8 lie inside every
  plane (another corner order fails), and then nothing is culled in 3D.
- A chunk in the footprint whose 3D box is wholly outside one plane by 4
  yards gets no render work. Box: the union of `+0x44..+0x50` (what 0x6AFAD0
  tests) and `+0x94..+0xA8` (what the chunk draw tests).
- Not for chunks with liquid (`+0x118..+0x124`): their layers' surface can
  lie far above the terrain box.
- Its objects still go to their bucket when their sphere reaches the
  footprint and is not outside a plane (same walk as the edge band, through
  the reach cache, whose reach now includes height).
- `test_chunkcull`: no point, box or sphere through a point of 400 random
  frusta (any pitch) is ever outside (0.01 yd tolerance: float rounding on the
  faces is ~0.001 yd at these coordinates); a box grown by its objects' reach
  never is; the wrong corner order is refused; camera 58 yards up looking
  down at far 2200: 12,986 ground chunks in 2D, **30 in 3D**.

The draw, read for this: the chunk list a bucket gets from 0x6818B0 (bucket
+0xC, link `+0xD4`) is drawn by 0x683BF0, whose frustum test is 0x682F40 on
the chunk's `+0x94` box (call at 0x683C3C); the object list from 0x6816F0
(bucket +0x18) is drawn by 0x683700, frustum test 0x682EF0 on the object's
sphere (`+0x5C`, `+0x68`; call at 0x6837AE), linking it into the M2 scene
(0x710B90). 0x686180 / 0x686000, called after them, are not frustum tests:
they project into a 320-column screen buffer (0xC7B700), an occlusion test
active with `[0xC7B2A4] & 0x20`.

**Check (dry run against the game's draw).** With `chunkcull_verify`, the 3D
cull only records: chunks it would skip still get their update (their own
object moves are not counted as kept), and the objects it would or would not
move are recorded. The two draw call sites above are redirected (call-site
patch, chained when another DLL got there first) to wrappers that call the
game's test and, when it says "in the frustum", count a recorded chunk or a
recorded-but-not-kept object as **drawn although the 3D cull would skip it**.
This compares against the game's own frustum decision, not against my
geometry.

**Test 1 of the 3D build** (2026-11-27 11:11, same spot): `wmPass3` 2.29 ms; in view 1,875 chunks (3,146 culled in 3D, 3,983 dropped by the depth cut), but 11,922 chunks visited (44 tiles walked: tiles were chosen in 2D with a 256-yard band), 7,862 of them only to be skipped. **Tile-level 3D:** each tile keeps the height range of its chunks' boxes and whether one has liquid (measured when walked, at most once per K passes; trusted under 2K, and a skipped tile is swept every K). A tile whose square, grown by the band on every side including height, is outside one plane is not walked (never with liquid). Dry run: such tiles are still walked, and all their chunks and objects are recorded as skipped. A chunk streamed into a skipped tile waits for the tile's sweep (at most K frames). The grid check runs on 1 chunk in 8 once learned, and the depth cut's count on 1 pass in 16 outside check mode.

**Test 2 of the 3D build** (11:17-11:19, same spot): 3D on 1.73 ms, 3D off 2.35 ms (A/B at the same camera; stock 2.94), 106 vs 96 fps; two dry runs (4.2 / 4.4 ms, the check's own cost) logged no chunk or object drawn that the cull would skip. Only 3 tiles were skipped in 3D: the global band (256 yards, set by one object of radius ~219) grew every tile by 256 yards in all directions. **Per-tile reach:** a tile now also keeps the largest reach of its chunks' objects (each chunk's from the reach cache, or a read-only walk of its list when not fresh) and the XY bounds of its chunks' boxes; the tile tests (2D and 3D) and the chunk band inside the tile use that reach (at least 64 yards) instead of the global band, which stays for tiles not yet measured.

**Test 3** (11:27, same spot): per-tile reach in; 3D on 1.75 ms vs off 2.44 ms; dry-run check over 3,096 frames: 0 of 643 drawn chunks would have been skipped, but 0 objects were seen drawn at all. Objects are also drawn through each drawn chunk's reference list (0x6838F0, called from 0x685FC1, frustum test at 0x6839A5), and whichever path sees an object first in a frame clears its `+0x94` (frame stamp 0xC7B2C8, incremented in wuMap at 0x66FDFC); in a dry run every chunk is drawn, so all objects went that way. The check now also hooks 0x6839A5. Visited chunks only fell to 10,451 (2 tiles outside): tiles with liquid were never skipped. **Liquid in the box instead:** 0x68DF40 gives a layer the chunk's `+0x44` box with z from `[layer+4]` to `[layer+8]`; those heights now widen the chunk's 3D box (and so the tile's range), and chunks / tiles with water are tested like the others.

**Test 4** (11:34, same spot; depth cut was off in these two runs): 3D on **0.88 ms** wmPass3 (116 fps; 4,880 chunks visited, 24 in view, 30 tiles skipped in 3D) vs 3D off 2.27 ms (94 fps; 10,227 visited, 4,337 in view). Stock at this spot was 2.94 ms; far clip 1000, 0.37 ms. Dry-run check (1,967 frames): 80,348 objects drawn, 0 that the cull would skip. But 0 chunks reached the hook at 0x683C3C (0.2 a frame in the run before): 0x683BF0 is not the everyday terrain path. **Chunk check made path-independent:** at the end of each dry-run frame (SceneEnd), every chunk the cull would skip is tested with the game's own box test 0x686940 against the game's main-view frustum 0xC7D308, on each box it can be drawn by (`+0x44`, `+0x94`, and `+0x44` with its liquid heights); a sample of 1 in 4 kept chunks is tested the same way, and most of those must come out inside, or the frustum read at that time is not the real one.

**Final check** (11:39, same spot, 2,718 dry-run frames, camera turned down / level / sky / over the canals): 0 of 624 chunks and 0 of 143,345 objects drawn that the cull would skip; game's frustum: 0 of ~2.9 million skipped-chunk box tests inside (no log line), sample of kept chunks ~274,600 of ~281,700 inside (97.5%: the frustum read at SceneEnd is the real one). Not yet tried with a level over-the-shoulder camera as the usual view, nor outside Stormwind.

### Counters

`/dperf status`: "Map chunks in view only" (per pass since start) and, with
`chunkcull_verify`, the check line. `/dperf wr N` adds the same counts over
its window: chunks visited (= `wmChunks` calls), in view, lifetime, skipped,
new; tiles walked / swept / skipped; WMO moves kept / dropped; check results.
Lua: `DucielPerf_GetMapChunkStats` (fields listed in the source header). With
`wr_deep`, `wmChunks` counts chunks visited and `wmChunkWmo` every reference
of the chunks in view, kept or dropped (its site 0x6AFCE7 is in front of the
stamp).

### Expected (not measured)

Level camera, far clip 2200: 26% of the 139 x 139 square in view (test
figure, 100-degree horizontal FOV): ~5,000 chunks with the full update; ~30%
of the ~80 tiles walked and 1 in 8 of the others swept: ~9,000 chunks visited
instead of 19,321, ~2,000 lifetime updates; WMO references only from the
~5,000 chunks in view, each repeat a table lookup instead of an unlink and
link. Rough guess: `wmPass3` 3.74 -> 1.0-1.5 ms. Looking down or at the sky,
much less.

### In-game test

Same spot as before (Trade District, x -8846, y 647), `/console farclip
2200`, camera still:

1. Everything off: `/dperf wr 5` (baseline).
2. Performance tab: "Update only the map chunks in view" on (or
   `/script DucielPerf_SetSetting("chunkcull", 1)`), wait a second (the tile grid is learned in the
   first frames; the log says "grid learned"), `/dperf wr 5`. Compare
   `wmPass3`, also with the far clip 1000 run.
3. "Check the map chunk cull" on (`chunkcull_verify`), turn slowly through 360 degrees, look up
   and down, then `/dperf status`: the check line must say 0 buildings
   missing a slot and 0 view box mismatches. Switch the check off again.
4. Fly / walk around the city and along the canals, turn the camera fast: no
   missing or flickering terrain, buildings or water, nothing popping in.
5. Logs: `Logs\ducielperf.log` (chunkcull lines), `Logs\ducielperf_reports.log`.
