#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds out/tlgnr/libTlgNR.dylib and out/tlgnr/mlx.metallib (arm64): the experimental DLSS 5 neural
# rendering library, MLX-DLSS (third_party/MLX-DLSS, Apache-2.0) plus tlgnr/TlgNR.swift and
# tlgnr/mlx-dlss.patch. The submodule stays clean: the build works on a copy in out/tlgnr-src.
# Needs Xcode (Swift 6, Metal toolchain) and cmake. No network weights are involved.
#
# usage: bash port/scripts/macos/build_tlgnr.sh
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
src=third_party/MLX-DLSS
[[ -f $src/Package.swift ]] || git -C .. submodule update --init port/third_party/MLX-DLSS
work=$PWD/out/tlgnr-src
out=$PWD/out/tlgnr
mkdir -p "$work" "$out"
rsync -a --delete --exclude .build --exclude .git "$src/" "$work/"
patch -s -d "$work" -p1 < tlgnr/mlx-dlss.patch
mkdir -p "$work/Sources/TlgNR" && cp tlgnr/TlgNR.swift "$work/Sources/TlgNR/"
# SwiftPM's checkouts and build stay in out/tlgnr-src/.build between runs (rsync keeps it).
arch -arm64 swift build --package-path "$work" -c release --product TlgNR
bin=$(arch -arm64 swift build --package-path "$work" -c release --show-bin-path)
# MLX needs its Metal library beside the binary (prepare-mlx-metallib.sh copies or builds it).
MLXDLSS_BUILD_CONFIGURATION=release MLXDLSS_PREPARE_SKIP_SWIFT_BUILD=1 \
    arch -arm64 bash "$work/scripts/prepare-mlx-metallib.sh" "$out" >/dev/null
install -m755 "$bin/libTlgNR.dylib" "$out/"
install_name_tool -id @rpath/libTlgNR.dylib "$out/libTlgNR.dylib"
[[ -s $out/mlx.metallib ]] || { echo "mlx.metallib missing" >&2; exit 1; }
for sym in tlgnr_init_temporal tlgnr_process_temporal tlgnr_set_controls tlgnr_set_model; do
    nm -gU "$out/libTlgNR.dylib" | grep -q "_$sym\$" || { echo "libTlgNR.dylib lacks $sym" >&2; exit 1; }
done
du -sh "$out"/libTlgNR.dylib "$out"/mlx.metallib
