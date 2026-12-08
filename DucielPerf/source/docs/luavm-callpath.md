# Lua call path (P10 follow-up): where a call's time goes in game

[luavm.md](luavm.md) rebuilt the interpreter: about 2x on loop-bound code in game, but
**no gain in play**, because play is call-bound and call-bound code runs 5-8x slower in
game than on the host with the *same* interpreter:

| benchmark (luavm.md section 9) | host, new VM | game, new VM | game / host |
|---|---|---|---|
| numeric for (no calls) | 17.06 ms | 18.55 ms | 1.1x |
| fib(24) (150k Lua -> Lua calls) | 4.34 ms | 35.95 ms | **8.3x** |
| upvalues (1M Lua -> Lua calls) | 38.16 ms | 242.92 ms | **6.4x** |
| method calls (1.5M SELF + calls) | 69.95 ms | 406.50 ms | **5.8x** |
| C calls (400k Lua -> C) | 41.36 ms | 159.93 ms | 3.9x |

So in game a Lua -> Lua call costs about 200 ns more than on the host. This document
finds where that goes.

## 1. Static reading: the client's call path is short and unhooked

Read from WoW.exe (ndisasm, 1 Dec):

- `OP_CALL` (0x6F9202) -> `luaD_precall` (0x6F6050). For a Lua function precall does:
  the `ci` overflow check (`growCI` 0x6F61C0 only when full), `adjust_varargs` for vararg
  functions, the stack check (`luaD_growstack` 0x6F5F60 only when short), a new
  CallInfo, the nil fill up to `maxstacksize` (taint word = owner), return 0. **No
  call-hook test here**: as in stock 5.0, the call hook is tested at the interpreter's
  call entry (0x6F8739, `test byte [L+0x30], 1`).
- The client's `luaV_execute` re-enters its own loop for Lua -> Lua calls (0x6F975C ->
  0x6F8730), as stock 5.0.
- `OP_RETURN` (0x6F96B9): `luaF_close` (0x6F9F60) only when `L->openupval`, then
  `luaD_poscall` (0x6F6470): return hook only when `hookmask & 2`, then the result copy
  with the taint rule of `setobjs2s`, nil fill.
- About 150 instructions per Lua -> Lua call and return in all. At the measured
  interpreter speed that is 30-50 ns, not 250.
- No DLL patches 0x6F6050, 0x6F6470 or 0x6F8720 (hook scan of 30 Nov and the probe below).
  Lua -> C calls also run 0x42A320 (the "function inside WoW.exe" check), which DucielPerf
  (`scripts.cpp`, a no-op so the DLL's own functions pass), ClassicAPI, perf_boost and
  nampower all detour.
- No `lua_sethook` caller in WoW.exe (0x6FBA40 has no callers) and no `sethook` string in
  WoW.exe, the game's DLLs or the installed addons.

So the cost is not visible in the code: it has to be measured in game.

## 2. The probe

`src/modules/perf_callprobe.cpp`: `DucielPerf_CallProbe()`, or `callprobe=<seconds>` in
`ducielperf.cfg` (runs once that many seconds after the first in-game frame; with
`netplay_autologin=1` the DLL passes the login and character screens itself;
`callprobe_exit=1` ends the process afterwards). It logs:

1. the lua_State's hook fields and, for each call-path function, who patched its entry;
2. ns per call for each kind of call (loop time minus the empty loop), client interpreter
   and luavm;
3. a `modsample` profile (Logs\ducielperf_reports.log) of a 2 s loop of each kind.

## 3. Result: ClassicAPI's script profiler hooks every call

First probe run (1 Dec 10:05, `WTF\Config.wtf` as the player had it):

```
lua_State 0x06774708: hookmask 0x03 (call 1, return 1, line 0, count 0), hook ClassicAPI.dll+0xC4412
```

ClassicAPI implements the later clients' script profiling (`GetAddOnCPUUsage`,
`GetFunctionCPUUsage`, `GetFrameCPUUsage`, `UpdateAddOnCPUUsage`, `ResetCPUUsage`, its own
DebugTools profiler window) behind the CVar **`scriptProfile`**, and the player's
Config.wtf has `SET scriptProfile "1"`. With it on, ClassicAPI sets a Lua call + return hook,
so every call and every return, Lua or C, goes through `luaD_callhook` (0x6F5F80), which
runs the 0x42A320 check chain (nampower, ClassicAPI, perf_boost, DucielPerf) on the hook
function and then ClassicAPI's hook. The hook reads QueryPerformanceCounter and finds the
called function's addon (strlen, string hash and compare on its source name: the
ClassicAPI+0xC48D0 / +0x28AA0 / +0x149FB0 lines that dominate the freeze reports).
No installed addon calls any of the CPU-usage functions; only ClassicAPI's own profiler
window reads them.

Profile of a Lua -> Lua call loop with the hook (modsample, 2 s):

| where | share |
|---|---|
| ClassicAPI.dll (the hook) | 47.7% |
| ntdll (QueryPerformanceCounter) | 18.4% |
| nampower.dll + detour stubs (0x42A320 chain before the hook) | 14.6% |
| WoW.exe (the Lua work itself) | 18.8% |

Probe, ns per call (loop minus the empty loop), best of 3; second run with only
`scriptProfile "0"` changed:

| call | scriptProfile 1 | scriptProfile 0 | | luavm, scriptProfile 0 |
|---|---|---|---|---|
| Lua `f()` | 220.8 | 11.4 | 19x | 17.2 |
| Lua `g(i)` -> i | 226.7 | 18.3 | 12x | 20.2 |
| C `rawequal(i, i)` (WoW.exe library) | 234.0 | 34.3 | 6.8x | 43.2 |
| C `GetTime()` (WoW.exe API) | 245.0 | 41.0 | 6.0x | 49.6 |
| C DucielPerf no-op (DLL) | 221.0 | 17.5 | 13x | 22.0 |
| `frame:IsShown()` | 547.6 | 120.3 | 4.6x | 123.2 |
| `IsShown(frame)` (no method lookup) | 253.6 | 49.4 | 5.1x | 55.1 |

(The luavm column is per call after subtracting luavm's own, faster, empty loop: 2.8 ns
against the client's 14.2, so its per-call figures look higher while its loop times are lower.)

The luavm benchmark of [luavm.md](luavm.md) section 9 in the same session, profiling off
(ms, best of 3, all checksums identical):

| benchmark | 30 Nov, profiling on, client | 1 Dec, profiling off, client | luavm + luahget | luavm speedup |
|---|---|---|---|---|
| fib(24) calls | 37.28 | 5.81 | 4.21 | 1.38x |
| numeric for | 42.11 | 41.88 | 18.29 | 2.29x |
| array read/write | 53.78 | 52.32 | 21.96 | 2.38x |
| string-key fields | 98.08 | 99.59 | 53.04 | 1.88x |
| method calls (SELF) | 436.14 | 93.50 | 64.09 | 1.46x |
| globals | 54.77 | 54.28 | 43.28 | 1.25x |
| closures | 171.16 | 94.53 | 95.24 | 0.99x |
| pairs | 53.69 | 14.59 | 13.44 | 1.09x |
| table keys (frames) | 7.12 | 7.56 | 3.73 | 2.03x |
| concat | 167.13 | 144.08 | 144.60 | 1.00x |
| upvalues | 265.33 | 52.88 | 37.15 | 1.42x |
| C calls | 187.48 | 95.25 | 80.94 | 1.18x |
| geometric mean (luavm) | 1.36x | | | **1.46x** |

fib, 37.28 -> 4.21 ms with both changes: 8.9x.

## 4. In play: world replay

`2026-11-26_195731.bin` (175 s), `tools\bench-loop.ps1 -Runs 7 -OneSession -AB luavm=0,1`,
scripttime on, warm-up dropped; the 30 Nov runs (luavm.md section 9) are the same
recording with profiling on. Means of 3 runs each:

| | avg frame ms | p99 ms | script ms/frame | script ms in frames >= 16 ms |
|---|---|---|---|---|
| 30 Nov: scriptProfile 1, luavm 0 | 8.663 | 21.96 | 1.232 | 6.91 |
| 30 Nov: scriptProfile 1, luavm 1 | 8.649 | 21.61 | 1.220 | 6.82 |
| 1 Dec: scriptProfile 0, luavm 0 | 8.038 | 18.25 | 0.836 | 5.58 |
| 1 Dec: scriptProfile 0, luavm 1 | 7.908 | 17.86 | 0.809 | 5.63 |

Runs, 1 Dec (avg / p99 / script / heavy): luavm 0: 7.833 / 18.02 / 0.782 / 5.40,
8.218 / 18.52 / 0.883 / 5.75, 8.064 / 18.21 / 0.843 / 5.60; luavm 1: 7.962 / 17.76 / 0.804 /
5.50, 8.010 / 18.47 / 0.879 / 5.96, 7.752 / 17.36 / 0.745 / 5.42. `uiOnUpdate` 0.92 -> 0.74
ms/frame and `packet` 0.85 -> 0.59 ms/frame (event handlers) move with it.

The table above compares two days, so two game sessions. A same-hour check (1 Dec, 12:37 and
13:00, the branch DLL, same command, only `scriptProfile` changed between the two runs of
`bench-loop.ps1`; reports carry `Lua hook: call/return hook set` and `Lua hook: none`).
Means of 6 runs each (luavm 0 and 1 pooled: it made no difference in either):

| 1 Dec, same hour | avg frame ms | p99 ms | script ms/frame | script ms in frames >= 16 ms |
|---|---|---|---|---|
| scriptProfile 1 | 7.306 | 20.04 | 1.060 | 6.87 |
| scriptProfile 0 | **7.098** (-2.8%) | **18.05** (-10%) | **0.759** (-28%) | **5.04** (-27%) |

Runs (avg / p99 / script / heavy), profiling on: 7.149 / 19.76 / 1.010 / 6.98, 7.347 / 19.91 /
1.054 / 6.71, 7.426 / 20.58 / 1.112 / 6.93, 7.473 / 20.58 / 1.133 / 6.85, 7.084 / 19.31 / 0.974 /
6.81, 7.357 / 20.11 / 1.075 / 6.93; off: 6.952 / 17.63 / 0.715 / 4.98, 7.109 / 17.79 / 0.745 /
4.91, 7.222 / 18.44 / 0.801 / 5.16, 7.287 / 18.83 / 0.822 / 5.25, 6.908 / 17.40 / 0.700 / 4.95,
7.109 / 18.18 / 0.771 / 5.00.

So script time (-28%), heavy-frame script time (-27%) and p99 (-10%) hold, with no overlap
between the per-run figures. The average frame gain is smaller than the across-day table shows:
0.21 ms (-2.8%), run for run (the n-th run with profiling on against the n-th run with it off:
0.18-0.25 ms in all six pairs). The rest of the across-day 0.6 ms was the session: this
morning's profiling-off runs averaged 8.04 ms, this afternoon's 7.10 ms.

luavm on top of it: -0.13 ms average frame, -0.03 ms script, inside the noise again. With
the hook gone, Lua -> Lua calls run entirely in WoW.exe (modsample: 100%), and real addon
code is still call- and API-bound, not interpreter-bound.

## 5. What is left on the call path

- **Lua -> C**: nampower's detour of the 0x42A320 check (called before every C function)
  is 27-47% of a C-call loop with profiling off (DucielPerf no-op: 47%), about 8-10 ns
  per C call. It is nampower's code (its dispatcher nampower.dll+0x4AF10); skipping the
  check from DucielPerf would bypass nampower's and ClassicAPI's detours, so it stays.
  For nampower's author: a 0x42A320 detour that tests the address range first and
  returns would cost a few ns.
- **Frame methods**: `frame:IsShown()` costs 70 ns more than calling the method directly,
  with methodcache on: the `__index` C function, the cache lookup and `lua_rawgeti`.
  Addons that call a method in a loop can keep it in a local.
- **Lua -> Lua**: 11-18 ns per call in the client's code. luavm leaves precall/poscall to
  the client; inlining them would be the next step for the interpreter, worth a few ns
  per call, which play does not show (section 4).

## 6. What changed in DucielPerf

- `perf_callprobe.cpp`: the probe above (`DucielPerf_CallProbe`, `callprobe=<s>`,
  `callprobe_exit=1`; the autologin of `netplay_autologin=1` also runs for it).
- DucielPerf.lua: a warning at login when `scriptProfile` is 1, with the command to turn it
  off. Tested on the host (`tests/addon/test_warn.lua`: CVar 1, 0, missing); in game the probe
  logged `GetCVar("scriptProfile") = 1` from the addon environment with profiling on (1 Dec 12:32).
- Replay benchmark reports (`Replays\Results\bench_*.txt`): a `Lua hook:` line, so runs with
  and without script profiling are not compared by mistake.

**For players: `/console scriptProfile 0` and `/reload`** (unless a CPU profiler is in use).
That is worth more in play than the whole interpreter rewrite.
