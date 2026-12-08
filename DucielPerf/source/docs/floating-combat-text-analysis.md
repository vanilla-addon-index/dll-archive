# Floating combat text: how the in-world damage numbers work

Analysis from the disassembly (`tools/dis.sh` plus a string/xref scan of
WoW.exe 1.12.1 build 5875, image base 0x400000), 19 Nov 2026. Context:
PerfLog shows that while ~100 DoT numbers float over a big pull,
`worldRender` goes from ~240 to 450-590 ms/s (about +5 ms per frame for 1-2 s
after each tick) and FPS drops to 40-48; `CombatLogPeriodicSpells 0` removes
the dips. Goal: an optional, native cap and merge for these numbers.

Nothing here is measured in game yet. 0.9.11 adds counters for the functions
below (`ft*`, see the end). Confidence tags:

- **proven**: read directly from the code (single xref, explicit constant,
  obvious data flow).
- **likely**: consistent with the code but one step is inferred (a callee
  not fully read, a name).
- **guess**: plausible, not checked.

## Summary

- The numbers live in the **PlayerName.cpp world text module** (the same one
  that draws unit names over heads), code 0x6C6C80-0x6C8D00. Each unit has
  one **container** (`[unit+0xC7C]`) with **4 number slots**; a 5th number
  for a unit that already has 4 is **dropped**, not queued (proven). There is
  no global cap: 100 DoT'd mobs = up to 400 live numbers.
- Every number is a `WORLDTEXTSTRING` (0x80 bytes, from the pool at
  0xCE880C) holding its own **GxString** in the damage text batch 0xCE8800
  (font `DAMAGE_TEXT_FONT`). Type 0 (normal hit, which is what every DoT tick
  is) lives **1500 ms**, rises 2.0 units and fades out from 760 ms (proven,
  table at 0xCE8828).
- Every frame, inside `worldRender` (0x482D70 -> 0x482E7A -> 0x6C7900), each
  live number is aged, its alpha set, projected to the screen and its
  GxString moved (0x6C7CC0). Whenever its scale changes, its GxString is
  **destroyed and rebuilt** (0x6C82C0 -> 0x6C81A0). Crit numbers (type 2)
  animate their scale, so they rebuild on every frame of their life. Type 0
  has a constant scale, so it builds once (proven).
- All damage numbers are drawn in **one batch call** (0x6C8820 ->
  0x5C1EF0(0xCE8800) -> 0x5C8B70), which walks the batch's fonts and draws
  each string in turn (0x5C9730 per string). Whether that is one draw call
  per string is likely but not proven.
- Cheapest interception points: **one call site** creates every number
  (0x6C788D `call 0x6C73F0`), and one per-frame call updates each unit's
  numbers (0x6C792C `call 0x6C6D40`). A cap and a merge both fit in a
  wrapper around 0x6C73F0 (details at the end).

## CVars and the spawn decision

CVar registration, 0x603280 (proven; `0x63DB90` = CVar register, result
stored after the next call's setup):

| CVar | string | CVar* stored at |
|---|---|---|
| `PetMeleeDamage` | 0x860E74 | `[0xC4D9CC]` |
| `PetSpellDamage` | 0x860E2C | `[0xC4D99C]` |
| `CombatDamage` | 0x860DF0 | `[0xC4D944]` |
| `CombatLogPeriodicSpells` | 0x860CD0 | not stored: looked up by name (0x63DE30) at each use |

`CombatHealing` does not exist in this build (no string). Healing numbers
are not shown by the 1.12 client. `[CVar+0x28]` is the integer value
(proven: every check is `cmp [eax+0x28], 0`).

**Who calls the spawn** (all proven by xref unless noted):

```
SMSG_PERIODICAURALOG (0x24E) -> 0x626DD0
    0x626DEE  CVar "CombatLogPeriodicSpells" == 0 -> return (no number, no log)
    reads target GUID, caster GUID, spell id, aura count; per aura, switch on
    the aura type; periodic damage: damage, school, absorbed, resisted
    0x626F47  call 0x6128B0(target, &casterGuid, damage, spellRec, crit=0)
              (0 damage: 0x626F82 call 0x607140, "absorb"/"resist" text)
SMSG_SPELLNONMELEEDAMAGELOG (0x250) -> 0x5E85E0: 0x5E8883 call 0x6128B0, 0x5E88D1 call 0x607140
SMSG_SPELLDAMAGESHIELD (0x24F) -> 0x5E84E0: 0x5E8580 call 0x6128B0
0x6244B8 call 0x6128B0 (crit from the hit flags): in the melee path; the 0x6255B0
    handler (opcodes 0x143-0x14A incl. SMSG_ATTACKERSTATEUPDATE 0x14A) is the
    likely caller, chain not traced
```

**0x6128B0**, `__thiscall(targetUnit, &attackerGuid, amount, spellRec,
crit)`, ret 0x10 (proven): the damage number.

1. target GUID == the active player `[0xC4DA98/9C]` -> no number (no
   numbers over yourself).
2. 0x607230(attackerGuid) -> 0x5EFEA0: is the attacker you (al=1) or your
   pet (al=0)? Anyone else -> no number (likely: return codes 0/1 seen,
   0x5EFEA0 not read).
3. `CombatDamage` 0 -> no number.
4. `snprintf(buf[32], "%d", amount)` (0x64A7F0, format at 0x835154).
5. colour: your spell (spellRec non-zero and `[spellRec+0x24]` bit 0x8000
   clear): `0xC4D8A0`; your melee: 0 (type default); pet spell: needs
   `PetSpellDamage`, colour 0xC4D8A0; pet melee: needs `PetMeleeDamage`,
   colour 0xC4D8CC.
6. `0x6C7840([target+0xC7C], type = crit ? 2 : 0, buf, colour, 0)`.

Other spawners of 0x6C7840 (proven): 0x607140 (miss/dodge/absorb... text
from the string table at 0x86582C, type 0), 0x607260 (`"%s: %d"` with `XP`,
type 4), 0x6072E0 (`"%s: %s"` with `HK`/`DK`, type 5).

**0x6C7840** `__thiscall(container, type /*EDX*/, text, colour*, x)`, ret
0xC (proven): skips when the container's owner is the camera's target and
the camera is in first person (`[camera+0x88/0x8C]`, 0x50D390: likely
"first person"), or when 0x468570 returns non-zero (guess: world not
ready); else `0x6C73F0(container, type, text, colour, x)` at **0x6C788D**,
the only call to 0x6C73F0.

**0x6C73F0**, the add, `__thiscall(container, type, text, colour*, x)`,
ret 0x10 (proven):

```
for slot 0..3: if [container+0x20+4*slot] == 0 -> free slot
no free slot -> return                      ; the hit is dropped
owner = ClntObjMgrObjectPtr([container+0x10/0x14])   (0x468460)
0x608640(owner, &pos)                       ; unit position (likely: head/top)
pos.z -= [0x807A40]
[container+0x20+4*slot] = 0x6C8570(type, &pos, text, colour, x)
```

## Data structures

**Container** (one per unit; `PLAYERNAMEDESC`, RTTI string 0x86C6E0, pool
0xCE870C, created by 0x6C76A0 from 0x60701C, freed by 0x6C77D0). Proven
unless noted:

| offset | |
|---|---|
| +0x00/+0x04 | list link (TSList, link offset `[0xCE8728]`) |
| +0x08 | the unit name's GxString (name module) |
| +0x0C | name position |
| +0x10/+0x14 | owner GUID |
| +0x18 | flags: 1 = name text dirty, 2 = name position dirty |
| +0x1C | frame stamp (compared to `[0xCE8724]`, bumped once per frame by 0x6C78A0 from 0x4835FC) |
| +0x20..+0x2C | **4 number slots**, `WORLDTEXTSTRING*`, 0 = free |
| +0x30 | float: name height offset |

The list of all containers: head `[0xCE8730]`, tail `[0xCE872C]`; next =
`[node + [0xCE8728] + 4]`; end = 0 or a value with bit 0 set (proven: the
walk in 0x6C7900).

**Number**, `WORLDTEXTSTRING` (RTTI string 0x86C9C8, 0x80+ bytes from the
pool 0xCE880C, built by 0x6C8570, destroyed by 0x6C86A0 = vtable[0] dtor
0x6C8650 + pool free). Vtable 0x811314. Proven unless noted:

| offset | |
|---|---|
| +0x00 | vtable 0x811314 |
| +0x04 | 0 at creation, never seen read (guess: unused) |
| +0x08 | type 0..5 (index into the type table) |
| +0x0C/+0x10 | half width / half height of the string on screen (set by the rebuild) |
| +0x14..+0x1C | world position at spawn (vec3) |
| +0x20 | colour ARGB (from the caller's colour, or the type default); alpha byte +0x23 rewritten each frame |
| +0x24 | spawn time (ms, 0x42C010) |
| +0x28 | GxString handle (0 until the first update builds it) |
| +0x2C | current scale (float; -1.0 at creation, forces the first build) |
| +0x30..+0x38 | screen position given to the GxString |
| +0x3C | text, char[0x40] (copied with a 0x40 limit, 0x64A5A0) |
| +0x7C | icon index (type 5 only, from the caller's last argument) |

There is **no amount field**: the number is only its text.

**Type table** at 0xCE8828, 0x1C bytes per type, filled once at startup by
0x6C79A0 (static initialiser; proven):

| type | use | rise | fade-in end (ms) | fade-out start (ms) | lifetime (ms) | scale start -> end | colour |
|---|---|---|---|---|---|---|---|
| 0 | normal hit, every DoT tick, miss text | 2.0 | 150 | 760 | **1500** | 0.0183 -> 0.0183 | 0xFFFFFFFF |
| 1 | ? (no caller found) | 2.0 | 150 | 90 | 1500 | 0.0183 -> 0.0183 | white |
| 2 | crit | 0 | 150 | 1000 | 1500 | 0 -> 0.0275 (curve 0x8112DC) | white |
| 3 | ? | 2.0 | 150 | 1000 | 1500 | 0.0183 | from 0x4A2C10 |
| 4 | XP | 0 | 500 | 2000 | 4500 | 0.0183 | from 0x4A2C10 |
| 5 | honor (icon) | 0 | 500 | 2000 | 4500 | 0.0183 | from 0x4A2C10 (0xCE88B4, via 0x6C7B60) |

Field offsets in an entry: +0 rise, +4 fade-in end, +8 fade-out start,
+0xC lifetime, +0x10 scale start, +0x14 scale end, +0x18 colour. The
lifetime is read live (`[type*0x1C + 0xCE8834]`) by every update, so
**changing it at runtime changes how long numbers stay** (proven by the
reads; not tried).

## Per frame: update and render

`worldRender` 0x482D70 calls **0x6C7900 at 0x482E7A** (its only call,
proven), after the world update and the scene:

```
0x6C7900:
  now = 0x42C010()
  for each container c in [0xCE8730]:
      0x6C6D40(c, now)        ; at 0x6C792C: update its numbers
      0x6C6E00(c)             ; at 0x6C7933: queue icon quads (type 5 only)
  jmp 0x6C8820                ; at 0x6C7945: draw
```

**0x6C6D40** `__thiscall(container, now)`, ret 4 (proven): the owner is
looked up (0x468460); if it has no model (`[obj+0xD8]`) or 0x710450(model)
fails (likely: model not in view), the numbers are **not updated at all**
that frame (neither aged out nor moved). Else, for each non-empty slot:
owner = camera target in first person -> destroy; else 0x6C86C0 ->
**0x6C7CC0(number, now)**, which returns 0 when the number expired ->
destroy (0x6C86A0) and clear the slot.

**0x6C7CC0** `__thiscall(number, now)`, ret 4 (proven):

1. `t = now - [n+0x24]`; `t >= lifetime` -> return 0.
2. **scale**: 0x6C80B0(t): type 2 follows a 3-segment curve (0x8112DC),
   others `start + (end-start) * t/lifetime`; minimum 0.001. Then 0x6C82C0:
   if the scale differs from `[n+0x2C]`, store it and **0x6C81A0 rebuilds
   the GxString**: free the old one (0x5C1D00), measure the text with the
   damage font at that scale (0x64A6F0, 0x5C2050, 0x5C2070), create a new
   GxString (0x5C1C30), add it to the batch 0xCE8800 (0x5C1E60) and store
   the half size in +0x0C/+0x10.
3. no GxString -> return 1.
4. **alpha**: 0x6C82E0(t): fade-in / hold / fade-out from the type table,
   written to +0x23, then 0x5C2750 (set colour) and 0x5C27A0 (shadow colour,
   0xCE8804).
5. **position**: rise = t/lifetime * rise (0x6C8070) added to the spawn
   z; world -> screen through the camera (0x768320, 0x483EE0; off screen ->
   return 0, i.e. **the number dies** when it leaves the screen: likely);
   clamped to the screen edges; `0x5C2770(string, &screenPos)` ->
   0x5CCB10: stores it and 0x5CDF70 **recomputes the string's vertex
   positions** (loops over its glyph count at +0x9C; likely).

**0x6C8820** (proven entry and `ret`; render internals likely): sets up
matrices, **0x5C1EF0(0xCE8800) -> 0x5C8B70**: Gx render states, then for
each font in the batch (0x5C8FE0) and each string of that font (0x5C9730):
draw. Then, if any icons were queued by 0x6C7F10 (array at 0xCE87F0: count
`[0xCE87F4]`, 0x18-byte entries), draws their quads with the raid-target
textures (0xCE88DC, 15 textures).

**Where the ~5 ms per frame likely goes** (guess until the 0.9.11 counters
are read): 100-400 numbers each doing an object lookup, a projection, a
colour set and a vertex recompute per frame (0x6C6D40 / 0x6C7CC0), plus one
string draw each in 0x6C8820. Crits add a full string rebuild per frame
each. The new counters split exactly these: `ftUpdate` vs `ftRender`, and
`ftRebuild` shows whether rebuilds matter.

## Call graph

```
worldRender 0x482D70
  0x482E7A call 0x6C7900  WorldText pass                      [ftPass]
     0x6C792C call 0x6C6D40  per unit: update its 4 slots     [ftUpdate, calls = units]
        0x6C86C0 -> 0x6C7CC0  per number: age/scale/alpha/pos
           0x6C82C0 -> 0x6C82D6 call 0x6C81A0  rebuild GxString [ftRebuild]
        0x6C86A0  destroy (expired / first person)
     0x6C7933 call 0x6C6E00  per unit: icons (0x6C7F10)
     0x6C7945 jmp 0x6C8820   draw damage text batch + icons   [ftRender]
packet handlers -> 0x6128B0 / 0x607140 / 0x607260 / 0x6072E0
  -> 0x6C7840 (filters)
     0x6C788D call 0x6C73F0  find a free slot of 4            [ftSpawn, bytes = created]
        0x6C745C call 0x6C8570  allocate + fill WORLDTEXTSTRING
```

Unit names over heads use the same containers but a different path: a
model render callback (0x6C7780, registered by 0x6C76A0 through 0x710DB0)
calls 0x6C6E90, which draws through the batch `[0xCE8734]` (font
`UNIT_NAME_FONT`). Not part of the damage numbers.

## Measured in game (0.9.11, 19 Nov 2026)

Duciel, big DoT pull, `/dperf ft`, 47-50 FPS, ~240 units in the world text
list:

| | during DoT ticks | between ticks |
|---|---|---|
| `ftLive` (numbers alive) | avg 47, max 93 | avg 19, max 101 at the window start |
| `ftPass` | 2.64 ms/frame | 0.55 ms/frame |
| `ftUpdate` | 2.57 ms/frame (~12,000 calls/s = ~240 units x ~50 FPS) | 0.51 ms/frame |
| `ftRender` | 0.05 ms/frame | 0.03 ms/frame |
| `ftSpawn` created | 94/s | 0 |
| `ftRebuild` | ~0 | 0 |

So the draw is negligible and no strings are rebuilt (DoT ticks are type 0:
constant scale). Nearly all of the cost is the per-unit update, and it grows
with the numbers alive: about **0.05 ms per live number per frame** on top of a fixed ~0.5 ms for
walking ~240 units that show nothing ((2.57 - 0.5) / 47 = 0.044; from the two
windows, (2.57 - 0.51) / (47 - 19) = 0.074). Inside it, per number: age and alpha
(0x6C82E0), world -> screen (0x768320 / 0x483EE0) and moving the GxString
(0x5C2770 -> 0x5CDF70, vertex recompute). 0.9.12 times these separately.

## Interception points for a cap and a merge

Both go into **one wrapper of 0x6C73F0** (the only creator; redirect the
call at 0x6C788D, bytes `E8 5E FB FF FF`, like the 0.9.7 call-site hooks).
The wrapper runs on the main thread, during packet handling, never during
the world text pass, so it may read and change the container and its
numbers freely. 0x6C7840 ignores the return value.

**(a) Cap** (done in 0.9.12 as `ft_cap`, see below). Keep a live count (increment in the wrapper when a slot got
filled, decrement at the three destroy calls 0x6C6CFA, 0x6C6DDE, 0x6C6E7A,
or recount by walking the container list once per frame as 0.9.11's
`ftLive` does). When the count is >= N, return without calling the
original: the hit is simply not shown, as the client already does when a
unit's 4 slots are full. Optionally cap only type 0 from 0x626F47 (DoTs):
a call-site hook there can set a "periodic" flag for the duration of its
0x6128B0 call. Risk: low (the client already drops numbers this way).

**(b) Merge** (not implemented yet; the 0.9.12 wrapper on 0x6C788D is where it goes, before the cap check). In the wrapper, before calling the original, for type 0 (or
0 and 2) with a numeric text: look for a slot of the same container with
the same type and colour (compare the RGB of +0x20: alpha changes), whose
text is numeric and whose age (`now - [n+0x24]`) is below a merge window
(e.g. 400-700 ms). If found: new amount = `atoi(n+0x3C) + atoi(text)` (or
an amount kept in a side table keyed by the number's pointer, with the hit
count), write the new text (`"%d"`, or `"%d (x%d)"`) into +0x3C (< 0x40
bytes), set `[n+0x2C] = -1.0f` so the next update rebuilds the GxString
from the new text (0x6C82C0 -> 0x6C81A0, the same path as creation), and
optionally reset `[n+0x24] = now` so it lives another 1500 ms (it then
also restarts its rise from the spawn position). Do not call the original.
The side table must forget pointers when numbers die (hook the three
destroy calls, or validate by checking the pointer is still in a slot of
the container). Risk: low-medium (only fields the client writes itself;
the rebuild path is the client's own).

**(c) Data knob, no hook** (done in 0.9.12 as `ft_life_ms`, see below). Lower type 0's lifetime (`[0xCE8834]`, 1500
ms) and its fade-out start (`[0xCE8830]`, 760): fewer numbers alive at a
time, everything else unchanged. Read live by every update (proven), but
the effect on how it looks is untested.

## What 0.9.11 measures

Counters (behind the existing `framestats` option; `DucielPerf_GetFrameStats`
fields `<name>Ms/Calls/Bytes`):

| counter | hook | meaning |
|---|---|---|
| `ftPass` | call 0x6C7900 at 0x482E7A | whole pass: updates + icons + draw |
| `ftUpdate` | call 0x6C6D40 at 0x6C792C | per-unit update; calls = units per frame |
| `ftRender` | prologue 0x6C8820 (reached by a jmp, no call to redirect) | damage text batch draw + icons |
| `ftSpawn` | call 0x6C73F0 at 0x6C788D | add attempts; bytes = numbers created (the rest hit 4 full slots) |
| `ftRebuild` | call 0x6C81A0 at 0x6C82D6 | GxString builds (creation + every scale change) |
| `ftLive` | none (walk of 0xCE8730 after `ftPass`; at its start in 0.9.11) | gauge: calls = numbers alive, bytes = containers in the list; ms = 0 |

Nesting: `worldRender` > `ftPass` > (`ftUpdate` > `ftRebuild`, `ftRender`).
`/dperf ft [seconds]` prints them over the next 1-30 s (ms/s, ms/frame, calls/s,
created/s, live average and maximum).

## 0.9.12: finer timers and two settings

Not tested in game yet.

**Finer timers** (framestats, inside `ftUpdate`; each at its call, the
targets are shared functions so only these calls are redirected):

| counter | call(s) | what |
|---|---|---|
| `ftLookup` | 0x6C6D60 `call 0x468460`, 0x6C6D79 `call 0x710450` | per unit, numbers or not: the object lookup and the model check |
| `ftScale` | 0x6C7CF7 `call 0x6C80B0` | scale; contains `ftRebuild` |
| `ftAlpha` | 0x6C7D0A `call 0x6C82E0` | fade: alpha, GxString colour (0x5C2750) and shadow colour (0x5C27A0) |
| `ftProject` | 0x6C7D58 `call 0x768320`, 0x6C7D96 `call 0x483EE0`, 0x6C7EA3 `call 0x509520` | view rect, world -> screen, rect conversion (3 calls per number) |
| `ftMove` | 0x6C7EFF `call 0x5C2770` | GxString position (0x5CCB10 -> 0x5CDF70: vertex positions recomputed) |
| `ftCapped` | none | DoT numbers not created because of `ft_cap` |

What is left of `ftUpdate` after these (`ftUpdate - ftLookup - ftScale -
ftAlpha - ftProject - ftMove`) is the loop itself, the age test, the rise
(0x6C8070), the clamping and the timers' own cost (each timed call adds two
QueryPerformanceCounter reads, ~40-60 ns: with ~50 numbers x 6 calls that is
~15 µs per frame, noticeable next to 0.05 ms per number, so compare runs
with the same counters on).

**`ft_life_ms`** (ducielperf.cfg, Features page, `/dperf ftlife <ms>`; 0 =
off, default): writes type 0's row of the table at 0xCE8828 (+4 fade-in
end, +8 fade-out start, +0xC lifetime). Lifetime = the value (300-3000 ms),
fade-out start scaled like the client's (760/1500 of it), fade-in 150 ms
(half the fade-out start if that is shorter). Example 900: 150 / 456 / 900.
Written only if the row holds the client's 150 / 760 / 1500; set back to 0
it restores what it saved, unless something changed the row on top of ours
(then it is left alone). Applied from the second rendered frame on (the
client fills the table in its startup code). Only type 0: normal hits,
every DoT tick, miss/absorb text. Crits (type 2) also live 1500 ms, but
they are direct hits only in 1.12, so they are rare next to DoT ticks; XP
and honor (types 4 and 5, 4500 ms) are not damage. The rise distance stays
the same, so shorter numbers rise faster. The number of numbers alive is
about proportional to the lifetime (900 ms: ~60%).

**`ft_cap`** (ducielperf.cfg, Features page, `/dperf ftcap <n>`; 0 = off,
default; 1-1000): while `n` or more numbers are alive, new **DoT tick**
numbers are not created. Hooks, on only while the cap is set (and with the
frame counters for the counting part): the add at 0x6C788D (skip = what the
client does when a unit's 4 slots are full; 0x6C7840 ignores the result),
the pass at 0x482E7A (the live count: a walk of the container list after
each pass, ~1 µs for ~240 units, plus the numbers created since), and two
calls of the periodic aura log handler 0x626DD0, which mark "periodic"
while they run: 0x626F47 `call 0x6128B0` (the damage number) and 0x626F82
`call 0x607140` (absorb/resist text). Direct hits, crits, misses and
everything else are always created (still at most 4 per unit, the client's
own limit). A number of a unit that disappears is counted until the next
pass (at most one frame of over-counting, never under).

## In-game results 2026-11-19 (0.9.12)

Readings over 6 s (`/dperf ft 6`), same fight setup each time:

| setting | live avg | live max | ftPass ms/frame | notes |
|---|---|---|---|---|
| baseline | 19 | 101 | 0.92 | |
| `ft_life_ms 900` | 31 | 101 | 1.75 | |
| `ft_cap 30` | 25 | 101 | 1.07 | 23 capped/s |
| both | 18 | 80 | 0.49 | |

`ftProject` is ~90% of `ftUpdate`: ~14-17 µs per call, ~3 calls per live
number per frame.

Slowest frame: a trap landing on ~101 mobs at once, 96.6 ms (worldRender
11.6 ms, ftPass 4.72 ms, 101 numbers created). The cap does not help there:
those are direct hits, not DoT ticks.

Next candidates:

- (a) an optional cap scope that also covers direct AoE hits (trap, Volley),
  not only periodic damage;
- (b) caching the projection per unit per frame, since the ~3 projections
  per number per frame dominate `ftUpdate` (0.9.13: the cost is not the
  projection but the screen-rect placer behind it, see below).

## 0.9.13: why the projection is slow (the placer)

Disassembly of the three calls that `ftProject` times inside 0x6C7CC0
(19 Nov 2026). The in-game 0.9.12 reading was ~14-17 µs per call, 3 calls
per live number per frame (the "3 calls" are these three different
functions, one call each, not the same call repeated).

**Two of the three calls are cheap** (proven, read in full):

- **0x768320** (call 0x6C7D58, `ecx = [0xB4B2BC] + 0x24`): copies a 4-float
  view rect from `+0x40` if bit 0 of `+0x3C` is set. ~10 instructions.
- **0x483EE0** (call 0x6C7D96, `ecx = [0xB4B2BC]`, the world frame):
  world -> screen. Subtracts the camera position (`[wf+0x65B8]+8`),
  multiplies by the stored 4x4 matrix at `wf+0x3B0` (0x7BCB40, 16 fmul),
  divides by w, maps to the viewport (`wf+0x3A0..0x3AC`, 0x41AD80) and
  returns 0 when behind the camera or outside the view rect. ~120 x87
  instructions; no camera matrix rebuild, no model, bone or attachment
  lookup (the position is the number's own spawn position + its rise,
  computed inline in 0x6C7CC0; the unit's position is only read once, at
  creation, by 0x6C73F0).

**The third one is the cost: 0x509520** (call 0x6C7EA3, `ecx = 1`, `edx =
&rect`) is not a coordinate conversion: it is the client's **screen-rect
placer**. It moves the number's rect so that it does not overlap the rects
already placed this frame, which is why the numbers of one unit, and of mobs
packed together, are pushed apart instead of drawn on top of each other.
The search node's RTTI name is `BFSNODE` (string at 0x84F43C). Proven
structure:

```
0x509520(layer=1, &rect)               ; only caller 0x6C7EA3
  width/height of the rect, clamped to the screen (0x41AE60/0x41AE70)
  0x509720(&out, layer, &rect, &moved) ; call 0x50957E (other caller 0x509F49: 0x509EC0, from 0x608D37)
     0x5097A0(&res, layer, rect)       ; the search
     moved = res != rect; out = (centre x of res, top of res)
  0x509E20(&rect)                      ; keep it on screen
  0x509660(layer, &rect)               ; append the rect to the layer
```

- **Layers**: two `TSGrowableArray<rect>` at 0xBE0B8C + 16 * layer
  {capacity, count, data, grow}. Layer 1 is emptied once per frame at
  0x483774 (`call 0x509500`, ecx = 1) right before the chat bubbles
  (0x48377B call 0x4B1460), which place theirs in it (0x608D37 -> 0x509EC0
  -> 0x509720, likely the bubbles: not traced further); then every floating
  number appends its rect. Layer 0 is emptied at 0x483640 when
  `[wf+0x3F0] & 1` (not used by the numbers). A rect is {top, left, bottom,
  right} in the client's screen units (y up).
- **The search 0x5097A0** (proven): clamp the rect into the screen
  (0x509BF0 mode 0, returns edge flags), pick a direction order from the
  flags (0x509D80: row 0..8 of the table 0x8087E0, 4 directions per row),
  `maxIter = (W / width + 1) * (H / height + 1)` (0x509DD0), then a FIFO
  search over `BFSNODE`s (0x1C bytes: list link, rect, a field always -1;
  queue TSList at 0xBE0BF4, free list at 0xBE0C34, nodes recycled, new ones
  from SMemAlloc 0x6462E0). Each pop: if the rect crosses a screen edge
  (0x509BF0 mode 1) it is dropped; else, for each of its row's 4
  directions, the direction function (table 0x808870: 0x5091C0 up, 0x509300
  left, 0x509360 right, 0x5093C0 down) calls 0x509220, which **scans the
  whole layer** for the first rect it overlaps (unordered compares count as
  overlapping) and pushes the rect past it in that direction. If nothing
  overlaps (the pushed rect equals the rect), that rect is the answer; else
  the pushed rect is appended to the queue. After `maxIter` pops, or an
  empty queue, the original rect is returned unchanged.
- **Why it is slow** (structure proven, the cost split likely): there is no
  visited set, so the same rects are queued and rescanned over and over, and
  each pop does 4 full layer scans (4 x87 compares with `fnstsw` per layer
  rect), 4 edge-flag calls and node list operations. The k-th number of a
  frame is tested against the k-1 numbers before it plus the chat bubbles,
  so the cost per frame grows with the square of the numbers in one screen
  area, and a number with no free spot near it runs all `maxIter` pops (a
  few hundred for a damage number) before giving up. In the host test's
  packs: ~370 pops but only ~54 distinct rects per placement. This fits
  the in-game reading: 0x768320 and 0x483EE0 cost well under 1 µs, so the
  ~15 µs average of the three is ~45 µs per number in 0x509520. 0.9.13's
  `ftPlace` counter times 0x509520 alone to confirm it.

So nothing in the projection itself is worth caching per unit or per frame
(the matrix is already stored, the anchor is the number's own position):
the redundant work is inside the search.

## 0.9.13: `ft_projcache`

Tested in game 2026-11-19 (results at the end).

`ft_projcache=1` (ducielperf.cfg, Features page, `/dperf ftproj 0|1|2`;
default 0 = the client's code) redirects the call at **0x50957E** (`E8 9D 01
00 00`, byte-checked like the other call-site hooks, failures logged per
hook) to a copy of 0x509720 whose search is `ftplace::placeFast`
(src/modules/ftplace_core.h):

- same algorithm, same direction order, same arithmetic (each client
  operation there is one float add or subtract stored to a float, which is
  identical in SSE and in x87 at any precision), same give-up rule;
- every pop is still counted against `maxIter` (the queue keeps every entry,
  duplicates included), but **each distinct rect is scanned against the
  layer once** per search (hash of its bits), and that one scan serves its 4
  directions (the first overlapping rect does not depend on the direction);
- the client's own functions are called for the parts with x87 subtleties:
  0x509BF0 (clamp and edge flags), 0x509D80 (direction row), 0x509DD0
  (`maxIter`);
- it reads the layer live and keeps nothing between calls (so no per-frame
  invalidation is needed), and does not append to the layer: 0x509520 still
  does that with the client's 0x509660 after it returns;
- it falls back to the client's code (counted; the totals are logged when
  the setting changes) on anything unexpected: layer > 1, count >
  capacity, a direction row > 8, `maxIter` > 16384, a search needing more
  than 8192 distinct rects or 65536 queue entries, not the main thread. It is
  not enabled at all if the tables 0x808870 / 0x8087E0 differ from build
  5875's.

**Visual difference: none expected.** The result is the same rect, bit for
bit: `tests/test_ftplace.cpp` compares it with a literal port of the
client's loop on 63,000 random placements (packs of 1-200 mobs, up to 400
rects, duplicate rects, searches that give up): 0 differences, ~7x faster
than that port (the port is native SSE code; the client's is x87 with an
`fnstsw` per compare, so the gain in game should be at least that). The
client keeps the search nodes it allocates for later searches; ours does not
allocate any. That changes no result: the queue order does not depend on the
free list (0x509B00 links a recycled node to the head, but 0x5097A0 re-links
every child to the tail).

`ft_projcache=2` is a **verify mode**, never the default: both searches
run, the client's result is the one used, each difference is counted
(`ftPlaceCheck` bytes) and the first 10 are logged to ducielperf.log with the
rect, both results and the layer size. Use it once in game to check the
claim above.

Counters: `ftPlace` (0x509520 alone, inside `ftProject`; bytes = placements
done by our search), `ftPlaceCheck` (verify: calls = compared, bytes =
mismatches).

## 0.9.13: `ft_merge`

Tested in game 2026-11-19 (results at the end).

`ft_merge=N` (ducielperf.cfg, Features page, `/dperf ftmerge <N>`; 0 = off,
default; 1-1000): damage numbers of one spell that land within **100 ms** of
the group's first hit are shown normally up to N; the further hits of the
group are not created, and the group shows **one** number with the sum and
count of all its hits instead, e.g. `9620 (102 hits)`.

- **Group key**: the spell record pointer (0 = melee), the colour pointer
  the client gives the number (your spells 0xC4D8A0, your melee 0, pet melee
  0xC4D8CC), periodic or direct, and the number type: crits (type 2) are
  their own group. 100 ms from the first hit, fixed (not sliding): a Volley
  wave or a trap's synchronized ticks arrive within a few frames, while DoTs
  applied at different times tick at different times and mostly stay
  individual. Up to 16 groups at once (a 17th reuses the oldest).
- **Amounts**: a prologue hook on **0x6128B0** (the damage number of every
  hit: periodic log, spell log, damage shield, melee; bytes `55 8B EC 83 EC
  24 8B 45` checked) records the amount and spell while it runs; the add
  wrapper at 0x6C788D (the one `ft_cap` uses) sees the number being created
  inside it. The periodic marks of `ft_cap` (0x626F47, 0x626F82) tell
  periodic from direct and are on while either setting is.
- **Not merged**: miss / dodge / parry / immune / absorb / resist text
  (0x607140: not an amount, shown as before), XP and honor (types 4 and 5),
  anything created outside 0x6128B0.
- **The merged number** goes on the player's target if the target was hit in
  the group, else on the first unit hit. It is created with the client's add
  (0x6C73F0) and the merged text. Later hits of the group rewrite its text
  (`+0x3C`, at most 63 characters), set its scale to -1.0 (`+0x2C`) so the
  next update rebuilds the string through the client's own path (0x6C82C0
  -> 0x6C81A0), and set its spawn time (`+0x24`) to now: it lives 1500 ms
  (or `ft_life_ms`) after the group's last hit, and restarts its rise and
  fade-in from its spawn point (small jumps while the group grows). If the
  target is hit only after the merged number appeared on another unit, it is
  destroyed there (the client's 0x6C86A0, slot cleared) and recreated on the
  target. If the anchor's 4 slots are full it goes on the unit of the current
  hit, else the anchor's oldest number of the same type becomes the merged
  one. A merged number that expired or left the screen is recreated at the
  group's next hit. Containers are checked against the world text list
  before use.
- **`ft_cap` still applies**: to the individual numbers as before, and the
  merged number of a periodic group is not created while the cap is reached
  (the group keeps counting).

Counter: `ftMerged` (calls = hits folded into a merged number, bytes =
merged numbers created); `/dperf ft` shows `merged/s into N numbers` on the
`ftSpawn` line.

## In-game A/B (0.9.13)

With `framestats` on, the same pull each time:

```
/dperf ftproj 0
/dperf ft 6      baseline: ftProject, ftPlace (ms per 1000 calls)
/dperf ftproj 2
/dperf ft 6      verify: "verify: N compared, 0 different" expected
/dperf ftproj 1
/dperf ft 6      ftPlace and ftProject should drop, positions unchanged
/dperf ftmerge 10
/dperf ft 6      "merged/s into N numbers", fewer created/s, lower ftLive in AoE
/dperf ftmerge 0
```

## In-game results 2026-11-19 (0.9.13)

`/dperf ft 6`, same pull type each time, `ft_life_ms 900` and `ft_cap 30` on:

| setting | ftPass ms/frame | ftPlace ms per 1000 | worst frame ftPass ms | notes |
|---|---|---|---|---|
| `ftproj 0` (client) | 0.77 | 25.3 | 6.06 | |
| `ftproj 2` (verify) | | | | 7790 compared, 0 different |
| `ftproj 1` | 0.23 | 4.9 | 1.21 | |
| `ftproj 1` + `ftmerge 10` | 0.11 | | | live avg 7, max 12; 47 merged/s into 7 numbers |

- The placer (0x509520) is confirmed as the cost: `ft_projcache 1` makes a
  placement ~5x cheaper and cuts `ftPass` by ~70% (worst frame 6.06 -> 1.21
  ms); verify mode found no difference on 7790 placements.
- `ft_merge 10` halves `ftPass` again; the merged text (e.g. `9896 (100
  hits)`) displays correctly. Feedback: the first N hits of a group still
  show as individual numbers next to the merged one (0.9.14 changes that).

## 0.9.14: `ft_merge` merges the whole group

Not tested in game yet.

In 0.9.13 the first N hits of a group stayed on screen as single numbers
next to the merged one (several `96` beside `9896 (100 hits)`). In 0.9.14,
when a group gets its (N+1)-th hit, the numbers it already showed are
removed and the merged number counts every hit, as before (its sum and
count always included the shown hits). `ft_merge 1` therefore means: any
group of 2+ hits is one number. Groups are unchanged: spell record, periodic
or direct, colour, number type (crits separate), 100 ms from the first hit.

- **Recording**: for a hit that is shown, the add wrapper (0x6C788D ->
  0x6C73F0) compares the unit's 4 slots before and after the client's add
  and stores the new number's pointer, its unit and its spawn time
  (`+0x24`) in the group (up to 1000 per group, the largest N).
- **Removal**, at the hit that merges the group, before the merged number
  is created: each recorded number is removed with the client's own destroy
  (0x6C86A0, what an expired number gets in 0x6C6D40) and its slot cleared,
  the same path 0.9.13 uses to move a merged number to the target. This runs
  in packet handling, never inside the world text pass, so no list is being
  walked. A number is only removed if its unit is still in the world text
  list, the pointer is still in one of that unit's slots, and its type and
  spawn time are unchanged; else it already expired, or its memory now holds
  another number (the pool reuses it), or ft_merge reused it, and it is left
  alone.
- **Why not age it out instead** (set `+0x24` in the past): 0x6C6D40 skips
  a unit whose model is not in view, so such a number would neither expire
  nor move until it is; the destroy is immediate.
- **Latency**: none added; the merged number appears at the hit that merges
  the group, as in 0.9.13, and the removed numbers vanish in the same frame.
  With the anchor's slots freed, the merged number now usually goes on the
  anchor (target, else first unit hit) instead of reusing one of its slots.
- The `ft_merge` log line now also reports the shown numbers removed.

Host tests (`tests/test_watchdog.cpp`, through the real add detour with fake
units): threshold 3 -> the first 3 shown, the 4th hit removes them and shows
`100 (4 hits)`; threshold 1 -> `96`, then `192 (2 hits)` and nothing else; a
number whose spawn time changed after it was recorded is not removed.

In game:

```
/dperf ftmerge 10
/dperf ft 6      no single numbers left next to "N (M hits)" after an AoE
/dperf ftmerge 1
/dperf ft 6      every multi-hit wave is one number; single hits still show
/dperf ftmerge 0
```
