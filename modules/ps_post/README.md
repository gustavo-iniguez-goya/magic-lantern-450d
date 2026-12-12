Picture Styles
==============

:Author: Gustavo Iñiguez Goya
:License: GPL
:Summary: Apply a Canon-like or film-like look to the newest JPEG.

First JPEG-only milestone for post-shot Picture Style processing.  The module
scans the Canon still folders (`DCIM/NNNNCANON`) for the newest `.JPG`,
decodes it with picojpeg, applies a style, encodes it with the 450D ROM JPEG
encoder, and writes a new file to `DCIM/PSTYLE`.  By default the original is
never modified; `Post options -> Overwrite original` writes the styled JPEG
back over the source instead.  `DCIM/PSTYLE` is deliberately outside the
scanner.

The style model is deliberately Canon-like rather than a 3D LUT:

* 1D tone curve built from five control points,
* per-channel gains (warm/cool),
* saturation and vibrance,
* split toning (shadow/highlight RGB offsets),
* optional monochrome channel mix,
* unsharp-mask sharpness.

The 14 distributed looks live as `styles/*.PST`.  They are **not compiled**
into the module: `styles/build_styles.py --dist` copies them to
`dist/ML450D/ML/PSTYLES/CODE.PST`, and the module loads them at runtime like
any other user style.  `PS_MAX_USER_STYLES` is 32.  The PC editor's preset
array is generated from the same files with `build_styles.py --html`.

The post path skips identity gains and saturation exactly.  The tone curve is
always applied because its 64ths interpolation is not exactly identity at 255
(the nominal curve maps 253..255 to 253..254).  Split toning is precomputed
into three signed luma deltas, so the pixel loop adds one LUT value per
channel instead of doing the shadow/highlight multiply per pixel.

The 450D's native ROM decoder can replace picojpeg for the post path in a
native build (`ML_JPEG_DECODER=rom`).  A ROM build defaults `Hardware JPEG`
to `ON` (`ps_post.hw_jpeg=1`); set it to `0` to use picojpeg.  With the
default cap `ps_post.hw_max_kb=12288`, S and M fit at full size (2256x1504
and 3088x2056); L decodes at scale 2 (2136x1424) and full L is rejected.
`Post scale` can force 1/2 or 1/4 for speed.  The native path decodes to
packed YUV, converts each 4-pixel group to RGB inside the style loop (there
is no RGB row buffer), then re-encodes with the ROM encoder.  The post loop
has separate colour, mono plus tone, and mono without tone variants, with
four explicit pixel calls (measured faster than a rolled loop).  Mono
without tone writes Y directly and skips chroma.  The helper returns packed
RGB so the compiler does not spill channel values to the stack.  The
sharpening loop processes four interior pixels per iteration.  It does not
mix with picojpeg in one boot; reboot to switch.

`Post model = YUV fast` replaces the RGB style pass with the capture hook's
model: a Q12 YUV matrix (with gains folded in), the five-point curve on Y,
saturation/vibrance/split in YUV, and a horizontal sharpen per row.  It is
much faster and matches the capture hook, but it is not identical to the PC
editor's per-channel RGB maths.

## Capture hook (off by default)

`Capture hook` applies the selected style to the developed YUV frame just
before it is encoded, instead of re-encoding the JPEG afterwards.  It is off
by default; the choice is persisted in `ML/SETTINGS/ps_post.cfg` and the hook
is installed at module load when enabled.  User styles are loaded during
module init in that case, so the first shot can use a saved user style.  It
adds about 9 s per shot for the full-frame write; the hook itself runs in
under a second.  See the measurements below.

The hook is JPEG only.  In RAW-only Canon still invokes `JpegEncodePath` for
the embedded preview, but the fixed frame map does not apply to that buffer.
The 450D keeps the remembered JPEG size in quality properties 2f/31 even in
RAW mode, while property 30 carries the actual capture format.  RAW-only
(`3060000`) and RAW+JPEG (`3070000`) show `RAW skip`: a RAW+JPEG probe shows
separate DMA paths, but styling the JPEG produced a corrupted output image in
testing while the CR2 stayed intact.  Use `Apply to last JPEG` for a styled
copy.  JPEG-only captures select the L/M/S frame origin from 2f.  Quality
changes made without a restart are re-read once per second while the hook is
enabled.

A style that is neutral in every parameter (gains 256, saturation 256, the
nominal five-point curve, sharpness 0, no vibrance/split toning, mono off)
skips the frame pass entirely and shows `ON no-op`; capture time returns to
normal.  Because the five-point curve maps 253..255 to 253..254, that top-end
quirk is bypassed by the skip; the difference is at most two levels and only
for a no-op style.

How it works on the 450D:

* patches `JpegEncodePath` at `0xFFBF9040`, through a short branch to an
  erased-ROM trampoline at `0xFFEC0060` that builds the absolute hook address
  in the I-cache (MOV/ORR, no data literal); a direct branch to module code is
  only in range when the TCC relocate block happens to land within 32 MB of
  the ROM, which is not guaranteed.  Restored when the option is turned off or
  the module unloads,
* frame origin depends on JPEG size: L `0x10A00080`, M `0x10A14E40`,
  S `0x10A1D400` (uncached aliases, VxWorks bit 28); UYVY
  `Cb Y0 Cr Y1`, luma unsigned, chroma signed
  with 0 = neutral, stride 8544 bytes (4272 px), 4272 x 2848,
* before writing, five rows spread across the frame must pass an image-data
  check; if any fails, nothing is written,
* applied at capture time: the five-point tone curve, colour gains (folded
  into a 3x3 Q12 YUV matrix, no extra memory traffic), saturation, monochrome
  (the style's RGB weights and mono tint, folded into one Q12 row; gains and
  saturation are ignored in mono) and horizontal unsharp masking (3-tap on
  luma, through an 8.5 KB row buffer so the frame is still read and written
  once; deltas below `sharp_threshold` are left alone).

Do not run `Apply to last JPEG` on a shot taken with the capture hook on, or
the style is applied twice.

Measured on a 450D, M size, same shot (capture rows):

```text
hook off                    ~2 s
capture hook, style applied ~11 s
```

Apply to last JPEG is a full decode/transform/encode, so its time is no
longer a single fixed number.  It logs one stage line to `PSTYLE.LOG`:

```text
timing hw=1 model=0 3088x2056 read=... dec=... style=... sharp=... enc=... write=...
```

With `hw=1`, `read` is only the size-stability wait; the card read is inside
`dec` because the native path decodes the file directly.  With `hw=0`,
`read` is the full file read and `dec+style` is the fused picojpeg
decode/transform loop.  `model=1` is the fast YUV path; its `style` time
includes the horizontal sharpen and `sharp` is 0.

and the status line shows `done <ms> ms`.  The earlier ~40 s figure was the
picojpeg decode on M; the native ROM decoder is much faster.

The ROM decoder returns its frame through the uncached DMA alias.  The post
path snapshots it with `ml_dma_snapshot()` and runs the style and sharpen
passes through the cacheable alias, then commits before the encoder reads it.
Reading and writing the whole frame uncached costs about 0.36 s/MB
(PITFALLS 3.20), which used to be most of the post-path time.  The capture
hook cannot use that alias: its frame is live and written by the Canon path.

The hook itself finishes in under a second.  The remaining cost is the write
into the capture frame: roughly 0.36 s per MB written, paid after the hook
returns, and independent of the image content (an identity transform costs
the same).  Writing 1 row costs nothing; writing the full 24 MB frame costs
about 9 s.  This memory behaviour, not the style maths, sets the floor for
capture-time processing.

Not every capture stage can be reached this way: the hook runs once per shot,
guarded by a five-row image check (`g=1f` in the menu), and the frame is the
full-resolution develop buffer (4272 x 2848, YUYV) even when the JPEG is
smaller.

Debug options in the menu: `Capture rows` limits how many rows are written
(`ALL` is normal), `Capture dry` counts hook entries without writing.  The
status line reads `ON g=1f i1 a1 400ms`: guard mask, hook entries, actual
applications, accumulated time.

Built-in styles: Standard, Portrait, Landscape, Neutral, Faithful,
Monochrome, Kodak Gold 200, Classic Chrome, Vision3 250D, Kodak 2383,
Kodak Tri-X 400, CineStill 800T, Kodak Portra 800 and Newspaper.
The film looks are first-pass approximations, not measured profiles; there
is no grain or halation pass yet.

User styles are text files in `B:/ML/PSTYLES/*.PST`.  They are loaded when
`Picture Styles` is opened, via `Reload user styles`, or by the editor.
Example `MYST.PST`:

```text
PST1
name=My Style
code=MYST
curve=0,64,128,192,255
gains=256,256,256
saturation=256
vibrance=0
split_balance=128
split_shadow=0,0,0
split_highlight=0,0,0
sharpness=3
sharp_threshold=0
mono=0
mono_weights=77,150,29
mono_tone=0,0,0
wb_mode=-1
wb_kelvin=5200
wb_gm=0
wb_ba=0
wb_gain_r=0
wb_gain_g=0
wb_gain_b=0
iso=-1
```

`vibrance` is Q8 (256 = +1.0).  Split toning adds signed
RGB offsets (-64..64) to shadows and highlights around
`split_balance` (0..255, 128 = mid).  `sharp_threshold`
(0..255) skips sharpening where the local luma delta is
smaller; 0 always applies.  `mono_tone` is a signed RGB tint
(-64..64) added proportionally to luma; 0,0,0 is neutral.
`mono_weights` are raw RGB weights 0..256; 256 is valid.  The
post and capture paths both apply them before the curve, and
gains and saturation are ignored in mono.
`wb_mode` -1 means the style does not set WB: selecting it restores the
WB saved before the first style change, or **Auto WB** when no saved value
is known.  0 auto, 1 sunny, 2 cloudy,
3 tungsten, 4 fluorescent, 5 flash, 6 custom, 8 shade, 9 kelvin.
On the 450D, mode 9 selects **Custom WB**, because the camera
has no Kelvin mode; measure the custom WB with a white object.
`wb_kelvin` is kept for other ports and is ignored on the
450D.  `wb_gm`/`wb_ba` are the WB shift,
`WB_SHIFT_MIN..WB_SHIFT_MAX` in `property.h`.  `iso` -1
leaves it alone, 0 is Auto, and 100..1600 are applied once
when the style is selected while the capture hook or Auto post is active.
These fields configure the camera; they are not part of the
JPEG maths.  Turning the active mode OFF restores the saved
pre-style WB/ISO when the values were not changed manually.
An ISO-only style still restores the WB, because it has no `wb_*` fields.
The 450D stores custom WB gains but does not apply them.
Missing keys default to neutral, so older `.PST` files still
load.  Vibrance and split toning are colour-only; mono styles
ignore them.

Vibrance factors and split-toning weights are precomputed into
256-entry LUTs.  The post and capture pixel loops contain no
division; the only `__aeabi_idiv` in the module is in the LUT
builder (once per style or shot), not per pixel.

Up to 32 user styles are loaded.  Missing fields use Standard defaults.
Invalid values are clamped; invalid files are skipped.

## Style editor

Menu: **Shoot -> Picture Styles -> Editor**

The editor creates auto-named user styles (`Custom 01`, code `C01`):

* numeric tone-curve points `0/64/128/192/255`,
* red/green/blue gains,
* saturation, vibrance and split toning (balance plus shadow/highlight RGB),
* sharpness and sharpening threshold,
* monochrome and mono weights, plus mono toning,
* `New`, `Edit current`, `Save`, `Delete`, `Reload`, `Apply to last JPEG`.

There is no live preview in the camera.  `Apply to last JPEG` saves the style,
selects it and runs the normal JPEG pipeline.  The camera editor preserves the
style's camera WB/ISO fields; set them with the PC editor.  For a PC preview
of the same file, see the PC editor section below.

## PC editor

`modules/ps_post/styles/pst_editor.html`
is a single-file browser editor for the same `.PST` files.  It needs no
server, libraries or build step: open it in a browser and drop a JPEG on the
preview.

* presets generated from the distributed style resources, and five draggable
  tone-curve points,
* editor-only derived tone controls: `Contrast`, `Black point`, `White point`,
  `Shadows`, `Highlights`, `Midpoint`; they rewrite the five curve points,
* editor-only derived colour controls: `Gain`, `Temperature`, `Tint`; they
  rewrite the R/G/B gains,
* red/green/blue gains, saturation, vibrance, split toning, sharpness,
* monochrome with channel weights, toning and presets (Sepia, Vintage, ...),
* camera WB mode (Kelvin selects Custom on the 450D), WB shift and ISO,
  stored in the `.PST` and applied by the camera when the style is selected;
  they are not part of the preview,
* each section is collapsible and has its own `Reset` button, which restores
  that section from the loaded preset/.PST or, if none was loaded, from the
  startup defaults,
* zoom and pan: wheel zooms at the cursor, drag pans, `Fit` returns to the
  whole frame.  Zoom re-crops the original image, so 100% shows source pixels
  instead of an enlarged 960 px proxy,
* split view against the original, drag the divider,
* post and capture sharpen preview modes,
* load and save the exact `PST1` text format used by `ps_style_save()`;
  the generated file is shown in the panel as well.

Copy the saved `CODE.PST` to `ML/PSTYLES/` on the card and run
`Reload user styles` on the camera.  Use a shot taken with the camera set to
Neutral as the base.  The preview runs the post-path maths on a 960 px proxy,
so decoder and encoder differences remain; it is a look preview, not a
pixel-exact copy.

Menu: **Shoot -> Picture Styles**

* `Style` - selects the look.  Changing it can also apply the style's camera
  WB/ISO when the capture hook is ON.
* `Capture hook` - apply the style to the developed frame before encode.
  The choice is saved; when enabled it is installed at module load and also
  applies the style's camera WB/ISO.  JPEG only; RAW-only and RAW+JPEG shots
  are skipped.  Turning it on turns `Auto post` off.
* `Post options` - post-processing options.  All are saved:
  * `Auto post` - style each new JPEG after it is written to the card.  The
    JpegEncodePath patch stays installed in observe mode and a module task
    runs the same post path as `Apply to last JPEG`, with the current style,
    model and scale.  By default the output is `DCIM/PSTYLE` and the original
    stays untouched; `Overwrite original` replaces the source instead.  JPEG
    only; RAW and RAW+JPEG are skipped.  Turning it on
    turns `Capture hook` off; the two are mutually exclusive.  It also
    applies the style's camera WB/ISO on selection, and turning Auto post off
    restores the saved pre-style values.  Default ON.
  * `Overwrite original` - write the styled JPEG directly over the source
    JPEG instead of `DCIM/PSTYLE`.  Applies to `Auto post` and `Apply to last
    JPEG`; the capture hook already writes a styled frame in place.  This is
    destructive: a failed write can leave the source incomplete and the rest
    of the EXIF is not kept.  A minimal APP1 with only the source orientation
    tag is added, so portrait shots stay upright.  Default OFF.
  * `Refresh index` - after a successful overwrite, re-scan the source in
    Canon's FC catalog and drop its RSC thumbnail cache item, so Playback
    shows the new image without a reboot.  Default ON.
  * `Refresh last file` - manual retry for the same refresh on the last
    styled file.  Use it if Playback still shows the old image, for example
    when `Refresh index` is OFF or the automatic rescan found the catalog
    busy.  The status line shows the two ROM return codes; `PSTYLE.LOG`
    records the handle and results.
  * `Progress screen` - during post processing, show a black full-screen page
    with an icon, `Applying <style> picture style` and the current stage.  An
    optional `ML/PSTYLES/<CODE>.BMP` is decoded directly: uncompressed
    4/8/24/32-bit BMPs are accepted, the BMP palette is read for 4/8-bit
    files, and colours are mapped to the nearest ML 16-colour entry.  Without
    an icon, a generated film strip uses the style's shadow, mid and highlight
    colours.  The page is rendered into the idle buffer and repainted every
    20 ms following `platform/450D.110/docs/PHOTO_MODE_WINDOWS.md`.  Status-bar
    messages are suppressed while the page is visible.  OFF keeps the status
    bar and leaves the view usable.  Default ON.
  * `Hardware JPEG` - use the ROM decoder, then apply the style and
    re-encode.  Native build only; S full, M/L half scale by default.  Do not
    mix with picojpeg without rebooting.  Default ON in ROM builds.
  * `Post model` - `RGB` follows the PC editor's per-channel gain, curve,
    saturation and split maths.  `YUV fast` uses the capture hook's YUV matrix
    and curve-on-Y model: much faster, but it is not editor-identical.
    Default YUV fast.
  * `Post scale` - hardware JPEG only.  `Auto` uses the `hw_max_kb` cap,
    `1/2` and `1/4` decode a smaller frame for speed.  Default Auto.
  * `WB/ISO on select` - apply the style's `wb_*` and `iso` fields when the
    Style changes and Capture hook or Auto post is ON.  Off leaves the camera
    untouched.  Default ON.

The camera's WB mode and shift can also be set and read directly from
`Expo -> White Balance -> WB mode` / `WBShift G/M` / `WBShift B/A`.
The 450D has no Kelvin mode; `WB mode` offers Auto, Daylight, Shade, Cloudy,
Tungsten, Fluor., Flash and Custom.  The ROM1 preset table and the valid mode
set are documented in
`../../platform/450D.110/docs/investigations/white-balance/README.md`.
* `Status` - last result.
* `Apply to last JPEG` - processes the newest JPG in `DCIM/NNNNCANON`.
  It scans every Canon still folder, then picks the highest-numbered folder
  that contains a JPEG and the highest file number inside it.  Folder numbers
  are compared, not raw file numbers, because Canon can reset file numbering
  when it starts a new folder.  `DCIM/PSTYLE` is never scanned.
  The output name is `DCIM/PSTYLE/NAME_CODE.JPG` (for example
  `DCIM/PSTYLE/IMG_1234_GOLD.JPG`).  With `Overwrite original` ON the source
  path is used instead and no `PSTYLE` copy is made.
* `Restore camera WB/ISO` - restore the values saved before the first
  style-driven change.  Unloading the module also restores them, but only for
  values that still match what the module set; a manual WB/ISO change is kept.
* `Editor` - create/edit user styles; see above.
* `Reload user styles` - rescan `B:/ML/PSTYLES`.
* `Capture debug` - capture diagnostics:
  * `Log` - append results to `A:/ML/LOGS/PSTYLE.LOG` or
    `B:/ML/LOGS/PSTYLE.LOG`.
  * `Capture rows` - limit how many rows the hook writes (`ALL` is normal).
  * `Capture dry` - count hook entries without writing the frame.
  * `Capture cache` - write the styled frame through the cacheable alias and
    flush only the frame's own cache lines.  The choice is saved.  Test with
    `Capture rows` first.  The uncached path writes straight to DRAM and
    avoids all cache maintenance; the cached path is faster but touches the
    frame lines only, never the ROM data fakes.  `PSTYLE.LOG` gets one
    `capture: q2=... rows=... cache=... ms=...` line per applied frame.
  * `Quality 2f`, `Quality 2/3` - the quality words seen at the last encoder
    entry.  The second word (property 30) is the actual capture format:
    `3010000` JPEG, `3060000` RAW, `3070000` RAW+JPEG.

Limits in this milestone:

* JPEG only; CR2 is not decoded.  The capture hook skips RAW-only and
  RAW+JPEG; for a RAW+JPEG shot, use `Apply to last JPEG` for a styled copy.
* up to 32 user styles from `B:/ML/PSTYLES/*.PST`; the editor names them
  automatically (`Custom 01`, `C01`, ...).  There is no in-camera text input.
* No in-camera live editor preview; the PC editor above previews `.PST` files,
  and `Apply to last JPEG` remains the in-camera check.
* No full EXIF is written to the output.  With `Overwrite original` ON, only
  the source orientation tag is added; the `DCIM/PSTYLE` copies have no EXIF,
  so portrait shots there may appear rotated in viewers that rely on EXIF.
* Full-size L images use about 22.4 MB (18.2 MB YUV12 plus a 4 MB JPEG tail).
  Very large JPEG output fails cleanly instead of risking the heap.
* The hardware path decodes the file directly, so the JPEG is read from the
  card once; `jpeg_rom_decode_file()` owns that buffer.  The picojpeg path
  reads the file into an `fio_malloc` buffer, cache-snapshots it with
  `ml_dma_snapshot()`, and checks for a JPEG SOI.  In both cases the file
  size must be stable for about 200 ms first.
* The hardware encoder is busy while playback/menu is active, so the task
  exits playback and waits for the GUI to become idle.
* The image width is padded to a multiple of four for the ROM encoder.

Build:

```sh
export PATH=/home/$HOME/work/tc/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH
make -C modules/ps_post
```

Install `ps_post.mo` with the `autoexec.bin` and `450D_110.sym` from the same
build.
