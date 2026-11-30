# Porting Pano to another camera

The module source is mostly generic, but the current tree and several limits
are **450D-derived**.  `build-450d.sh` and `modules/Makefile.modules` build
only the 450D, and the memory/sensor numbers were measured on that body.
This file lists what has to change for another port.

The current module is `modules/pano` (`pano.mo`); the old LiveView capture
guide is archived as `modules/pano_old`.  Internal function names keep the
`pano_` prefix, configuration keys stay `pano.*`, and the log prefix is
`[PANO]`.

---

## 1. Build system

- `modules/Makefile.modules` hardcodes:

  ```make
  PLATFORM_INC=$(TOP_DIR)/platform/450D.110
  ```

  A port must use the target platform directory (`$(PLATFORM_DIR)` or
  `platform/$(MODEL).$(FW_VERSION)`), and the core and every module must be
  built against the same platform headers and symbol file.

- `build-450d.sh` is a 450D-specific wrapper.  It cleans/builds a fixed module
  list and copies fixed `.mo` names.  A port needs its own build script or a
  generic `make <MODEL>` plus the module list.

- The core and modules must use the **same** `ML_JPEG_DECODER` value:
  - `picojpeg` (default): software decoder only.
  - `rom`: core gets `-DFEATURE_ROM_JPEG_DECODER` and `jpeg-rom-decode.o`;
    modules get the same define.
  Mixing a ROM core with a pico module (or the reverse) gives `-1011`
  (`ROM decoder not built`) or a module that will not load.

- `exif_scan_t` is shared with the core.  It carries `abi_magic`,
  `focal_mm_x100`, `sensor_width_um` and `orientation`.  Rebuild
  `autoexec.bin`, the symbol file and **all** modules that include
  `exif-thumb.h` together (`pano`, `stacker`, `bolt_det`, `sharpstk`,
  `imgview`, `pic_view`, plus `pano_old` if built).  Do not install a module
  from a different build.

- Module names are limited to 8 characters.  The output is `pano.mo`.

---

## 2. Shoot-memory budget (the main porting value)

`P2_SHOOT_BUDGET_BYTES` is **31 MB** in `pano.h`.  The theoretical 450D
figure was 46 MB, but the relocation block and the loaded module set leave
about 27 MB free; 31 MB leaves a 3-4 MB safety margin:

- A 1/2 L YUV12 frame is about 4.4 MB (the old RGB frame was 8.7 MB).
- The 5-frame RGB 1/2 attempt failed at roughly 47.7 MB live in the shoot
  pool; the YUV12 set is much smaller, but six frames plus canvas/cover still
  needs the configured overlap to be realistic.
- 31 MB is used as the pre-decode 1/2 limit and as the post-align canvas
  limit.  Six 1/2 frames are 26.1 MB and the canvas needs ~9 MB, so 5-6
  frames are hard-capped to 1/4; 1/2 is for 2-4 frames.

It is consumed by:

- `pano_estimate_peak()` in `pano.c` (pre-decode phase peaks), and
- `pano_stitch()` in `pano_stitch.c` (exact `frames + canvas + cover` before
  the canvas allocation).

The peak formula currently uses:

- all decoded frames at the target scale (1.5 bytes/pixel),
- one decode source plus the new frame for the ROM landscape path (the pico
  worst case keeps the RGB temporary in the estimate),
- the canvas from `dw + (count-1)*dw*(100-overlap)/100`,
- the one-bit-per-pixel coverage mask; cached luma is freed before the
  canvas,
- the JPEG file buffer (`P2_EST_FILE_BYTES`, 6 MB),
- a 2 MB margin plus 1 MB of module/relocate headroom.

A new body needs its own value.  Recommended shape:

```c
static int pano_shoot_budget_mb(void)
{
    /* model table keyed by __camera_model_short, then override */
    ...
}
```

- Add a small table for known bodies, e.g. `{ "450D", 46 }`.
- Use a conservative default for unknown bodies (for example 32 MB) and let
  the user override it with a hidden config key such as
  `CONFIG_INT("pano.shoot_mb", pano_shoot_mb, 0)` (0 = table/default).
- Log `model=... budget=...MB` with the decoder and the estimate.
- Keep the existing 1/2 → 1/4 retry as the final safety net.  On this ROM
  port Pano stops at 1/4; 1/8 is clamped because its hardware output is
  unsafe.

To measure a new body:

1. Build with a large budget and run the largest desired L 1/2 sequence.
2. Read `ML/LOGS/PANO.LOG` for `buf ... alloc=...` and the first
   `decode ... failed` / allocation failure.
3. Read `BOOT.LOG` for the allocator failure and `mfree`.
4. Set the budget just below the largest live set that failed.

The **20 MB srm threshold** (`P2_SRM_MIN_ALLOC_BYTES`) is the shared
`src/mem.c` allocator minimum, not a body constant.  It should follow that
source.  On the 450D the srm allocator is not even compiled
(`#ifndef CONFIG_VXWORKS`), so "srm" in a log is the empirical address-band
label, not necessarily the allocator.

---

## 2b. Alignment and buffer paths

- `pano_align.c` builds one step-4 and one step-16 luma image per frame and
  searches coarse (step 16) -> medium (step 4) -> full resolution.  The
  step-16 level is derived from the step-4 image, so only one pass over the
  frame is needed.  Luma is freed before the canvas is allocated.
- Translation starts with SAD and uses NCC only for the final match
  percentage.  A port with a very different noise/EXIF profile can keep the
  same structure; adjust `P2_MIN_SEARCH_SAMPLES` and the search radii.
- Frames, RGB temporaries and rotate buffers use `pano_cpu_alloc()`
  (cacheable, `MEM_TEMPORARY`).  Canvas and JPEG output use
  `pano_rgb_alloc()` (DMA/uncached), because the ROM encoder reads them.
- The cropped canvas pointer must stay 32-byte aligned for the encoder.
  `pano_stitch()` rounds the crop top up to a row that makes
  `top * stride` a multiple of 32; a port with a different encoder alignment
  must change that rule.
- The ROM decoder output keeps a 256 KB tail slack because the hardware
  writes whole MCU rows/columns past `sw x sh`; a 4 KB tail was overrun at
  1/8.  A port with a different decoder must not shrink that slack below the
  hardware's padding.
- For 4 frames, if the hint says 1/2 will not fit, a 1/4 probe runs only on
  the ROM path.  A port with a slow 1/4 decode should keep the menu `Overlap`
  accurate or disable the probe.  5-6 frames are capped to 1/4.
- The gained direct-run compositor builds one 6-byte YUV12 group and writes
  three halfwords (`pano_store_group()`); a port with a different packed
  layout must change it.
- Coverage is one bit per pixel (`pano_cover_row_get/set`,
  `pano_cover_row_set_range`).  A port with a different canvas limit must
  keep the bit stride `(out_w + 7) / 8` in sync with the estimate and the
  stitch check.
- A port without a hardware YUV encoder must replace the direct
  `jpeg_rom_encode_yuv()` call in `pano_write_jpeg()`.

---

## 3. Sensor defaults and portrait

Current 450D values:

| Item | Value |
|---|---|
| `P2_SENSOR_WIDTH_MM` | 22.3 |
| `P2_SENSOR_HEIGHT_UM` | 14900 |
| `P2_SENSOR_PLAUSIBLE_MIN_UM` | 15000 |
| `P2_SENSOR_PLAUSIBLE_MAX_UM` | 30000 |
| `pano_effective_sensor_um()` fallback | 22300 |
| `pano_stitch()` fallback | 22300 |

For another body:

- Prefer the EXIF `FocalPlaneXResolution`/unit value.  It is already generic
  and returns the real sensor width (about 22.3 mm APS-C, 36 mm full frame).
- Select the **fallback** and **plausibility range** by body:
  - APS-C: width ~22.3 mm, short side ~14.9 mm, plausible 18–26 mm.
  - Full frame: width 36 mm, short side 24 mm, plausible 30–42 mm.
- `CONFIG_FULLFRAME` is available from `internals.h` (the module build
  inherits it through the platform include), so:

  ```c
  #ifdef CONFIG_FULLFRAME
  #define P2_DEFAULT_SENSOR_UM 36000
  #define P2_SENSOR_PLAUSIBLE_MIN_UM 30000
  #define P2_SENSOR_PLAUSIBLE_MAX_UM 42000
  #else
  #define P2_DEFAULT_SENSOR_UM 22300
  #define P2_SENSOR_PLAUSIBLE_MIN_UM 18000
  #define P2_SENSOR_PLAUSIBLE_MAX_UM 26000
  #endif
  ```

- The portrait short side is **width × 2/3** on Canon 3:2 bodies.  Replace
  the hardcoded `P2_SENSOR_HEIGHT_UM` fallback with
  `sensor_width_um * 2 / 3`.
- The portrait path decodes directly into the displayed orientation; there is
  no rotation temporary.  The short-side adjustment in `pano_run()` must
  still use the rotated frame width.
- `pano_config.c` and `pano_stitch.c` currently contain `22300` fallbacks;
  replace all of them with one body-aware helper.

---

## 4. JPEG size estimate and dimension caps

Current values:

| Constant | 450D | Port action |
|---|---|---|
| `P2_EST_FILE_BYTES` | 6 MB | use the actual newest frame size from `FIO_GetFileSize()`, fallback `pixels*3/8 + 1 MB` |
| `P2_MAX_SOURCE_W/H` (`pano_jpeg.c`) | 4352×2880 | raise to about 9000×6000 (covers current Canon bodies) |
| `P2_MAX_DIM` | 4096 | raise to 8192 if 1/2 of a >32 MP body must fit |
| `P2_MAX_CANVAS_DIM` | 8192 | keep, or derive from the budget |
| `P2_MAX_JPEG_BYTES` | 32 MB | check the largest L JPEG |
| `P2_ROM_MAX_KB` | 4096 | raise for the body's 1/4 output |
| `P2_ROM_MAX_KB_HALF` | 8192 | raise for the body's 1/2 output (5D3 1/2 YUV is ~8.3 MB) |

The estimate should use the **actual** source JPEG size rather than the fixed
6 MB.  The pico decoder buffers the whole file, so the real size is the right
number.

If the ROM decoder is active, its YUV output buffer (1.5 bytes/pixel) is live
while `pano_decode_rom()` copies to the RGB frame.  The peak estimate must add
one decoded YUV frame in that case.

---

## 5. Allocator and memcheck assumptions

- `MEM_SEC_ZONE` in `src/mem.c` is **32** (upstream value).  With the old 16,
  the memcheck header shared a cache line with the first payload bytes and a
  large uncacheable buffer could lose its header
  (`ID Error ... alias=both`).  This is a core change; install the matching
  `autoexec.bin`.
- `pano_rgb_alloc()` deliberately uses:

  ```c
  fio_malloc(bytes + 2*P2_RGB_HEADROOM + 128)
  ```

  (`MEM_TEMPORARY|MEM_DMA`), capped below the 20 MB srm minimum, 64-byte
  aligned, with 64 bytes of headroom.  It logs and rejects a block owned by
  `srm_malloc`.  Do not switch pano's RGB buffers back to plain
  `yuv12_alloc()`.

- `mem_block_allocator_name()` is a core export.  The module depends on it;
  the on-camera symbol file must contain it.

- Cache aliases:
  - VxWorks (450D, 40D): `UNCACHEABLE` is `| 0x10000000`.
  - DryOS: `| 0x40000000`.
  The overlap guard uses `CACHEABLE()` from `mem.h`, so it follows the port
  automatically.  The `pano_rgb_alloc` headroom is generic and harmless.

- **Shoot-suite overlap**: on the 450D the allocator occasionally returned a
  canvas that overlapped a live frame (the canvas reused a freed frame
  address and extended over a live rotation buffer).  The module now:
  - decodes directly into the displayed orientation (no rotation temporary,
    no free/reallocate of a full frame), and
  - checks `pano_ranges_overlap()` between the canvas and every frame; on an
    overlap it logs `canvas overlaps frame N` and retries at a lower scale.

  Keep both on a new port.  If a port's allocator still overlaps buffers at
  the same scale, the long-term fix is in `src/exmem.c`
  (`_shoot_malloc()` stores the suite pointer at `chunk`; `_shoot_free()`
  reads it at `chunk`) — store/read it through a consistent alias and flush
  the line, and/or add a range-overlap check before returning a suite.  That
  was **not** applied in this tree; the guard is the safety net.

- `srm_malloc` is excluded on VxWorks (`#ifndef CONFIG_VXWORKS`).  DryOS
  ports may have it; the 20 MB cap and the allocator-name check still apply.

---

## 6. ROM decoder path

- `FEATURE_ROM_JPEG_DECODER` is set by `ML_JPEG_DECODER=rom`; the core needs
  `jpeg-rom-decode.o`, the module calls `jpeg_rom_*`.
- `pano_decoder_available()` is compile-time.  A pico module reports
  `ROM (n/a)` and a stored `Decoder = ROM` gives `-1011`.  A ROM build
  defaults the menu to `ROM`; `Auto` claims ROM when free.
- A pico build should fall back to picojpeg instead of failing; that fallback
  is **not yet implemented**.  Until it is, set `Decoder = Auto`/`Pico` when
  using a pico module.
- The ROM decoder's output buffer and source-file slack live in
  `platform/<model>/jpeg-rom-decode.c` (`RJ_DEC_SLACK` and the 256 KB
  `RJ_DEC_OUTPUT_SLACK`).
  Check them on the new port; the ROM YUV→RGB copy is rotated per pixel in
  `pano_decode_rom()` (orientation 1 keeps the fast row copy).
- `P2_ROM_MAX_KB*` must cover the body's scaled output; the cap is a check,
  not a forced allocation.

---

## 7. Blue LED

- `pano_led_task` (priority `0x1a`) blinks `info_led_on/off` every 250 ms
  while `pano_aligning` is set around `pano_stitch()`.
- `info_led_on/off` are core exports:
  - VxWorks/450D: `LEDBLUE = LEDON/LEDOFF` (`platform/450D.110/consts.h`).
  - `CONFIG_BLUE_LED` ports: `EdLedOn`/`EdLedOff`.
  - Others fall back to the card LED.
- A port needs the same exports.  If there is no blue LED, the blink is
  harmless; the task still starts and turns the (unused) LED off.

---

## 8. Output, log and menu

- Output is `<drive>:/DCIM/PANORAMAS/PAN_0001.JPG` (or `.BMP`).
  - The drive comes from `pano_drive_letter()` / `get_shooting_card()`.
  - `FIO_CreateDirectory()` is **not recursive**; `DCIM` is assumed to exist.
    Check `FIO_CreateDirectory`/`FIO_CreateFile` on the port.
  - The scan skips `PAN_*`, so outputs are not merged back in.
- Log is `<drive>:/ML/LOGS/PANO.LOG` with `[PANO]` lines.  The log buffer uses
  `FIO_CreateFileOrAppend`, which needs the same drive/path behavior.
- Config keys stay `pano.*`; the module file is `pano.mo`, so the config file
  is `ML/SETTINGS/pano.cfg` (the old `pano.cfg` is not read automatically).
- Menu help lines must fit the body's font.  On the 450D the limit is
  **64 characters** per `.help`/`.help2` line; all Pano menu lines obey it.
  Recheck on a different screen/font.

---

## 9. `pano_old`

The previous LiveView capture guide is `modules/pano_old`, module name
`pano_old`, menu **Panorama**, log `B:/PANO.LOG`.  It is not built by
`build-450d.sh`.  A port that still wants the LiveView edge/fill guide must
build it separately against the same core/symbol file.

---

## 10. Test matrix

For each new body:

1. Boot with a minimal module set; check `Debug -> Free Memory` and
   `BOOT.LOG` for ID errors/refused frees.
2. 2, 3, 5, 6 frames; landscape and portrait.
3. 1/4 and 1/2; confirm the estimate/fallback and the canvas overlap guard.
4. Translation and Cylindrical; Auto/Full seam; Auto/OFF crop.
5. Pico and ROM builds, with the matching `ML_JPEG_DECODER`; check the
   Decoder menu and `-1011`.
6. Output in `B:/DCIM/PANORAMAS`, `PAN_` names, scan skip.
7. Blue LED blinks only while aligning and is off afterwards.
8. `ML/LOGS/PANO.LOG` shows the model, budget, estimate, scale, decoder and
   any `canvas overlaps frame` fallback.
9. Record the measured shoot budget in the per-model table.

Suggested table (fill as ports are validated):

| Body | Shoot MB | Sensor µm | Short µm | Full frame | L size | Notes |
|---|---:|---:|---:|:--:|---|---|
| 450D | 46 | 22300 | 14867 | no | 4272×2848 | VxWorks, no srm, 1/2 = 2 frames |
| 550D | ? | 22300 | 14867 | no | 5184×3456 | measure |
| 600D | ? | 22300 | 14867 | no | 5184×3456 | measure |
| 60D  | ? | 22300 | 14867 | no | 5184×3456 | measure |
| 7D   | ? | 22300 | 14867 | no | 5184×3456 | measure |
| 5D2  | ? | 36000 | 24000 | yes | 5616×3744 | full-frame defaults |
| 5D3  | ? | 36000 | 24000 | yes | 5760×3840 | DIGIC V, more RAM |
| 6D   | ? | 36000 | 24000 | yes | 5472×3648 | full-frame defaults |
| 1100D| ? | 22300 | 14867 | no | 4272×2848 | measure |
| EOSM | ? | 22300 | 14867 | no | 5184×3456 | measure |
