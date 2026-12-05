# Native Apple Silicon build (experimental)

The game's x86-64 code is translated to C and compiled for arm64 **on the player's Mac, from their own game files**.
Nothing derived from the game is in this repository: `tables/` holds addresses of the game's functions, hook sites
and switch tables (facts about one eboot.bin: update 1.07, identical for CUSA00004 and CUSA00223).

- `build_host.sh` (our side, CI): `iss-native`, the runtime + glue + GPU library link, without any game code.
- `make_kit.sh`: `Contents/Resources/native` of ISS.app: the lifter, prepatch, native_res_image, tables, a minimal
  libc header set (`sysinc/`) and LLVM (clang + ld64.lld from an official LLVM release).
- `build_from_game.sh` (player's Mac): boot-linked.bin -> `liblifted.dylib` (a bundle loaded by `iss-native` through
  `ISS_LIFTED`). No Xcode or SDK needed. About 2-7 minutes, once.
- `lifter/`: the static recompiler (x86-64 -> C), `include/lifted.h`: the shared part of its output for the glue.
