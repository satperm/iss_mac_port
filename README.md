# ISS — macOS port (Apple Silicon)

Play your own copy of the PS4 game ISS (CUSA00223 / CUSA00004, update 1.07) on an Apple Silicon Mac.
This repository contains **no game code or data**. It loads your own decrypted copy and runs it with a
PS4 runtime (`port/src`) and a Vulkan renderer (`port/gpu`, derived from shadPS4). The renderer draws
with Metal through a patched MoltenVK. On the first start, the game's x86-64 code is translated to
native Apple Silicon code **on your Mac, from your own game files**. Rosetta 2 is the fallback.

> **Status: fully playable (0.3.4).** The whole game can be played from start to finish: story,
> cutscenes (skippable), bosses, GPU particles, saves and controllers. Latest release:
> [Releases](https://github.com/satperm/iss_mac_port/releases).

This is a macOS fork of [iss_pc](https://github.com/HayatoG/iss_pc), the native PC port.

## Requirements

- An Apple Silicon Mac (M1 or later) with macOS 15 or later.
- 16 GB of memory recommended. The game uses 6–9 GB; 8 GB Macs work at a low render scale, for short sessions.
- Rosetta 2: `softwareupdate --install-rosetta --agree-to-license`.
- Your own, legally obtained, **decrypted** copy of the game, as a folder: base 1.00 merged with update 1.07
  (`eboot.bin`, `sce_sys/`, `sce_module/`, game data). No game files, keys or dumps are provided here, and
  none are accepted in issues.

## Install and play

1. Download `ISS-macOS-<version>.zip` from [Releases](https://github.com/satperm/iss_mac_port/releases),
   unzip it and move `ISS.app` to Applications.
2. The app is not notarised, so clear the download flag once:
   `xattr -dr com.apple.quarantine /Applications/ISS.app`
   (0.3.7 only: if it says "Permission denied" for two licence files, run it again with `sudo`.)
3. Open it. Under **Game folder**, click **Choose…** and select your game folder. Pick the languages,
   then click **Play**.

The first start of a new version takes a few minutes, with progress shown. It builds the native code
(about 2–3 minutes on Pro/Max chips, 7–8 on an M1 Air; kept in `~/Library/Caches/ISS-Native`). Then it
compiles the shaders (about 1 GB on disk). Later starts go straight to the game. Changing the
**Detail** setting builds the native code once more; the last three builds are kept.

Settings, saves and caches are in `~/Library/Application Support/ISS`. The launcher's **Saves…** window
backs saves up, restores them and starts a new game. A backup is also made before every start, and the
newest 10 are kept. Hold ⌥ while opening the app to show the launcher when it is set to start the game
directly.

## Settings

The launcher has presets for each kind of Mac. The main settings:

| Setting | What it does |
|---|---|
| Resolution | 1080p (default), 1440p or 4K, drawn natively. On a MacBook screen, 1080p looks nearly the same |
| Render scale | 100% down to 25%: draws a smaller picture and scales it up |
| Upscaler | Off, FSR 3 or MetalFX: temporal upscaling for render scales below 100% (MetalFX 67% at 4K ≈ 1440p native speed) |
| Detail / Shadow detail | Original (as on PS4), Lower, Lowest: the game's own lower settings, for slower Macs |
| Fire and smoke resolution | Full, Half (default), Quarter (for slower Macs) |
| Frame rate cap | Display (up to 120), 60 or 30. **Hold frame rate** lowers the draw distance when the game falls below the target |
| Window | Full screen (needed for macOS Game Mode) or windowed |
| Benchmark | 90 s at a fixed scene. The detailed version also says whether the GPU, the CPU or the cap limits your Mac |

In-game shortcuts: **⌘ ,** opens the port menu, **⌘ 0** shows the FPS counter, and **⌘ 8 / F8** takes a
screenshot (saved to `Desktop/ISS Screenshots`).

## DLSS 5 neural rendering (experimental)

The port can run NVIDIA's DLSS 5 neural-rendering network on Apple Silicon (through
[MLX-DLSS](https://github.com/iamwavecut/MLX-DLSS)) before MetalFX upscales the picture. It changes
lighting and materials toward a more photographic look. It is an experiment and costs a lot of FPS
(M3 Max, 50% render scale, about 80 FPS without it: Exact timing about 35–40 FPS, Async about 65), so it is
off by default.

**The network weights are not included and never will be.** They are NVIDIA's: you need your own copy
of `nvngx_dlssnr.dll` (version 310.9.16.0 or newer) and extract the weights on your Mac:

```sh
git clone https://github.com/iamwavecut/MLX-DLSS && cd MLX-DLSS/python
python3 -m venv .venv && .venv/bin/pip install -e .
.venv/bin/mlxdlss-weights all /path/to/nvngx_dlssnr.dll "$HOME/Library/Application Support/ISS/dlss5"
```

It has to be NVIDIA's original file (about 270 MB, the weights are inside it). Loader or "unlocker" DLLs
from DLSS mods are small wrappers without the weights: the extractor then stops with
`PE image has no RCDATA resource type`.

The folder must then hold `NeuralRendering-Small.dlssmodel` (and `NeuralRendering.dlssmodel`, the larger
network); the `.safetensors` files written next to them are not needed and can be deleted. In the launcher choose **Upscaler: MetalFX**, preferably **Render scale: 50%**, and turn on
**DLSS 5 neural rendering**. In game, **⌘ ,** opens its settings: style, strength, detail, the small or
large network, and timing (Async is the fastest).

## Controls

A PlayStation or Xbox controller is recommended. Keyboard and mouse also work:

| Input | PS4 | Input | PS4 |
|---|---|---|---|
| W A S D | Left stick | Mouse / arrow keys | Camera |
| Space | Cross | Left Shift | Circle |
| E | Square | Q | Triangle |
| 1 / 3 | L1 / R1 | Right / left mouse button (R / F) | L2 aim / R2 power |
| Z / C | L3 / R3 | Return | Options |
| I K J L | D-pad | Tab / Backspace | Touchpad left / right |

- **Skip a cutscene:** press Backspace, or hold the touchpad for a second.
- **Spray can:** hold T or G to turn the controller sideways, aim with the mouse or arrow keys, and press
  Y or wiggle the mouse to shake. Hold F to spray.
- **Remapping:** use the launcher's **Controls…** window. Up to three keys or mouse buttons can share a
  button. The choice is saved as `TLG_KEY_MAP` in `launch.conf`.

## Performance

Average FPS with the release app, frame rate unlocked, native build:

| Scene | M3 Max 1080p | M3 Max 1440p | M3 Max 4K | M3 Max 4K MetalFX 67% |
|---|---|---|---|---|
| Seattle | 122 | – | 54 | – |
| Bridge | 146 | – | 58 | – |
| Truck crash | 110 | 80 | 43 | 78 |
| Fire village (heaviest) | 95 | 67 | 37 | 66 |

The M5 Pro measured 0.3.0, the heaviest scene: 1080p at the 120 Hz cap, 1440p about 87, 4K about 47. On an
M1 Air 8 GB, the game holds 30 FPS at a 33–50% render scale.
**Recommended:** Pro/Max chips can use 1440p, or 4K with MetalFX 67%. Base M-series chips work best at
1080p with a 60 cap. Air and 8 GB Macs should use the Slowest preset with a 30 cap. Set Energy Mode to
High Power on a MacBook: otherwise long sessions lose 15–20%.

## Known issues

- macOS clocks the GPU down while the game is behind another app. Play in full screen.
- Shaders that the first-start list misses compile during play, with short stutters. They are remembered
  for the next session.
- On 16 GB Macs, close other large apps; 8 GB Macs are limited (see Performance).
- MoltenVK is deprecated by Khronos. The port keeps a patched 1.4.2. KosmicKrisp, its successor,
  needs about twice the GPU time here.

Report problems in [Issues](https://github.com/satperm/iss_mac_port/issues). Include your Mac model,
your macOS version, the scene and the session log (no game files). Session logs are in
`~/Library/Logs/ISS/` (`game.log` is the latest). After a crash, the launcher's **Crash Report…** window
zips the log and macOS's crash report.

## Build from source

You need Xcode (the full app: the build compiles a patched MoltenVK), arm64 [Homebrew](https://brew.sh)
and about 10 GB of disk space. The first build takes 30–60 minutes.

```sh
git clone https://github.com/satperm/iss_mac_port.git && cd iss_mac_port
bash port/scripts/macos/bootstrap_deps.sh                            # dependencies, once
python3 -m venv port/.venv && port/.venv/bin/pip install iced-x86    # once
cd port && bash build_macos.sh && cd ..                              # after every update
bash port/scripts/macos/make_app.sh                                  # ISS.app in the repo folder
```

`build_macos.sh --test` also runs the unit tests. To run without the app:
`cd port && TLG_GAME_DIR=/path/to/CUSA00223 bash run_macos.sh`.

The layout:
- `port/src`: the loader and PS4 runtime (C).
- `port/gpu`: the renderer (C++).
- `port/native`: the native translator.
- `port/launcher`: the Swift launcher.
- `port/scripts/macos`: build, packaging and test scripts.

`CLAUDE.md` is the engineering log. Unattended test runs use `port/scripts/macos/diag_run.sh`. Please
measure performance changes in a real scene.

## Credits and legal

- [iss_pc](https://github.com/HayatoG/iss_pc) by HayatoG and contributors: the native port this fork
  is based on.
- [shadPS4](https://github.com/shadps4-emu/shadPS4): the GPU core.
- [MoltenVK](https://github.com/KhronosGroup/MoltenVK): Vulkan on Metal.
- [bloodborne_mac_port](https://github.com/Wooloomooloo2/bloodborne_mac_port): techniques for running PS4 code on macOS.
- [MLX-DLSS](https://github.com/iamwavecut/MLX-DLSS) (Apache-2.0): the neural-rendering runtime behind the
  experimental DLSS 5 option. DLSS is a trademark of NVIDIA; NVIDIA's files are not part of this project.

This is an independent, non-commercial project. It is not affiliated with, endorsed or sponsored by
the game's publisher or developer, and all trademarks belong to their owners.
License: GPL-2.0-or-later (as iss_pc and shadPS4).
