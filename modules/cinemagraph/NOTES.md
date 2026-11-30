# cine - phase 1 notes

Status: **builds and links; no on-camera run yet** (2026-11-14).

The loadable module is `cine.mo` (module names are limited to 8 characters).
The directory is `modules/cinemagraph/`.

## What it does

Reads a folder of tripod JPEGs, keeps the Start frame (or a chosen Background
frame) as a frozen background, composites a chosen band or centred rectangle
from each frame, encodes the result with the 450D ROM JPEG encoder, and writes
an MJPEG AVI.

Phase 1:

- Folder source: S-size JPEGs only; or AVI source: MJPEG (mj_rec).
- Full-frame output.
- Top/bottom/left/right edge bands, or a centred rectangle.
- Sizes 1/2, 1/4, 1/8, 3/4, 5/6.
- Feather 0/8/16/32 px.
- Simple repeat (no crossfade/palindrome).
- Optional Tween 1-3 blended intermediate frames in Folder mode.
- Start frame: 0 = auto, Folder file number or AVI 1-based frame index.
- Background frame: 0 = same as Start; otherwise a separate frozen frame from
  the same folder/AVI.
- Length: 1/2/3/5 s or Custom; default 1 s.
- AVI only; stills/source AVI kept.

## Pipeline

```
scan folder
  -> Start or Background frame -> picojpeg -> YUV12 background
  -> each output frame -> picojpeg -> YUV12 current
  -> copy background outside the band, keep current inside
  -> feather the edge
  -> jpeg_rom_encode_yuv()
  -> cine_avi_append_mem()
  -> cine_avi_finish()
```

The decode loop is adapted from `stacker_process_full_jpeg()`: picojpeg
decodes one MCU at a time and writes packed YUV12 directly.  No full RGB
frame is allocated.  The loop yields every 1024 MCUs and the composite every
256 rows.  `msleep(1)` costs about one 100 ms system tick on this port; the
earlier 64-MCU cadence made a 32-frame S run take ~13 minutes.  The current
cadence keeps the UI responsive without dominating the build time.

The encoder is the core API `jpeg_rom_encode_yuv()` (`src/jpeg-rom.h`,
`platform/450D.110/jpeg-rom.c`).  It is the validated type-7 hardware encoder,
not the hardware decoder.  No ROM patch and no LiveView buffers are used.

Progress and errors are shown on the 450D bottom status strip through
`statusbar_message()`: scan, queue, decode/encode frame counters, completion
and failures.  The strip is cleared on module unload.

## Memory (S Fine 2256x1504)

- background YUV12: ~5.1 MB
- current YUV12: ~5.1 MB
- source JPEG buffer: ~1-2 MB
- encoded JPEG buffer: 2 MB
- Tween: two band buffers, up to ~2.5 MB each for a 1/2 edge band
- peak without Tween: roughly 13-15 MB
- peak with Tween: roughly 18-19 MB for a 1/2 edge band

M Fine is not supported in phase 1: two M YUV12 frames alone are ~19 MB,
before source/output buffers.  L is not needed.  AVI source is 848x560 and
uses much less memory.

## Region definitions

Top/bottom are full-width bands.  Left/right are full-height bands.  Centre
is a centred rectangle with both dimensions divided by the size.  Geometry is
snapped to 4-pixel boundaries because YUV12 groups are 4 pixels wide.

## Frame selection

The module scans JPEG SOF headers and picks the **newest contiguous run** of
S-size frames, then uses the newest N of that run.  This avoids an older L/M
sequence at the start of the same folder being mixed into the build.

## Start and Length

`Start` is the first output frame: Folder uses the JPEG file number, AVI
uses a 1-based frame index.  `0` keeps the automatic behavior.  `Background`
is separate: `0` means same as Start; otherwise it selects the frozen clean
frame from the same folder/AVI.  The Background frame does not have to be part
of the output and must match the Start dimensions.

`Length` is the target playback duration.  Output frames = FPS * seconds.
Folder uses the `FPS` menu; AVI uses the movie's own frame rate.  With Tween T,
the source count N is chosen so `N + (N-1)*T` is close to the target.
`Custom` uses the `Frames` menu instead.  Output is capped at 256 frames, and
a short source makes the actual loop shorter than requested.

## AVI source

`Source = AVI` reads an MJPEG AVI from `B:/DCIM`, normally `MJ000001.AVI`
from `mj_rec`.  The reader finds the `movi` fourcc, walks the chunks, and
takes `00dc`/`00db` JPEG frames.  It uses the Start or Background frame as the
background and the AVI's own frame rate (from `dwMicroSecPerFrame`) when valid.
`mj_rec` at 848x560 gives genuinely smooth motion; Folder stills cannot.

## Tween experiment

`Tween = 1/2/3` in Folder mode inserts 1-3 intermediate frames between each
pair of source frames.  Only the moving band is blended; the frozen
background is unchanged.  It is a dissolve, not true motion interpolation:
good for water/smoke, prone to ghosting on rigid objects.  It is disabled
for AVI source.  Output frame count is capped at 256, so Folder + Tween uses
fewer source frames.

## Scanner notes

- The DCIM listing is collected first and closed before any subfolder is
  opened.  Opening a subfolder while the parent handle is still open can skip
  entries on this port.
- The 450D can report DCIM subdirectories with mode `0x22` instead of the
  `0x10` directory bit.  The scanner accepts mode `0x22` and a numeric Canon
  folder name as fallbacks, then tries to open it.
- Directory paths are tried with and without a trailing slash; some VxWorks
  FAT builds accept only one form.
- Names are trimmed of trailing spaces/slashes before parsing.
- The main menu is Build video / Status / Options / Effects / Advanced /
  Cancel.  Options contains Type, Folder, AVI file, Start, Background,
  Rescan, Position, Size, Length, Frames and FPS.  Effects contains Feather
  and Tween.
- AVI scanning is recursive under B:/DCIM up to two levels, like
  `mjplay_scan_avi_dir()`, so AVIs in VIDEOS/TIMELAPSES/CINE are found.
- Empty DCIM folders are kept in the list and show `(0)`; selecting one gives
  the explicit `need 2+ JPEGs` error.
- `CINE.LOG` is written when Advanced > Log = ON, under `ML/LOGS`, including
  scan candidates, folders with no JPEGs, AVI paths, and build phases.

## Encoder safety

- The worker waits for the ML menu to close before card I/O and encoding.
- `jpeg_rom_encode_yuv()` refuses to run in playback, recording, with the
  menu open, or while the camera is not ready for a picture.
- `JPEG_ROM_EUNSAFE` / `JPEG_ROM_EBUSY` are retried for up to 3 s.
- `JPEG_ROM_ETIMEOUT` is permanent until reboot.  The module stops, keeps the
  AVI frames already written, and warns on the Status row.
- No allocations or card I/O in `cine_init()`.

## Hardware JPEG path

A native build defaults `cine.hw_jpeg=1`, which decodes source frames with
the ROM decoder.
The worker selects one backend per boot and never falls back to picojpeg.

- Folder: the Start or Background frame is decoded into `bg_img`, copied into
  a stable YUV12 background buffer, and `bg_img` is freed.  Output frames are
  decoded into a temporary image, composited in place, encoded, and freed.
  This keeps the peak to background + one current frame and stops the ROM
  decoder from reusing the frozen frame's allocation.
- AVI: same approach for 848x560 MJPEG frames.
- `cine.hw_scale` 0 = auto, otherwise 1/2/4/8.  `cine.hw_max_kb` defaults to
  4096; auto then picks scale 2 for S stills.  A full S decode needs
  `hw_max_kb=8192` and `hw_scale=1`.
- Scaled width must stay a multiple of 4 for the YUV12 layout; unsupported
  sizes abort cleanly.
- The output AVI takes the decoded dimensions, so scale 2 produces an
  1128x752 folder cinemagraph rather than 2256x1504.

## Test plan
1. Load `cine.mo` with a matching `.sym`; check Shoot -> Cinemagraph.
2. Put an S-size tripod sequence on the card.
3. Rescan folders, choose the folder, Build video.
4. Verify `CINE_xxxx.AVI` with `ffprobe`/VLC: full size, only the band moves.
5. Repeat for Top/Bottom/Left/Right/Centre and 1/2, 1/4, 1/8, 3/4, 5/6.
6. Check the feather (0/8/16/32) and simple-repeat playback.
7. Record an mj_rec 848x560 AVI, set Source = AVI, choose it, Build video.
8. Try Tween 1/2/3 on a river folder; compare smoothness and ghosting.
9. Open the ML menu during a run: worker pauses, resumes on close; LED blinks.
10. Test Cancel, card-full, encoder timeout and module unload.
11. Run 32 frames repeatedly and check memory stability.
12. Do not attempt M until a measured allocation test passes.

## Future

- crossfade loop (better than palindrome for water/smoke);
- optional output crop/resize for M;
- ROI-only picojpeg IDCT/colour skip outside the band;
- automatic clean plate/temporal median and translation alignment;
- PC helper to convert the AVI to GIF/MP4/WebM for auto-loop playback.
