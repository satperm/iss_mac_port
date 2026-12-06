# ISS — macOS port (Apple Silicon)

Play your own copy of the PS4 game ISS (CUSA00223 / CUSA00004, update 1.07) on an Apple Silicon
Mac. This repository contains **no game code or data**: it loads the player's own decrypted copy
and runs it with a PS4 runtime (`port/src`) and a Vulkan renderer (`port/gpu`, derived from
shadPS4) on Metal through MoltenVK. Since 0.3.0 the game's x86-64 code is translated to native Apple
Silicon code **on your Mac, from your own game files**, on the first start (see [Native build](#native-build));
Rosetta 2 remains the fallback.

It is a macOS fork of [iss_pc](https://github.com/HayatoG/iss_pc), the native PC port.

> **Status: 0.3.0, the native build; work in progress.** The story can be played from the start with
> GPU particles (smoke, rain, sparks). The native build is tested on an M3 Max 36 GB, an M5 Pro 24 GB
> (1080p at the 120 Hz cap, 1440p about 87 FPS, 4K about 47 in the heaviest fire-and-smoke scene) and
> an M1 Air 8 GB (30 FPS at render scale 33-50%, short sessions only). See
> [Recommended settings by Mac](#recommended-settings-by-mac), [Expected performance](#expected-performance)
> and [Known issues](#known-issues).

## Contents

- [Requirements](#requirements)
- [Download](#download)
- [Getting the game files](#getting-the-game-files)
- [Build](#build)
- [Play](#play)
- [Settings and shortcuts](#settings-and-shortcuts)
- [Controls](#controls)
- [Expected performance](#expected-performance)
- [Status](#status)
- [Known issues](#known-issues)
- [Roadmap](#roadmap)
- [Troubleshooting and logs](#troubleshooting-and-logs)
- [For developers](#for-developers)
- [Credits](#credits) and [Legal](#legal)

## Requirements

- A Mac with Apple Silicon (M1 or later). Developed and measured on an M3 Max MacBook Pro.
- 16 GB of memory or more (the game uses about 6-9 GB).
- macOS 15 or later.
- Rosetta 2: `softwareupdate --install-rosetta --agree-to-license`.
- Xcode (from the App Store). The command line tools alone are not enough: the build compiles a
  patched MoltenVK.
- [Homebrew](https://brew.sh) (the default arm64 one).
- About 10 GB of free disk space for dependencies and builds, plus the game itself.

To build from source, which takes about 30-60 minutes the first time, you also need Xcode and
Homebrew. A downloaded app only needs Rosetta 2 and your game files: see [Download](#download).

## Download

If a release is available on the [Releases](https://github.com/satperm/iss_mac_port/releases) page:

1. Download `ISS-macOS-<version>.zip`, unzip it and move `ISS.app` to Applications.
2. The app is not notarised, so macOS blocks a downloaded copy. Clear the download flag once:
   `xattr -dr com.apple.quarantine /Applications/ISS.app`
3. Open it and continue at [Play](#play).

Settings, saves and caches are in `~/Library/Application Support/ISS`.

## Getting the game files

You need your own, legally obtained copy of the game, **decrypted**, as a folder: base game 1.00
merged with update 1.07. The folder looks like this:

```
CUSA00223/
  eboot.bin
  sce_sys/       (param.sfo, icon0.png, ...)
  sce_module/
  ...game data...
```

No game files, keys or dumps are provided here, and none are accepted in issues.

## Build

```sh
git clone https://github.com/satperm/iss_mac_port.git
cd iss_mac_port

# 1. Dependencies (once): x86-64 libraries and the patched MoltenVK, into port/deps
bash port/scripts/macos/bootstrap_deps.sh

# 2. Python environment for the run script (once)
python3 -m venv port/.venv && port/.venv/bin/pip install iced-x86

# 3. Loader, runtime and renderer (again after every update of the repository)
cd port && bash build_macos.sh && cd ..

# 4. The app: ISS.app in the repository folder (again after moving the folder)
bash port/scripts/macos/make_app.sh
```

`build_macos.sh --test` also runs the unit tests. Use the plain build for playing: the quick
`ISS_LTO=OFF` developer build is about 25% slower.

## Play

Open **ISS.app** (in the repository folder; you can drag it to the Dock). The first time:

1. Under **Game folder**, click **Choose…** and select your game folder.
2. Pick the **Text** and **Voices** languages, then **Play**.

### Native build

On the first start of a new version the launcher translates the game's code to native Apple Silicon code,
on your Mac and from your own game files (the app ships the translator and LLVM, no game code; Xcode is not
needed). It shows the progress and the time left: about 2-3 minutes on a Pro or Max chip, 7-8 minutes on an
M1 Air. The result (about 80 MB) is kept in `~/Library/Caches/ISS-Native`; later starts go straight to the
game. If the build fails, the game starts under Rosetta as before. **Quality** (Lower, Lowest) changes some of the
game's code, so the first start with a new Quality setting builds once more; the last three builds are kept, so
switching back is immediate. Shadow detail and the other settings need no new build.

The first start prepares the shaders once: about a minute with no window while it lists them from
your game files, then up to about two minutes on a "Compiling shaders" screen (measured on an M3 Max).
It needs about 1 GB of disk space and runs again when the game files, the port or macOS change, or when
macOS has dropped its own shader cache. Later starts skip it. Pipelines the game first builds while you
play are remembered (up to 32 MB) and compiled with the rest the next time it runs. The Metal shader
source MoltenVK makes from them is kept as well (about 100 MB more), so pipelines met while playing
build two to three times faster from the second session on. To skip it entirely, set `TLG_PRECOMPILE=0`; shaders then compile during play and stutter.

Without the app, from a Terminal:

```sh
cd port && TLG_GAME_DIR=/path/to/CUSA00223 bash run_macos.sh
```

### Saves

Saves live in `port/user/savedata` (in a downloaded app: `~/Library/Application Support/ISS/user/savedata`). The launcher's **Saves…** window backs them up (**Back Up
Now**), restores a backup and starts a new game (**Start New Game…**). A backup is also made
automatically before every start; the newest 10 are kept. Backups are in `out/save-backups` next to `user`.

## Settings and shortcuts

In game:

| Keys | What it does |
|---|---|
| ⌘ , | Port menu (graphics, LOD distance, controls) |
| ⌘ 0 | Show or hide the FPS counter |
| ⌘ 8, F8 or the PS button | Save a screenshot to `Desktop/ISS Screenshots` |
| ⌘ 9 | Show or hide Apple's Metal Performance HUD (hides the port's FPS counter) |

A PlayStation or Xbox controller is recommended; keyboard and mouse also work.

In the launcher:

| Setting | Options |
|---|---|
| Smoke and sparks | **Auto** (on, the default and the fastest), Off (no GPU particles, but slower on most Macs and it crashed on macOS 26), All particles (exactly as on the PS4, much slower) |
| Fire and smoke at half resolution | Off (default). On: fire and smoke drawn with a quarter of the pixels, 10-13% more FPS in fire scenes above 1080p (on in the Slower Mac and Slowest presets); slightly softer flames |
| Detail | Original (as on the PS4), Lower, Lowest (the game's own lower settings: particles, high-resolution textures, pedestrians; for slower Macs) |
| Frame rate cap | Display (the display's refresh rate, at most 120; default), 60, 30 (steadier on slower Macs) |
| Resolution | 1080p (default), 1440p or 4K: the game drawn natively at that size (M3 Max in the city: 1440p about 67 FPS, 4K about 42). Mostly for 1440p/4K external monitors: on a MacBook's screen 1080p looks nearly the same. Also `iss_native_output` in tlg.ini (2 = 1440p, 4 = 4K); the launcher's choice wins |
| Retina | The picture in the display's full pixels instead of half of them (TLG_HIGH_DPI). Always on with 1440p and 4K; optional at 1080p, a few % slower |
| Render scale | 100% (default) down to 50%: the game draws a smaller picture and scales it up; more FPS where the GPU is the limit, softer image. With Resolution 1440p or 4K it scales that output |
| Fast shader math | On (default) or off: lets Metal use its faster float arithmetic in the game's shaders; up to 9% more FPS in heavy scenes. Shaders compile again on the first start after a change |
| Upscaler | Off (default), FSR 3 or MetalFX: temporal upscaling in place of the game's anti-aliasing; with a render scale below 100% it rebuilds a sharp 1080p picture with the HUD at full size |
| Hold frame rate | Off (default), 30, 45 or 60: when the game runs slower than this, it draws less far and with fewer objects (the game's own dynamic quality levels) until the rate is back, and restores the detail when there is room |
| Frame pacing | Smooth (even frame times, default), 60 Hz steps |
| Window | Full screen (needed for macOS Game Mode) or windowed; fill 16:10 screens without black bars |
| Native GPU process | On by default: runs the renderer as a native Apple Silicon process. Turn it off to run everything under Rosetta |
| FPS counter | Off, Game (the port's counter), Metal HUD (Apple's Metal Performance HUD); one at a time |
| Benchmark (button) | 90 s at the truck crash, standing still, with the settings above; shows the result, saves it in `~/Library/Logs/ISS/Benchmarks` and can open a filled-in GitHub issue to compare Macs |
| Detailed benchmark (button) | The same scene twice (about 3 minutes): with the settings above, then at half the render size. Says whether the graphics chip, the processor or the frame rate cap limits your Mac (with memory and heat) and saves `report.json` and `summary.txt` in `~/Library/Logs/ISS/Benchmarks`. Also `open /Applications/ISS.app --args --detailed-benchmark` |

Hold ⌥ (Option) while opening the app to show the launcher window when it is set to start the game
directly.

The port menu's **LOD distance** below 1.0x trades distant detail for speed (0.5x: about +8% on open
outdoor views).

## Controls

A PlayStation or Xbox controller is recommended; the keyboard and mouse also work, with or without a controller.

| Input | PS4 button |
|---|---|
| W A S D | Left stick |
| Arrow keys | Right stick |
| Mouse movement | Camera (the game takes the mouse while it has focus; Esc gives it back, a click takes it again) |
| Space | Cross |
| Left Shift | Circle |
| E | Square |
| Q | Triangle |
| 1 / 3 | L1 / R1 |
| R or right mouse button | L2 (aim) |
| F or left mouse button | R2 (use the power) |
| Z | L3 |
| C or middle mouse button | R3 |
| Return | Options |
| I / K / J / L | D-pad up / down / left / right |
| Tab / Backspace | Touchpad click, left side (photo mode) / right side (pause menu) |

**Spray can without a gamepad.** Hold T or G to hold the controller sideways. Move the arrow keys or the mouse to aim. Press Y, or wiggle the mouse or spin the wheel, to shake the can. Hold F or the left mouse button to spray.

**Touchpad.** Tab and Backspace click the left and right side of the touchpad. To swipe (for example Open Door), hold Tab and press an arrow key, or hold Left Ctrl (or Mouse X1) and drag with the mouse.

**Remapping.** The launcher's **Controls…** window lists the buttons above. Click a key, then press the new key or mouse button (Esc cancels); **Clear** leaves a button without keys, **Default** restores one button and **Reset All** restores everything. A button you change loses its default keys, and up to three keys or mouse inputs can share one button. A warning mark shows a key that is used twice. Mouse buttons (Left, Middle, Right, X1, X2) and the wheel can be bound too. Cmd and Esc cannot. Movement (WASD), the camera keys (arrow keys), the spray-can keys (T, G, Y) and the touchpad swipe key (default: the left touchpad click's key, Tab) are remappable the same way, in the second block of the window; only the mouse camera, Left Ctrl / Mouse X1 (touchpad mouse mode) and Esc stay fixed.

The launcher saves the choice as `TLG_KEY_MAP` in `launch.conf` (only the buttons you changed, for example `cross=Left Ctrl,r2=Mouse X1|F`; the names `move_up`, `move_down`, `move_left`, `move_right`, `look_up`, `look_down`, `look_left`, `look_right`, `can_left`, `can_right`, `can_shake` and `swipe` take the same values; no line when everything is default). It can also be set by hand, in the launcher's environment or in `tlg.ini` as `key_map=`; the environment variable wins.

## Expected performance

Measured on a **MacBook Pro with M3 Max**, macOS 27, default settings, release 0.1.20 (2026-11-26/27).
Each value is the median of a 60-90 s run after loading (uncapped).

| Scene | FPS |
|---|---|
| Truck crash in the forest (fire, smoke, sparks; the launcher's **Benchmark**), standing, 1080p | 88 (0.1.11: 76, 0.1.3: 36) |
| First Seattle street after the bridge, standing, 1080p | 86 (0.1.11: 72) |
| Seattle, camera turning at a constant speed, 1080p | 89-91 |
| Bridge after the car crash (rain, smoke), standing, 1080p | 112 (0.1.11: 99) |
| Bridge, 4K native | 50 |
| Burning village, 4K native | 31 |
| Frame rate cap 30 | exactly 30 |

At 1080p an M3 Max is limited by the processor (the thread that records the draws), at 4K by the graphics
chip. Players' benchmarks so far: M1 Max 64 GB (0.1.17, quality Lowest, render scale 50% with MetalFX, cap 30):
30 FPS; M5 24 GB (0.1.19, render scale 100% with MetalFX, display cap): 59 FPS at a 60 Hz cap.

### Recommended settings by Mac

From the launcher's Detailed benchmark (truck crash, standing) with the native build 0.3.0 test 8,
one setting changed at a time (issues [#188-#199](https://github.com/satperm/iss_mac_port/issues?q=label%3Abenchmark)).

**MacBook Air M1, 8 GB** (the minimum; playable only at low resolution, short sessions):

| Setting | Value |
|---|---|
| Quality | Lowest |
| Shadow detail | Lowest |
| FPS cap | 30 |
| Output | 1080p |
| Render scale | **33%** (50% also holds 30 FPS but leaves the GPU 86% busy, no headroom for heavier scenes) |
| Upscaler | **Off** (MetalFX costs more than it saves on an M1) |

Render scale on the M1 Air: 33% and 50% → 30 FPS (cap), 67% → 22, 75% → 14.5, 85% → 14, 100% → 12.5.
The game uses about 6 GB of the 8 GB: macOS reports memory pressure and swaps 1.5-2 GB, and the fanless
Air warms up after 15-20 minutes, so long sessions get slower. Close other apps (browsers especially) first.

**MacBook Pro M5 Pro, 24 GB** (quality Original, shadows Full, display cap 120 Hz): 1080p → 120 FPS (cap,
GPU 88% busy), 1440p → 87, 4K → 47.

**MetalFX only helps with a render scale below 100%.** At 100% it renders the full frame and then adds
its own pass (M5 Pro, 4K: 47 FPS without, 39 with). For 4K on a Pro chip try 50-67% with MetalFX.

**Long sessions on a MacBook Pro: set Energy Mode to High Power.** In the default Automatic mode
macOS lowers the CPU clocks after about 3-4 minutes of play, and the frame rate settles 15-20%
lower (M3 Max, 9 minutes standing: bridge 101 -> 83 FPS, truck crash 75 -> 61). With **System
Settings -> Battery -> Energy Mode -> High Power** (on power adapter; Macs that offer it, such as
the 14"/16" MacBook Pro with a Max or Pro chip) both held for the whole 9 minutes: bridge 102,
truck crash 75. The fans run louder. The launcher shows a hint when this mode is not on.

What changes it:

- **Fast shader math** (on by default since 0.1.14): burning village 63.7 -> 69.7 FPS, truck crash 74.7 -> 77.1, bridge 98.8 -> 102.5
  on an M3 Max; no visible difference in our screenshots.
- **Hold frame rate**: the largest lever in heavy scenes. In the burning village the game's quality
  level 8 gives 78 FPS and level 12 gives 85 against 63, with visibly sparser trees, grass and fires.
- **Upscaler: MetalFX** with **Render scale** 67%: burning village 63 -> 72 FPS. It costs about 1 ms a
  frame, so calm scenes on a fast Mac get slower with it (bridge 99.6 -> 90.6 at 75%).
- **Render scale** below 100%: about +11% at 67% on an M3 Max, more on Macs with smaller GPUs.
- **Smoke and sparks: Off**: faster in effect-heavy scenes, but powers show no smoke and there is no
  rain.
- **LOD distance 0.5x** (port menu): about +8% outdoors.
- **Detail: Lower / Lowest**: lighter particles, textures and crowds.
- Memory in game: about 6-8 GB.

Other Macs have not been measured yet. Run the launcher's **Detailed benchmark** (or **Benchmark**) and
press "Share on GitHub" to add yours.

## Status

- The game runs from the first cutscene; saving and loading work. Played from a new game to the first
  missions in Seattle (about 70 minutes) on an M3 Max without a crash. Later parts are untested.
- GPU particles: smoke powers, rain, neon, sparks and fire.
- Text and voice languages; controller (USB-C DualSense tested), keyboard and mouse.
- Launcher with save manager, crash reports and session logs.
- Native GPU process (arm64) on by default.
- First start compiles the shaders behind a loading screen (about 2 minutes on an M3 Max).
- Screenshots at any time: ⌘ 8, F8 or the PS button.

Fixed recently:

- **0.1.14: more FPS in heavy scenes and new options.** Fast shader math is on by default (burning
  village 63.7 -> 69.7 FPS, a chase 79.2 -> 85.5 on an M3 Max; the shaders compile again on the first
  start). New in the launcher: **Upscaler** (FSR 3 or MetalFX with a render scale below 100%), **Hold
  frame rate** (the game lowers its draw distance and detail to keep 30, 45 or 60) and a **Controls…**
  window with remappable keys, including the spray can and the touchpad swipe without a gamepad.
- **The 60 FPS cap no longer costs frame rate in heavy scenes** (0.1.13). With a cap, scenes that could
  not reach 60 (fire, cutscenes) ran up to 8% below what they reach uncapped: the GPU keep-alive of 0.1.11
  started between frames and took GPU time from the game. It now stays off whenever a frame rate cap is
  set (burning village at a 60 cap: 51.5 -> 56 FPS; Seattle holds 60).
- **Less CPU work per draw** (0.1.12): the particles' compute dispatches no longer enter the
  graphics queue's barrier tracking, and the GPU command thread no longer wakes thousands of times
  a frame while it waits (30-50% less CPU on that thread). Same FPS on an M3 Max, less heat and
  more headroom on Macs with fewer cores.
- **Launcher: Energy Mode hint** (0.1.12): on a power adapter in Automatic mode it suggests High
  Power for long sessions; with Low Power Mode on it says the game runs much slower.
- **The frame rate no longer sinks during a session** (0.1.11; a regression of 0.1.10). A helper
  thread asked MoltenVK to wait for the GPU about 4,000 times a second, and every wait left a
  listener behind inside Metal: after 10 minutes in Seattle the frame rate had gone from about 74
  to 62. The thread polls now (74 -> 70.5 after 8.5 minutes).
- **The frame rate no longer halves after ~40 s in some scenes** (0.1.11). Where the game is
  limited by the CPU side, the GPU was about 94% busy, and macOS clocked it down to its slowest
  state and left it there (Seattle 72 -> 33 FPS standing still). The GPU process now fills the
  short gaps with a tiny compute job, only while needed. `TLG_GPU_KEEPALIVE=0` turns it off.
- **Faster everywhere** (0.1.11): MoltenVK encodes Metal commands as they are recorded instead of
  after each submission, the particle chain no longer restarts a GPU encoder at each of its ~28
  fences a frame, and a 2 MiB image is copied off the GPU once a frame instead of ~11 times.
  Truck crash 70 -> 76 FPS, bridge 87 -> 99, Seattle 63 -> 72 (M3 Max), same picture.
- **Launcher: Shadow detail** (0.1.11; Advanced > Quality: Full / Lower / Lowest, default Full).
  Fewer sun-shadow cascades: about half the draws at Lowest in open sunlit scenes (truck crash
  73 -> 80 FPS); no effect at night or in the city.
- **No more GPU hang with a 30 or 45 FPS cap** (0.1.10, issue #11). With the cap, a particle shader
  could walk a 43,000-node tree for every vertex until Metal stopped the GPU (seen in the burning
  building). Its loops are now capped at 1,024 steps: same picture, same FPS, no hang in 240 s.
- **Faster where the GPU is busy** (0.1.10): render passes stay open across read-only barriers, and
  the gbuffer decals read their target through framebuffer fetch (a small MoltenVK patch) instead of
  ending the pass: Seattle 53 -> 60 FPS, bridge 78 -> 87 (M3 Max), same picture.
- **Less CPU waiting per frame** (0.1.10): draw preparation runs on the performance cores and no longer
  waits on a lock, command buffers are reset off the recording thread, and a 2 MiB image is no longer
  copied back ~10 times a frame: truck crash 65 -> 69 FPS.
- **Render passes without targets no longer cover a 16384x16384 area** (0.1.9). The game draws some
  passes with no colour or depth target; they kept the largest possible render area, which Apple's
  tile-based GPUs pay for in full. Bounded by the scissors now: truck crash 48 -> 62 FPS, bridge
  67 -> 75 standing and 53 -> 63 turning the camera, Seattle 47 -> 51 (M3 Max), same picture.
- **More CPU work per draw removed** (0.1.8): the game's graphics fences leave in batches, the renderer
  checks mapped memory without a lock, and the patched MoltenVK reuses its descriptor storage. Truck
  crash 47 -> 49 FPS, bridge 66 -> 68 (M3 Max), same picture.
- **Launcher: performance preset** (Advanced > Quality): Default, Slower Mac (lower detail, 30 FPS, 67%
  render scale), Slowest (lowest detail, 30 FPS, 50%, no smoke and sparks). A starting point for
  M1/M2-class Macs: an M1 Pro measured 21 FPS at the truck crash with the defaults.
- **Less CPU work per draw** (0.1.7): the game keeps one frame at the GPU and waits for it before sending
  the next, so the time the port spends translating each draw is frame time. One per-draw loop over
  1,664 register flags is gone: truck crash 43 -> 47 FPS (M3 Max), same picture.
- **The game's particle work runs on its own GPU queue** (0.1.6): its results no longer wait behind
  the frame's graphics (about 10 ms -> 2.4 ms on the bridge). Bridge 60 -> 65 FPS standing, 49 -> 53
  turning the camera; the truck crash stays at 45. `TLG_ACB_QUEUE=0` turns it off (as 0.1.5).
- **Benchmark in the launcher**: 90 s at the truck crash (fire, smoke, sparks), standing still, with your
  settings; your saves are not touched. The result is shown, saved in `~/Library/Logs/ISS/Benchmarks`,
  and "Share on GitHub" opens a filled-in issue (label `benchmark`) to compare Macs.
- **Metal Performance HUD works** (launcher: FPS counter -> Metal HUD). The GPU process ran its window
  loop as one main-queue block that never returned, so the HUD never attached; the loop now yields the
  main queue every pass. One counter at a time: the game's or the HUD.
- **Launcher: frame rate cap (Display / 60 / 30) and render scale (100% to 50%)** for slower Macs. 30 FPS
  is steadier than an uneven 35-50; the render scale draws the game at a part of 1080p and scales it up
  (`TLG_FPS_LIMIT`, `TLG_RENDER_SCALE`).
- **Smoke and fire are complete and steady, and heavy scenes run faster** (truck crash, M3 Max: 36 -> 45
  FPS). The game runs its GPU particles as ~95 small compute jobs in a row on a compute queue, with no
  sync between them, as the PS4 allows; they now overlap on the GPU instead of running one after
  another (MoltenVK patch for concurrent compute encoders), and the particle system's fences report
  when the GPU is really done, so no smoke system goes missing. On the bridge 69 -> 59 FPS (the correct
  smoke there is more work). `TLG_UNIFIED_COMPUTE_FENCES=0` brings back the old smoke,
  `TLG_ACB_UNORDERED=0` / `MVK_TLG_CONCURRENT_DISPATCH=0` the serial compute queue.
- **Headlight and lamp glare no longer shows through walls** or from far away. The game asks the GPU how
  much of each light is visible; every light is now answered "hidden" through the ordered path, so the
  glare sprites stay off behind objects. Same FPS on the bridge (`TLG_OCCLUSION_MODE=4` restores the
  counted queries).
- **About 3% more FPS on the bridge** (M3 Max, 65.5 -> 67.5 on average, steadier lows). A stencil test
  that writes nothing keeps the depth buffer read-only, so it no longer changes layout, ending the render
  pass, each time the game samples it (`TLG_STENCIL_RO=0` restores the old behaviour).
- **Smoke no longer flickers** (fires, chimneys, the intro text). The game sorts its smoke particles on
  the GPU in steps that rely on the PS4's 64 lanes running in lockstep; Apple GPUs run 32 at a time, so
  the steps raced and particles were duplicated or dropped every frame. Compute shaders now get a
  barrier there (`TLG_WAVE_MEM_BARRIERS`, from the analysis in
  [iss_pc #557](https://github.com/HayatoG/iss_pc/issues/557) on NVIDIA, which also has 32 lanes).
- Black rounded squares in the sky and in smoke (NaN pixels spread by the game's blur passes).
- Frames where the scenery vanished into fog during camera turns (a depth fast-clear bug).
- The start-up crash right after the splash screen (a MoltenVK drawable race,
  [MoltenVK #2791](https://github.com/KhronosGroup/MoltenVK/issues/2791); the build uses a patched
  MoltenVK).
- A freeze at the intro video.
- Particle draws are no longer emulated through tessellation (+20-50% in particle scenes).

## Known issues

- **Frame rate is not a steady 60 everywhere.** The bridge is about 99 standing; the truck crash 76;
  Seattle about 72 standing, lower while moving. All three are limited by the GPU now (1080p, M3 Max);
  about half of each frame is the game's own code under Rosetta. Long sessions lose 15-20% after
  3-4 minutes unless Energy Mode is High Power (see Expected performance). Busy streets with thousands of objects are limited by the CPU work per draw
  (about 25-30 FPS where the game draws ~7,500 objects a frame). Drops seen while playing on the
  bridge are not explained yet.
- **The frame rate can halve while the game is not the front app** (seen 49 -> 28 FPS): macOS clocks the
  GPU down for a window behind another app and does not clock it back up. Play in full screen from
  the app (Game Mode); `port/tools/gpu_probes/gpu_pstate.c` shows the GPU's performance state.
- **No lens glare at all.** To stop headlight and lamp glare showing through walls, every light is
  reported hidden, so the glare sprites never draw, also where the light is in plain view
  (`TLG_OCCLUSION_MODE=4`: counted queries, glare back, but through walls too).
- **No temporal upscaling.** FSR 3 / MetalFX flicker and ghost here: the game's jitter and camera motion
  are not wired to the upscaler yet (the game-side hooks exist but are off). The render scale is a
  plain resize.
- **The port menu's frame rate limit has no effect** with Smooth frame pacing (the default); use the
  launcher's Frame rate cap.
- **Not checked against PS4 yet:** bright points on the black D.U.P. walls in Seattle and hard-edged
  black boxes behind some HUD icons. They may be the game's own look. The glitchy columns before
  the tunnel to Seattle are the game's own effect, the PS4 version has them too.
- **Only one Mac tested** (M3 Max). The PS button screenshot is unconfirmed.
- The controller keeps reaching the game while another app is in front.
- Cutscenes and movies cannot be skipped so far.
- **Shaders the first-start list misses** still compile during play, with short stutters. The first
  Benchmark after an update can be lower for the same reason: run it twice.
- **Memory**: 6-8 GB in game; on 16 GB Macs close other large apps.
- Some HUD elements (for example the current objective text) may be missing at times.
- MoltenVK, the Vulkan-on-Metal layer the port uses, is deprecated by Khronos; the port keeps a patched
  MoltenVK 1.4.2. Its successor KosmicKrisp (Mesa 26.2.5, native) reaches gameplay here but needs about
  twice the GPU time (bridge 36 vs 69 FPS), so it is not used.

Please report problems in [Issues](https://github.com/satperm/iss_mac_port/issues) with your Mac
model, macOS version, the scene and the session log (see below). No game files, please.

## Roadmap

Near term:

1. **CPU work per draw** in busy streets (profile where the game draws ~7,500 objects a frame).
2. **Fewer GPU submissions a frame** (each leaves the GPU idle for a moment).
3. **Automatic updates** in the launcher (as bloodborne_mac_port).
4. **HUD**: find the missing objective text.

Later:

5. **Temporal upscaling** (FSR 3, MetalFX) through the game's own jitter and camera (hooks from iss_pc),
   useful for slower Macs and for sharper images above 1080p.
6. A native Metal renderer, only if profiling shows the Vulkan layer is still the bottleneck.

## Troubleshooting and logs

- **Session logs**: `~/Library/Logs/ISS/` (`game.log` is the latest). After a crash the launcher's
  **Crash Report…** window can collect the log and macOS's crash report into a zip for an issue.
- **The game crashed at start**: open it again. The launcher also retries a known start-up crash
  automatically.
- **Black screen, broken picture or very slow after an update**: rebuild (`cd port && bash
  build_macos.sh`). If shaders still misbehave, delete the `cache` and `shader` folders in
  `port/user`.
- **"The game needs Rosetta 2"**: install it with the command in [Requirements](#requirements).

## For developers

- Layout: `port/src` (loader and PS4 runtime, C), `port/gpu` (renderer, C++, shadPS4-derived),
  `port/launcher` (Swift launcher), `port/scripts/macos` (build, packaging and diagnostic scripts).
- `CLAUDE.md` is the running engineering log: what was tried, measured and fixed, and why.
- Unattended test runs with scripted controller input, frame dumps and an FPS/memory report:
  `port/scripts/macos/diag_run.sh` (see its header). Renderer diagnostics are switched on by `TLG_*`
  environment variables documented next to their code.
- Pull requests are welcome; please measure performance changes in a real scene.

## Credits

- [iss_pc](https://github.com/HayatoG/iss_pc) by HayatoG and contributors: the native port this
  fork is based on.
- [shadPS4](https://github.com/shadps4-emu/shadPS4): the GPU core the renderer derives from.
- [MoltenVK](https://github.com/KhronosGroup/MoltenVK): Vulkan on Metal.
- [bloodborne_mac_port](https://github.com/Wooloomooloo2/bloodborne_mac_port): techniques for running
  PS4 code on macOS.

## Legal

This is an independent, non-commercial project. It is not affiliated with, endorsed or sponsored by
the game's publisher or developer. All trademarks belong to their owners. You need your own legally
obtained copy of the game.

License: GPL-2.0-or-later (as iss_pc and shadPS4).
