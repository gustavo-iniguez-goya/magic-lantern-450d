# ROM JPEG optimizations - where they live and how to reuse them

Status: encoder core API and the stacker YUV12 accumulator are implemented and
build cleanly; stacker YUV12 still needs an on-camera L-size run.

This note records *what* was optimized, *where the code lives*, and *how much
of it other modules can reuse*.  Hardware facts about the encoder itself are in
[`investigations/rom-jpeg/ROM_ENCODE.md`](investigations/rom-jpeg/ROM_ENCODE.md);
a future multi-backend design is in
[`investigations/rom-jpeg/ROM_ENCODING_GENERIC_ARCH_PROPOSAL.md`](investigations/rom-jpeg/ROM_ENCODING_GENERIC_ARCH_PROPOSAL.md).

## 1. Inventory

| # | Optimization | Code | Scope | Consumers |
|---|---|---|---|---|
| 1 | Hardware JPEG encode (ImagePlayer type 7) | `src/jpeg-rom.h`, `platform/450D.110/jpeg-rom.c` | core, feature-gated | `romjpeg`, `stacker`, `sharpstk`, `cine` |
| 2 | Unrolled RGB24 -> packed YUV12 converter | `jpeg_rom_rgb_to_yuv_inplace()` | core API, one backend | `romjpeg`, stacker encode path |
| 3 | Convert in place, encode into the same allocation's tail | `jpeg_rom_encode_rgb_inplace()` | core API | `stacker_romjpeg.c` |
| 4 | YUV12 streaming accumulator (36 MB -> 18 MB) | `stacker_jpeg.c` (`stacker_process_full_jpeg`), `stacker_jpeg_hw.c` (`stacker_process_full_jpeg_hw`) | stacker only | stacker full-frame Max/Min/Average/Sum/Screen/Trails/Zones and all hardware blends |
| 5 | YUV12 stride/size/alloc/free helpers | `src/yuv12.h`, `src/yuv12.c` | core | `stacker`, `cine`, `sharpstk`, available to any module |
| 6 | YUV -> RGB row conversion | `yuv12_row_to_rgb()` | core | stacker and sharpstk BMP output, any module |
| 7 | YUV -> BMP row writer (no RGB buffer) | `stacker_write_bmp_yuv()` | stacker only | stacker BMP output |
| 8 | Direct YUV -> JPEG writer | `stacker_write_jpeg_yuv()` | stacker only | stacker JPEG output |
| 9 | YUV12 crop + accumulator + direct YUV writers | `sharpstk_jpeg.c`, `sharpstk_bmp.c`, `sharpstk_romjpeg.c` | sharpstk only | sharpstk stack output |

The feature gate is `FEATURE_ROM_JPEG_ENCODER`, defined in
`platform/450D.110/features.h`.  On platforms without it, `src/jpeg-rom.h`
compiles to nothing and modules fall back to BMP output.

## 2. Core layer (already shared)

### API

```c
int jpeg_rom_encode_yuv(const uint8_t *yuv, int w, int h,
                        uint8_t *jpg, uint32_t max_bytes,
                        uint32_t *out_size);

int jpeg_rom_rgb_to_yuv_inplace(uint8_t *rgb, int w, int h);

int jpeg_rom_encode_rgb_inplace(uint8_t *rgb, int w, int h,
                                uint32_t alloc_bytes, uint32_t max_bytes,
                                int *out_w, uint8_t **jpg_out,
                                uint32_t *out_size);
```

Design points worth preserving in any port:

- `encode_rgb_inplace()` is the memory saver: the source RGB buffer becomes the
  YUV buffer, and the JPEG is written into the freed tail of the *same*
  allocation.  No second full-size buffer is ever alive.
- The converter averages four RGB pixels first, then computes U/V once per
  4-pixel group.  The YCbCr transform is linear, so this is equivalent to
  averaging per-pixel chroma; it just removes most of the chroma multiplies.
- Luma is bit-identical to the naive converter; chroma differs by at most 1 LSB
  (rounding).
- Widths are padded up to a multiple of 4; `out_w` reports the encoded width.
- `max_bytes = 0` means "use the whole tail".

### Hard constraints (all hardware-verified)

- Input must be 32-byte aligned; output must be 32-byte aligned and must not
  overlap the input.
- `w` must be a multiple of 4.
- Input mode 2 is YUV444 `U,Y,V,0`, **not** RGB.
- Block `+0x34` does not control output subsampling; 0/1/2 produced
  byte-identical files.  Output is always 4:2:2.
- `JPEG_ROM_ETIMEOUT` is not retryable until reboot: the queued job may still
  own the buffers.  Callers must stop, warn, and let the user reboot.
- Quality is fixed by the ROM; no EXIF/APP1 is written.

### Measured

| Measurement | Result |
|---|---|
| RGB -> YUV converter, 160x120 | 14 ms |
| RGB -> YUV converter, 320x240 | 91 ms |
| RGB -> YUV converter, 640x480 | 331 ms |
| L 4272x2848 YUV12 encode | 238,221 bytes in 166 ms |

## 3. Core YUV12 helpers

`src/yuv12.h` / `src/yuv12.c` are plain core code (no platform gate, no module
state).  They are linked into `autoexec.bin` and exported in `450D_110.sym`,
so any module can call them.

| Function | Purpose |
|---|---|
| `yuv12_stride(w)` | row bytes: `((w+3)&~3) * 3 / 2` |
| `yuv12_bytes(w, h)` | total image bytes |
| `yuv12_alloc(bytes)` | malloc + 32-byte align; header stores the raw pointer |
| `yuv12_free(p)` | frees the stored raw pointer |
| `yuv12_row_to_rgb(yuv, rgb, w)` | one row of packed YUV12 -> RGB24 |

`yuv12_alloc()` exists because the ROM encoder requires 32-byte alignment and
`malloc()` does not guarantee it.  The block is freed with `yuv12_free()`,
never with plain `free()`.

The conversion constants are the JPEG full-range YCbCr ones already used by
the ROM path (1436/352/731/1815, shifts of 10).  RGB output is R, G, B order;
BMP callers swap to B, G, R themselves.

## 4. Stacker-local layer

`modules/stacker/stacker_yuv.c` now only contains file writers:

| Function | Purpose |
|---|---|
| `stacker_write_bmp_yuv()` | row-by-row YUV -> RGB -> BGR -> BMP |
| `stacker_write_jpeg_yuv()` | feeds YUV straight to `jpeg_rom_encode_yuv()` |

`stacker_process_full_jpeg()` (`stacker_jpeg.c`) is the picojpeg accumulation
loop; the hardware equivalent (`stacker_process_full_jpeg_hw()`) lives in
`stacker_jpeg_hw.c`.  The picojpeg loop is:

1. picojpeg decodes the frame into 8x8 R/G/B planes.
2. Each 2x2 MCU block becomes groups of `U, Y0, V, Y1, Y2, Y3`.
3. **The first frame initializes the accumulator directly** instead of
   blending into a zero-filled buffer.  U/V are signed, so a zero-filled Max
   would clamp neutral chroma to 0 and bias the result.
4. Max takes the maximum per component; Average does an 8-bit running average
   (`(cur * n + v + (n+1)/2) / (n+1)`).

`stacker.c` selects the mode with `acc_yuv = full && (MAX || AVERAGE)` and
frees through `stacker_free_accum(&accum, acc_yuv)`.  Mixing the two free paths
(`free()` on an aligned allocation) is a heap corruption bug.

**Why it matters:** a full L frame is 4272x2848.  RGB24 needs 36,499,968 bytes
and the allocator refuses it; YUV12 needs 18,249,984 bytes and works, even with
a 4 MB JPEG tail (22,444,352 bytes total).  Probe log in
`investigations/rom-jpeg/ROM_ENCODE.md`.

**What still uses the RGB path:** Focus, HDR Fuse, Zones and Median.  Focus and
Fuse keep their side maps (weight/focus), so converting them is a separate
project.

## 5. Reuse status by module

- `stacker`: uses the core encoder, the core YUV12 helpers, and the local
  file writers.
- `sharpstk`: decodes EXIF thumbnails and crops with the ROM decoder when
  `HW JPEG` is on, keeps only luma for scoring/target detection/alignment,
  and holds the stack accumulator in packed YUV12
  (`yuv12_alloc()`/`yuv12_bytes()`).  BMP output converts one row at a time
  with `yuv12_row_to_rgb()`; JPEG output calls `jpeg_rom_encode_yuv()`
  directly, with no RGB round trip.  The picojpeg fallback converts its RGB
  crop to packed YUV12 in place, so both backends feed the same accumulator.
  Only file I/O and progress policy remain module-side.
- `romjpeg`: probe/test module; uses all three encoder entry points directly.
- `cine`: uses the core encoder and the core YUV12 helpers.  It has its own
  picojpeg MCU-to-YUV12 loop (adapted from the stacker pattern) because it
  decodes one frame at a time into a compositing buffer; it does not use the
  stacker accumulator or binary.
- `lvfocus`: tried the ROM decoder and removed it.  During active LiveView the
  type-1 job returns success but writes no output; `mjplay` proves the same
  mj_rec JPEGs decode correctly in photo/playback.  `lvfocus` is picojpeg-only
  now (Fast 1/8, Detail 1/4 diagnostic).
- Other modules: nothing yet.

## 6. Extraction record: `src/yuv12.{h,c}`

Implemented.  The split is:

Core (pure functions, no module state):

```c
uint32_t yuv12_stride(int w);
uint32_t yuv12_bytes(int w, int h);
void    *yuv12_alloc(size_t bytes);
void     yuv12_free(void *p);
void     yuv12_row_to_rgb(const uint8_t *yuv, uint8_t *rgb, int w);
```

Module side stays: file open/write, progress, `stacker_shutdown` checks,
warning strings, and the JPEG tail buffer policy.  `stacker_write_bmp_yuv()`
and `stacker_write_jpeg_yuv()` stay in `modules/stacker/stacker_yuv.c`; the
BMP writer calls `yuv12_row_to_rgb()` and then swaps R/B for BMP order.

The core file is unconditional (no `FEATURE_ROM_JPEG_ENCODER` gate) because
the math and the allocator are useful without the hardware encoder.  It is
listed in `ML_SRC_OBJS` in `src/Makefile.src`, so it builds into
`autoexec.bin` for every platform and appears in each `.sym`.

Cost: 1.5 KB of code.  Modules must be built against an `autoexec.bin` whose
`.sym` includes `yuv12_*`.

## 7. Pitfalls

- Do not convert YUV -> RGB -> YUV for JPEG output.  Pass the accumulator to
  `jpeg_rom_encode_yuv()` directly.
- Do not use plain `free()` on a block from `yuv12_alloc()`; use
  `yuv12_free()`.
- Do not assume `+0x34` selects 4:2:0; it does not.
- Do not retry after `JPEG_ROM_ETIMEOUT`; the job may still be running.
- Max in YUV is per-component.  For mixed-colour highlights, chroma can differ
  from an RGB per-channel max.  Average is equivalent up to 8-bit rounding.
- The 450D VxWorks build does not compile ML's `srm_malloc` pool, so do not
  plan around the 30-40 MB budget used on DryOS cameras.
- Practical single-allocation ceiling measured at idle: between 18.2 MB (ok)
  and 36.5 MB (fail); 22.4 MB succeeded.  Treat anything above ~20 MB as
  unreliable once Canon holds its buffers.

## 8. References

- `investigations/rom-jpeg/ROM_ENCODE.md` - hardware results, block layout,
  probe actions, memory probe log.
- `investigations/rom-jpeg/ROM_ENCODING_GENERIC_ARCH_PROPOSAL.md` - future
  multi-backend `jpeg-encode` design.
- `src/jpeg-rom.h` - the API contract.
- `src/yuv12.h` - YUV12 buffer helpers and row conversion.
- `modules/stacker/stacker_yuv.c` - BMP/JPEG writers built on them.
