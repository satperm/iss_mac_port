#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# build_from_game.sh <boot-linked.bin> <work dir> [jobs]: builds liblifted.dylib, the game's code translated to arm64,
# on the player's Mac from THEIR OWN game files. The release ships only our code: the lifter, the tables in tables/
# (addresses of the game's functions, not the game), a minimal libc header set (sysinc/) and LLVM (clang + ld64.lld);
# no macOS SDK or Xcode is needed. The native executable (build_host.sh) loads the result through ISS_LIFTED.
# Env: HOST (the native executable; default ../../MacOS/iss-native), NATIVE (dir with bin/lifter, bin/prepatch, bin/native_res_image, tables/, sysinc/; default: this script's dir),
#      LLVM (dir with bin/clang, bin/ld64.lld; default $NATIVE/llvm), SHARD_BYTES (6000000).
# Prints the time of each step and "progress N/M" lines while compiling. Output: <work dir>/liblifted.dylib.
set -euo pipefail
boot=$1; W=$2; J=${3:-4}
NATIVE=${NATIVE:-$(cd -- "$(dirname -- "$0")" && pwd)}
LLVM=${LLVM:-$NATIVE/llvm}
T=$NATIVE/tables; CC=$LLVM/bin/clang
mkdir -p "$W"; W=$(cd "$W" && pwd)
t0=$(date +%s); step() { local now; now=$(date +%s); printf '%-24s %4d s\n' "$1" $((now - t0)); t0=$now; }

# 1. the image, the players' performance patches, the native-resolution variant image
export TLG_PARTICLE_LATE_READ=${TLG_PARTICLE_LATE_READ:-1} TLG_PARTICLE_LIGHT_ONE_SUBMIT=${TLG_PARTICLE_LIGHT_ONE_SUBMIT:-1}
"$NATIVE/bin/prepatch" --boot "$boot" "$W/image_patched.bin" > "$W/prepatch.log"
"$NATIVE/bin/native_res_image" "$W/image_patched.bin" "$W/image_native.bin" "$W/native_sites.txt"
step "images"

# 2. lift: pass 1 finds the locked addresses, pass 2 lifts with them (size-balanced shards)
export LIFT_HOOKS="$T/hooks.txt" LIFT_VARIANTS="$T/variants.txt" LIFT_VARIANT_IMAGE="$W/image_native.bin" \
       LIFT_LIVE="$T/live_sites.txt" LIFT_EXTRA_RANGES="$T/extra_ranges.txt" LIFT_SWITCHES="$T/disc.switches"
rm -rf "${W:?}/alln"; mkdir "$W/alln"
LIFT_LOCKED_OUT="$W/locked.raw" LIFT_LOCKDISP_OUT="$W/lockdisp.raw" \
  "$NATIVE/bin/lifter" "$W/image_patched.bin" "$T/funcs_ext.txt" "$W/alln" > /dev/null
sort -u "$W/locked.raw" > "$W/locked_addrs.txt"; sort -u "$W/lockdisp.raw" > "$W/lockdisp.txt"
rm -rf "${W:?}/alln"; mkdir "$W/alln"
LIFT_SHARD_BYTES=${SHARD_BYTES:-6000000} LIFT_LOCKED_ADDRS="$W/locked_addrs.txt" LIFT_RELEASE_SITES="$T/release_sites.txt" \
LIFT_LOCKDISP="$W/lockdisp.txt" "$NATIVE/bin/lifter" "$W/image_patched.bin" "$T/funcs_ext.txt" "$W/alln" | grep "^functions"
step "lift"

# 3. compile the shards without the SDK: our libc headers + clang's own (arm_neon.h etc.)
O="$W/obj"; rm -rf "${O:?}"; mkdir -p "$O"
RES=$("$CC" -print-resource-dir)
# Paths go to the compile one by one, quoted: the app may sit in a folder with spaces ("My Games/ISS.app").
export SHC_CC="$CC" SHC_SYSINC="$NATIVE/sysinc" SHC_RESINC="$RES/include" SHO="$O"
export SHC_FLAGS="-arch arm64 -mmacosx-version-min=15.0 -O2 -fno-strict-aliasing -ffp-contract=off -fno-stack-protector \
 -nostdinc -DRT_ALL_ON -DRT_FAST_DISPATCH -DLIFT_FIXED_IB=0x8000000000ull -w"
total=$(ls "$W"/alln/shard_*.c "$W/alln/dispatch.c" | wc -l | tr -d ' ')
( cd "$W/alln" && ls shard_*.c dispatch.c | xargs -P "$J" -n 1 sh -c '"$SHC_CC" $SHC_FLAGS -isystem "$SHC_SYSINC" -isystem "$SHC_RESINC" -I. -c "$1" -o "$SHO/$1.o" || echo FAIL "$1"' _ ) &
cc=$!
while kill -0 $cc 2>/dev/null; do echo "progress $(ls "$O" | wc -l | tr -d ' ')/$total"; sleep 5; done
wait $cc
[[ $(ls "$O" | wc -l | tr -d ' ') == "$total" ]] || { echo "compile FAILED"; exit 1; }
step "compile x$J"

# 4. link: a bundle loaded by the executable; runtime/hook symbols bind to it, libSystem ones at load time
HOST=${HOST:-$NATIVE/../../MacOS/iss-native}   # the native executable: its symbols (incl. thread-locals) resolve here
"$LLVM/bin/ld64.lld" -bundle -bundle_loader "$HOST" -arch arm64 -platform_version macos 15.0 15.0 \
  -undefined dynamic_lookup -o "$W/liblifted.dylib" "$O"/*.o
step "link"
ls -la "$W/liblifted.dylib" | awk '{print "liblifted.dylib", $5, "bytes"}'
