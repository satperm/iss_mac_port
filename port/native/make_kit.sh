#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# make_kit.sh <out dir> [llvm dir]: the folder ISS.app ships as Contents/Resources/native (our code only):
#   bin/lifter, bin/prepatch, bin/native_res_image (arm64), tables/, sysinc/, build_from_game.sh,
#   llvm/bin/{clang,ld64.lld} + llvm/lib/clang/<ver>/include (from an official LLVM release, Apache-2.0 + LLVM exception).
# The native executable itself is build_host.sh's output (it goes to Contents/MacOS).
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
P=$PWD; N=$P/native; K=$1; L=${2:-$P/deps/llvm}
rm -rf "${K:?}"; mkdir -p "$K/bin" "$K/llvm/bin"
CF="-arch arm64 -mmacosx-version-min=15.0"
# Zydis for the lifter, built for arm64 from deps/src/zydis
ZB=$P/out/zydis-arm64
if [[ ! -f $ZB/libZydis.a ]]; then
  cmake -S "$P/deps/src/zydis" -B "$ZB" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 -DZYDIS_BUILD_TOOLS=OFF -DZYDIS_BUILD_EXAMPLES=OFF -DZYDIS_BUILD_SHARED_LIB=OFF \
    -DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew > /dev/null
  ninja -C "$ZB" > /dev/null
fi
clang $CF -O2 -w -I"$P/deps/src/zydis/include" -I"$P/deps/src/zydis/dependencies/zycore/include" -I"$ZB" -I"$ZB/zycore" \
  -I"$N/lifter" "$N/lifter/liftall.c" "$ZB/libZydis.a" "$ZB/zycore/libZycore.a" -o "$K/bin/lifter"
clang $CF -O2 -w -I"$P/src" "$N/prepatch.c" -o "$K/bin/prepatch"
clang $CF -O2 -w -I"$P/src" "$N/native_res_image.c" -o "$K/bin/native_res_image"
cp -R "$N/tables" "$N/sysinc" "$K/"; install -m755 "$N/build_from_game.sh" "$K/"
cp "$L/bin/clang" "$K/llvm/bin/clang" 2>/dev/null || cp "$L/bin/clang-"* "$K/llvm/bin/clang"
cp "$L/bin/lld" "$K/llvm/bin/lld"; ln -sf lld "$K/llvm/bin/ld64.lld"
ver=$(ls "$L/lib/clang" | head -1); mkdir -p "$K/llvm/lib/clang/$ver"; cp -R "$L/lib/clang/$ver/include" "$K/llvm/lib/clang/$ver/"
du -sh "$K" | awk '{print "kit", $1}'
