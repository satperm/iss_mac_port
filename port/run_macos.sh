#!/usr/bin/env bash
# macOS counterpart of run.sh: prepares the game image and starts out/tlg-probe (x86-64, under
# Rosetta 2). Same environment as run.sh (TLG_GAME_DIR, TLG_DATA_DIR, TLG_PATCHES, TLG_MODS_*,
# TLG_USER_DIR, TLG_TIMEOUT, ...); extra arguments go to tlg-probe (for example --cpu-only).
# As run.py (Windows) it asks tlg-probe which instruction sets are missing and builds the ISA
# rewrite table for them: under Rosetta that is SSE4A (src/cpu_check.c).
#
#   TLG_GAME_DIR=/path/to/CUSA00004 bash port/run_macos.sh [--cpu-only]
set -euo pipefail
cd -- "$(dirname -- "$0")"
data=${TLG_DATA_DIR:-.}
out=$data/out
mkdir -p "$out"
export TLG_CONFIG=${TLG_CONFIG:-$data/tlg.ini}
# Python: the port's own environment (iced-x86 for the ISA rewrite) when there is one.
if [[ -z ${PYTHON:-} ]]; then
    if [[ -x .venv/bin/python ]]; then PYTHON=.venv/bin/python; else PYTHON=$(command -v python3 || true); fi
fi
if [[ -z ${PYTHON:-} ]]; then echo 'Install Python 3 or set PYTHON.' >&2; exit 1; fi
if ! "$PYTHON" -c 'import iced_x86' 2>/dev/null; then
    echo "The ISA rewrite needs iced-x86: python3 -m venv port/.venv && port/.venv/bin/pip install iced-x86" >&2; exit 1
fi
game=${TLG_GAME_DIR:-../game/CUSA00223}
if [[ ! -f $game/eboot.bin ]]; then echo "No eboot.bin in $game (set TLG_GAME_DIR)." >&2; exit 1; fi
if [[ -z ${TLG_PREBUILT:-} ]]; then
    bash build_macos.sh
fi
probe=${TLG_PROBE:-out/tlg-probe}
# Vulkan through MoltenVK (port/deps, scripts/macos/bootstrap_deps.sh), or TLG_VULKAN_DRIVER=kosmickrisp
# (scripts/macos/build_kosmickrisp.sh: correct picture, ~30% slower under Rosetta as of Mesa 26.2.5).
if [[ ${TLG_VULKAN_DRIVER:-} == kosmickrisp ]]; then
    export VK_DRIVER_FILES=${VK_DRIVER_FILES:-$PWD/deps/kosmickrisp/share/vulkan/icd.d/kosmickrisp_mesa_icd.x86_64.json}
fi
export VK_DRIVER_FILES=${VK_DRIVER_FILES:-$PWD/deps/x86_64/share/vulkan/icd.d/MoltenVK_icd.json}
# MoltenVK without Metal argument buffers (descriptors bound directly, as bloodborne_mac_port 0.3.3):
# with them, GPU time per frame grew over the session (title screen 10 -> 0.6 FPS in 70 s);
# without, a steady ~16 FPS there before the NoContraction change, ~30 after.
export MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS=${MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS:-0}
# Room for the ~80 submissions a frame the tessellation limits make (MoltenVK's default of 64
# active command buffers made submissions wait).
export MVK_CONFIG_MAX_ACTIVE_METAL_COMMAND_BUFFERS_PER_QUEUE=${MVK_CONFIG_MAX_ACTIVE_METAL_COMMAND_BUFFERS_PER_QUEUE:-512}
# MoltenVK encodes Metal commands as they are recorded (on the renderer's recording thread) instead
# of after vkQueueSubmit on its queue thread, where ~14 command buffers a frame queued up for
# ~0.45 ms each (MVK_CONFIG_PERFORMANCE_TRACKING): the GPU gets its work earlier. M3 Max 2026-11-13:
# Seattle 65.0 -> 73.1 FPS, bridge 92.3 -> 97.5, truck 72.6 -> 73.4, burning building 78.9 -> 81.0;
# chase-save 240 s at a 30 FPS cap, smoke-save, chase-save clean; same memory. It crashed in the
# driver's occlusion query setup before 2026-10-29 and gave nothing while the GPU was the limit.
# 0: encoding at submission, as before 0.1.11. (1, encoding on a thread per command buffer: slower.)
export MVK_CONFIG_PREFILL_METAL_COMMAND_BUFFERS=${MVK_CONFIG_PREFILL_METAL_COMMAND_BUFFERS:-2}
# Synchronous submits (MoltenVK encodes in vkQueueSubmit). The asynchronous mode (0: encoding on
# MoltenVK's queue thread, cannery benchmark 24.0 -> 27.0 FPS) crashed at start-up right after the
# splash screen in Metal's scheduled handlers (objc_msgSend in didSchedule, Block_copy in
# MTLDispatchListAppendBlock): 3 of 4 runs with 2 shots/s, 1 in 6-8 plain starts; with 1: 0 of 4
# and 0 of 8 since (2026-10-31). But synchronous costs ~25% FPS (bridge 56-61 -> 42-47), and the
# crash only happens at start-up, so asynchronous stays the default; 1 for crash-free starts.
export MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=${MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS:-0}
# MoltenVK checks that the objects a command buffer uses are still alive when it encodes them:
# the renderer sometimes destroys an image view between recording and the (asynchronous) encode,
# which crashed ~1 start in 3-7 (AGX setTexture in MVKCmdDispatch::encode, objc_msgSend in
# didSchedule). 2026-10-31: 0 crashes in 7 starts with it, no FPS change on the bridge.
export MVK_CONFIG_LIVE_CHECK_ALL_RESOURCES=${MVK_CONFIG_LIVE_CHECK_ALL_RESOURCES:-1}
# Compute encoders run their dispatches concurrently (patches/moltenvk-1.4.2-concurrent-dispatch.patch);
# Vulkan barriers inside them become Metal memory barriers. With the game's compute queue unordered
# between its own sync packets (TLG_ACB_UNORDERED, default on), its ~95-dispatch particle runs overlap:
# truck crash 36 -> 47 FPS with correct smoke. An unpatched MoltenVK ignores it. 0: serial encoders.
export MVK_TLG_CONCURRENT_DISPATCH=${MVK_TLG_CONCURRENT_DISPATCH:-1}
# The game's compute queue on a second Vulkan/Metal queue (patches/moltenvk-1.4.2-compute-queue.patch,
# which reads the same variable): its fences no longer wait behind graphics. Bridge 59.8 -> 65.3 FPS
# standing, 49.2 -> 52.9 turning the camera; truck unchanged. 0: one queue, as in 0.1.5.
export TLG_ACB_QUEUE=${TLG_ACB_QUEUE:-1}

original_game=$game
game=$("$PYTHON" scripts/mods.py "$game" --out "$out" \
    --mods-dir "${TLG_MODS_DIR:-$data/mods}" --config "${TLG_MODS_CONFIG:-$data/mods.json}" \
    --enabled "${TLG_MODS_ENABLED:-1}")
if [[ $game != "$(realpath "$original_game")" ]]; then
    mod_game=$game
    trap '"$PYTHON" -c '\''import shutil,sys; shutil.rmtree(sys.argv[1])'\'' "$mod_game"' EXIT
fi
"$PYTHON" scripts/prepare.py "$game" --out "$out"
# As run.py: link_modules.py links libc.prx and libSceFios2.prx (run.sh's link_libc.py step predates
# it and rejects this game's libc).
"$PYTHON" scripts/link_modules.py "$game" --out "$out"
# Instruction sets this CPU lacks: exit 20 is a set nothing covers; the rest get the rewrite table.
isa_args=()
features_status=0
features=$("$probe" --cpu-features) || features_status=$?
echo "$features"
if (( features_status == 20 )); then exit 20; fi
if [[ ${TLG_ISA_REWRITE:-} != 0 ]] && { [[ $features == "CPU: missing "* ]] || [[ -n ${TLG_ISA_REWRITE:-} ]]; }; then
    # The table only depends on the linked image, the script and the CPU's feature list; building
    # it takes ~2 s of every start, so it is kept until one of them changes.
    isa_key=$( { shasum "$out/boot-linked.bin" scripts/isa_rewrite.py | cut -d' ' -f1; echo "$features"; } | shasum | cut -d' ' -f1)
    if [[ -f $out/isa-rewrite.bin && -f $out/isa-rewrite.key && $(<"$out/isa-rewrite.key") == "$isa_key" ]]; then
        isa_args=(--isa-rewrite "$out/isa-rewrite.bin")
    elif "$PYTHON" scripts/isa_rewrite.py "$out/boot-linked.bin" --out "$out"; then
        echo "$isa_key" > "$out/isa-rewrite.key"
        isa_args=(--isa-rewrite "$out/isa-rewrite.bin")
    else
        echo 'ISA rewrite failed: starting without the table' >&2
    fi
fi
"$PYTHON" scripts/content_profile.py "$game" --out "$out" --sku "${TLG_CONTENT_SKU:-full}"
"$PYTHON" scripts/patches.py --out "$out" --extra "${TLG_PATCHES:-}" --game-dir "$game" \
    --patches-dir "${TLG_PATCHES_DIR:-$data/patches}" --patches-config "${TLG_PATCHES_CONFIG:-$data/patches.json}"
# Vblank uncapped (480 Hz ticks, the frame rate capped at the display's): the game's frames take
# their own time instead of snapping to 16.7 / 33.3 ms. Cannery, quiet M3 Max: 44.3 FPS with a
# 2.5 ms frame-time spread, against 45.4 FPS and 8.2 ms (judder) at 60 Hz. TLG_VBLANK_HZ=60: as before.
export TLG_VBLANK_HZ=${TLG_VBLANK_HZ:-0}
# As run.py: the temporal upscalers are not calibrated for this game yet; linear image readbacks
# fix its corrupted textures.
export TLG_UPSCALER=${TLG_UPSCALER:-none}
# Full screen, the image stretched over the whole display (16:10 laptops: no black bars).
# TLG_FULLSCREEN=0 / TLG_STRETCH=0 for a window or the original 16:9 picture.
export TLG_FULLSCREEN=${TLG_FULLSCREEN:-1}
export TLG_STRETCH=${TLG_STRETCH:-1}
# On-screen FPS (the port's counter) and Apple's Metal performance HUD (frame time, GPU time,
# memory); TLG_SHOW_FPS=0 / MTL_HUD_ENABLED=0 hide them.
export TLG_SHOW_FPS=${TLG_SHOW_FPS:-1}
export MTL_HUD_ENABLED=${MTL_HUD_ENABLED:-1}
# GPU particles (smoke, sparks, neon, rain): the game reads its particle survivor counts back from
# GPU memory every frame.
#   shared (default): unified memory (~9 GB) + the late particle read: smoke, rain, sparks
#     (2026-10-31: bridge 28-37 FPS, smoke tutorial 44-54, burning building 21-25).
#   off: copied memory, Relaxed readbacks, no GPU particles (bridge 56-61 FPS).
#   precise: all particles: Precise readbacks, write merge, no-wait matrix stores; much slower
#     (bridge ~16-17 FPS); ~15 GB.
# The bridge's broken frames were a depth fast-clear bug, fixed 2026-10-31 (vk_rasterizer.cpp).
# Quad lists (particles) as indexed triangles instead of MoltenVK's tessellation emulation, the
# indexed ones expanded on the GPU (2026-10-31): burning building 21-25 -> 30-34 FPS, 9.1 -> 6.5 GB,
# bridge 28-37 -> 35-43, same picture. TLG_MAC_QUAD_INDEX=0 restores tessellation.
# BP08: the driver VkPipelineCache blob (MoltenVK's SPIR-V -> MSL results) is kept between sessions, so
# pipelines met in game skip the conversion (Seattle walk 2026-11-25: 12-16 -> 4-8 ms a pipeline, worst
# frames after the load 215-429 -> <= 55 ms). Off until 2026-11-25: MoltenVK compiled every cached library
# inside vkCreatePipelineCache, which took minutes with a cold Metal cache (the "hang at driver pipeline
# cache loaded"). patches/moltenvk-1.4.2-lazy-cache-libs.patch compiles them on first use
# (MVK_TLG_LAZY_CACHE_LIBS=1) and shares their MSL between caches; LZFSE keeps the file ~4x smaller
# (106 MB against 435 MB after the first-start compilation) and memory +0.5 GB.
export TLG_BP08=${TLG_BP08:-1}
export MVK_TLG_LAZY_CACHE_LIBS=${MVK_TLG_LAZY_CACHE_LIBS:-1}
export MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM=${MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM:-1}
export TLG_MAC_QUAD_INDEX=${TLG_MAC_QUAD_INDEX:-1}
# The renderer as a native arm64 process next to the game (out/tlggpu-host; docs/macos/
# GPU_PROCESS_PLAN.md): burning building ~36 -> ~44 FPS, bridge the same (2026-11-01).
# The default since its stale textures were fixed (2026-11-01). TLG_GPU_PROCESS=0 (launcher toggle
# off): one x86-64 process under Rosetta.
export TLG_GPU_PROCESS=${TLG_GPU_PROCESS:-1}
# Natively MoltenVK picks MTLEvent semaphores, under Rosetta the implicit single-queue ordering;
# with ~50 submissions a frame the implicit one is faster: native burning building 37.8 -> 43.9 FPS.
[[ $TLG_GPU_PROCESS == 1 ]] && export MVK_CONFIG_VK_SEMAPHORE_SUPPORT_STYLE=${MVK_CONFIG_VK_SEMAPHORE_SUPPORT_STYLE:-0}
TLG_PARTICLES=${TLG_PARTICLES:-shared}
case $TLG_PARTICLES in
    shared)
        export TLG_UNIFIED_MEMORY=${TLG_UNIFIED_MEMORY:-1}
        # Macs with 8 GB: Metal buffers are at most 4 GiB, so the zero-copy range is the game's GPU memory from
        # +1 GiB to its end (per-frame heap at 0x7048000000 and the large buffers up to +4.1 GiB); the first GiB goes through arenas.
        (( $(sysctl -n hw.memsize) <= 8 * 1073741824 )) && export TLG_UNIFIED_RANGE=${TLG_UNIFIED_RANGE:-0x7040000000:0xfbff0000}
        # The late particle read is what lets the game see its GPU particles (smoke, rain,
        # sparks). It lost the device in the burning building before 2026-10-31; with that day's
        # fixes: no hang in 240 s there, smoke/rain/neon back, bridge clean.
        export TLG_PARTICLE_LATE_READ=${TLG_PARTICLE_LATE_READ:-1}
        export TLG_PARTICLE_LIGHT_ONE_SUBMIT=${TLG_PARTICLE_LIGHT_ONE_SUBMIT:-1}
        # Tessellated indirect draws in flight (2 kept MoltenVK's scratch pool small); 8: +4 FPS.
        export TLG_MAC_TESS_IN_FLIGHT=${TLG_MAC_TESS_IN_FLIGHT:-8};;
    precise)
        export TLG_UNIFIED_MEMORY=${TLG_UNIFIED_MEMORY:-0}
        export TLG_READBACKS=${TLG_READBACKS:-2}
        export TLG_WRITE_MERGE=${TLG_WRITE_MERGE:-1}
        export TLG_NOWAIT_WRITES=${TLG_NOWAIT_WRITES:-43e1fb,43e23a,43e26e,43e280,43e286};;
    *)
        export TLG_UNIFIED_MEMORY=${TLG_UNIFIED_MEMORY:-0};;
esac
export TLG_READBACK_LINEAR=${TLG_READBACK_LINEAR:-1}
# Image readbacks copied on the GPU and applied when the CPU touches the pages (as the Windows
# launcher's default): the cannery's 512x512 RGBA16F image went back ~330 times a second, each copy
# draining the GPU, and the CPU never reads it. Interior 34 -> 43 FPS, cutscene 41 -> 50.
export TLG_DEFERRED_READBACK=${TLG_DEFERRED_READBACK:-1}
probe_args=("$out/boot-linked.bin" --content-profile "$out/content.bin" --patches "$out/patches.bin" --app0 "$game"
    --user "${TLG_USER_DIR:-$data/user}" --timeout "${TLG_TIMEOUT:-0}" ${isa_args[@]+"${isa_args[@]}"} "$@")
# The controller is read here, but the window belongs to the GPU process: inside a release ISS.app
# macOS takes this process for a background app, and Game Controller gives it no input without this.
export SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=${SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS:-1}
# SDL turns SIGTERM into a quit event that nothing in tlg-probe reads: the launcher's Stop did nothing.
export SDL_NO_SIGNAL_HANDLERS=${SDL_NO_SIGNAL_HANDLERS:-1}
# First-start shader compilation (vk_precompile.h): the job list from the player's game files, then
# the game compiles it behind a loading screen, in parallel. On a cold cache the bridge lost ~26 s to
# compiles on the render thread, frames up to 13 s; with this no frame over about a second
# (2026-11-01). TLG_PRECOMPILE=0: shaders compile in game.
if [[ ${TLG_PRECOMPILE:-1} != 0 && -z ${TLG_PRECOMPILE_JOBS:-} ]]; then
    jobs=${TLG_USER_DIR:-$data/user}/cache/shader-jobs.bin
    "$PYTHON" scripts/macos/prepare_shader_jobs.py "$game" "$jobs" && export TLG_PRECOMPILE_JOBS=$jobs
fi
# Experimental native Apple Silicon build (native/README.md; ISS_NATIVE=0: always Rosetta). The game's code is
# translated and compiled on this Mac from the player's own files, once, at the first start; then the game runs
# native. A failed build falls back to Rosetta. Cache: ~/Library/Caches/ISS-Native/<image + kit hash>.
native_host=${ISS_NATIVE_HOST:-out/native/iss-native}
[[ -z ${ISS_NATIVE_HOST:-} && -x ../../MacOS/iss-native ]] && native_host=../../MacOS/iss-native   # inside ISS.app
native_kit=${ISS_NATIVE_KIT:-out/native-kit}
native_default=1
if [[ ${ISS_NATIVE:-$native_default} != 0 && $(uname -m) == arm64 && -x $native_host && -f $native_kit/build_from_game.sh ]]; then
    # Settings that change the game's code (src/iss_perf_patches.h, applied before the lift): each set has its own
    # build. Only non-default values enter the key, so the default key stays as it was.
    perf_mode=${TLG_PERF_MODE:-}
    case $perf_mode in 1|low) perf_mode=low ;; 2|office) perf_mode=office ;; *) perf_mode= ;; esac
    perf_key="$perf_mode:${TLG_PARTICLE_LATE_READ:-1}:${TLG_PARTICLE_LIGHT_ONE_SUBMIT:-1}:${TLG_GUEST_USLEEP_SPIN_US:-}:${TLG_EXPOSURE_BUFFERS:-}"
case ${ISS_INSTALL_GATE_FIX:-} in all|1) perf_key="$perf_key:gate-all" ;; esac   # the old global black city patch changes code
    native_key=$( { shasum -a 256 "$out/boot-linked.bin" | cut -d' ' -f1
                    cat "$native_kit"/bin/* "$native_kit"/tables/* "$native_kit/build_from_game.sh" "$native_host" | shasum -a 256
                    if [[ $perf_key != ":1:1::" ]]; then echo "perf $perf_key"; fi; } |
                  shasum -a 256 | cut -c1-16)
    native_cache=$HOME/Library/Caches/ISS-Native/$native_key; mkdir -p "$native_cache"
    if [[ -f $native_cache/liblifted.dylib ]]; then
        echo "Native: running the native build ($native_cache)"
        touch "$native_cache"   # the launcher shows the newest build's state
        # Builds for other settings or older versions: keep the three last used (~75 MB each).
        ls -dt "$HOME/Library/Caches/ISS-Native"/*/ 2>/dev/null | tail -n +4 | while IFS= read -r old_build; do
            [[ -f $old_build/build.pid ]] || rm -rf -- "$old_build"; done
        export ISS_LIFTED=$native_cache/liblifted.dylib; unset TLG_GPU_PROCESS   # one native process
        export MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS=0 MVK_CONFIG_MAX_ACTIVE_METAL_COMMAND_BUFFERS_PER_QUEUE=512
        export MVK_CONFIG_PREFILL_METAL_COMMAND_BUFFERS=2 MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=0 MVK_CONFIG_LIVE_CHECK_ALL_RESOURCES=1
        export MVK_CONFIG_VK_SEMAPHORE_SUPPORT_STYLE=${MVK_CONFIG_VK_SEMAPHORE_SUPPORT_STYLE:-0} MVK_TLG_CONCURRENT_DISPATCH=1
        export TLG_ACB_QUEUE=${ISS_NATIVE_ACB_QUEUE:-0} TLG_FRAMES_COPY=${TLG_FRAMES_COPY:-0} TLG_PARTICLES_HALF_PAIR=${TLG_PARTICLES_HALF_PAIR:-1}
        export TLG_ACB_FRAME_SYNC=${TLG_ACB_FRAME_SYNC:-1} TLG_PARTICLE_JOIN=${TLG_PARTICLE_JOIN:-1}
        # The game's GPU memory shared with the GPU in one Vulkan buffer (5.3 GB); Macs with 8 GB allocate at most 4 GiB
        # in one piece: there from +1 GiB to the end (the large buffers reach +4.1 GiB), the first GiB through arenas.
        unified_range=0x8800000000:0x13bff0000
        (( $(sysctl -n hw.memsize) <= 8 * 1073741824 )) && unified_range=0x8840000000:0xfbff0000
        export TLG_UNIFIED_MEMORY=${ISS_NATIVE_UNIFIED:-1} TLG_UNIFIED_RANGE=${ISS_NATIVE_UNIFIED_RANGE:-$unified_range}
        export TLG_GUEST_GPU_BASE=0x8800000000
        exec "$native_host" "$out/boot-linked.bin" --app0 "$game" --user "${TLG_USER_DIR:-$data/user}" \
            --content-profile "$out/content.bin" --timeout "${TLG_TIMEOUT:-0}"
    fi
    # First start: build in the foreground (the launcher shows the progress); the game starts native when it is
    # done, or under Rosetta if the build failed (then once per new app/game version).
    if ! grep -q FAILED "$native_cache/build.log" 2>/dev/null; then
        perf=$(sysctl -n hw.perflevel0.physicalcpu 2>/dev/null || echo 4); jobs=$perf
        mem_gb=$(( $(sysctl -n hw.memsize) / 1073741824 )); (( mem_gb <= 16 && jobs > 4 )) && jobs=4; (( mem_gb <= 8 )) && jobs=2
        echo "Native: first start: building the native game for this Mac ($jobs jobs, a few minutes, once)"
        # A build left running by an older launcher (it stopped this script, not the build) would compete: end it.
        [[ -f $native_cache/build.pid ]] && kill -TERM -- "-$(cat "$native_cache/build.pid")" 2>/dev/null
        # A new log (its creation date is the launcher's start time for "time left"); the build in its own process
        # group (set -m), ended with this script when the launcher stops the game (benchmark timer, Stop, quit).
        rm -f "$native_cache/build.log"
        set -m
        abs() { [[ $1 == /* ]] && echo "$1" || echo "$PWD/$1"; }   # ISS_NATIVE_HOST / ISS_NATIVE_KIT may be absolute
        env HOST="$(abs "$native_host")" NATIVE="$(abs "$native_kit")" \
            bash "$native_kit/build_from_game.sh" "$out/boot-linked.bin" "$native_cache/work" "$jobs" > "$native_cache/build.log" 2>&1 &
        build_pid=$!
        set +m
        echo "$build_pid" > "$native_cache/build.pid"
        trap 'kill -TERM -- "-$build_pid" 2>/dev/null; rm -f "$native_cache/build.pid"; exit 143' TERM INT HUP
        wait "$build_pid"; build_status=$?
        trap - TERM INT HUP; rm -f "$native_cache/build.pid"
        if (( build_status == 0 )) && mv -f "$native_cache/work/liblifted.dylib" "$native_cache/liblifted.dylib"; then
            rm -rf "${native_cache:?}/work"
            echo "Native: build done"
            exec /bin/bash "$0" "$@"   # start again: now the native build runs
        fi
        echo "FAILED" >> "$native_cache/build.log"
        echo "Native: the native build failed ($native_cache/build.log): starting under Rosetta"
    fi
fi
exec "$probe" "${probe_args[@]}"
