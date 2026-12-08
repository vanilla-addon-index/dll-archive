# M2 animation LOD (`m2animlod`, 0.9.65, default on)

Goal: cut `wrM2Animate` (2.1-2.5 ms for ~240 models in Stormwind, more in
40-man raids) by not rebuilding the bones of every model every frame
(horizons §4.1b). Code: `src/modules/perf_m2animlod.cpp`, rules in
`src/modules/m2animlod_core.h`, test `tests/test_m2animlod.cpp`.
**Built and unit-tested; not yet run in game.**

## What the code does (read from WoW.exe)

CM2Scene animate 0x707680 (per frame, world scene `[0xC7B298]`):

1. `++[scene+0x10]` (frame number), view matrix to `scene+0x9C` (0x58B0B0),
   its inverse to `scene+0xDC` (D3DXMatrixInverse 0x74AD38).
2. **Bones**: CM2Model 0x714260 for each root model (`+0x1CC == 0`):
   0x7077B6 / 0x707824 on the main thread, and 0x707662 inside 0x707600,
   which 0x706CD0 runs as a job on another thread (every other model) when
   `[[scene+4]+4] & 4`. Attached models (`+0x1DC` list) are animated from
   their parent at 0x71875C.
3. **Effects**: 0x718960 for every listed model (0x707839): M2 lights
   (header `+0x11C`), ribbons (`+0x134`, 0x7B7xxx), particle emitters
   (`+0x13C`, 0x7B4xxx / 0x7B5xxx, models spawned by particles animated at
   0x7191B2), then links the model into the scene lists `+0x24` (when
   `+0x50`) and `+0x28` (when an emitter is active, `+0x3D8`), sets `+0x8C`,
   recurses into visible attachments.
4. Drain: each model unlinked, 0x7192B0 (lighting: position, 0x71BC30
   lights, the owner's lighting callback `+0x3BC`).

0x714260 (`__thiscall(model, parent matrix, scale, position, scale factor)`,
`ret 0x10`), 17 KB of x87:

- returns at once when not loaded (`+0x10 == 0`) or already stamped this
  frame (`+0x40 == [scene+0x10]`); stamps at the end (0x71877C);
- `+0xFC = +0xBC (world) x parent matrix` (0x71439B); `+0x84` = squared
  length of `+0xFC`'s translation (distance to the camera squared; a child
  copies its parent's unless the parent's `+4 & 1`);
- bone tracks evaluated at the **absolute** scene time (`[scene+0xC]`
  against the sequence start), so skipping frames needs no time
  accumulation (`+0x4C` / the `+0xA8 / +0xAC` shift is the pause case);
- one 64-byte matrix per bone at `[+0x94]` (header `+0x34` bones, header =
  `[[+0x30]+0x130]`), **in view space**: root bones are built on `+0xFC`;
- ribbon and emitter tracks (0x71AF20 into the per-emitter state at `+0x3D0`,
  stride 0x16C), attachment visibility (0x71AE90 into `+0x1C8`, stride 0x20,
  byte `+0xC`): time-based values, not view space;
- attached children: parent matrix = attachment offset x parent bone.

**Who reads the bones**: the draw (needs this frame's stamp: 0x708BD9), the
effects pass 0x718960 (emitter / ribbon positions = bone x `scene+0xDC`),
and the client's queries: bone position 0x711DD0, bone matrix 0x711E60,
attachment position 0x712D50, and their callers (nameplates, spell effects,
missiles). Those all call **0x714000 (animate if not stamped)** first, then
read bone x `scene+0xDC`. So a model must either be stamped with valid
view-space matrices, or not stamped at all (then a query animates it on
demand).

## What m2animlod does

The three root calls (0x7077B6, 0x707824, 0x707662) are redirected
(`callsite_core.h`) from the second rendered frame on. Attached models,
on-demand animation (0x714000) and particle-spawned models keep calling
0x714260 directly, so they are always animated.

Per root model in the loop: animate as before when the model is not in the
world scene, not loaded, already stamped this frame, **not stamped last
frame** (its matrices are not last frame's: new in the list, back in view
after its doodad faded, first frame), or protected (player, target, pet,
party with `m2animlod_protect_party`; the unit's `+0xD8` / `+0xDC` models,
the root and the mount, refreshed at SceneEnd). Otherwise its new `+0xFC` is
computed (world x view) for its distance and its view test (bounding sphere,
header `+0xCC` x the matrix scale x `radius_pct`, at least `min_radius`,
against the projection at `0xC7D280`), and the schedule decides:

| Where | Bones rebuilt |
|---|---|
| in view, nearer than `m2animlod_near` (40 yd) | every frame |
| in view, beyond `near` | every `near_every` (2nd) frame |
| in view, beyond `m2animlod_far` (80 yd) | every `far_every` (4th) frame |
| outside the view | every `offscreen_every` (8th) frame |

(frames spread by a per-model phase.) A skip is only done when every
attached model 0x714260 would animate also has last frame's stamp and the
old `+0xFC` is invertible (else `fallback`, animated). Then the whole tree is
moved to the new camera: C = inverse(old `+0xFC`) x new `+0xFC`; every bone
of the root and of its animated attachments x C, the children's `+0xFC` x C,
`+0xFC` / `+0x84` rewritten, every model of the tree stamped. The test
checks this against a full rebuild of a fake tree (camera and model moved:
relative error 2.4e-7; 60 skipped frames in a row drift 4e-4 yd).

Attached models also get the two fields the start of 0x714260 sets on them
(0x71429E..0x7142C1): `+0x50 = parent +0x50 && own +0x1D8` and `+0x17C =
parent +0x17C`. `+0x50` is the draw flag: the draw-list pass clears it on every
model each frame (0x7078AB) and only the owner (0x710C50, for roots) or
0x714260 (for attachments) sets it again. The first build missed this, and on
skipped frames weapons, shoulders, riders on mounts and quest icons blinked out.

Off-screen models are stamped too, so the client's own culling still decides
what is drawn: a wrong view test only shows a model with an older pose,
never makes it disappear.

What is not exact on a skipped frame: the pose is up to 3 frames old (7 off
screen), and billboarded bones keep last frame's orientation relative to the
model instead of turning to the camera (glow sprites on distant models).

### Particles and ribbons (part 3): not built

They are not separable by call: 0x718960 does lights, ribbons, emitters
*and* links the model into the scene lists `+0x24` / `+0x28` that the draw
uses, and it recurses into attachments. Skipping it for a frame would make
the model's particles and lights vanish on that frame. Throttling only the
emitter simulation needs the time step of the CParticleEmitter2 / CRibbon
updates (0x7B4BA0, 0x7B5230, the vtable calls at 0x718F56..0x719051; does
a late update simulate the whole gap or one frame?), which is not read yet.
Note that the emitters already run on corrected bones, so they stay in place
on skipped frames.

## Settings (ducielperf.cfg)

| Key | Default | |
|---|---|---|
| `m2animlod` | 1 | master switch (options panel, live) |
| `m2animlod_lod` | 1 | distance tiers |
| `m2animlod_offscreen` | 1 | off-screen skip |
| `m2animlod_near` / `m2animlod_far` | 40 / 80 | yards |
| `m2animlod_near_every` / `m2animlod_far_every` | 2 / 4 | 1-16 |
| `m2animlod_offscreen_every` | 8 | 1-16 |
| `m2animlod_min_radius` | 3 | yards, view test |
| `m2animlod_radius_pct` | 150 | bounding radius x this / 100 (100-1000) |
| `m2animlod_protect_party` | 1 | never skip party members' models |

The tuning keys are read at login and each time `m2animlod` is switched on.

## Counters

`DucielPerf_GetM2AnimStats([t])` (totals, all threads, root models):
`animated`, `skippedLod`, `skippedOffscreen`, `protected`, `fresh` (not
stamped last frame), `fallback`, `bonesCorrected`, `otherThread` (calls on
the job thread), `sites` (3 expected), `projValid`, `on`, `installed`.
`/dperf` shows the totals; `/dperf wr N` adds a per-frame line ("m2animlod
on: root models per frame: animated ..., far skipped ..., off-screen skipped
...") next to `wrM2Animate`, which is the number to compare on / off. The log
says which call sites were redirected.

### Split of wrM2Animate (measuring)

During a `/dperf wr` run (frame counters on; the addon calls
`DucielPerf_M2AnimTimers(1)` at its start and `(0)` at its end), the module also times, on the
main thread: the bone calls (0x714260 per root, attachments included), the
skip work (view test + correction), the effects pass 0x718960 (call 0x707839)
and the lighting pass 0x7192B0 (call 0x70785E). `/dperf wr N` prints
"wrM2Animate X ms = bones + skip work + effects + lighting + rest"; rest is
advance time 0x7074B0, the view setup, the draw-list pass 0x707882.. and the
wait for the job thread when it runs ("job thread roots" > 0).

First reading (Orgrimmar, 0.9.65 first build, ~133 models, 106 fps):
`wrM2Animate` 1.10 ms off, 1.03 ms on, with 59.5 of 134 roots skipped per
frame (mostly far doodads, ~55 bones each, 3,304 bones corrected): the bone
rebuild is not most of the cost here.

Split, same Orgrimmar spot (~180 models, 111-113 fps), ms per frame, main thread:

| | off | on |
|---|---|---|
| `wrM2Animate` | 1.19 | 1.04 |
| bones (roots animated on the main thread) | 0.44 (90.0) | 0.21 (34.8) |
| skip work (roots skipped on the main thread) | - | 0.04 (56.5) |
| effects 0x718960 | 0.20 | 0.20 |
| lighting 0x7192B0 | 0.15 | 0.15 |
| rest (advance time, draw lists, job wait) | 0.41 | 0.45 |

The job thread runs here (~89 roots per frame on it: the client already
animates half the roots in parallel), so the main thread only waits for half
the bone work. With m2animlod on, 114 of 181 roots are skipped (all far: the
scene list holds almost nothing off screen) and `wrM2Animate` drops 0.15 ms
(13%). The correction is cheap (0.04 ms for 4,557 bones). The largest part
left is "rest".

Rest split, same spot (~190 models, 93-102 fps), ms per frame:

| | off | on |
|---|---|---|
| `wrM2Animate` | 1.48 | 1.34 |
| bones (roots on the main thread) | 0.57 (94.3) | 0.26 (36.6) |
| skip work | - | 0.06 (60.3) |
| effects 0x718960 | 0.22 | 0.27 |
| lighting 0x7192B0 | 0.16 | 0.16 |
| advance time 0x719370 | 0.09 | 0.09 |
| job start / job wait | 0.01 / 0.05 | 0.01 / 0.04 |
| draw lists and other (0x707882.. inline) | **0.39** | **0.44** |

The draw-list pass (0x707882..0x708393: every model of the `+0x24` list,
the models to draw) is the largest part after the bones, ~2 us per model; the
job wait is small (the second thread finishes about when the main thread
does). m2animlod again saves ~0.14 ms.

### The draw-list pass 0x707882..0x708393 (read)

It is the M2 render queue build. Before it, 0x70786A..0x70787F empties the
scene's entry array (count `scene+0x30` = 0) and its three pass lists. Then,
for every model in the `+0x24` list (the models 0x718960 marked to draw;
`+0x50`, `+0x54`, `+0x58` cleared on the way):

1. 0x710450 (model ready), then a per-model plane test: when the scene's
   lighting object (`+0x3B8`) has a plane (`+0x19C`), the model's bounding
   sphere (header box centre and `+0xCC` radius, through `+0xFC`) is tested
   against it (`+0x1A0..+0x1AC`), deciding which of the three draw passes
   its batches go to (likely above / below water, the `[0xC7F288]` order).
2. **One entry per render batch** of the model's skin (count skin `+0x20`,
   or `+0x3F0` for an override): alpha = model alpha `+0x19C` x the batch's
   colour animation (`+0xA0`, 0x50 per colour) x its transparency animation
   (`+0xA8`, 0x20 each); a batch at alpha 0 is dropped. Otherwise a 64-byte
   entry is appended to the scene array (`scene+0x2C`: capacity, count,
   data; 0x70DAF0 / 0x70DB30 / 0x70DB50 grow it): type (opaque / blended /
   2), model, alpha, flags, batch and texture-unit pointers, the shader /
   material id through 0x70B040, and the sort depth: for a blended batch,
   the batch centre x its bone (0x7BCA80) and its squared length (a per-batch
   view-space depth), else the model's `+0x84`. A pointer to the entry goes
   into one or more pass lists (Storm growable arrays 0x4292E0 / 0x429320 /
   0x429340, 0x4291F0).
3. One entry per visible ribbon emitter (header `+0x134`, state `+0x3C8`,
   visible byte `+0xBC`, alpha x model alpha), the same way.
4. One more entry when `+0x1B8` is set.

So its cost follows the **number of drawn batches** (submeshes), not
animation: ~190 models, typically several batches each, about 100-200 ns
per entry (x87 alpha / depth math and cache misses into the model, its skin,
its animation arrays). Every entry holds this frame's alpha and camera depth,
and the lists start empty every frame.

What could make it cheaper:

- **Fewer drawn models.** Each drawn model costs here (~2 us), plus effects,
  lighting and its draw (`wrModels`). Distance culling of doodads does all
  of it at once: perf_boost's `PB_DoodadRenderDist` (terrain doodads, no
  code) and the WMO doodad filter (world-render-analysis 0.9.18 candidate 4,
  not built).
- **Replaying a skipped model's entries.** For a model m2animlod skipped
  (alpha animations not re-evaluated either), the entries could be copied
  from last frame with only the depth recomputed. That needs the entries
  kept per model across the array reset and the pass-list rules redone; a
  saving of perhaps 0.1-0.2 ms here. Not worth the risk at this size.
- **A faster copy of the loop** (SSE, horizons 4.2): same work, less time
  per entry. Only worth it with the shadow-call diff check.

None of these is a "do it less often" switch: the pass is the queue the draw
reads this frame.

## WMO doodad distance filter: tried, not kept

The code is on branch `attic/wmo-doodad-dist` (`src/modules/perf_wmodoodad.cpp`,
setting `wmodoodad_dist`), not merged: the readings below show it does not
pay. What it did: 0x683DD0 shows the props of the
visible WMO groups (show list `[0xC7CB10]`, rebuilt by the cull every frame)
and hides those that left the view (hide list `[0xC7CB4C]`). A prologue
detour runs first: each show-list doodad whose model (loaded) is farther than
`wmodoodad_dist` yards from the player's character (the camera only without a player; the first build used the camera) is
unlinked exactly as the client's loop unlinks (0x683DFE..0x683E36) and given
the hide list's treatment: its callback `+0xB4` with 2 (0x672D20: unqueue
0x710B90(0), draw flag off 0x710C50(0)), `++[0xC7B744]`. The client then
never queues it: no animate, effects, lighting, draw-list entry, shadow
(0x6D78F0) nor draw. Doodads with bounding radius x scale of at least
`wmodoodad_keep_radius` (10 yd) always stay. No fade: props pop in at the
distance. Stats: `DucielPerf_GetWmoDoodadStats` (seen, hidden, kept), a line
in `/dperf` and one per frame in `/dperf wr`.

First reading (Orgrimmar, m2animlod on in all three, ms per frame):

| `wmodoodad_dist` | 0 | 100 | 60 |
|---|---|---|---|
| fps (ms/frame) | 100.5 (9.96) | 114.5 (8.73) | 148.7 (6.72) |
| M2 models in the scene | 191 | 177 | 77 |
| WMO props looked at / hidden | - | 163 / 29 | 146 / 115 |
| `worldRender` | 5.06 | 5.07 | 3.04 |
| `wrScene` | 3.62 | 3.53 | 1.60 |
| `wrModels` (draw) | 1.90 | 1.85 | 0.74 |
| `wrM2Animate` | 1.23 | 1.17 | 0.39 |
| `wrDoodadsWmo` | 0.24 | 0.26 | 0.23 |

At 60 yd most of Orgrimmar's building props (115 of 146) are beyond the
limit: the M2 scene shrinks to 77 models, the CPU side of the scene drops
2 ms and the whole frame 3.2 ms (the GPU draws less too). At 100 yd only 29
are hidden and the change is within noise (the 100 yd run also looked at
more props: not quite the same view). The pass itself (`wrDoodadsWmo`) does
not get cheaper: the cull still lists every prop.

That first reading was with the camera **zoomed far out**: the distance is
measured from the camera, so props around the character were 60+ yards from
it. In **first person** (same area, ms per frame):

| `wmodoodad_dist` | 0 | 100 | 60 |
|---|---|---|---|
| fps (ms/frame) | 141.8 (7.05) | 147.1 (6.80) | 145.6 (6.87) |
| M2 models in the scene | 62 | 60 | 80 |
| WMO props looked at / hidden | - | 36 / 0 | 53 / 5 |
| `worldRender` | 2.78 | 2.71 | 2.86 |

In first person the cull already lists few props and nearly all are within
60 yards: nothing measurable is saved (the 60 yd run faced a busier view).
The filter pays only when the camera sees far over a city (zoomed out, high
up); there, at 60 yd, it hides props near the character too.

Second build: the distance is measured from the player's character, so props
around it stay at any zoom; zoomed out, only the far side of the city goes.

Reading with the second build (zoomed out as usually played, Orgrimmar):

| `wmodoodad_dist` | 0 | 100 | 60 |
|---|---|---|---|
| fps (ms/frame) | 116.7 (8.57) | 113.0 (8.85) | 107.8 (9.28) |
| WMO props looked at / hidden | - | 138 / 0 | 142 / 3 |
| `worldRender` | 4.44 | 4.67 | 4.71 |

Measured from the character, almost every prop the cull lists is within 60
yards of it (the cull already stops at the visible WMO groups): nothing is
hidden and nothing is saved. The first reading's gain came only from hiding
props next to the character. **Verdict: the WMO doodad distance filter does
not pay in this client;** the cost is the props near the player.

### When the client's code is patched

The call sites (the three root calls, plus the five timed calls) are redirected
only while `m2animlod` is on or a `/dperf wr` run is going, and put back to the
client's calls at the next SceneEnd otherwise ("call sites back to the
client's" in the log). If another DLL redirected one of them on top of ours,
all stay redirected (logged) and the detours just call through.

### Why a far model is not skipped ("fallback")

Each one is counted by reason: `fallbackBones` (its bone array or one of its
attached models' is not readable), `fallbackChild` (an attached model was not
stamped last frame), `fallbackInvert` (its `+0xFC` is not invertible). The
first 12 such models are logged in `Logs\ducielperf.log` ("m2animlod: not
skipped (...)") with their name, distance, bone count, the attached model at
fault and its stamp, and `+0xFC`'s scale and last column. `/dperf wr` prints
the split when there are any. In Orgrimmar there were 7.0 per frame in every
run, wherever the camera was.

### Raid replay benchmark (27 Nov 2026)

DucielReplay benchmark of the 26 Nov raid recording (`2026-11-26_195731.bin`,
BWL, a 103 s fight window, 29,542 messages fed), the same window every run;
5 runs with `m2animlod=0`, then 6 with `m2animlod=1` (ms per frame):

| | off (5 runs) | on (6 runs) |
|---|---|---|
| `wrM2Animate` | **1.937** (sd 0.011) | **1.850** (sd 0.018) |
| `worldRender` | 6.185 (sd 0.077) | 6.085 (sd 0.084) |
| avg frame | 10.537 (sd 0.437) | 10.225 (sd 0.386) |
| `uiUpdate` | 1.25 (0.74-1.70) | 1.06 (0.74-1.47) |

`wrM2Animate` drops 0.087 ms (4.5%), well outside the run-to-run spread; the
average frame is within noise (its spread comes from `uiUpdate`, which is
bimodal between runs: an addon, see netreplay.md). In a raid most players are
within 40 yards, so fewer models are skipped than in Orgrimmar (0.15 ms there).
No crash, no fallback problem: the logged fallbacks are `LootFX` models
kilometres away whose `+0xFC` has a last column of (0, 0, 0, 2) (not affine,
so not skipped), and attached shoulders / shields / Lightning Shield not
animated yet in the first frames of the replay.

## N worker threads (`m2anim_threads`, 0.9.66, default 3)

Horizons §4.3a. Code: the redirects in `src/modules/perf_m2animlod.cpp`, the
pool in `src/modules/m2pool_core.h`, test `tests/test_m2pool.cpp`.
**Built, host-tested, checked bit-exact in the world, measured: -0.12 ms
`wrM2Animate` in the raid replay with 3 workers (below).**

### The client's own job (read from WoW.exe)

- **The job object** is the M2 cache, global `0xCEEFB0` (`[scene+4]` of every
  CM2Scene). `M2Initialize(flags)` 0x706DD0 -> 0x706510: when the CPU count
  (GetSystemInfo, 0x429D20) is above 1, flag bit 4 is kept in `+4`; with it,
  two auto events are reset (`+0x1018` start, `+0x101C` done) and the
  **"Model2"** thread 0x706D10 is created (handle `+0x1020`).
- **The flag** comes from the CVar **`M2UseThreads`** ("multithread model
  animations", default "1", registered at 0x4028C6, pointer `[0x8826A8]`),
  read once at startup by 0x402980 (which also passes M2UseClipPlanes 2,
  M2UseShaders 1 and three more as bits). It is on unless Config.wtf has
  `SET M2UseThreads "0"` (not in this Config.wtf) or the machine has one CPU;
  it cannot change during a session.
- **0x706CD0** `__thiscall(job, fn, arg)`: stores fn / arg at `+0x1024` /
  `+0x1028`, SetEvent(start). **0x706D10** (thread): WaitForSingleObject(start)
  then loop: `+0x1010 = 1`, call fn (ecx = arg), SetEvent(done), wait start
  again, until `+0x1014` (quit). **0x706D00**: WaitForSingleObject(done,
  INFINITE).
- **0x707680** (scene animate), when `[[scene+4]+4] & 4`: starts the job on
  **0x707600(scene)** (0x707766), then the main thread calls 0x714260 for
  every *other* model of the `+0x20` list (`+0x48` twice per step, roots
  only: 0x7077B6), then waits (0x7077CC). Without the flag: every root on the
  main thread (0x707824). Effects (0x707839) and lighting (0x70785E) come
  after the wait, on the main thread, in both cases.
- **0x707600** walks **all** models of the list (`+0x48` once per step) and
  calls 0x714260 for each root (0x707662) with the same arguments as the main
  thread (scene `+0x9C`, scale 1, position 0, 1.0). 0x714260 returns at once
  for a model already stamped this frame, so the job takes every model the
  main thread has not finished yet: a crude work share, with a race the client
  accepts (both threads can be inside 0x714260 for the same model, the stamp
  being written at its end; both write the same values).

What the job path does differently from the main-thread path: nothing in
0x714260 itself (same function, same arguments); only who calls it. Attached
models are animated from inside their root's call (0x71875C), so the whole tree
is on the thread that took the root. Effects 0x718960 and lighting 0x7192B0 are
never on the job thread.

What 0x714260 touches besides its own tree: callees are leaf math (track
lookups 0x713D50 / 0x71AF20 / 0x71AE90 / 0x71AFF0 / 0x71B010, 0x7BDC40..,
D3DX matrix functions through their dispatch table 0x74A7C0), no allocator,
no random, no locks; one lazy static (a matrix initialised behind the byte
`0xCF04C4` at 0x715F45, the same constants every time). The client already runs
it on two threads, so N threads add no new kind of sharing, only more chances
for the ones that exist; the check mode below is what proves the results.

### What the pool does

With `m2anim_threads = N` (1-15) the job start (0x707766) does not wake the
"Model2" thread: it builds the scene's root list (the order 0x707600 walks) and
arms N worker threads of our own (same priority as the main thread; they get the
main thread's x87 control word, 0x027F). The main thread's every-other loop
(0x7077B6) returns at once that frame. At the job wait (0x7077CC) the main thread
claims roots like the workers (one interlocked counter, one root at a time), then
waits for the roots still running. A worker that had not woken up by then is
cancelled for that frame (it never touches the list), so a slow wake-up costs the
main thread nothing. Every root goes through the job thread's call (0x707662):
m2animlod's skip or 0x714260, exactly once (no double animation as in the
client's scheme). The client's job thread stays asleep; `m2anim_threads 0`
(live) gives it back at the next SceneEnd. With `M2UseThreads 0` the pool is
never used (logged once).

**Effects stay on the main thread.** 0x718960 is not separable as it is:
it links the model into the scene's shared lists (`+0x24` draw list, `+0x28`
emitter list, intrusive links at 0x719217..0x71924C), the particle emitter
update 0x7B5230 stores into a static float (`0xCF58E8`) and calls 0x64E850
(which writes the global `0xC53D40`), and it animates models spawned by
particles (0x7191B2) and recurses into attachments. Moving it needs the list
links deferred to a serial pass and the emitter globals made per thread; not
done.

### Check mode (`m2anim_threads_check = K`)

Every K-th scene animate: m2animlod skips are off for the frame, the roots run on
the pool (pass A); then, from the stamps every model of every tree had before the
frame, the roots run again serially on the main thread (B) and once more (C). The
whole CM2Model (0x428 bytes, allocated at 0x7073A0) and the bone matrices of
every model of every tree are compared byte for byte: A vs B (the pool against the
client's serial order) and B vs C (the control: what a second serial run changes
by itself). The game keeps C. The first 16 differences are logged
("m2anim_threads check: ... differ") with the model, the field and both values;
totals in `DucielPerf_GetM2AnimStats`: `checkFrames`, `checkModels`,
`checkBytes`, `checkDiffPool`, `checkDiffSerial`. Costs ~3 x the bone work on
those frames: not for benchmarks.

Login screen (1 root model, 3 workers, every 20th frame): every check bit-exact
in both comparisons. World (27 Nov, 18:45-18:47, 3 workers, every 20th frame,
m2animlod on): no difference logged in any check, pool vs serial or serial vs
serial.

### Raid replay benchmark (27 Nov 2026)

`2026-11-26_195731.bin`, same window every run, this branch's DLL (built from
`octowow/main`: 8.4 ms frames, ~12,200 frames per window, not comparable with
the 12.8 ms runs of the bench-spikes build), m2animlod on, ms per frame. Off:
11 runs (the first of 12 discarded); 3 workers: 5 runs (the first of 6
discarded).

| | client's job thread | `m2anim_threads=3` | |
|---|---|---|---|
| `wrM2Animate` | 1.099 (1.091-1.110) | **0.982** (0.971-1.001) | **-0.117** (-10.7%) |
| `m2Bones` (main thread) | 0.290 (21.3 roots) | 0.172 (11.2 roots) | -0.118 |
| `m2JobWait` | 0.045 | 0.015 | -0.030 |
| `m2Effects` | 0.401 | 0.414 | +0.013 |
| avg frame | 8.455 (sd 0.040) | 8.368 (sd 0.117) | -0.087 (within noise: one slow run, 8.568) |

The main thread's share drops from half the roots to a quarter (11.2 of ~43),
as expected with 3 workers + main, at the same cost per root; the wait for the
workers is a third of the wait for the client's job thread. Main-thread bones +
wait go from 0.335 to 0.188 ms (-0.147), `wrM2Animate` by 0.117 (effects a
little slower, likely models' data now in other cores' caches). In this replay
the main thread's bone share was only 0.29 ms, so this is close to all there is:
more workers would take at most another ~0.06 ms (main at 1/6 with 5). The
larger M2 cost left on the main thread is effects (0.40 ms).

### Settings and counters

| Key | Default | |
|---|---|---|
| `m2anim_threads` | 3 | worker threads (0 = the client's job thread; without the key 3, at most the CPU count - 1); live: `DucielPerf_M2AnimThreads(n)` |
| `m2anim_threads_check` | 0 | compare every K-th frame (above); live: `DucielPerf_M2AnimThreads(n, k)` |

`DucielPerf_GetM2AnimStats` adds `threads`, `threadsOn`, `poolFrames`,
`poolMainRoots` (roots the main thread took), `poolCancelled` (worker wake-ups
too late for their frame), `poolTooMany` (frames left to the client: more than
8,192 roots). New frame counters (benchmark summary, `bench_parts.csv`), main
thread: `m2Bones` (roots animated on the main thread, calls = roots), `m2Skip`
(m2animlod skip work), `m2Effects` (0x718960), `m2JobWait` (waiting for the
client's job or the workers). They are filled while the call sites are
redirected (m2animlod or m2anim_threads on).

## In-game checklist

Measure first: same spot, `/dperf wr 5` with `m2animlod` 0 then 1
(Stormwind central square; a raid or the Orgrimmar bank for many players).
Expect `wrM2Animate` down by most of the skipped share, `projValid` 1,
`sites` 3. Then look for:

1. **Turning the camera fast** in a crowd (right mouse, full circle): no
   distant model lags behind, shakes or slides; models coming in from the
   screen edge are posed correctly at once (they were animated at most 7
   frames earlier; watch for a one-frame pop).
2. **Mounts**: players mounted at 50-100 yd running past: rider stays on the
   mount, no gap between rider and saddle while the camera turns; your own
   mount (protected) unchanged.
3. **Weapons / helmets / shoulders** on distant players: stay in the hands
   and on the body while they run and while you turn.
4. **Attached spell effects**: buffs / auras with models (Power Word:
   Shield, Blessing glows, Frost Armor), channelled beams (Drain Life, Arcane
   Missiles), hearthstone / mount summon effects on distant players: stay on
   the body and follow it.
5. **Nameplates and chat bubbles** of distant units: stay above the heads
   while you turn and while the unit moves (they come from the bone queries).
6. **Particles**: torches and braziers, Molten Core lava / fire, rain of fire
   and blizzard at 40+ yd: emitted from the right place while turning.
7. **Units entering view**: walk round a corner into a group, turn round
   quickly: no T-pose or frozen pose for more than a frame.
8. **Your target and party**: animate every frame (no visible stepping) at any
   distance; change target to a far unit: smooth from that frame.
9. **DucielPerf's own world models** (`DP_SpawnModel`, rings, ground shapes,
   world markers): stay where they were put, at any distance and while turning.
10. **Big models** (dragons, Onyxia, Ragnaros, Gruul-size creatures): not
    posed oddly at the screen edge (raise `m2animlod_radius_pct` if they are).
11. **Distant stepping**: at 80+ yd, animation at 15 fps (60 fps / 4): should
    be hard to see; lower `m2animlod_far_every` to 3 or raise `m2animlod_far`
    if it is.
12. Switch `m2animlod` off and on in the options panel in a crowd: no
    hitch, no model stuck.

Report `/dperf wr 5` both ways and any item that fails (with distance and
whether the camera was turning).
