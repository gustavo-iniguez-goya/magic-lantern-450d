# Cinemagraphs from tripod stills - feasibility and phase 1

Status: **phase-1 module implemented as `modules/cinemagraph` (`cine.mo`)**.
No on-camera run yet (2026-11-14).
Scope: on-camera cinemagraph from a folder of tripod stills.

## Verdict

- **The hardware JPEG decoder is not used.** File-backed IMPD decode is not
  production-safe on this port.
- **Encoding is solved.** The ROM type-7 encoder is validated and exposed as
  the core API `jpeg_rom_encode_yuv()` (`src/jpeg-rom.h`,
  `platform/450D.110/jpeg-rom.c`).
- **Phase 1 is implemented:** picojpeg decodes the stills or MJPEG AVI
  frames directly into packed YUV12, the Start (or chosen Background) frame
  becomes the frozen background, a feathered band or centred rectangle is
  composited from each frame, the ROM encoder produces JPEG frames, and the
  existing AVI layout is written from RAM.
- **Phase-1 scope:** Folder source (S-size JPEGs) or AVI source (mj_rec
  848x560), full-frame output, simple repeat, optional Tween experiment in
  Folder mode, AVI only.
- **M and L are deferred.** Two M YUV12 frames plus source/output buffers
  exceed the safe memory range. L is not needed for this feature.
- **Looping is the defining behaviour.** The AVI content loops, but AVI has
  no standard infinite-loop flag; convert to GIF/MP4/WebM on a PC if
  auto-loop playback matters. GIF is common but is not the definition.
- **Motion cadence remains a capture limitation.** 1-second intervalometer
  stills are choppy; continuous drive or a short interval gives better motion.

## What a cinemagraph actually needs

A cinemagraph is not just a looping video. Each output frame must contain:

1. a **static background** that is identical (or nearly identical) in every
   frame, so the scene appears frozen;
2. a **moving region** taken from the current source frame;
3. a **mask/alpha edge** that hides the seam;
4. a **seamless loop** (crossfade, palindrome, or a genuinely periodic
   segment).

That means the module must, for every frame:

```
decode JPEG -> mask/composite -> encode JPEG -> append to AVI
```

The byte-copy `tl_video` module deliberately does none of that: it is a
file-to-file converter (`PITFALLS.md` 8.1, `NOTES.md` "Why stills, not
continuous sensor capture").  The cinemagraph feature therefore lives in a
separate module.

## Why the existing writer cannot fake it

- `tl_avi_append_jpeg()` writes one full JPEG per `00dc` chunk. It never
  looks at pixels; it only parses the SOF dimensions of the first frame.
- AVI/MJPEG has no per-frame mask, alpha, or "region of interest" field that
  ordinary players honour. Multiple video streams are not a cinemagraph.
- JPEG is not a tile container. In baseline JPEG the entropy-coded MCU stream
  is sequential and DC predictors are shared across blocks. Copying a
  rectangle of compressed blocks from another JPEG would require parsing and
  re-encoding the entropy stream, which is a codec project of its own.
- Rewriting only the AVI header or timestamps does not freeze the background.

So there is no cheap byte-copy trick. Either the module produces composited
frames, or the work happens on a PC.

## Constraint inventory

### Capture cadence and source quality

- The 450D has no electronic/silent shutter and no movie mode. Outside
  LiveView the mirror cannot stay up between stills (`PITFALLS.md` 5.7).
- The intervalometer's normal minimum non-zero interval is 1 second
  (`src/shoot.c`, `interval_time`); `dt == 0` is "crazy mode" and uses
  `take_fast_pictures()`, i.e. a burst, not a stable frame clock
  (`PITFALLS.md` 16.3).
- A 3-second loop at 8 fps needs 24 frames. From 1-second stills that is
  24 seconds of real time compressed into 3 seconds, i.e. an 8x speed-up;
  playing it at 1 fps to preserve timing is choppy. Smooth natural-speed
  motion and a smooth 24 fps loop are both impossible from stills.
- The only continuous colour source is the LiveView JPEG buffer, 848x560,
  already used by `mj_rec` (`PITFALLS.md` 7.1, 15.3). It gives smooth motion
  but low resolution, and needs the ROM patch and LV buffers. `mj_rec` writes
  a 24/25/30 fps AVI header; the actual capture rate is Canon's LV rate.

### Decode

- **picojpeg2** is the production-safe decoder (`PITFALLS.md` 3.18, 15.9).
  Full decode is slow: the focus-peaking notes measure 7-11 s for a 12 MP
  JPEG. An S Fine frame is about 1/3.6 of that, so roughly 2-3 s per frame.
  Its reduced modes are 1/8 colour (`reduce=1`) or 1/4 luma-only
  (`reduce=2`); there is no 1/4 or 1/2 colour mode.
- **EnoJPEG4** is a memory-buffer ROM decoder with a clean API and scaled
  colour output: 1/8, 1/4, 1/2 (`eno-jpeg4.md`).  It is not used by phase 1;
  picojpeg is the production decoder and the S-size target does not need it.
- **IMPD hardware decode** is fast and its one-shot file path is now validated
  on the 450D from 640x480 full scale through a real 4.4 MB 4272x2848 file at
  scale 2, with Trash after every run and a full-scale card-door cycle.  The
  earlier menu/Trash freeze was the Canon low-memory JPEG copy, removed in
  favour of a direct PackMemory source.  It is not yet integrated into
  production modules, and picojpeg remains the fallback
  (`modules/romjpeg/PLAYBACK_PIPELINE.md`).
- Do not allocate a full-res plane casually: `bolt_det` hit a hard camera
  error while trying to keep a full 12 MP luma plane
  (`PITFALLS.md` 17.3, `modules/bolt_det/NOTES.md`).

### Encode

- **Encoding is implemented and hardware-validated.** The type-7 ROM encoder
  is wrapped by `jpeg_rom_encode_yuv()` in `src/jpeg-rom.h`.  It takes packed
  12bpp YUV, produces a baseline JPEG in a caller buffer, and is fixed at
  4:2:2 output.  It has no EXIF/APP1.
- This is the same encoder used by `stacker` and `sharpstk`.  The 450D
  `cine` module uses it directly; it does not use `Dp_YuvToJpeg` or the
  capture/LiveView encode paths.
- The encoder refuses to run in playback, recording, with the ML menu open,
  or while the camera is not ready for a picture.  A timeout is permanent
  until reboot; callers must stop and warn.

### Memory

Approximate frame sizes (RGB unless noted):

| Source | Full | 1/2 | 1/4 | 1/8 |
|---|---:|---:|---:|---:|
| S Fine 2256x1504 | 10.2 MB | 2.5 MB | 0.64 MB | 0.16 MB |
| M Fine 3088x2056 | 19.0 MB | 4.8 MB | 1.19 MB | 0.30 MB |
| L Fine 4272x2848 | 36.5 MB | 9.1 MB | 2.28 MB | 0.57 MB |

- The implemented S-size module uses picojpeg MCU streaming directly into
  YUV12, so it never keeps a full RGB frame.  It needs two YUV12 frames
  (about 10.2 MB), a source JPEG buffer (about 1-2 MB) and a 4 MB encoded
  JPEG buffer.  Peak is roughly 15-17 MB, which is within the measured range.
- M Fine needs two ~9.5 MB YUV12 frames plus buffers, which is above the safe
  range.  Defer M until a measured allocation test or a reduced-output mode
  exists.  L is not needed for this feature.
- 1/8-scale modes are not used by phase 1; they were only an earlier
  fallback idea.

### Mask, alignment and loop

- There is no on-camera image editor. The menu can offer a fixed rectangle
  (centre/size), but arbitrary shapes need an external mask or automatic
  motion detection.
- Automatic masking is feasible at reduced resolution: decode a 1/8 luma
  plane per frame, compare with a clean plate or temporal median, threshold,
  dilate and feather. This is cheap (about 0.16-0.57 MB per 1/8 plane).
- A tripod is mandatory. Even then, mirror slap, exposure flicker and small
  shifts will show. A translation-only alignment pass at 1/8 is possible but
  adds code. Locking exposure/WB/focus is more important.
- The loop must be chosen or blended. A palindrome is easiest but reverses
  motion (bad for water/smoke). A crossfade of the last/first N frames is
  better but needs per-pixel blending in the moving region.

### Output

- The AVI writer itself is reusable: header, `idx1`, split and finalize are
  independent of the frame source.
- `cine_avi_append_mem()` writes a JPEG straight from RAM; the header, index,
  split and finalize logic is the same AVI 1.0 layout as `tl_video`.
- A short loop is far below the 1.9 GB AVI 1.0 limit, so splitting is not a
  concern (`PITFALLS.md` 7.4).

## Feasibility tiers

| Route | Verdict | Why |
|---|---|---|
| On-camera S-size, folder source | **Implemented** | `modules/cinemagraph` (`cine.mo`): picojpeg -> YUV12, composite, ROM encode, MJPEG AVI |
| PC-side render from current stills/AVI | **Yes, still useful** | Clean plate, automatic mask, stabilisation, crossfade, GIF/MP4/WebM |
| On-camera M-size | **Deferred** | Two YUV12 frames plus buffers exceed the safe memory range |
| On-camera L-size | **No** | Not needed; memory and encode cost are unnecessary |
| On-camera real-time | **No** | LV is 848x560; decode+composite+encode cannot keep up with 24-30 fps |
| LiveView 848x560 source + PC render | **Maybe** | Smooth motion, but needs `mj_rec` ROM patch/buffers and is low resolution |

## Implemented phase 1

The module lives in `modules/cinemagraph/`; the loadable file is `cine.mo`
(module names are limited to 8 characters).  It is a separate module and does
not depend on `tl_video`, `stacker` or `mj_rec`.

Pipeline:

1. **Source:** a DCIM folder of tripod JPEGs, or an MJPEG AVI from DCIM
   (normally `MJ000001.AVI` from `mj_rec`).  No intervalometer arming and no
   property changes.  S-size is the supported still target; AVI is normally
   848x560.
2. **Background:** the Start frame (or a separate Background frame) is decoded
   into a YUV12 buffer and kept.
3. **Current frame:** each output frame is decoded with picojpeg, MCU by
   MCU, directly into a second YUV12 buffer.  No full RGB frame is allocated.
4. **Region:** top/bottom/left/right are full-width or full-height bands;
   centre is a centred rectangle.  Sizes are 1/2, 1/4, 1/8, 3/4 and 5/6.
   Geometry is snapped to 4-pixel boundaries for the YUV12 groups.
5. **Composite:** copy the background outside the band, keep the current
   frame inside it, and blend a feathered edge.  The output starts at the
   Start frame, which is decoded separately when Background differs.
6. **Optional Tween (Folder only):** blend 1-3 intermediate frames between
   source frames.  This is a dissolve, not true motion interpolation.
7. **Encode:** `jpeg_rom_encode_yuv()` produces a baseline 4:2:2 JPEG.
8. **Append:** the AVI writer writes the JPEG from RAM into `CINE_xxxx.AVI`
   and fills the `idx1` index.

Menu:

```
Shoot -> Cinemagraph
  Build video
  Status
  Options >
    Type:       Folder / AVI
    Folder:     <combobox>
    AVI file:   <combobox>
    Start:      0 = auto / file number / frame index
    Background: 0 = same as Start / file number / frame index
    Rescan
    Position:   Top / Bottom / Left / Right / Centre
    Size:       1/2 / 1/4 / 1/8 / 3/4 / 5/6
    Length:     1 s / 2 s / 3 s / 5 s / Custom
    Frames:     16 / 24 / 32 / 48 / 64 / All
    FPS:        8 / 10 / 12 / 15 / 24 / 25 / 30
  Effects >
    Feather:   0 / 8 / 16 / 32 px
    Tween:     OFF / 1 / 2 / 3
  Advanced >
    Log:       OFF / ON
    HW JPEG:   OFF / ON
    HW scale:  Auto / 1 / 2 / 4 / 8
  Cancel
```

Loop length is `output frames / FPS`.  `Length` sets the target duration:
Folder uses the `FPS` menu, AVI uses the movie's own rate.  With Tween T,
the source count N is chosen so `N + (N-1)*T` is close to the target.
`Custom` uses the `Frames` menu.  Output is capped at 256 frames.

`Start` is the first output frame: Folder uses the JPEG file number, AVI uses
a 1-based frame index; 0 is automatic.  `Background` is the frozen frame:
0 means same as Start; a positive value picks a separate frame from the same
folder/AVI.  It must match the Start dimensions and need not be part of the
output.

Phase 1 uses a simple repeat.  Crossfade and palindrome are not implemented
yet.  AVI source uses the movie's own frame rate; Tween is ignored there.
The AVI scan is recursive under `B:/DCIM` (depth 2), like `mjplay`.

## Hardware test gates

1. **Module load and menu.** Load `cine.mo` with a matching `.sym`; confirm
   Shoot -> Cinemagraph appears and the camera stays stable.
2. **Folder scan.** Put an S-size sequence on the card, run Rescan folders,
   choose it, and confirm the folder list and selection.
3. **One-frame composite.** Build a short sequence with Position = Centre,
   Size = 1/2, Feather = 16.  Check the output AVI on a PC: full size, only
   the centre moves, background frozen.
4. **Edge bands.** Repeat for Top/Bottom/Left/Right and 1/2, 1/4, 1/8,
   3/4, 5/6.
5. **Tween experiment.** Try Tween 1/2/3 on a river sequence; check smoothness
   and ghosting.
6. **AVI source.** Record an mj_rec 848x560 AVI, set Source = AVI, select the
   file, and build.  Confirm smooth 24/25/30 fps output at 848x560.
7. **Start/Background.** Build with Start and Background set to different
   frames (both directions, Folder and AVI).  Confirm the output starts at
   Start, the background stays frozen, and a missing or wrong-size background
   reports an error.
8. **Encoder safety.** Open the ML menu during a run; the worker should pause.
   Check for `Err99`, leaks and card-door auto-off.  A timeout must stop the
   run and require a reboot.
9. **Memory/stability.** Run 32 frames at S repeatedly and check the memory
   log; repeat with Tween.  Do not attempt M until a separate allocation test
   passes.
10. **Cancel/unload.** Cancel mid-run and unload the module; the AVI should be
    finalized with the frames written so far and no task should remain.

## Recommended next steps

1. **Run the hardware test gates above.**  The code builds, but no on-camera
   run has happened yet.
2. **Tune the decode/encode time** with the `CINE.LOG` timestamps.  If S is
   too slow, the next optimization is to skip IDCT/colour work for MCUs that
   are fully outside the band in picojpeg.
3. **Add crossfade loop** once the simple-repeat output is verified.  For a
   river, crossfade is better than palindrome.
4. **Add a PC GIF/MP4 helper** if auto-loop playback is needed.  AVI has no
   standard infinite-loop flag.
5. **Defer M/L** until memory is measured; the phase-1 target is S.

## PC-side recipe (sketch)

Input: `TL_xxxx.AVI` or the source `IMG_xxxx.JPG` files.

1. Decode frames to a working resolution (the source can stay at L; the
   output can be 1080p or smaller).
2. Compute a temporal median background over a window that excludes the
   moving subject, or use a separately shot clean plate.
3. Build a mask per frame from `abs(frame - background) > threshold`, then
   blur/dilate/feather it. Alternatively paint one mask and reuse it.
4. Composite each frame: `out = background * (1-mask) + frame * mask`.
5. Trim to a periodic segment, then crossfade the end into the start (or
   reverse for a palindrome).
6. Encode H.264/VP9/WebM. Keep the stills; do not delete them until the
   render is verified.

`ffmpeg` has `maskedmerge`, `overlay`, `tblend` and `loop`, but a small
Python/OpenCV script is easier for median background, mask cleanup and
crossfade. The module's AVI is standard MJPEG and needs no special handling.

## Open questions

- How long does an S-size picojpeg decode plus ROM encode take per frame on
  hardware?  The module logs each frame to `CINE.LOG` when enabled.
- Does the composite/first-frame background look stable with real tripod
  stills, or is a translation/exposure correction needed?
- How much free large-block memory is actually available with the module
  loaded and the card idle?
- Is 1-second still capture stable enough for a pleasing loop with locked
  exposure, or is continuous drive required?
- Would a PC-side crossfade/GIF helper be more useful than adding crossfade
  to the camera module?

## References

- `modules/cinemagraph/` - phase-1 implementation (`cine.mo`).
- `modules/cinemagraph/cine_pipeline.c` - picojpeg -> YUV12, composite,
  encode, append.
- `modules/cinemagraph/cine_avi.c` - memory-frame MJPEG AVI writer.
- `src/jpeg-rom.h` - validated ROM JPEG encoder API.
- `platform/450D.110/docs/ROM_JPEG_OPTIMIZATIONS.md` - encoder and YUV12
  helpers.
- `platform/450D.110/docs/PITFALLS.md` 3.18, 5.7, 7.1, 7.4, 8.1, 8.3, 15.9,
  17.2, 17.3.
- `platform/450D.110/docs/investigations/rom-jpeg/ROM_ENCODE.md` - type-7
  block layout and hardware results.
- `modules/stacker/stacker_jpeg.c` - picojpeg MCU-to-YUV12 streaming pattern.
- `modules/stacker/stacker_jpeg_hw.c` - ROM-decoder equivalents and the
  hardware median/robust combiner.
- `modules/bolt_det/NOTES.md` - temporal median and full-res plane warning.
