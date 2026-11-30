Sharp Stack
===========

On-camera lucky imaging and sharp stacking for the Canon EOS 450D.

Sharp Stack is a post-sequence tool. It scans recent JPEGs in `B:/DCIM`,
scores their sharpness from the EXIF thumbnail, keeps the sharpest frames,
crops the target, aligns the crop, and writes a stacked BMP/JPEG plus a TXT
sidecar. In `Best frame` mode it scores the burst and copies and/or reports
the sharpest original JPEG. Original JPEGs are never modified in place.

# Menu options

The menu is under `Shoot -> Sharp Stack`.

- `Status` - read-only. Shows ready, queued, scanning, scoring, blending,
  saving, saved, or error, plus the current warning.

- `Run last N` - process the last `Frames` JPEGs. Take the shots first.
  Close the menu to start. Refused while the intervalometer is running.

- `Mode` - `Stack` (default) blends the selected frames. `Best frame` scores
  the burst and copies and/or reports the sharpest original JPEG. Crop,
  alignment, stacking, and sharpening are not applied in Best mode.

- `Best action` - `Copy`, `Report`, or `Copy+report` (default). Disabled
  unless `Mode = Best frame`. See Best-of-burst below.

- `Dir` - input directory for the last N stills. The list starts with
  `All DCIM`, which scans every `B:/DCIM` subfolder. Left/right or SET cycles
  through the list. The last used path is saved in
  `ML/SETTINGS/sharpstk.dir` and selected again after the next rescan.

- `Rescan dirs` - scan `B:/DCIM` and `B:/` for subfolders. Close the menu to
  run the scan, then choose a folder in `Dir`.

- `Frames` - number of recent JPEGs to score (2 to 50, default 20).

- `Keep sharpest` - number of top-scoring frames to stack (1 to 20, default
  8). Capped at `Frames`. If fewer frames are found, only those are used.

- `Target` - detection and alignment settings. See Target submenu and
  Presets below.

- `Crop` - `Auto` (default) finds the target and crops around it. `Center`
  uses `Crop size` around the frame center.

- `Stack` - `Weighted` (default) favors sharper thumbnail scores. `Average`
  gives every selected frame equal weight. Average is the better choice for
  a small 2-frame noise-reduction stack.

- `Sharpen` - `OFF` (default) or `ON`. Applies a 3x3 unsharp mask after
  stacking.

- `Sharpen amount` - unsharp mask strength, 0 to 100 (default 50). Enabled
  only when `Sharpen = ON`.

- `Auto run` - `OFF` (default) or `ON`. When ON, run automatically after the
  intervalometer stops. Arm it before the sequence.

- `Log` - `OFF` (default) or `ON`. Appends progress and per-frame scores to
  `B:/SHARPSTK.LOG`.

- `HW JPEG` - native builds only; a ROM build defaults it `ON`
  (`sharpstk.hw_jpeg=1`), a pico build has no ROM path. When ON, both the
  EXIF thumbnail scoring and the full crop decode use the 450D ROM decoder. The
  whole run stays on the ROM backend; there is no picojpeg fallback.

- `HW scale` - `Auto` (default), `Full`, or `1/2`. `Auto` decodes S stills at
  full size and M/L stills at 1/2 size with the default 6 MB cap. The stacked
  output is at the decoded size; it is not upscaled. `sharpstk.hw_max_kb`
  (default 6144) can be raised in `ML/SETTINGS/sharpstk.cfg` to allow larger
  decodes, for example M at full size.

# Hardware JPEG (native build)

With `ML_JPEG_DECODER=rom`, `HW JPEG = ON` replaces picojpeg in both phases:

- EXIF thumbnails are decoded with the ROM decoder at full size, and only the
  luma plane is kept for scoring and target detection.
- Each kept frame's crop is decoded with the ROM decoder at `HW scale` and
  copied as packed YUV12. The full decoded image is freed before the next
  frame.
- Scoring, centroid and correlation alignment use the luma plane. The stack
  accumulator stays in packed YUV12; BMP output converts one row at a time
  and JPEG output goes straight to the ROM encoder without an RGB round trip.
- `Auto` uses scale 1 when the output fits `sharpstk.hw_max_kb`, otherwise
  scale 2. With the default 6144 KB cap this means S at full size, M/L at
  1/2 size.
- At scale 2 the work image and crop coordinates are halved, so a configured
  `Crop size` of 1600 produces an 800x800 output. The TXT sidecar records
  `hw_scale`, the original full size, and the actual crop rectangle. Crop
  width is rounded down to a multiple of 4 for the packed YUV12 groups, so
  the saved BMP/JPEG can be up to 3 pixels narrower than the configured size.
- `Full` on an M/L still may not fit the cap and the run stops with
  `HW scale does not fit`; raise `sharpstk.hw_max_kb` or select `1/2`.
- Do not mix this with picojpeg in one boot. If the other backend was already
  used, the run errors with `decoder busy; reboot`.

# Target submenu

- `Preset` - `Moon` (default), `Sun`, `Planet`, `Bright`, `Product`, or
  `Manual`. Selecting a preset resets `Polarity`, `Threshold`, `Min area`,
  `Max area`, `Margin`, `Crop size`, `Crop`, and `Align` to that preset's
  values. Tweak the individual values after selecting the preset.

- `Polarity` - `Bright` (default) for a bright object on a dark background,
  or `Dark` for a dark object on a bright background.

- `Threshold` - `0` means Auto (Otsu). Values 1 to 100 are a percentage of
  the maximum luma. Default is 67 percent with the Moon preset; Bright,
  Product, and Manual use Auto.

- `Min area` - smallest accepted target area, 0.0 to 100.0 percent of the
  thumbnail content area. Default is 1.0 percent.

- `Max area` - largest accepted target area, 0.0 to 100.0 percent. Default
  is 95.0 percent. Use a smaller value to reject a bright sky or a huge
  region.

- `Margin` - crop expansion around the detected target box, 0 to 100
  percent. Default is 20 percent.

- `Crop size` - center-crop size in pixels, 256 to 2400. Default is 1600.
  Used when `Crop = Center`, and also as the fallback size when `Crop = Auto`
  cannot find a target.

- `Align` - `Auto` (default), `Centroid`, `Correlation`, or `Off`. Auto
  tries correlation and falls back to centroid. Centroid suits bright,
  isolated targets. Correlation suits textured or centered subjects. Off
  applies no translation correction.

# Presets

- `Moon` - Crop Auto, threshold 67 percent, area 1.0 to 95.0 percent, margin
  20 percent, crop size 1600, align Auto.

- `Sun` - same values as Moon. Use a proper solar filter; never point the
  camera at the Sun unfiltered.

- `Planet` - Crop Auto, threshold 50 percent, area 0.1 to 40.0 percent,
  margin 30 percent, crop size 1600, align Auto.

- `Bright` - Crop Auto, threshold Auto, area 0.5 to 90.0 percent, margin 20
  percent, crop size 1600, align Auto.

- `Product` - Crop Center, threshold Auto, area 1.0 to 95.0 percent, margin
  0 percent, crop size 2000, align Correlation.

- `Manual` - Crop Center, threshold Auto, area 1.0 to 95.0 percent, margin
  0 percent, crop size 1600, align Correlation.

All presets reset polarity to Bright. For a dark object on a bright surface,
select the preset first, then set `Polarity = Dark`.

# Tested starting points

These are starting points that were tested on the 450D. They are not
universal rules; adjust `Frames`, `Keep`, threshold, and area limits for the
subject and seeing conditions.

- Moon with a long lens or telescope: ISO 1600, manual exposure, manual
  focus, `Mode = Stack`, `Frames = 5` to `6`, `Keep = 4` to `6`,
  `Preset = Moon`, `Crop = Auto`, `Align = Auto`, `Stack = Weighted`,
  `Sharpen = OFF`.

- Watch, product, or other centered subject: `Mode = Stack`,
  `Frames = 5` to `10`, `Keep = 5` to `8`, `Preset = Product` (or
  `Manual`), `Polarity = Bright`, `Crop = Center`, `Crop size = 1600` to
  `2000`, `Align = Correlation`, `Stack = Weighted`, `Sharpen = ON`,
  `Sharpen amount = 100`. The tested Manual combination was Bright
  polarity, Correlation alignment, and Sharpen 100.

- Dark object on a bright background: use the product recipe above with
  `Polarity = Dark`.

- Two-frame noise reduction: `Mode = Stack`, `Frames = 2`, `Keep = 2`,
  `Preset = Manual`, `Crop = Center`, `Align = Off` or `Auto`,
  `Stack = Average`, `Sharpen = OFF`. The output is still cropped. For a
  full-frame static average, use the `stacker` module with
  `Blend = Average` instead.

- Report-only check: `Mode = Best frame`, `Frames = 2` to `5`,
  `Best action = Report`. This writes only `BESTxxxx.TXT`, names the winning
  original file, and is useful before deciding whether to copy it.

- Handheld best shot: `Mode = Best frame`, `Frames = 2` to `5`,
  `Best action = Copy+report`. This is very fast with 2 stills and keeps the
  full original frame and EXIF data.

- Intervalometer run: set `Auto run = ON` before starting the sequence, set
  `Dir = All DCIM`, and set `Frames` to the planned shot count.

- Troubleshooting: set `Log = ON` to write `B:/SHARPSTK.LOG`. The log records
  scan counts, per-frame scores and shifts, report results, and copy or write
  failures.

# Workflow

1. Shoot the sequence. Use a tripod and a remote release where possible.
   Manual exposure and manual focus are recommended.

2. Open `Shoot -> Sharp Stack`.

3. Set `Mode`, `Frames`, `Keep sharpest`, `Target`, `Crop`, `Stack`, and
   `Sharpen`.

4. Select `Run last N` and close the menu.

5. Wait. The photo-mode status line shows progress such as
   `SharpStk: working 3/6`. The result is `B:/DCIM/SHPxxxx.BMP` plus
   `B:/DCIM/SHPxxxx.TXT`. Numbering starts at 0000 and uses the first free
   number.

# Best-of-burst

Set `Mode = Best frame`, choose `Frames`, then `Run last N`.

Best mode reads thumbnails only. It does not full-decode, crop, align, stack,
or sharpen. It keeps the full original frame and EXIF data, so it is much
faster than a full-resolution stack.

- `Copy` - copy the sharpest original JPEG to `B:/DCIM/BESTxxxx.JPG` and
  write a minimal `BESTxxxx.TXT`.

- `Report` - do not copy the JPEG. Write `BESTxxxx.TXT` with the winning
  original path, its score, and all candidate paths and scores.

- `Copy+report` - copy the JPEG and write the full candidate report. This is
  the default.

The report names the original file, so you know which shot won. A failed copy
still writes a report that records the failure.

# Settings sidecar

BMP has no standard EXIF, and the ROM JPEG output has no EXIF either. Every
stack output gets a companion text file:

- `SHPxxxx.BMP` / `SHPxxxx.JPG` -> `SHPxxxx.TXT`

The sidecar records the date, input directory, mode, frames
requested/found/kept/processed/skipped, crop mode and rectangle, target
preset, polarity, threshold, area limits, margin, align mode, stack mode,
sharpen amount, output size, and one line per processed frame with the source
path, thumbnail score, full-resolution score, shift, alignment method, and
weight.

Best-frame reports contain the date, directory, mode, frames requested and
found, action, best original path and score, output path and copy status,
and the candidate list for Report and Copy+report.

If the sidecar cannot be written, the image is still saved and the Status row
warns about the failure.

# Auto run

Set `Auto run = ON` before starting the intervalometer. When the sequence
stops, the module waits about one second for Canon's write queue, then runs
the current mode with the selected `Dir` and `Frames`.

If the ML menu is open, the run is queued until the menu closes. If a stack is
already running, the automatic run is skipped. `All DCIM` is usually safest
for auto run because a new sequence may create a new folder.

To process only specific stills, move or copy them into a dedicated folder
with the File Manager, run `Rescan dirs`, choose that folder in `Dir`, and
then use `Run last N`.

Manual runs are refused while the intervalometer is running. Stop it first.

# Algorithm

- Thumbnail sharpness is the average absolute Laplacian.

- Auto crop finds the largest connected bright or dark component in the
  thumbnail that passes the area limits.

- `Threshold = 0` uses Otsu; otherwise the threshold is a percentage of the
  maximum luma.

- The crop is centered on the reference target and expanded by `Margin`.

- Each selected frame's crop origin follows the thumbnail target center.

- Alignment is either an intensity-weighted centroid with Q8 sub-pixel
  precision or a SAD search on a central luma region refined by parabolic
  interpolation. Auto tries correlation and falls back to centroid.

- Frames are combined with a weighted running average in packed YUV12, or
  with equal weights in Average mode. Luma is interpolated per pixel and
  chroma is interpolated at the 4-pixel group resolution.

- Optional unsharp masking is applied to the stacked luma plane; chroma is
  left unchanged.

# Limitations

- Directory selection is a one-level scan of `B:/DCIM` and `B:/`, not a full
  file browser. Use the File Manager to create or move folders, then run
  `Rescan dirs`.

- Auto detection needs a target that contrasts with the background. If it
  fails, the module uses a centered crop of `Crop size` and warns. Tune
  `Threshold`, `Polarity`, and the area limits, or use `Crop = Center`.

- Manual ROI selection is not implemented. For an off-center subject, keep
  it inside the center crop or adjust `Crop size`.

- Stack output is always cropped. There is no full-frame Stack output yet.
  Use the `stacker` module with `Blend = Average` for a full-frame static
  average.

- The Sun preset is only for use with a proper solar filter. Never point the
  camera at the Sun unfiltered.

- Correlation uses a fixed 12 px search radius. Larger movement falls back to
  centroid or skips the frame.

- Translation only. Rotation, scale, and atmospheric distortion are not
  corrected.

- EXIF orientation is not applied. Keep the camera in landscape or rotate the
  BMP on the PC.

- Input is 8-bit JPEG, not RAW.

- Output is BMP by default.  Set ``Output = JPEG`` to use the 450D ROM
  hardware encoder and write ``SHP0001.JPG`` instead, or ``BMP+JPEG`` to write
  both with the same number.  JPEG output is compiled only when
  ``FEATURE_ROM_JPEG_ENCODER`` is available; otherwise the menu offers BMP
  only.  JPEG is smaller and camera-viewable, but has no EXIF; settings stay
  in the TXT sidecar.  The stack is kept in packed YUV12 and the JPEG encoder
  consumes it directly.  BMP remains the lossless default.

- Full-resolution JPEG decode is much faster with `HW JPEG = ON`, but still
  takes time on the DIGIC III. Thumbnail preselection keeps the number of
  full decodes small.

- The mechanical shutter and mirror can blur frames. Lucky selection helps,
  but a sturdy tripod and remote release are recommended.

- `Best frame` selects by thumbnail sharpness and does not full-decode
  candidates. Use `Keep = 1` in `Stack` mode if you want a full-resolution
  crop checked and processed.

- Auto run waits only briefly after the intervalometer stops. If the card is
  still flushing, the run may find no frames; run it manually afterwards.

- If `B:/DCIM` is unavailable, Stack falls back to `B:/SHARPSTK.BMP` and a
  Best copy falls back to `B:/BEST.JPG`.

- Existing non-empty output files are not overwritten. The first free number
  is used, starting at 0000.

:Author: Gustavo Iñiguez Goya
:License: GPL
:Summary: Lucky imaging / sharp stack or best-of-burst of recent JPEGs, with target auto-crop, centroid/correlation alignment, BMP/JPEG output and TXT sidecars.
