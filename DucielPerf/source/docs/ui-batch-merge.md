# UI draw merge and the batch rebuild (horizons §4.1c)

Status (27 Nov 2026): part 1 built (`uimerge`, 0.9.65, default on), host
tested and run in game: UI draw calls down 84-88% and `uiDraw` down about
0.65 ms per frame in Stormwind, picture identical (results below). Part 2 investigated, not built (no-go on the
current numbers, see below). Disassembly from WoW.exe 1.12.1 build 5875 with
`tools/dis.sh`. Background: docs/ui-frame-cost-analysis.md ("0x7657D0",
"C. Merge draws").

## How a UI batch is drawn (0x76FB00)

A strata level has five render batches (CRenderBatch, 0x30 bytes, at level
`+0x1C`, one per draw layer). OnLayerRender (0x7657D0) draws the non-empty
ones through `CRenderBatch::Draw` 0x76FB00 (`__thiscall`, no arguments). The
only other caller is 0x76B4D2: frames with flag 0x2000 (scroll children)
keep their own five batches at frame `+0x1FC` and draw them the same way,
inside the clip their scroll frame sets.

Batch layout: `+0x0C` entry count, `+0x10` entries (0x1C bytes each), `+0x18`
CGxStringBatch (the layer's text), `+0x24` draw callbacks (node `+4` next,
`+8` function, `+0xC` its object; CGWorldFrame's 0x482D70 is one, model
frames and the minimap use them too).

An entry is one textured region, filled by 0x772FD0 from the region object:

| Entry | Region | Meaning |
|---|---|---|
| +0x00 | 0x770700(region) | texture handle; regions without a texture add no entry |
| +0x04 | +0xD4 | 4 positions (C3Vector) |
| +0x08 | +0x104 | 4 texcoords (C2Vector) |
| +0x0C | +0xD0 | blend mode (render state 7) |
| +0x10 | +0xB8 if count `+0xB4` > 0, else 0 | colours (4 bytes each; alpha is in them) |
| +0x14 | 4 if `+0xB4` > 1, else 0 | colour stride: gradient or one colour |
| +0x18 | +0x128 | render state 0x3F |

0x76FB00, when there are entries: push the render states (0x589F40), set
states 0x0E, 0x0F, 0x10, 0x12 to 0, then for each entry

```
texture != previous   -> GxRsSet(0x17, texture)            0x589E80
colour && blend < 2   -> GxRsSet(7, 2)                      0x589E60
else blend != 0xB     -> GxRsSet(7, blend)
GxRsSet(0x3F, entry+0x18)                                   0x589E80
GxPrimLockVertexPtrs(4, pos,12, normal 0xCF4CF4,0, colour,stride, 0,0, uv,8, 0,0)   0x58A2A0
GxPrimDrawElements(4 = strip, 4, {0,1,2,3} at 0x878CDC)     0x58A2E0
GxPrimUnlockVertexPtrs()                                    0x58A340 (a bare ret)
```

then pop the states (0x589F50), draw the text (0x5C1EF0) and run the
callbacks. Below that: the lock interleaves the arrays into the Gx vertex
pool (0x58A3D0; a stride of 0 repeats one element), the draw copies the
indices into the Gx index pool (0x58A750) and calls the device's Draw
(vtable +0x78, 0x5A0F50: one `DrawIndexedPrimitive` per call; Gx prim types
map to D3D types + 1, table 0x80A14C: 3 = triangle list, 4 = strip). The
pools grow when a lock does not fit (0x594500). So **one D3D draw call per
textured region, every frame**, whether it changed or not.

The entries are sorted by texture (qsort 0x7731A0, comparator 0x7731C0:
handle difference) when the layer is rebuilt, so regions sharing a texture
are already next to each other.

## Part 1: merged draws (`uimerge`)

`perf_uimerge.cpp` detours 0x76FB00 with the whole function (the byte check
covers all of it and the index list at 0x878CDC; another DLL's jump at the
start is chained). `uimerge_core.h` walks the entries like the client and,
for each entry, issues exactly the client's state calls. While the next
entries would leave every state as it is (same texture, the same resulting
state 7, same state 0x3F) and need the same vertex format (colour present or
not, texcoords present or not), they join the run. A run is drawn as one
triangle list: positions, colours (expanded to one per vertex) and texcoords
copied into static arrays, triangles (0,1,2), (2,1,3) per quad, which is the
strip's winding. A run of one is drawn with the client's own call.
Runs stop at 2,048 quads (8,192 vertices, 16-bit indices).

Why the picture is the same: the state in force for every triangle is the
one the client would have set (calls it skips would set a value already in
place), the vertices are the same values, and Direct3D rasterizes and blends
the triangles of one draw in order, so overlapping regions blend in the
same order. The text and the callbacks run after the entries, as before.

Host test `tests/test_uimerge.cpp`: a fake Gx records each triangle with the
states in force; on 4,000 random batches (up to 6,000 entries, sorted and
unsorted, blends 0-6 and 0xB, colours absent / one / per vertex, shader
values) the merged draw gives the same triangle list as the client's
per-entry draw, triangle for triangle; the run rules one by one; the byte
check against WoW.exe. On those random batches (few repeats by design) the
draws drop by only 20%; real UIs share far more state (one statusbar texture
and blend for every plate).

Setting `uimerge` (Performance, default 0, live): the detour is installed at
start whenever the bytes match, so it can be switched both ways in play;
`uimerge=-1` in `ducielperf.cfg` does not install it. Lua:
`DucielPerf_GetUiMergeStats([t])` (installed, on, batches, quads, draws,
merged, since start).

New frame counter `uiQuads` (with `framestats`, while the detour is
installed): time = the entries and text of every UI batch (not the
callbacks, so not the world), calls = draw calls issued for entries, bytes =
entries. It is inside `uiDraw`.

### Measuring (the 0.9.4 test case)

pfUI with its nameplates, about 100 plates (Dire Maul pull or a city crowd),
`framestats=1`, `layoutqueue=1`.

1. DXVK HUD with draw calls (docs/measuring.md):
   `$env:DXVK_HUD = 'fps,frametimes,drawcalls,submissions,cs'; .\Octowow.bat`
2. `/dperf ui 10 ab`: 10 s with `uimerge` off, then 10 s on (after 0.5 s to
   settle each time), then the setting is put back. The report
   (`Logs\ducielperf_reports.log`, or chat with `chat`) gives per frame: fps,
   UI regions and draw calls, and `uiRender`, `worldRender`, `uiDraw`,
   `uiQuads`, `uiBatch`, `uiUpdate`, `uiLayout`, `uiLayoutQueue`, `present`.
3. Read the DXVK draw call number in both halves (it includes the world;
   the UI's share is the difference of the two halves, which should match
   the drop in `uiQuads` calls).
4. Repeat in combat and out of combat; once more with the plates hidden for
   the base UI alone.

What to expect: `uiQuads` calls from about one per region (`uiQuads` bytes)
to a few per strata level and layer; `uiDraw` and the DXVK CS thread load
down by the per-draw cost. DXVK makes draws cheap, so the gain may be under
a millisecond on a fast CPU; it is larger where the CPU is the limit.

### In game (27 Nov 2026)

Stormwind (Trade District, Command Center), pfUI, about 1,300 textured UI
regions per frame, `/dperf ui 10 ab` four times (10 s off, then 10 s on):

| Place | Draw calls per frame (off -> on) | `uiQuads` ms | `uiDraw` ms | fps |
|---|---|---|---|---|
| Trade District | 1,197 -> 152 | 1.00 -> 0.37 | 1.05 -> 0.41 | 120 -> 135 |
| Trade District | 1,324 -> 161 | 1.21 -> 0.50 | 1.27 -> 0.56 | 117 -> 123 |
| Command Center | 1,323 -> 216 | 1.12 -> 0.44 | 1.22 -> 0.54 | 192 -> 204 |
| Command Center | 1,296 -> 197 | 1.08 -> 0.40 | 1.17 -> 0.47 | 179 -> 207 |

UI draw calls down 84-88%, `uiDraw` down 0.6-0.7 ms per frame;
`worldRender`, `uiUpdate` and `uiBatch` (0.00-0.02 ms) the same in both
halves, so the gain is the draw calls alone. `present` rose from about 0.6 to
0.9 ms in the Command Center runs (around 200 fps): the GPU or the frame
pacing taking over from the CPU. Visual check list: all identical (below).
Still to run: the 100-plate pfUI pull in combat.

### Visual check list (uimerge on, compare with `/dperf uimerge 0`)

All checked in game on 27 Nov 2026: identical with the merge on and off.

Switch live with the settings window or `/dperf uimerge 0|1` while
looking at the same scene; nothing below may change.

- [x] **Alpha**: half-transparent frames (pfUI backgrounds, faded action
  bars, `SetAlpha` on a plate), frames fading in and out (chat tabs, the
  minimap zoom buttons, UIFrameFade), out-of-range plates.
- [x] **Blend modes**: highlight textures on mouse-over (ADD), glows and
  flashes (action button flash, proc glows), `SetBlendMode("ADD")` /
  `"MOD"` textures, the cast bar spark.
- [x] **Colours and gradients**: health / mana bars with class colours,
  `SetGradient` / `SetGradientAlpha` textures, `SetVertexColor` on icons,
  desaturated icons (cooldowns, unusable items: state 0x3F if that is what it
  is).
- [x] **Overlap order**: plates stacked on each other (100-plate pull): the
  front plate's health bar must not show through or behind another's in a
  different way; tooltip over action bars; bag frames over each other.
- [x] **Text**: chat, plate names and health text, tooltips, damage text,
  outlined fonts: text is drawn after the layer's textures as before.
- [x] **Minimap**: map, blips, the player arrow, zone text, pfUI's square
  minimap mask, tracking icon; rotating minimap if used.
- [x] **Model frames**: character window (rotate it), dress-up, pfUI 3D
  portraits, the inspect frame: drawn by callbacks, after the layer's
  textures, unchanged.
- [x] **Scroll frames clipping**: quest log, spellbook, auction house list,
  chat scrolled up, pfQuest / addon option lists: rows must be cut at the
  scroll frame's edges, nothing drawn outside while scrolling.
- [x] **World map, character sheet, talents, trade window**: full-screen
  panels with many textures.
- [x] **Texture changes**: action button icons changing (stance, macro
  updates), buffs appearing and expiring, raid target icons.
- [x] Login screen, character select, loading screens (the same function
  may draw them; the setting applies everywhere).

Logs: `Logs\ducielperf.log` gives `uimerge: installed, on/off` at start and
the totals at each switch.

## Part 2: incremental batch rebuild (investigated, not built)

What the rebuild does (0x765920, per level with a dirty layer mask
`+0x10C`): for each dirty layer, clear the batch (0x7731D0: entries, the
text batch destroyed with 0x5C1F70, callbacks freed), call
`frame->vtbl[0x44](batch, layer)` for every frame of the level that does
not keep its own batches (regions add entries with 0x772FD0, font strings
with 0x773080, which creates a new CGxStringBatch, 0x5C1D60, and adds the
string's CGxString, 0x5C1E60; draw callbacks with 0x773110), then qsort the
entries. The dirty bit is per (level, layer); 0x764A60
(NotifyDrawLayerChanged) receives the frame but keeps only the bit.

What it costs (measured, 0.9.4, 18 Nov 2026, the 100-plate pfUI pull):
`uiBatch` (0x765920, inclusive of the re-adds and the sort) **0.03 ms per
frame out of combat, 0.13 ms in combat**; giving every plate its own frame
level made no difference. The re-add is cheap because entries are pointers
into the regions (no vertex work: regions recompute their own vertices when
they change, rebuild or not), and text re-adds pointers to CGxStrings that
keep their glyph vertices. The combat drop of that pull was the layout
queue (6.2 ms, fixed in 0.9.5), not the rebuild.

What an incremental update would need:

1. Per-frame ownership of entries, strings and callbacks: none is stored.
   It could be recorded by timing the `vtbl[0x44]` calls in 0x765920 (entry
   index ranges before the sort), and per-frame dirtiness by hooking 0x764A60.
2. Every path that changes membership invalidates: show/hide, frame level
   and strata changes, frame destruction (0x765650 step 1), flag 0x2000,
   regions moving between layers, the overlap pass flag 0x10. A missed path
   leaves a stale entry pointing into a freed region: a crash, not a
   glitch.
3. Order: the client's qsort is not stable, so the order of equal-texture
   entries is whatever qsort gives for the rebuilt list. An incremental
   update (remove and re-insert one frame's entries) gives a different
   order among equal textures; where such regions from two frames overlap
   (stacked plates), the stacking would differ from the client's. Not
   wrong (the client's order is arbitrary too), but not the same, so it
   cannot be checked against the client the way part 1 is.
4. CGxStringBatch has no removal: text would still be rebuilt per layer.

Verdict: **no-go**. Risk is high (item 2) and the most it can save is the
measured `uiBatch`, about 0.1 ms per frame in the worst case measured.
Re-open only if a UI shows `uiBatch` above ~1 ms per frame in `/dperf ui`
(the counter is in the report); then the cheaper first step is not an
incremental update but sorting with the merge in mind (a stable sort by
texture, blend and state 0x3F), which would also lengthen part 1's runs.
