# port/

Loader, PS4 runtime and renderer of the macOS port:

- `src/`: loader (`probe.c`) and the runtime that reimplements the PS4 libraries (`runtime_*.c`);
- `gpu/`: GPU translation to Vulkan (shadPS4 core, plus the in-game menu in `gpu/shim/`);
- `native/`: the native arm64 translator; `host/`: the native GPU process;
- `launcher/`: the Swift launcher; `scripts/`: game image preparation (`scripts/macos`: build and test).

Usage and status: the [main README](../README.md). Code origin and license (GPL-2.0-or-later):
[UPSTREAM.md](UPSTREAM.md) and [LICENSE](LICENSE).
