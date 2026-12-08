#!/usr/bin/env bash
# Builds build/ducielperf.dll (32-bit Windows) with clang via Zig.
#
#   ./build.sh            release build
#   ./build.sh debug      also writes per-event debug lines to Logs\ducielperf.log
#   ./build.sh tracy      also links the Tracy client (third_party/tracy), used only
#                         with tracy=1 in ducielperf.cfg (docs/measuring.md)
#   ./build.sh diag       also compiles the investigation tools (DP_DIAG): /dperf modsample,
#                         callprobe, groupdiag, capi_* (ClassicAPI counts); options combine
#
# Needs Zig (any recent version, used only as a C/C++ compiler) at tools/zig/zig.exe
# or on PATH. Zig's own language is not used: its 0.16.0 release miscompiles
# x86 __fastcall, which is why this project is C++.
set -euo pipefail
cd "$(dirname "$0")"

ZIG=tools/zig/zig.exe
[ -x "$ZIG" ] || ZIG=$(command -v zig || true)
[ -n "$ZIG" ] || { echo "Zig not found (tools/zig/zig.exe or PATH)"; exit 1; }

TARGET=x86-windows-gnu
DEFS=()
TRACY=0
for arg in "$@"; do
    case "$arg" in
        debug) DEFS+=(-DDP_DEBUG) ;;
        tracy) TRACY=1; DEFS+=(-DDP_TRACY) ;;
        diag) DEFS+=(-DDP_DIAG) ;;
        *) echo "unknown option: $arg (debug, tracy, diag)"; exit 1 ;;
    esac
done
# Tracy client settings: started by hand at the first frame, not in DllMain (manual
# lifetime); QueryPerformanceCounter time, the site timer's clock, so no invariant-TSC
# check can stop the game; localhost only; nothing sent until a profiler connects; no
# crash handler, sampling, call stacks or ETW tracing (WPR covers the system side).
TRACY_DEFS=(-DTRACY_ENABLE -DTRACY_MANUAL_LIFETIME -DTRACY_DELAYED_INIT -DTRACY_ON_DEMAND -DTRACY_TIMER_QPC
            -DTRACY_ONLY_LOCALHOST -DTRACY_NO_BROADCAST -DTRACY_NO_CRASH_HANDLER -DTRACY_NO_SAMPLING
            -DTRACY_NO_CALLSTACK -DTRACY_NO_SYSTEM_TRACING -DTRACY_NO_CODE_TRANSFER -DTRACY_NO_VSYNC_CAPTURE)
[ "$TRACY" = 1 ] && DEFS+=("${TRACY_DEFS[@]}" -Ithird_party/tracy/public)

mkdir -p build/obj
COMMON=(-target "$TARGET" -O2 -Wall -Wno-unused-function -Wno-nullability-completeness
        -Ithird_party/minhook/include -Ithird_party/libdeflate "${DEFS[@]}")

objs=()
# Third-party C code: MinHook (hooks) and libdeflate (decompression only).
for src in third_party/minhook/src/buffer.c third_party/minhook/src/hook.c \
           third_party/minhook/src/trampoline.c third_party/minhook/src/hde/hde32.c \
           third_party/libdeflate/lib/deflate_decompress.c third_party/libdeflate/lib/zlib_decompress.c \
           third_party/libdeflate/lib/adler32.c third_party/libdeflate/lib/utils.c \
           third_party/libdeflate/lib/x86/cpu_features.c; do
    obj=build/obj/3p_$(basename "${src%.c}").o
    # The AVX-512 VNNI Adler-32 variant does not build with this clang's evex512 rules.
    "$ZIG" cc "${COMMON[@]}" -Wno-everything -DLIBDEFLATE_ASSEMBLER_DOES_NOT_SUPPORT_AVX512VNNI -c "$src" -o "$obj"
    objs+=("$obj")
done

# Files embedded.cpp pulls in with .incbin. The compiler cache does not see them as
# inputs, so their hash goes on embedded.cpp's command line: a changed asset gives a
# new cache key (0.9.8 shipped a stale embedded addon without this).
mapfile -t ASSETS < <(sed -n 's/^INCBIN([^,]*, *"\([^"]*\)").*/\1/p' src/core/embedded.cpp)
[ "${#ASSETS[@]}" -gt 0 ] || { echo "no INCBIN files found in src/core/embedded.cpp"; exit 1; }
ASSETS_HASH=$(cat "${ASSETS[@]}" | sha256sum | cut -c1-16)

if [ "$TRACY" = 1 ]; then
    # Tracy 0.15.0 client, one translation unit (profiler: Tracy 0.15.x).
    "$ZIG" c++ "${COMMON[@]}" -std=c++17 -fno-exceptions -fno-rtti -Wno-everything \
        -c third_party/tracy/public/TracyClient.cpp -o build/obj/3p_tracyclient.o
    objs+=(build/obj/3p_tracyclient.o)
fi

for src in src/dllmain.cpp src/core/*.cpp src/modules/*.cpp; do
    obj=build/obj/$(basename "${src%.cpp}").o
    extra=()
    [ "$src" = src/core/embedded.cpp ] && extra=(-DDP_ASSETS_HASH=\"$ASSETS_HASH\")
    "$ZIG" c++ "${COMMON[@]}" "${extra[@]}" -std=c++17 -fno-exceptions -fno-rtti -c "$src" -o "$obj"
    objs+=("$obj")
done

LIBS=(-lversion -lshell32) # shell32: SHFileOperation (DucielReplay sends deleted recordings to the Recycle Bin)
[ "$TRACY" = 1 ] && LIBS+=(-lws2_32 -lsecur32)
"$ZIG" c++ -target "$TARGET" -shared -s -o build/ducielperf.dll "${objs[@]}" "${LIBS[@]}"
rm -f build/ducielperf.lib build/ducielperf.pdb
ls -l build/ducielperf.dll

# Every embedded file must be in the DLL byte for byte.
"$ZIG" c++ -O2 -std=c++17 src/buildcheck/check_embedded.cpp -o build/check_embedded.exe
rm -f build/check_embedded.pdb
build/check_embedded.exe build/ducielperf.dll "${ASSETS[@]}"
