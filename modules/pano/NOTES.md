# pano - multi-frame panorama merge

Status: **first implementation; hardware validation pending.**

Directory: `modules/pano`
Module name: `pano`
Output: `pano.mo`
Menu: `Shoot -> Pano`

The former LiveView capture-guide module is archived in `modules/pano_old`.
Internal functions use the `pano_*` prefix; the module, menu and output use
`pano`.  Configuration keys are `pano.*` and the log stays
`B:/ML/LOGS/PANO.LOG`.

## Goal

Merge the newest 2-6 JPEGs under `B:/DCIM` into one reduced-resolution
image, so a panorama can be checked or shared without a PC.  This is a proof
image.  It does not replace Hugin/PTGui/ICE.

## Why multi-frame / models

Single-row pans of 2-6 frames are supported in four directions: L to R,
R to L, Up to Down and Down to Up.  Consecutive frames are measured pairwise,
so no global bundle adjustment is needed.  Two models are available:

- **Translation**: the original shift-and-feather path.  It is the default
  and the safe fallback for non-nodal or handheld captures.  It handles both
  horizontal and vertical pans.
- **Cylindrical**: a rotation about the vertical axis through the nodal
  point.  It needs a level tripod and a known focal length.  Horizontal only;
  a vertical direction forces Translation.

Cylindrical geometry:

- `f_px = focal_mm * w / 22.3` for the 450D APS-C sensor;
- `phi_half = atan((w / 2) / f_px)`;
- `Theta[k]` is the accumulated pan angle of frame k; `Y[k]` its vertical
  placement;
- output covers `phi in [-phi_half, Theta[last] + phi_half]`;
- frame k: `sx = cx + f_px * tan(phi - Theta[k])`,
  `sy = cy + (y - out_cy) / cos(phi - Theta[k]) + Y[k]`.

This removes the horizontal keystone/scale error and applies the vertical
cylindrical bow.  Lens distortion and horizon roll are not corrected.  The
per-column maps are fixed-point Q16; the per-pixel loop uses only integer
multiply/shift and the feather blend (PITFALLS 3.21).

The output is a cylinder, so the valid vertical range is narrower at the
frame edges.  The top/bottom corners can be black; `Crop = Auto` removes the
largest common uncovered range after all frames are placed.

## Portrait orientation

The 450D usually stores a portrait shot as a landscape pixel array with an
EXIF `Orientation` tag (6 or 8).  `pano` reads the tag and rotates the decoded
frame to the displayed orientation before measuring the pan.

- Orientations 6/8 (and transpose 5/7) swap the image axes.  The rotated
  frame width then corresponds to the short sensor side, so cylindrical
  `f_px` uses `sensor_width_um * pixel_h / pixel_w` (about 14.9 mm for the
  450D) instead of 22.3 mm.
- 180-degree, mirror and no-rotation cases keep the sensor width.
- All frames in a sequence must have the same stored size.  Orientation,
  focal length and sensor width come from the newest usable EXIF record;
  disagreeing orientation tags are logged and the newest value is used.
- The archived `pano_old` LiveView guide is not rotated; this is a `pano` stitching
  feature only.
- The frame is decoded **directly into the displayed orientation** (pico MCU
  write and ROM YUV→RGB copy both use the same coordinate map).  There is no
  rotation temporary and no free/reallocate of a full frame.  That also
  removes the allocation pattern that let the 450D shoot allocator reuse a
  freed frame address for a larger canvas and overlap a live frame.
- `pano_stitch()` additionally checks that the canvas range does not overlap
  any source frame.  An overlap is logged and the run retries at a lower
  scale instead of compositing into a live frame.

## Source scan

`pano_scan_last2` does not trust `get_dcim_dir()` alone.  It scans
`B:/DCIM` and its numeric subfolders, keeping the newest JPEGs by
(folder, file number), and falls back to `get_dcim_dir()` if the tree cannot
be opened.  Directory opens try the path both with and without a trailing
slash because some VxWorks/Canon FS states accept only one form.  Numeric
entries are tried even when the directory bit is absent (same FAT quirk as
`pano`).

The output is written next to the newest source frame, not necessarily in
`get_dcim_dir()`.  This avoids writing into a stale or empty current folder.

`pano` uses named error codes (`P2_ERR_*`) instead of bare negative numbers,
and logs the failing path.  The log and status strings avoid `%u`/`%lu`:
Canon's `vsnprintf` does not implement them (PITFALLS 4.8), so timings use
`%d` with an explicit cast.

## Decode paths

There is one JPEG backend per boot on this port.

- If `FEATURE_ROM_JPEG_DECODER` is built and the backend is ROM or free, use
  `jpeg_rom_decode_file(path, 2/4/8, ...)`.  A ROM build defaults the menu to
  ROM and `Auto` claims ROM when the backend is free.  This is fast and gives
  about
  1068x712 for L at scale 4.  The hardware writes whole MCU rows/columns past
  the nominal `sw x sh`; `jpeg-rom-decode.c` reserves a 256 KB tail slack so
  the padding cannot hit the next block (a 4 KB tail was overrun at 1/8).
- Otherwise use picojpeg with `reduce=0`, full IDCT, and sample every 4th or
  8th pixel into the RGB output.  This works in the default picojpeg build
  but is slow on DIGIC III.
- A ROM build defaults `Decoder` to `ROM`.  `Auto` also prefers ROM: it claims
  the backend when free and only uses picojpeg if another module already
  selected Pico for this boot.  `Pico` forces the software path.  `ROM` forces
  the native path and reports a backend conflict if picojpeg was used first.

Build note: the card package in this tree is built with
`ML_JPEG_DECODER=rom ./build-450d.sh --clean`.  A ROM build defaults the Pano
decoder to `ROM`; `Auto` also claims ROM when the backend is free.  Clean the
module objects when switching decoder builds.

EXIF note: `exif_scan_t` gained `focal_mm_x100`, `sensor_width_um`,
`orientation` and, in front, `abi_magic`.  The core writes the larger
structure, so rebuild `autoexec.bin`, the symbol file and every module that
includes `exif-thumb.h` (`pano`, `stacker`, `bolt_det`, `sharpstk`,
`imgview`, `pic_view`).  Do not mix a new core with old `.mo` files from an
earlier build.

`exif_scan_buffer()` and `exif_scan_file()` write `EXIF_SCAN_ABI_MAGIC` to
the first field.  `pano` pre-fills the whole struct and refuses to use a
record whose magic is missing, reporting `reinstall ML (EXIF ABI)`.  This
catches a mismatched core/module install instead of reading a shifted
`jpeg[]` entry as the sensor width (the old failure showed
`sensor=9660um`).

## Metadata selection

`pano_collect_exif_meta()` runs on the scan result **before** the direction
reversal, so index 0 is the newest frame.  It reads every selected frame and
logs `meta i/N=name WxH orient focal sensor`.

- The newest record with pixel dimensions is the reference.  Missing focal,
  sensor or orientation fields are filled from the next-newest usable record.
- If two usable records differ by more than 2% in width or height, the merge
  stops with `frames have different sizes` before any frame is decoded.
- Disagreeing orientation tags are only logged; the newest value wins, since
  one bad/missing tag is more likely than a genuinely mixed sequence.
- A sensor outside 15-30 mm is logged and ignored (APS-C sanity check); the
  default 22.3 mm is used instead.
- A frame with no EXIF is logged and skipped; the decoder's size check is the
  final authority.

## Geometry and memory

The direction setting reverses the newest-first selection for R-to-L, so the
left frame is always first.  Pairwise offsets/angles are accumulated into
`X[k]`/`Y[k]` (translation) or `Theta[k]`/`Y[k]` (cylindrical).

All frames have the same size `w x h`.  At 1/4, L is about 1068x712.  With
~30% overlap, N=6 is about 4800x712.  Frames and canvas are packed YUV12
(1.5 bytes/pixel).  ROM landscape keeps the decoder's YUV and never builds
an RGB frame; pico and portrait use a rotated RGB temporary and free it after
the YUV conversion.

| Buffer | 1/4, N=2 | 1/4, N=6 | 1/2, N=2 |
|---|---:|---:|---:|
| Source YUV12 (all frames) | 2.3 MB | 6.9 MB | 9.1 MB |
| Canvas YUV12 | ~1.7 MB | ~5.2 MB | 3-8 MB |
| Coverage mask (1 bit/px) | ~0.1 MB | ~0.4 MB | ~0.5 MB |
| Cached luma (all frames, step 4+16) | ~0.1 MB | ~0.3 MB | ~0.4-1.2 MB |
| Decode source + new frame (landscape) | 4.6 MB | 4.6 MB | 9.1 MB |
| Module/relocate headroom | 1 MB | 1 MB | 1 MB |
| **Peak** | **~5 MB** | **~12 MB** | **~14-24 MB** |

`JPEG file buffer` is inside the source decode.  The YUV JPEG writer uses a
separate 12 MB output buffer after the source frames are freed.  The worker
runs only in photo mode.

The encoder reads the packed YUV canvas directly (`jpeg_rom_encode_yuv()`);
BMP converts each row with `yuv12_row_to_rgb()`.

### 1/2 memory planning and the srm pool

The 450D shoot pool is roughly 44-48 MB.  A 1/2 L YUV12 frame is about
4.4 MB; six frames plus the canvas and coverage still need a high overlap.
`pano_estimate_peak()`
computes, from the EXIF dimensions and the configured `Overlap`:

- decoded frames (decoded directly in the displayed orientation, so there is
  no rotation temporary),
- the canvas from `dw + (count-1)*dx` and the coverage mask,
- cached luma during planning and the 6 MB JPEG file buffer (luma is freed
  before the canvas is allocated),
- a 2 MB margin plus 1 MB of module/relocate headroom,

and compares the phase peaks with `P2_SHOOT_BUDGET_BYTES` (31 MB).  The real
shoot pool is about 27 MB after the relocation block and the module set; 31 MB
leaves a safety margin.  A 1/2 estimate over budget is replaced by 1/4
**before decoding**.  For 4 frames, if the configured `Overlap` hint says 1/2
will not fit, a 1/4 probe decodes and aligns the frames and uses the measured
`sum dx` (x2) for the real 1/2 canvas width.  The menu value is therefore a
hint, not a hard gate.  5-6 frames are hard-capped to 1/4: six 1/2 frames are
26.1 MB and the canvas needs ~9 MB.  The probe uses 1/4 because the ROM 1/8
output is unsafe; ROM 1/8 is clamped to 1/4.  The stitch
function repeats the check with the real `dx` before allocating the canvas,
and returns `P2_ERR_NO_MEMORY` so the normal 1/2/1/4 retry handles it.  On a
ROM build Pano stops at 1/4; it does not retry 1/8.

Pano buffers use two allocators with the same 64-byte-aligned header:

- `pano_cpu_alloc()` (`MEM_TEMPORARY`, no DMA) is cacheable and is used for
  frames, RGB temporaries and rotate buffers.  They are only touched by the
  CPU, so byte-wise uncached traffic no longer dominates decode/compose.
- `pano_rgb_alloc()` (`MEM_TEMPORARY|MEM_DMA`) returns the uncacheable alias
  and is used for the canvas and the JPEG output buffer, which the ROM
  encoder reads.  An exhausted shoot request returns 0 instead of sliding
  into the srm pool.
- Both requests are capped below the srm minimum (20 MB).
- `mem_block_allocator_name()` is logged and rejects a last-resort srm block.
- The payload is 64-byte aligned with at least one 32-byte line of headroom.

The remaining header-line case was fixed in the core: `MEM_SEC_ZONE` is now
32 (upstream's value) instead of 16, so the memcheck header fields no longer
share a 32-byte cache line with the first user bytes.  That was the documented
next lever after the live-header fixes, and it addresses the
`ID Error ... alias=both alloc-by pano_jpeg.c:54` report on 2-frame 1/2
portrait merges.  Because the header zone size lives in `src/mem.c`, this is a
core change: rebuild and reinstall `autoexec.bin`, the symbol file and all
modules together.

`yuv12_alloc()` is left unchanged; with the 32-byte zone its hidden raw
pointer and payload are line-private as well.

## Alignment, focal length and seam

- **Focal length**: manual `pano.focal` wins.  Otherwise use the source
  JPEG's EXIF `FocalLength` (shared `exif-thumb` parser), then
  `lens_info.focal_len`.  If all are zero, cylindrical refuses.
- **Sensor width**: EXIF `FocalPlaneXResolution` and resolution unit give
  `sensor_width_um`; the 450D fallback is 22.3 mm.
- **Multi-frame planning**: each consecutive pair is measured with the wide
  search; `X[k]`/`Y[k]` or `Theta[k]`/`Y[k]` are accumulated.  The canvas is
  sized from the totals before allocation.
- **Wide search**: `Align = Search` builds one step-4 and one step-16 luma
  image per frame, then searches each consecutive pair coarse (step 16),
  medium (step 4, two best-separated peaks) and full resolution (+-2 px).
  Coarse/medium use SAD; the final match percentage uses NCC.  `dx` spans
  5-85% of the width, with at least 15% overlap; `dy` spans 5% of the
  height.  The configured `Overlap` is only a fallback for the initial
  canvas estimate; the search does not depend on it.
- **Parallax plane**: with the translation model the pair is also measured
  in six horizontal bands on the step-4 luma.  Each band is searched and
  refined at that scale, then validated with NCC (>= 50%).  When the accepted
  bands differ by at least 16 step-4 px (64 px at full L), the smallest
  reliable `dx` is the far plane; that shift is used instead of the global
  SAD/NCC winner.  This stops a sideways camera move from duplicating the
  background at the seam.  When all bands agree (a rotation) the global
  result is kept.  `Align plane = Foreground` disables the override and
  restores the old whole-image placement.  Logged as
  `plane dx/ncc ... -> dx=N` in frame pixels.
- **Cost**: about 5-6 M samples per 1/2 pair instead of the old 301 M.  The
  luma pyramid is built once per frame and freed before the canvas.
- **Diagnostics**: the log is flushed after each probe pair, after decode,
  after each main pair, after each frame's gain line, and after the stitch
  phases, so a crash keeps the last completed stage on card.
- **Cylindrical angle**: the translation `dx` seeds
  `theta0 = 2*atan(dx/(2*f_px))`.  That relation comes from the overlap
  centre shift of a rotation:
  `dx = f*(tan(theta/2) - tan(-theta/2)) = 2*f*tan(theta/2)`.
  A small +/-3-degree refinement follows, using the same-cylinder-row
  mapping `yb = cy + (y-cy)*cos(phi)/cos(phi-theta)`.
- **Speed**: the angle search precomputes `tan`, `sin`, `cos` per column and
  fills per-candidate buffers; there are no `tanf`/`cosf` calls in the
  per-pixel loop.  The old version took 75-168 s on the test pair.
- **Seam**: `Seam = Auto` computes the per-column mismatch after the warp,
  smooths it, and puts a narrow feather at the best column (about 4% of the
  overlap).  Each new frame blends only with the existing canvas, so with N
  frames there is one narrow seam per adjacent pair.  This is important with
  foreground parallax: on the test pair the background shifts about -214 px
  while the near chair moves about -360 px, so a full-overlap feather shows
  both.  `Seam = Full` preserves the old full-overlap blend.
- **Exposure/colour gain**: each new frame is matched to the canvas in its
  overlap, per channel, clamped to 0.5-2.0.  The gain is applied to the whole
  frame before blending so the exclusive region matches too.
- **Crop**: `Crop = Auto` finds the largest common vertical range that is
  covered in every column and drops the rest.  It also removes uncovered
  strips from a horizontally shifted translation merge.  A vertical pan is
  already rectangular, so crop is skipped there (the ROM encoder needs a
  contiguous row stride, so trimming columns would mean copying the canvas).

## Vertical pans

`Direction = Up to Down` or `Down to Up` makes Y the main axis.  The scene
layout is always composited top to bottom: Down to Up reverses the frame
order (like R to L does for horizontal pans), so frame 0 is the topmost frame
and `Y[k]` increases.

- **Alignment**: full-resolution frames are never transposed.  The step-4
  luma is built as `T(u,v) = I(v,u)`, so the vertical advance becomes a
  regular horizontal `dx` in the search, the six parallax bands become six
  vertical scene strips, and the whole coarse/medium/background search is
  reused unchanged.  The result is converted back with
  `dx = T-y`, `dy = T-x` on the way out.
- **Full-resolution refine**: `pano_sad_yuv_v()`/`pano_ncc_yuv_v()` compare
  `a[y][x]` with `b[y-dy][x-dx]` for `dy > 0`; the perpendicular `dx` may be
  zero or negative, which the horizontal helpers reject.
- **Compositor**: seam, alpha and gain are measured per row rather than per
  column; `alpha[y]` is one value for the whole row, so the copy path is a
  row copy (groups when the frame's x offset is a multiple of 4).  The
  coverage mask is still one bit per pixel.
- **Canvas**: `out_h = h + maxY - minY`, `out_w = w + maxX - minX`.  Only
  left/right fringes can be uncovered; they are cleared before compositing.
- **Model**: cylindrical is a yaw model, so a vertical direction forces
  Translation and shows a menu notice.
- **Memory estimate and 1/2 probe**: the vertical canvas grows in height, so
  `pano_estimate_peak()` and the 1/4 probe sum `dy` and use
  `canvas_h = dh + sum`.  Without that, a 1/2 attempt could overrun the shoot
  pool and slide into srm.

The 450D sensor width is 22.3 mm.  A wrong focal length still produces a
wrong cylinder scale even if the angle is refined.

## Output

- The blue LED blinks at ~2 Hz while `pano_stitch()` is running (the
  low-priority `Pano_LED` task owns it).

- JPEG through `jpeg_rom_encode_yuv()` from the packed YUV canvas, into a
  separate 12 MB output buffer.  Width is rounded to 4; the canvas padding
  columns are filled from the last pixel.
- Auto crop is an offset (`top`), not a `memmove()`.  The first visible row
  is rounded so the cropped pointer stays 32-byte aligned for the encoder.
- BMP fallback, written before JPEG when `Output = Both`.
- Names: `PAN_0001.JPG` / `.BMP` in `B:/DCIM/PANORAMAS`, first free
  number.  The scan skips `PAN_*` so the module never merges its own output.
- No EXIF in the JPEG.

## Known limits / risks

1. **No lens distortion or roll correction.**  The model assumes a level
   rotation about the vertical axis.  A tilted tripod or strong barrel
   distortion still mismatches the seam.
2. **Focal length must be right.**  Auto uses the source EXIF, then the lens;
   a manual lens or a moved zoom needs the `Focal` override.  The angle
   search cannot fix a wrong cylinder scale.
3. **Black corners.**  The cylinder has a narrower valid vertical range at
   the frame edges.  `Crop = Auto` removes the common black range; `OFF`
   keeps the full height.
4. **Quality.**  1/4 supports up to 6 frames; 1/2 is for 2-4 frames (5-6 are
   hard-capped to 1/4 because six 1/2 frames are 26.1 MB in a ~27 MB pool).
   1/2 may retry at 1/4, and pico may then retry 1/8.  On ROM, 1/8 is clamped
   to 1/4 because the 1/8 hardware output writes beyond its buffer.  A true
   6 x 1/2 needs a streaming/re-decode pipeline;
   set `Overlap = 80%` for that case.
5. **Backend choice.**  Picojpeg full decode is slow.  ROM is fast but needs
   a ROM build and a backend that is already ROM; see above.
6. **Different exposure / WB.**  The feather does not match brightness or
   colour.  Use M mode and fixed WB.
7. **CR2 not supported.**  Only JPEG.
8. **DCIM scan.**  The newest N JPEGs under `B:/DCIM` are used.  A folder
   rollover is handled, but the scan does not look outside DCIM.
9. **Menu reopen during the job.**  The worker starts only when the menu is
   closed, but a multi-MB allocation is live if the user reopens it.  Stacker
   has the same model; keep the job short.
10. **Encoder timeout.**  The ROM encoder is not retryable after a timeout;
    report it and reboot.
11. **No progress bar.**  The menu Status row updates; the screen otherwise
    keeps the last Canon image.
12. **Parallax is not corrected, only placed.**  The translation search now
    chooses the far plane (``Align plane = Background``) when a sideways
    camera move makes near and far need different shifts, so the background
    no longer duplicates.  The near foreground is still placed at the far
    plane and can sit slightly off.  A nodal tripod removes the parallax for
    both planes; ``Foreground`` keeps the old near-object placement.
13. **Very high overlap.**  Search allows up to 85% placement (15% minimum
    overlap).  The `Overlap` menu has 60/70/80% but is only a hint for
    Search.
14. **Pairwise drift.**  Multi-frame placement is a chain of consecutive
    measurements.  Adjacent seams are aligned directly, but absolute
    positions can drift; 6 frames is a proof image, not a survey.
15. **Single row / one direction.**  Horizontal and vertical single-row pans
    are supported, but a multi-row matrix or a change of pan direction in the
    middle of a sequence is not.  A vertical pan is Translation only.

## Test plan

1. Build and load `pano.mo`; confirm `Shoot -> Pano` appears.
2. Take two 33%-overlap JPEG shots at L, M and S; stitch each with
   `Model = Translation`, `Seam = Full`; confirm the old behavior still works.
3. Repeat with `Model = Cylindrical`, `Seam = Auto`; compare the seam.
4. Take a pair with about 70% overlap (the supplied IMG_9860/9861 test) and
   confirm Search finds `dx≈214`, `theta≈19.5°` at 18 mm, and Auto seam
   places the cut in the background without ghosting the near chair.
5. Compare `Align = Overlap only` and `Search`; the logged shift/theta should
   move toward the visible seam.
6. Test `Seam = Full` vs `Auto` on a foreground-parallax scene; Full should
   reproduce the double-image, Auto should avoid most of it.
7. On a sideways camera-move pair (for example the supplied IMG_9973/9974 at
   1/4), confirm `PANO.LOG` has a `plane ... -> dx=N` line, `dx` drops from
   the near-field value to the far-plane value, and the cabinet seam has no
   duplicated door edge.  Set `Align plane = Foreground` and confirm the old
   near-field placement returns.
8. Take 3, 4 and 6 overlapping shots.  Confirm `Frames`, pairwise `pair`
   log lines, cumulative canvas width, one seam per adjacent pair, and no
   brightness steps across the seams.
9. Test `Frames = 6` with fewer than six JPEGs; confirm a clean
   "need 6 (found N)" error.
9. Test `Quality = 1/2` with 2 and 6 frames at M and L; check memory,
   output size and the automatic 1/4/1/8 retry.  Record which sizes fit.
10. Test `Crop = Auto` and `OFF` on cylindrical and on a vertically shifted
    translation pair.
11. Test a deliberate vertical offset; confirm `dy` is reported and the
    cylindrical vertical bow is applied.
12. Take a vertical pair with `Direction = Up to Down`; confirm `pair v
    dx=.. dy=..` reports the main shift in `dy`, the canvas is taller
    (`out_h ≈ h + dy`), and the seam is a horizontal band with no duplicated
    edge.  Repeat with `Down to Up`: the same canvas should come out, with
    the newest frame as the reference.
13. Repeat the vertical pair with `Align plane = Background` and confirm the
    `plane` line picks the far scene; compare `Foreground`.
14. Test vertical with 4 frames at 1/2 (probe path) and 6 frames at 1/4;
    confirm the memory estimate uses the taller canvas and stays out of srm.
15. Select `Model = Cylindrical` with a vertical direction; confirm the
    notice and that the log says translation is used.
16. Test 18, 35 and 55 mm; confirm the seam scale changes with `focal` and
    that `Focal = Auto` shows the EXIF value.
13. Test a manual lens with no EXIF; confirm the module refuses cylindrical
    until `Focal` is set.
14. Test the pico and ROM decode paths in the appropriate builds; log the
    decode and total times.
15. Check memory status before/after; unload/reload several times.
16. Test with only one JPEG in the folder, a CR2-only pair, and a folder with
    `PAN_*` outputs; confirm clean errors.
17. Open the menu during work; confirm the camera stays stable.
18. Compare the result against Hugin on the same pair; document the residual
    seam error.

## Next steps

The tracked list, with the phase-timing baseline and the agreed order (YUV12
first major change), is in `IMPROVEMENTS.md`.

- YUV12 pipeline for 2-4 frame 1/2; 5-6 use 1/4.  A true 6 x 1/2 needs a
  streaming/re-decode pipeline so the frames are not all resident.
- Bilinear resampling for smoother 1/2 and cylindrical edges.
- Lens-distortion correction and horizon-roll/homography if needed.
- Multi-row / vertical pans after a real global alignment model.
- Optional sidecar with source names, offsets/angles and focal.
- Automatic "stitch after the last frame" if the sequence is useful.
