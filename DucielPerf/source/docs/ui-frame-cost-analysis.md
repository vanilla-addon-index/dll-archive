# UI frames: what the client's update, layout and render cost grows with

Analysis from the disassembly (fix B' implemented in `uilayoutfix.dll` and
measured in game, see B' below). WoW.exe 1.12.1
build 5875, image base 0x400000, disassembled with `tools/dis.sh`. Context:
PerfLog logs from 18 Nov 2026, Dire Maul pulls with about 100 nameplates and
pfUI. In combat 30 FPS with pfUI plates, 45 after the pfUI health-border fix
(backdrop frame replaced by textures), about 55 with the pfUI overlay hidden
or Blizzard plates; 60 out of combat with the same plates. Lua is only about
1.5 ms per frame and there is no disk, texture or packet work, so the rest is
the engine's own UI work, which grows with the number of frames and regions.

0.9.4 adds frame counters for each routine below (`ui*` keys of
`DucielPerf_GetFrameStats`, see the README). The measurements from a real
pull are in the next section; the layout queue turned out to be the hot spot
and is fixed by the separate test DLL `uilayoutfix.dll` (fix B below).

## Measurements (0.9.4, 18 Nov 2026)

100-plate pfUI pull (`CustomData\PerfLog_Hapto_NZoth_20261118_193714_2207.log`,
`X` lines carry the `ui*` counters after the first 9 values). Per frame:

| | out of combat (107 plates, mobs still) | in combat (106 plates) |
|---|---|---|
| FPS / frame time | 60 | 44-48 / 21 ms |
| `uiLayout` (0x768ED0) | 0.23 ms | ~7.8 ms |
| `uiResize` calls (0x768D20) | 158 | ~1,625 (~15 per plate) |
| `uiLayoutQueue` (0x7681B0) | 0.10 ms | ~6.5 ms over ~1,625 calls |
| `uiRender` (0x7657D0) | 3.4 ms | ~14.5 ms |
| `uiUpdate` (0x765650) | | 2.2 ms |
| `uiBatch` (0x765920) | 0.03 ms | 0.13 ms |

- One frame level per plate made no difference: the batch rebuild (2.) is
  ruled out, `uiBatch` is tiny.
- The queue costs ~4 µs per call (3.6 µs at ~900 calls, 4 µs at ~1,625):
  barely superlinear in the number of calls, because the cost of a call is
  the length of the pending list at that moment (about the number of plates
  and frames queued but not laid out yet), not the number of calls.

**The counters nest (inclusive timers).** `uiLayoutQueue` runs inside
`uiLayout` (resizing a frame queues its dependents) and `uiResize` too;
`uiLayout` is not mainly in `uiUpdate`: most of it runs inside `uiRender`.
The world is drawn from the UI render: CGWorldFrame's draw callback (0x482D70,
queued into its batch by 0x482D40 through 0x773110) runs during 0x7657D0's
batch drawing, renders the scene (0x483460) and at its end updates every
nameplate's screen position (0x48377B -> 0x4B1460: each plate 0x4B14A0,
SetPoint when it moved) and then calls ResizePending (0x4B1495 `jmp
0x768ED0`). So moving nameplates are laid out inside `uiRender`, and
`uiRender` also contains the 3D scene. Callers of 0x768ED0: 0x765799 and
0x7656BA (OnLayerUpdate), 0x4B1495 (nameplates, in the world render),
0x608D40, 0x6EE1E6, 0x46AC56, 0x49457F. Do not add `uiLayoutQueue`,
`uiResize` and `uiLayout`, or `uiLayout` and `uiRender`.

## World and swap counters (0.9.6)

`uiRender` contains the 3D world, so 0.9.6 splits it. Found by
disassembly (`tools/dis.sh`) and cross-references (direct calls, jumps and
dword pointers to each address in WoW.exe); none measured in game yet.

**`worldRender` = 0x482D70, CGWorldFrame's draw callback.** 0x482D40
(CGWorldFrame's draw-layer override, `__thiscall(frame, batch, layer)`, ret
8) first calls the base CSimpleFrame one (0x76B3A0) and, for layer 0 only,
queues `push esi; push 0x482D70; call 0x773110` into the batch: that pointer
(at 0x482D5B) is the only reference to 0x482D70, so it runs while
0x7657D0 draws the batches. 0x482D70 (`__thiscall(worldFrame)`, plain `ret`):

```
00482E5F  call 0x58b090      ; save/set the transforms (two identity matrices)
00482E67  call 0x58b0b0
00482E6E  call 0x482ea0      ; world update            -> worldUpdate
00482E75  call 0x483460      ; world scene render
00482E7A  call 0x6c7900
00482E82  call 0x58b040      ; restore the transforms
00482E8A  call 0x58b050
```

0x483460 is the scene: Gx state and matrix calls (0x589xxx/0x58Axxx),
the world/map render (0x6701xx, 0x672xxx, 0x7074B0..0x708900), and at its
end the chat bubble pass (0x48377B `call 0x4B1460`). Hooking 0x482D70 rather
than 0x483460 puts the world update inside `worldRender` too, so
`uiDraw = uiRender - worldRender` is the UI's own work (batch rebuilds, draw
calls, text) and nothing of the world. Its only caller (0x482E75) and the
callback's single reference make the identification unambiguous.

**`worldUpdate` = 0x482EA0** (only caller 0x482E6E, `__thiscall(worldFrame)`,
plain `ret`). Not rendering: reads the ms clock (0x42C010) against the last
input time `[0xCF0BC8]` for the AFK (300,000 ms) and idle-logout
(1,800,000 ms: 0x493E0 + 0x1B7740) timers, updates the camera
(`[worldFrame+0x65B8]`: 0x511BC0, 0x511C50, 0x50C860), stores the update
time at `+0x65BC`, then 0x524CD0, 0x482CA0, 0x66FCC0(now, last) and
0x670DA0 with the per-object callback 0x483340 (ClntObjMgrObjectPtr 0x468460
on each GUID), 0x61F680, 0x61E930. It is the per-frame world/object update
the world frame does before drawing. It runs inside `uiRender` and
`worldRender`. I did not trace every callee, so other per-frame object work
elsewhere in the main loop (outside the UI callback) is not in this counter.

**`chatBubbles` = 0x4B1460** (only caller 0x48377B, at the end of the scene
render; `__thiscall`, plain `ret` through its tail jump). Named `worldPlates`
in 0.9.6-0.9.7, but it is the chat bubble position pass, not nameplates
(checked for 0.9.8): it walks the list at `[0xB6F038]` (`+0x318` next),
which 0x4B1870 / 0x4B1360 fill with 0x358-byte objects allocated with the
source file string at 0x8465F4 (`...\Source\Ui\ChatBubbleFrame.cpp`; RTTI
`.?AVCGChatBubbleFrame@@` at 0x846630), linked at `+0x314` into the list
head 0xB6F034. 0x4B14A0 runs per bubble (screen position, SetPoint when it
moved), then `jmp 0x768ED0` (the resize-pending pass). It works; it is ~0 ms
because there are few bubbles. It contains part of `uiLayout`. The Lua fields
`worldPlatesMs/Calls/Bytes` are still filled (same data) for PerfLog 1.13.0.

**Nameplate timing: still to be found.** Nameplates are `CGNamePlateFrame`
(RTTI `.?AVCGNamePlateFrame@@` at 0x860F44, `NamePlateFrame.cpp` string at
0x87DA80, code around 0x7CB000-0x7CC000), driven from unit code. Candidate
calls (which one runs per frame is not proven): 0x607080 -> 0x7CBAA0,
0x6086E0 -> 0x7CB6D0 / 0x7CBB40, 0x6087F0 -> 0x7CB250, 0x608A90 -> 0x7CBE20,
0x60CDD0 -> 0x7CBB40, and 0x6122E0, which tail-jumps to 0x7CBA70.

**`present` = 0x58A960, GxScenePresent(mask)** (`mov eax,ecx; mov ecx,
[0xC0ED38]; push eax; call [edx+0x68]; ret`; callers 0x442696 and 0x4426BE in
the main frame function, 0x406917, 0x78CEAD, 0x78D6A3). `[0xC0ED38]` is the
Gx device; vtable slot 0x68 of the D3D device (vtable 0x809EF8, slot at
0x809F60) is 0x5A1910:

```
005A191D  test [esi+0xf2c]   ; device usable?
005A1933  call 0x592430
005A193A  call 0x5a17a0      ; SceneEnd: IDirect3DDevice9::EndScene (vtbl+0xA8)
                             ;   ducielperf's SceneEnd hook = frame boundary
005A1943  call [eax+0x14]
005A1946  [esi+0x20a] set:   ; GPU sync ("fix lag"): event query Issue/GetData
                             ;   loop with OsSleep(0) (0x5A1982), or lock and
                             ;   unlock the back buffer (vtbl+0x48/+0x34/+0x38)
005A1A0E  call [edx+0x44]    ; IDirect3DDevice9::Present(0,0,0,0)
005A1A22  call 0x5a1680
```

The hook is on the client's own wrapper, not on the D3D vtable (DXVK's
d3d9.dll). Because EndScene inside it is the frame boundary, the detour
counts only the time from the end of `onFrameEnd` (the new frame's start) to
the wrapper's return: GPU sync + Present + 0x5A1680, in the frame that
starts there. A call without EndScene (device lost, `[esi+0xf2c]` = 0) is not
counted. Present on DXVK includes its frame pacing and any vsync wait, so a
large `present` with a small rest of the frame means the GPU or the frame
limiter, not the CPU, sets the frame rate.

Nesting: `uiRender` > `worldRender` > (`worldUpdate`, `chatBubbles` >
part of `uiLayout`); `uiDraw` = `uiRender` - `worldRender` (clamped at 0);
`present` is outside `uiRender`.

## Summary

The UI runs once per frame from one callback. Three parts of it scale with
the number of frames, and two of them only cost when things change, which
fits "same plates, 60 FPS out of combat, 30-45 in combat":

1. **Layout queue scan, O(pending^2)** (`uiLayoutQueue`). Every time a frame
   is queued for layout (SetPoint, SetWidth/Height, a parent that moved...),
   the client scans the *whole* pending list and calls a virtual function
   on each of the 9 anchor slots of every pending frame. With P frames
   queued in one frame, that is about 9 x P^2 / 2 virtual calls. 100 plates
   that move every frame, each with several anchored child frames, can put
   several hundred frames in the list.
2. **Whole-level batch rebuild** (`uiBatch`). A change to one region (a
   health bar value, a texture moving with its plate, a font string's text)
   marks its *(strata, frame level, draw layer)* dirty, and the render pass
   then rebuilds that layer's batch for **every frame on that level** and
   re-sorts it. All plates of an addon usually share one strata and level,
   so one plate changing rebuilds all of them.
3. **One draw call per textured region, every frame** (in `uiRender`). The
   batch is sorted by texture, but each entry is still drawn with its own
   draw call. This does not depend on combat, so it is mostly the base cost
   (and why fewer frames/regions per plate helped), not the combat drop.

The OnUpdate dispatch itself is a plain walk of the frames that have an
update entry (`uiOnUpdate` calls = frames updated); its cost is mostly the Lua
inside, which PerfLog already measures.

## The code

### 0x764330: the UI callback (once per frame)

Registered by the CSimpleTop constructor (0x764180, `push 0x764330` then
`call 0x442800`). CSimpleTop's single instance is at `[0xCF0BD8]` (vtable
0x81C380).

```
00764337  mov esi,[0xcf0bd8]      ; CSimpleTop
0076433E  mov ecx,esi
00764340  call 0x765650           ; OnLayerUpdate(elapsed)   -> uiUpdate
00764345  mov ecx,esi
00764347  call 0x7657d0           ; OnLayerRender()          -> uiRender
```

ClassicAPI detours this callback (it pushes 0x764330 to its MinHook
wrapper), so its own per-frame work runs around both.

CSimpleTop layout used below: `+0xCD4` = 9 strata pointers (one per frame
strata). A strata: `+0x0` "batches dirty" flag, `+0x4` "overlap flags dirty"
flag, `+0x8` level count, `+0x14` level array. A level: `+0x10C` dirty mask
(one bit per draw layer: BACKGROUND, BORDER, ARTWORK, OVERLAY, HIGHLIGHT),
`+0x114`/`+0x118` its render batches. Frames: `+0xC0` strata, `+0xC4` frame
level, `+0xB4` flags, CLayoutFrame part at `+0x24`.

### 0x765650: CSimpleTop::OnLayerUpdate(float elapsed)

`__thiscall`, `ret 4`.

1. Destroys frames queued for deletion (list at `+0xCC8`).
2. `call 0x768ED0`: resize-pending pass (below).
3. For the 9 strata, for every level, walks the level's update list (next
   frame at `frame+0x310`) and calls `frame->vtbl[0x38](elapsed)`. For a
   plain frame that is 0x76B2C0 (CSimpleFrame::OnLayerUpdate): if the frame
   has an OnUpdate script (`frame+0x128`), run it with `arg1 = elapsed`
   (`call 0x7026F0`). Model frames etc. override it and call 0x76B2C0 first.
   ClassicAPI detours 0x76B2C0 (its RunnerHook) and patches several of its
   call sites.
4. `call 0x768ED0` again (0x765799; ClassicAPI patches this call site to
   run its own code before the original), so layout changed by the OnUpdate
   scripts is applied in the same frame.

### Layout: the pending list (0x768ED0, 0x7680E0, 0x7681B0)

Pending frames form one global intrusive list: link offset `[0xCF0BEC]`,
sentinel 0xCF0BF0, first element `[0xCF0BF4]`. `layout+0x3C` bit 4 = "in the
list", `layout+0x38` = retry counter (6).

**0x7680E0 (CLayoutFrame "resize now or later")**: called from every
SetPoint/size change (11+ call sites, e.g. 0x765155, 0x7679F8, 0x767BCD).
Either resizes at once (`call 0x768D20`) or, if not possible / deferred,
queues the frame with `call 0x7681B0` (and recurses into the frame's
dependents list at `+0x34`).

**0x7681B0 (queue for layout)**, `__thiscall(layout)`:

```
007681D8  mov ebx,[0xcf0bf4]          ; first pending frame
...
00768202  lea esi,[ebx+0x4]           ; its 9 anchor points
00768205  mov edi,9
00768210  mov ecx,[esi]
00768212  test ecx,ecx
00768214  jz next
00768216  mov eax,[ecx]
00768218  call [eax+0xc]              ; point->GetRelativeTo()  (virtual)
0076821B  cmp eax,[ebp-0x4]           ; == the frame being queued?
00768220  mov [ebp-0x8],ebx           ;   remember the last pending dependent
...
00768226  dec edi / jnz               ; 9 points
00768236  mov ebx,[esi+ebx+0x4]       ; next pending frame, until the end
```

then inserts the frame before the *first* pending frame anchored to it (the
walk stops after the frame where a point matched), or at the **tail** when
there is none (0x7682E5: before the sentinel). Before all this, a frame that
is already in the list returns at once (0x7681CF: link `next` non-zero), so
there is a dedup and it is O(1). Retry counter `+0x38 = 6` in both cases.
The point call is CFramePoint::GetRelativeTo (vtable 0x81C44C, slot 3 =
0x767D70, `mov eax,[ecx+0xC]; ret`): trivial, so the cost per pending frame
is memory, not code: the frame's link, its 9 point slots and each point
object (separate allocations), mostly cache misses, ~10-25 ns per pending
frame. The frames anchored to a newly queued frame are almost never pending
(dependents are queued *after* their anchor is resized), so the walk is
nearly always the whole list: ~4 µs per call means a list of a few hundred
frames, which is what 100 moving plates (and the children queued while they
are laid out) give. Nothing in the call re-queues dependents: that is done by
the caller 0x7680E0 (with layout flag 2 it queues each dependent instead of
itself) and, presumably, by the size-change notification 0x768D20 calls
(`vtbl[0]`, not traced), each dependent through 0x7680E0 -> 0x7681B0: ~15
calls per plate. 0x7681B0's only caller is 0x7681A0 (in 0x7680E0). So
queueing costs O(pending list length) per call, and a frame where P frames
get queued costs O(P^2). The watchdog's EIP samples in this loop
(0x768212 / 0x768218: 113 samples, the most sampled non-Lua engine address in
`Logs\ducielperf_freezes.log`) come from loading freezes where the whole UI
is laid out at once, but the same loop runs in combat whenever many frames
move.

**0x768ED0 (resize pending)**, no arguments: up to 32 passes over the list;
for each frame `call 0x768D20` (CLayoutFrame::Resize: CalculateRect
0x767A20, compare with the old rectangle at `+0x40..+0x4C`, notify size
changes). A frame whose rectangle can't be computed yet (`eax = 0`) stays
in the list and its retry counter `+0x38` drops; at 0 it is dropped.
`uiResize` calls = frames laid out; `uiLayout` = this pass.

### 0x7657D0: CSimpleTop::OnLayerRender()

For each of the 9 strata:

1. If strata `+0x4`: for every frame with flags bit 1 (top-level frames),
   `call 0x765A90` decides whether a higher frame in the same strata covers
   it (it walks the frames of every higher level: O(top-level frames x
   frames above)) and sets frame flag 0x10.
2. If strata `+0x0` (batches dirty): `call 0x765920` for **every level**.
   0x765920 (CFrameStrataLevel::BuildBatches) returns at once if the
   level's dirty mask `+0x10C` is 0; otherwise, for each dirty draw layer:
   clear the batch (0x7731D0, which also destroys its CGxStringBatch, i.e.
   the level's text), call `frame->vtbl[0x44](batch, layer)` for **every
   frame of the level** (each frame re-adds all its regions of that layer),
   then `qsort` the batch entries by texture (0x7731A0, 28-byte entries).
3. For every level, render its batches: 0x76FB00 sets the render states,
   then for each batch entry: set the texture if it differs from the
   previous entry, and issue one draw (0x58A2A0 / 0x58A2E0 / 0x58A340), then
   the batch's text (0x5C1EF0).

The dirty bits are set by 0x764A60 (CSimpleTop::NotifyDrawLayerChanged
`(frame, layer)`: `level->+0x10C |= 1 << layer; strata->+0 = 1`), called
from CSimpleFrame's own notify (0x76A990, one layer; 0x76A9D0, all five
layers), which regions call when their texture, color, texcoords, size,
position or text change. Frames with flag 0x2000 (set by 0x76A400, used by
scroll frames, 0x786CF4) keep their own batches instead (0x76B530) and do
not dirty their level.

So the unit of rebuild is (strata, level, draw layer), not the frame: one
health bar update on one plate rebuilds and re-sorts that layer for every
plate sharing the strata and level, and a plate whose position changes
dirties all its layers.

### Other per-frame walks

- 0x764EB0 (CSimpleTop: remove empty levels from a strata) walks **all**
  frames (list at `+0xCC4`) once per empty level. Called from 0x7650F0
  (raise a top-level frame), not every frame. EIP samples at 0x764F1E /
  0x764FA3 (43) are from that.
- Font strings: the outline flags (`OUTLINE` 0x8713xx, `THICKOUTLINE`) are
  font object properties; I did not trace how the glyph rendering uses them.
  The measured ~4 FPS for OUTLINE probably comes from more vertices/texture
  pages per string, multiplied by the level-wide text rebuild above (the
  text of the whole level is rebuilt with its batch). Not verified.

## What to measure with 0.9.4

On a 100-plate pull, with `DucielPerf_FrameStats(1)` and PerfLog reading
`DucielPerf_GetFrameStats(last)`:

- `uiLayoutQueueMs` and `uiLayoutQueueCalls`: if the time per call grows
  with the number of calls (it should, if the list is long), the O(P^2) scan
  is real. Compare in and out of combat.
- `uiBatchCalls` per frame (levels rebuilt) and `uiBatchMs`: in combat vs out
  of combat with the same plates.
- `uiRenderMs - uiBatchMs`: the draw part (expected similar in and out of
  combat).
- `uiOnUpdateMs - Lua time`: OnUpdate dispatch overhead (expected small).
- `uiResizeCalls`: frames laid out per frame.

## Possible fixes (not implemented)

### A. Addon side (pfUI): one frame level per plate (no client patch)

Because rebuilds are per (strata, level, layer), giving each plate its own
frame level (e.g. `plate:SetFrameLevel(base + i % 64)`, children relative
to it) would make a health change rebuild only that plate's level. Risk:
none for the client; plates may overlap in a different order (they already
do: nameplates are not depth sorted). Expected gain: most of `uiBatchMs` in
combat, if the counters show it is large. This is the first thing to try,
and it can be tested in a few lines of Lua before any DLL work.

Also: fewer regions per plate (fewer draws and smaller rebuilds), and not
re-setting values that did not change (pfUI already does the backdrop part).

### B'. Implemented: dependents-list search (uilayoutfix.dll)

Simpler than the index below and needs no extra state: every CLayoutFrame
already has a dependents list (`+0x34`, entries `{prev, next, CLayoutFrame*,
point mask}`), kept exact by the client's SetPoint (0x767C70), SetAllPoints
(0x767DB0), ClearPoint (0x767B50), ClearAllPoints (0x767620) and the
destructor (0x768E20), through AddDependent (0x767EE0) and RemoveDependent
(0x767FA0). ClassicAPI's ClearPoint calls 0x767FA0 too, SuperWoW and
ClassicAPI create points only through 0x767C70. The pending frames anchored to
`this` are exactly its pending dependents with a matching point (checked with
the same GetRelativeTo test). None (the usual case): tail; one: before it;
several: the first of them in list order, found by walking from the head and
stopping there (never longer than the client's walk, no point calls); more
than 32: the client's code. The insertion is a port of the client's.

`tests/test_uilayout.cpp` runs it against a literal port of 0x7681B0 on 300
random frame graphs x 4,000 operations: identical lists and retry counters
after every operation. On the host, a 106-plate x 15-frame pass (1,590 queue
calls) takes 10.4 ms with the client's port (~6.5 µs per call, close to the
4 µs measured in game) and 0.15 ms with the fix (~0.1 µs per call). Expected in game: `uiLayoutQueue` from ~6.5 ms to a few tenths of a
ms in the 100-plate pull, i.e. ~6 ms off a 21 ms frame (44-48 FPS -> about
60). Verify mode (`UILayoutFix_Verify(1)`) runs both searches on every call
in game and logs any difference.

**In game (uilayoutfix 0.1.0, 18 Nov 2026, Hapto, 100-plate Dire Maul pull
with pfUI, verify off, ~1,600 queue calls per frame in combat):**

| Per frame (combat) | Client's search | uilayoutfix |
|---|---|---|
| `uiLayoutQueue` | 6.2 ms | 0.27 ms |
| `uiLayout` | 7.4 ms | 1.56 ms |
| `uiRender` | 14.4 ms | 8.5 ms |
| FPS | 46-49 | 60 (flat, capped) |

The prediction held: the layout queue cost is gone (~0.17 µs per call).
The ~6 ms `uiRender` drop was not predicted and is not explained yet. An earlier verify run
compared both searches on 4,370,110 calls with 0 mismatches (none 4,368,993,
one 487, walk 615, fallback 0). Verify mode costs as much as the client's
search (it runs it on every call), which hid the gain in the first test: it
is for checking only, never for FPS measurements.

### B. Layout queue index (ducielperf or a ClassicAPI-candidate test DLL)

(Not needed any more, see B'.) Replace 0x7681B0's linear scan with an index:
for each pending frame, which pending frames are anchored to it. The client's
list order and insert rule would stay the same (insert before the first
pending dependent), only the search changes. It needs to see every insertion and removal of the list
(0x7681B0, 0x7680E0's unlink, 0x768ED0's unlink, 0x768E7B's unlink, frame
destruction) to keep the index in sync; a desync gives a wrong layout order,
which the client tolerates (a frame that can't be laid out is retried up to
6 times and 32 passes), but a frame whose retries run out is dropped
unlaid. Risk: medium (five code paths, and ClassicAPI and SuperWoW also call
or patch 0x768ED0). Expected gain: `uiLayoutQueueMs` minus a small constant.
Only worth it if the counters show `uiLayoutQueueMs` is several ms.

A cheaper bytes-checked variant: cap the scan (e.g. only the first N
pending frames) and insert at the head otherwise. Order then is only a hint;
correctness relies on the retry mechanism above, so frames with long anchor
chains could need more passes or, in the worst case, be dropped. Not
recommended without a test UI.

### C. Merge draws of consecutive same-texture entries (render)

**Built in 0.9.65 as `uimerge` (off by default), see docs/ui-batch-merge.md.
In game (27 Nov 2026, Stormwind, ~1,300 regions): UI draw calls 1,200-1,300 ->
150-215 per frame, `uiDraw` about 1.2 -> 0.5 ms, picture identical.** After the sort, consecutive entries with the same texture and states could be
drawn with one call. That changes vertex/index buffer handling in 0x76FB00
and the batch build; it belongs in a larger render patch, high risk, and
DXVK already makes draws relatively cheap. Not proposed for now.

### Where a ClassicAPI-side fix would go

ClassicAPI (brues-code/ClassicAPI) already owns the UI update path: it
detours 0x764330 and 0x76B2C0 (RunnerHook) and patches the 0x765799 call to
ResizePending. A layout-queue index (B) fits there best, next to that code.
Per Duciel's plan it would first be built here as a separate test DLL (its
own build target, loaded by an extra `dlls.txt` line after ClassicAPI,
bytes-checked, switchable, off by default), tested in game, then proposed
upstream; ClassicAPI.dll itself is not modified. Built as `uilayoutfix.dll`
(fix B'; its source, `src/uitest/`, was removed in 1.0: the same fix is the
`layoutqueue` perf part of ducielperf.dll since 0.9.5). It only detours
0x7681B0, which ClassicAPI does not touch (it calls 0x7680E0, 0x767C70 and
0x767FA0, detours 0x764330 / 0x76B2C0 and patches the 0x765799 call), so it
chains with ClassicAPI without changing what ClassicAPI does.
