# Code origin

This directory started as a copy of **[FelipePrado0/gow3_pc](https://github.com/FelipePrado0/gow3_pc)**
at commit `9a6d17cdb54109b88f9296c0643d6384b62a1aaf` (2026-10-12). That project is a fork of
Supermedo/bloodborne_pc, which derives from [deadinside28/bloodborne_pc](https://github.com/deadinside28/bloodborne_pc).
The video core in `gpu/shadps4/` comes from [shadPS4](https://github.com/shadps4-emu/shadPS4).

License: **GNU GPL v2 or later** (`LICENSE`). Third-party components keep their own licenses.

Changes for this game are made here and recorded in the git history. To bring in upstream fixes,
compare against the last synchronised commit.

**Synchronised with upstream** (core only, in `ps4_core`, branch `upstream/gow3-sync`) up to
`2a0eac6522d6e2e5b0fbfe25f49abd3dbe1a644b` (2026-10-13): TSC from the process clock, hidden cursor,
ISA rewriting for CPUs without MOVBE/BMI1/LZCNT, per-driver multisampling (black lines on RDNA2/Intel),
GPU debug options, frame capture, `--gamepad`/`--mount`, preparation diagnostics.
Left out: God of War III's patches, cheats, launcher, Steam shortcut and art (listed in
`ps4_core/docs/CHANGELOG.md`). The next comparison starts from `2a0eac6`.
