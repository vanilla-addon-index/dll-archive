# Spell icons in the world (1.2)

`DP_SpawnIcon`, `DP_AttachIcon`, `DP_UpdateIcon`: a spell icon over a point, a unit or a game
object, on its own or with a ground shape. The API reference is the wiki's *World icons* page;
this file is how it works and how to check it. Code: `src/modules/worldicon_core.h` (pure,
`tests/test_worldicon.cpp`), `ringmodel::meshModel`'s `Billboard`, the "Spell icons" parts of
`src/modules/models.cpp`.

## Rendering

An icon is a generated model file (2-3 KB, 4 vertices, 2 triangles) in the pool the ground
shapes use, built as the world markers' own icon (`Raid_UI_FX_*.m2`):

- bone 1 is a spherical billboard (flag 8) that holds the square: the client turns it to the
  camera, whatever the angle;
- bone 0, its parent, moves up and down on a global sequence of 2.2 s when `float` is set
  (33 keys of a cosine, from 0 to `float` yards: never under its height);
- the texture is the game's own icon file, the material unlit, unfogged, alpha blended,
  without depth write, and without depth test for `onTop`.

Facing, floating, sorting, culling and the wall test are the client's; the DLL only moves the
icons whose target moved. **No new hook.** The other ways considered: a 2D frame placed by
projection each frame (world to screen in Lua, always over the walls, one frame late), or our
own draw call (a new hook in the renderer, the sorting to redo).

The file name is a hash of the content (texture, size, alpha, float, onTop), so the same icon
is one file for the whole raid, and the client's model cache never holds an old one. Files
are kept and freed as the ground shapes' (reference count, grace time, the same 1024 limit).

## Where it stands

| Anchor | The icon's lower edge |
|---|---|
| point | the point + `height` (default 2) |
| unit | the point its name hangs from + `height` (default 0.25) + 0.03 yards per yard to the camera (3 at most) |
| game object | the top of its model's box x its scale + `height` (default 0.25) |

A unit's name point is the client's (0x608640: attachment 18, 29 when mounted, of the model in
its current pose, else 1.25 x the model's height). It is only asked when the model was posed
for the current frame (`model+0x40` equals the scene's frame number): asked otherwise, the
client would pose the model there and then. Else the attachment at rest is read from the model
file. The point is followed with a 200 ms time constant, so the icon does not shake with each
step. The name, its plate and the raid icon have one size on the screen, hence the part that
grows with the distance.

A game object drawn as a building (WMO) has no model box: its position + 2 yards.

## Life

The slot keeps the target's GUID, never a pointer: the object is looked up each frame.

| Event | The icon |
|---|---|
| the target leaves the client's range, despawns, or you change map | removed (`DP_ModelExists(id)` = nil) |
| the unit dies | stays over the corpse; removed with `untilDeath = true` |
| `duration` over | removed |
| map change, icon over a point | not drawn; drawn again back on its map |
| /reload, logout | all removed |

## Client functions and data used

| Address | What |
|---|---|
| 0x608640 | name point of a unit, `__thiscall(unit, out*)`, first 15 bytes checked |
| vtable + 0x14 | position of any object (a boat's passengers too) |
| 0x6477A0, 0x648730 | open / close a game file (does the texture exist) |
| 0xC0D788, 0xC0D78C | Spell.dbc rows, highest id; SpellIconID at row + 0x1D4 |
| 0xC0D7EC, 0xC0D7F0 | SpellIcon.dbc rows, highest id; path at row + 4 |

## Checked

Host: `tests/test_worldicon.cpp` (model structure, bounds, spec, file names, heights,
smoothing, duration), the whole suite; the model files of the rings, checked against the
version before, are the same byte for byte.

In the game, 18 Dec 2026, private test client (1920x1061, 60 fps, vsync): the three anchors,
from the side and from above, floating, `onTop` next to one hidden by the abbey's wall,
opacity, updates and refusals, a wolf's corpse and `untilDeath`, `duration`, Onyxia (name 24
yards up), a map change, /reload, logout and back.

Cost of the update, 2 s averages with the icons attached to 32 creatures and floating (another
addon's ground shape included, 0.02-0.07 ms):

| Icons | Update, average |
|---|---|
| 0 | 0.02-0.07 ms |
| 31 | 0.24 ms |
| 62 | 0.31 ms |
| 124 | 0.56 ms |
| 248 | 1.15 ms |

So about 4.5 us an icon a frame on a target. One over a point costs a comparison. With no icon
nothing runs. The drawing itself (2 triangles, 2 bones, one draw call each) was not measured:
vsync held the frame at 16.67 ms in every case.

Not checked: a 40-man raid, a game object drawn as a building, a mounted player, a boat, a
D3D device reset with icons shown.

## In-game checklist

Each line is one `/run` (255 characters at most).

1. **Position**: a fireball icon 2 yards above your feet, staying there when you walk away;
   turn the camera all around and from above: always facing you.
   `/run local x,y=DP_UnitWorldPosition("player") I=DP_SpawnIcon(133,x,y)`
2. **Floating**: it goes up and down half a yard, without a jump, every 2.2 s.
   `/run DP_UpdateIcon(I,{float=0.5})`
3. **Update**: another spell, twice as big, half transparent; then removed.
   `/run DP_UpdateIcon(I,{spell=116,size=2,alpha=0.5})`
   `/run DP_RemoveModel(I)`
4. **Unit**: target a creature or a player; the icon stays above the name (plate and raid icon
   too), near and far, and follows it when it walks, mounts or fights.
   `/run T=DP_AttachIcon({spell=589,float=true},"target")`
5. **Death**: kill it: the icon stays on the corpse. Again with `untilDeath`: it goes.
   `/run T=DP_AttachIcon({spell=589,untilDeath=true},"target")`
6. **Game objects**: an icon on each one within 40 yards (mailbox, chest, node, door).
   `/run for _,o in ipairs((DP_GetGameObjects(40))) do DP_AttachIcon(2575,o.guid) end`
7. **Walls**: the fireball icon hides behind a wall, the frostbolt one shows through it.
   `/run local x,y,z=DP_UnitWorldPosition("player") DP_SpawnIcon(133,x,y,z) DP_SpawnIcon({spell=116,onTop=true,height=3.2},x,y,z)`
8. **Duration**: gone after 5 s.
   `/run DP_AttachIcon({spell=133,duration=5},"player")`
9. **Cost and leftovers**: icons alive and the last update's ms; 0 icons after a /reload.
   `/run local s=DP_GetModelStats() DEFAULT_CHAT_FRAME:AddMessage(s.icons.." icons, "..s.lastUpdateMs.." ms")`
10. **Refusals**: "no texture", then "no unit" without a target.
    `/run local _,r=DP_SpawnIcon(999999,0,0) ClearTarget() local _,q=DP_AttachIcon(133,"target") DEFAULT_CHAT_FRAME:AddMessage(r..", "..q)`
