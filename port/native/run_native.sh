#!/usr/bin/env bash
# Starts the native arm64 build (no Rosetta) of inFAMOUS Second Son. LOCAL ONLY.
#   run_native.sh [ini] [user-dir]
#   ini:      a tlg.ini (default: the port's out/perf/settings-1080p.ini; settings-1440p.ini / settings-4K.ini work too)
#   user-dir: save data + caches (default: a fresh COPY of out/owner-copy-20261114 in /tmp; pass your own folder
#             only if you want the native build to read and write it)
# Extra env passes through (TLG_ISS_UPSCALER=metalfx TLG_ISS_TEMPORAL=1 TLG_ISS_TEMPORAL_READY=1 for MetalFX).
set -euo pipefail
P=$HOME/iss-rel/port; R=$HOME/RE/iss/recomp
INI=${1:-$P/out/perf/settings-1080p.ini}
USERDIR=${2:-}
if [[ -z $USERDIR ]]; then
  USERDIR=$(mktemp -d /tmp/iss-native-user.XXXXXX)
  cp -R "$P/out/owner-copy-20261114/savedata" "$USERDIR/"
  echo "Save data: a copy in $USERDIR"
fi
# First-start shader compilation (port vk_precompile.h), as run_macos.sh does: the job list from the game files
# (~1 min, once), then ~90 s behind "Compiling shaders" on the first start; afterwards pipelines learned while
# playing are added. Seattle 1080p, 2026-12-01: held frames 79 -> 0, draws skipped for missing pipelines 4240 -> 0.
# TLG_PRECOMPILE=0: shaders compile in game.
if [[ ${TLG_PRECOMPILE:-1} != 0 && -z ${TLG_PRECOMPILE_JOBS:-} ]]; then
  jobs=$USERDIR/cache/shader-jobs.bin; mkdir -p "$USERDIR/cache"
  python3 "$P/scripts/macos/prepare_shader_jobs.py" "$HOME/Downloads/Infamous-windows-x86_64/game" "$jobs" && export TLG_PRECOMPILE_JOBS=$jobs
fi
export VK_DRIVER_FILES=$P/deps/arm64/share/vulkan/icd.d/MoltenVK_icd.json
export SDL_NO_SIGNAL_HANDLERS=1 SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1
export MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS=0 MVK_CONFIG_MAX_ACTIVE_METAL_COMMAND_BUFFERS_PER_QUEUE=512
export MVK_CONFIG_PREFILL_METAL_COMMAND_BUFFERS=2 MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=0 MVK_CONFIG_LIVE_CHECK_ALL_RESOURCES=1
export MVK_CONFIG_VK_SEMAPHORE_SUPPORT_STYLE=${MVK_CONFIG_VK_SEMAPHORE_SUPPORT_STYLE:-0}
# TLG_ACB_QUEUE=0 (2026-12-01, owner confirmed): with two frames in flight, frame N's particle compute on the separate
# compute queue overwrote buffers frame N-1's graphics still drew (smoke/fire vanished for a frame); one queue: -3..5%.
export MVK_TLG_CONCURRENT_DISPATCH=1 TLG_ACB_QUEUE=${TLG_ACB_QUEUE:-0} TLG_VBLANK_HZ=${TLG_VBLANK_HZ:-0} TLG_FULLSCREEN=${TLG_FULLSCREEN:-1}
# TLG_FRAMES_COPY=0 (2026-12-02, owner confirmed): the frames-ahead DCB copy mode left ~1/4 of the flicker (10-min walks);
# off: clean, 1080p truck 109 -> 105 (CPU-bound), GPU-bound unchanged. TLG_PARTICLES_HALF=1 (owner: looks fine): its haze
# flicker was the same queue race; 1440p village 58.9 -> 65.3, 4K67 village 58.1 -> 64.6, 1080p village 83.3 -> 90.4.
# TLG_PARTICLES_HALF_PAIR=1 (2026-12-02): two half-size images per size used in turn: large one-frame dips in 10-min
# walks 4 -> 1.3 per run (full particles: 1), same FPS.
export TLG_FRAMES_COPY=${TLG_FRAMES_COPY:-0} TLG_PARTICLES_HALF=${TLG_PARTICLES_HALF:-1} TLG_PARTICLES_HALF_PAIR=${TLG_PARTICLES_HALF_PAIR:-1}
# TLG_ACB_FRAME_SYNC=1 (2026-12-02): the compute queue's packets of frame N are parsed only after the graphics queue
# parsed frame N-1's flip, so with one queue frame N's particle work cannot land in front of frame N-1's draws.
# 10-min 1440p walks (no upscaler): 29 dips / 22 jumps -> 7-8 / 7-10 (reference 9 / 10); same FPS.
export TLG_ACB_FRAME_SYNC=${TLG_ACB_FRAME_SYNC:-1}
export TLG_PARTICLE_JOIN=${TLG_PARTICLE_JOIN:-1} TLG_BP08=1 MVK_TLG_LAZY_CACHE_LIBS=1 MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM=1 TLG_MAC_QUAD_INDEX=1
export TLG_UNIFIED_MEMORY=1 TLG_UNIFIED_RANGE=0x8800000000:0x13bff0000 TLG_GUEST_GPU_BASE=0x8800000000
export TLG_MAC_TESS_IN_FLIGHT=8 TLG_READBACK_LINEAR=1 TLG_DEFERRED_READBACK=1 TLG_CONFIG=$INI
exec "$R/out/native/iss-native" "$P/out/boot-linked.bin" --app0 "$HOME/Downloads/Infamous-windows-x86_64/game" \
  --user "$USERDIR" --content-profile "$P/out/content.bin"
