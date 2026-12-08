# Shadow calls: diff-checking a replacement against the client

The safety net for replacing client functions
([wow-1.12-performance-horizons.md](wow-1.12-performance-horizons.md) 4.2 and 5.4):
run the client's function and a replacement on the same inputs, compare
what they produce, and log any difference. Code:

| File | What |
|---|---|
| `src/core/shadowcall_core.h` | the mechanism: declared memory, comparison, reports (pure, host-tested) |
| `src/core/shadowcall.h/.cpp` | DLL side: settings, hooks, `Logs\ducielperf_diff.log`, Lua |
| `src/modules/normalize_core.h`, `shadow_normalize.cpp` | the demo target, 0x6720F0 |
| `tests/test_shadowcall.cpp` | host tests, including the demo on a hooked copy of the client's code |

## Modes

Per target, setting `shadow_<name>` in `ducielperf.cfg`, or live with
`/run DucielPerf_DiffCheck("<name>", "check")`:

| Mode | Hook | Cost | What runs |
|---|---|---|---|
| `0` / `"off"` (default) | none (disabled: the client's bytes are back) | nothing | the client's function |
| `1` / `"on"` | detour | one branch | the replacement |
| `2` / `"check"` | detour | a counter; a check every Nth call | the client's function; every Nth call both, compared |

In check mode the game always keeps the client's results, so turning it on
never changes behaviour (as long as the replacement only writes the memory
declared for it, below).

Other settings: `diffcheck_every=64` (check one call in N), `diffcheck_log=8`
(mismatches per target written in detail).

`DucielPerf_DiffCheck()` writes every target's totals to `Logs\ducielperf.log`
and the diff log. `DucielPerf_DiffCheck("normalize")` returns a table:
`mode, every, seen, checked, bitexact, within, mismatches, valuesDiffer, logged,
skipped, worstUlps, worstAbs, fpuControlWord`. Totals are also logged at every
new Lua state (`/reload`, login) and when check mode is switched off.

## A checked call

1. `declare(regions, args...)` lists, from the arguments, the memory the
   function reads and writes: pointer, size, typed fields (and a stride for
   arrays of structs);
2. the regions are copied (the inputs);
3. the replacement runs; the regions are copied (its outputs);
4. the inputs are put back; the client's function runs; the regions are
   copied (the reference, left in place for the game);
5. return values and every region are compared: fields within their
   tolerance (bit-exact by default), bytes that no field covers bit-exact,
   `skip` fields ignored. Regions the function only reads are compared too,
   which catches a replacement that writes to its inputs;
6. a call with any difference is counted. The first `diffcheck_log` are
   logged with the arguments, the inputs by field, and each difference with
   its absolute difference and distance in ulps.

Each target's first check also logs the x87 control word and MXCSR it ran
under. For floats, the worst ulps and absolute difference are tracked over
all compared values, matches included, which is what you need to choose a
tolerance.

Float tolerance per field: `f32("pos", 0, 3, ulps, abs)`: a value matches if
the bits are equal, or the values are at most `ulps` apart, or `|a - b| <= abs`.
With both at 0 (the default) the comparison is bit-exact: +0 and -0 differ,
and NaN payloads must match. With a tolerance, any NaN matches any NaN.

Limits, by design (these are for leaf functions): memory outside the
declared regions is neither restored nor compared; other side effects (calls
into the engine, globals not declared) are not undone; regions must not
overlap; a call that arrives while a check is running (recursion, another
thread) runs the client's function unchecked and counts as `skipped`. Each
target gets 64 KB of scratch space on its first check, enough for about
21 KB of declared memory per call. Larger calls are skipped and counted.

Sample report (from the test: the float port of the demo, below):

```
normalize: MISMATCH at check 1 (call 1): 2 of 3 values differ; x87 CW 0x027F (53-bit, nearest), MXCSR 0x1F80
  args: 0x016FF890, 0x0
  in vec @0x016FF890, 12 bytes
    v[0] = -224.561035 (0xC3608FA0)
    v[1] = 0 (0x00000000)
    v[2] = 4.70398219e+16 (0x5B271E78)
  differences (client vs replacement):
    vec.v[0]: -4.77384974e-15 (0xA7ABFEFE) vs -4.77384932e-15 (0xA7ABFEFD), |d| 4.24e-22, 1 ulps
    vec.v[2]: 1 (0x3F800000) vs 0.99999994 (0x3F7FFFFF), |d| 5.96e-08, 1 ulps
```

## Adding a target

```cpp
#include "../core/shadowcall.h"

typedef void(__fastcall *Fn)(float *v, uint32_t edx);   // the client's signature (__thiscall as __fastcall)
shadow::Target<Fn> g_t;

void __fastcall replacement(float *v, uint32_t edx) { ... }

const shadow::Field k_vec[] = {shadow::f32("v", 0, 3)};             // bit-exact
void declare(shadow::Regions &r, float *v, uint32_t) { r.add("vec", v, 12, k_vec); }

void __fastcall detour(float *v, uint32_t edx) { shadow::call<&declare>(g_t, v, edx); }

// at startup, after checking the client's bytes:
g_t.name = "mything";
g_t.repl = &replacement;
shadow::add(g_t, "mything", 0x123456, (void *)&detour, (void **)&g_t.orig);
```

Field helpers: `f32 f64 u8 u16 u32 i32 u64 skip`. Use `r.add(name, ptr, size, fields, stride)`
for arrays of structs, and `r.add(name, ptr, size)` for raw bytes. A float
return value is compared with `g_t.ret_ulps` / `g_t.ret_eps`. Call
`shadowtargets::install()` (in `shadow_normalize.cpp`) to register new targets.

## The demo: 0x6720F0, vector normalize

`C3Vector::Normalize`, `__thiscall(float v[3])`, 59 bytes of x87, 9 callers:
`len = sqrt(x*x + y*y + z*z)`, `inv = 1.0f / len`, `v[i] = inv * v[i]`. All
intermediates stay on the x87 stack; only the three results are stored as
float. Two SSE2 ports (`normalize_core.h`):

| Port | x87 CW 0x027F (53-bit, the client's) | x87 CW 0x007F (24-bit) |
|---|---|---|
| `normalizeDouble`: arithmetic in double, stores to float | **bit-exact**: 250,000 random vectors, all exponents, zero, inf, NaN, denormals; in game 7,005 of 7,005 checks | differs |
| `normalizeFloat`: arithmetic in float (a straight C port) | differs on 52% of calls, up to 2 ulps (1 ulp tolerance: 1% still differ) | bit-exact, except where a square overflows float (|x| >= 2^64) |

The DLL uses `normalizeDouble`. It is not faster than the client's code in any
way that matters: it is there to show the mechanism and the precision rule
below, and as a known-good target to try check mode on
(`shadow_normalize=2`; expect 0 mismatches).

## The client's FPU control word

**Finding (read, then measured 2026-11-26):** the client runs its x87 code at
**53-bit precision**, not 24-bit, because it creates its D3D9 device with
`D3DCREATE_FPU_PRESERVE`. Measured in a live session (DXVK 2.7.1, the usual
DLL set): main thread at the first frame `0x027F`, MXCSR `0x1F80`. Check mode on
the demo for one minute: 448,360 calls, 7,005 checked, all bit-exact, the word
unchanged at every check.

- `0x599627` is the client's only `IDirect3D9::CreateDevice` call (vtable
  +0x40, after `Direct3DCreate9` is resolved at `0x598E6A`). Its behavior
  flags are `0x22` (software vertex processing) or `0x52` (hardware, pure
  device), set by `neg bl; sbb ebx,ebx; and ebx,0x30; add ebx,0x22`. Both include
  `0x2 = D3DCREATE_FPU_PRESERVE`. `0x59A256` is `Reset` (device vtable
  +0x40), which keeps the creation flags.
- DXVK (`d3d9.dll` v2.7.1-1-gplasync in the client folder) sets 24-bit
  precision only without that flag. At file offset `0x2BEBC`:
  `test byte [ebp-0x60],2; jnz skip; fnstcw; and ax,0xF0C0; or eax,0x3F; fldcw`,
  which gives CW 0x007F when it runs. With the client's flags it never runs on device
  creation. Native D3D9 behaves the same way.
- WoW.exe never sets the precision itself. Its `fldcw` sites are all in the
  static CRT: `_ftol` (`0x40A2B0`, truncation for one `fistp`, then
  restored) and the math library (`0x409E28`, `0x743B32`, ...), which switches
  to 64-bit precision (`0x133F`/`0x33F`) inside `pow`/`exp`-style functions
  and restores the caller's word.
- So the main thread keeps the process default: **0x027F** = 53-bit
  precision, round to nearest, all exceptions masked.

To confirm it at runtime, the DLL now logs the main thread's state at the first
frame (`fpu: main thread at the first frame: x87 control word 0x....` in
`Logs\ducielperf.log`), and every target logs the word on its first check
(the diff log). Things that could change it: another injected DLL
(VanillaFixes, nampower, SuperWoW, UnitXP...) calling `_controlfp` or
`fldcw`. The control word is per thread: the loader and other threads start
at the default and are not affected by D3D. The MinGW-built test programs
start at 0x037F (64-bit precision), so the test sets the word explicitly.

## x87 vs SSE: what it means for comparisons

Under 0x027F every x87 `fadd fsub fmul fdiv fsqrt` result is rounded to a
53-bit significand, the same as SSE2 double. Only a store (`fstp dword`)
rounds to float. Hence:

1. **Bit-exact ports are possible, in double.** Do the arithmetic in double
   (SSE2 scalar) and convert to float exactly where the client stores a
   float, including float temporaries it spills to memory (`fstp dword [esp+..]`
   followed by a reload). The demo is bit-exact this way, including NaN, inf,
   denormal and zero inputs.
2. **A float port is not bit-exact.** That is what a straight C/C++ port with
   `float` variables compiles to under `-msse2`, and `-mavx2` behaves the same.
   It differs by 1-2 ulps on about half the calls of a short chain, and more where
   cancellation amplifies the difference. Use float only where a per-field
   tolerance is acceptable, and keep the tolerance small: one that is too loose hides real bugs.
3. **Operand precision matters.** `fmul dword [c]` uses a float constant, `fmul
   qword [c]` a double one. A port must use the same constant at the same
   precision.
4. **Exponent range.** Even at 53-bit precision, x87 registers keep a 15-bit
   exponent. An intermediate beyond the double range (about 1e308 or below 2e-308)
   stays finite on x87 and overflows/underflows in SSE double. This cannot happen
   with a few operations on float inputs, but it can in long chains or after division
   by tiny values. Denormal double results are rounded twice on x87.
5. **Transcendentals are not affected by the precision field.**
   `fsin fcos fptan fpatan f2xm1 fyl2x` compute at 64-bit internally, and the
   CRT's math functions raise the precision themselves. No SSE code
   reproduces them bit for bit: give those fields a tolerance, or call the
   client's function from the port.
6. **Conversions to integer.** C casts in the client go through `_ftol`
   (truncation, like `cvttsd2si`). A raw `fistp` uses the current rounding
   mode (nearest). Out of range, `_ftol` returns the low 32 bits of a 64-bit
   `fistp` where `cvtt*2si` returns 0x80000000.
7. **Comparisons** (`fcom`/`fcomi`) compare the unrounded 53-bit values. A
   port must compare the double, not a float rounded from it.
8. **NaN payloads.** Invalid operations give the same default NaN on both
   (0xFFC00000 as float). With two NaN operands, x87 returns the one with the larger
   significand and SSE the first operand. This only matters in bit-exact
   mode, where it is reported.
9. **No FMA contraction.** With `-mfma`/`-mavx2 -mfma`, clang contracts `a*b+c`
   into one rounding by default (`-ffp-contract=on`). Build replacement code
   with `-ffp-contract=off` when FMA is enabled, or bit-exactness is lost.
10. **MXCSR.** FTZ/DAZ would make SSE flush denormals while x87 keeps them.
    The default 0x1F80 has neither. The DLL logs MXCSR with the control word.

If a session ever shows a 24-bit control word (0x007F), rules 1 and 2 swap:
float ports become bit-exact, except where an intermediate leaves the float
range (x87 still has the wide exponent), and double ports differ. The test
covers both cases.
