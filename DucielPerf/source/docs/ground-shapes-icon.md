# A spell's icon in a ground shape (1.2)

`icon` and its `icon*` fields, in the spec of `DP_SpawnGroundShape`, `DP_AttachGroundShape` and
`DP_UpdateGroundShape`: the spell's icon laid on the ground inside the shape, so that a zone
says which spell it is and not only its colour. The API reference is the wiki's *Area drawings*
page; this file is how it works, what it costs and how to check it.

Code: `addIcon` and `IconLayer` in `src/modules/ringmodel.h`, `normalizeIcon`, `faceTurn`,
`keepsTurn` and `iconKey` in `src/modules/shapepath_core.h`, `greyCopy` in
`src/modules/iconblp_core.h`, `readShapeIcon` in `src/modules/models.cpp`.
Tests: `tests/test_shapeicon.cpp`.

```lua
DP_SpawnGroundShape({ shape = "circle", radius = 8, r = 1, g = 0.45, b = 0.1,
                      fill = 0.18, edge = 0.95, icon = 5740 }, x, y)  -- Rain of Fire
```

## Rendering

- The icon is a **second batch of the same model**: one entity, one file, one more draw call.
  No new hook.
- It is drawn after the fill and the edge, with two textures: an alpha ramp (the round,
  faded edge) and the game's own icon file. Blended by default, additive with
  `iconBlend = "add"` or `iconTint`.
- The icon's vertices are laid on the ground like the fill's, and cut with the shape: its edge,
  the line of sight, `zCut`, a merged group's outline.
- The icon fills the largest circle the shape holds (a circle's radius, a donut's outer one,
  the circle inside a cone or a rect), times `iconSize`. The art's border is cropped (43% of
  the texture on each side of its centre).
- The ground cells only the icon needs are probed **after** the shape's own: the outline is the
  same with and without an icon, also next to an obstacle.
- The icon's texture coordinates are a function of the vertex position, kept once per mesh, so
  the vertex structure did not grow: a shape without an icon has the same file, byte for byte,
  as before (600 shapes compared on the host with main 069717e).

`iconTint` uses a grey copy of the icon, made in memory, in the shape's colour, as light only:
blended, the icon's dark parts would blacken the ground. Transparent parts give no light. An
icon whose format is not read (uncompressed BLP: 1 of the client's 4173) keeps its own colours,
multiplied by the shape's.

## Turned for the camera

The icon lies on the ground, so it has one way up. By default its top points away from the
camera when the shape is made, then it stays: it does not turn with the camera. An update
turns it again only if it would turn by 15 degrees or more, so an addon that changes a colour
several times a second does not make it twitch. `iconFace = false`: along the shape's facing.

## Wrong values

Nothing here is an error for the shape. An icon the game does not have (unknown spell, wrong
path, a table...) gives the shape without it, adds 1 to `shapeIconsMissing` and writes one line
per name (20 at most) in `ducielperf.log`. Numbers out of range are clamped; one that is not a number
takes the lowest value (`iconAlpha` NaN: no icon).

## Cost

Private test client, 19 Dec 2026, RTX 3070, 1920x1061, vsync off, four runs of each case in
alternating order, 2.5 s each (5 s when moving). Rain of Fire circles of 8 yards. The spread
between two runs of the same case is 0.1-0.6 ms, so small differences of the frame are noise;
the update is the DLL's own time and is steady.

| Frame time, shapes standing still | Without icon | With icon |
|---|---|---|
| no shape | 3.45 ms | |
| 10 | 3.55 ms | 3.66 ms |
| 20 | 3.62 ms | 3.72 ms |
| 40 | 3.78 ms | 3.93 ms |

| Worst case for the graphics card: circles of 20 yards, all on one spot | Without icon | With icon |
|---|---|---|
| no shape | 3.39 ms | |
| 10 | 3.60 ms | 3.76 ms |
| 20 | 3.75 ms | 4.02 ms |
| 40 | 4.01 ms | 4.59 ms |

Standing still, the update costs the same with or without icons. 40 shapes with an icon are
all fitted 0.04-0.18 s after the call, the longest update being 3.8 ms.

| Shapes attached to a running player | Update without icon | Update with icon | New fits a second |
|---|---|---|---|
| 1 | 0.011 ms | 0.013 ms | 7 |
| 10 | 0.061 ms | 0.073 ms | 68 |
| 40 | 0.298 ms | 0.372 ms | 274 |

With 40, the longest update was 2.0-3.5 ms without icons and 2.7-4.1 ms with them. The existing limits
(new fits and time per frame) apply to icons unchanged.

## Checked

Host: `tests/test_shapeicon.cpp` (also with UBSan), the whole suite.

In the game, private test client, 19 Dec 2026: the tables above; circle and cone; a D3D reset
(`RestartGx`) with icons and tinted icons shown; every texture format among the client's icons
(palettized without and with alpha, DXT1 without and with alpha, DXT3, DXT5, uncompressed),
plain and tinted; missing icons and wrong values (NaN, tables, functions, 5000 characters...); updates that change, remove and bring back
the icon; an update after the camera turned. With the prototype, the day before: slopes, snow,
line of sight, rect, merged circles, `fadeIn`.

Known limits:

- merged shapes: each piece keeps its own icon, so a seam shows where two icons meet;
- additive and tinted icons are washed out on snow; the default one stays readable;
- a flat shape (`DP_ShapeModelPath`, and a ground shape until its first fit) has no icon.

Not checked: a real raid, other graphics cards, a resolution change.

## A crash seen during these tests, not caused by the icons

The test client crashed at 0x47B16B on 19 Dec 2026, while drawing a model of the **interface**.
It is an access to freed memory in the client's character textures:

1. a 3D portrait keeps a unit's texture; the unit goes (map change) and the client frees the
   character component (0x476000) but leaves the texture's fill callback (0x477A70) on it;
2. a D3D reset empties the texture;
3. the portrait is drawn again: the callback reads the freed component.

Steps: `UIParent:Hide()`, go to another continent, `RestartGx()`, fill the memory with Lua
tables, `UIParent:Show()`. Same address and same client functions, once each, without any
icon: **without ducielperf.dll**, with main 069717e, and with this version. Without
`RestartGx()`, no crash. ClassicAPI and VanillaHelpers were loaded in every run, so their part
is not ruled out.

## In-game checklist

1. **Rain of Fire**: an 8-yard orange circle with the icon, upright for you.
   `/run local x,y=DP_UnitWorldPosition("player") S={icon=5740,radius=8,r=1,g=.45,b=.1,fill=.18} I=DP_SpawnGroundShape(S,x,y)`
2. **Update**: turn the camera half a turn: the icon stays; then it turns upright again.
   `/run DP_UpdateGroundShape(I,S)`
3. **Tint**, then without the icon:
   `/run S.iconTint=true DP_UpdateGroundShape(I,S)`
   `/run S.icon=nil DP_UpdateGroundShape(I,S)`
4. **On a unit**: target a creature that walks: the icon follows, laid on the ground.
   `/run T=DP_AttachGroundShape({icon=116,radius=5,r=.3,g=.6,b=1},"target")`
5. **In a raid**: the zones of a boss, with the frame rate with and without `icon`.
