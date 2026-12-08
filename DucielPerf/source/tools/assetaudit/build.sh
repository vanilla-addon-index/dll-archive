#!/usr/bin/env bash
# Builds tools/assetaudit/assetaudit.exe (host tool, 64-bit) with Zig's clang.
# Zig: tools/zig/zig.exe in this checkout, $ZIG, or PATH.
set -euo pipefail
cd "$(dirname "$0")/../.."
ZIG=${ZIG:-tools/zig/zig.exe}
[ -x "$ZIG" ] || ZIG=$(command -v zig || true)
[ -n "$ZIG" ] || { echo "Zig not found (tools/zig/zig.exe, \$ZIG or PATH)"; exit 1; }
LD=third_party/libdeflate
OBJ=build/assetaudit
mkdir -p $OBJ
objs=()
for src in $LD/lib/deflate_decompress.c $LD/lib/zlib_decompress.c $LD/lib/adler32.c $LD/lib/utils.c $LD/lib/x86/cpu_features.c; do
    obj=$OBJ/$(basename "${src%.c}").o
    "$ZIG" cc -O2 -Wno-everything -I$LD -DLIBDEFLATE_ASSEMBLER_DOES_NOT_SUPPORT_AVX512VNNI -c "$src" -o "$obj"
    objs+=("$obj")
done
"$ZIG" c++ -O2 -std=c++17 -Wall -I$LD -Itools/assetaudit tools/assetaudit/assetaudit.cpp "${objs[@]}" \
    -o tools/assetaudit/assetaudit.exe
rm -f tools/assetaudit/assetaudit.pdb
ls -l tools/assetaudit/assetaudit.exe
