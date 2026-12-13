# Kajo Amiga — Disk Mastering & Asset Composition Design Note

**Status:** Planned — Design Note (not yet implemented)  
**Related Spec:** [`docs/spec_kajo_amiga.md`](spec_kajo_amiga.md) · **Roadmap:** [`ROADMAP.md`](../ROADMAP.md) §3.10

---

## 1. Motivation & Separation of Concerns

Today [`src/amiga/amiga_project.h`](../src/amiga/amiga_project.h) keeps `[[target]]` intentionally focused on compiling and linking **one** code artifact per target (`exe_dh0`, `exe_adf`, or `flat_bin`). Cramming multi-part asset trees, crunchers, or custom trackdisk layouts directly into `[[target]]` conflates building code with assembling release media.

Mastering therefore sits **above** targets as a separate composition stage in `kajo-amiga.toml`:

```
  [[asset]]  (optional host -> Amiga converters / crunchers, mtime-cached)
       \
        +---> [[disk]]  (composes built targets + assets + static files -> .adf or DH0: tree)
       /
  [[target]] (code builds: bootblock.bin, loader.bin, part1.bin, game.exe, ...)
```

### Existing Low-Level Foundations (Already in Tree)
The in-process disk writer [`src/amiga/amiga_adf.h`](../src/amiga/amiga_adf.h) / [`src/amiga/amiga_adf.c`](../src/amiga/amiga_adf.c) already provides:
- `amiga_adf_create_dos()`: creates DD (`80 × 2 × 11`) or HD (`80 × 2 × 22`) ADF images via ADFlib with OFS or FFS (`ADF_DOSFS_FFS` / `ADF_DOSFS_INTL`), recursive directory creation (`ensure_guest_dirs_and_cd()`), and default or custom 1024-byte bootblock installation.
- `amiga_adf_list_files()`: enumerates files and directories inside an ADF image.
- `amiga_adf_create_raw()` & `amiga_adf_bootblock_checksum()`: writes a raw DD 901,120-byte ADF with `'DOS\0'` signature and Motorola 68000 bootblock ones-complement checksum at offset 4, plus payload starting at offset 1024.

Mastering adds the declarative manifest schema, build-graph orchestration (`src/amiga/amiga_master.c`, pure GTK-free), TOC generation, multi-part debug symbol bookkeeping, and Setup UI integration on top of those primitives.

### Workflow Ergonomics
- Selecting a **`[[target]]`** in the IDE header builds and runs only that single target for fast edit/test iteration.
- Selecting a **`[[disk]]`** resolves and builds all referenced `[[target]]` and `[[asset]]` dependencies first, packs the disk image(s) or `DH0:` directory tree, and boots Amiberry with `-0` (through `-3` for multi-disk) or `-m DH0:`.

---

## 2. Scenario 1: OS-Friendly DOS Disk (`kind = "dos_adf"` / `"dos_dir"`)

Intended for AmigaDOS games, utilities, and OS-friendly demos that ship an executable together with `s/startup-sequence`, `libs/`, `c/`, graphics, modules, and level folders:

```toml
[[disk]]
name = "mygame_disk1"
kind = "dos_adf"                 # "dos_adf" (OFS/FFS .adf) or "dos_dir" (host DH0: tree)
volume = "MYGAME1"
fs = "ofs"                       # "ofs" (Kickstart 1.3 boot-safe) | "ffs"
density = "dd"                   # "dd" (880 KB) | "hd" (1.76 MB)
bootable = true                  # standard DOS bootblock, or bootblock = "target:myboot"
startup_sequence = """
c:SetPatch >NIL:
DF0:mygame.exe
"""

# Explicit file and directory mappings into the AmigaDOS filesystem:
files = [
  { src = "target:mygame",         dst = "mygame.exe" },
  { src = "asset:title_bpl",       dst = "data/title.bpl" },
  { src = "dir:assets/levels",     dst = "levels" },           # recursive host directory copy
  { src = "dir:sys/libs",          dst = "libs" },
  { src = "file:assets/tune.mod",  dst = "music/tune.mod" },
]
```

### Design Properties
- **Same manifest for `DH0:` and `.adf`**: Flipping `kind` between `"dos_dir"` (instant host directory mount via `-m DH0:...`) and `"dos_adf"` (in-process ADFlib image mounted via `-0 ...`) requires zero changes to `files` or guest relative paths.
- **Explicit `ofs` vs `ffs` selection**: Kickstart 1.3 cannot boot `FFS` floppies directly without an external handler/custom bootblock, whereas `OFS` stores 488 payload bytes per 512-byte data block (~837 KB usable on DD). Choosing `fs` explicitly avoids silent boot failures or unexpected space surprises.
- **Pre-launch capacity validation**: Mastering checks total bytes + AmigaDOS block/header overhead before packaging and fails with a diagnostic naming the overflowing entry instead of truncating on disk.

---

## 3. Scenario 2: Trackloader Demo Disk (`kind = "trackdisk_adf"`)

Intended for bare-metal demos and trackloaders with a custom 1 KB bootblock, stage-2 loader, flat binary parts (`flat_bin` targets), and raw or crunched assets packed onto standard DD tracks (`160` tracks × `11` sectors × `512` bytes = `901,120` bytes):

```toml
[[disk]]
name = "demo_disk1"
kind = "trackdisk_adf"
density = "dd"                   # 901,120 bytes (80 cylinders x 2 heads x 11 sectors x 512 B)
bootblock = "target:bootblock"   # 1024 B (sectors 0..1); auto-writes 'DOS\0' + 68k checksum
align = "sector"                 # default entry alignment: "byte" | "word" | "sector" (512B) | "track" (5632B)

# Optional Table of Contents generation (solves loader <-> layout coupling):
toc_sector = 2                   # write compact binary TOC at fixed sector 2
toc_format = "sector_len_be"     # big-endian record: { start_sector:u16, byte_len:u32, raw_len:u32, flags:u16 }
toc_include_asm = "out/disk1_toc.i" # generated EQU constants / entry IDs for vasmm68k_mot
toc_include_c   = "out/disk1_toc.h" # generated macros / enum IDs for C

[[disk.entry]]
id = "LOADER"
src = "target:loader"
sector = 3                       # optional pinned sector (or track = N, head = 0|1); default auto-pack
align = "sector"

[[disk.entry]]
id = "PART_CUBE"
src = "target:part_cube"         # flat_bin target (prefer elf2bin to retain .elf DWARF symbols)
crunch = "zx0"                   # optional cruncher profile; TOC records packed & unpacked sizes

[[disk.entry]]
id = "LOGO_BPL"
src = "asset:logo_bpl"
align = "track"                  # align to 5,632-byte track boundary for whole-track DMA

[[disk.entry]]
id = "MUSIC_MOD"
src = "file:assets/tune.mod"
crunch = "shrinkler"
```

---

## 4. Key Technical Problems & Planned Solutions

### 4.1 The Trackloader Chicken-and-Egg Problem (Bootblock/Loader vs. Layout)
A trackloader bootblock or stage-2 loader needs disk locations and sizes of payload entries **before** the disk image is finalized, while packing needs the payload sizes **after** compilation/crunching. Two explicit patterns cover real-world loaders:

1. **Pattern A — One-Pass Binary TOC on Disk (Recommended Default)**
   - Before assembling targets, Kajo emits stable numeric entry IDs into `toc_include_asm` / `toc_include_c` (e.g., `ID_PART_CUBE EQU 0`, `ID_LOGO_BPL EQU 1`). These IDs never change when code sizes change.
   - All targets (`bootblock`, `loader`, demo parts) and `[[asset]]`s build in a single pass.
   - The masterer packs entries, computes final sectors/offsets and packed/raw lengths, writes the big-endian binary TOC table at `toc_sector` (e.g., sector 2 right after the 1 KB bootblock, or inside a reserved slot in the bootblock), and writes the `.adf`.
   - At runtime the loader reads `toc_sector` once and loads any asset/part by ID.

2. **Pattern B — Two-Pass `EQU` / Fixed-Slot Assembly (For Minimal TOC-less Loaders)**
   - **Pass 1:** Build payload targets and assets (excluding entries marked `stage = "boot"` such as `bootblock` and `loader`).
   - **Layout pass:** Reserve fixed sector spans declared on `bootblock` (`0..1`) and fixed-size `loader` (`sectors = N`), pack all remaining entries sequentially, and write exact byte offsets / sector / length `EQU` constants into `out/<disk>_toc.i` and `out/<disk>_toc.h`.
   - **Pass 2:** Assemble `bootblock` and `loader` (which `include` the generated `.i`/`.h`), verify their binaries fit within their reserved slots, patch the `'DOS\0'` + checksum header, and write the final `.adf`.

### 4.2 Declarative `[[asset]]` Pipeline & Post-Link Crunching
Rather than hardcoding image/sound converters inside `kajo-amiga`, support declarative host preprocessing rules with mtime caching (analogous to `.o`/`.d` compilation):

```toml
[[asset]]
name = "logo_bpl"
inputs = ["assets/logo.png"]
output = "out/assets/logo.bpl"
cmd = "kingcon {in} out/assets/logo -F=raw -B=4 -I"
```

Crunching should stay separate from `[[asset]]` conversion so the masterer always knows **both** `raw_len` (unpacked Chip/Fast RAM allocation required by the Amiga loader) and `packed_len` (bytes read from floppy):
- Reusable cruncher profiles (`[cruncher.<name>]` or global settings presets for `salvador`/`zx0`, `shrinkler`, `cranker`, `rnc`) transform `{in}` → `{out}` into `out/crunch/<disk>_<id>.bin`.
- Crunched outputs are cached by input mtime + cruncher command string.

### 4.3 Live Disk Capacity & Track Map Feedback
Because overflowing a floppy or misaligning a DMA read is a constant friction point in Amiga development:
- **`trackdisk_adf`**: Emit a sector/track allocation map (Cylinders `0..79`, Sides `0..1`, Tracks `0..159`) listing each entry's byte offset, CHS `(cyl, head, sec)`, alignment padding slack, packed/raw byte sizes, and remaining free bytes out of `901,120`. Flag any fixed-`sector` overlap immediately.
- **`dos_adf`**: Verify and display packed entries via `amiga_adf_list_files()`, free block count, and OFS/FFS capacity warnings.
- **Multi-disk sets**: Allow associating disks into drive slots (`drive = 0..3`, e.g., `DF0:` + `DF1:`) so launching a mastered multi-disk project passes `-0 disk1.adf -1 disk2.adf` cleanly to Amiberry.

### 4.4 Debugging Trackloader Parts in Amiberry RSP
[`amiga_runner_build_argv()`](../src/amiga/amiga_runner.c#L60-L167) currently rejects `AMIGA_TARGET_FLAT_BIN` because a bare `.bin` cannot boot by itself. Once wrapped in a `[[disk]]`:
- Amiberry boots the `.adf` via `-0 out/<disk>.adf` with GDB RSP enabled (`debugging_features=segtracker,gdbserver`).
- If `[[target]]` parts use **`toolchain = "elf2bin"`**, each part retains its companion `out/<target>.elf` (with DWARF3 line/symbol tables) alongside the stripped `.bin` packed onto disk.
- Kajo can map each `target:<name>` entry on the active `[[disk]]` to its `out/<target>.elf` + `load_addr` (or user-configured active debug part), restoring source breakpoints, stack/symbol resolution, and inspector symbol lookups across trackloaded parts.
- *Limitation to document in UI:* Parts built with `vasm_bin` emit no `.elf` DWARF symbols, so `elf2bin` should be recommended whenever source debugging of trackloader parts is desired.

### 4.5 Disk Formats Beyond Standard DD ADF
- **Phase 1**: Focus strictly on standard Amiga sector geometry (`512 B × 11 sectors = 5,632 B/track`, `901,120 B` DD ADF; plus HD `1,802,240 B` for `dos_adf`), which works directly with Kickstart bootblocks, `trackdisk.device`, and Amiberry `-0` without external disk tools.
- **Future extension**: Keep `format = "adf"` open in `[[disk]]` so custom MFM / long-track / extended-ADF encoders (e.g., `6144+` bytes/track custom sync formats) can later plug in as an alternate disk formatter without changing `[[disk.entry]]` declarations.

---

## 5. Planned Architecture Boundaries

- **Pure Core (`src/amiga/amiga_master.{h,c}`)**: GTK-free; depends only on GLib, `amiga_project`, `amiga_build`, and `amiga_adf`. Enables headless unit tests (packing overlap checks, TOC generation, OFS overflow, two-pass planning) and future CLI usage.
- **Tests (`tests/test_amiga_master.c`)**:
  - `dos_adf` multi-directory composition round-trip verified via `amiga_adf_list_files()`.
  - `dos_adf` overflow error on DD OFS capacity exceeded.
  - `trackdisk_adf` sector/track alignment, bootblock checksum verification (`amiga_adf_bootblock_checksum()`), Pattern A binary TOC verification, and Pattern B `EQU` header generation.
  - Overlapping fixed-`sector` conflict detection.
- **UI**:
  - A 4th Setup tab (`Disks & Assets`) in `amiga_project_ui.c` displaying the `[[disk]]` list, file/entry table, and compact track/capacity bar.
  - Include defined `[[disk]]` names in the header Build/Run target switcher once at least one `[[disk]]` is defined.

---

## 6. Open Design Decisions (To Resolve Before Implementation)

1. **Trackloader TOC default**: Should v1 implement both **Pattern A (binary TOC at `toc_sector`)** and **Pattern B (two-pass `.i`/`.h` `EQU` constants)**, or start with one?
2. **Asset/cruncher scope in v1**: Ship `[[asset]]` custom commands + cruncher profiles alongside `[[disk]]` in v1, or start `[[disk]]` v1 with built `[[target]]`s + existing host files/folders (`file:` / `dir:`) and add `[[asset]]`/crunchers second?
3. **Custom bootblocks on DOS disks**: Confirm supporting custom `bootblock = "target:..."` for both `trackdisk_adf` and `dos_adf` in v1.
4. **Multi-disk (`DF0:` + `DF1:`)**: Include drive-slot grouping (`-0`/`-1`) in v1 or single-disk first?
