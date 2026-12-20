# The target circle shows where the unit looks (`circle_facing`, 1.2)

Setting `circle_facing`, on by default, live (options window, `ducielperf.cfg`,
`DucielPerf_SetSetting("circle_facing", 0)` to turn it off), needs the module `models`. On: the
circle under the target has a tip where the unit looks and fades behind it. Off: the game draws its
own circle, nothing is read or made.

Chosen by the user on 19 Dec 2026 among several drawings (arrows, sectors, arcs, quarters).

## The game's circle

`CGUnit_C::RenderSelectionCircle` (0x608E00) draws one ground decal (0x6D7330, box = position
+- radius) with `Textures\UnitSelectTexture.blp`, the reaction colour (virtual +0x2C), additive
blending and a vertical fade (state 0x614E00). The texture is a crescent: bright on one side, empty
on the other, and the decal's matrix turns its bright side to the camera.

`models.cpp`, `drawTip`: the same calls with three changes.

- Another texture: the crescent with a tip on its bright side, made at run time from the game's
  file (`circletip_core.h`), so line, glow and fade are its own. 512 x 512 with every mipmap.
- Turned to the facing shown instead of to the camera.
- A box 1.3 times as wide, for the tip. The line keeps the game's radius (or the one
  `hitbox_circle` gives), the height and so the fade are unchanged.

Only the units the game draws a circle for have one: the target, never yourself.

When `UnitSelectTexture.blp` is not the client's crescent (a texture pack), the game's circle stays
and `ducielperf.log` says so.

## The texture is made outside of play

With the setting on, at the UI load, behind the loading screen; when it is switched on in game, in
that click. Once per game: 3.0-3.2 ms (27 ms for the prototype's six). `ducielperf.log`:
`models: circle_facing: the target circle's texture made in 3.2 ms`.

The file needs the whole mipmap chain, as the game's has. With three levels only, the client read
missing ones for a circle far away and drew it as full squares of ground (seen in the test client
at 20 yards; `tests/test_circletip.cpp` checks each level).

## Where the facing comes from (WoW.exe 5875, read in the disassembly)

| Place | What |
|---|---|
| movement + 0x1C (`unit + 0x9C4`) | The last facing the server sent: movement packets, splines, `SetFacingTo` |
| `unit + 0xC98` | The facing shown, worked out by `0x600CD0` when the unit is animated (from `0x608070`) |
| `unit + 0xC94` | The legs: they follow `0xC98`, up to 90 degrees behind, the upper body twisted by the difference |

The circle uses `0x600CB0`: `0xC98`, turned with the boat or zeppelin the unit is on (0x7C4AE0); its
position is the virtual +0x14 the game's circle uses, also right on a boat.

`0x600CD0`, for any unit but the player:

1. It wants the movement facing when the unit is moving (movement flags & 0xF), stunned
   (`UNIT_FIELD_FLAGS` & 0x40000), not standing (the stand state byte of `UNIT_FIELD_BYTES_1`),
   in some emote states (an Emotes.dbc row without flag 0x2000), or
   controlled by a player (`UNIT_FLAG` 8 and a player object).
2. Else it wants the direction of `UNIT_FIELD_TARGET`, when the client knows that unit; without
   one, the movement facing. `unit + 0xC58` bit 0 forces the angle at `0xCAC` instead.
3. `0xC98` then gets half of the mean of the last four differences each frame, so it arrives in
   some ten frames, sooner with more frames per second.

`facing_core.h` (0.9.29) rebuilds steps 1 and 2 from outside, without the stun, the emotes, the
smoothing.

## What the server uses (tortoise-wow source, not OctoWoW's own)

Cones and cleaves: `WorldObject::HasInArc` against the server's own orientation: 90 degrees in all
for a cone by default (`Spell.cpp`, `PUSH_IN_FRONT_90`), 120 for `PUSH_IN_FRONT` and for a melee
swing, 180 for "behind" (Backstab, parry, dodge, block).

- A still monster: `SetInFront(victim)` at each AI update, with no packet. The client turns it by
  itself from `UNIT_FIELD_TARGET`: the same direction, less the latency and the smoothing.
- Moving: both follow the spline.
- Stunned: the server sends its orientation (`SetFacingTo`) and clears the target field.
- Casting on someone else than its victim: the client is sent the spell's target in the target
  field (`SetCastingTarget`) and shows the monster turned to it, while `SelectHostileTarget` goes on
  calling `SetInFront(victim)`. At the end of the cast the server turns to the spell's target. The
  circle then shows what the model shows, not the server's facing.
- `UNIT_STAT_CANT_ROTATE`: the server stops turning it and says nothing to the client.
- A target too far for the client to know it: the client keeps the last movement facing.

Server (`.gps` on the monster) against `0xC98`, private test server, 19 Dec 2026:

| Monster | Server | Shown (`0xC98`) | Movement facing |
|---|---|---|---|
| Still, no target | -0.1053 | 6.1779 (the same angle) | 6.1779 |
| Still, attacking the player | 5.1238 | 5.124 | 2.517 |
| Still, the player gone behind it | 2.0622 | 2.062 | 2.517 |
| After a 20 yd chase | 3.0706 | 3.071 | 3.071 |
| Stunned (flag 0x40000), the player moved away | 3.7880 | 3.788 | 3.788 |
| Told to cast at the player, who then moved | 3.7880 | 3.788 | 0.700 |

A half turn (175 degrees) is half done in the first frame and within 5 degrees in about 0.1 s.

## Cost

- Main thread: 33 us a frame against 28 for the game's circle (the prototype's same drawing, on a
  target with a wide circle, 360 frames each).
- GPU: no difference. Frame median 0.2519 ms with the setting off and on, 0.2509 without a target
  (about 3,100 frames each, alternating every 1.5 s, the target close).

## Checked in the test client (private server, 19 Dec 2026)

Off against on, same view: near and at 5, 12, 20 and 30 yards; switched while playing; a monster
turning, then running after the player; a corpse (grey, as the game's); yourself as the target (no
circle in both); the target changed every frame for 427 frames; steps (the cathedral of
Stormwind), a ledge, inside a building, 0.7 yard of sea water; four `RestartGx` with the frame counters
on; `/reload` and a start with the setting on. The prototype's same drawing: small and large, hostile,
neutral and friendly targets.

The default, one start each: no `ducielperf.cfg`, and one without the key: on, the texture made behind
the loading screen (2.9-3.2 ms), the tip there two frames after the first target. Turned off, then
started again: still off, no texture made. A patch MPQ with another `UnitSelectTexture.blp`: that
circle drawn as it is, and the line in the log. `models=0`: the game's circle.

Not checked: OctoWoW's server, a raid with its spell effects, another player as the target (one
client only), a target on a moving boat or zeppelin (read in the disassembly).
