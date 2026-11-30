# 450D ROM JPEG encode investigation

Status: **hardware encode validated; 160x120 roundtrip is pixel-accurate.**
The ROM contains a complete hardware JPEG **encoder** in the same JpCore/jp56
block that the decoder uses.  It is reachable through the ImagePlayer queue as
job type **7**, in the same way the decoder is reached as type 1.  The encoder
is memory-to-memory only: it produces a JPEG byte stream in a caller buffer.
There is no ROM "save JPEG file" API, so file output must be done by the caller
with `FIO_*`.  The encoder is a core ML API (`src/jpeg-rom.h` +
`platform/450D.110/jpeg-rom.c`), gated by `FEATURE_ROM_JPEG_ENCODER`, and
`stacker`/`sharpstk` use it for optional JPEG output.  The encoder
output is fixed at 4:2:2 in the tested paths; `+0x34` was swept and is a
no-op there.  Mode 2 (`+0x00 = 2`) is YUV 4:4:4 (`U,Y,V,0`), not RGB.  The
next open work is quality/size control, larger frames and production
stability, not basic codec discovery.

This document is the encode companion to
[`README.md`](README.md) (decode) and [`eno-jpeg4.md`](eno-jpeg4.md)
(software decode).  All addresses are virtual addresses in
`/home/$HOME/work/ROM1.BIN`, base `0xFF800000`, 450D 1.1.0
(`md5 e7d8eb6e1ef7cf606e057edf928afb8e`).

## Short answer

Yes, encoding is possible, with the same constraints as the hardware decoder:

- the job must be posted to the IMPD queue (`0x30094`) and the IMPD task must
  be running;
- the playback/ImagePlayer driver must be acquired first;
- the source is a packed YUV image in the format the ROM decoder returns;
- the destination is a caller-supplied buffer large enough for the JPEG;
- it is not production-ready: the type-7 path has not been exercised on the
  camera yet, and it shares the JpCore engine with playback/capture.

The current `pano` note "no JPEG encoder in the ML symbol table" is still true
for the exported ML symbol table, but the ROM entry points are callable and
are mapped below.

## Hardware results

The guarded 160x120 probe has now run successfully:

```text
encode: yuv=008491c0 jpg=17951080 max=131072 fmt=0
driver: [0x4E98]=000300a8 [0x300A8]=00000001
queue=001233f8 type=4 count=0
post=0
wait=0 called=1 status=0 size=35844, total=37 ms
jpeg: size=35844 magic=ffd8 end=ffd9
pico info: 160x120 comps=3 mcu=16x8 mcus=10x15 scan=2
verify picojpeg: ret=0 191 ms, w=160 h=120
bin: B:/ROMJPEG_ENC.JPG 35844/35844 bytes
```

The old probe logged `fmt` as `+0x34`; the real input mode `+0x00` was still
hardcoded to 1 (16bpp) in this run.  So this result proves the job path, not
the 12bpp input layout.

What this proves:

- the type-7 queue job is accepted and the callback completes in **37 ms**;
- the result is a valid JPEG (`FF D8` ... `FF D9`) that picojpeg decodes as
  160x120;
- the encoder output is **4:2:2**, not 4:2:0: picojpeg `scan=2` is
  `PJPG_YH2V1`, MCU 16x8;
- the size is **35,844 bytes** for 160x120 (~15 bits/pixel), i.e. quality 100
  is very large and quality/size control still needs work;
- the first bytes are `FF D8 FF C4` (DHT), with no JFIF/APP0 header;
- the file write to the card succeeded.

The first run used a **per-row** YUV pack (4 pixels per 6-byte group, stride
`width*3/2`), but the real problem was the input mode `+0x00` (see below).
The probe briefly used a 2x2-block generator while chasing the wrong field;
it is now back to the per-row format, matching the confirmed decoder output.
A decode -> encode roundtrip action was also added.

The second run accidentally used `romjpeg.encode_fmt=1`:

```text
=== encode 160x120 queue (fmt=1 max=131072) ===
wait=0 called=1 status=0 size=28451, total=67 ms
pico info: 160x120 comps=3 mcu=16x8 mcus=10x15 scan=2
...
=== roundtrip: ROM decode 160x120 -> ROM encode (fmt=1 ...) ===
wait=0 called=1 status=0 size=34050, total=44 ms
```

That run is **not a valid layout test**, and the reason is worth recording.
`+0x34` was changed from 0 to 1, but `+0x34` is **not** the input mode.  The
real input mode is `+0x00`, which the probe still hardcoded to 1:

```text
+0x00 = 1  -> EDMAC multiplier 2 -> 16bpp input
+0x00 = 0  -> EDMAC multiplier 3/2 -> 12bpp input
+0x00 = 2  -> EDMAC multiplier 4 -> 32bpp input
```

Both the synthetic frame and the ROM-decoded roundtrip buffer are 12bpp, so
the probe was asking the encoder to read them as 16bpp.  That is why the
images are regularly scrambled and why the synthetic frame's lower rows are
black: the read runs past the generated 1.5 bytes/pixel data.  It is also why
run 2 and run 3 produced the **same** roundtrip size, 34050 bytes, despite
different `+0x34` values: the real input mode never changed.

Run 3 (`input` still 1 behind the scenes) also stopped during picojpeg
verification after logging one sample, and did not write the JPG.  The probe
now writes the JPEG immediately after encode and leaves picojpeg verification
off by default (`romjpeg.verify=0`), so a verification/card-write stall cannot
cost us the image.

The probes now force **`+0x00 = 0`** for both encode tests.  The output JPEG is
still 4:2:2 in all runs; `+0x34` is a separate JPEG/format selector and is
kept at 0.

### Confirmed 12bpp run

With `+0x00 = 0` the encoder accepted both the synthetic per-row frame and the
ROM-decoded YUV buffer directly:

```text
=== encode 160x120 queue (input=0 max=131072) ===
wait=0 called=1 status=0 size=3948, total=67 ms
jpeg: size=3948 magic=ffd8 end=ffd9
...
=== roundtrip: ROM decode 160x120 -> ROM encode (input=0 max=131072) ===
wait=0 called=1 status=0 size=4122, total=43 ms
roundtrip source: yuv=1084a920 (fio) 160x120
jpeg: size=4122 magic=ffd8 end=ffd9
```

The saved files were decoded with `djpeg` and compared against the original
embedded test image.  `ROMJPEG_RT.JPG` is pixel-accurate at the five reference
points and in a coarse 16x12 colour map:

```text
original / roundtrip
(10,10)   gray ramp
(100,30)  red
(140,30)  green
(100,90)  blue
(140,90)  white
```

This confirms:

- the encoder input is the **same packed per-row 12bpp YUV** as the decoder
  output; no conversion is needed;
- `+0x00 = 0` is the correct input mode for that buffer;
- the encoder can roundtrip a ROM-decoded image;
- 160x120 encode takes about **40-70 ms**, versus 190-210 ms for picojpeg
  RGB decode in the same probe.

The synthetic 160x120 output is 3,948 bytes and the ROM roundtrip is 4,122
bytes at the default 128 KiB cap.  Both are 4:2:2 (`PJPG_YH2V1`).

## The two codec families

Do not confuse these:

| Family | Direction | Where | Notes |
|---|---|---|---|
| **EnoJPEG4** (`jpgRCore/jpgRScal/jpgRVLC/jpgRClr`) | decode only | `0xFFBCA410`+ | software decoder; `jpgR*` API, no `jpgW*`/encode half in the dump |
| **JpCore / jp56** | decode + encode | `0xFFCB1170`+ | hardware JPEG core; `jp56_jpeg rev3.31` string at `0xFFCB3B12` |

The encode path below is JpCore, not EnoJPEG4.  The `[PBJEN]` strings
(`../PlayBack/EncodeJpegPath.c`) are the ImagePlayer encode front end to
JpCore.  The capture encoder (`JpegEncodePath`, `LVJpegEncodePath` in
`0xFFBF9xxx`) also uses JpCore, but is tied to the capture/LiveView pipeline.

## Call graph

```text
DirectPrint / queue front ends
  Dp_ExecuteJpegEncoding      0xFFA8A154   synchronous wrapper
  Dp_YuvToJpeg                0xFFA9F824   builds the Dp block
        |
        v
  IMPD_ExecuteJpegEncoding    0xFFC4AC6C   allocates 0x80-byte request,
        |                                  sets type 7, copies 0x40-byte block
        v
  PostMessageQueue 0x30094
        |
        v
  IMPD task dispatcher        0xFFC498E4   type 7 -> 0xFFC4997C
        |
        v
  StartEncodeJpeg             0xFFC48648   type-7 worker
        |  validates block, copies 0x38 bytes, quality = 100
        +--> SetParameterEncodeJpeg   0xFFC3BB24
        |
        +--> RequestEncodeJpeg        0xFFC3BC00
               |  [PBJEN]
               +--> CalculateDivisionParameter  0xFFC3C5EC
               +--> SetResampleParameters       0xFFC3C72C
               +--> JpCore setup / start       0xFFCB2370
               +--> JpCore register setup      0xFFCBD728
               +--> EDMAC + JpCore interrupt   0xFFCB1438
```

The type-7 worker is confirmed by the dispatcher table at `0xFFC498E4`; the
entry for type 7 is `0xFFC49978`, which calls `0xFFC48648`.  The same table
maps type 1 to the decode worker (`0xFFC4993C` -> `0xFFC47214`).

## Type-7 parameter block (0x40 bytes)

Recovered from `StartEncodeJpeg` and confirmed against the block that
`Dp_ExecuteJpegEncoding` builds at `0x33080`:

```
+0x00  input bytes/pixel mode       0=12bpp, 1=16bpp, 2=32bpp (EDMAC)
+0x04  input YUV address             worker: "BaseAdd"
+0x08  input base width (luma)       worker: "BaseW"
+0x0C  source x                      worker: "x"
+0x10  source y                      worker: "y"
+0x14  source width                  worker: "w"
+0x18  source height                 worker: "h"
+0x1C  Pfil1                         horizontal scale divider (1, 2, ...)
+0x20  PreRes                        vertical scale divider (1, 2, ...)
+0x24  xxa                           fixed-point horizontal factor; 8 = 1:1
+0x28  xya                           fixed-point vertical factor; 8 = 1:1
+0x2C  output JPEG address           worker: "JpgAdd"
+0x30  output buffer size            worker: "Max"
+0x34  JPEG/format selector          0 in the Dp path; not the input mode
+0x38  incoming Qscale               validated 2..98 even, then forced to 100
+0x3C  uint32_t *encoded_size        written by the worker on success
```

Evidence:

- `StartEncodeJpeg` logs `BaseAdd/BaseW`, `x/y/w/h`, `Pfil1/PreRes` and
  `xxa/xya` from offsets `+0x04`, `+0x08`, `+0x0C..+0x18`, `+0x1C..+0x28`
  using the same format strings as the decode worker.
- The worker reads `JpgAdd`, `Max` and `Qscale` from `+0x2C`, `+0x30`,
  `+0x38` (`0xFFC48698`), and validates `BaseW`, `w`, `h`, `Pfil1`,
  `PreRes`, `xxa`, `xya` and `Qscale` at `0xFFC4870C..0xFFC48798`.
- The success path stores the encoded byte count through `+0x3C`:
  `ldr r3,[r6,#60]` / `str r2,[r3]` at `0xFFC487D8..0xFFC487E0`.
- `Dp_ExecuteJpegEncoding` builds exactly this block at `0x33080` before
  calling `IMPD_ExecuteJpegEncoding` (`0xFFA8A184..0xFFA8A258`).
- `RequestEncodeJpeg` reads `+0x00` as the EDMAC input mode:
  `0xFFC3BDF0..0xFFC3BE10` loads `[struct+0]`, accepts 0/1/2, and passes it
  to the EDMAC setup at `0xFFCAD3F0`.  That setup multiplies by `3/2`, `2` or
  `4` for modes 0, 1, 2, i.e. 12bpp, 16bpp and 32bpp.
- The Dp wrapper hardcodes `+0x00 = 1` because its DirectPrint source is
  16bpp.  The playback probe's decoded YUV is 12bpp, so the probe must use
  `+0x00 = 0`, not the Dp value.

The worker copies only `0x38` bytes into its local working block, then writes
quality 100 at local `+0x38` (`0xFFC48804`).  The caller's `+0x3C` pointer is
kept outside that copy and is used for the size result.

## Scale factors

`+0x1C/+0x20` select the encoded size relative to the source:

- `Pfil1 = 1`, `PreRes = 1`: full size;
- `Pfil1 = 2`, `PreRes = 2`: half size (same convention as decode).

`xxa/xya` are fixed-point factors; the Dp wrapper always uses `8,8` for a
1:1 encode.  `SetParameterEncodeJpeg` computes the output width/height from
`w/Pfil1` and `h/PreRes` (see `0xFFC3BB24`).  Use `8,8` unless deliberately
experimenting with the resampler.

## Input format

The encoder consumes the same packed YUV layout the hardware decoder returns.
`Dp_DecodeEncode` (`0xFFA9E04C`) proves this is the intended pairing: it runs
`Dp_JpegToYuvNew` and then feeds the resulting YUV to `Dp_YuvToJpeg`.  The
type-7 worker also computes the same buffer sizes as the type-1 worker.

This is now confirmed on hardware.  The decoder output and encoder input are
the same packed per-row format:

```text
one 6-byte group per 4 horizontal pixels in a row:
    U, Y0, V, Y1, Y2, Y3
row stride = width * 3 / 2
U/V are signed chroma, 0 = neutral
BaseW (+0x08) = luma width
+0x00        = 0 (12bpp)
```

The ROM-decoded 160x120 buffer was fed directly to the encoder and the
resulting JPEG matched the original test image, so no layout conversion is
needed between the two engines.

`BaseW` (`+0x08`) is the luma width/stride base, not the byte stride.  For a
160x120 image, allocate at least `160 * 120 * 3 / 2 = 28800` bytes.

The encoder output is currently 4:2:2 (picojpeg scan type 2, MCU 16x8), even
though the input is 12 bits/pixel.  `+0x00` is the input bytes-per-pixel mode,
not an output subsampling control; the output remains 4:2:2 for the modes
tested so far.

## Output and quality

- The JpCore path is expected to produce a complete baseline JPEG byte stream:
  SOI `FF D8` at the start and EOI `FF D9` at the end.  The decoder side of
  the same core writes `0xD9` explicitly (`0xFFCB17D0`), `Dp_ExecJpegEncodeCBR`
  reports a size from `+0x3C`, and `Dp_DecodeEncode` later scans the result
  for `FF D9`.  The probe verifies SOI/EOI on hardware.
- The type-7 worker starts at quality 100 and reduces the quality/size target
  only if the encoded result exceeds `Max`.  To control output size, set
  `Max`; the block's `+0x38` quality value is overwritten by the worker.
  The measured 160x120 results are 3,948 bytes (synthetic) and 4,122 bytes
  (ROM roundtrip) at the default 128 KiB cap, so `Max` was not the limiting
  factor.  The earlier 35,844-byte result was the invalid 16bpp read.
- The observed output is 4:2:2 (`PJPG_YH2V1`, MCU 16x8).  `+0x00` is the
  **input** bytes-per-pixel mode (12bpp/16bpp/32bpp), not the output
  subsampling.  The 12bpp ROM YUV buffer must use `input=0`.
- No EXIF APP1 is added by this path.  The result is a plain JPEG.  If the
  file must carry camera metadata, the caller must wrap/insert it.
- The encoder is baseline JPEG.  It is not the EnoJPEG4 progressive/decoder
  API.

## Entry points

### Recommended: type-7 queue job

This is the same shape as the production-validated decode probe:

1. `Dp_GetImagePlayDriverResource()` (`0xFFA8BDD8`) until `[0x4E98] != 0`;
2. ensure `IMPD_InitializeImagePlayDriver` (`0xFFC49C24`) has run and
   `[0x300A4] == 1`, `[0x30100] != 0`;
3. allocate the YUV input and the JPEG output;
4. allocate an `0x80`-byte request:
   ```text
   +0x00 0xFFC46B9C   ImagePlayer ops
   +0x04 7            encode job
   +0x08 0
   +0x0C callback
   +0x10 tag
   +0x14 0x40-byte type-7 block
   ```
5. `PostMessageQueue(0x30094, request, 0)`;
6. hold the driver until the callback fires; release afterwards;
7. read the size from `block[0x3C]` (or scan for `FF D9`), then save the
   buffer with `FIO_WriteFile`.

`IMPD_ExecuteJpegEncoding` (`0xFFC4AC6C`) is the ROM's own version of steps
4-5.  It requires the same handle rules as decode: non-zero, even, and
`[handle] == 1`.

### DirectPrint wrapper

`Dp_ExecuteJpegEncoding` (`0xFFA8A154`) is synchronous: it builds the block,
posts type 7, and waits on semaphore `[0x4EAC]` for 15 s.  The callback
`Dp_ExecJpegEncodeCBR` (`0xFFA8BC1C`) sets `[0x333A0]` to 0 or -1 and logs
the encoded size from `[0x33380]`.

It is less convenient than the queue path because its block is built from
Dp's static image object at `[0x35920]` and the result globals `0x33080`,
`0x33380`, `0x333A0`.  Use it only if you already drive the DirectPrint
pipeline.

### Capture encoders

`JpegEncodePath` (`0xFFBF9004`), `LVJpegEncodePath` (`0xFFBF9DB8`),
`DcfEncodePath` (`0xFFBF7D34`) and `RawEncodePath` (`0xFFBFD4F4`) also reach
JpCore, but they are part of the capture/LiveView state machine and expect
Canon's capture buffers, file handles and task/semaphore context.  They are
not a generic `yuv_to_jpeg()` API.

Those four addresses are the name strings, not code.  The LV wrapper is at
`0xFFBF9F44` (single-path variant `0xFFBF9DF8`); it selects the path context
and calls the encoder routine at `0xFFBFA0DC`.  The routine's qscale load is
`0xFFBFA110`; its arguments and the 10-entry quality table are described in
PITFALLS 17.14.

### Low-level JpCore

The JpCore encode setup is around:

| Address | Role |
|---|---|
| `0xFFCB1170` | JpCore encode register setup (quant/Huffman tables, window) |
| `0xFFCB2370` | JpCore encode start wrapper |
| `0xFFCBD728` | JpCore encode window/format registers |
| `0xFFCB1438` | JpCore interrupt/cleanup |
| `0xFFCB1BB4` | JpCore start/trigger used by capture and playback |
| `0xFFCBF63C`, `0xFFCBF7E4`, `0xFFCBE16C` | JPEG header/table programming |

These are harness-level functions.  Calling them directly means owning the
EDMAC channels, interrupt events and cache maintenance, so the type-7 queue
is the safer interface.

## Prerequisites and risks

- **Do not run in playback or during capture.**  Playback owns the
  ImagePlayer driver and the capture path owns JpCore.  Wait for shooting
  mode idle, as the decode probe does.
- **Hold the driver through the job.**  `Dp_GetImagePlayDriverResource` /
  `Dp_ReleaseImagePlayDriverResource` bracket the queue post and callback.
- **D-cache.**  Clean the input YUV before posting; clean/invalidate before
  reading the output and before `FIO_WriteFile`.
- **Input placement.**  The probe uses Canon `AllocateMemory` for the small
  YUV input and `fio_malloc` for the JPEG output, matching the decode
  probe's low-input/high-output layout.  If the engine rejects that, try both
  buffers in Canon memory.
- **`[0x2FE80]`.**  The `[PBJEN]` path uses the shared encoder context at
  `0x2FE80` (and `0x2FE90`/`0x2FE94`/`0x2FEA0`).  It is initialised by the
  firmware's encoder/capture subsystem, not by the Dp resource call.  If it
  is zero the request should fail rather than encode; the probe logs it
  indirectly through the callback status.
- **Unknown hang risk.**  The type-7 worker has a 3 s completion wait, but a
  bad input/output address can still make the DMA walk off.  Start with the
  embedded 160x120 probe, not a full-size frame.
- **No EXIF.**  A saved file is a valid JPEG but not a complete Canon
  camera file.

## Probe

`modules/romjpeg` has two hidden actions under `romjpeg.encode=1`:

```text
romjpeg.encode=1
romjpeg.encode_input=0      # block +0x00: 0=12bpp, 1=16bpp, 2=32bpp
romjpeg.encode_max=131072   # block +0x30: output cap in bytes
romjpeg.verify=0            # 0 = write JPG first, skip picojpeg verify
```

**These two probes force `+0x00 = 0`**, because both the synthetic frame and
the ROM decoder output are 12bpp packed.  `input=1` expects 16bpp data; using
it with a 12bpp buffer scrambles the image and can over-read the synthetic
buffer.  The probe logs a warning and clamps it to 0.  The old
`romjpeg.encode_fmt` key controlled `+0x34`, which is not the input mode.

Reboot, then **Debug -> ROM JPEG probe**:

- **Encode 160x120 queue** — synthetic per-row packed-YUV frame; horizontal
  luma ramp on the left, red/green/blue/white quadrants on the right.
- **Roundtrip decode -> encode** — decode the embedded 160x120 JPEG with the
  ROM decoder, keep its YUV buffer, and feed that exact buffer to the type-7
  encoder.  This is the decisive layout test.

Both actions:

1. check the IMPD task and acquire the driver;
2. post a type-7 request using the block above;
3. wait up to 5 s for the callback and release the driver;
4. log callback status, encoded size, SOI/EOI and the first bytes;
5. write `ROMJPEG_ENC.JPG` or `ROMJPEG_RT.JPG` **immediately**;
6. optionally decode the produced JPEG with picojpeg and log the five sample
   points (`romjpeg.verify=1`).  Verification is off by default because a
   previous run stalled during it before the JPG was written.

Expected log shape (after the layout fix):

```text
=== encode 160x120 queue (input=0 max=131072) ===
step: buffers yuv=... jpg=...
driver: [0x4E98]=... [0x300A8]=1
encode: yuv=... jpg=... max=131072 input=0
queue=... type=... count=...
post=0
wait=0 called=1 status=0 size=... total=... ms
jpeg: size=... magic=ffd8 end=ffd9
bin: B:/ROMJPEG_ENC.JPG ... bytes
verify: disabled (romjpeg.verify=0)
```

Interpretation:

- `status=0`, `magic=ffd8` and `end=ffd9` prove the encoder produced a JPEG;
  `bin:` confirms it reached the card.
- Inspect the saved JPG on a PC.  If the roundtrip matches the embedded test
  image, the encoder accepts the decoder's per-row buffer.  If it is
  scrambled, the encoder expects a different pack and `Dp_DecodeEncode` must
  convert.
- With `romjpeg.verify=1`, the picojpeg `scan` value identifies the output
  subsampling: `2` = `PJPG_YH2V1` (4:2:2, MCU 16x8).
- `status=9` is the worker error/timeout path.
- No callback means the queue/task/driver prerequisites are wrong; reboot
  before retrying.

## Core API and module integration

A future generic two-layer API is proposed in
[`ROM_ENCODING_GENERIC_ARCH_PROPOSAL.md`](ROM_ENCODING_GENERIC_ARCH_PROPOSAL.md).
The current code keeps the 450D-specific `jpeg_rom_*` API.

The implementation now lives in ML core, not in a module:

- `src/jpeg-rom.h` — portable API.
- `platform/450D.110/jpeg-rom.c` — 450D implementation.
- `platform/450D.110/features.h` defines `FEATURE_ROM_JPEG_ENCODER`.
- `platform/450D.110/Makefile.setup.default` builds `jpeg-rom.o`.

API:

```c
#ifdef FEATURE_ROM_JPEG_ENCODER

int jpeg_rom_encode_yuv(const uint8_t *yuv, int w, int h,
                        uint8_t *jpg, uint32_t max_bytes,
                        uint32_t *out_size);

int jpeg_rom_rgb_to_yuv_inplace(uint8_t *rgb, int w, int h);

int jpeg_rom_encode_rgb_inplace(uint8_t *rgb, int w, int h,
                                uint32_t alloc_bytes, uint32_t max_bytes,
                                int *out_w, uint8_t **jpg_out,
                                uint32_t *out_size);

#endif
```

Ports without the feature do not compile the implementation and do not define
the macro.  Modules guard JPEG output with `#ifdef FEATURE_ROM_JPEG_ENCODER`
and fall back to BMP-only output otherwise.  Picojpeg is decode-only, so it
is not an encoder fallback.

`jpeg_rom_encode_rgb_inplace()` is the module convenience path:

- converts RGB24 to the packed 12bpp YUV format **in place**;
- pads the width to a multiple of 4 and returns the encoded width in
  `out_w`;
- uses the free tail of the RGB allocation as the JPEG buffer;
- sets `max_bytes` to that tail (or a smaller caller cap).

The in-place conversion is safe because 4 RGB pixels (12 bytes) become 6 YUV
bytes, so the write pointer always stays behind the read pointer.

The JpCore/EDMAC input pointer should be 32-byte aligned.  Canon's own decode
buffers are aligned; ML `malloc()` is not guaranteed to be.  The module
writers therefore check for `JPEG_ROM_EALIGN` and, if needed, copy the RGB
image to an aligned scratch buffer before converting.  That copy is logged as
`aligned copy` and costs an extra `w*h*3` bytes temporarily; it can be
skipped for callers that allocate 32-byte-aligned accumulators.

### Safety blocking

`jpeg_rom_encode_yuv()` refuses to run when:

- `PLAY_MODE` is true;
- `RECORDING` is true;
- the ML menu is shown;
- `job_state_ready_to_take_pic()` is false (capture/card write busy).

It also refuses if the ImagePlayer driver is already held.  Callers may retry
`JPEG_ROM_EUNSAFE` after a short delay; the stacker/sharpstk writers do
30 x 100 ms.  A timeout sets a permanent "stuck" flag: reboot before further
encode attempts.

### stacker / sharpstk

With `FEATURE_ROM_JPEG_ENCODER` defined, both modules have an
**Output = BMP / JPEG / BMP+JPEG** menu option; otherwise the menu offers
BMP only:

- BMP remains the default and is unchanged;
- JPEG uses `jpeg_rom_encode_rgb_inplace()` on the final RGB accumulator;
- BMP+JPEG writes both files with the same number (BMP first, then JPEG);
- the JPEG has no EXIF; the existing TXT sidecar remains the metadata path;
- the written JPG dimensions can be up to 3 pixels wider than the source
  because of the multiple-of-4 padding (logged as `src` vs `jpg` width);
- encode failure does not fall back to BMP because the in-place conversion
  consumes the RGB buffer;
- the writers defensively append `.BMP`/`.JPG` if a generated path has no
  extension, including the case of a trailing dot.

The extension bug was real: the stacker log showed
`B:/DCIM/STK0000.` (a trailing dot and no extension).  The camera's
`snprintf` did not expand the final `%s` in
`"%s:/DCIM/%s%%04d.%s"`, so the pattern became `...%04d.`.  The fix is to
build the pattern with a literal extension
(`"%s:/DCIM/%s%%04d.JPG"` / `.BMP`) and to make the extension helper replace
an empty trailing extension rather than treating the dot as an extension.
Both `stacker` and `sharpstk` now do this.

The module writers log:

```text
[STACKER] jpeg: ... bytes WxH (N ms, src WxH, alloc N)
```

which gives encode time, output size and the RGB allocation used.

### Conversion optimization

The converter now averages the four RGB pixels first and computes U/V once
per group.  Since the JPEG YCbCr transform is linear, this is mathematically
equivalent to averaging per-pixel U/V, but removes most of the chroma
multiplications.  `platform/450D.110/jpeg-rom.o` is compiled with `-O2` like
picojpeg.

The luma bytes are identical to the old converter.  Chroma differs by at most
**1 LSB** (rounding), verified over 200,000 random 4-pixel groups.  The
previous measured conversion times were 49 ms (160x120), 117 ms (320x240) and
500 ms (640x480); the first optimization gave 19/105/414 ms.

A second pass removes the remaining stack traffic:

- the 4-pixel loop is manually unrolled with scalar `y0..y3`;
- each group is written with three aligned 16-bit stores
  (`U|Y0<<8`, `V|Y1<<8`, `Y2|Y3<<8`) instead of six byte stores;
- the generated code now uses `smlabb` for luma and `strh` for the output
  words, with no `yv[4]` stack spill.

The dedicated **Convert RGB->YUV benchmark** action measures only the
converter at 160x120, 320x240 and 640x480, three repeats, reporting min and
average.  Use it instead of the encode-size action when comparing converter
changes; the size action includes picojpeg decode/fill and hardware encode.

### L-size YUV allocation probe

The probe action **Test L YUV buffer** checks the premise for a YUV12
stacker accumulator:

- tries `malloc(4272 * 2848 * 3)` (the old 36 MB RGB size),
- tries `malloc(4272 * 2848 * 3 / 2)` (~18.2 MB YUV12),
- allocates YUV12 + a 4 MB JPEG tail,
- fills neutral gray and encodes it through the core hardware encoder,
- writes `ROMJPEG_L_YUV.JPG` and logs allocation/alignment, encode time and
  output size.

If the 18 MB allocation and L-size encode succeed, the Stacker Max/Average
accumulator can be converted to YUV12.  If the 36 MB allocation succeeds at
idle but the module still OOMs, the limit is total/fragmentation rather than
a single allocation size.

### Size test

The probe action **Encode RGB 160/320/640** uses the shared helper on:

- the embedded 160x120 JPEG decoded to RGB;
- the embedded 320x240 JPEG decoded to RGB;
- a synthetic 640x480 RGB pattern.

It logs conversion time, encode time, total time, RGB/YUV/JPEG buffer sizes
and writes `ROMJPEG_RGB160.JPG`, `ROMJPEG_RGB320.JPG`,
`ROMJPEG_RGB640.JPG`.  Use those numbers to scale expectations for a real
stack crop.

### 32bpp input-layout experiment

The probe also has **Encode 32bpp layouts** under `romjpeg.encode=1`.  It
posts type-7 jobs with `+0x00 = 2` (4 bytes/pixel) and tries these candidate
byte orders on a 160x120 test pattern:

```text
YUVs    Y, U, V, 0          signed chroma
YVUs    Y, V, U, 0
YUVu    Y, U+128, V+128, 0
YVUu    Y, V+128, U+128, 0
UYVs    U, Y, V, 0
BGRX    B, G, R, 0
RGBX    R, G, B, 0
XBGR    0, B, G, R
XRGB    0, R, G, B
BGR255  B, G, R, 255
```

Each result is written as `RJ32_<nn>.JPG`; the log records the return code,
encode time, output size and the five reference samples.  The first layout
that reproduces the original ramp/quadrant colours identifies the 32bpp input
format.  If none match, mode 2 is not a directly usable RGB/YUV444 path and
the validated 12bpp path remains the right choice.

Hardware result: **`UYVs` is the match** — bytes `U, Y, V, 0`, signed chroma.
The RGBX/BGRX layouts did not match, so mode 2 is YUV 4:4:4, not RGB.  The
output JPEG is still 4:2:2.

Memory cost matters: mode 2 reads 4 bytes/pixel, versus 1.5 bytes/pixel for
the current packed path.  Even if a layout works, stacker/sharpstk would need
a larger accumulator or an extra conversion buffer.

### +0x34 sweep

The probe action **Test +0x34 sweep** encodes the same 12bpp 160x120 frame
with `+0x34 = 0, 1, 2` and writes `RJ34_0.JPG`, `RJ34_1.JPG`,
`RJ34_2.JPG`.  It logs the picojpeg `mcu` and `scan` values for each output.

This field is confirmed not to be the input bytes/pixel mode; the sweep is to
determine whether it changes JPEG output subsampling, rotation, or another
encoder option.

Hardware result: **all three files are byte-identical**
(`md5 aee0ef3d600bc7128632b9237d14911a`), all 3,948 bytes, all with SOF
`2hx1v / 1hx1v / 1hx1v` (4:2:2).  For the tested 12bpp path `+0x34` is a
no-op; it is not the route to 4:2:0 output.  Output subsampling appears fixed
by the JpCore/table programming.

## YUV12 stacker accumulator

The L-size probe confirmed the memory premise on hardware:

```text
malloc RGB 36,499,968: failed
malloc YUV 18,249,984: ok
malloc YUV + 4 MB tail: ok
L yuv encode: 238,221 bytes in 166 ms, 4272x2848
```

So the old full-frame RGB accumulator is outside the allocator's practical
range, while the YUV12 representation plus a JPEG tail fits.

Stacker **Max**, **Min**, **Average**, **Sum**, **Screen**, **Trails** and
**Zones** now accumulate packed 12bpp YUV instead of RGB:

- full-frame L accumulator: ~18 MB instead of ~36 MB;
- BMP output converts YUV to RGB row-by-row (`stacker_write_bmp_yuv`);
- JPEG output feeds the hardware encoder directly
  (`stacker_write_jpeg_yuv`), without an RGB conversion;
- the accumulator is allocated 32-byte aligned with a small header so
  `free()` still works;
- The picojpeg Focus and HDR Fuse paths still use RGB and keep their old
  memory costs.  Hardware Focus and HDR decode YUV12 from the ROM and convert
  one row at a time to RGB for the score/weight map.
- Hardware Median keeps decoded YUV12 frames and caps the count by available
  memory; the picojpeg Median path remains thumbnail-only.
- Zones uses this YUV12 accumulator and zone-group copy in both the hardware
  decoder path and the picojpeg full-resolution path; the old RGB24 zone
  buffer is gone.

Max and Min apply the extreme per YUV component.  For mixed-colour highlights
the chroma can differ slightly from an RGB per-channel result; Average is
mathematically equivalent up to 8-bit rounding.  Sum and Screen add luma with
saturation and keep chroma as a running mean.  Trails multiplies the previous
luma by `stacker_trail_decay` before taking the new maximum and keeps the
chroma of the winning 4-pixel group.

## Reproduce the static analysis

```sh
cd investigations/rom-jpeg

./rommap.py func 0xFFC49EA0           # IMPD ExecuteJpegEncoding string
./rommap.py disasm 0xFFC4AC6C 0xFFC4AD74
./rommap.py disasm 0xFFC48648 0xFFC48A10
./rommap.py disasm 0xFFC3BB24 0xFFC3BC00
./rommap.py disasm 0xFFC3BC00 0xFFC3C220
./rommap.py disasm 0xFFC498E4 0xFFC49984
./rommap.py disasm 0xFFA8A154 0xFFA8A2BC
./rommap.py disasm 0xFFA9F824 0xFFA9F86C
```

Key strings:

```text
0xFFC49EA0  [IMPD] (PUB) ExecuteJpegEncoding %d
0xFFC48594  [IMPD] StartEncodeJpeg %d
0xFFC485B0  [IMPD] JpgAdd:0x%lx Max:%ld Qscale:%ld
0xFFC485D8  [IMPD] Pfile:%ld PreRes:%ld xxa:%ld xya:%ld
0xFFC3BAFC  [IMP][PBJEN] SetParameterEncodeJpeg %d
0xFFC3BBB4  [IMP][PBJEN] RequestEncodeJpeg %d
0xFFC3BBE0  ../PlayBack/EncodeJpegPath.c
0xFFCB2918   jp56_firmware build#0100 2007/02/19 ...
0xFFCB3B12   jp56_jpeg rev3.31 2007/02/19 ...
```

## Open questions for hardware testing

1. Does the encoder ever emit 4:2:0/4:4:4, or is the 4:2:2 output fixed?
   How does `Max` map to JPEG quality and file size?
2. How do 320x240 and 640x480 encode times and memory use scale?
3. Can a full-size 4272x2848 frame be encoded within the camera's free RAM,
   or is tiled encoding required?
4. Is the file-backed stability problem from the decoder related to the same
   cache/EDMAC issue, or only to the card-door auto-off path?
5. Is the encode path stable across repeated jobs and card-door auto-off?
