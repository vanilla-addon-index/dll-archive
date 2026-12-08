# Lua VM rewrite (horizons §4.2): step 1, the map, and the go/no-go

Task: a faster Lua interpreter for the 1.12.1 client without changing semantics.
Step 1 (this document): locate the hot Lua core functions in WoW.exe and list every
way Blizzard's build differs from stock Lua 5.0, then decide whether a rebuilt VM
can be dropped in safely. Everything below is read from `D:\OctoWoW\WoW.exe`
(ndisasm through `tools/dis.sh`) on 2026-11-30 and from the live patch list in
`Logs\ducielperf_reports.log` (the `/dperf hooks` scan of 30 Nov).

**Verdict: GO, with conditions** (section 6). The VM is stock 5.0.2 code built
with Blizzard's taint-aware object macros. Every difference found is mechanical
and can be reproduced exactly; nothing in the engine reaches into the
interpreter's body. The expected gain is moderate, not large (section 5).

**1 Dec update ([luavm-callpath.md](luavm-callpath.md)):** the call-bound slowness in game was ClassicAPI's script profiler (`scriptProfile 1` in Config.wtf), a Lua call + return hook costing ~200 ns per call. With it off, script time in the replay drops 28% and p99 frame time 10% (same-hour A/B; average frame 2.8%); luavm's geometric mean becomes 1.46x, and in play it is still inside the noise.

## 1. Where the functions are

All `__fastcall` (first two arguments in ECX, EDX, the rest on the stack,
callee pops), like the rest of the client's Lua core.

| Address | Function | Stack args (ret N) | Notes |
|---|---|---|---|
| 0x6F8720 | `luaV_execute(L)` -> StkId | ret | 4.3 KB, jump table at 0x6F9870 (35 entries) |
| 0x6F9900 | `traceexec(L)` | ret | line/count hooks |
| 0x6F99E0 | `luaV_lessequal(L, l, r)` | 4 | |
| 0x6F9A80 | `Arith(L, ra, rb, rc, op)` | 0xC | |
| 0x6F8670 | `call_binTM(L, p1, p2, res, event)` | 0xC | taint-aware result copy |
| 0x6F84D0 | `luaV_concat(L, total, last)` | 4 | |
| 0x6F8330 | `luaV_equalval(L, t1, t2)` | 4 | |
| 0x6F8190 | `luaV_lessthan(L, l, r)` | 4 | |
| 0x6F7F40 | `luaV_settable(L, t, key, val)` | 8 | **hooked by ClassicAPI** (+0xD7027) |
| 0x6F7EE0 | `luaV_getnotable(L, t, key, loop)` | 8 | |
| 0x6F7D60 | `luaV_index(L, t, key, loop)` | 8 | |
| 0x6F7CF0 | `luaV_gettable(L, t, key, loop)` | 8 | (C API path) |
| 0x6F7C80 | `luaV_tostring(L, obj)` | | |
| 0x6F7C20 | `luaV_tonumber(obj, n)` | ret | |
| 0x6F7BD0 | `luaT_gettmbyobj` | | **hooked by ClassicAPI** (+0x7C213) |
| 0x6F7340 | `luaC_collectgarbage(L)` (checkGC target) | ret | hooked by DucielPerf |
| 0x6F6050 | `luaD_precall(L, func)` -> StkId | ret | calls 0x42A320 before C functions |
| 0x6F6470 | `luaD_poscall(L, wanted, first)` | 4 | |
| 0x6F65A0 | `luaD_call(L, func, nresults)` | 4 | calls luaV_execute |
| 0x6F6760 | `resume` | | calls luaV_execute |
| 0x6F5F80 | `luaD_callhook(L, event, line)` | 4 | |
| 0x6F6200 | `adjust_varargs` | | hooked by DucielPerf (alloctrack) |
| 0x6F9D00 | `luaS_newlstr(L, str, len)` | 4 | hooked by DucielPerf (luastrings) |
| 0x6F9D90 | `newlstr` (creation) | | **hooked by ClassicAPI** (+0x6DD1A) |
| 0x6FA4F0 | `luaH_new(L, narray, lnhash)` | 4 | |
| 0x6FA700 | `luaH_getnum(t, key)` | ret | |
| 0x6FA760 | `luaH_getstr(t, key)` | ret | |
| 0x6FA7A0 | `luaH_get(t, key)` | ret | |
| 0x6FA800 | generic lookup (`luaH_get` default case) | ret | calls rawequalObj per chain node |
| 0x6FA840 | `luaH_set(L, t, key)` | 4 | |
| 0x6FA8A0 | `newkey` | | |
| 0x6FAD80 | `luaH_setnum(L, t, key)` | 4 | |
| 0x6FA1A0 / 0x6FA260 | `luaH_mainposition` / `hashnum` | | stock hashing |
| 0x6F58B0 | `luaO_rawequalObj(t1, t2)` | ret | |
| 0x6F9EB0 / 0x6F9F10 / 0x6F9F60 | `luaF_newLclosure` / `luaF_findupval` / `luaF_close` | 4 / ret / ret | |
| 0x6FC870 | `luaG_runerror(L, fmt, ...)` | cdecl | |
| 0x6FC6F0 | `luaG_aritherror(L, p1, p2)` | 4 | |
| 0x811BC0 | `luaO_nilobject` | data | lookups return this exact pointer on a miss |

Nothing in WoW.exe outside `luaV_execute` refers to an address inside its body
(searched every section for dwords and rel32 branches into 0x6F8721-0x6F986F; the
one dword hit, 0x7201BA, is padding beside another jump table). No DLL patches
0x6F8720-0x6F9870, 0x6FA150-0x6FA840 or 0x6F58B0 (live scan of 30 Nov).

## 2. Struct layouts: stock, plus a taint word

| Struct | Layout vs stock 5.0 (32-bit) |
|---|---|
| `TObject` (16 B) | +0 tag, **+4 taint word (stock: padding)**, +8 value |
| `lua_State` | stock: top +8, base +0xC, l_G +0x10, ci +0x14, stack_last +0x18, stack +0x1C, end_ci +0x24, base_ci +0x28, hookmask +0x30, hookcount +0x38, _gt +0x40, openupval +0x50 |
| `CallInfo` (0x18 B) | stock: base, top, state, u.l.savedpc, u.l.pc, tailcalls |
| `global_State` | **one extra dword before GCthreshold**: GCthreshold +0x24, nblocks +0x28 (stock +0x20, +0x24); registry +0x30 |
| `Table` | stock: flags +6, lsizenode +7, metatable +8, array +0xC, node +0x10, firstfree +0x14, sizearray +0x1C |
| `Node` (40 B) | stock: key +0, val +0x10, next +0x20 |
| `TString` | stock: hash +8, len +0xC, bytes +0x10 |
| `Proto` | stock (also checked by luacache): k +8, code +0xC, p +0x10, source +0x20, nups +0x44, numparams +0x45, is_vararg +0x46, maxstacksize +0x47 |
| `LClosure` / `CClosure` | stock: isC +6, p / f +0xC, g +0x10, upvals / upvalue +0x20 / +0x10 |
| `UpVal` | stock: v +8 |

Instruction format and opcodes are stock 5.0: op in bits 0-5, A 24-31, B 15-23,
C 6-14, Bx 6-23, sBx bias 0x1FFFF, RK threshold 250 (MAXSTACK), 35 opcodes in
stock order (MOVE ... CLOSURE, CALL/TAILCALL and SETLIST/SETLISTO share
handlers), LFIELDS_PER_FLUSH 32, LUA_MINSTACK 20, CallInfo states stock
(CI_C 1, CI_HASFRAME 2, CI_CALLING 4, CI_SAVEDPC 8, CI_YIELD 0x10), tag method
numbering stock (ADD 5 ... CONCAT 13).

The client's core is 5.0.2, not 5.0.3 (also noted by weakfix): `luaV_execute`
sets `ci->u.l.pc = &pc` at call entry, not at return entry. No behaviour
difference, but the rewrite follows the disassembly, not 5.0.3's lvm.c.

## 3. Taint: the one real deviation

Two globals: **0xCEEAC0** the current taint owner (0 = secure), **0xCEEAC4**
"tainting on". 232 code references to the owner, about 190 inside the Lua core
(lapi, ldo, lgc, lvm, ltable), the rest in engine code (0x48B000, 0x4B7000,
0x51F000, 0x702000 FrameScript, 0x798000) that sets the owner while running
addon code and reads it to decide what an addon may call. Every Lua value
carries the owner that last touched it in TObject+4. In the VM it shows up as
four macro families, each opcode using the one stock lvm.c uses at that site:

| Stock macro | Client behaviour | Sites in luaV_execute |
|---|---|---|
| `setobj2s`, `setobjs2s` (to stack) | copy 16 bytes; if src.taint != 0: if tainting on, owner = src.taint; else dst.taint = owner | MOVE, LOADK, GETUPVAL, GETGLOBAL, GETTABLE, SELF (both), CONCAT, TEST, TAILCALL frame move, TFORLOOP (all moves), TFORPREP (both) |
| `setobj`, `setobj2t` (to upvalue / table) | copy 16 bytes; if src.taint != 0 and tainting on, owner = src.taint (dst keeps src's word) | SETUPVAL, SETLIST/SETLISTO |
| `setnvalue`, `setbvalue`, `setnilvalue`, `sethvalue`, `setclvalue` | write tag and value; taint = owner | LOADBOOL, LOADNIL, NEWTABLE, ADD/SUB/MUL/DIV/UNM fast paths, NOT, CLOSURE, UNM's temp nil |
| `chgnvalue` (FORLOOP index) | value and taint = owner (tag untouched) | FORLOOP |

The arithmetic fast paths do not read their operands' taint words. The helpers
the VM calls (precall nil fill, tonumber, call_binTM, settable...) apply the
same rules inside themselves; a rewrite that calls them keeps that for free.

## 4. Other hooks and engine reads to keep

- `luaD_precall` calls **0x42A320** before every C function: not a taint check
  but an integrity check (the function pointer must lie inside WoW.exe's code,
  else a fatal error). ClassicAPI, perf_boost and nampower all hook it. Keeping
  the client's precall keeps their chain.
- ClassicAPI hooks `luaV_settable`, `luaT_gettmbyobj`, `newlstr`, `luaC_link`
  (0x6F7B20), `freeobj` (0x6F7260), `luaS_newudata` (0x6F9E30) and three parser
  functions. The stock VM already reaches settable and the tag-method lookups
  only through calls, so a rewrite that calls the same addresses keeps them.
  **The SETTABLE / SETGLOBAL fast path must not be inlined**: it would bypass
  ClassicAPI's settable hook.
- ClassicAPI also hooks three **parser** functions (0x6FD980, 0x6FDF80, 0x6FE480):
  that is how pfUI's Lua 5.1 syntax (`#t`, `a % b`, `...` in expressions)
  compiles in game. The compiled code uses only the 35 stock opcodes (`#` and `%`
  become calls to the globals `__len` and `__mod`, `...` a call to `unpack`), as
  the chunks in DucielPerf's compiled-Lua cache show; the VM sees nothing new.
- DucielPerf itself hooks `luaS_newlstr`, `luaC_collectgarbage` (0x6F7340),
  `adjust_varargs`, the C-call site 0x6F61A6 (luacalls) and precall's entry
  (event-dispatch counter): all reached through calls, untouched.
- `ci->u.l.pc` points at the interpreter's local `pc`; `ldebug` reads it for
  line numbers in errors, hooks and `debug.traceback`. A rebuilt VM keeps `pc`
  in a register and must store it to that slot before every call that can
  reach such code (all helper calls).

## 5. Is it worth it: where Lua time goes today

From the in-game sampler (`modsample`, world replay benchmark, 30 Nov, 175 s,
139k samples of the main thread) and the replay result of 30 Nov 11:59:

- Frame scripts (scripttime): **1.2 ms of an 8.7 ms average frame**, ~6.6 ms in
  frames of 16 ms or more. That includes the C functions addons call.
- The hottest single 16-byte line in WoW.exe is **`luaO_rawequalObj`, 3.0% of the
  main thread**, then `luaH_getstr`'s chain walk (1.6% over two lines), the
  small-block allocator (0.7%) and `lua_pushstring` (0.3%). The dispatch loop
  itself is spread over ~270 lines, each under the report's top-40 cut.
- `rawequalObj` is called once per hash-chain node by the generic lookup
  (0x6FA800) for keys that are not strings or numbers: tables and frames as
  keys (`t[frame]`), booleans, functions. An inlined comparison removes a call
  per node.

So the interpreter's own overhead is a fraction of 1.2 ms per frame, and the
table lookups are the clearest single target. Realistic expectation: 1.3-2x on
the VM part of interpreter-bound code (2004 MSVC keeps `pc`, `base`, `k` and the
taint globals in memory and branches through one shared indirect jump), worth
**a few tenths of a millisecond per average frame and 1-2 ms in heavy frames**,
before the C functions addons call (unchanged). Worth doing because it is
bounded and verifiable, not because it is the largest lever.

## 6. Conditions for step 2

1. Detour only `luaV_execute` (0x6F8720) and, separately, the pure lookups
   (`luaH_getnum` / `getstr` / `get` and the generic lookup). Every other helper is
   called at its client address with its client convention.
2. Reproduce the four taint macro families per site exactly as tabled in
   section 3; the owner and "on" globals are read and written in memory, never
   cached across a call.
3. Keep stock 5.0.2 control flow: CallInfo states, `u.l.pc` at call entry,
   hook checks per instruction, yield paths, `runtime_check` returns 0.
4. Install only if every detoured function and every inlined one still holds
   the client's bytes (another DLL's hook there means we would bypass it).
5. Off by default behind a cfg key, switchable live (the detour falls through
   to the client's code when off; a frame already inside the new VM finishes
   there, which is safe because both VMs use the same CallInfo protocol).
6. Arithmetic in double (SSE2) matches the client's x87 at its 53-bit control
   word bit for bit, except results in the subnormal range (below 2.2e-308),
   where x87 rounds twice. Not reachable from addon code in practice; listed so
   it is known.

Verification (step 3): differential runs on the host (the same VM source built
against stock Lua 5.0.3, layouts identical on 32-bit, compared with stock on an
addon corpus, and with a reference VM that applies the taint rules of section 3
to stock lvm.c), then in game with scripttime and a self-test that runs the
corpus under both VMs with tainting on and compares results and taint words.

## 7. Step 2: what was built

| File | What |
|---|---|
| `src/modules/luavm_core.h` | The VM: layouts (static-asserted), the table lookups (`getNum` / `getStr` / `get` with `rawEqual`, `mainPosition`, `hashNum` inline), and `execute<P>`, the client's `luaV_execute` handler by handler, over a policy class `P` that supplies the client's helpers. |
| `src/modules/perf_luavm.cpp` | The game side: `ClientP` (every helper at its client address with its `__fastcall` signature, the taint globals, `luaO_nilobject`), the detours, the integrity check, the Lua functions. |
| `src/modules/luavm_bench.h` | The benchmark, shared by the game and the host test. |
| `tests/test_luavm.cpp`, `tests/luavm_ref.c`, `tests/luavm_taint.h`, `tests/build_luavm.sh`, `tests/luavm/opcodes.lua`, `tests/luavm_corpus.py` | The host harness (section 8). |

What is faster than the client's code, and why it is still the same:

- **Dispatch**: computed goto with the fetch / hook check / decode copied into every
  handler (37 indirect jumps instead of one bounds-checked `jmp [table]`).
- **Registers**: `pc`, `base`, `k`, `cl` live in registers. `base` is reloaded after
  every helper call (anything that can move the stack), as the client effectively
  does by reloading it every instruction. `pc` is stored to the slot `ci->u.l.pc`
  points at before every call (ldebug reads it there for error lines, hooks and
  tracebacks) and at every jump and return (the freeze watchdog reads it from
  another thread), so it is never more than a basic block behind.
- **Inline lookups**: GETGLOBAL / GETTABLE / SELF / TFORPREP do the client's
  `luaH_getstr` / `luaH_get` inline, including the generic chain walk without a
  `luaO_rawequalObj` call per node.
- **Inline comparisons**: EQ does `luaV_equalval`'s metamethod-free cases (nil,
  booleans, light userdata, numbers, strings, functions, threads, same table /
  userdata); LT / LE compare two numbers inline. Everything else calls the client.
- Not inlined on purpose: SETTABLE / SETGLOBAL (ClassicAPI hooks `luaV_settable`),
  string comparison (`strcoll`), every metamethod, call, GC step, error and hook.

Settings (Performance tab, `ducielperf.cfg`), both **off by default**, live:
`luavm` (the interpreter) and `luahget` (the client's own `luaH_getnum` /
`luaH_getstr` / `luaH_get`, 0x6FA700 / 0x6FA760 / 0x6FA7A0, replaced by the same
inline lookups for everything outside the interpreter). `-1` leaves the game's
code alone. Install refuses unless all 11 functions replaced or inlined hash to
WoW.exe 1.12.1's bytes; the check runs again at every new Lua state and switches
both off if another DLL patched one of them later.

`/dperf luavm [on|off|bench]`; Lua `DucielPerf_LuaVm([on])`, `DucielPerf_LuaHGet([on])`,
`DucielPerf_LuaVmBench([reps])`, `DucielPerf_GetLuaVmStats([t])`.

## 8. Step 3: verification on the host

The host has no WoW.exe code to run, so the comparison is between two VMs inside
the same 32-bit stock Lua 5.0.3 (whose layouts are the client's):

- **reference**: stock `lvm.c` compiled with the client's taint macros
  (`tests/luavm_taint.h` is forced into every Lua source, so the whole host Lua keeps
  taint words and an owner like the client);
- **new**: `luavm::execute` with a host policy calling the same stock helpers.

Both run in one process with a deterministic allocator (one reserved range, size
classes, reset per run), so the same code sees the same addresses: the same `pairs`
order over table keys and the same `tostring(table)`. A run's result is every
event (each file's load result, each function call's results or error message,
the taint owner after each) and a digest of every value reachable from `_G`, with
the taint word of every key and value.

| Test | Result |
|---|---|
| `selftest` (opcodes.lua: every opcode and slow path, metamethods that grow the stack, coroutines and yields, tail calls, varargs, errors with line numbers, GC during the run, taint on every macro family) in 4 modes: plain, tainting on, line+call+return hook (355,229 events, line numbers compared), count hook every 7 instructions | identical in all modes |
| table lookups: `luavm::get` / `getStr` / `getNum` against stock `luaH_get` / `getstr` / `getnum` on every key kind (integers, fractions, ±inf, NaN, 2^31, -0, strings, booleans, functions, tables, rehashes, deletions) | 2,369 of 2,369 same pointer |
| FrameXML (128 files from the MPQs, 3.4 MB), on a stub WoW API, then every Lua function reachable from `_G` (3 tables deep) called with tainting on | identical: 1,668 calls, 13,199 digest lines |
| pfUI (toc order, 155 files), BigWigs (80), pfQuest (33 files, 16 MB: the databases, 1.42 M digest lines) | identical |
| **Code the game compiled itself**: the 371 chunks in `_ducielperf_cache\lua` (ClassicAPI's parser included), per addon | **identical in 54 of 56 addons** (FrameXML, GlueXML, ClassicAPI, pfUI and its Turtle / ClassicAPI variants and plugins, pfQuest and pfQuest-turtle databases, BigWigs, Atlas, MSBT...). Not compared (a limit of the stub API, not a difference): DucielPerf (a stub value makes a C function allocate until the test's 1.1 GB arena is full) and aux_merchant_prices (over 15 minutes per run) |

Corpus runs are not in `run_tests.sh` (they need the game folder):

```
python tests/luavm_corpus.py D:/OctoWoW/Interface/AddOns/pfUI pfUI_Turtle.toc > pfui.txt
build/tests/test_luavm.exe corpus pfUI @pfui.txt
```

## 9. Speed

Host (`test_luavm bench`, i.e. both VMs built by the same clang, so this is only the
part of the gain that comes from the VM's structure, not from replacing 2003 MSVC
code; best of 5):

| benchmark | reference ms | new ms | speedup |
|---|---|---|---|
| fib(24) calls | 5.43 | 4.34 | 1.25x |
| numeric for | 17.22 | 17.06 | 1.01x |
| array read/write | 21.74 | 18.45 | 1.18x |
| string-key fields | 45.96 | 41.81 | 1.10x |
| method calls (SELF) | 73.23 | 69.95 | 1.05x |
| globals | 19.32 | 16.99 | 1.14x |
| closures | 12.46 | 12.25 | 1.02x |
| pairs | 10.66 | 10.56 | 1.01x |
| table keys (frames) | 5.21 | 4.18 | 1.25x |
| concat | 121.52 | 120.17 | 1.01x |
| upvalues | 46.16 | 38.16 | 1.21x |
| C calls | 42.89 | 41.36 | 1.04x |
| **geometric mean** | | | **1.10x** |

Same checksums everywhere. Benchmarks dominated by the client's helpers (string
creation in concat, `next` in pairs, table creation in closures, C functions) gain
nothing, as expected: those stay the client's code. Loading code (the corpus timings)
is compile-bound and gains nothing either.

In game (`/dperf luavm bench`, 30 Nov 15:49, best of 3; ms with the game's
interpreter, with `luahget` only, with both; all 12 checksums identical):

| benchmark | game | luahget | luavm + luahget | speedup |
|---|---|---|---|---|
| fib(24) calls | 37.28 | 37.21 | 35.95 | 1.04x |
| numeric for | 42.11 | 42.14 | 18.55 | 2.27x |
| array read/write | 53.78 | 47.09 | 22.42 | 2.40x |
| string-key fields | 98.08 | 65.76 | 54.27 | 1.81x |
| method calls (SELF) | 436.14 | 427.50 | 406.50 | 1.07x |
| globals | 54.77 | 52.82 | 42.12 | 1.30x |
| closures | 171.16 | 166.05 | 165.19 | 1.04x |
| pairs | 53.69 | 53.85 | 52.74 | 1.02x |
| table keys (frames) | 7.12 | 6.57 | 3.38 | 2.11x |
| concat | 167.13 | 165.72 | 164.48 | 1.02x |
| upvalues | 265.33 | 265.71 | 242.92 | 1.09x |
| C calls | 187.48 | 162.15 | 159.93 | 1.17x |
| **geometric mean** | | | | **1.36x** |

Interpreter-bound code is about 2x faster than the client's 2004 MSVC code. Call-bound
code is not: in game a call costs 5-7x what it costs on the host (fib 37 ms vs 5 ms)
because of the client's call path (`luaD_precall` and the hooks every DLL puts around
calls, DucielPerf's counters included), which the new VM calls unchanged. That call
path is the next target.

**In play: no measurable gain.** World replay `2026-11-26_195731.bin` (175 s), 7 runs in
one game (`toolsench-loop.ps1 -Runs 7 -OneSession -AB luavm=0,1`, `luahget` off,
scripttime on; the warm-up dropped), 30 Nov 15:55-16:12:

| run | luavm | avg frame ms | p99 ms | script ms / frame | script ms in frames >= 16 ms |
|---|---|---|---|---|---|
| 1 | 0 | 8.475 | 21.52 | 1.157 | 6.92 |
| 2 | 1 | 8.666 | 21.57 | 1.216 | 6.78 |
| 3 | 0 | 8.784 | 22.41 | 1.287 | 6.94 |
| 4 | 1 | 8.858 | 22.63 | 1.315 | 7.02 |
| 5 (new game) | 1 | 8.424 | 20.63 | 1.130 | 6.65 |
| 6 | 0 | 8.730 | 21.95 | 1.251 | 6.89 |
| mean off / on | | 8.663 / 8.649 | | 1.232 / 1.220 | 6.92 / 6.82 |

Differences of 1% (script time) and 1.4% (heavy frames), inside the run-to-run noise
(runs 1-4 drift up 0.15 ms whatever the setting). Real addon code in this replay is
call-bound (frame scripts calling the game's API, method calls, event dispatch), the
part the benchmark already showed unchanged. The rewrite is correct and twice as fast
where the interpreter itself is the cost, but that is not where play spends its Lua
time. It stays off by default; the lever for play is the call path (`luaD_precall`,
the C-call hooks around it, the frame-script runner).

Still to do in play, if it is ever switched on: compare scripttime (`scripttime=1`, the
benchmark report's "script time by addon") and frame times over the same world
replay with `luavm=0` / `luavm=1` (and `luahget`).

## 10. What is not verified, and known limits

- In game: the benchmark and one replay A/B (section 9); no long play session with it on.
- The host cannot run the client's own helpers or engine code; the helpers are
  called exactly as the client's VM calls them (signatures read from each call
  site), but only the game can show that.
- Taint is checked against a reference built from the macro table of section 3;
  both were read from the same disassembly, so a misreading shared by both would not
  show. In game: play with addons that call protected functions (none in 1.12.1
  addons commonly; ClassicAPI adds some) and watch for "AddOn tried to call
  protected function" with `luavm` on.
- Subnormal results (below 2.2e-308) may differ in the last bit from the client's x87
  (double rounding); not reachable from normal addon code.
