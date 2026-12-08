# Asset audit: M2 per-frame cost in OctoWoW's data

Offline scan of `D:\OctoWoW\Data` (1.12.1 client, 19 archives) with
`tools/assetaudit`, follow-up to the asset audit lever in
[wow-1.12-performance-horizons.md §4.6](wow-1.12-performance-horizons.md).
No client code involved; everything below is read from the files.

- Full table (13,824 models, one row each, all columns):
  [asset-audit-models.csv](asset-audit-models.csv).
- Textures (79,841 BLPs, final version of each) are written to
  `build/assetaudit/textures.csv` by the same run (7 MB, not committed).

```
tools/assetaudit/build.sh
tools/assetaudit/assetaudit.exe scan 'D:\OctoWoW\Data' docs/asset-audit-models.csv build/assetaudit/textures.csv build/assetaudit/top.md
tools/assetaudit/assetaudit.exe verify 'D:\OctoWoW\Data' 'model.MPQ|Character\Human\Male\HumanMale.m2'
```

The scan takes ~6 s.

## Method

**Patch chain.** Archives are searched in the client's order: `patch-O`,
`patch-5` .. `patch-1`, `patch.MPQ`, then the base archives (`model`,
`texture`, `wmo`, `terrain`, `misc`, `interface`, `base`, `dbc`, `fonts`,
`sound`, `speech`, `backup`). The first archive that has a live (not deleted)
copy wins. M2 names come from every archive's `(listfile)`. `patch-*.mpq` are
labelled **octowow**, `patch.MPQ` and the base archives **stock**.
`overrides_stock` = an OctoWoW file replaces one that stock also ships.

**Measured per model** (view 0, the 256-bone profile modern GPUs use):
bones; animated bones (any translation/rotation/scale track with more than one
key, or a billboard flag); vertices; triangles; submeshes; batches (texture
units = draw calls); particle and ribbon emitters; lights; sequences;
hard-coded textures (resolved through the same chain; size, encoding, mip
levels, estimated GPU bytes) and replaceable textures (set from DBCs at run
time, not resolved).

**Cost index** (ranking only; the weights are expected, not measured):
`anim_bones + 10 x batches + 20 x particle emitters + 10 x ribbons + vertices / 200`,
in "one animated bone" units. A draw call is assumed to cost about ten bone
updates and an emitter about twenty (simulation plus its own draw). The CSV
has every raw column, so re-rank with other weights if a measurement
contradicts these. Emitter cost really depends on emission rate and particle
lifetime, which the index ignores.

**Caveats.**
- Player model batches count every geoset (hair styles, facial hair, all
  armour variants), not the 10-15 actually drawn for one character. Compare
  player models with each other, not with creatures.
- Armour on characters is mostly textures composited onto the body
  (`Item\TextureComponents`), plus the M2s in `Item\ObjectComponents`
  (helms, shoulders, weapons, shields, capes) which are ranked here.
- "Bosses" cannot be told apart from other creatures without the DBCs; boss
  models are named where they show up.

## Format check (M2 version 256)

Header offsets were checked on known stock and OctoWoW files before the scan
(`assetaudit verify`):

- The header is 0x144 bytes: OctoWoW files put the name string at 0x144
  (324), stock files at 0x150 (stock pads to 16 bytes).
- Sorting the header's (count, offset) pairs by offset gives the stride
  between arrays. In the tightly packed OctoWoW files it matches the expected
  element size exactly: sequences 68, vertices 48, playable lookup 4,
  collision vertices/normals 12, all u16 lookups 2. Bones (108), views (44),
  textures (16) and attachments (48) are followed by their own key/name data,
  so the stride is larger, as it should be.
- Element checks over the whole scan: every bone's parent is -1 or a valid
  bone and all 9 key arrays lie inside the file (confirms the 108-byte bone
  with 28-byte pre-WotLK tracks); every submesh's vertex/index range fits in
  its view (confirms the 32-byte pre-BC submesh); every batch's submesh and
  texture index is in range (confirms the 24-byte texture unit). All pass,
  apart from the 7 broken files listed below.
- Version 257 uses the same layout (33 files, including stock `patch.MPQ`
  ones such as `Creature\Cupid\Cupid.m2`), all pass the checks, so it is
  accepted.
- Stock models have 4 views. They have the same geometry and differ only in
  max bones per draw (256 / 75 / 53 / 21 on stock `HumanMale.m2`), so they
  are hardware profiles, not distance LOD. OctoWoW's HD models ship one view
  (256). That costs nothing on current GPUs.

## Findings

**Where the final files come from.** 13,824 M2s. 9,528 resolve to stock
(`model.MPQ` 7,117, `patch.MPQ` 2,383, `interface.MPQ` 28) and 4,296 to
OctoWoW patches (`patch-3` 2,178, `patch-4` 2,036, `patch-O` 59, `patch-5`
23). Only 188 OctoWoW files override a stock one; the other 4,108 are new
models (TBC/later-era weapons, mounts, doodads). Mean cost index: OctoWoW 61,
stock 41.

**Player models: all 22 are OctoWoW HD (patch-4), and they are the biggest
lever in raids.** Every race/sex model resolves to `patch-4.mpq`. Against
stock `model.MPQ`:

| model | bones (animated) stock -> HD | vertices stock -> HD | batches stock -> HD |
|---|---|---|---|
| HumanMale | 119 (54) -> 138 (78) | 3,179 -> 4,675 | 57 -> 57 |
| HumanFemale | 117 (52) -> 122 (76) | 4,189 -> 6,174 | 63 -> 64 |
| OrcMale | 128 (57) -> 137 (79) | 2,724 -> 3,723 | 57 -> 62 |
| TaurenMale | 135 (68) -> 145 (89) | 2,737 -> 3,713 | 70 -> 72 |
| NightElfFemale | 141 (73) -> 147 (88) | 2,417 -> 3,645 | 40 -> 40 |

About +40% animated bones and +40-50% vertices per character, while draw
calls barely change. With 40 players plus pets on screen that is roughly
1,000 extra animated bones per frame. This feeds directly into the M2 animate
path (0x714260 / 0x718960), which is single-threaded x87 code. It argues for
the animation LOD and SIMD bone levers (§4.1b, §4.2) more than for asset
fixes. Which of the extra bones matter only up close (face, fingers) was
not checked; if most do, distance-based animation LOD recovers the cost
without touching the assets.

**Mounts are the worst OctoWoW creatures.** 110 of the 369 OctoWoW creature
models are mounts, and they lead the creature list:
`mechadevilsaurmount` (57 emitters, 170 bones, 13k verts),
`rabbitmount` (366 bones, 40 emitters), `DragonhawkMountHoly`
(317 bones / 263 animated, 18k verts, a 19 MB file, 1024x1024 glow texture),
`lunarsnakemount`, `squirrelflyingmount`, `gallywixmechmount`. Each one
costs more than a stock raid boss (Kel'Thuzad 1,198, Lich 1,135). In a city
or a raid entrance with dozens of mounted players these dominate. Cutting
their particle emitters, or giving them a reduced variant, is the cheapest
asset fix on the list, and the server team can ship it.

**Bosses (stock).** `KelThuzad` (98 batches), `Lich` (91), `Thunderaan`,
`DreadLord` (84 batches), `Taerar` (39 emitters) are the expensive stock
boss models: high batch counts from many submeshes. OctoWoW reskins in
patch-3 (`WaterElemental_Red`, `phoenix`, `FrostLord`) carry the same costs.

**Spell effects are mostly stock.** The top spell models are stock impact
effects with 25-34 particle emitters each (`Ice_ImpactDD_Uber_Chest` 33,
`Firecrackers_Thrown` 34, `Holy_ImpactDD_Uber_Chest` 25). The worst OctoWoW
one is `Spells\FireSoaked_Explosion.m2` (patch-4, 19 emitters). Raid-wide
impact spam is an engine-side matter (emitter budget / culling), not an
asset fix.

**Armour and weapons.** The expensive ones are particle weapons: Hellfire /
Stratholme rifles and shotguns (14 emitters), raid priest helm
`Helm_Robe_RaidPriest_E_01_BeM/BeF` (11 emitters on a helm that every
priest in the set wears), the epic hunter bows (9 emitters, 37 animated
bones). Two OctoWoW patch-3 models (`Staff_2H_Outerend`,
`Firearm_2H_Rifle_Ulduar_D_01`) have 26 batches and 7,592 vertices each,
5-10x a stock weapon.

**Doodads are stock.** Scholomance floor candles (57-60 emitters, ~95
billboard bones each), `OracleTreeBank` (118 emitters), `KarazahnStarlab`
(68 emitters) top the whole scan. Only one OctoWoW doodad ranks:
`EPL_PVPFlags_NorthFort.m2` (54 emitters).

**Textures are not the problem.** Every 3D texture (character, creature,
item, spell, world) has a mip chain. The only BLPs without mips are UI and
map textures (`Textures\Minimap`, `Interface\WorldMap`, shop/transmog
frames), which is normal for 2D. OctoWoW textures average ~1.5x the pixels of
stock ones (character 13k vs 9k px mean). Only six BLPs are 1024 px or
larger. GPU memory for M2 textures is not a per-frame driver here.

**Broken or unloadable files in OctoWoW patches** (worth reporting to the
server team):
- TBC-format models a 1.12 client cannot parse: `CREATURE\panda\Jadepandacub.M2`
  (v264), `world\Expansion01\...\bt_vines02.m2` (v264),
  `CREATURE\Serpent\SerpentRuby.m2` (v262), all patch-4;
  `Spells\FooSmoke.m2` (patch-O, version 0).
- Batches pointing past the texture lookup table (expected: wrong texture or
  a read out of bounds): `helm_pirate_hum`, six `helm_scarfmask*` variants
  (patch-3), `UI_Goblin.m2` (patch-3).
- 168 OctoWoW models (3 stock) reference hard-coded textures that exist in no
  archive (132 distinct BLPs, `missing` rows in textures.csv).
- Stock `patch.MPQ` has 24 zero-byte M2 stubs (quivers, a flower); they
  are harmless.

## Top 50 by cost index (10 per group)

"P/R" = particle / ribbon emitters. "textures" = hard-coded textures found
(largest, count without mips). Player models have no hard-coded textures
(skin is replaceable).

### Player models

| # | model | archive | cost | bones (anim) | batches | emitters P/R | verts | textures (max, no-mip) |
|---:|---|---|---:|---:|---:|---:|---:|---|
| 1 | `Character\Tauren\Male\TaurenMale.m2` | patch-4.mpq (overrides stock) | 828 | 145 (89) | 72 | 0/0 | 3713 | 0 (0x0, 0) |
| 2 | `Character\BloodElf\Female\BloodElfFemale.M2` | patch-4.mpq | 752 | 162 (117) | 60 | 0/0 | 6980 | 0 (0x0, 0) |
| 3 | `Character\Human\Female\HumanFemale.M2` | patch-4.mpq (overrides stock) | 747 | 122 (76) | 64 | 0/0 | 6174 | 0 (0x0, 0) |
| 4 | `Character\Dwarf\Male\DwarfMale.M2` | patch-4.mpq (overrides stock) | 743 | 148 (80) | 64 | 0/0 | 4567 | 0 (0x0, 0) |
| 5 | `Character\Orc\Male\OrcMale.M2` | patch-4.mpq (overrides stock) | 718 | 137 (79) | 62 | 0/0 | 3723 | 0 (0x0, 0) |
| 6 | `Character\BloodElf\Male\BloodElfMale.m2` | patch-4.mpq | 703 | 152 (101) | 57 | 0/0 | 6435 | 0 (0x0, 0) |
| 7 | `Character\Gnome\Male\GnomeMale.m2` | patch-4.mpq (overrides stock) | 677 | 127 (85) | 57 | 0/0 | 4310 | 1 (256x256, 0) |
| 8 | `Character\Human\Male\HumanMale.m2` | patch-4.mpq (overrides stock) | 671 | 138 (78) | 57 | 0/0 | 4675 | 0 (0x0, 0) |
| 9 | `Character\Goblin\Female\GoblinFemale.m2` | patch-4.mpq (overrides stock) | 668 | 156 (108) | 50 | 0/0 | 11908 | 1 (128x128, 0) |
| 10 | `Character\Troll\Male\TrollMale.m2` | patch-4.mpq (overrides stock) | 646 | 130 (81) | 54 | 0/0 | 5012 | 0 (0x0, 0) |

### Armour and weapons

| # | model | archive | cost | bones (anim) | batches | emitters P/R | verts | textures (max, no-mip) |
|---:|---|---|---:|---:|---:|---:|---:|---|
| 1 | `Item\ObjectComponents\Weapon\Firearm_2H_Rifle_Hellfire_D_01.m2` | patch-3.mpq | 344 | 18 (1) | 6 | 14/0 | 687 | 9 (512x512, 0) |
| 2 | `Item\ObjectComponents\Weapon\Staff_2H_Outerend.m2` | patch-3.mpq | 298 | 1 (0) | 26 | 0/0 | 7592 | 22 (512x512, 0) |
| 3 | `Item\ObjectComponents\Weapon\Firearm_2H_Rifle_Ulduar_D_01.m2` | patch-3.mpq | 298 | 1 (0) | 26 | 0/0 | 7592 | 22 (512x512, 0) |
| 4 | `ITEM\ObjectComponents\WEAPON\Firearm_2H_Shotgun_B_01.m2` | patch.MPQ | 294 | 20 (3) | 1 | 14/0 | 146 | 4 (512x512, 0) |
| 5 | `ITEM\ObjectComponents\WEAPON\Firearm_2H_Rifle_Stratholme_D_01.m2` | patch.MPQ | 293 | 18 (1) | 1 | 14/0 | 455 | 4 (512x512, 0) |
| 6 | `Item\ObjectComponents\Head\Helm_Robe_RaidPriest_E_01_BeM.M2` | patch-3.mpq | 282 | 12 (1) | 6 | 11/0 | 129 | 2 (64x64, 0) |
| 7 | `Item\ObjectComponents\Head\Helm_Robe_RaidPriest_E_01_BeF.M2` | patch-3.mpq | 282 | 12 (1) | 6 | 11/0 | 129 | 2 (64x64, 0) |
| 8 | `ITEM\OBJECTCOMPONENTS\WEAPON\bow_1h_hunterepic2.m2` | patch-4.mpq | 251 | 41 (37) | 3 | 9/0 | 727 | 4 (128x128, 0) |
| 9 | `ITEM\ObjectComponents\WEAPON\Bow_1H_HunterEpic.m2` | patch.MPQ | 249 | 41 (35) | 3 | 9/0 | 727 | 4 (128x128, 0) |
| 10 | `Item\ObjectComponents\Weapon\sword_1h_miev_d_01.m2` | patch-3.mpq | 233 | 10 (0) | 5 | 9/0 | 542 | 3 (128x128, 0) |

### Spell effects

| # | model | archive | cost | bones (anim) | batches | emitters P/R | verts | textures (max, no-mip) |
|---:|---|---|---:|---:|---:|---:|---:|---|
| 1 | `SPELLS\Firecrackers_Thrown.m2` | patch.MPQ | 708 | 36 (16) | 1 | 34/0 | 468 | 4 (512x512, 0) |
| 2 | `Spells\Ice_ImpactDD_Uber_Chest.m2` | model.MPQ | 683 | 38 (3) | 2 | 33/0 | 8 | 9 (256x256, 0) |
| 3 | `Spells\Ice_ImpactDD_High_Chest.m2` | model.MPQ | 583 | 33 (3) | 2 | 28/0 | 8 | 8 (128x128, 0) |
| 4 | `Spells\Ice_ImpactDD_Med_Chest.m2` | model.MPQ | 583 | 33 (3) | 2 | 28/0 | 8 | 8 (128x128, 0) |
| 5 | `Spells\Holy_ImpactDD_Uber_Chest.m2` | model.MPQ | 518 | 31 (8) | 1 | 25/0 | 4 | 7 (256x256, 0) |
| 6 | `Spells\FireSoaked_Explosion.m2` | patch-4.mpq | 401 | 21 (1) | 2 | 19/0 | 8 | 9 (128x128, 0) |
| 7 | `Spells\UnholyShackles_State_Base.m2` | model.MPQ | 395 | 34 (11) | 4 | 15/4 | 854 | 11 (256x256, 0) |
| 8 | `Spells\ChainsofIce_Low_Base.m2` | model.MPQ | 375 | 30 (11) | 4 | 15/2 | 849 | 10 (256x256, 0) |
| 9 | `SPELLS\ArcaneVolley_Missile.m2` | patch.MPQ | 374 | 28 (4) | 1 | 16/4 | 28 | 4 (128x128, 0) |
| 10 | `Spells\EarthShock_Impact_Chest.m2` | model.MPQ | 368 | 39 (36) | 27 | 3/0 | 336 | 6 (128x128, 0) |

### Creatures and bosses

| # | model | archive | cost | bones (anim) | batches | emitters P/R | verts | textures (max, no-mip) |
|---:|---|---|---:|---:|---:|---:|---:|---|
| 1 | `CREATURE\mechadevilsaurmount\mechadevilsaurmount.m2` | patch-4.mpq | 1424 | 170 (97) | 12 | 57/0 | 13367 | 19 (512x512, 0) |
| 2 | `Creature\KelThuzad\KelThuzad.m2` | patch.MPQ | 1198 | 112 (84) | 98 | 6/0 | 2733 | 7 (512x512, 0) |
| 3 | `CREATURE\rabbitmount\rabbitmount.m2` | patch-4.mpq | 1186 | 366 (127) | 21 | 40/0 | 9766 | 15 (512x512, 0) |
| 4 | `Creature\DragonhawkmountHoly\DragonhawkMountHoly.m2` | patch-4.mpq | 1135 | 317 (263) | 22 | 25/6 | 18400 | 13 (512x512, 0) |
| 5 | `Creature\Lich\Lich.m2` | patch.MPQ | 1135 | 127 (98) | 91 | 6/0 | 1310 | 7 (256x256, 0) |
| 6 | `Creature\ElementalPoison\PoisonElemental.m2` | model.MPQ | 1093 | 120 (80) | 57 | 22/0 | 588 | 9 (128x128, 0) |
| 7 | `Creature\lunarsnakemount\lunarsnakemount.m2` | patch-4.mpq | 1034 | 180 (106) | 12 | 38/0 | 9660 | 21 (512x512, 0) |
| 8 | `CREATURE\WaterElemental\WaterElemental_Red.m2` | patch-3.mpq | 1033 | 120 (80) | 51 | 22/0 | 575 | 9 (128x128, 0) |
| 9 | `CREATURE\Phoenix\phoenix.m2` | patch-3.mpq | 1019 | 145 (84) | 15 | 34/10 | 1060 | 23 (256x256, 0) |
| 10 | `Creature\squirrelflyingmount\squirrelflyingmount.m2` | patch-4.mpq | 988 | 250 (191) | 11 | 32/0 | 9404 | 18 (512x512, 0) |

### Doodads

| # | model | archive | cost | bones (anim) | batches | emitters P/R | verts | textures (max, no-mip) |
|---:|---|---|---:|---:|---:|---:|---:|---|
| 1 | `World\Kalimdor\Kalidar\PassiveDoodads\OracleTree\OracleTreeBank.m2` | model.MPQ | 2545 | 133 (36) | 13 | 118/0 | 3816 | 19 (512x512, 0) |
| 2 | `World\Azeroth\Karazahn\PassiveDoodads\Starlab\KarazahnStarlab.m2` | model.MPQ | 1364 | 68 (4) | 0 | 68/0 | 0 | 2 (128x128, 0) |
| 3 | `World\Lordaeron\Scholomance\PassiveDoodads\Candles\FloorCandlesStraight02Red.m2` | model.MPQ | 1350 | 158 (97) | 4 | 60/0 | 2642 | 5 (256x256, 0) |
| 4 | `World\Lordaeron\Scholomance\PassiveDoodads\Candles\FloorCandlesStraight02Green.m2` | model.MPQ | 1350 | 158 (97) | 4 | 60/0 | 2642 | 5 (256x256, 0) |
| 5 | `World\Lordaeron\Scholomance\PassiveDoodads\Candles\FloorCandlesStraight02.m2` | model.MPQ | 1299 | 154 (96) | 5 | 57/0 | 2635 | 6 (256x256, 0) |
| 6 | `World\Lordaeron\Scholomance\PassiveDoodads\Candles\FloorCandlesStraight04.m2` | model.MPQ | 1298 | 153 (95) | 5 | 57/0 | 2553 | 6 (256x256, 0) |
| 7 | `World\Lordaeron\Scholomance\PassiveDoodads\Candles\FloorCandlesStraight04Green.m2` | model.MPQ | 1298 | 153 (95) | 5 | 57/0 | 2553 | 6 (256x256, 0) |
| 8 | `World\Lordaeron\Scholomance\PassiveDoodads\Candles\FloorCandlesStraight04Red.m2` | model.MPQ | 1298 | 153 (95) | 5 | 57/0 | 2553 | 6 (256x256, 0) |
| 9 | `WORLD\Lordaeron\Plagueland\ActiveDoodads\PVPFlags\EPL_PVPFlags_NorthFort.m2` | patch-4.mpq | 1111 | 85 (18) | 1 | 54/0 | 696 | 4 (256x256, 0) |
| 10 | `World\Generic\PassiveDoodads\TreasurePiles\GoldPileLarge01.m2` | model.MPQ | 1066 | 52 (12) | 3 | 51/0 | 853 | 4 (256x256, 0) |
