# World render: what the 3D scene spends its time on

Analysis from the disassembly (`tools/dis.sh` plus string, xref and console
command scans of WoW.exe 1.12.1 build 5875, image base 0x400000), 20 Nov
2026. Context: in the 19 Nov raid PerfLog (40-man, ducielperf 0.9.14) the
fights at 35-37 FPS (Garr, Lucifron, Magmadar, Vaelastrasz, MC trash with
Ancient Core Hounds) have `worldRender` 12-14 ms per frame (of which
`worldUpdate` 1-5 ms) against ~6 ms at Firemaw (57 FPS). Lua < 3 ms,
`uiDraw` ~3.4 ms, `present` 0.5-0.7 ms: the frame is CPU-bound in the world
render, not waiting for the GPU. Suspects: spell visuals, particles, 40
player models, fire effects.

0.9.16 adds measuring-only counters `wr*` for the parts below (see
"Counters"). **Nothing here is measured in game yet**; the names are what the
code shows, with these confidence tags:

- **proven**: read directly from the code (single xref, explicit constant,
  a console command that flips the same bit the code tests).
- **likely**: consistent with the code but one step is inferred.
- **guess**: plausible, not checked.

## Summary

- `worldRender` = CGWorldFrame's draw callback 0x482D70 (proven,
  docs/ui-frame-cost-analysis.md): matrices, `worldUpdate` (0x482EA0 at
  0x482E6E), **the scene 0x483460 at 0x482E75**, then the world text pass
  (0x6C7900 at 0x482E7A, `ftPass`). Each of these calls is the only call to
  its target (proven).
- The scene 0x483460 (perf_boost detours its prologue with hadesmem and
  calls through) runs, in this order: screen effect begin, projection, day /
  night and fog, **CWorldScene's opaque pass 0x681070** (cull, sky,
  terrain, WMOs, liquid, doodad visibility), the **M2 scene** (advance time,
  **animate every model**, draw pass 0), a second CWorld pass, liquid +
  weather + the M2 scene's other two draw passes (the order depends on
  `[0xC7F288]`, possibly the camera being in a liquid), effects (lightning, ribbons), ambient
  particulates, the texture cache, day/night again, world text frame stamp,
  nameplate rect layers and chat bubbles, screen effect end (proven for
  the call order; names below).
- **Every M2 is in one M2 scene** (`[0xC7B298]`): units and players,
  creatures, M2 doodads, spell effect models, missiles. Its per-frame work is
  0x7074B0 (advance time: per model 0x719370), 0x707680 (animate: per model
  0x714260 / 0x718960 / 0x7192B0, bones and attachments) and 0x708900 (draw
  one pass: sort 0x70B0E0, then draw the lists 0x70B360) (likely: the list
  walk at scene+0x20 / model+0x48 and the per-model calls are read from the
  code; which part is bones, particles or ribbons inside a model is not).
  Particle emitters and ribbons are updated and drawn **inside the models**
  (CM2Model), so in these counters they are part of `wrM2Animate` /
  `wrModels`, not separate (likely).
- Terrain, WMOs, liquids and detail doodads are drawn by CWorldScene
  0x681070 with explicit tests of CWorld's enable bits at 0xC7B2A4, the
  same bits the `showTerrain`-style console commands flip (proven, table
  below).

## The scene 0x483460

`__thiscall(worldFrame)`, plain `ret`, one caller (0x482E75). Calls in order
(each the only call to that target inside the scene unless noted):

| Call at | Target | What | Confidence | Counter |
|---|---|---|---|---|
| 0x483469, 0x483470 | 0x401300, 0x706E00 | store the current M2 scene's device / settings | likely | (wrOther) |
| 0x483494 .. 0x483509 | 0x58A240, 0x589F70, 0x589F40, 0x589E60 | viewport rect, Gx render state push | proven (Gx) | (wrOther) |
| 0x48350E | 0x6CD890 | begin of a screen effect pair (globals 0xCE8A04 / 0xCE8BB4, vtable +4) | guess | `wrScreenFx` |
| 0x48356B .. 0x4835F2 | 0x58B060, 0x589D50, 0x58AF60 | viewport / projection | proven (Gx) | (wrOther) |
| 0x4835F7 | 0x475F20 | TextureCache: reset a counter, then 0x47B1F0 | likely | (wrOther) |
| 0x4835FC | 0x6C78A0 | world text frame stamp | proven (ft doc) | (wrOther) |
| 0x483601 | 0x66FF20 | day/night (0x6D48B0) and fog setup (0x589E30) | likely | `wrDayNight` |
| 0x483611, 0x483629, 0x483630 | 0x605530, 0x605550 | set / clear a unit render flag `[0xC4DA34]` | proven (tiny) | (wrOther) |
| **0x48361D** | 0x6701B0 -> jmp **0x681070** | **CWorldScene opaque pass** (below) | proven | parts below |
| 0x483622 | 0x672EF0 | M2 lights / model fadeouts (M2Light.cpp, SWModelFadeout nearby) | guess | (wrOther) |
| 0x483640, 0x483647 | 0x509500, 0x608CE0 | clear rect layer 0, nameplate layout (when flag +0x3F0 & 1) | likely | (wrOther) |
| 0x483654 | 0x670240 -> 0x69A3E0 | CWorld: render state / fog for the M2 pass | guess | (wrOther) |
| **0x483679** | **0x7074B0** | **CM2Scene advance time** (arg = time; per model 0x719370) | likely | `wrM2Animate` |
| **0x48368A** | **0x707680** | **CM2Scene animate** (arg = camera + 8; per model 0x714260, 0x718960, 0x7192B0) | likely | `wrM2Animate` |
| 0x48369D | 0x7075F0 | M2 scene: set a float (fog / far clip) | proven (one store) | (wrOther) |
| **0x4836A6** | **0x708900(0)** | **CM2Scene draw, pass 0** | likely | `wrModels` |
| 0x4836C5, 0x483727 | 0x4837B0 | debug overlay (only when `[0xB4B344+i*4]`) | proven | (wrOther) |
| 0x4836CA | 0x6701C0 -> jmp 0x6813D0 | second CWorld pass: map object / doodad lights, detail doodads (0x6C02D0 -> 0x6B2B80) | guess | `wrWorld2` |
| 0x4836D1 | 0x672470 | returns `[0xC7F288]` (camera area / liquid state; 0xF swaps the order of the passes below) | guess | (wrOther) |
| 0x4836DF / 0x4836F4 | 0x708900(2) / 0x708900(1) | M2 draw pass 2 (state 0xF) / pass 1 (otherwise) | likely | `wrModels` |
| 0x4836E4 / 0x4836FE | 0x6701D0 -> jmp 0x6816D0 | **liquid pass**: chunk liquid 0x685010 / 0x6851B0 (test bit 0x1000000 = water), WMO liquid 0x684CD0, 0x68FAE0 | proven (bit) | `wrLiquid` |
| 0x4836E9 / 0x4836F9 | 0x670210 -> 0x67C720 (`ecx = [0xC6326C]`) | **MapWeather** render (rain, snow, sand: MapWeather.cpp, Rain/Snow packets) | proven | `wrWeather` |
| 0x483707 | 0x708900(2) / 0x708900(1) | the other M2 draw pass | likely | `wrModels` |
| 0x48372C | 0x6ECB20 | effects (textures; pairs with 0x6ECA20) | guess | `wrEffects` |
| 0x483731 | 0x6701E0 -> 0x68EFE0 (`ecx = [0xC63180]`) | **ambient particulates** (tests bit 0x2000000 = "Particulates enabled") | proven (bit) | `wrParticulates` |
| 0x483736 | 0x621B60 | tiny (one function) | proven | (wrOther) |
| 0x48373B | 0x475F30 | **TextureCache** update (TextureCache.cpp, `Item\TextureComponents\...`: character skin compositing) | proven (strings) | `wrTexCache` |
| 0x483740 | 0x6D48C0 | day/night draw (Gx states; 0x6D4xxx is DayNight, `DNOverrideSky` list) | likely | `wrDayNight` |
| 0x483745 | 0x6C78B0 | world text (small) | proven (ft doc) | (wrOther) |
| 0x483765 | 0x589F50 | Gx render state pop | proven | (wrOther) |
| 0x48376A | 0x6ECA20 | **lightning / chain effects**: Lightning.cpp, `LightningObject::Bolt`, `CRibbonVertex`, `Shard`, M2Scene | likely | `wrEffects` |
| 0x483774, 0x48377B | 0x509500, 0x4B1460 | rect layer 1, chat bubbles | proven | (wrOther; `chatBubbles`) |
| 0x483798 | 0x58AF60 | restore projection | proven | (wrOther) |
| 0x48379D | 0x6CDA70 | end of the screen effect pair (vtable +8, then a full-screen quad) | guess | `wrScreenFx` |

## CWorldScene opaque pass 0x681070

Reached only from 0x6701B0 (`jmp`), which is only called at 0x48361D
(proven). Order:

| Call at | Target | What | Confidence | Counter |
|---|---|---|---|---|
| 0x681079 .. 0x6810EA | Gx, 0x682910, 0x4818F0 | render states, camera (frustum) | proven | (wrOther) |
| 0x681120, 0x6811AF, 0x6811DB | 0x685FE0 | per-view setup (tests bit 0x20 = "Terrain culling") | likely | (wrOther) |
| **0x681130** | **0x685A90** | **map area cull** (portals: 0x7BC6A0 / 0x6B3B20 are portal / WMO group code) | likely | `wrCull` |
| **0x6811B6**, **0x6811FF** | **0x682FA0** | **cull one view**: chunks, WMOs 0x683340 / 0x683700, doodads 0x6856C0 (two sites: per portal view, or the whole frustum) | likely | `wrCull` |
| 0x681209 .. 0x68121D | 0x680390, 0x6AE640, 0x68CA50, 0x6A3420, 0x6B1D30 | sort lists; vertex / index buffers for map chunks (`CMapChunk_vtx/idx`), chunk liquid (`CChunkLiquid_vtx/idx`) and detail doodads (`CDetailDoodad_vtx/idx`) | proven (strings) | (wrOther) |
| 0x68125E .. 0x681275 | 0x58A920, 0x58A970 | fog colour / clear | proven (Gx) | (wrOther) |
| **0x681292**, **0x68129F** | **0x6D4810** | **sky** (DayNight: `DNOverrideSky`, sky models through M2Scene) | likely | `wrSky` |
| **0x6812AC** | **0x6D4940** | **skybox** (an M2 scene of its own: 0x7E6120 runs 0x7074B0 / 0x707680 / 0x708900 on it); only when `[0xC7F288] == 0xF` | likely | `wrSky` |
| **0x6812B1** | **0x684510** | **terrain**: map chunks (tests bit 0x2 = "Terrain"), then **detail doodads** (grass; bit 0x100000 = "Detail doodads", 0x6BFC10, CDetailDoodadInst) | proven (bits) | `wrTerrain` |
| **0x6812B6** | **0x684840** | **map objects (WMOs)**: tests bit 0x100 = "Map objects" | proven (bit) | `wrWmo` |
| **0x6812BB** | **0x6855A0** | chunk liquid (tests bit 0x1000000 = "Water", 0x68DF70 / 0x68DE40) | proven (bit) | `wrLiquid` |
| **0x6812C0** | **0x683F80** | **M2 doodads**: walks doodad defs, 0x710620 per model, tests bit 0x1 = "Terrain doodads"; puts them into the M2 scene (they are drawn by `wrModels`) | likely | `wrDoodads` |
| **0x6812C5** | **0x683DD0** | doodads / models list `[0xC7CB08]`: 0x710B90, 0x710C50, 0x7134B0 (CM2Model) | guess | `wrDoodads` |
| 0x6812CA | 0x6841A0 | Gx matrices + 0x6BD780 (not identified) | guess | (wrOther) |
| 0x681307 | 0x67BDD0 | weather volume (MapWeather `[0xC6326C]`) | likely | (wrOther) |
| 0x681367 | 0x523840 | texture mips / dimensions waits (Texture) | likely | (wrOther) |
| 0x681378 | 0x6BD2A0 | "show query" debug (bit 0x200000) | proven | (wrOther) |

### CWorld enable bits `[0xC7B2A4]`

From the console command handlers at 0x673050-0x673950 (each prints its
message and sets or clears one bit; proven):

| Bit | Console message |
|---|---|
| 0x1 | Terrain doodads |
| 0x2 | Terrain |
| 0x20 | Terrain culling |
| 0x80 | Terrain doodads collision visuals |
| 0x100 | Map objects |
| 0x200 | MapObj lighting |
| 0x800 | MapObj textures |
| 0x1000 / 0x2000 | Portal display / Portal vis |
| 0x20000 | Crappy batches |
| 0x80000 | BSP render |
| 0x100000 | Detail doodads |
| 0x200000 | show query |
| 0x400000 | Terrain doodads AA Box visuals |
| 0x1000000 | Water |
| 0x2000000 | Particulates |

## The M2 scene

`[0xC7B298]` is the world's CM2Scene (passed as `ecx` to 0x7074B0,
0x707680, 0x7075F0, 0x708900 at 0x483665..0x483707; proven). Its models are
a list from `[scene + 0x20]` linked at `model + 0x48` (0x7074B0's loop
calls 0x719370 for each; 0x707600 walks the same list; proven). Everything
with an M2 is in it: players and creatures (40 players + their pets and
mounts in a raid), M2 doodads added by 0x683F80, spell visual kit models
(cast, impact, channel and aura effects), missiles and the fire / lava
effects in Molten Core (likely: the M2 scene is the only M2 draw in the
scene besides the sky box).

What the 0.9.16 counters can tell from this: `wrM2Animate` is the CPU cost
of moving every model (bones, attachments, particle and ribbon emitters'
simulation) and `wrModels` the cost of submitting them (sort, batches,
particle vertex generation, draw calls). Splitting players from doodads or
spell effects needs a per-model hook (0x714260 / 0x719370 / 0x70B360) and
the model's type; not done here.

Not found yet: a global count of live particle emitters or particles.
Particles live in each CM2Model (CParticleEmitter2 per emitter, 0x74xxxx /
0x7Bxxxx: `CRibbonVertex` at 0x7B6FC0); counting them means walking every
model's emitters each frame, which is not "cheap where possible".

## Counters (0.9.16)

All are timed at their calls (the call sites listed above) by a **site
timer** (src/modules/sitetimer.cpp): the `call rel32` is pointed at a small
thunk, which swaps the return address for an exit stub on a shadow stack,
so no signature or calling convention is needed and no prologue is
patched. perf_boost's detour of 0x483460 and worldmarkers' of 0x482EA0 stay
as they are; a call already redirected by another DLL is timed through its
redirect (logged as "timed through it"). Each site is byte-checked (`E8`
to the expected target) when counting goes on; a site with other bytes is
logged ("call site ... has ..., expected E8 call ...; not hooked") and
skipped, the others still work. Only the main thread is timed. The hooks
exist only while counting (framestats) is on, from the second rendered
frame.

| Counter | Sites | Notes |
|---|---|---|
| `wrScene` | 0x482E75 -> 0x483460 | the whole scene (includes perf_boost's detour and everything below) |
| `wrCull` | 0x681130, 0x6811B6, 0x6811FF | |
| `wrSky` | 0x681292, 0x68129F, 0x6812AC | |
| `wrTerrain` | 0x6812B1 | map chunks + detail doodads |
| `wrWmo` | 0x6812B6 | |
| `wrLiquid` | 0x6812BB, 0x4836E4, 0x4836FE | |
| `wrDoodads` | 0x6812C0, 0x6812C5 | M2 doodad visibility (their drawing is in `wrModels`) |
| `wrWorld2` | 0x4836CA | |
| `wrM2Animate` | 0x483679, 0x48368A | bytes = models queued in the M2 scene this frame (a gauge, read when 0x483679 returns; 0.9.16-0.9.17 read it after 0x48368A and always got 0) |
| `wrModels` | 0x4836A6, 0x4836DF, 0x4836F4, 0x483707 | calls = draw passes (3 per frame) |
| `wrWeather` | 0x4836E9, 0x4836F9 | |
| `wrParticulates` | 0x483731 | ambient dust, not spell particles |
| `wrEffects` | 0x48372C, 0x48376A | |
| `wrTexCache` | 0x48373B | |
| `wrDayNight` | 0x483601, 0x483740 | |
| `wrScreenFx` | 0x48350E, 0x48379D | |
| `wrOther` | derived | `wrScene` - all the parts above (everything marked "(wrOther)", plus perf_boost's own time) |

The parts are disjoint (0x681070 itself is not timed), so they add up to
`wrScene` with `wrOther`. `worldRender` - `worldUpdate` - `wrScene` -
`ftPass` is the rest of the draw callback (matrices; small).

`/dperf wr [seconds]` (1-30, default 1, needs the frame counters on) prints
ms per frame and calls per frame of each, the average and largest model
count, and the slowest `worldRender` frame's parts.

### What to expect

If the raid frames are model-bound, `wrM2Animate` + `wrModels` should be
most of the 12-14 ms and grow with the model count; if they are spell
effect bound, the model count stays about the same while `wrModels` (and
`wrEffects` for chain lightning) grows during casts. Terrain, WMOs and
liquid should not change between a quiet spot and a pull in the same place,
which is the comparison that separates them.

## 0.9.18: the rest of the scene, worldUpdate, and the model count

### What the first readings showed

Stormwind crowd (calm outdoor spot in parentheses), ms per frame:
`worldRender` 12.27 (2.65), `worldUpdate` 3.98 (0.69), `wrScene` 8.15
(1.90), `wrModels` 2.56 (0.72), `wrM2Animate` 2.09 (0.56), `wrDoodads` 2.34
(0.53), `wrOther` 0.92 (0.04); terrain, WMOs, liquid, sky, weather and
effects about 0. The 0.9.17 parts add up to about 7.2 ms of the 8.15 ms
scene, so the untimed rest of the scene is `wrOther`, 0.92 ms in the crowd
(the rest of the gap is the small 0.9.17 parts such as `wrCull`).
`worldUpdate` (3.98 ms) had no breakdown at all.

### Model count fix

0.9.17 read the M2 scene's model list (`[scene+0x20]`, next `+0x48`) after
the animate call 0x707680 returned. 0x707680 empties that list at its end
(0x707845..0x707868: `[scene+0x20] = [model+0x48]`, `model+0x44` and
`model+0x48` cleared, 0x7192B0 per model, until the list is empty;
proven), so the count was always 0. 0.9.18 reads it when advance time
0x7074B0 (call 0x483679) returns: 0x7074B0 only walks the list (proven).
The count is the models queued for this frame (the ones 0x707680 then
animates), i.e. the M2s that are in view or otherwise updated this frame,
not every model that exists.

`[scene+0x24]` (next at `+0x58`) is walked right after the drain
(0x707882); it is not confirmed what it holds, so it is not counted.

### New counters (behind `wr_counters`, like the 0.9.17 ones)

Scene parts, disjoint from the others and also taken out of `wrOther`:

| Counter | Sites -> target | What | Confidence |
|---|---|---|---|
| `wrM2Lights` | 0x483622 -> 0x672EF0 | M2 lights / model fadeouts | guess |
| `wrNameplates` | 0x483647 -> 0x608CE0 | nameplate layout (when the world frame flag +0x3F0 & 1) | likely |
| `wrWorldPrep` | 0x6810D3 -> 0x682910, 0x681120 / 0x6811AF / 0x6811DB -> 0x685FE0, 0x681157 -> 0x687670, 0x681209 -> 0x680390, 0x68120E -> 0x6AE640, 0x681213 -> 0x68CA50, 0x681218 -> 0x6A3420, 0x68121D -> 0x6B1D30, 0x6812CA -> 0x6841A0 | CWorldScene 0x681070's own work around the counted parts: camera / frustum, per-view setup, portals, sort, vertex / index buffers for map chunks, chunk liquid and detail doodads, matrices | likely |
| `wrTexWait` | 0x681367 -> 0x523840 | texture mip / size waits at the end of 0x681070 | likely |
| `wrWeather` (added site) | 0x681307 -> 0x67BDD0 | weather volume | likely |

`chatBubbles` (0x48377B -> 0x4B1460, a counter since 0.9.6) is in the
scene too; from 0.9.18 it is taken out of `wrOther` (it was counted in
both before). Its call is already redirected by the chatBubbles hook, so it
gets no site timer of its own.

What stays in `wrOther`: Gx state / viewport / projection calls, the
texture cache reset 0x475F20, world text stamps, 0x670240, 0x7075F0,
0x621B60, the debug overlay 0x4837B0, rect layer clears 0x509500, the gaps
between the timed calls, and perf_boost's own time in its detour of
0x483460.

worldUpdate 0x482EA0 (call 0x482E6E), outside the scene:

| Counter | Sites -> target | What | Confidence |
|---|---|---|---|
| `wuCamera` | 0x483094 -> 0x511BC0, 0x4830E3 -> 0x4549A0, 0x4830F5 -> 0x511C50, 0x483100 -> 0x482AD0, 0x48310B -> 0x50C860 | camera update (`[worldFrame+0x65B8]`) | likely |
| `wuUnits` | 0x48322F -> 0x482CA0 | per object pass: 0x480990 on +0x314 / +0x320, then the object enumerator 0x468380 with the callback 0x482CD0 (0x468460 on each GUID, then 0x60A7F0 / 0x5F8C90) | likely |
| `wuWorld` | 0x48323F -> 0x66FCC0 | CWorld time update (0x6745D0: world / map object updates) | likely |
| `wuModelLists` | 0x48324E -> 0x61F680, 0x483253 -> 0x61E930 | the client's effect lists (Effect_C.cpp): timed effects `[0xC4DEC8]` (end time), finished effects `[0xC4DEE4]` waiting for their model's last particle (CM2Model +0x3D8), unlinked 0x6203A0 and released 0x6210E0; spell visuals `[0xC4DE2C]` (0x7135C0 / 0x61CCD0). See docs/netreplay.md "Same camera and effect lists every run" (1.0.1) | likely |
| `wuMap` | 0x483297 -> 0x66FD50 | map area / zone state for the camera position (0x672700, 0x672730) | guess |
| `wuOther` | derived | `worldUpdate` - the wu parts (the player / movement checks at the start, 0x7A5EB0, 0x524CD0, matrices; and worldmarkers' detour of 0x482EA0) | |

All new sites were checked in WoW.exe (`E8` to the listed target) before
building; at run time each is checked again and skipped (logged) if
another DLL changed it. The site timer has 64 slots now (40 before); 57
are used.

### m2animlod (distant models animated less often): not built

0.9.65: built, see [m2-animlod.md](m2-animlod.md): skipped models keep valid
view-space matrices by multiplying the whole tree by inverse(old +0xFC) x new
+0xFC, the re-transform described below. The text below is the 0.9.18 study.

Studied for 0.9.18, not implemented. What the code shows:

- Per-model animation is CM2Model 0x714260 (`__thiscall(model, parent
  matrix, scale, position, scale factor)`, `ret 0x10`), called for root
  models (`+0x1CC == 0`) at 0x7077B6 / 0x707824 (main thread) and 0x707662
  (0x707600, run as a job by 0x706CD0 on another thread when
  `[[scene+4]+4] & 4`; it takes every other model). Attached models
  (weapons, helmets: list `+0x1DC`, next `+0x1E4`, attachment `+0x1D4`) are
  animated from their parent at 0x718668..0x71875C (proven).
- It runs once per scene frame: it returns early when `[model+0x40]` (stamp)
  equals `[scene+0x10]` (frame number, incremented by 0x707680) and stores
  the stamp at 0x71877C (proven). Animation time is advanced separately by
  0x719370 (from 0x7074B0), so skipping 0x714260 would not slow
  animations down: no time needs to be accumulated.
- **The draw needs this frame's stamp**: 0x708BD9 skips a model whose stamp
  is not the current frame, unless `+0x410 == 3` (proven). So a skipped
  model must get the stamp set, or it disappears.
- **Bones are in view space**: `+0xFC = +0xBC (the model's world matrix,
  set by its owner) x the scene's view matrix (scene+0x9C)`
  (D3DXMatrixMultiply through 0x74A7C0 at 0x71439B), and root bones are
  built on `+0xFC` (0x714945: a bone without a parent uses `model+0xFC`).
  So a model whose animation is skipped keeps last frame's view-space bones:
  whenever the camera moves or turns, it is drawn where it was relative to
  the camera one frame earlier, i.e. distant models shake while the camera
  moves (every frame in combat, where the camera turns all the time). The
  same applies to its attachments.

Doing it correctly would mean re-transforming every bone matrix
(`model+0x94`, 64 bytes each) and every attachment of a skipped model by
`inverse(old +0xFC) x new +0xFC`, plus whatever else 0x714260 keeps in view
space (particle emitter and ribbon positions are updated from the bones in
the same function: 0x71AF20 / 0x71AE90), partly on the job thread. That
depends on structure offsets that are not verified and could crash or
corrupt drawing, so it was not forced into this build.

A safe subset exists: skip only when the camera's view matrix and the
model's own world matrix `+0xBC` did not change since its last animation
(then the stale view-space bones are exact), set the stamps of the model
and its attachments, never for the player / target / party / raid. It only
helps when the camera is still (an idle crowd in a city), not in combat,
so it is left as an option for later.

## 0.9.18 in game: wuMap, doodads, and what the models are

### Readings (0.9.18, ms per frame)

| | Stormwind, central square | calm outdoor spot |
|---|---|---|
| `worldRender` | 10.41 | 2.98 |
| `worldUpdate` | 3.50 | 0.79 |
| `wuMap` | 2.94 | 0.09 |
| `wuUnits` / `wuCamera` (5 calls) / `wuOther` | 0.35 / 0.19 / 0.01 | 0.04 / 0.25 / 0.40 |
| `wrScene` | 6.81 | 2.13 |
| `wrDoodads` | 2.22 | 0.58 |
| `wrModels` (3 calls) / `wrM2Animate` | 1.85 / 1.69 | 0.79 / 0.62 |
| `wrWorldPrep` (8 calls) | 0.80 | ~0 |
| M2 models in the scene, avg (max) | 238 (241) | 197 (198) |

Slowest Stormwind frame: 29.9 ms, `worldRender` 16.2, `wuMap` 3.23,
`wrDoodads` 6.91, `wrModels` 1.93, `wrM2Animate` 1.77, 241 models.

`wuMap` is 0.09 ms outdoors and 2.94 ms in Stormwind with about the same
model count (197 vs 240): it follows the city (WMO content), not models.

### a) What wuMap (0x66FD50) does every frame

0x66FD50 (`__fastcall(&cameraPos, &target, &x)`, `ret 4`, only caller
0x483297), in order (read from the disassembly unless marked):

| Call | What | City-dependent? |
|---|---|---|
| 0x672700 | stores the frame time in a 30-entry ring | no, trivial |
| 0x672730 | camera position -> globals: the chunk-index rectangle around the camera (0xC63274..0xC63280, sized by the far clip 0xC7B498), the camera point in 0xC62520.. | no, trivial |
| (inline) | 0xC6325C = "area rectangle changed"; advances 8 animated texture offsets (0xC5A480..) | no |
| 0x680BC0 | camera / view globals for CWorld (direction, normalised vectors, matrix math 0x7BDC40 / 0x7BC6A0, 0x6821F0, 0x6809C0) | no |
| 0x66FF60 | light / fog / day-night parameters (DayNight 0x6D48B0, 0x6D2210, 0x6D4920...), 0x71B6A0 | probably not (guess) |
| **0x698390** | **map update** (also called by world loading, 0x69446E / 0x694947), below | **yes** |
| 0x6D48B0 + inline | fog distance from the current light (0xC62964) | no |
| 0x68E930 | only if `[0xC7B2A4] & 0x2000000` and `[0xC7F288] != 15` | unknown |
| 0x67BE40 | `[0xC6326C]` update (weather / map object, guess) | unknown |

0x698390 (map update), in order:

- 0x6A6710, only when the area rectangle changed.
- 0x6B3890: unknown pass (0x6B4090, 0x6BA410, 0x6B98C0, 0x6A0330).
- **0x6985D0: ADT / chunk streaming.** Loops over every map chunk index in
  the rectangle around the camera. Per ADT area (flags `[0xC89F50 + i*8]`,
  area object `[0xC96318 + i*4]`): an area not loaded gets its async load
  started (0x6C2720) and, inside the inner rectangle (0xC7B2A8..0xC7B2B4),
  **is waited for** through 0x443BD0 (the client's "async object: wait /
  do it now": it moves the request to the front and finishes it on the
  main thread; the freeze log shows its completion callbacks running there).
  For a loaded area it creates the missing map chunks (`area + 0x278 + i*4`)
  with 0x6C2880: inside the inner rectangle always, outside only while less
  than 5 ms have passed since the loop started (0x42C010 = OsGetAsyncTimeMs).
  When everything is loaded it is only flag tests over the rectangle, the
  same far clip outdoors and in the city, so it should cost about the same
  in both (likely). It is where the long `wuMap` frames come from while
  moving into new terrain (freeze log: 365 samples under 0x48329C, mostly
  in 0x6985D0 and in async load callbacks).
- The progress callback `[0xC962E8]` (loading screen only).
- 0x698C50, 0x6984F0: unknown passes (0x7103D0, 0x6952A0, 0x69B350,
  0x698B30; 0x6A0510, 0x6A69F0, 0x6C1F70).
- **0x698720: which WMO / WMO group the camera is in.** Walks every map
  object instance of the loaded areas (TSList `[0xCA7DA4]`, link offset
  `[0xCA7D9C]`). For each whose bounding box contains the point
  0xC63240..0xC63248 (box test 0x699330): makes sure the WMO root is loaded
  (busy loop on 0x6A4A50 until `+0x1D4`), 0x698A30, then walks **every
  group** of that WMO (`+0x138`, next via `+0x130`). For each group whose
  box contains the point: loads it if needed (0x6A4A30), tests the camera
  point (0xC62520..) against the group box and flags it (0x6A4A90), and for
  a loaded group runs 0x695C00 (unless group flag 0x10) and 0x695AA0
  (unless flag 8) + 0x6A8730. 0x695AA0 goes into 0x694E90: a BSP / portal
  walk with matrix work (0x7BDC40, 0x7BDDB0, 0x7BCE30) and 0x6A77E0. Then,
  for an indoor WMO (`+0xC` sign bit) whose box contains the camera box
  (0xC7CB5C..), 0x6817C0. Outdoors no WMO box contains the camera, so this
  is a few box tests; in Stormwind the camera is inside the city WMO's box
  and many of its group boxes, so the group BSP walks run every frame.
  **This is the part that scales with the city (likely, about 70%: it fits
  the calm/city difference and the code; not measured yet).**
- 0x6989E0 (0x681A40), then 0x68AC60 and 0x68A1A0 (both empty).

So `wuMap` is streaming (0x6985D0: cheap when everything is loaded, the
cause of the spikes while loading), the current WMO / group / indoor test
(0x698720: the likely steady city cost), and small constant parts (camera,
light, fog, animated textures). No zone-name lookup and no sound emitter
calls in it.

Cache or throttle?

- 0x698720's inputs are the point 0xC63240.., the camera point 0xC62520..
  and the WMO list. With neither point changed since the last frame (a
  still camera) its answer is the same, so it could be skipped. But it is
  not a pure function: 0x6A4A90, 0x695C00 / 0x695AA0 and 0x6817C0 set group
  flags and state (the current group for lighting / indoor fog, probably),
  and 0x698A30 updates the current map object. Skipping it is safe only if
  that state persists between frames (not cleared each frame elsewhere),
  which is not verified. It also only helps while the camera is still (an
  idle city), not while moving or in combat. Throttling it to every Nth
  frame while moving risks a frame of lag in indoor/outdoor switching (fog,
  lighting, ambient sound).
- 0x6985D0's loop could skip areas known complete, but it is likely cheap
  already; its real cost is the synchronous waits (0x443BD0), which keep a
  hole from showing under the player: not a candidate.

Sub-counters to confirm it (0.9.19: built, not yet tested in game, code not
committed yet; under `wr_counters`; nested inside
`wuMap`, so not part of `wuOther`'s sum):

| Counter | Sites -> target |
|---|---|
| `wmCamera` | 0x66FE6A -> 0x680BC0 |
| `wmLight` | 0x66FE7D -> 0x66FF60 |
| `wmUpdate` | 0x66FE8D -> 0x698390 (contains `wmAreas` .. `wmPass4`) |
| `wmAreas` | 0x6983C2 -> 0x6985D0 (contains the next two) |
| `wmAreaWait` | 0x698689 -> 0x443BD0 (synchronous ADT area waits) |
| `wmChunkCreate` | 0x6986E6 -> 0x6C2880 (map chunks created) |
| `wmWmoGroups` | 0x6983EB -> 0x698720 (contains `wmWmoLoad`) |
| `wmWmoLoad` | 0x6987AA -> 0x6A4A50, 0x698886 -> 0x6A4A30 |
| `wmPass1` .. `wmPass4` | 0x6983BD -> 0x6B3890, 0x6983DD -> 0x698C50, 0x6983E4 -> 0x6984F0, 0x6983F2 -> 0x6989E0 |
| `wmTail` | 0x66FEFB -> 0x68E930, 0x66FF06 -> 0x67BE40 |

The sites inside 0x698390 are also reached from world loading (0x69446E,
0x694947); those calls count in the loading frames. All sites were checked
in WoW.exe (`E8` to the listed target). The site timer has 80 slots now
(72 used).

### b) Doodads

`wrDoodads` is two functions, each called only from CWorldScene's render:

- **0x683F80, terrain (ADT) doodads**: walks the visible list `[0xC7CAEC]`
  (filled by the cull), unlinks each, runs its optional callback `+0x174`,
  copies its world matrix into the model (0x710620: 16 dwords) and, when
  `[0xC7B2A4] & 1`, computes a distance fade by size class (`+0x68` against
  the fade distances at 0x810188..0x8101A8, scaled by the far clip). Large
  doodads and those at full alpha reach 0x68414D; faded-out ones are
  skipped (0x684187). From 0x68414D: 0x710B90(1) **links the model into the
  M2 scene list** (`[model+0x2C]+0x20`, the list `wrM2Animate` counts; it
  returns at once if already linked), 0x710C50(1), 0x7134B0 (lighting
  callback 0x672A20), 0x710CB0(alpha).
- **0x683DD0, WMO doodads** (doodads of the visible WMO groups): walks
  `[0xC7CB10]`, unlinks each, sets its lighting callback and calls its
  callback `+0xB4` = 0x672D20 with 1 (0x710B90(1) / 0x710C50(1): queued);
  then, for doodads with flag `0x400` (not `8`) and a loaded model,
  0x6D78F0 -> **0x6D7920, a heavy per-doodad function** (0x220-byte frame,
  matrix work, 0x7C1450) that runs only while the `shadowLOD` CVar ("Unit
  shadow LOD", default 1, not set in Config.wtf) is 1: a shadow pass for
  those doodads (likely). Then it walks `[0xC7CB4C]` and calls the same
  callback with 2 (0x710B90(0) / 0x710C50(0): hidden) for the WMO doodads
  that left the view.

Per doodad, 0x683F80's own work is a few dozen instructions plus pointer
chasing over scattered heap nodes (the doodad def and its CM2Model): well
under 1 µs (likely). The doodads' animation and drawing are not in
`wrDoodads`: they are in `wrM2Animate` / `wrModels` with the units.

Since every queued doodad is in the M2 scene list (240 models), 2.22 ms
over at most ~240 queued doodads would be ~9 µs each, far more than the
code above. So either the lists walked are much longer than what gets
queued (doodads in view but faded out, or a long hide list), or the time is
in 0x6D7920 (`shadowLOD`) or in the `+0x174` callback (not identified).
Which one is not settled statically (low confidence). 0.9.19 measures it:
`wrDoodadsWmo` (0x683DD0's part of `wrDoodads`, also counted in
`wrDoodads`) and two gauges, in the bytes of `wrDoodads` (ADT doodads in
0x683F80's list) and of `wrDoodadsWmo` (WMO doodads in 0x683DD0's show
list), read when map objects 0x684840 (0x6812B6) return, right before the
doodads. `/dperf wr` prints them as "doodads per frame: terrain N, WMO M".

The 6.9 ms spike: the model count is ~240 in the average and in the slowest
frame, so the spike is not more doodads drawn. The waits on this path are
model-loading ones (0x710520 / 0x443BD0, the client's wait helper, from
the lighting setup of a model with no data yet), so the spike likely comes
from doodads whose model was still loading (medium-low confidence). The
same frame's `modelOpen` / `modelProcess` / `fileRead` counters would show
it (PerfLog, or the freeze log for frames over its threshold).

**perf_boost** (loaded before ducielperf) patches 0x68414D (6 bytes, a jump
to its handler 0x1001FDC0; found in perf_boost.dll's init list next to its
0x483460 detour): it calls its filter with the doodad def; on "render" it
calls 0x710B90(1) / 0x710C50(1) and jumps back to 0x684153, otherwise it
calls 0x710B90(0) / 0x710C50(0) (unqueue) and jumps to 0x684187 (skip).
The filter says "render" whenever its distance is -1, and
**`PB_DoodadRenderDist` and `PB_DoodadRenderDistInCitiesAndRaids` are both
-1 in this install** (perf_boost.log, 2026-11-20 03:09): the filter is off.
It covers only 0x683F80 (terrain doodads), **not 0x683DD0 (WMO doodads)**:
nothing else in perf_boost.dll points into 0x683DD0..0x683F7C (searched).
The 0.9.19 timers do not touch 0x68414D (0x6812C0 / 0x6812C5 are the calls
into the two functions), so there is no conflict; the timers include
perf_boost's handler time.

### c) Of the ~240 M2 models, how many are doodads?

Not readable from 0.9.18. What the code shows: the M2 scene list holds
every model queued this frame, and both doodad paths queue through
0x710B90(1), the call units use too. So models = queued doodads + units
(and other queued models: attachments, spell models). Outdoors, 197 models
with few units around means most are doodads (trees, rocks); in
Stormwind's square the 240 are likely mostly the city's WMO doodads plus
the players around (guess). 0.9.19's gauges give the split: units and
others ~= `wrM2Animate` bytes - `wrDoodads` bytes - `wrDoodadsWmo` bytes
(the doodad side is an upper bound: some of 0x683F80's list is faded out
and not queued).

### Optimization candidates (not implemented), ranked

| # | Candidate | Expected gain (Stormwind) | Risk | Confidence |
|---|---|---|---|---|
| 1 | Measure first: 0.9.19, `/dperf wr 6` at the same Stormwind spot and outdoors | - | none (measuring only) | - |
| 2 | perf_boost's own doodad distance, `PB_DoodadRenderDistInCitiesAndRaids` (e.g. 150-250 yd) and `PB_DoodadRenderDist`. No code | terrain doodads only (their share of `wrDoodads` plus their animate / draw): small in Stormwind if its doodads are mostly WMO ones, more outdoors (0.5-1.5 ms in forests) | none (pops distant props) | medium |
| 3 | `/console shadowLOD 0`, compare `wrDoodadsWmo`: skips 0x6D7920 for flagged WMO doodads (it is also the unit shadow LOD) | up to most of `wrDoodadsWmo`, if 0x6D7920 is its cost | visual (shadows), reversible | low-medium |
| 4 | WMO doodad distance filter in ducielperf, perf_boost's idea for 0x683DD0 (beyond N yards, take the hide path of 0x672D20 instead of the show path) | WMO doodads beyond N: their `wrDoodadsWmo` + animate + draw share, plausibly 1-2 ms in Stormwind | low-medium (hide exactly as the client's hide path does) | medium, pending the counts |
| 5 | Skip 0x698720 (WMO group / indoor test) while the player and camera points are bit-identical to the last frame | up to ~2.5 ms of `wuMap`, only while the camera is still | medium: its side effects (group flags, current WMO, 0x6817C0) must persist; verify first | medium that it is the cost, low that skipping is safe |
| 6 | Throttle 0x698720 to every 2nd-4th frame | ~1.5-2 ms of `wuMap` | medium-high: a frame of lag in indoor/outdoor (fog, lighting, sound) | low |

Not candidates: the 0x6985D0 synchronous waits (removing them shows holes
in the terrain) and the light / camera parts of `wuMap` (small, constant).

## 0.9.19 in game: wmPass3, wmTail and the WMO doodads

### Reading (Stormwind, 0.9.19, ms per frame, 60 fps)

`worldRender` 9.61; `worldUpdate` 4.03 = `wuUnits` 0.32 + `wuCamera` 0.18 +
`wuMap` 3.52. `wuMap` = `wmCamera` 0.02 + `wmLight` 0.04 + `wmUpdate` 2.75
+ `wmTail` 0.72. Inside `wmUpdate`: `wmAreas` 0.05 (no area wait, no chunk
created), **`wmWmoGroups` 0.05**, `wmPass1` 0.03, `wmPass2` 0.00,
**`wmPass3` 2.60**, `wmPass4` 0.02. Scene 5.49: `wrModels` 1.42,
`wrM2Animate` 1.30, `wrDoodads` 1.60 (`wrDoodadsWmo` 1.59), `wrWorldPrep`
0.68 (8 calls), `wrWeather` 0.25 (raining). 44 terrain and 156 WMO doodads
per frame, 215 M2 models. Slowest frame 19.9 ms: `worldRender` 12.0, `wuMap`
3.98, `wmPass3` 2.58, `wmTail` 1.22, `wrWeather` 2.25.

The 0.9.18 guess (the WMO group test 0x698720 is the city cost) was wrong:
it is 0.05 ms. The cost is `wmPass3`, `wmTail` and the WMO doodads.

### wmPass3 = 0x6984F0: every map chunk around the camera, every frame

Read from the disassembly:

- 0x6984F0 walks the loaded ADT areas (TSList `[0xC96088]`, link offset
  `[0xC96080]`, area = `[node + 4]`). An area outside the ADT rectangle (the
  chunk rectangle 0xC63274..0xC63280 shifted right by 4) is unloaded
  (0x6A0510, 0x6A69F0). Every other area goes to **0x6C1F70(area, this)**.
- 0x6C1F70 walks that area's map chunks (list `area + 0x274`, offset
  `area + 0x26C`). A chunk outside the chunk rectangle is freed (0x6A0510,
  0x6A6A00); **every chunk inside it gets 0x6AFAD0**.
- 0x6AFAD0, per chunk:
  - distance from the chunk to the camera plane -> `+0x78`, and the chunk's
    LOD level `+0xB8` (3, or 2 when closer than 77 yd with `[0xC7B2A4] & 4`);
  - `+0xAC += frame time` (time since the chunk was last drawn; the renderer
    resets it, probably). Past 1 s the chunk's detail doodads `+0xC0` may be
    released (0x6B2900 / 0x6B28E0), past 5 s they are freed (0x6B2030) and
    its buffer list `+0x14C` is queued for release (0x6AE9A0: a
    main-thread-only release queue at 0xCA82F4);
  - the same timer per liquid layer (`+0x118..+0x124`, `+0x30`), released
    after 5 s (0x68CD50, release queue 0xC81B80);
  - when the chunk's box is inside **the frustum's bounding box**
    (0xC7CB5C..0xC7CB70: the box around the 8 frustum corners, set at
    0x680E65): 0x6818B0 puts the chunk in one of 32 depth buckets (0xC7BD40
    + i*0x6C; bucket = distance along the camera direction x 0.03, so
    33-yard slices). Then for each WMO reference of the chunk (`+0xE4`)
    whose WMO has flag `+0xC` bit 7 and a model, 0x6816F0 moves that WMO
    into its bucket (unlink + link, even when another chunk already placed
    it this frame), and each liquid layer whose box overlaps the frustum
    box goes into its bucket (0x68DF40 box copy, 0x681970).

Each step is a few dozen instructions; nothing is quadratic and nothing
waits. The cost is the **number of chunks** times the cache misses per
chunk (the chunk object is over 0x850 bytes and 0x6AFAD0 touches about six
of its cache lines).

**How many chunks**: the chunk rectangle is computed by 0x672730 from the
far clip `[0xC7B498]`: half width = 2 + (1 + round(0.03 x farclip)) chunks
(0x6725E9, at least 8). This client's Config.wtf has **`farClip 2200`**
(the stock options slider stops at 777):

| farClip | rectangle | chunks walked per frame (once loaded) |
|---|---|---|
| 777 | 53 x 53 | ~2 800 |
| 1000 | 67 x 67 | ~4 500 |
| 1500 | 97 x 97 | ~9 400 |
| 2200 | 139 x 139 | ~19 300 |

2.6 ms / 19 300 chunks = 135 ns per chunk, about what six cache misses
cost. So **wmPass3 follows the far clip: it grows with farClip squared**.
Confidence: high for the mechanism (read from the code), medium for the
numbers until 0.9.20 counts the chunks in game (the running client's memory
could not be read from outside: access denied). Why the calm outdoor spot
had `wuMap` 0.09 ms is not verified: fewer areas loaded there (coast, map
edge) or a smaller far clip at the time are the likely reasons. The city
adds to it through the frustum-box branch (WMO references, canal liquid),
which runs only for chunks inside the frustum's box.

Does the result change between frames? Partly. Distance, LOD and bucket
placement depend on the camera; the unseen timers advance every frame. With
a still camera the bucket work repeats the same way, but where the buckets
are emptied (each frame or not) is not verified, so skipping chunks is not
known to be safe.

### wmTail: 0x68E930 (particle field) + 0x67BE40

- 0x68E930 (object `[0xC63180]`, only with `[0xC7B2A4] & 0x2000000` and
  `[0xC7F288] != 15`): a field of up to 4000 points (16 bytes each, count
  `+0xFA00`, box size `+0xFA1C`) moved by the camera's movement and by the
  wind (0x68E4F0), and wrapped around the camera: the particulate / weather
  volume drawn by `wrWeather` / `wrParticulates` (likely). About 30 x87
  operations per point: roughly 0.1-0.3 ms at 4000 points.
- 0x67BE40 (object `[0xC6326C]`): walks two lists of timed objects
  (0x67C150: expired ones are removed and freed, 0x646430), then some work
  around the active player (0x468550 / 0x468460) with virtual calls. Not
  identified.

`wmTail` was 0.72 ms on average and 1.22 ms in the frame where `wrWeather`
was 2.25 ms, so rain likely makes it more expensive (medium-low
confidence). 0.9.20 splits it: `wmTailParticles` is the 0x68E930 part.

### The ~10 µs per WMO doodad

What 0x683DD0 does for each WMO doodad it shows (156 per frame): unlink,
0x710B90(1) (link into the M2 scene list, about 10 instructions), 0x710C50
(store a flag), 0x7134B0 (store the lighting callback: 2 stores), the
doodad's callback `+0xB4` (0x672D20: the same two calls again). Then, **for
doodads with flag 0x400 (and not 8) whose model is loaded: 0x6D78F0, which
calls 0x6D7920 when `[0x86F5B4]` (shadowLOD) is 1**. 0x6D7920 has a
0x220-byte frame. It takes the model's bounds (0x711A20), builds 8 corners
(0x4549A0), their bounding box (0x7C1450), does matrix work (0x7BE6D0
twice) and calls 0x6D6E50 / 0x5F8D20: the projected shadow setup for that
doodad, likely. Everything else per doodad is well under 1 µs. So 1.59 ms /
156 = 10 µs per doodad points at 0x6D7920 (medium-high confidence; how many
of the 156 have flag 0x400 is not known). 0.9.20 times it as
`wrDoodadShadow` (calls = flagged doodads).

### 0.9.20 counters (measuring only, not tested in game yet)

| Counter | Site -> target | Setting |
|---|---|---|
| `wmChunks` | 0x6C1FDF -> 0x6AFAD0 (calls = chunks updated per frame) | `wr_deep` |
| `wmChunkSort` | 0x6AFCA6 -> 0x6818B0 (chunks in the frustum box) | `wr_deep` |
| `wmChunkWmo` | 0x6AFCE7 -> 0x6816F0 (WMO references re-bucketed) | `wr_deep` |
| `wmChunkLiquid` | 0x6AFDDA -> 0x681970 (liquid layers bucketed) | `wr_deep` |
| `wmTailParticles` | 0x66FEFB -> 0x68E930 (also counted in `wmTail`) | `wr_counters` |
| `wrDoodadShadow` | 0x683EC3 -> 0x6D78F0 (inside `wrDoodadsWmo`) | `wr_counters` |

The four `wmChunk*` sites run thousands of times per frame, so they sit
behind a new setting, `wr_deep` (default off). While it is on, the timing
itself (two QPC reads per call, ~50 ns) adds about 1 ms to `wmPass3` at
19 000 chunks: read their call counts and their shares, not the absolute
`wmPass3`. `/dperf wr` also prints the far clip and the chunk rectangle
(`DucielPerf_ReportInfo`, read from 0xC7B498 / 0xC63274..0xC63280).

All sites were checked in WoW.exe (`E8` to the listed target). 77 of the
80 site timer slots are used.

### Optimization candidates (none implemented), ranked

| # | Candidate | Expected gain (Stormwind) | Risk | Confidence |
|---|---|---|---|---|
| 1 | **Lower `farClip`** (`/console farclip 1000`, or 1200-1500). No code. `wmPass3` shrinks with the square of the far clip, and so do the terrain cull, streaming and drawing | `wmPass3` 2.6 -> ~0.6 ms at 1000 (~2 ms), plus render time | none: visual only (less distant terrain), reversible | high for wmPass3 (mechanism read from code); confirm with one `/dperf wr` per value |
| 2 | `/console shadowLOD 0`, compare `wrDoodadsWmo` / `wrDoodadShadow` | up to ~1.5 ms (most of `wrDoodadsWmo`) if 0x6D7920 is its cost | visual (doodad and unit blob shadows), reversible | medium-high once `wrDoodadShadow` is read |
| 3 | Far-chunk throttle in ducielperf: run 0x6AFAD0 for chunks farther than N yards (or outside the frustum box) only every k-th frame, adding k frames' time to their timers | most of `wmPass3` without lowering the far clip (~1.5-2 ms at 2200) | medium: distance / LOD a few frames old for far chunks; if the depth buckets are emptied each frame (not verified), a far chunk could miss its bucket on skipped frames | medium |
| 4 | WMO doodad distance filter (0.9.18 candidate 4): take 0x672D20's hide path beyond N yards | the share of WMO doodads beyond N in `wrDoodadsWmo` + animate + draw | low-medium | medium |
| 5 | Skip 0x6816F0 for a WMO already bucketed this frame (big city WMOs are referenced by hundreds of chunks) | small: the `wmChunkWmo` share only | low-medium (today the last placement wins; keeping the first changes the bucket) | low until `wmChunkWmo` is read |

Not candidates: `wmWmoGroups` (0.05 ms), the streaming loop `wmAreas`
(0.05 ms once loaded), `wmTail`'s particle field (small, and it is the
weather the player sees).

Next measurements: `/dperf wr 5` at the same Stormwind spot with
`wr_deep 1` (for the counts), then `/console farclip 1000` and
`/console shadowLOD 0`, one at a time, each with `/dperf wr 5`.

## 0.9.20 in game: far clip, per-chunk counts and doodad shadows

Stormwind, Trade District (x -8846.2, y 646.9), same spot for all four runs,
2026-11-20 13:12-13:14, `/dperf wr 5` each. Raw reports:
[archive/data/stormwind-2026-11-20-reports.log](archive/data/stormwind-2026-11-20-reports.log).
Runs 3 and 4 keep the far clip of run 3.

| ms/frame (calls) | 1: baseline | 2: `wr_deep 1` | 3: `farclip 1000` | 4: + `shadowLOD 0` |
|---|---|---|---|---|
| time | 13:12:59 | 13:13:34 | 13:13:56 | 13:14:16 |
| far clip, chunk rectangle | 2200, 139 x 139 (19321) | 2200, 139 x 139 (19321) | 1000, 67 x 67 (4489) | 1000, 67 x 67 (4489) |
| fps | 44.5 | 33.1 | 59.2 | 60.0 |
| worldRender | 15.15 | 22.35 | 9.31 | 8.11 |
| worldUpdate | 4.79 | 12.37 | 1.69 | 1.59 |
| wuMap | 4.07 | 11.54 | 1.12 | 1.08 |
| wmPass3 | 3.74 | 11.20 | 0.89 | 0.86 |
| wmChunks / Sort / Wmo / Liquid | - | 9.99 (19321) / 0.50 (9292) / 3.54 (58703) / 0.13 (2508) | - | - |
| wmTail / wmTailParticles | 0.01 / 0.00 (0) | 0.01 / 0.00 (0) | 0.01 / 0.00 (0) | 0.01 / 0.00 (0) |
| wrScene | 10.22 | 9.84 | 7.48 | 6.39 |
| wrModels | 2.99 | 2.88 | 3.05 | 3.00 |
| wrM2Animate | 2.46 | 2.45 | 2.45 | 2.56 |
| wrDoodads | 2.89 | 2.57 | 1.55 | 0.42 |
| wrDoodadsWmo | 2.88 | 2.56 | 1.54 | 0.41 |
| wrDoodadShadow | 2.36 (82.5) | 2.07 (71.0) | 1.08 (71.1) | 0.00 (74.1) |
| wrWorldPrep | 1.56 | 1.64 | 0.15 | 0.14 |
| wrWeather | 0.00 | 0.00 | 0.00 | 0.00 |
| doodads terrain / WMO | 46 / 187 | 46 / 175 | 46 / 175 | 46 / 178 |
| M2 models (avg) | 247 | 235 | 235 | 238 |
| slowest frame | 29.1 (worldRender 19.5, wmPass3 4.83) | 36.5 (27.7, wmPass3 13.54) | 21.7 (12.6, wmPass3 1.20) | 19.0 (9.6, wmPass3 0.97) |

What it shows:

- **wmPass3 is a loop over every map chunk of the square around the camera.**
  It visits the whole far-clip square (139 x 139 = 19321 chunks at 2200)
  every frame, not only the chunks in view. `wmChunks` counts 19321 calls a
  frame, and 9292 of them reach the frustum-box sort. With far clip 1000 the
  square is 4.3 times smaller (4489 chunks), and wmPass3 drops by about as
  much (3.74 -> 0.89 ms). The cost goes with the square of the far clip.
  `wmChunkWmo` (58703 indoor WMO refs a frame) is the largest part of a chunk's update.
- **`wr_deep` costs its own time:** 4 thunks run ~90,000 times a frame, which
  adds ~7.5 ms to wmPass3. Use it for the counts only; read the times from a
  run without it.
- **The far clip also shrinks wrWorldPrep** (1.56 -> 0.15 ms) and the WMO
  doodad shadows (2.36 -> 1.08 ms: fewer doodads in range). worldRender goes
  from 15.15 to 9.31 ms. Runs 3 and 4 reach 59-60 fps, which is probably the
  frame cap, so their fps understates the gain.
- **`shadowLOD 0` removes the doodad shadow setup completely:** wrDoodadShadow
  0.00 ms for the same 74 calls a frame (the call returns at once), wrDoodads
  1.55 -> 0.42 ms.
- **wmTail was 0.01 ms in every run, with 0 particle calls.** No particle field
  was active at that time, so 0.9.19's 0.72 ms wmTail was probably weather or
  particulates from that moment.
- wrModels / wrM2Animate (~3.0 / ~2.5 ms for ~240 models) do not depend on
  the far clip: they are the units and doodads near the square.

Leads for the next version, not built:

1. Clip wmPass3's chunk loop to the circle (or the view frustum) inside the
   far-clip square. A circle alone visits 21% fewer chunks than the square. It
   must keep whatever the loop does for chunks outside the view (streaming,
   timestamps), so 0x6AFAD0 has to be read first.
2. `shadowLOD 0` is a free 1-2.4 ms in Stormwind. Suggest it in the README
   (it is a client CVar, not a DLL setting).
