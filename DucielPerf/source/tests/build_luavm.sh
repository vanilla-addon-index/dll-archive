#!/usr/bin/env bash
# Builds build/tests/test_luavm.exe (32-bit): stock Lua 5.0.3 with the client's taint
# macros (tests/luavm_taint.h) and a deterministic allocator, the reference VM
# (tests/luavm_ref.c) and the rebuilt VM (src/modules/luavm_core.h). Also called by
# tests/run_tests.sh.
#
#   tests/build_luavm.sh
#   build/tests/test_luavm.exe selftest tests/luavm
#   build/tests/test_luavm.exe bench tests/luavm/bench.lua
#   build/tests/test_luavm.exe corpus <name> <files or @list>...   (tests/luavm_corpus.sh)
set -euo pipefail
cd "$(dirname "$0")/.."

ZIG=tools/zig/zig.exe
[ -x "$ZIG" ] || ZIG=$(command -v zig || true)
[ -n "$ZIG" ] || { echo "Zig not found (tools/zig/zig.exe or PATH)"; exit 1; }

OUT=build/tests
mkdir -p "$OUT/obj_luavm"
CFLAGS=(-target x86-windows-gnu -O2 -w -Itests/lua50/include -Itests/lua50/src -include tests/luavm_taint.h
        "-Dl_realloc(b,os,s)=luavm_arena_realloc(b,os,s)" "-Dl_free(b,os)=luavm_arena_free(b,os)")
SRCS=()
for f in tests/lua50/src/*.c; do
    case "$f" in */lvm.c|*/ltests.c) continue ;; esac
    SRCS+=("$f")
done
SRCS+=(tests/lua50/lib/lauxlib.c tests/lua50/lib/lbaselib.c tests/lua50/lib/lstrlib.c tests/lua50/lib/ltablib.c
       tests/lua50/lib/lmathlib.c tests/luavm_ref.c)
objs=()
pids=()
for src in "${SRCS[@]}"; do
    obj=$OUT/obj_luavm/$(basename "${src%.c}").o
    objs+=("$obj")
    if [ "$obj" -nt "$src" ] && [ "$obj" -nt tests/luavm_taint.h ] && { [ "$src" != tests/luavm_ref.c ] || [ "$obj" -nt tests/lua50/src/lvm.c ]; }; then
        continue
    fi
    "$ZIG" cc "${CFLAGS[@]}" -c "$src" -o "$obj" &
    pids+=($!)
done
for p in "${pids[@]}"; do wait "$p"; done
# -fno-auto-import: the taint globals (luavm_ref.c) are read directly, not through a
# .refptr pointer (the game build reads them at fixed addresses).
"$ZIG" c++ -target x86-windows-gnu -O2 -std=c++17 -Wall -Wno-nullability-completeness -fno-auto-import \
    -Itests/lua50/include tests/test_luavm.cpp "${objs[@]}" -o "$OUT/test_luavm.exe"
echo "built $OUT/test_luavm.exe"
