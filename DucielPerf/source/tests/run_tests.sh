#!/usr/bin/env bash
# Builds and runs the host-side tests (no game needed).
#
#   tests/run_tests.sh [--serial] [fuzz_iterations] [patterns.txt subjects.txt]
#   tests/run_tests.sh --native   (only what needs no Windows: the release action's Linux runner)
#   JOBS=n tests/run_tests.sh     (jobs at once; default half the cores)
#
# Three phases, each run in parallel (one job per object file, test program or
# test run): object files, test programs, test runs. A run's output is kept
# in build/tests/logs/<name>.log and printed in a fixed order once all runs
# are done, then a summary line with the time of each run. --serial runs
# every job one after the other (for timing-sensitive checks or debugging).
#
# test_prefilter checks the Lua pattern prefilter against the real Lua 5.0.3
# string library (tests/lua50, unmodified upstream sources, MIT license).
set -uo pipefail
cd "$(dirname "$0")/.."

SERIAL=0
if [ "${1:-}" = "--serial" ]; then SERIAL=1; shift; fi
NATIVE=0
if [ "${1:-}" = "--native" ]; then NATIVE=1; shift; fi

ZIG=tools/zig/zig.exe
[ -x "$ZIG" ] || ZIG=$(command -v zig || true)
[ -n "$ZIG" ] || { echo "Zig not found (tools/zig/zig.exe or PATH)"; exit 1; }

OUT=build/tests
LOGS=$OUT/logs
mkdir -p "$OUT/obj" "$LOGS"
T0=$(date +%s%N)

# --- Jobs ------------------------------------------------------------------------------
# job NAME CMD...: runs CMD (in the background unless --serial), output in
# $LOGS/NAME.log. wait_jobs waits for them all; it fails if any failed.
# At most MAX_JOBS at once (default: half the cores, at least 2): the
# watchdog test times spin loops on the wall clock, and a test thread that
# waits for a free core makes those timings fail.
MAX_JOBS=${JOBS:-$(( $(nproc 2>/dev/null || echo 4) / 2 ))}
[ "$MAX_JOBS" -ge 2 ] || MAX_JOBS=2
JOB_NAMES=() JOB_PIDS=()
SKIPPED=0
# --native: no job that builds for Windows, and no run of a program that was therefore not built.
needs_windows() {
    case "$*" in *x86-windows-gnu*|*build_luavm.sh*) return 0 ;; esac
    case "$1" in "$OUT"/*.exe) [ ! -e "$1" ] ;; *) return 1 ;; esac
}
job() {
    local name=$1
    shift
    if [ "$NATIVE" = 1 ] && needs_windows "$@"; then
        case "$name" in run_*) SKIPPED=$((SKIPPED + 1)) ;; esac
        return 0
    fi
    if [ "$SERIAL" != 1 ]; then
        while [ "$(jobs -rp | wc -l)" -ge "$MAX_JOBS" ]; do sleep 0.05; done
    fi
    if [ "$SERIAL" = 1 ]; then
        local s=$(date +%s%N)
        "$@" > "$LOGS/$name.log" 2>&1
        echo $? > "$LOGS/$name.status"
        echo $(( ($(date +%s%N) - s) / 1000000 )) > "$LOGS/$name.ms"
        JOB_NAMES+=("$name") JOB_PIDS+=(0)
    else
        ( s=$(date +%s%N); "$@" > "$LOGS/$name.log" 2>&1; st=$?
          echo $(( ($(date +%s%N) - s) / 1000000 )) > "$LOGS/$name.ms"; exit $st ) &
        JOB_NAMES+=("$name") JOB_PIDS+=($!)
    fi
}
# wait_jobs PHASE [print]: with print, every job's output in start order;
# without, only failed jobs' output (and compiler warnings).
FAILED=()
wait_jobs() {
    local phase=$1 print=${2:-} i st bad=0
    for i in "${!JOB_NAMES[@]}"; do
        local n=${JOB_NAMES[$i]}
        if [ "${JOB_PIDS[$i]}" = 0 ]; then st=$(cat "$LOGS/$n.status"); else wait "${JOB_PIDS[$i]}"; st=$?; fi
        if [ -n "$print" ] || [ "$st" != 0 ] || [ -s "$LOGS/$n.log" ]; then cat "$LOGS/$n.log"; fi
        if [ "$st" != 0 ]; then
            echo ">>> $phase $n FAILED (exit $st)"
            FAILED+=("$n") bad=1
        fi
    done
    JOB_NAMES=() JOB_PIDS=()
    return $bad
}

# --- 1. Object files (only rebuilt when older than their source) ------------------------
LUA_C=(tests/lua50/src/*.c tests/lua50/lib/lauxlib.c tests/lua50/lib/lbaselib.c tests/lua50/lib/lstrlib.c)
objs=()
for src in "${LUA_C[@]}"; do
    obj=$OUT/obj/$(basename "${src%.c}").o
    [ "$obj" -nt "$src" ] || job "obj_$(basename "$obj")" "$ZIG" cc -O2 -w -Itests/lua50/include -Itests/lua50/src \
        -c "$src" -o "$obj"
    objs+=("$obj")
done
# MinHook, 32-bit (bench_alloctrack, test_strbuf, test_config).
mh_objs=()
for src in third_party/minhook/src/buffer.c third_party/minhook/src/hook.c third_party/minhook/src/trampoline.c \
           third_party/minhook/src/hde/hde32.c; do
    obj=$OUT/obj/x86_$(basename "${src%.c}").o
    [ "$obj" -nt "$src" ] || job "obj_$(basename "$obj")" "$ZIG" cc -target x86-windows-gnu -O2 -w \
        -Ithird_party/minhook/include -c "$src" -o "$obj"
    mh_objs+=("$obj")
done
# libdeflate, 32-bit (test_netrec: compressed world updates).
ld_objs=()
for src in third_party/libdeflate/lib/deflate_decompress.c third_party/libdeflate/lib/zlib_decompress.c            third_party/libdeflate/lib/adler32.c third_party/libdeflate/lib/utils.c            third_party/libdeflate/lib/x86/cpu_features.c; do
    obj=$OUT/obj/x86_ld_$(basename "${src%.c}").o
    [ "$obj" -nt "$src" ] || job "obj_$(basename "$obj")" "$ZIG" cc -target x86-windows-gnu -O2 -w         -DLIBDEFLATE_ASSEMBLER_DOES_NOT_SUPPORT_AVX512VNNI -Ithird_party/libdeflate -c "$src" -o "$obj"
    ld_objs+=("$obj")
done
# test_strbuf: 32-bit Lua 5.0.3 (512-byte luaL_Buffer like the client) with an
# allocation counter; lauxlib without inlining so its functions can be detoured.
lua32=()
for src in "${LUA_C[@]}" tests/lua50/lib/ltablib.c tests/lua50/lib/lmathlib.c; do
    obj=$OUT/obj/x86_lua_$(basename "${src%.c}").o
    flags="-O2"
    case "$src" in *lauxlib.c) flags="-O1 -fno-inline" ;; esac
    [ "$obj" -nt "$src" ] && [ "$obj" -nt tests/strbuf_alloc.h ] || job "obj_$(basename "$obj")" "$ZIG" cc \
        -target x86-windows-gnu $flags -w -Itests/lua50/include -Itests/lua50/src -include tests/strbuf_alloc.h \
        "-Dl_realloc(b,os,s)=dp_test_realloc(b,os,s)" -c "$src" -o "$obj"
    lua32+=("$obj")
done
wait_jobs build || exit 1

# --- 2. Test programs -------------------------------------------------------------------
X86=("$ZIG" c++ -target x86-windows-gnu -O2 -std=c++17 -Wall -Wno-nullability-completeness)
# One test file, nothing else to link: x86 TEST
x86() { job "build_$1" "${X86[@]}" "tests/$1.cpp" -o "$OUT/$1.exe"; }

job build_test_prefilter "$ZIG" c++ -O2 -std=c++17 -Wall -Wno-nullability-completeness -Itests/lua50/include \
    tests/test_prefilter.cpp "${objs[@]}" -o "$OUT/test_prefilter.exe"
# bench_alloctrack: 32-bit (it lays out the client's 32-bit Lua structures), with MinHook.
job build_bench_alloctrack "${X86[@]}" -Ithird_party/minhook/include tests/bench_alloctrack.cpp "${mh_objs[@]}" \
    -o "$OUT/bench_alloctrack.exe"
# test_watchdog: per-frame counters and freeze watchdog with stubbed core services.
job build_test_watchdog "${X86[@]}" -fno-exceptions -fno-rtti -Wno-unused-function -DDP_TEST -DDP_DIAG tests/test_watchdog.cpp \
    src/modules/framestats.cpp src/modules/capianim.cpp src/modules/floattext.cpp src/modules/watchdog.cpp src/modules/sitetimer.cpp src/modules/allocstats.cpp \
    -o "$OUT/test_watchdog.exe"
# test_shadowcall: shadow calls (diff check of replacements) and the 0x6720F0 normalize demo, with MinHook.
job build_test_shadowcall "${X86[@]}" -Ithird_party/minhook/include tests/test_shadowcall.cpp "${mh_objs[@]}" \
    -o "$OUT/test_shadowcall.exe"
# test_prologue (1.2): prologue checks, MinHook over another DLL's detour.
job build_test_prologue "${X86[@]}" -Ithird_party/minhook/include tests/test_prologue.cpp "${mh_objs[@]}" \
    -o "$OUT/test_prologue.exe"
job build_test_strbuf "${X86[@]}" -Itests/lua50/include -Ithird_party/minhook/include tests/test_strbuf.cpp \
    "${lua32[@]}" "${mh_objs[@]}" -o "$OUT/test_strbuf.exe"
x86 test_svwrite        # buffered SavedVariables writes (byte-identical output, fewer OS writes)
x86 test_framelevel     # one-pass frame-level compaction against a port of the client's algorithm
x86 test_ftplace        # ft_projcache's placer against a port of the client's search, ft_merge's grouping
x86 test_callsite       # call-site hooks (worldUpdate/chatBubbles), byte checks and real execution
x86 test_loadsleep      # loader Sleep patch, byte checks and restore on a fake buffer
x86 test_glyphcache     # glyph cache pages 256x1024 (0.9.32): byte checks, patched code, real WoW.exe when found
x86 test_methodcache    # frame method lookup memo (0.9.33): keys, name reuse, eviction, when a lookup is kept
x86 test_fxcache       # P23 ground effect query cache core: copies, staleness, world signature
x86 test_texthang      # text freeze fixes (0.9.42): cursor step run from WoW.exe, grammar escape loop
# test_particlefill (P23): the particle vertex port against the client's 0x7B3A10 run from WoW.exe,
# mapped at 0x400000 in a child process, so linked at another base with a small main stack.
job build_test_particlefill "${X86[@]}" -Wl,--image-base=0x20000000 -Wl,--stack,0x100000 \
    tests/test_particlefill.cpp -o "$OUT/test_particlefill.exe"
# test_camclock (1.2): the camera's clock in and after a replay, around the zoom code run from WoW.exe
# (mapped at 0x400000 in a child process, as test_particlefill).
job build_test_camclock "${X86[@]}" -Wl,--image-base=0x20000000 -Wl,--stack,0x100000 \
    tests/test_camclock.cpp -o "$OUT/test_camclock.exe"
# test_itemqueue (1.3.1): the deferred item queue of OctoWoW's WoW.exe and its guard: the queue's own code run
# at its addresses, in a child process too.
job build_test_itemqueue "${X86[@]}" -Wl,--image-base=0x20000000 -Wl,--stack,0x100000 \
    tests/test_itemqueue.cpp -o "$OUT/test_itemqueue.exe"
x86 test_texbuf        # texture decode buffer guard (0.9.67): client's mip layout run from WoW.exe, guarded decode
x86 test_diskcheck     # disk check tally by folder (0.9.44): folder keys, top folders, full table
x86 test_walkskip      # folder walk skip rules (0.9.47): dot folders, top-level _ and named folders
# test_ptrcheck (1.2): nampower's pointer checks (np_ptrcheck): the module on an image holding nampower's
# own IsReadableMemory, then on a copy of the installed nampower.dll (mapped, not run); cost per check.
job build_test_ptrcheck "${X86[@]}" -fno-exceptions -fno-rtti tests/test_ptrcheck.cpp src/modules/perf_ptrcheck.cpp \
    -o "$OUT/test_ptrcheck.exe"
x86 test_packetstats   # server messages by opcode (0.9.48): opcode peek, per-frame list, session totals
x86 test_netlog        # network message journal (1.0.1): ring, logout verdict, folded lines, crash-safe text
# test_crashlog (1.0.1): crash report units, then the real build/ducielperf.dll in a child with WoW.exe
# mapped at 0x400000 (not run): journal at the world exit, a real crash, the game's filter chained.
job build_test_crashlog "${X86[@]}" -Wl,--image-base=0x20000000 -Wl,--stack,0x100000 \
    tests/test_crashlog.cpp -o "$OUT/test_crashlog.exe"
# test_netrec: packet record / replay (0.9.64): file records, replay plan, move times, frame
# histogram, save states (libdeflate for compressed updates, as in the DLL).
job build_test_netrec "${X86[@]}" -Ithird_party/libdeflate tests/test_netrec.cpp "${ld_objs[@]}" -o "$OUT/test_netrec.exe"
x86 test_replaylist    # DucielReplay's recordings list (1.0): background reads, list.cache, changed files
# test_replaystatus (1.0): DucielReplay_Status and the addon's poll, bytes allocated in real 32-bit Lua.
job build_test_replaystatus "${X86[@]}" -Itests/lua50/include tests/test_replaystatus.cpp "${lua32[@]}" \
    -o "$OUT/test_replaystatus.exe"
x86 test_loadtime      # UI load time by addon (0.9.49): self time with dependencies, files, slow file list
x86 test_scripttime    # script handler time in play (0.9.56): exclusive time, Proto cache, owners, worst run
x86 test_benchspikes   # benchmark spikes (0.9.65): slowest-frame keeper, spike excess
x86 test_mousepick     # world mouse pick reuse (0.9.65): when the previous pick answers again
x86 test_heallog      # Vampirism heal log filter (0.9.67): heal log body, packed guids, spell memo
x86 test_capianim      # ClassicAPI animation-group counts (P26): map read and region walk as ClassicAPI does them
x86 test_hookmap       # hook map (0.9.67): jump decoding, diff runs, patch instruction, trampoline end, sample counter
# test_hookmap_live: /dperf hooks and modsample run on the test program itself (MinHook detour, a
# hand-chained second hook, redirected import and pointer; main-thread sampling).
job build_test_hookmap_live "${X86[@]}" -fno-exceptions -fno-rtti -Wno-unused-function -DDP_TEST -DDP_DIAG -Ithird_party/minhook/include \
    tests/test_hookmap_live.cpp src/modules/hookmap.cpp "${mh_objs[@]}" -o "$OUT/test_hookmap_live.exe"
# test_allocstats (1.0.1): allocations in freezes; record table, caller walk, report, then the
# real hooks on this program's ntdll and a stand-in SMemAlloc, and the cost per heap call.
job build_test_allocstats "${X86[@]}" -fno-exceptions -fno-rtti -Wno-unused-function -DDP_TEST -Ithird_party/minhook/include \
    tests/test_allocstats.cpp src/modules/allocstats.cpp "${mh_objs[@]}" -o "$OUT/test_allocstats.exe"
x86 test_ossched       # OS scheduling (0.9.64): CPU set parsing, P-core choice, VanillaFixes overlap, working set
x86 test_uimerge      # UI draw merge (0.9.65): same triangles and states as the client's draws, byte check
x86 test_modelpool     # world model pool (0.9.58): per-addon cap, refusal reasons, owner from the chunk name
x86 test_loadbar       # loading screen redraw throttle rule (0.9.52)
x86 test_worldboss     # world boss lockouts (1.0): server messages, weekly reset, expiry, file
x86 test_itemcache     # DP_GetCachedItemIds (1.0.1): item cache walk, client bytes, the real itemcache.wdb
# test_itemcache_lua: DP_GetCachedItemIds's call forms (1.2 paging) in the real 32-bit Lua 5.0.3, and the
# measure of a full-range call before and after 1.2.
job build_test_itemcache_lua "${X86[@]}" -Itests/lua50/include -Itests/lua50/src tests/test_itemcache_lua.cpp \
    "${lua32[@]}" -o "$OUT/test_itemcache_lua.exe"
# test_scanplayers: DP_ScanPlayers (1.3) in the real 32-bit Lua 5.0.3: filter, range, no allocation.
job build_test_scanplayers "${X86[@]}" -Itests/lua50/include -Itests/lua50/src tests/test_scanplayers.cpp \
    "${lua32[@]}" -o "$OUT/test_scanplayers.exe"
x86 test_luagc        # Lua GC fixes (0.9.40): sweeplist with the 5.0.3 weak-table mask
x86 test_allocidx      # Lua allocator chunk index (0.9.41): every lookup = the client's scan
# test_scan_lua: DP_ScanCreatures's entries and DP_GetRaidTargets (1.3) in the real 32-bit Lua 5.0.3.
job build_test_scan_lua "${X86[@]}" -Itests/lua50/include tests/test_scan_lua.cpp "${lua32[@]}" -o "$OUT/test_scan_lua.exe"
# test_strlit: plain-text gsub/gfind (0.9.34) against the real Lua 5.0.3 string library.
job build_test_strlit "${X86[@]}" -Itests/lua50/include tests/test_strlit.cpp "${lua32[@]}" -o "$OUT/test_strlit.exe"
# test_luacache: compiled Lua cache (0.9.53): dumper against stock lua_dump, reload compare, keys.
job build_test_luacache "${X86[@]}" -Itests/lua50/include tests/test_luacache.cpp "${lua32[@]}" -o "$OUT/test_luacache.exe"
x86 test_infolog        # session info log privacy rules (0.9.26)
x86 test_mapchunks      # wmPass3 savings (0.9.23): WMO move replay, far chunk throttle rules
x86 test_m2animlod      # M2 animation LOD (0.9.65): view-space correction of a skipped tree, view test, schedule
x86 test_m2pool         # m2anim_threads pool: every root once per frame, nothing after join, late wake-ups, x87 CW
x86 test_chunkcull      # map chunk cull (0.9.65): footprint never drops a frustum point, grid, exact ages, WMO stamp
x86 test_addoncase      # addon folders with the wrong case (1.2): which name the client gets
x86 test_nestedaddons   # nested addon packs (0.9.28): which packs are found, path rewrite
x86 test_slowperiod     # slow-period detection (0.9.29): start, still, end, freezes and background ignored
x86 test_circletip      # target circle with a tip (1.2): the game's profile, the shape, the file
x86 test_facing         # facing shown by a unit (0.9.29): still NPCs face their target
x86 test_unitarg        # unit argument of DP_ functions (1.0): token / GUID / unknown, scan centre fallback
x86 test_rostercoalesce # roster event coalescing rule (0.9.22)
x86 test_eventcoalesce  # unit / bag event coalescing rule (0.9.69)
x86 test_eventstats     # event delivery tally (0.9.69)
x86 test_uilayout       # the layout queue search (perf_layoutqueue) against a port of the client's 0x7681B0
# test_sitetimer: the 0.9.16 site timer thunks, real execution of redirected calls (every calling convention).
job build_test_sitetimer "${X86[@]}" tests/test_sitetimer.cpp src/modules/sitetimer.cpp -o "$OUT/test_sitetimer.exe"
# test_sitetimer_tracy: the same with the Tracy build's zones and the Tracy client running
# (build.sh tracy's settings, but without TRACY_ON_DEMAND so zones are queued with no profiler).
TRACY_TEST=(-DDP_TRACY -DTRACY_ENABLE -DTRACY_MANUAL_LIFETIME -DTRACY_DELAYED_INIT -DTRACY_TIMER_QPC
            -DTRACY_ONLY_LOCALHOST -DTRACY_NO_BROADCAST -DTRACY_NO_CRASH_HANDLER -DTRACY_NO_SAMPLING
            -DTRACY_NO_CALLSTACK -DTRACY_NO_SYSTEM_TRACING -DTRACY_NO_CODE_TRANSFER -DTRACY_NO_VSYNC_CAPTURE
            -Ithird_party/tracy/public)
job build_test_sitetimer_tracy "${X86[@]}" -fno-exceptions -fno-rtti -Wno-unused-function -Wno-unused-private-field "${TRACY_TEST[@]}" \
    tests/test_sitetimer_tracy.cpp src/modules/sitetimer.cpp src/core/dptracy.cpp \
    third_party/tracy/public/TracyClient.cpp -lws2_32 -lsecur32 -o "$OUT/test_sitetimer_tracy.exe"
# test_config: ducielperf.cfg writing (comments and other keys kept).
job build_test_config "${X86[@]}" -fno-exceptions -fno-rtti -Ithird_party/minhook/include tests/test_config.cpp \
    src/core/core.cpp "${mh_objs[@]}" -o "$OUT/test_config.exe"
# test_replaysandbox: replay sandbox (1.0): path rules, then the real KernelBase detours on a
# fake WoW folder in %TEMP% (CustomData / Imports / combat log redirected while replaying).
job build_test_replaysandbox "${X86[@]}" -Ithird_party/minhook/include tests/test_replaysandbox.cpp \
    src/modules/replaysandbox.cpp src/core/core.cpp "${mh_objs[@]}" -o "$OUT/test_replaysandbox.exe"
# test_ringmodel: generated ring M2/BLP files (models module) are self-consistent.
job build_test_ringmodel "$ZIG" c++ -O2 -std=c++17 -Wall tests/test_ringmodel.cpp -o "$OUT/test_ringmodel.exe"
# test_areacb (1.3): what the area callbacks tell each subscriber.
job build_test_areacb "$ZIG" c++ -O2 -std=c++17 -Wall tests/test_areacb.cpp -o "$OUT/test_areacb.exe"
# test_worldicon (1.2): spell icons, their model file, spec, height and duration.
job build_test_worldicon "$ZIG" c++ -O2 -std=c++17 -Wall tests/test_worldicon.cpp -o "$OUT/test_worldicon.exe"
# test_shapeicon (1.2): a spell icon melted in a ground shape.
job build_test_shapeicon "$ZIG" c++ -O2 -std=c++17 -Wall tests/test_shapeicon.cpp -o "$OUT/test_shapeicon.exe"
# test_losradii (1.1): ground shapes cut by the line of sight (radii, cache, star mesh, zCut, paths).
job build_test_losradii "$ZIG" c++ -O2 -std=c++17 -Wall tests/test_losradii.cpp -o "$OUT/test_losradii.exe"
# test_shapemerge (1.1): merged ground shapes (union of circles, cones, line of sight cuts, groups).
job build_test_shapemerge "$ZIG" c++ -O2 -std=c++17 -Wall tests/test_shapemerge.cpp -o "$OUT/test_shapemerge.exe"
job build_test_m2patch "$ZIG" c++ -O2 -std=c++17 -Wall tests/test_m2patch.cpp -o "$OUT/test_m2patch.exe"
# test_addon: the embedded settings addon on a mock WoW API, in real Lua 5.0.
LUA_LIB=(tests/lua50/lib/lauxlib.c tests/lua50/lib/lbaselib.c tests/lua50/lib/lstrlib.c tests/lua50/lib/ltablib.c
         tests/lua50/lib/lmathlib.c)
# test_luavm: the rebuilt Lua VM (docs/luavm.md) against stock 5.0.3 lvm.c with the client's
# taint macros (own objects in build/tests/obj_luavm; corpus runs: tests/luavm_corpus.py).
job build_test_luavm bash tests/build_luavm.sh
job build_luarun "$ZIG" cc -O1 -w -Itests/lua50/include -Itests/lua50/src tests/addon/luarun.c \
    $(ls tests/lua50/src/*.c | grep -v ltests) "${LUA_LIB[@]}" -o "$OUT/luarun.exe"
wait_jobs build || exit 1
T1=$(date +%s%N)

# --- 3. Test runs -----------------------------------------------------------------------
# The slowest first, so they start at once. test_strbuf: one process per seed.
job run_strbuf_1 "$OUT/test_strbuf.exe" 1 1 # seed 1 and the benchmarks
job run_luavm "$OUT/test_luavm.exe" selftest tests/luavm # every opcode, taint, hooks, lookups: both VMs the same
job run_luavm_bench "$OUT/test_luavm.exe" bench # host speed (the game's baseline is MSVC 2003: /dperf luavm bench)
job run_strbuf_2 "$OUT/test_strbuf.exe" 1 2
job run_strbuf_3 "$OUT/test_strbuf.exe" 1 3
job run_watchdog "$OUT/test_watchdog.exe"
job run_uilayout "$OUT/test_uilayout.exe"
job run_ftplace "$OUT/test_ftplace.exe"
job run_prefilter "$OUT/test_prefilter.exe" "$@"
job run_bench_alloctrack "$OUT/bench_alloctrack.exe"
job run_svwrite "$OUT/test_svwrite.exe"
job run_framelevel "$OUT/test_framelevel.exe"
job run_loadsleep "$OUT/test_loadsleep.exe"
job run_glyphcache "$OUT/test_glyphcache.exe"
job run_methodcache "$OUT/test_methodcache.exe"
job run_luagc "$OUT/test_luagc.exe"
job run_texthang "$OUT/test_texthang.exe"
job run_texbuf "$OUT/test_texbuf.exe"
job run_camclock "$OUT/test_camclock.exe"
job run_itemqueue "$OUT/test_itemqueue.exe"
job run_diskcheck "$OUT/test_diskcheck.exe"
job run_walkskip "$OUT/test_walkskip.exe"
job run_ptrcheck "$OUT/test_ptrcheck.exe"
job run_packetstats "$OUT/test_packetstats.exe"
job run_netlog "$OUT/test_netlog.exe"
job run_crashlog "$OUT/test_crashlog.exe"
job run_netrec "$OUT/test_netrec.exe"
job run_replaylist "$OUT/test_replaylist.exe"
job run_replaystatus "$OUT/test_replaystatus.exe" tests/addon/wow_mock.lua tests/addon/replay_mock.lua \
    assets/addons/DucielReplay/DucielReplay.lua tests/addon/replay_garbage.lua
job run_loadtime "$OUT/test_loadtime.exe"
job run_scripttime "$OUT/test_scripttime.exe"
job run_benchspikes "$OUT/test_benchspikes.exe"
job run_mousepick "$OUT/test_mousepick.exe"
job run_capianim "$OUT/test_capianim.exe"
job run_hookmap "$OUT/test_hookmap.exe"
job run_hookmap_live "$OUT/test_hookmap_live.exe"
job run_allocstats "$OUT/test_allocstats.exe"
job run_ossched "$OUT/test_ossched.exe"
job run_uimerge "$OUT/test_uimerge.exe"
job run_modelpool "$OUT/test_modelpool.exe"
job run_loadbar "$OUT/test_loadbar.exe"
job run_worldboss "$OUT/test_worldboss.exe"
job run_itemcache "$OUT/test_itemcache.exe"
job run_itemcache_lua "$OUT/test_itemcache_lua.exe"
job run_scanplayers "$OUT/test_scanplayers.exe"
job run_scan_lua "$OUT/test_scan_lua.exe"
job run_allocidx "$OUT/test_allocidx.exe"
job run_strlit "$OUT/test_strlit.exe"
job run_luacache "$OUT/test_luacache.exe"
job run_shadowcall "$OUT/test_shadowcall.exe"
job run_callsite "$OUT/test_callsite.exe"
job run_prologue "$OUT/test_prologue.exe"
job run_infolog "$OUT/test_infolog.exe"
job run_nestedaddons "$OUT/test_nestedaddons.exe"
job run_addoncase "$OUT/test_addoncase.exe"
job run_slowperiod "$OUT/test_slowperiod.exe"
job run_circletip "$OUT/test_circletip.exe"
job run_facing "$OUT/test_facing.exe"
job run_unitarg "$OUT/test_unitarg.exe"
job run_mapchunks "$OUT/test_mapchunks.exe"
job run_m2animlod "$OUT/test_m2animlod.exe"
job run_m2pool "$OUT/test_m2pool.exe"
job run_chunkcull "$OUT/test_chunkcull.exe"
job run_rostercoalesce "$OUT/test_rostercoalesce.exe"
job run_eventcoalesce "$OUT/test_eventcoalesce.exe"
job run_eventstats "$OUT/test_eventstats.exe"
job run_config "$OUT/test_config.exe"
job run_replaysandbox "$OUT/test_replaysandbox.exe"
job run_ringmodel "$OUT/test_ringmodel.exe"
job run_areacb "$OUT/test_areacb.exe"
job run_worldicon "$OUT/test_worldicon.exe"
job run_shapeicon "$OUT/test_shapeicon.exe"
job run_losradii "$OUT/test_losradii.exe"
job run_shapemerge "$OUT/test_shapemerge.exe"
job run_m2patch "$OUT/test_m2patch.exe"
job run_particlefill "$OUT/test_particlefill.exe"
job run_fxcache "$OUT/test_fxcache.exe"
job run_sitetimer "$OUT/test_sitetimer.exe"
job run_sitetimer_tracy "$OUT/test_sitetimer_tracy.exe"
for t in drive_ui test_hiddenunitevents test_ft test_wr; do
    job "run_addon_$t" "$OUT/luarun.exe" tests/addon/wow_mock.lua assets/addons/DucielPerf/DucielPerf.lua \
        "tests/addon/$t.lua"
done
# Login warnings: scriptProfile on / off / no such CVar (docs/luavm-callpath.md).
for c in on off nocvar; do
    job "run_addon_test_warn_$c" "$OUT/luarun.exe" tests/addon/wow_mock.lua "tests/addon/warn_$c.lua" \
        tests/addon/warn_pre.lua assets/addons/DucielPerf/DucielPerf.lua tests/addon/test_warn.lua
done
# DucielReplay (0.9.64): its window, list, record, watch bar and input feed.
job run_addon_test_replay "$OUT/luarun.exe" tests/addon/wow_mock.lua tests/addon/replay_mock.lua \
    assets/addons/DucielReplay/DucielReplay.lua tests/addon/test_replay.lua
# uifixes: the game's two wrapped functions are defined before the addon loads.
job run_addon_test_uifixes "$OUT/luarun.exe" tests/addon/wow_mock.lua tests/addon/uifixes_stock.lua \
    assets/addons/DucielPerf/DucielPerf.lua tests/addon/test_uifixes.lua
# esc_requests (1.2): the client's popups and Escape key stand in.
job run_addon_test_escrequests "$OUT/luarun.exe" tests/addon/wow_mock.lua tests/addon/staticpopup_stock.lua \
    assets/addons/DucielPerf/DucielPerf.lua tests/addon/test_escrequests.lua
# worldboss (1.0): the Raid Info window (OctoWoW's RaidFrame.lua) and the DLL's lock functions stand in.
job run_addon_test_worldboss "$OUT/luarun.exe" tests/addon/wow_mock.lua tests/addon/raidinfo_stock.lua     assets/addons/DucielPerf/DucielPerf.lua tests/addon/test_worldboss.lua
# reset_queue / pvp_menu (1.0): the player menu, the reset confirmation and the server stand in.
job run_addon_test_resetpvp "$OUT/luarun.exe" tests/addon/wow_mock.lua tests/addon/unitpopup_stock.lua \
    assets/addons/DucielPerf/DucielPerf.lua tests/addon/test_resetpvp.lua
# Benchmark campaigns: bench-analyze.py, and bench-campaign.ps1 with a stand-in game
# in a temporary folder (needs Python; the PowerShell part is skipped without PowerShell).
PY=$(command -v python3 || command -v python || true)
if [ -n "$PY" ] && "$PY" -c "import sys" 2>/dev/null; then
    job run_bench_campaign "$PY" tests/test_bench_campaign.py
else
    echo "test_bench_campaign: no Python, skipped"
fi
RUNS=("${JOB_NAMES[@]}")
wait_jobs run print
status=$?
T2=$(date +%s%N)

# --- Summary ----------------------------------------------------------------------------
times=""
for n in "${RUNS[@]}"; do times="$times ${n#run_} $(cat "$LOGS/$n.ms" 2>/dev/null || echo ?)ms,"; done
echo
echo "test runs:${times%,}"
echo "build $(( (T1 - T0) / 1000000 )) ms, runs $(( (T2 - T1) / 1000000 )) ms$([ "$SERIAL" = 1 ] && echo " (serial)")"
if [ "$status" != 0 ]; then
    echo "FAILED: ${FAILED[*]}"
    exit 1
fi
if [ "$NATIVE" = 1 ]; then
    echo "${#RUNS[@]} native test runs passed, $SKIPPED Windows test runs skipped"
    exit 0
fi
echo "all test programs passed"
