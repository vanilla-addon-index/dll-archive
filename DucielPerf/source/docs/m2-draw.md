# M2 draw passes: where `wrModels` goes (P18), 27 Nov 2026

`wrModels` is the largest single counter in the raid replay benchmark
(3.24 ms of a 12.8 ms frame, +1.1 ms in the busy frames; docs/archive/ducielperf-prompts.md,
status after P19). This file is what the code shows, the measuring build
(`wr_m2`, 0.9.66) and, once the runs are in, the measured split and the lever.
Disassembly of WoW.exe 1.12.1 build 5875 with `tools/dis.sh`.

**Status: stopped after measuring (27 Nov). No lever built. No lever in the P18 list is worth
more than ~0.15 ms; the best candidate is a rewrite of the particle vertex builder 0x7B3A10
(~0.38 ms real, ~0.2-0.3 ms to gain), see "Levers, ranked".**

## What the code shows

### `wrModels` = CM2Scene draw 0x708900, three calls a frame

The site timer counts 0x708900 at its four call sites in the scene (0x4836A6
pass 0, then 0x4836DF / 0x4836F4 and 0x483707: passes 1 and 2 in the order
`[0xC7F288]` picks). 0x708900 (`__thiscall(scene, pass)`):

1. if the scene's optimization mode changed (`[scene+0x148]` vs `[[scene+4]+8]`),
   resets the 1,800-entry material id cache at `scene+0x14C`;
2. **0x70B0E0 builds a render state object** of 0x335C bytes on the stack
   (identity matrices, six Storm arrays, "previous entry" fields at
   +0x3300..+0x334C). Called "sort" in world-render-analysis.md: **it does not
   sort**;
3. **0x70B360(pass, entries, list, count)** draws the pass list
   (`[scene+0x54+16*pass]`, count `[scene+0x50+16*pass]`); pass 0 then also draws
   the grouped opaque list (`[scene+0x44]`, count `[scene+0x40]`);
4. frees the object's arrays (0x4044B0).

**The sort is not in `wrModels`.** It runs at the end of CM2Scene animate
0x707680 (0x70868B..0x7088F9, so in `wrM2Animate`'s "rest"):

- each opaque batchable entry gets a state key: a hash 0x70A600 into a
  251-bucket table at 0xCEFFF8 with an equality test 0x70A710; `entry+0x24` = the
  first entry of its class;
- sort 0x71F860 with comparator 0x70AA00 (`scene+0x44` list), then runs of
  entries the comparator calls equal are **folded into one type 2 entry**
  (`+0x20` = run length); singles become type 0 and move to list `+0x4C`;
- the three pass lists are sorted: `+0x4C` with 0x70AA30, `+0x5C` and `+0x6C`
  with 0x70AE10 (blended, by depth).

### 0x70B360: one handler per 64-byte entry

0x70B360 pushes the Gx render states (0x589F40), sets the world matrix and
clears texture matrices 0..8, sets render states 0x11, 0, 0xE, 0xF to 0 and,
with the vertex shader flag, builds a matrix for the shader. Then per entry
(type at `+0`, jump table 0x70B728):

| Type | Handler (call) | What |
|---|---|---|
| 0 | 0x70CB30 (0x70B627) | one skin batch of one model |
| 1 | 0x70CF70 (0x70B630) | a model drawn by its own callback (`[eax+0x11C]`) |
| 2 | 0x70D330 (0x70B63B) | a **group**: the same batch of several models (above); vertex shader path: each instance's bone palette into the shader constants, `0x71DFA0` instances per draw; without: each instance transformed on the CPU (`[0xCF04C8]`) into a dynamic buffer; one draw for the group |
| 3 | 0x70D820 (0x70B651) | ribbon emitter (0x7B80C0) |
| 4 | 0x70D8B0 (0x70B65A) | particle emitter (0x7B4B40) |
| 5 | 0x70D960 (0x70B663) | callback `+0x1B8` |

After each entry, the handler's "current" fields are copied into the
"previous" ones (0x70B668..0x70B6F2), and the handlers skip work when the entry
has the same model / skin / batch as the previous one.

A type 0 batch (0x70CB30): three Gx state functions 0x70B740, 0x70BAF0,
0x70C190 (the same three run for every type through 0x70CA50); with vertex
shader skinning (`[[scene+4]+4] & 8`), the batch's bone palette is built from
the model's bones into the object (+0x250) and sent with 0x58B330 (Gx shader
constants, CGxDevice vtable +0xE4) unless it is the previous entry's; streams
0x719930 / 0x71DAB0 / 0x71DC80 when the model or skin changed; without vertex
shaders, CPU skinning 0x719AC0 / 0x719B20 when the batch changed; then the
draw 0x58A830 (Gx, CGxDevice vtable +0x78 = 0x5A0F50: 0x592B00, 0x5A1B20,
0x592C10, then `IDirect3DDevice9::DrawIndexedPrimitive` (vtable +0x148)).

### What the client already does that the P18 levers assumed it did not

- **Redundant render states are already filtered.** GxRsSet 0x589E60 /
  0x589E80 go to CGxDevice 0x593710 / 0x593840, which compare with the cached
  value (`[device+0x2824] + 24*state`) and return when equal; a change only marks
  the state dirty (0x594010), and the dirty states go to D3D at the draw. A
  redundant GxRsSet costs a call and a compare, not a D3D call.
- **Same-state batches are already merged** (type 2 groups, "combine doodads to
  reduce batch count") and the model / skin / bone palette setup is skipped when
  the previous entry had the same.
- **The sort is cached per frame** (state key hash) and not in `wrModels`.

### The client's own switches (CVars)

Registered at 0x402860..0x40297F; the scene flags `[0xCEEFB4]` (=
`[[scene+4]+4]`) are built at 0x40297F..0x4029E0:

| CVar | Default | Scene flag | Help text |
|---|---|---|---|
| `M2UseZFill` | 1 | 0x1 | z-fill transparent objects |
| `M2UseClipPlanes` | 1 | 0x2 | use clip planes for sorting transparent objects |
| `M2UseThreads` | 1 | 0x4 | multithread model animations (the job thread of docs/m2-animlod.md) |
| `M2UseShaders` | 1 | 0x8 | skin models using vertex shaders |
| `M2UsePixelShaders` | 0 (1 in this install's Config.wtf) | 0x10 | light models using pixel shaders |
| `M2BatchDoodads` | 1 | 0x20 | combine doodads to reduce batch count (type 2 groups) |
| `M2Faster` | 1 | mode `[0xCEEFB8]` | "end user control of scene optimization mode - (0-3)": 0 -> `M2FasterDebug`'s digits, 1 -> 0x17, 2 -> 0x11, 3 -> 0x01 (0x401300) |

The mode bits select sort keys (0x70AAAB tests bit 1, 0x70AE34 bit 4,
0x70B040 bits 8 / 0x10 for the material id). `M2Faster` and
`M2UsePixelShaders` can be compared in the replay without any code.

## The measuring build (`wr_m2`, 0.9.66)

Setting `wr_m2` (diag, default 0, live; needs `framestats=1` and
`wr_counters=1`). On, it adds to `/dperf wr` and to the replay benchmark's
counter table (`bench_<date>.txt`, `bench_parts.csv`):

| Counter | What (nested in `wrModels`) |
|---|---|
| `mdPrep` | 0x70B0E0, the render state object (3 a frame) |
| `mdBatch` / `mdGroup` / `mdCustom` / `mdRibbons` / `mdParticles` | the six entry handlers; calls = entries of that type drawn |
| `mdStateA` / `mdStateB` / `mdStateC` | the three Gx state functions 0x70B740 / 0x70BAF0 / 0x70C190 (inside the handlers) |
| `mdBuffers` | vertex / index stream setup |
| `mdCpuSkin` | CPU skinning (only without `M2UseShaders`) |
| `mdBoneConsts` | bone palette to the Gx shader constants (0x58B330) |
| `mdGxDraw` | the Gx draw 0x58A830, inclusive: state flush + D3D |
| `mdGxStreams` / `mdGxFlush` / `mdGx592C10` | 0x592B00 / 0x5A1B20 / 0x592C10 inside the Gx draw (M2 pass only) |
| `d3dDraw` | IDirect3DDevice9 draws in the M2 pass (DXVK time); bytes = primitives |
| `d3dState` / `d3dTexture` / `d3dShader` / `d3dStream` / `d3dXform` / `d3dVsConst` / `d3dPsConst` | the D3D Set* calls in the M2 pass by kind; **bytes = redundant calls** (the value already set) |
| `d3dVsRegs` | float4 constant registers sent (calls) and unchanged (bytes) |
| `d3dFrameDraws` | every D3D draw of the frame (UI and terrain too), no time |
| `mdEntries` | gauge: entries in the scene's array (calls), distinct models (bytes) |
| `mdGrouped` | gauge: type 2 groups (calls), batches drawn by them (bytes) |
| `mdCustom5` | type 5 entries (`mdCustom` is type 1 only from the second split on) |
| `mdCbLight` / `mdCbMath` | inside the type 1 handler 0x70CF70: 0x719C20 (can skip the entry); 0x4078E0 and 4 x 0x40A2B0 |
| `mdCbWorld` | the type 1 callback 0x672B30 (the only one: set by 0x66F9FA) doing its work, 0x6D7480 (render states, object walk 0x481900, one draw) |
| `mpEmitter` | particle emitter render 0x7B3D20, children included (M2 pass only) |
| `mpState` / `mpLock` / `mpFill` / `mpUnlock` / `mpDraw` | inside it: Gx state push / pop, texture, render state; dynamic buffer 0x58A140 + lock 0x58A080; vertices 0x7B3A10; unlock 0x58A0A0 + streams 0x58A7C0 / 0x58A800; draw 0x58A830 |

The handler and Gx sites use the site timer (33 more sites, then 19 for the second split; 160 slots now);
the M2 pass flag, gauges and D3D vtable detours are `perf_m2draw.cpp`. The
timing adds to `wrModels` (thousands of timed calls a frame): compare parts
with each other inside a `wr_m2=1` run, and compare `wrModels` itself only
between runs with the same `wr_m2`. The extra time per timed call is
(`wrModels` with `wr_m2=1` - without) / timed calls per frame.

## Runs to do

1. Game closed: copy `build\ducielperf.dll` of this branch to `D:\OctoWoW\dll\`.
2. `ducielperf.cfg`: the 0.9.65 defaults (`uimerge=1`, `chunkcull=1`,
   `m2animlod=1`, `mousepick_ms=50`), `framestats=1`, `wr_counters=1`,
   **`wr_m2=1`**, `netplay_cursor=1`.
3. DucielReplay *Benchmark*, the BWL fight, 6 runs (first ignored).
4. During one run, read the DXVK HUD's draw calls (the HUD is on in
   `dxvk.conf`) and note it with the replay time.
5. Then 6 runs with `wr_m2=0` (same build): the baseline for the lever and the
   overhead of the split.

## Measured split

Raid replay benchmark (`2026-11-26_195731.bin`, 4th marked fight, 103 s window), this build,
0.9.65 defaults (`uimerge=1`, `chunkcull=1`, `m2animlod=1`, `mousepick_ms=50`) plus
`m2anim_threads=3`, cursor held, `tools/bench-loop.ps1`. 6 runs per set, first ignored.

| Set | Runs | avg frame | `worldRender` | `wrModels` |
|---|---|---|---|---|
| A `wr_m2=1` | 20:11-20:20 | 9.54 ms | 5.17 ms | 3.08 ms |
| B `wr_m2=0` | 20:41-20:49 | 8.15 ms (sd of run averages 0.04) | 4.00 ms | **1.86 ms** |

`wrModels` is 1.86 ms here, not the 3.24 ms of the P18 prompt (other settings since: the
frame was 12.8 ms then, 8.15 ms now). Everything below compares inside today's sets only.

**Cost of the split:** 1.21 ms (3.08 - 1.86) over ~17,600 timed calls a frame, about **69 ns
per timed call**. Set A's parts are inflated by that times their nested timed calls; the
"own estimate" column takes it out (nested D3D calls spread at 8.6 per draw: 7,400 Set* calls
over 971 draws). The estimates add up to 1.87 ms against set B's 1.86.

| Part (A, per frame) | Calls | A ms | Own estimate | Share of 1.86 ms |
|---|---|---|---|---|
| `mdParticles` (type 4, 0x7B4B40) | 325 | 1.118 | ~0.79 | **~42%** |
| `mdBatch` (type 0, one skin batch) | 606 | 1.309 | ~0.54 | ~29% |
| `mdCustom` (types 1 and 5, callbacks) | 46 | 0.469 | ~0.45 | **~24%**, ~10 us each, almost no draws |
| `mdRibbons` (type 3) | 34 | 0.109 | ~0.09 | ~5% |
| `mdGroup` (type 2) | 0.1 | 0.000 | 0 | 0 |
| `mdPrep` (0x70B0E0) | 5 | 0.001 | 0 | 0 |

Inside the batches (A ms, calls): state functions A/B/C 0.30 / 3,030 (all entry types),
bone palettes 0.18 / 1,168 (18,100 float4 registers a frame, ~30 per upload), streams
0.035 / 507, Gx draw 0.69 / 606 of which the Gx state flush 0.58 / 971 (every M2 draw) and
D3D draws 0.40 / 971.

D3D in the M2 passes (A): 971 draws of **1,305 draws a frame** (74%; `d3dFrameDraws`), and
~7,400 Set* calls: state 1,278, texture 541, VS constants 606, PS constants 563, shaders
1,142, streams 1,344, transforms 1,924. Their timed total is 0.39 ms with the timer cost in
it, so ~0.15 ms of real DXVK time for all Set* calls together. (The benchmark report has no
redundant-call column: the counters' bytes are only in `/dperf wr`.)

In the slow frames (>= 16 ms, 5% of frames) the M2 parts double with the entry counts
(particles 672 vs 325, batches 1,137 vs 608): the cost per entry stays the same.

The client's batch merging (`M2BatchDoodads`) makes 0.2 groups a frame here: the raid's
models are characters and creatures, not repeated doodads.

### Second split (21:07-21:16, 5 runs, `wr_m2=1`, 19 more sites)

| Counter | ms (A) | Calls | Per call | Reading |
|---|---|---|---|---|
| `mdCustom` (type 1 only now) | 0.290 | 12.8 | 23 us | |
| `mdCbWorld` (callback 0x672B30 -> 0x6D7480) | 0.267 | 12.7 | **21 us** | nearly all of type 1; few timers inside, so ~0.26 ms real |
| `mdCbLight` / `mdCbMath` | 0.004 / 0.003 | 12.8 / 64 | | nothing |
| `mdCustom5` (type 5, `+0x1B8`) | 0.193 | 32.7 | 6 us | no timers inside: ~0.18 ms real |
| `mdParticles` (handler) | 1.375 | 322 | | |
| `mpEmitter` (0x7B3D20) | 1.144 | 279 | | 43 of 322 entries render nothing |
| `mpFill` (0x7B3A10) | **0.386** | 279 | **1.4 us** | no timers inside: ~0.38 ms real |
| `mpDraw` (0x58A830) | 0.415 | 279 | | ~11 timed calls inside each: ~0.2 ms real |
| `mpState` / `mpLock` / `mpUnlock` | 0.053 / 0.050 / 0.041 | 1,115 / 557 / 836 | | small |

0x6D7480 (the type 1 callback's work): clears a few globals, queries the world around
the model (0x6723B0; returns 0 to skip), pushes Gx states, builds geometry around the camera
position (0x481900 is the camera position) into a dynamic buffer (0x6D7760 / 0x6D7810 /
0x6D78A0) and draws once: probably texture projected on the ground by a model (spell ground
effects), ~13 a frame in the raid.

0x7B3A10 (particle vertices): with emitter flag `+0x1AC & 0x10` each particle's view depth
goes into a binary heap (0x7B63A0, array at `[0xCF58D4]`, x87 compares) and comes back out in
order (0x7B64A0); every particle then goes through 0x7B2A50 (early out on `+0x1B4` / a
per-slot table at 0xCF58F0, then its quad). Without the flag, 0x7B2A50 in array order.

## Levers, ranked

| Lever (P18 list) | Measured share it can touch | Verdict |
|---|---|---|
| Filter redundant GxRsSet / SetTexture / constants | D3D Set* ~0.15 ms real; GxRsSet already filtered by the client | small: <= 0.15 ms even if every call were redundant |
| Cheaper sort / sort on a worker | 0 in `wrModels` (the sort is in `wrM2Animate`) | not here |
| Cache per-batch setup for static doodads | state A/B/C ~0.1 ms real for all entries; doodads are few in the raid | small |
| Merge batches | 0.2 groups a frame; 606 single batches of distinct characters | would need instanced skinned characters: large work, D3D draws ~0.3 ms real |
| SIMD per-batch transforms | CPU skinning off (vertex shaders); bone palettes ~0.1 ms real | small |

Not in the list, and larger:

After the second split (real time, of `wrModels`' 1.86 ms and the 8.15 ms frame):

1. **Particle vertices 0x7B3A10, ~0.38 ms** (279 emitters, 1.4 us each; doubles in the busy
   frames). Pure CPU work: depth heap sort and the per-particle quads. Lever: a rewrite
   (sort keys with one sort instead of x87 heap pushes and pops, SSE quads), shadow-checked
   against the client's output byte for byte. Realistic gain ~0.2-0.3 ms.
2. **Ground-projected model effects 0x6D7480, ~0.26 ms** (13 calls, 21 us each). A world
   query and geometry built per effect per frame; caching across frames while the model and
   the terrain under it do not move is possible but needs the query mapped first.
3. **Draw calls**: particle draws ~0.2 ms, batch draws ~0.3 ms real (Gx state flush + DXVK);
   fewer draws would need instancing.
4. **Type 5 callbacks `+0x1B8`, ~0.18 ms** (33 calls, 6 us): not mapped.
5. Buffer lock / unlock, state push / pop, the P18 list's levers: <= 0.15 ms each.

The whole of `wrModels` is 1.86 ms of 8.15 ms now; the best single lever is ~4% of the frame.

## P23 (30 Nov): particle vertices and ground effects

### Particle vertices 0x7B3A10: ported, byte-identical (`shadow_particlefill`)

What the client does (0x7B3A10, `__thiscall(emitter, VertCtx *)`, called at 0x7B4407 by the
emitter render 0x7B3D20 with the locked dynamic buffer):

- With emitter flag 0x10, every live particle's view depth `((m10*z + m6*y) + m2*x) + m14`
  (view matrix 0xCF5B68, stored as float) is pushed into a **global 1-based max-heap**
  (0xCF58C8: data +0xC = 0xCF58D4, count +0x1C = 0xCF58E4, 1 when empty: slot 0 is a
  sentinel) and popped back out **min(0x4000 / vertices-per-particle, n)** times (0xCF5B60,
  set by the caller). Compares are x87 `fcomp` + `fnstsw`; a NaN counts as "less".
  Without the flag, the first 0xCF5B60 particles in array order. More particles than pops
  (4,096+ with 4-vertex quads) leave keys in the global heap for the next emitter.
- Each particle goes through **0x7B2A50** (`__thiscall(e, particle, ctx)`): thinning by a
  128-entry random table 0xCF58F0 indexed by age and the particle's *address*, the track
  values 0x7B9B10 (colour, size, head / tail texture cell; a `pow` when the track's
  exponent is not 1), the view position 0x7BCA80, then a **head quad** (flag 4: screen
  corners 0x87D714 or the emitter's corners 0xCF5B2C (flag 0x2000); with spin `fsincos` or
  the axis matrix 0x7BE490 per corner) and / or a **tail quad** (flag 8, along the velocity
  through 0x7BCB40, `fsqrt`). 4 vertices each: position, the normal 0xCF5878, colour (bytes
  swapped when `[dev+0x258] == 1`), texcoord.
- At the end, `e+0x1C = ctx.count / e+0x9C`.

The port (`src/modules/particlefill_core.h`): SSE2 double arithmetic in the client's
association order with float stores where the client stores (exact under CW 0x027F,
docs/shadowcall.md); (x, y) and (u, v) as packed pairs; the depth keys sorted once
(branchless rank sort up to 64 keys, radix sort above) and checked for equal neighbours.
**Equal depths or a NaN run the client's heap algorithm on a local array** (only the order
of equal keys depends on the heap's shape), so the particle order is always the client's.
A non-empty heap on entry or fewer pops than particles call the client's function. `fsincos`
is the x87 instruction itself; the `pow` track path and 0x7BE490 call the client. A
fingerprint (FNV-1a) of every client byte range the port mirrors must match at startup.

**Host test** (`tests/test_particlefill.cpp`): WoW.exe is mapped at 0x400000 in a child
process (the test is linked at 0x20000000 with a 1 MB stack, the child has ASLR off so the
loader keeps its regions below 0x400000) and the client's own 0x7B3A10 runs next to the
port on random emitters over every flag (sort, head, tail, both corner sets, spin, thinning,
size variance, pow tracks, 32 / 64-byte particles, equal depths, NaN, colour swap):
**20,000 emitters byte-identical** (vertex buffer, context, emitter, heap count).
Speed on the same machine, client vs port, sorted head quads:

| Particles | Client | Port | |
|---|---|---|---|
| 4 | 0.27 us | 0.17 us | 1.6x |
| 16 | 1.12 us | 0.56 us | 2.0x |
| 64 | 4.7 us | 2.5 us | 1.9x |
| 16, head + tail | 2.0 us | 0.93 us | 2.1x |

Measured in game: 1.3x, not 2x (see "Measured").
What is left per particle is the track values and view transform (~14 ns) and the four
vertices (~5 ns each); a further step would be two particles per SSE register.

Setting `shadow_particlefill` (0 off, default; 1 the port; 2 check: the client's code runs
and every `diffcheck_every`-th call both run, compared byte for byte: vertices, context,
`e+0x1C`, heap count; Logs\ducielperf_diff.log). Live (settings window, `-AB`). Calls whose
vertices exceed the 21 KB check limit (~150 particles) are skipped in check mode and counted.

### Ground effects 0x6D7480: what it is

- The scene's type 1 callback **0x672B30** (set by `0x70A230(scene, 0x672B30)` at 0x66F9FA)
  calls `0x6D7480(box, colour, 0x200122)` when its second argument is set or `[0xC5A470] >= 2`.
- 0x6D7480 clears five globals (0xC63258, 0xC5A474 = batch count, 0xC63260, 0xC7B378,
  0xC63190), runs the **world query 0x6723B0** -> 0x6AD2C0, which with flags & 0xF0 walks the
  map object list 0xCA7DA4 (0x6AD330: the box into each object's space through its matrix
  at +0xD4, 0x6A4670 test, 0x6A3B10 collects triangles) and with flags & 0xF0F00 runs 0x6AD4E0.
  The result is a batch table at **0xC62550**, 0x20 bytes per batch: +0x04 vertex positions
  (vec3), +0x0C a u16 index list, +0x14 the index count (at most 0x2AAA).
- Then render states, a texture matrix from the camera position 0x481900, and per batch:
  the triangles **expanded into a non-indexed dynamic vertex buffer** (0x6D7760: position +
  the colour 0xCE9DC8..D0, 24 bytes; or 0x6D7810: position + the colour argument, 16 bytes),
  an index buffer 0..n-1 (0x6D78A0), one draw.
- So a cache would hold, per callback, the expanded positions for a (box, flags) key, and
  needs invalidation when a map object in the list moves or terrain / objects load or
  unload. Whether it pays depends on the split below: `mwQuery` (query) against `mwFill` +
  `mwIndex` + `mwDraw`.

New `wr_m2` counters (inside `mdCbWorld`, M2 pass only): `mwQuery` (0x6723B0 at 0x6D74B5),
`mwQObjects` / `mwQOther` (0x6AD330 / 0x6AD4E0, inside 0x6AD2C0: other callers in the M2 pass
would count there too; compare calls with `mwQuery`), `mwFill` (0x6D7760 / 0x6D7810),
`mwIndex` (0x6D78A0), `mwDraw` (0x58A830 at 0x6D7720).

### Measured (30 Nov, raid replay, 0.9.68 defaults, cursor held, in-session A/B)

Runs in one session drift upward (the 1st run of a session is the fastest, the 4th the
slowest, 8.4 -> 9.0 ms), so A/B runs are compared at the same position in the session.

**This install's other DLLs replace 0x7BCA80 / 0x7BCB40** (a `jmp` at the entry; ClassicAPI or
the UPX-packed UnitXP_SP3, not pinned down). The first build refused to install (fingerprint);
the port now calls those two as the client does when they start with a `jmp`
(`particlefill: ... replaced by another DLL` in the log), and inlines them otherwise.

**Particle port, check mode, one full raid run:** 72,645 of 72,645 checked emitters
bit-exact (4.65 M calls seen, 1 in 64 checked; 68 too large to check), 0 client
fallbacks, 5 heap orders (equal depths). CW 0x027F, MXCSR 0x1F80 throughout.

**Particle port, time** (`wr_m2=1`, 3 + 3 runs; `mpFill` includes ~70 ns of site timer):

| | Client | Port |
|---|---|---|
| `mpFill` per call | 1.02 us | 0.79 us |
| per frame (~210 emitters) | 0.219 ms | 0.159 ms |
| frames of 16 ms+ (~640 emitters) | 1.11 us / call | 0.87 us / call |

**-0.05 ms an average frame, -0.16 ms in the busy frames.** In game an emitter has 11
particles on average (804,684 / 72,645) and both versions pay ~0.35 us more per call than on
the host (cache misses on particles, tracks and the vertex buffer, the hooked transforms),
so the 2x of the host test becomes 1.3x. Totals (`wr_m2=0`, 5 + 5): -0.05 to -0.08 ms at
matched positions, within the run-to-run noise. Not enough to change a default on its own.

**Ground effects, split** (`wr_m2=1`): `mdCbWorld` 0.28 ms (12 calls a frame) = `mwQuery`
0.217 (`mwQObjects` 0.203: the map object walk 0x6AD330, 17 us a call; `mwQOther` 0.012) +
`mwFill` 0.021 + `mwIndex` 0.006 + `mwDraw` 0.034. **The query is 77%.**

**`fxcache`** (`src/modules/fxcache*.{h,cpp}`, setting `fxcache` 0 off / 1 on / 2 check,
`fxcache_ms` 250): a detour on 0x6723B0 for the calls with flags 0x200122 (only 0x6D7480 passes
them; the other caller, 0x68F6FC, passes 0xF0000; the return address cannot be used: the
`wr_m2` site timer calls through a thunk). It keeps, per (box, flags), a copy of every index
and of the vertices they use (the client's arrays are pools other queries reuse) and on a hit
writes the batch table again with pointers to the copies; the rest of 0x6D7480 runs as is.
An entry lives while younger than `fxcache_ms` and the map object list (objects, flags byte,
root, placement matrix) is unchanged; a box is copied only the second time it is seen.

- Check mode, one run: 266,162 queries, 29% would be hits, **0 stale of 78,341** compared
  triangle for triangle.
- On (`wr_m2=1`, 3 + 3): **`mdCbWorld` 0.283 -> 0.195 ms** (`mwQuery` 0.217 -> 0.123), 32% hits,
  0 world changes, 603 expiries. The effects that stand still are the expensive ones.
- Totals (`wr_m2=0`, 5 + 5): frame -0.14 / -0.06 / -0.13 / -0.34 ms at positions 1-4,
  `worldRender` -0.10 / -0.06 / -0.07 / -0.28: **about -0.1 ms**.

What can differ from the client with `fxcache=1`: a ground effect that stays in place keeps
for up to 250 ms the triangles it had when a WMO group or terrain chunk under it finishes
loading (the list signature sees objects moving, appearing and going, not a group's load
state). Check mode found no case in the raid.

### Effects pass 0x718960 on the workers (part 3): not built

(1) and (2) together are ~0.15 ms of the 8.4 ms frame. Moving the emitter update of
0x718960 (`m2Effects` 0.29-0.40 ms) to the animation workers needs, from docs/m2-animlod.md:
the scene list links (`+0x24` draw list, `+0x28` emitter list, 0x719217..0x71924C) deferred to
a serial pass, the static float 0xCF58E8 and the global 0xC53D40 (written through 0x64E850)
made per thread, models spawned by particles (0x7191B2) and the attachment recursion kept in
order, and a byte-exact check of every emitter's state like `m2anim_threads_check`. With three
workers the main thread would save at most ~0.2-0.25 ms (the job wait stays). Not done: it
is the largest and riskiest change of the three for a gain of the same size as (2), and
the Lua work (P14 / P10 / P26) is worth more per frame.

### Settings and defaults

| Setting | Default | Recommendation |
|---|---|---|
| `shadow_particlefill` | 0 | can be 1 (byte-identical, checked in a full raid run); small gain |
| `fxcache` | 0 | 1 after an in-game look at moving and appearing ground effects (spells cast while WMOs load, transports) |
