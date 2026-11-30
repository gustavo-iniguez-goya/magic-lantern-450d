# AGENTS.md

Magic Lantern port for the Canon EOS 450D, firmware 1.1.0 (platform `450D.110`).

## Read first

All platform knowledge lives in `platform/450D.110/docs/`.  Read the relevant
file before changing 450D code; do not rely on general ML assumptions, this
port differs in memory layout, task model and module limits.

| File | Contents |
|---|---|
| `platform/450D.110/docs/HARDWARE.md` | SoC, CPU core, clock (unverified), memory map, caches/DMA, display, timer and LED hardware, and what each means for ML code. |
| `platform/450D.110/docs/PITFALLS.md` | Failures, crashes, freezes and the rules they produced.  Start here. |
| `platform/450D.110/docs/PHOTO_MODE_WINDOWS.md` | Verified recipe for fully opaque photo-mode windows/notify boxes over the Canon screen: idle-buffer render, 20 ms cache repaint, palette and buffer rules. |
| `platform/450D.110/docs/PLAYBACK_YUV_DESCRIPTORS.md` | Playback/menu-review display: two packed-YUV Vram descriptor slots at `0x30528`, both-slot write rule, cache maintenance and symptom table. |
| `platform/450D.110/docs/investigations/screenshots/README.md` | Screenshot PPM pipeline, packed 4-bit BMP decoding, 450D palette mirror, and which fixes are global vs 450D-only. |
| `platform/450D.110/docs/ROM_JPEG_OPTIMIZATIONS.md` | Which JPEG optimizations exist, where they live, and which are reusable. |
| `platform/450D.110/docs/investigations/rom-jpeg/README.md` | ROM JPEG investigation index (decode status, subsystem map). |
| `platform/450D.110/docs/investigations/rom-jpeg/ROM_ENCODE.md` | Type-7 hardware encoder: block layout, probes, memory measurements. |
| `platform/450D.110/docs/investigations/rom-jpeg/ROM_ENCODING_GENERIC_ARCH_PROPOSAL.md` | Proposed generic core/backend encoder design.  Proposal only, not implemented. |
| `platform/450D.110/docs/investigations/picture-style/README.md` | How Canon applies Picture Style during develop, property model, ROM evidence, and the empirical characterisation plan. |
| `platform/450D.110/docs/investigations/memcheck-leak-bug/README.md` | Intermittent memcheck `underflow`/`overflow` reports: evidence, the DMA cache-alias root cause, the diagnostic build, diffs, and the staged fix. |

`investigations/` and `PITFALLS.md` used to sit at the repository root.  They now
live under `platform/450D.110/docs/`; do not recreate the old paths.

Other investigations live under `docs/investigations/` (`cinemagraph`,
`mc-secret-mode`, `property-persistence`, `picture-style`); each has its own
`README.md`.

## Documentation rules

- ASCII only in these docs.
- No Internet research.  The docs directory is the authoritative source.
- When a claim is verified on hardware, review and update earlier conflicting
  mentions instead of appending a contradictory note.

## Coding rules

 - Only ASCII characters in source code.
 - Split sources by functionality or areas (menus, files, graphics, etc) if a source file is too big ~1500 LOC.
 - Verify always read/write bounds, NULL pointers, etc.
 - No literal strings hard-coded if they're used more than once in the code. Define constants instead (i.e: #define XXX 1234).
 - Never divide inside a per-pixel, per-sample or per-MCU loop.  Modules build
   with `-Os`, where GCC does not turn a constant division into a multiply, so
   every one becomes a call to `__aeabi_idiv` (ARM9 has no hardware divide).
   Precompute an index map once per size change with `ml_scale_map_1d()` or
   `ml_scale_edges_1d()` (`src/imath.h`), or use fixed-point accumulation.  Check with
   `arm-none-eabi-objdump -d foo.o | grep __aeabi_idiv`.  In `lvstack` this
   cost 172,800 divisions per frame, a ~350 ms `bmp_lock` hold and a visible
   overlay flicker; see PITFALLS 3.21.  The rule also covers `%` and 64-bit
   helpers: `__aeabi_idivmod`, `__aeabi_ldivmod` and `__aeabi_uldivmod` are
   calls too.
 - No floating point in per-pixel loops, Canon callbacks or module CBRs.  The
   core has no FPU (ARMv5TE), so float math becomes soft-float helper calls;
   use integer or fixed-point and keep constants single-precision
   (`-fsingle-precision-constant`; HARDWARE.md 1).
 - Match the view to the producer.  Buffers written by DMA or Canon (LV YUV,
   frame origins, BMP) are read through the uncached alias; snapshot once per
   frame with `ml_dma_snapshot()`/`clean_d_cache()` and work on a cacheable
   copy.  Never read a DMA-written buffer through a stale cacheable alias.
   Whole-frame uncached writes cost about 0.36 s/MB; only the BMP is copied
   without a snapshot (HARDWARE.md 3, PITFALLS 3.20).
 - Touch frame-sized uncached memory with 32-bit accesses, several in flight:
   the same traffic measured about 4 s byte-wise and 0.45 s with batched
   words.  Keep per-pixel working sets in row strips (D-cache is 8 KB as
   assumed).
 - Every buffer that FIO or DMA reads into needs a sector of slack
   (`size + 512`), 32-byte alignment and a checked return value; never
   allocate exactly the file size (PITFALLS 15.2b, HARDWARE.md 3).
 - Keep `BMP_LOCK` sections short and unconditional: no FIO/card I/O, decode
   or `msleep` inside, and never `return` from inside the block (the macro
   releases the lock after the statement, so an early return leaks the
   recursive lock and stops all drawing, Canon's included).
 - Never block in a Canon context.  Keypress and property handlers run in
   Canon's GUI/property task, the seconds CBR in ML's clock task: hand the
   work to a module task, keep stack locals small, and return.  A blocking
   handler freezes the Canon menu and the ML menu together (HARDWARE.md 4).
 - Never wait forever on a Canon resource or allocator: bound the wait
   (about 1 s) and report with `boot_log_alloc_error()`; do not hold `mem_sem`
   across a Canon call that can block (PITFALLS 15.8a).
 - Budget static memory.  ML owns only 512 KB (`0x980000`..`0xA00000`) and
   `_bss_end` is checked at boot.  Allocate frame-sized scratch once when the
   feature starts (`shoot_malloc`/`fio_malloc`), free it on the same path, and
   never allocate per frame (HARDWARE.md 2).
 - Keep to the task hierarchy: module workers 0x1b, diagnostics 0x1e, nothing
   above 0x1a (Canon GUI, card and menu tasks).  Never busy-wait; sleep in a
   worker and re-check a flag (HARDWARE.md 5).
 - For ROM hooks, check the ARM `B` reach (+-32 MB) and use a trampoline when
   the module is loaded high; install the patch only while the feature is
   active and restore the original instruction on stop/deinit (PITFALLS 15.5).

## Code map (JPEG / memory work)

- Core encoder API: `src/jpeg-rom.h`.
- 450D backend: `platform/450D.110/jpeg-rom.c`.
- Feature gate: `FEATURE_ROM_JPEG_ENCODER` in
  `platform/450D.110/features.h`.
- Core YUV12 helpers: `src/yuv12.h`, `src/yuv12.c` (stride/bytes/aligned
  alloc/free/row-to-RGB).  Listed in `ML_SRC_OBJS` in `src/Makefile.src`.
- Stacker YUV12 accumulator and writers: `modules/stacker/stacker_yuv.c`,
  `modules/stacker/stacker_jpeg.c`, `modules/stacker/stacker.c`.
- Shared EXIF/CR2 embedded-JPEG scanner: `src/exif-thumb.h`,
  `src/exif-thumb.c` (built once into `autoexec` via `ML_SRC_OBJS`).
  Returns candidates; modules keep their own selection policy.  Do not
  compile it into a module: duplicating it grows the TCC relocate block.
- Shared JPEG decode scaffolding: `modules/3rdparty/jpeg-common/jpeg_common.h`
  (header-only, `static inline`, no globals).  Wraps picojpeg's memory source,
  layout validation and MCU loop; include `jpeg_common.mk` after
  `Makefile.modules`.  Do not copy it into module directories.
- Fullscreen JPEG/CR2 viewer: `modules/imgview/`.  Decodes in photo mode,
  presents on the playback Vram descriptors, and can fall back to picojpeg
  one-way after a clean ROM failure.  `imgview.decode_in_play` is an
  experimental opt-in that decodes while the previous playback frame is on
  screen (`JPEG_ROM_DECODE_ALLOW_PLAY`), with a photo-mode fallback.
- Post-shot JPEG Picture Style engine: `modules/ps_post/` (JPEG only; decode,
  tone/gain/saturation/mono, unsharp, ROM encode; user styles from
  `ML/PSTYLES/*.PST` and the menu style editor).
- Hardware probes and test actions: `modules/romjpeg/`.
- Capture JPEG encoder probe: `modules/ps_probe/` (logging-only
  `JpegEncodePath` hook for the capture-time YUV investigation).

## Build

```sh
export PATH=$HOME/work/tc/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH
make -C modules/<module>
```

A module build prints `Will load on: 450D`.  Install `autoexec.bin`,
`ML/modules/450D_110.sym` and `*.mo` from the *same* build (see PITFALLS 1.1).
