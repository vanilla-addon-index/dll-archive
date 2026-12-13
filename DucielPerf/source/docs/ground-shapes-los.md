# Ground shapes cut by the line of sight (1.1)

For DucielAggro's aggro rings: a circle or cone ground shape whose radius, direction by
direction, stops where the mob it is attached to stops seeing a player standing there.
The feasibility study (server's test, cost, rendering, limits) was written by the
DucielAggro project on 11 Dec 2026; this page is what was built and how to check it in
the game.

Code: `src/modules/losradii_core.h` (radii by direction, cache), `src/modules/ringmodel.h`
(`Outline`, the star mesh, `applyZCut`), `src/modules/shapepath_core.h` (spec fields in the
file name), `src/modules/models.cpp` (`fitShape`, `worldIntersect`, the Lua functions).
Host tests: `tests/test_losradii.cpp`.

## What the server tests

Tortoise's core (vmangos): `AggressorAI::MoveInLineOfSight` -> `IsWithinLOSInMap` ->
`Map::isInLineOfSight`, the segment from the mob's position plus its collision height to
the player's position plus theirs, against the vmaps (WMO and M2 with collision) and the
game objects (doors), **not the terrain** (a mob sees through a hill). So:

- eyes E = (mob x, y, z + mob collision height);
- target T(d) = (x + d cos t, y + d sin t, ground(T) + player collision height);
- `CWorld::Intersect` (0x672170) with flags **0x100011** (M2 collision 0x1, WMO collision
  0x10, entities 0x100000). 0x100111, the value the ground rays and the raid icons use,
  adds the terrain (0x100). To be confirmed in the game (test 1 below).

The collision height is `[[unit + 0x118] + 0xB4]`, as UnitXP_SP3 reads it; 2 yards when
the pointer or the value is odd (outside 0.5-30).

## Algorithm

- Directions t_j = 2 pi j / K in **world** axes: the same rays whatever the shape's
  facing. K = `losRays`, or from the radius: one every 2.5 yards of rim, 24 to 64 (16-96
  when given). A cone takes the directions of its sector and one more on each side.
- Per direction: a ray E -> T(R). Nothing hit: r = R. A hit at fraction f: r0 = f R (the
  segment is straight, so f is also the share of the horizontal distance), then a ray to
  T(r0 - 0.5): seen, r = r0; else (the long ray cut a floor or steps that a shorter one
  does not) 4 halvings on [0, r0 - 0.5], r = the farthest point seen. 1 to 6 rays, ~1.3 on
  average.
- Subdivision, one level: where two neighbours differ by more than max(2, 0.15 R), one ray
  at the middle angle (K / 2 at most). Shadow edges stay sharp without a large K.
- The target's ground: the ground shapes' cached vertical rays (`groundcache_core.h`), on
  the draping grid (the same x, y as the fit's own samples), first from 2.5 yards above the
  mob's z down 40, then from higher (0.8 yard per yard out: a slope up); none: the mob's z.
- Every ray counts in the frame's ray budget (`GROUND_RAY_MS` = 2 ms, with the ground
  rays): a computation cut short is kept and goes on next frame (`FIT_PENDING`, the flat
  shape or the last fit shown meanwhile).
- **Cache:** 256 entries (LRU), key = map, point (0.5 yard; z 0.25), eye and target heights
  (0.1), R, K, flags -> the radii found. A mob standing still never casts again; the player
  moving changes nothing (only their height counts). A patrolling mob computes again at
  each refit (every `move` yards, 1 by default); one walking back and forth finds its
  old spots in the cache. The cache is dropped on a map change; entries do not expire
  (a door opened later is seen at the mob's next refit from a new spot).
- **Guards** (`worldIntersect`): finite coordinates within +-40000, a segment of 0.01 to
  150 yards (UnitXP_SP3 saw a crash with a longer one; a ground shape's rays are at most
  ~105), fraction and hit point set before the call, flags limited to 0x120133 (not the
  camera's 0x40). The fraction is taken from the hit point, as `groundRay` does since 0.9.30.

## Mesh

`buildShape` with an `Outline` (shape space: world angle minus facing and rotation): the
outer edge runs through the uniform angles of before plus the outline's own samples, at
r(angle). Between two samples at the full radius: the arc; else the straight line between
the two points, so a wall between two cut directions is drawn on the wall (linear in the
angle, it bulged up to 0.1 yard past it). The fill's rows are at `inner + (r - inner) k / n`,
the edge band follows the polyline with its own inward normals (it narrows where r comes
within its width of the inner radius), dashes and stripes as before. A cone's side ends
where its band's inner corner still fits inside the outline. The fit's key (same heights:
same file) also has the outline's hash; the same outline in shape space turned by the
facing difference is the same shape, so a refit with the same radii keeps its model.

`zCut` (any shape, with or without `los`): after draping, the vertices whose ground is
more than zCut yards above or below the shape's point get alpha 0 (the server's "more than
3 yards up or down, no aggro", `CREATURE_Z_ATTACK_RANGE`; DucielAggro would pass 3 plus
the two bounding radii). The triangles stay, unseen: no cut through the mesh.

Without `los` and `zCut` nothing changes: same spec, same file names, same meshes
(checked by the old tests and by `test_losradii`'s "no outline" case).

## Lua API

See the header of `models.cpp` and the wiki's Area drawings page. Spec fields: `los`,
`losRays`, `losFrom`, `losTo`, `losFlags`, `zCut`. Functions: `DP_LineOfSight`,
`DP_UnitLineOfSight`; `DP_UnitWorldPosition` gets a 6th value, `collisionHeight`. Counters
in `DP_GetModelStats`: `losFits`, `losRays`, `losCacheHits`, `losPending`, `losMs`,
`losCacheEntries`; the line of sight rays also count in the frame counter `groundFit`
(bytes = rays). `Logs\ducielperf.log` has the first 20 computations ("models: line of
sight ...": directions, known already, rays cast, middle directions, cut, heights, ms).

## In-game checklist (needs the user: GM account, OctoWoW)

Not run yet. Paste the helpers first (Lua 5.0: no `print`, no `select`, no hex literals;
0x100011 = 1048593, 0x100111 = 1048849):

```
/run P=function(...) local s="" for i=1,arg.n do s=s..tostring(arg[i]).." " end DEFAULT_CHAT_FRAME:AddMessage(s) end
/run L=function(d,F) local x,y,z,f=DP_UnitWorldPosition("player") P(F,DP_LineOfSight(x,y,z+2,x+d*math.cos(f),y+d*math.sin(f),z+2,F)) end
```

`L(d, flags)` tests from your head (z + 2) to a point d yards ahead at the same height;
it prints the flags, visible, fraction and the hit point.

1. **Flags** (the most important). For each, face the obstacle a few yards away:
   - a hill (Elwynn, Mulgore), the point inside it: `/run L(30,1048849) L(30,1048593)`:
     expected `false` then `true` (the terrain blocks only with 0x100);
   - a WMO wall (Northshire Abbey, Stormwind): `/run L(15,1048593)` -> `false`;
   - a tree trunk (M2): `/run L(10,1048593)` -> `false`;
   - a closed dungeon door (game object), then open: `/run L(10,1048593)` -> `false`,
     then `true` (if the closed door does not block, 0x100000 is not the doors' bit:
     report it);
   - a mob between you and the point: `/run L(10,1048593)` -> `true` (units do not block);
   - guard: `/run P(DP_LineOfSight(0,0,0,200,0,0))` -> `nil too long`.
2. **Heights:** target a human, a tauren, a gnome, a raptor, a giant:
   `/run local a,b,c,d,e,h=DP_UnitWorldPosition("target") P(UnitName("target"),h)`; compare
   with `CreatureModelData.collisionHeight / modelScale` (server DBC) or the server's
   `.npc info` if it shows it. Mounted and not: `/run local a,b,c,d,e,h=DP_UnitWorldPosition("player") P(h)`.
   Then `/run P(DP_UnitLineOfSight("target","player"))` behind a pillar and in the open.
3. **The ring:** target a mob standing near a pillar or a wall corner:
   `/run R=DP_AttachGroundShape({shape="circle",radius=20,fill=0.15,r=1,g=0.2,b=0.1,los=true},"target") P(R)`.
   The ring should be cut behind the pillar (shadow) and along walls, nothing drawn past a
   wall. `/run DP_UpdateGroundShape(R,{shape="circle",radius=20,fill=0.15,r=1,g=0.2,b=0.1})`
   puts the full circle back without a blink; `/run DP_RemoveModel(R)`.
   A cone: `/run C=DP_AttachGroundShape({shape="cone",radius=20,angle=180,fill=0.15,r=1,g=0.5,b=0,los=true},"target",true)`.
   With `zCut` on stairs or a ramp: `/run Z=DP_AttachGroundShape({shape="circle",radius=20,fill=0.15,r=0,g=1,b=0,zCut=3},"target")`:
   the parts more than 3 yards up or down disappear.
4. **Fidelity** (GM account, `.gm off`, a mob standing still beside a pillar; radius = the
   mob's aggro radius, or DucielAggro's ring once it passes `los`): walk in through the
   drawn shadow: no aggro until its edge; through the seen part: aggro at the radius. Note
   the differences (client geometry is not the server's vmaps: see the limits).
5. **Cost:** in a city or a dungeon with many mobs:
   `/run local t=DP_GetNearbyCreatures(60) IDS={} for i=1,math.min(40,table.getn(t)) do IDS[i]=DP_AttachGroundShape({shape="circle",radius=15,fill=0,los=true},t[i]) end P(table.getn(IDS))`
   then, a few seconds later and again after a minute:
   `/run local s=DP_GetModelStats() P(s.losFits,s.losRays,s.losCacheHits,s.losPending,s.losMs,s.maxUpdateMs)`.
   Expected: `losMs / losFits` about 1-3 ms, the 40 rings cut within a second or two, no
   frame above the usual model budget (`maxUpdateMs`, the frame counters `wuModels` and
   `groundFit`), `losCacheHits` growing for mobs standing still (a colour change:
   `DP_UpdateGroundShape`). Remove: `/run for _,id in ipairs(IDS) do DP_RemoveModel(id) end`.
   Send `Logs\ducielperf.log` (the "models: line of sight" lines).
6. **Nothing changed without `los`:** DucielAggro as it is today draws the same rings.

## Limits

- The client's geometry is not the server's vmaps (extracted, maybe from other files;
  `los_mods` models the server ignores; M2 collision boxes): differences of a yard
  around trees and small objects are expected.
- One distance per direction: past the first obstacle nothing is drawn, even where the
  mob would see over a low railing (an under-estimate).
- A patrolling mob's shape lags by one refit (a yard of walking plus the budget wait).
- The target is a player standing on the ground (first floor found below the mob's
  z + 2.5); jumping, swimming or on another floor, the ground shape says nothing.
- Aggro also comes from mobs helping each other, spells and pets: not drawn.
