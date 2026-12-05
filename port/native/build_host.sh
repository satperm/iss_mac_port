#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds out/native/iss-native: the native arm64 executable WITHOUT the game's code (runtime, glue, GPU library link).
# At start-up it loads liblifted.dylib (ISS_LIFTED), which native/build_from_game.sh builds on the player's Mac from
# their own game files. Runs on our side (CI or a developer Mac with Xcode or the Command Line Tools).
#   bash port/native/build_host.sh            # -> port/out/native/iss-native
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
P=$PWD; N=$P/native; O=$P/out/native-host; OUT=${OUT:-$P/out/native/iss-native}
DEP=$P/deps/arm64
mkdir -p "$O/rt" "$(dirname "$OUT")"
export PKG_CONFIG_LIBDIR=$DEP/lib/pkgconfig:$DEP/share/pkgconfig
inc=$(pkg-config --define-prefix --cflags sdl3 libavcodec libavutil libswscale freetype2)
libs=$(pkg-config --define-prefix --libs sdl3 libavcodec libavutil libswscale freetype2)
CF="-arch arm64 -mmacosx-version-min=15.0"
for f in "$P"/src/runtime*.c; do
  clang $CF -std=c11 -O1 -g -w -pthread -D_XOPEN_SOURCE=700 -D_DARWIN_C_SOURCE -Dms_abi= $inc -I"$P" -I"$P/src" \
    -c "$f" -o "$O/rt/$(basename "$f").o" &
done; wait
if [[ ! -f $O/libatrac9.a ]]; then
  mkdir -p "$O/atrac9"
  for s in "$P"/third_party/LibAtrac9/C/src/*.c; do clang $CF -std=c99 -O2 -w -c "$s" -o "$O/atrac9/$(basename "${s%.c}").o"; done
  ar rcs "$O/libatrac9.a" "$O"/atrac9/*.o
fi
I="-I$N/include -I$P/src -I$P/gpu"
clang $CF -O1 -g -w -DNATIVE_SPLIT $I -c "$N/rt_arm64.c" -o "$O/rt_arm64.o"
clang $CF -c "$N/rt_arm64.S" -o "$O/rt_arm64s.o"
clang $CF -O1 -g -w $I -c "$N/native_main.c" -o "$O/native_main.o"
clang $CF -O1 -g -w -c "$N/native_stubs.c" -o "$O/native_stubs.o"
clang $CF -O2 -w -fobjc-arc -c "$P/host/gpu_keepalive.m" -o "$O/gpu_keepalive.o"
clang $CF -O2 -w $I -c "$N/hooks.c" -o "$O/hooks.o"
clang $CF -Wl,-export_dynamic "$O"/rt/*.o "$O/rt_arm64.o" "$O/rt_arm64s.o" "$O/native_main.o" "$O/native_stubs.o" \
  "$O/gpu_keepalive.o" "$O/hooks.o" "$O/libatrac9.a" $libs -lm -L"$P/out/gpu-native" -ltlggpu \
  -Wl,-rpath,@executable_path/../Frameworks -Wl,-rpath,"$P/out/gpu-native" -Wl,-rpath,"$DEP/lib" \
  -framework CoreFoundation -framework Foundation -framework Metal -lIOReport -framework CoreAudio -framework AudioToolbox \
  -o "$OUT"
echo "built $OUT ($(stat -f %z "$OUT") bytes)"
