# xpps: index of the `.xpps` packages

Stage 1 of the shader compilation on first run. It reads the KCAP packages (`.xpps`) from the player's own game and writes everything the later stages need to a local SQLite database: shaders, Gnm headers, pass records, fetch shaders, effects, material instances, texture objects and meshes.

Python only, standard library (no numpy), the same on Windows and Linux. **No game data goes into git or leaves the machine:** the code only describes the structure, and the tests generate synthetic KCAP files.

*English summary at the end.*

## How to run

From `port/tools`:

```sh
python -m xpps.index build <folder with .xpps> <saida.sqlite> [--jobs N] [--full] [--verify-footers] [--nice]
python -m xpps.index stats <saida.sqlite>
python -m xpps.index sha   <saida.sqlite>
```

- `build` prints one `PROGRESS index <n> <total>` line per package to stdout (reused or read), for the launcher. Everything else goes to stderr.
- `--jobs`: parallel processes, each working on one package at a time (default: up to 4).
- **Incremental:** a package is read again only when its fingerprint changes (size + mtime + SHA-256 of the first and last 64 KiB). Packages that disappeared are removed from the index. `--full` ignores the previous index.
- The index is written to `<output>.tmp` and renamed at the end: if an error happens midway, the previous index stays valid.
- `--verify-footers` also searches for each `OrbShdr` by its signature and checks the start rule. This reads whole packages, so it is only for verification.
- `sha` prints the content hash, which does not depend on file ids, build time or the SQLite layout. Two scans of the same files give the same value (also stored in `meta.content_sha`).

Tests: `cd port && python3 -m unittest discover -s tests -p 'test_xpps_index.py'`. The test with the real game only runs if `game/CUSA00223/art/cache` exists (or `ISS_GAME` is set).

## How the reading works

The scan follows the package's **link tables** (`KNLI`) instead of guessing pointers: a field is only treated as a pointer when the loader relocates it. So it reads only the CPU structures and the start of the shaders, not the 22 GB of textures and vertices.

| Module | What it reads |
|---|---|
| `kcap.py` | header (0x98 B), sections, items (`type << 16 \| alignment`) and BSS (items past the end of the data) |
| `knli.py` | all `KNLI` tables (including several per package); relocations by type (0 CPU pointer, 2 V#, 3 GPU pointer, 4 GPU address in a register/T#); `CID` (local → class); `XLNK` (imports: 16 B hash → slot); export table (hash → offset) |
| `gnm.py` | `OrbShdr` footer; **code start = footer − 8·(code[1]+1) with code[0] = 0xBEEB03FF**; VS/PS/CS headers; InputUsageSlots (VS+0x28, PS+0x3C, CS+0x2C; 4 B `{usageType, apiSlot, startRegister, flags}`); `m_shaderSize`; fetch size up to `s_setpc_b64` |
| `scan.py` | the entities below, with the criteria described in the file itself |
| `index.py` | SQLite, incremental, import resolution, content hash, CLI |

**Pass record layout (0xB8 B):** +0x00 class hash, +0x20 start of the object (CID entry), +0x28 pass id, +0x30 fetch, +0x38 VS, +0x40 PS, +0x48/+0x50 IRO of VS/PS (0x138 B), +0x58 byte list, +0x68/+0x78/+0x88/+0x98 pairs `{stage, slot}`, +0xA8 u32 list.

## Index format (schema 2)

Offsets relative to the package data (`doff` of the KCAP). u64 values (hashes, classes) are stored as signed int64; 16 B hashes and raw structures are stored as BLOB.

| Table | Contents |
|---|---|
| `schema_version` | schema version (2: the same tables as 1, but with the split link tables read; a version 1 index is rebuilt in full) |
| `meta` | root, counts, time, `content_sha`, result of import resolution |
| `files` | `id, path` (with `/`), `size, mtime_ns, fp`, KCAP header and scan statistics (JSON) |
| `shader_occ` | one row per Gnm header: `hdr_off, code_off, size` (code + footer), `stage, hash, footer_off` |
| `shader_hdr` | header of each occurrence: `common`, `regs` (+0x10 up to the slots), `slots`, `semantics` |
| `shaders` | one row per hash (first occurrence in path order), `n_occ`, `n_variants`, `n_hdr_variants` |
| `passes` | `class_hash, cid_class, pass_id, vs, ps, vs_hdr, ps_hdr, fetch_off, fetch_size, iro_vs, iro_ps, list58, list68, list78, smp_pairs` (+0x88), `tex_pairs` (+0x98), `ids_a8` |
| `effects` | `passes_off, n_passes, nmat_tex` (+0x2C), `slot_map` (+0x68), lists +0x90/+0xA0/+0xB0, `smp_desc` (+0xC0), `tex_desc` (+0xD0), `matmap` (+0xE0), `matsmp` (+0xF0) |
| `matinst` | `kind` (`local`, `import`, `unlinked`), `name_hash` (+0x18), effect (`effect_file/off` or `effect_import`), `block_off`, `cb_vsharp`, `n_tex`, `tex_hashes`, `tex_list` |
| `textures` | `cid_class, hash` (+0x38), `tsharp` (32 B at +0x18), `fmtword` (+0x40) |
| `meshes` | `matinst_off` (or `matinst_import`), `n_vsharps`, `vsharps` |
| `imports`, `exports` | link tables between packages |
| `footer_check` | only with `--verify-footers`: footers found by signature and how many have exactly one start |

## Measured results (CUSA00223 1.07, 1,587 packages, 2026-10-16)

| Item | Measured | Expected / reference |
|---|---|---|
| Unique shaders | 10,374 (1,986 PS, 339 VS, 8,049 CS) | 10,374 (1,986 / 339 / 8,049) |
| Code starts | 314,869; `--verify-footers`: 314,869 footers, all with exactly one start | 314,869 |
| Pass records (VS and PS) | 138,900 (none with VS only) | 138,900 |
| Distinct (VS, PS) pairs | 2,195; all 879 pairs of the 1,381 graphics `.key` files in the reference cache are in the index | 2,195; 879/879 |
| Headers with more than one version per hash | 0 | 0 |
| Effects | 22,518 = all items of type 0xB (the effect is at item + 0x10) | 22,520 (not confirmed) |
| Material instances | 33,125 local + 65,320 imported (64,351 resolve to an effect, with the same number of textures); none unlinked since the `knli.py` fix (2026-10-16) | 141,180 = 33,110 + 108,070 (not confirmed) |
| Texture objects | 119,582, with 9,177 name hashes | 180,936 (wrong); signature 120,522 |
| Meshes | 210,244, all with a resolved effect (80,339 local + 129,905 imported) | 178,505 (not confirmed) |
| Time | 44 s with a cold page cache (SATA SSD), 14 s warm, 8 s with no changes | ≤ 120 s cold |
| Determinism | two full scans and one incremental: same `content_sha` | same |
| Resources | 4 processes, ~400 MB RSS combined; index of 296 MiB | RAM ≤ 1.5 GB |

Why the unconfirmed numbers differ:
- **Texture objects:** the old signature (byte 0xFF at T#+0x2b, image type) finds 940 extra objects. None of them has a relocation in the object's 0x48 bytes, and 933 lie inside GPU memory items (texture and vertex data), so they are false positives. The index requires a relocation of the T# address.
- **Material instances:** up to 2026-10-16 the reader missed link tables split across several items (see the fix in the stages 2-3 section) and 12,209 instances showed as `unlinked`. Today 969 imports resolve to something that is not an effect and keep an empty effect. The old 108,070 could not be recomputed.
- **Meshes:** 210,244 is the total with relocated V#s; the old count only considered chains with a resolved effect and only looked for imports in the first `KNLI` table.
- **Effects:** the structural count matches the 22,518 items of type 0xB; the 2 extra from the old count were not found.

## Stages 2 and 3: precompile jobs (v2, no capture)

`jobs.py` builds, only from the player's own game files (the `.xpps` and the `eboot.bin`), the jobs file that the port's precompiler reads (`ISSPJOB1`, format in `vk_precompile.h` and `jobfile.py`). Nothing is distributed and no capture is read. `jobs_eval.py` only measures the generator against development captures (`TLG_PRECOMPILE_CAPTURE`).

### Launcher interface (stable)

```sh
cd port/tools
python3 -m xpps.jobs build <pasta dos .xpps> <saida.jobs> [--index <indice.sqlite>] [--jobs N] [--nice] [--compute-wide]
```

- **Phases:** first the index (incremental: rebuilds only the packages that changed, about 8 s when nothing changed), then the jobs.
- **Index:** by default it goes to `<output without extension>.index.sqlite`, next to the output.
- **stdout:** only `PROGRESS index <n> <total>` lines (n = packages ready), then `PROGRESS jobs <n> <total>` lines (n = pass groups and compute shaders processed). `total` is fixed within each phase, and each phase ends with `n == total`.
- **stderr:** free-form log; the last line is a JSON object with the statistics.
- **Exit code:** 0 = success; 1 = error (folder without `.xpps`, read error, etc.); 2 = invalid usage. The output is written to `<output>.tmp` and renamed at the end, so an error leaves the previous output intact.
- **`eboot.bin`:** it is searched for in the `.xpps` folder and up to 4 folders above it (`<game>/CUSA00223/art/cache` → `<game>/CUSA00223/eboot.bin`). Without it the generator still runs, but without the classes or the engine resource names, and coverage drops.
- `--jobs` = processes in the index phase (default: up to 4); `--compute-wide` = more compute records.

The same interface is described in `~/decomp/iss_ref/agent_status/jobs_cli.txt`. `--eboot <file>` (optional) points to the `eboot.bin` when it is not above the `.xpps` folder.

| Module | What it does |
|---|---|
| `jobfile.py` | reads and writes the `ISSPJOB1` format |
| `signature.py` | `signature(registro)`: only what changes the `GraphicsPipelineKey` and the `StageSpecialization` (each field with the port's file:line) |
| `eboot.py` | reads the player's `eboot.bin`: CID class → type id, hashes stored as immediates in the code |
| `engine_tables.py` | engine rules and tables (numbers only), each with the function and line of `all.c` |
| `gcn_mem.py` | buffer accesses in GCN code (stride and write of a V#) |
| `jobs.py` | the generator and the `build` interface |
| `jobs_eval.py` | `rules`, `eval` (and `infer`, for v1 only) |

Tests (synthetic data: invented KCAP, ELF and headers): `cd port && python3 -m unittest discover -s tests -p 'test_xpps_*.py'`. Development measurement: `python -m xpps.jobs_eval eval <capture> <indice.sqlite> [--compute-wide]`. The development form (`python -m xpps.jobs <index> <output> [--tables tabelas.json]`) remains for comparison with v1.

### Where it comes from

Every table in `engine_tables.py` gives the function and the `all.c` line (1.07 decompilation) it came from, marked `EBOOT` (fact from the code), `HYPOTHESIS` (consistent with the code, not proven) or `MEASURED` (package format convention measured in the data). **Git only has numbers and enums:** formats, strides, masks, type ids and code addresses. Class and resource-name hashes are not included: `eboot.py` reads them from the player's `eboot.bin`, at the addresses of the instructions that load them (`movabs`, or `movabs` + `lea`).

| What | Source (FACT) | In the generator |
|---|---|---|
| Material pass class | package CID hash → engine sorted table → factory table (va 0xd04e28 + (id−0x3ef)·0x80) → vtable; +0x28 = setup, +0x30 = draw (FUN_014484d0 l.958113) | `eboot.Eboot.type_of_class`; type id per pass group |
| Render target sets | FUN_012ffeb0 (l.680686) with the flags of each target; format FUN_013008e0 (l.677970); default mask l.680967; G-buffer l.351036/351046; HDR l.351274/351276; shadows l.351304 and l.943294; main l.420415 | `RT_SETS` |
| Set of each class | buckets per class (FUN_011fecc0 l.434165 and neighbours) and what each bucket links (FUN_011901f0…FUN_01191100) | `class_sets` (G-buffer per MRT; part is HYPOTHESIS) |
| Blend and mask per class | virtuals +0x28: 0x3a1 FUN_011a3f60/FUN_011a4080 (l.358981, flags of the pass's +0xa8 list, FUN_01447370 l.957901), 0x3a6 l.359969, 0x396 l.915921, 0x39d/0x39e/0x39f l.437305/436200/435949, lights FUN_0119b930 l.355764, 0x3c0/0x3c1 table va 0x1ae34c0, 0x3f9 l.892144, 0x3fe l.893135, 0x3de l.393268 | `class_blends`, `flags_of` |
| Depth | format by set (Z32F, S8 when flag 0x4000000) | `RT_SETS` |
| Raster and VS | shadow zclip (FUN_01439ab0 l.943535), reflection user plane (FUN_013bfb90 l.841000), step rate (1,1) only via 0x3fe/0x3c1 (l.893924, l.1256315) and never zeroed | variants in `model_states` |
| Engine buffers by name | the shader declares the hash in the effect descriptor (+0xd0); FUN_01445ae0 finds the slot; globals FUN_0145dba0 l.973630-973690, bound by FUN_013f93e0 l.892737 (null without instance data); per object FUN_011a1770 l.358168, FUN_0143d480 l.946295; lights FUN_01446190 l.955339 | `ENGINE_BUFFERS` (hash address → stride, format, mtype, may be null) |
| Engine textures by name | FUN_014179e0 l.915719-915770 (fog volumes: 2D array BC6, 2D array BC1 sRGB, 1D array BC1 sRGB); FUN_0105bab0 (BC6 cube) | `ENGINE_TEXTURES` |
| Other engine textures | type from byte +8 of the descriptor (MEASURED: effect format convention; no conversion in the eboot) | `DESC_TYPE_TO_IMAGE` |
| Fetch | the V# of the mesh bound to the effect; a 1-component input beyond the mesh streams = instance index stream (format 0x4402 of FUN_0145f590 l.972017, HYPOTHESIS for the vertex table); otherwise a 32-bit float with the input's component count | `INSTANCE_STREAM_WITNESS`, `vertex_witness_by_size` |
| Compute | particles: FUN_013f47e0 l.886031 + FUN_013fab70 l.891700 (slots 4,0 4,1 4,2 4,5 4,6 4,7 0,1 0,2 0,3 0,4 0,11; see `COMPUTE_SLOTS`) | `compute_re` |

**Index fix (FACT):** the loader walks the chain of pieces of every link item, whatever its starting tag (FUN_0130fc00 → FUN_0130a310, l.695800/692853). In 54 packages (world blocks and `core_*`) the table is split into one item with `KNLI` and others starting with `KNLX`, `" DIC"`, `PYTO` or `PLPS`, and `knli.py` skipped these. With the fix, the 12,209 instances "linked by the game at run time" are ordinary imports (they resolve to effects in `core_common` and `core_seaport`), all 138,900 pass records have a class, and the 210,244 meshes have an effect. XLNK is `{16 B hash, u32 local, i32 sum}`.

### Measured (2026-10-16, no inferred tables)

Two development captures, used only as reference: `capture.bin` (150 s route in Seattle: 613 graphics and 413 distinct compute pipelines) and `play_capture.bin` (another session: 148 and 30). Coverage = capture signatures found among the generated ones; cost = records generated for the capture's pairs/programs ÷ records needed. v1 is measured with 5-fold cross-validation (the inferred tables never become the evaluated pair); v2 has nothing inferred, so there are no folds.

| | v1 `capture` | **v2 `capture`** | v1 `play` | **v2 `play`** |
|---|---|---|---|---|
| Graphics: coverage | 85.0% (521/613) | **92.0% (564/613)** | 75.0% (111/148) | **92.6% (137/148)** |
| Graphics: cost | 4.43× | **4.33×** | 5.81× | **6.06×** |
| Compute: coverage | 83.1% (343/413) | **88.1% (364/413)** | 90.0% (27/30) | **100% (30/30)** |
| Compute: cost | 1.18× | **1.18×** | 1.17× | **1.17×** |

Misses per part (one signature can be missing from more than one):

| Part | v1 `capture` | v2 `capture` | v1 `play` | v2 `play` |
|---|---|---|---|---|
| `rt` | 47 | 20 | 12 | 2 |
| `fetch` | 26 | 13 | 8 | 0 |
| `ps_res` | 22 | 11 | 11 | 5 |
| `vs_res` | 22 | 3 | 14 | 2 |
| `depth` | 10 | 12 | 3 | 4 |
| `raster` | 5 | 7 | 3 | 4 |
| `vs_rt` | 5 | 6 | 5 | 4 |
| `cs_res` | 70 | 49 | 3 | 0 |

- `--compute-wide` (`capture`): compute 92.3% at 1.94×.
- **Without `eboot.bin`:** graphics 7.5% (no classes or resource names); compute the same.
- **Whole game:** 22,634 records (9,148 graphics + 13,486 compute), 99 MB, 47 s with the index already built (a cold index takes 30 to 45 s more) and 368 MB RSS.

**Still missing (`capture`):**
- `rt` 20: engine passes whose draw code was not read (0x3d8, 0x3f4/0x3f5/0x3f7, 0x3fb/0x3fd/0x3ff, 0x3e6, 0x3b4) and blends of classes 0x3c0/0x3c1 chosen by a data resource (+0x4c);
- `fetch` 13: meshes whose numeric class of the first attribute is not among the 12 generated material variants;
- `depth`/`raster`/`vs_rt` (~25 in total, overlapping): state inherited from earlier draws (zclip and user plane outside the shadows, depth test of the engine passes);
- `ps_res`/`vs_res` 14: engine textures that are not the descriptor's type (two cubes chosen by data) and the VS slots 12-15 of the particles;
- `cs_res` 49: the 13 engine CS shaders (17 specializations, images and samplers bound by code) and the stride of s[0:3] for the particles (16/4: `--compute-wide`).

**Limits.**
- Each capture covers one game route; the real waste only shows up with the whole game.
- The signature is a Python model of the C++ code; the final test is in the game.
- Open hypotheses are marked in `engine_tables.py`: the bucket of some classes, the state of the engine passes (pass id 255) and the vertex table of the instance stream.

### v1 (with tables inferred from the capture, for comparison only)

`python -m xpps.jobs_eval infer` writes the INFERRED tables (`tables.json`, outside git) and `eval --tables tables.json --cv 5` measures with cross-validation. v1 used engine state and sharp profiles taken from other pairs of the same capture.

---

## English summary

`xpps` builds a local SQLite index of the game's KCAP packages for the first-run shader precompiler (stage 1). It follows the packages' relocation tables instead of guessing pointers, so it only reads CPU structures and shader heads. Stdlib only.

- Run from `port/tools`: `python -m xpps.index build <dir> <out.sqlite> [--jobs N]`; progress lines `PROGRESS index <n> <total>` on stdout. Incremental by fingerprint (size + mtime + SHA-256 of the first/last 64 KiB); `sha` prints a content hash that is stable across builds.
- Code start rule: start = footer − 8·(code[1]+1), code[0] = 0xBEEB03FF (the footer's length field is not the code size).
- Measured on the game: 10,374 unique shaders, 314,869 code starts, 138,900 pass records, 2,195 VS/PS pairs (879/879 of the reference cache), 22,518 effects, 119,582 texture objects, 210,244 meshes; 44 s cold, 14 s warm.
- Tests: `python3 -m unittest discover -s tests -p 'test_xpps_index.py'` (synthetic KCAP; the real-game test is skipped without the game folder).
- Stages 2-3 (`jobs.py`, `eboot.py`, `engine_tables.py`, `jobs_eval.py`, `signature.py`): job builder v2 from the player's own files only (the `.xpps` and `eboot.bin`), no capture. Launcher interface: `python -m xpps.jobs build <xpps dir> <out.jobs> [--index <sqlite>]` prints `PROGRESS index|jobs <n> <total>` and exits 0 on success. The engine model (render target sets, per-class blend/mask, engine buffers and textures by descriptor name hash, instance stream) comes from the 1.07 executable, every value with its all.c line; class and name hashes are read from the player's eboot at code addresses, so git only holds numbers. Measured with no inferred table: 92.0% of the graphics pipelines of a 150 s capture (4.3 records per needed one) and 92.6% of another session (6.1x); compute 88.1% and 100% (1.2x). Whole game: 22,634 records in 47 s. The link-table reader now follows tables split across several items (12,209 material instances were wrongly "unlinked").
