JPEG encode probe
=================

:Author: Gustavo Iñiguez Goya
:License: GPL
:Summary: Capture-path probe for the YUV Picture Style work.

Temporary probe for the capture-time Picture Style investigation.  It hooks
the capture JPEG encoder and the DMA setup, records what Canon is doing, and
can modify the capture YUV frame in a guarded, bounded way.

Verified capture frame map (450D, JPEG M size 3088x2056):
```text
base     0x10A14E40        top-left of the frame buffer
format   UYVY (Cb Y0 Cr Y1)
luma     unsigned 0..255
chroma   signed, 0 = neutral
stride   8544 bytes = 4272 px
size     4272 x 2848 x 2 = 24,333,312 bytes, ends 0x12149A40
```

The JPEG is a 0.7228 scale of that frame: `jpeg_row = buffer_row * 2056/2848`.
Evidence: a 64 KB write at `0x10A3AFA4` (= base + 18.26 rows) appeared as
JPEG rows 13-18, and the row fingerprint at `0x10A14E40` matches JPEG row 0.

Entry points:
```text
JpegEncodePath      0xFFBF9040   original 0xE92D40F0, return 0xFFBF9044
SetEDmac            0xFFCADCA0   original 0xE92D4010, return 0xFFCADCA4
```

Menu: **Debug -> JPEG encode probe**

1. `Copy full frame (t)` - timing only: read and rewrite every frame word
   with no transform, logs `time_ms`.  Separates memory cost from LUT cost.
2. `Style full frame` - write at `JpegEncodePath` entry. Contrast (1.5x, +8)
   and saturation (1.5x) LUTs over the whole 4272x2848 frame. Validates five
   rows spread across the frame before writing; skips everything if any check
   fails.
3. `Style top 16 rows` - verified: invert + neutral chroma on the first 16
   rows produced a neutral bright band in JPEG rows 0-11, confirming the base
   and that the frame is complete at encode entry.
4. `Fingerprint arms` - READ-ONLY. 16-segment luma fingerprint of the row at
   each codec arm, plus the EDMAC descriptor window
   (`0xC0F0400C + chan*0x100`, 8 words).
5. `Log all DMA arms` - READ-ONLY. Every `SetEDmac` call that is either from
   the codec or carries the read flag `0x60000000`, one line per arm.
6. `Analyze DMA source` - READ-ONLY. Even/odd byte statistics, fill counts,
   chroma histogram, YUYV stride detection and four row samples.
7. `Chroma test (write)` - guarded write, 32 KB with chroma 0 and 32 KB with
   chroma 128, luma 235, UYVY order.  Confirmed UYVY + signed chroma.
8. `Paint DMA source` - guarded write at the ch10 read arm (superseded by the
   frame map, kept for reference).
9. `Paint candidates` - DANGEROUS, crashed the camera twice.  Do not use.
10. `Sample all pointers`, `Chunk data +08`, `Paint data +08`, `Resolve +08`,
   `Header ...` - earlier suite/pointer probes, kept for reference.
11. `Remove hook`, `Dump`, `Clear`, `Status`.

Safety:

- every write path is gated by `ps_probe_looks_like_image()`: aligned, in RAM
  range, luma spread >= 12, chroma spread >= 4, fewer than 512 `ff`/`0f`
  bytes in a 1 KB sample,
- writes are bounded (16 rows, 64 KB, or 128 KB depending on the mode),
- the hook verifies the original instruction before patching,
- unpatch on module deinit; if the camera raises Err99, reboot and remove.

Notes:

- `arg+0x10` and `arg+0x11` are byte fields (style/quality indexes), not
  pointers.
- `arg+0x08` is a PackMemory suite for the JPEG output buffer, not the image.
- The DMA arms are not row-aligned; only the frame base plus stride is useful.

Build:
```sh
make -C modules/ps_probe
```
