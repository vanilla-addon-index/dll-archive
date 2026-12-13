# Ground shapes: the fade from the contour, a halo (`fadeIn`, 1.1)

For DucielAggro's halos on aggro rings: a glow along the edge, the inside almost
transparent. The fade of 0.9.63 (`fill` at the shape's point to `fillEnd` at its radius)
draws that on a lone full circle, but not after a cut:

- with `merge`, an overlap is filled by the oldest shape there, with its own fade from its
  point: a red ring's band inside a pale ring is drawn pale, and each fade stops at the
  hidden edges of the others (ghost arcs, a mosaic of bands);
- a line of sight wall, a `zCut`, a donut's hole or a cone's sides end the shape where its
  fade from the point is not at `fillEnd`.

With `fadeIn = <yards>` (and `fillEnd`), the fade is measured from the shape's final
contour instead: `fillEnd` on it, down to `fill` (usually 0) `fadeIn` yards inside.

Code: `src/modules/ringmodel.h` (`ShapeSpec::fadeIn`, `hasFadeIn`, `contourDepth`,
`fadeAlpha`, `addFadeInFill`, the extra rows of `buildShape`), `src/modules/shapemerge_core.h`
(`depth`, `fadeFill`, `applySafe`), `src/modules/shapemerge_group.h` (`markNear`),
`src/modules/shapepath_core.h` (`_F`), `src/modules/models.cpp` (`readSpec`, `fitShape`,
`recut`, `DP_GetModelStats`). Host tests: `tests/test_shapemerge.cpp` (`testFade*`, the
random histories with halos, the bench's halo cases), `tests/test_ringmodel.cpp`.

## Rule

- **Depth inside the contour** (`contourDepth`, shape space): a rect, the distance to its
  nearest side; a circle or cone, the outer radius (or the line of sight outline's radius
  in that direction) minus the distance to the point, the distance to the hole (donut), the
  distance to a cone's nearest side. The alpha is
  `fillEnd + (fill - fillEnd) * min(depth / fadeIn, 1)`.
- **Alone**, that depth is the shape's own: a band along the outer edge, the hole's edge,
  a cone's sides and the line of sight walls. The fill's rows get two more lines (the
  band's inner end, `fadeIn` inside the edge and outside the hole), and the parts deeper
  than `fadeIn` with `fill` 0 are left out (fewer triangles than a plain fill).
- **Merged** (`merge`), after the cut: at each fill vertex the depth inside the union of
  the group, the largest depth inside the shapes there (itself and its neighbours as
  drawn: kind, facing, line of sight outline, `zCut`). That depth is one function over the
  group, continuous across a hidden edge: no jump of the alpha there, no ghost arc. Each
  piece of the union's edge carries the band of the shape that owns that piece: its colour.
  The fill keeps its order (the older shape fills an overlap), so close to the two points
  where two outlines cross, the band of the newer shape's edge is drawn in the older one's
  colour for a yard or two (see Limits).
- The fill's triangles are cut finer where the depth is not straight between their corners
  (where the shape the point is deepest in changes, where the band ends): a side whose
  middle is more than 0.02 off its true alpha is halved, up to 3 times (sides of at least
  0.15 yard); a triangle whose corners are deepest in different shapes is cut at its centre
  when that is off. The triangles left with nothing to see are dropped (always one, of no
  area, when nothing is left: `fileSafe`).
- `fadeIn` needs `fillEnd` (alone it is dropped), 0.1 to 100 yards, to 0.1 yard; it adds
  `_F<yards>` to the file name after `_E`. Not with stripes (their alpha is their own).
- An older DLL ignores the field: the fade from the point, as before. Without `fadeIn`,
  nothing changes: the same file names and the same files, byte for byte (host check on
  400 specs: flat, draped, cut, and the cut's hash).

## When a neighbour changes

A merged shape with a halo is cut again (a new file when its alphas change, to 1/1024)
when a neighbour moves within `fadeIn` of its edge band, not only across its outline:
`markNear` widens the unchanged middle it skips by `fadeIn`, and a newer neighbour all
inside a halo without edge triangles still marks it (its band follows the union). A small
shape all inside a bigger one never changes the bigger one's alpha (the union's outline
is the same there).

## Measured on the host

- Alone, over a grid of points (0.21 yard): the alpha drawn within 0.1 of the formula on a
  circle, a donut, a cone (90 degrees), a half disc and a rect (0.06), a line of sight wall
  (0.04); no fill deeper than `fadeIn` + one sample step.
- Merged (pale ring first, red rings across and inside its edge; red first; two nearly
  tangent rings; a D ring and a circle; line of sight walls): within 0.06 of the union's
  formula (0.07 at the tip of the lens where two bands end), nothing drawn twice, no ghost
  (nothing above 5/255 deeper than `fadeIn` + 0.4), the band away from the others in its
  own shape's colour (0 wrong of 1,600-5,200 points), worst jump across a hidden outline
  0.02 (the fade from the point: 0.39 there).
- 80 random histories (halos in about half of the shapes): every cut at rest the one the
  group gives, alphas included.
- Bench (`test_shapemerge bench`, 40 circles of 8-20 yards, the cuts' caps of models.cpp):
  as halos (`fill` 0, `fillEnd` 0.5, `fadeIn` 2) +0.094-0.101 ms per frame with 8 walking,
  +0.058-0.065 walking and stopping, +0.133 with 20 running (p99 +0.22-0.26), under the
  filled rings' +0.14-0.20; a cut with the fade about 30 µs (12-15 for the cut, 18 for the
  alphas). The other cases within noise of before (no change without `fadeIn`); the starved
  fits test unchanged (22/22 fitted at 27 frames).

## Lua API

```lua
-- DucielAggro's halo: a glow along the pack's outline, the inside clear
DP_AttachGroundShape({ shape = "circle", radius = 20, fill = 0, fillEnd = 0.5, fadeIn = 2,
                       edge = 0, r = 1, g = 0.2, b = 0.1, los = true, zCut = 3,
                       merge = "aggro" }, guid)
```

- `DP_GetModelStats()`: `fadeVersion` (1: `fadeIn` is read; absent before), `mergeFades`
  (cuts that measured the alpha from the group's outline).

## In-game checklist (needs the user: OctoWoW)

Not run yet. Helper as in [ground-shapes-merge.md](ground-shapes-merge.md):
`/run P=function(...) local s="" for i=1,arg.n do s=s..tostring(arg[i]).." " end DEFAULT_CHAT_FRAME:AddMessage(s) end`

1. **Halos merged, two colours:** a pale ring, then a red one across its edge, a small red
   one inside it:
   `/run local x,y,z=DP_UnitWorldPosition("player") local h=function(r,g,b,rad) return {shape="circle",radius=rad,fill=0,fillEnd=0.5,fadeIn=2,edge=0,r=r,g=g,b=b,merge="h"} end H={DP_SpawnGroundShape(h(1,1,0.8,12),x,y,z),DP_SpawnGroundShape(h(1,0.2,0.1,9),x+15,y+2,z),DP_SpawnGroundShape(h(1,0.2,0.1,4),x-10,y+1,z)} P(DP_GetModelStats().fadeVersion)`
   Expected: `1`; one glow along the outline of the group, red along the red rings' visible
   edges and pale along the pale one's, the inside clear, no arc where an edge is hidden.
   Remove: `/run for _,id in ipairs(H) do DP_RemoveModel(id) end`.
2. **Alone, cut:** a ring with `los=true, zCut=3` next to a pillar or a wall: the glow
   follows the wall too, not only the round edge.
3. **A pack walking** (DucielAggro with `fadeIn`): the halos follow, `mergeWaiting` back to
   0 within a second, `mergeMs` within 0.2 ms per frame of the same pull without `fadeIn`.

## Limits

- Close to where two outlines cross, the older shape fills the overlap: the newer shape's
  band there is in the older one's colour (a yard or two along the edge, `fadeIn` deep).
- A `zCut` border has no band (alpha 0 past it, as the edge, which is not drawn there).
- The band along a slanted line of sight wall is measured along the radius: narrower than
  `fadeIn` across the wall where the wall is far from square to the radius.
- Two half discs of a D ring that only touch draw a thin line of `fillEnd` along their
  diameter (as their edges do).
