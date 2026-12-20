# Architecture

How ducielperf.dll is put together, for whoever works on it next. Build and test
commands are in the wiki ([Building and tests](https://git.duciel.dev/duciel/DucielPerf/wiki/Building-and-tests));
the other files in `docs/` are the analyses behind each feature (addresses, measurements,
what was tried). `docs/archive/` holds working notes of past sessions: history, not
reference.

## The target

WoW.exe 1.12.1 build 5875 as shipped by OctoWoW: a 32-bit MSVC program, never rebuilt.
Everything the DLL does is a hook or a byte patch at a fixed address of that build, so
every address in the code is for build 5875 only. Before patching, a part checks the
bytes it expects (another DLL may already have changed them) and stays off if they
differ: the game must start whatever happens.

Calling conventions (see `src/core/game.h`, `src/core/lua.h`): the client's
`__thiscall` functions are called and detoured as `__fastcall` with an unused EDX
argument; Lua C functions are `int __fastcall f(lua_State L)`.

## Start-up: `src/dllmain.cpp`

Everything happens in `DLL_PROCESS_ATTACH`, in this order:

1. `log_open()` (`Logs\ducielperf.log`), `hooks_init()` (MinHook), `config_cache_begin()`
   (`ducielperf.cfg` read once for every module).
2. Each module's `install()`: it claims its mutex (`module_mutex_acquire`, the names
   WeirdUtils DLLs use, so an old copy of one skips the module) and queues its hooks with
   `hook()` / `hook_create()`. A module that fails stays inactive; the others go on.
   `g_module_active[]` records which ones are in.
3. `settings_init()` (values with no module of their own), the session info log,
   `scripts_install()` (the game's lifecycle hooks), `files_install()` (embedded files).
4. `hooks_enable_all()`: every queued hook is switched on at once.

The DLL always returns TRUE, even when everything failed: the game then runs without it.

## Core services: `src/core/`

| File | What |
|---|---|
| `core.h/.cpp` | Log (`LOG`, `DLOG` in debug builds), hooks (queue, enable, live on/off with `hook_set_enabled`, batches), `patch_bytes` and the `read_code` / `write_code` callables, `ducielperf.cfg` (`config_int`, `config_set_int`), module mutexes |
| `scripts.cpp` | The game's lifecycle: a new Lua state (login, /reload: every module registers its Lua functions there), the login screen, logout, and **SceneEnd**, the once-per-frame hook every per-frame task hangs from |
| `settings.h/.cpp` | Every setting of the settings window in one table (`k_settings`) and the Lua API the DucielPerf addon uses |
| `files.cpp`, `embedded.cpp` | Files embedded in the DLL (the addons in `assets/addons`, models, textures) served to the game as if they were in its MPQs |
| `game.h`, `lua.h` | Game memory helpers and the client's Lua 5.0 C API at its addresses |
| `infolog.cpp` | `Logs\ducielperf_info.log`: settings, game, DLLs, PC, addons, loading times, freezes |
| `nestedaddons.cpp` | Load-on-demand addon packs inside their parent's folder |
| `addoncase.cpp` | Addon folders with the wrong case: the client gets the .toc's name (`docs/addon-folder-case.md`) |
| `shadowcall.cpp` | Shadow calls: a replacement and the client's function run side by side and compared (`docs/shadowcall.md`) |
| `timing.h` | `QueryPerformanceCounter` ticks, `timing::ms`, the inline thread id |
| `dptracy.cpp` | Tracy zones, in `./build.sh tracy` builds only |

## Modules: `src/modules/`

`modules.h` lists the feature modules dllmain installs (world markers, interact,
clickthrough, transmog fix, perf, fixes, allocation tracking, frame counters, world
models, replay). The biggest is **perf**: about 25 independent parts, one
`perf_<part>.cpp` each, declared in `perf.h` (grouped by theme) and installed by
`perf::install()` in `perf.cpp`.

`itemqueue.cpp` (no setting) guards the item queue of OctoWoW's `WoW.exe` when the world is
left (`docs/item-queue.md`).

### The `_core.h` pattern

Most features are split in two:

- `<feature>_core.h`: the logic, written against plain memory and callbacks (a read
  function, a write function, fake frames or tables), with no hook and no game address
  it must call. It compiles on the host.
- `<feature>.cpp` / `perf_<feature>.cpp`: the game side: addresses, byte checks, the
  hook, the setting, the Lua functions, the log lines.

`tests/test_<feature>.cpp` runs the `_core.h` logic against fakes, or against a port
of the client's own code to show both give the same result. Keep new features in this
shape: the game cannot be run in a test, the core can.

### Hooks, call sites and live switches

- **Detours** (MinHook) for whole functions: `hook()` at start-up, or
  `hook_set_enabled()` to add or remove one live.
- **Call-site redirects** (`callsite_core.h`) for one `call rel32`: cheaper, and other
  callers of the function are untouched. The site timer (`sitetimer.h`) uses them to time
  calls without knowing their signature.
- **Byte patches** (`patch_bytes`) for small fixes; always checked against the expected
  bytes first.
- **Live switches**: a perf part installed at start-up has a `perf::Switch`; its detour
  calls the client's code directly while the switch is off. Settings with
  `<key>=-1` in `ducielperf.cfg` are not installed at all.

### Per-frame and per-Lua-state work

Add per-frame work to `sceneEndDetour` in `scripts.cpp` (before or after the client's
SceneEnd), and per-Lua-state work (Lua functions, resets) to `playerScriptsDetour`.
Main-thread only, unless the code says otherwise.

## Adding a setting

1. The value lives in its module, with a getter and a setter (the setter returns false
   when the change needs a restart).
2. Add one entry to `k_settings` in `settings.cpp`, inside its group's block: key, group,
   label, help, bool or number, default, min, max, the module it needs, get / set /
   installed, tier (basic, expert, hidden) and whether its group's checkbox drives it.
   A `static_assert` checks keys are unique and groups known and in order.
3. Read it at start-up with `config_int(key, default)` in the module's `install()`.

The DucielPerf addon builds its window from `DucielPerf_SettingInfo` and
`DucielPerf_GroupInfo`: nothing to change on the Lua side.

## Adding a perf part

`perf_<part>.cpp` with `bool install<Part>()` (check the bytes, queue the hook, set
`g_sw_<part>.installed`), its block in `perf.h`, the call in `perf::install()`, its Lua
functions in `perf::registerLua()`, a setting as above, the logic in `<part>_core.h`
and a test in `tests/` (listed in `tests/run_tests.sh`).

## Build variants

| Build | What |
|---|---|
| `./build.sh` | The release DLL |
| `./build.sh debug` | `DLOG` lines to `Logs\ducielperf.log` |
| `./build.sh tracy` | Links the Tracy client; on with `tracy=1` |
| `./build.sh diag` | Adds the investigation tools (`DP_DIAG`): `/dperf modsample`, `callprobe`, `groupdiag`, `capi_*`. Other builds get empty stand-ins from the headers (`perf.h`, `capianim.h`) |

Options combine (`./build.sh diag tracy`).

## `ducielperf.cfg` keys outside the settings window

The settings window covers what players change. These keys are read only from the file
(at start-up unless noted), for tuning, measuring and benchmarks. `<key>=-1` on a
perf part's key (`uimerge`, `visibleitem_skipui`, `vamp_hide`, `luavm`, `luahget`,
`mousepick_ms`) leaves the game's code untouched.

| Key | Default | What | Where |
|---|---|---|---|
| `worldmarkers`, `interact`, `clickthrough`, `transmogfix`, `models`, `replay` | 1 | 0: the module is not installed | `dllmain.cpp` |
| `loadtime` | 1 | UI load timing (and the hook the compiled Lua cache uses) | `perf_loadtime.cpp` |
| `mousepick_ms` | 50 | Mouse pick reused for this long under a still cursor; 0 off | `perf_mousepick.cpp` |
| `fxcache_ms` | 250 | Oldest ground effect answer `fxcache` reuses | `fxcache.cpp` |
| `chunkcull_stamp` | 1 | chunkcull's WMO stamp (buildings sorted once per frame) | `perf_mapchunks.cpp` |
| `gcdefer_group` | 1 | `gcdefer` also waits while a party member is in combat | `framestats.cpp` |
| `m2animlod_lod`, `m2animlod_offscreen` | 1 | The distance and off-screen rules of `m2animlod` | `perf_m2animlod.cpp` |
| `m2animlod_near`, `m2animlod_far` | 40, 80 | Distances (yards) | |
| `m2animlod_near_every`, `m2animlod_far_every`, `m2animlod_offscreen_every` | 2, 4, 8 | Animate one frame in N | |
| `m2animlod_min_radius`, `m2animlod_radius_pct`, `m2animlod_protect_party` | 3, 150, 1 | Smallest model radius, bounding radius scale (%), party never skipped | |
| `m2anim_threads` | -1 | Model animation worker threads (-1: by core count) | |
| `m2anim_threads_check` | 0 | Compare the workers' result with the client's every N frames | |
| `shadow_<target>` | 0 | Shadow call targets: 0 off, 1 on, 2 check | `shadowcall.cpp` |
| `diffcheck_every`, `diffcheck_log` | 64, 8 | Shadow call check: one call in N; mismatches logged in detail | |
| `replay_live` | 1 | Track the live world so a recording can start anywhere | `netrec.cpp` |
| `replay_sandbox` | 1 | While a replay runs (all of a benchmark game), files written into `CustomData\`, `Imports\` and the combat / chat logs go to `Replays\Sandbox\` (emptied at the next replay) | `replaysandbox.cpp` |
| `netrec`, `netplay`, `netplay_*` | | Recording and the replay benchmark: each key is described at the top of `netrec.cpp` (and `docs/measuring.md`) | `netrec.cpp` |
| `tracy` | 0 | Tracy timeline (Tracy builds) | `dptracy.cpp` |
| `callprobe`, `callprobe_exit` | 0 | Diag builds: Lua call-path probe N seconds after entering the world; then end the game | `perf_callprobe.cpp` |
| `groupdiag` | 0 | Diag builds: time each frame's PARTY_MEMBERS_CHANGED handlers | `perf_groupdiag.cpp` |
| `capi_count`, `capi_cbtime`, `capi_dump` | 0 | Diag builds: ClassicAPI measurements (`docs/hook-map.md` section 7) | `capianim.cpp` |
| `netplay_modsample` | 0 | Diag builds: `/dperf modsample` over each benchmark run | `netrec.cpp` |
