# 450D Picture Style investigation

Status: **post path implemented; capture path implemented as an opt-in hook.**
The static investigation and the empirical characterisation are recorded here,
and the capture-frame work is in `../capture-yuv-hook/README.md`.

Scope: understand how the Canon EOS 450D applies Picture Style to a JPEG, so
the port can decide whether to reuse Canon code or reimplement the look.

The short answer is in section 1.  Addresses are virtual addresses in
`/home/$HOME/work/ROM1.BIN` (base `0xFF800000`, first 8 MiB valid).

---

## 1. What Canon does

Picture Style is applied **after the shutter but before the JPEG is written**,
during the in-camera develop stage.  It is not a playback filter and it is not
a post-processing pass over a JPEG file.

Consequences:

- Changing `PROP_PICTURE_STYLE` after a shot changes the next capture, not the
  file already on the card.
- There is no camera-side "open this JPEG and re-apply Landscape" feature on
  the 450D.
- The only Canon code that adjusts an existing JPEG is the DirectPrint/DPOF
  image-optimize path (`Dp_*`), which takes numeric brightness, contrast,
  saturation, hue and sharpness values.  It does not implement Picture Style
  presets.
- Post-JPEG restyling cannot exactly reproduce Canon's result because
  highlight/shadow clipping, sharpening and 4:2:0 subsampling are already
  baked into the JPEG.

The style selection is stored as a property.  The six adjustment values are
stored in a 24-byte record per style.  Those values are user offsets on top of
a separate base look: Standard, Portrait and Landscape all default to
contrast 0 / saturation 0 / colour tone 0, yet they look different.  The base
look (tone curve, colour matrix, sharpening, monochrome mix/toning) is the
part that is not in the 24-byte record.

---

## 2. Verified property model

### 2.1 Selected style

- `PROP_PICTURE_STYLE` = `0x80000028`, 4 bytes.
- 450D values: `0x81` Standard, `0x82` Portrait, `0x83` Landscape,
  `0x84` Neutral, `0x85` Faithful, `0x86` Monochrome, `0x21` User 1,
  `0x22` User 2, `0x23` User 3.  There is no Auto style on this body.
- `0x02040000` is **not** a picture-style mirror: it is
  `PROP_LCD_BRIGHTNESS` (4 bytes, 1..7; verified 2026-12-02, PITFALLS 6.8).
  `0x02040001` remains the unconfirmed selected-mode candidate.

### 2.2 Per-style adjustment records

Nine persistent 24-byte records:

| Style | Property |
|---|---|
| Standard | `0x02060001` |
| Portrait | `0x02060002` |
| Landscape | `0x02060003` |
| Neutral | `0x02060004` |
| Faithful | `0x02060005` |
| Monochrome | `0x02060006` |
| User 1 | `0x02060007` |
| User 2 | `0x02060008` |
| User 3 | `0x02060009` |

Layout:

```text
+0   contrast
+4   sharpness
+8   saturation
+12  colour tone
+16  filter effect
+20  toning effect
```

Unused fields are `0xDEADBEEF`; never write zero over them.  Monochrome stores
`0xDEADBEEF` in saturation/colour tone and 0 in filter/toning.

The camera caches the nine records in RAM at `0x4034`, 24 bytes each:

```text
0x4034 Standard   0x404C Portrait   0x4064 Landscape
0x407C Neutral    0x4094 Faithful   0x40AC Monochrome
0x40C4 User 1     0x40DC User 2     0x40F4 User 3
```

The GUI property table at `0xFF88D594` maps each style name string and RAM
address; this confirms the 24-byte stride.

### 2.3 Factory defaults

The ROM parameter block at `0xFFF90428` contains the factory records.  Each
record is `[property id][length=0x20][24 bytes of data]`.

| Style | Contrast | Sharpness | Saturation | Colour tone | Filter | Toning |
|---|---:|---:|---:|---:|---:|---:|
| Standard | 0 | 3 | 0 | 0 | DEADBEEF | DEADBEEF |
| Portrait | 0 | 2 | 0 | 0 | DEADBEEF | DEADBEEF |
| Landscape | 0 | 4 | 0 | 0 | DEADBEEF | DEADBEEF |
| Neutral | 0 | 0 | 0 | 0 | DEADBEEF | DEADBEEF |
| Faithful | 0 | 0 | 0 | 0 | DEADBEEF | DEADBEEF |
| Monochrome | 0 | 3 | DEADBEEF | DEADBEEF | 0 | 0 |
| User 1 | 2 | 6 | 3 | 4 | 0 | 0 |
| User 2 | 0 | 1 | 2 | 0 | 0 | 0 |
| User 3 | 1 | 3 | 2 | 0 | 0 | 0 |

The records also exist as `0x0206000A` / `0B` / `0C`, each a 4-byte value
`0x00000081`.  Their meaning is not established; they are probably default
style IDs for the user-style slots, not base look data.

### 2.4 Where the GUI writes

The style setters are in ROM at:

| Field | Setter |
|---|---|
| Sharpness | `0xFF88ED60` |
| Contrast | `0xFF88EEFC` |
| Saturation | `0xFF88F09C` |
| Colour tone | `0xFF88F23C` |
| Filter effect | `0xFF88F3DC` |
| Toning effect | `0xFF88F57C` |

Each setter writes one field into the RAM record and then requests the whole
24-byte property.  These are the functions that produce the
`FlavorSharpness`, `FlavorContrast`, ... debug strings.

### 2.5 Property satellite / mirrored properties

The handler at `0xFFC31420` (registered around `0xFFC31638`) uses the table at
`0xFFC31394`:

```text
0x02060000 -> 0x03000001 0x03010001 0x03020001 0x00060001
0x02060001 -> 0x03000002 0x03010002 0x03020002 0x00060002
0x02060002 -> 0x03000003 0x03010003 0x03020003 0x00060003
...
0x02060006 -> 0x03000007 0x03010007 0x03020007 0x00060007
```

Only the six base styles appear here; User 1-3 are not in this table.  The
handler propagates a change across the three `0x03xxxxxx` properties and the
`0x0006xxxx` group.  These look like per-mode or per-colour-space mirrors of
the style settings, not the base look.  The exact consumer of the `0x03xxxxxx`
properties is still unknown.

Property lists at `0xFF84DB30` and `0xFF85B300` include `0x80000028` plus
`0x02060001`-`0C`; the list at `0xFF84DB34` is referenced from `0xFF84DD64`,
which builds a runtime property list containing raw style values `0x81`-`0x91`.

Two `prop_register_slave()` registrations also include `0x80000028`:

```text
0xFF859F00  37 properties, handler 0xFF85B0A8
0xFFABF81C  42 properties, handler 0xFFAC14A0
```

The second list contains `0x80000028`, `0x02060000`, `0x0206000A`-`0C` and
`0x02040003`.  `0xFFAC14A0` is a generic dispatcher: it allocates a 12-byte
message (`property, addr, len`), stores the property value in a state object
at `0x00007E14`, and posts the message.  Simple field setters nearby write
this state object at offsets `+0x14` to `+0x4C` (for example `0xFFAC1744`
writes `+0x18`, `0xFFAC1758` writes `+0x14`, `0xFFAC176C` writes `+0x1C`).
The surrounding strings are `vl_*` (LiveView), so this registration is
probably the LiveView state path, not the still-develop consumer.

The first list (`0xFF859F00`) uses a generic GUI dispatcher at `0xFF85B0A8`
and is also not the develop consumer.  So the registration lists alone do not
explain how the style reaches `JpegDevelop()`; they mainly confirm which
properties Canon treats as a group.

---

## 3. Develop path

The capture-to-JPEG path is:

```text
Develop task entry                 0xFF817C4C
  [PDev] Start PreDevelop Jpeg     0xFF817528
  PreDevelop helper                0xFF817548   (builds 416-byte + 40-byte structs)
  [Dev] Start Develop YPack image  0xFF8181AC
  PreDevelop Jpeg message handler  0xFF81822C
  image conveyor                   0xFF855E34 / 0xFF855D54
  [IMC] DevelopCompJPEG            0xFF856214
  [IMC] DevelopCompCRAW            0xFF8561FC
Develop.c                          0xFFAB8EB0
  JpegDevelop                      0xFFAB8F90
  LosslessDevelop                  ~0xFFAB9484 (string)
  RawToJpeg                        0xFFAB9F68
DPATH / JPEG encode                0xFFBF9000 region
  [DPATH] JPG_EN ...               0xFFBF9004
  [DPATH] JPG_EN LUCKY Enable      0xFFBF9210
  [DPATH] LUCKY Enable             0xFFBF8910
```

`JpegDevelop()` takes a develop-parameter struct in `r0`.  It reads fields at
`+0x00`, `+0x04`, `+0x08`, `+0x0C` (16-bit flags), `+0x10`, `+0x14`, `+0x20`,
`+0x28`, and calls `0xFFD15AC0`, `0xFFCFBE4C`, `0xFFD13750`, etc.  The exact
field that carries Picture Style has not been identified yet.

The develop task does **not** call `prop_get_value()` for
`PROP_PICTURE_STYLE` or `0x0206000x`.  A scan of all callers of
`prop_get_value()` (`0xFFC35458`) found only properties 0, 2, 3, 4 and
unrelated `0x800000xx` properties in the develop region.  The style therefore
reaches the pipeline by another route: a property-change callback, a shared
parameter block, or a table indexed by the style value.

The DPATH JPEG-encode setup at `0xFFBF9238` indexes a RAM table at
`0x0000CEB0` with 52-byte records, using `[param + 0x11]` as the index, and
reads 16-bit fields at `+20` / `+22`.  The table is built at runtime, not in
ROM.  The index is probably image size/quality, not Picture Style, but this
has not been proven.

A style-ID validator at `0xFFC11430` logs `[CLR] Wrong PictureStyle ID` and
accepts `0x81`-`0x86` and `0x21`-`0x23`.  It indexes 16-bit tables and checks
values in the `0x41`-`0x43` range.  Its caller and data tables are not mapped;
this is a candidate colour/encode-side style handler.

---

## 3A. Capture-time YUV probe

`modules/ps_probe` is a logging-only probe for the capture JPEG encoder.  It
does not change image data or persistent settings.

```text
JpegEncodePath entry      0xFFBF9040
original first word       0xE92D40F0  (push {r4,r5,r6,r7,lr})
return                    0xFFBF9044
trampoline cave           0xFFEC0080
```

The hook records the caller LR, the argument pointer and the first 0x24 bytes
of the argument struct built by `ProcessJpegEncodePath`, plus r1-r6.  Capture
records stay in module memory; the menu action dumps them to
`ML/LOGS/CPROBE.LOG`.

Menu: **Debug -> JPEG encode probe**.

Use it to identify the YUV buffer pointer, dimensions and format before any
pixel modification.  A later capture-time pass would apply tone/chroma/unsharp
directly to that buffer before `JpegEncodePath`.

---

## 4. Post-JPEG Canon path (DirectPrint)

This is the only Canon code that transforms an existing JPEG:

```text
Dp_JpegToYuvNew                   0xFFA8A3A8
Dp_Sharpness_Yuv                  0xFFA92403 string; implementation nearby
Dp_CreateSatTable                 0xFFAA55B6 string
Dp_SetToneTable                   0xFFAA5960 string
Dp_SetTable_MixY                  0xFFAA594A string
brightness/contrast params        0xFFA94818
saturation/hue params             0xFFA94840
Dp_YuvToJpeg                      0xFFA9F824
ExecuteYuvSharpness               0xFFC5B198 string
[IMP] SharpnessRate               0xFFC5273C string
```

It is used for printing/DPOF, not for Picture Style.  It is still useful as a
reference implementation for a post-JPEG pipeline: JPEG decode -> YUV ->
tone/colour/sharpness -> JPEG encode.  It also shows the parameter ranges and
the shape of Canon's tone/saturation tables.

---

## 5. Step 1 result: what is confirmed and what is open

Confirmed:

- The property model, RAM cache and factory defaults.
- The GUI setters and their property requests.
- The develop task / `Develop.c` / IMC call graph.
- Picture Style is applied before the card write, not by replaying a style
  over a finished JPEG.
- The 24-byte records are user offsets, not the complete style look.

Open:

- The exact develop-parameter field that carries the style.
- The base style tables: tone curve, 3x3 colour matrix, sharpness amount and
  kernel, monochrome filter weights and toning curve.
- Whether the base look is in ARM-visible ROM or fixed in the DPATH/LUCKY
  image pipeline.
- The role of the `0x03xxxxxx` mirrored properties.
- The role of the `0xFFC11430` style-ID validator.

---

## 6. Step 2: how to find the base style data

Next probes, in order:

1. **Find the consumer of `PROP_PICTURE_STYLE`.**
   - Locate the property handler registration for `0x80000028`.
   - The property list at `0xFF84DB34` is referenced from `0xFF84DD64`;
     trace the function that builds and registers that list.
   - Watch for a write to a global that is later read by the develop task.

2. **Trace the develop parameter struct.**
   - Follow the 416-byte struct built in `0xFF817548`.
   - Find who writes the style field and whether it is a raw ID or a pointer
     to a parameter block.
   - Check whether `JpegDevelop()` receives that block or a copy.

3. **Inspect the DPATH/LUCKY register setup.**
   - `0xFFBF9238` is the JPG_EN setup.  Identify the index at `+0x11` and
     the 52-byte RAM table at `0x0000CEB0`.
   - Look for another table keyed by the raw style ID (`0x81`-`0x86`) or by
     the style index (`1`-`6`).
   - Search the DPATH region for 9-entry or 6-entry tables of tone curves,
     3x3 matrices or sharpness kernels.

4. **Search for base-look tables in ROM.**
   - Candidate regions: `0xFFAB8000`-`0xFFABA000` (Develop.c),
     `0xFFBF0000`-`0xFFC00000` (DPATH), `0xFFC10000`-`0xFFC20000` (colour),
     `0xFFCB0000`-`0xFFCC0000` (JpCore).
   - A Picture Style base record is likely a small struct: tone curve pointer
     or LUT, nine colour-matrix coefficients, sharpness amount/radius,
     monochrome weights.
   - Search for tables of 6 or 9 pointers into LUT-like data.

5. **Decide the boundary.**
   - If the base data is readable in ROM, extract it and document the format.
   - If it is only in the fixed-function pipeline, mark it as hardware and
     switch to empirical characterisation (step 3).

---

## 7. Step 3: empirical characterisation

Goal: derive the per-style look from Canon JPEGs without needing the tables.

### 7.1 Capture

Use a tripod, fixed exposure, fixed WB, RAW+JPEG, mirror lockup, and the same
lens.  Capture a test scene in all nine styles, then repeat with a second
scene for validation.

Targets:

- 21-step grey wedge: tone curve / contrast.
- ColorChecker or saturated colour patches: colour matrix and saturation.
- Slanted edge or resolution chart: sharpness / MTF.
- Colour patches with Monochrome: filter effect weights.
- Neutral grey with Monochrome: toning curve.

### 7.2 Derive

- **Tone:** plot input wedge luminance (from RAW) against output JPEG luma.
  Fit a 256-entry LUT per style.
- **Colour:** solve a 3x3 matrix from RAW RGB to JPEG RGB on the patches.
  Check whether the style is a matrix, a chroma scale, or a hue rotation.
- **Sharpness:** measure the slanted-edge MTF and fit an unsharp-mask
  amount/radius pair.
- **Monochrome:** solve channel weights from colour patches; fit the toning
  curve from the grey wedge.

Separate the base look from the 24-byte offsets by shooting each style at
several sharpness/contrast/saturation settings.  The offset response should
be linear or table-driven and can be subtracted.

### 7.3 Host harness

Proposed layout under this directory:

```text
data/        captured JPEGs and RAW files
plots/       tone curves, MTF, colour error
host/        Python analysis scripts
```

The harness should:

1. Decode JPEG (Pillow/OpenCV) and RAW (dcraw or the existing ROM tools).
2. Extract the MakerNote style name and parameters for grouping.
3. Produce per-style LUTs/matrices and a JSON table.
4. Render a JPEG with the derived model and compare to the Canon JPEG
   (PSNR/SSIM, colour error, edge profile).

A dependency-free starting point is `host/analyze_jpeg.py`.  It decodes with
`djpeg`, reads Canon tags with `exiv2`, and emits JSON with luma percentiles,
a luma histogram and optional patch means:

```sh
python3 host/analyze_jpeg.py IMG_0789.jpg --exif
python3 host/analyze_jpeg.py IMG_0789.jpg --patch 100,100,32,32 --patch 200,100,32,32
```

Do not commit camera RAW files or large JPEGs to the repository; keep the
derived tables and the scripts only.

### 7.4 Baseline image check

`/home/$HOME/work/IMG_0789.jpg` is a real 450D JPEG.  `exiv2 -pa` reports:

```text
Exif.CanonPr.PictureStyle   Standard
Exif.CanonPr.Sharpness      3
Exif.CanonCs.Contrast       Normal
Exif.CanonCs.Saturation     Normal
Exif.CanonCs.ColorTone      0
Exif.CanonPr.ToneCurve      Standard
```

This confirms the MakerNote tags to group test shots by and matches the
Standard factory defaults in section 2.3.  It is only one style, so it is a
baseline, not a full characterisation.

### 7.5 PC style editor

`modules/ps_post/styles/pst_editor.html` is a self-contained browser editor
for `ML/PSTYLES/*.PST`.  No server, Python package or build step is needed; it
is one ASCII HTML file, and any file picker or drag-and-drop supplies the
image.

What it does:

- carries the 14 distributed style resources under
  `modules/ps_post/styles/*.PST` as presets, and saves `CODE.PST` in the same
  `PST1` text format as `ps_style_save()`; run
  `modules/ps_post/styles/build_styles.py --html` after tuning the source
  files;
- parses `.PST` with the same rules as `ps_post_store.c`: Standard defaults,
  unknown keys ignored, numbers clamped per field, sanitized code, and the
  mono weight fallback when the weights sum to zero;
- renders a live preview on a 960 px proxy: Q8 gains, BT.601 luma, saturation
  blend, the 64ths-interpolated five-point curve, then a luma unsharp pass;
- offers both sharpen kernels: post (`4c+up+down+left+right`, amount `s*32`)
  and capture (`2c+left+right`, amount `s*28`), matching `ps_post_jpeg.c` and
  `ps_post_capture.c`; a luma delta below `sharp_threshold` is left unchanged;
- keeps each group in its own collapsible section; every section has a
  `Reset` button that restores it from the loaded preset/.PST, or from the
  startup defaults when no preset has been loaded;
- has editor-only derived controls that rewrite the stored fields:
  - tone: `Contrast` (64/192 around 128), `Black point` (curve 0),
    `White point` (curve 4), `Shadows` (curve 1), `Highlights` (curve 3),
    `Midpoint` (curve 2).  Contrast is -100..+100; the offsets are -64..+64,
  - colour: `Gain` (all gains, 100% neutral), `Temperature` (R vs B),
    `Tint` (G vs R+B); neutral is 100/0/0.
  Editing a point or channel makes the current curve/gains the new base and
  resets the derived controls.  The `.PST` stores only the resulting curve and
  gains;
- stores vibrance (Q8) and split toning (balance 0..255 plus two signed RGB
  offsets, -64..64) in the `.PST`.  Both run after the tone curve; the factor
  and luma weights are precomputed into 256-entry LUTs, so there is no
  per-pixel division (PITFALLS 3.21);
- stores mono tone as a signed RGB tint (-64..64), applied proportionally to
  luma only when mono is enabled; 0,0,0 is neutral.  The editor also has Mono
  presets (Sepia, Vintage, ...) that set the weights and tone; the `.PST`
  stores the resulting values, not the preset name;
- optionally stores camera WB (mode or Kelvin, plus GM/BA shift) and ISO.
  Selecting the style applies them once while the capture hook or Auto post
  is active; turning the active mode off or unloading the module restores the
  pre-style values when they were not changed manually.  A style with no
  `wb_*` fields restores the saved pre-style WB, or Auto WB if no value is
  saved.  The 450D has no
  Kelvin mode: Kelvin selects Custom WB.  `Expo -> White Balance -> WB mode`
  and `WBShift` set and read the mode and shift.  The 450D writes use
  `prop_request_change_450d()` (PITFALLS 17.13);
  the ROM1 preset table and menu order are in
  `../white-balance/README.md`;
- zooms and pans by re-cropping the source image (wheel at the cursor, drag to
  pan, `Fit` to reset), so 100% is native pixels rather than an enlarged
  960 px proxy; the style pass always runs on the visible crop;
- split view, draggable curve points, and a text dump of the generated file.

Fidelity: the pixel maths matches the module, including the 255 quirk
(`c3 + 63/64 * (c4 - c3)`).  The preview runs on a camera JPEG, which already
carries the camera's own Picture Style, so shoot Neutral for a clean base.
The browser decoder and any re-encode differ from picojpeg and the Canon
encoder by a few levels, and the image is a proxy, so this is a look preview,
not a pixel-exact copy.

Verification: headless Firefox loads the page and runs an in-page test set
(14 styles, curve samples, both sharpen kernels on a known 5-pixel row, the
parse/clamp rules and byte-exact file output); all checks pass.  The editor
preset table is generated from `modules/ps_post/styles/*.PST`; run
`build_styles.py --html` after changing it.

Host timings measured on the build machine (Firefox 150, Python 3.14, no
third-party packages):

```text
djpeg, 4272 x 2848 JPEG           0.05 s
djpeg -scale 1/4                  0.015 s
ffmpeg filter chain, 12 MP        0.6 s
editor render, 960 x 640 proxy    20-40 ms
editor render at 590% zoom        24-33 ms
```

The first render after a page load can read ~130 ms while the canvas and
layout warm up; subsequent renders are in the ranges above.

The in-page suite is 41 checks after the zoom work (presets, per-section
resets, curve LUT, both sharpen kernels, parse/clamp, crop and zoom-anchor
maths); all pass.

### 7.6 Capture hook and post path: measured timings

Hardware: 450D, firmware 1.1.0, M-size JPEG, same scene, `modules/ps_post`.
The capture hook patches `JpegEncodePath` and styles the developed YUV frame
in place; `Apply to last JPEG` is the post path (decode, style, ROM encode).
Frame map, cave installation and DMA detail are in
`../capture-yuv-hook/README.md`.

Wall time from shutter press to the camera being ready again:

| case | wall time |
|---|---|
| hook off | ~2 s |
| hook installed, dry run (counts entries, writes nothing) | ~1.6 s |
| hook on, style applied | ~10-11 s |
| `Apply to last JPEG`, picojpeg build, before the cache fix | ~40 s |

The hook adds about 8-9 s to the ~2 s baseline.  Its own timer is far smaller:
one entry per shot, 73-95 ms over two shots (Monochrome, full frame):

```text
ON g=1f i1 a1 73ms      (g=1f = all five guard rows passed)
```

Rows sweep, same shot, hook on, Monochrome:

| rows written | bytes | wall time | hook timer |
|---|---|---|---|
| 64 | 0.55 MB | 1.7 s | 219 ms |
| 512 | 4.4 MB | 3.1 s | 692 ms |
| 1024 | 8.7 MB | 4.7 s | 289 ms |
| 2848 (ALL) | 24.3 MB | 11 s | 968 ms |

The hook timer readings are noisy (512 rows measured higher than 1024); the
wall times are the reliable signal.  Subtracting the ~1.6 s baseline gives
about **0.36 s per MB written** (~2.8 MB/s effective, ~1.5 ms per 4 KB page).
The measurement properties:

- proportional to bytes written, not bytes changed: an identity transform
  (Neutral) costs the same as a strong style;
- independent of JPEG size: styled 1.59 MB versus unstyled 1.79 MB, yet the
  styled shot is the slow one, so card and encoder bandwidth are not the
  cause;
- the L/M/S frame origins (`0x10A00080`, `0x10A14E40`, `0x10A1D400`) are
  uncached aliases (`CONFIG_VXWORKS`, bit 28), so this is uncached store
  bandwidth, not a cache flush;
- absent when nothing is written: dry run returns in ~1.6 s, style not applied;
- not caused by the patch: with the hook installed but not writing, the camera
  is as fast as with no hook;
- byte-at-a-time frame access measured ~4 s; 32-bit words with eight in flight
  gave ~0.45 s for the same traffic, so the implementation uses word writes.

The `Capture cache` debug option (under `Capture debug`) is the alternative:
it reads and writes the frame through the cacheable alias, line by line, and
flushes only those frame lines with `clean_invalidate_d_cache_line()`.  It
avoids the global `clean_d_cache()` that would discard ROM data fakes.  Test
it with `Capture rows` 64/512 before using it for real shots; the expected
gain is several times on the frame traffic, not on the style maths.

Consequence: the floor for full-frame capture-time styling is about 9 s of
memory cost, not arithmetic in the style code.

Post-path note: the ROM decoder returns its YUV frame through the uncached
alias as well.  `ps_post` now snapshots the decoded frame with
`ml_dma_snapshot()` and runs the style and sharpen passes through the
cacheable alias, then commits before encoding.  The ~40 s row above predates
the native decoder default and that fix.  The module logs
`timing hw=... model=... read=... dec=... style=... sharp=... enc=... write=...`
and the status line shows `done <ms> ms`, so re-measure the post path on
hardware.  `Post model` selects the RGB path (PC-editor maths) or the YUV
fast path (capture-hook maths); `Post scale` selects Auto, 1/2 or 1/4.

First L measurement with the timing log (2136x1424 after the ROM decoder's
scale-2 choice, same source):

| stage | Tri-X 400 (mono) | Kodak Gold 200 |
|---|---|---|
| read from card | 1590 ms | 757 ms |
| decode | 914 ms | 628 ms |
| style | 5796 ms | 11266 ms |
| sharpen | 2544 ms | 2576 ms |
| encode | 108 ms | 129 ms |
| write | 965 ms | 1702 ms |
| total | 11921 ms | 17064 ms |

The style pass, not decode or encode, was the bottleneck.  The log also
showed `source not 32-aligned; re-reading through decoder`: the native path
read the whole file into an `fio_malloc` buffer, then re-read it through the
decoder.  The native path now calls `jpeg_rom_decode_file()` directly (one
read), and the style loop uses separate mono/colour variants with a
packed-RGB helper instead of `r/g/b[4]` arrays.  Sharpening processes four
interior pixels per iteration.  The next log shows the new split.

Counter notes from the debugging:

- the per-shot counters reset on the first entry for a new frame signature;
  before that, the counters were cumulative across shots (an earlier reading
  of `i=17` was not 17 retries of one shot);
- `CBR_SHOOT_TASK` fires after the capture pipeline on this build, so
  resetting there produced `i=0 a=0`; do not use it for pre-shot state;
- the guard samples five rows at four x positions; `g=1f` means all five
  passed.  M is verified; S and L were not re-checked after the guard became
  layout-aware.  The develop frame is 4272 x 2848 for every JPEG size.

These numbers were taken before the erased-ROM cave fix (section 7.1 of the
capture document).  The cave adds five instructions (MOV/ORR/MOV PC, I-cache
only) per shot, which is below the measurement resolution.

---

## 8. Implementation options after steps 1-3

A first JPEG-only implementation now exists as `modules/ps_post`:

- Menu: **Shoot -> Picture Styles**
- Source: newest JPG in `DCIM/NNNNCANON` folders only.  The scanner takes
  the highest-numbered folder that contains a JPEG, then the highest file
  number inside it; Canon can reset file numbers per folder, so folder order
  is the reliable key
- Model: five-point tone curve, RGB gains, saturation, monochrome mix/toning,
  unsharp-mask sharpness
- Output: `DCIM/PSTYLE/NAME_CODE.JPG`; the original is untouched by default.
  `Post options -> Overwrite original` writes the styled JPEG directly over
  the source instead (destructive; a minimal orientation APP1 is added, other
  EXIF is not kept).  The scanner never reads `PSTYLE`
- Log: `ML/LOGS/PSTYLE.LOG`
- Source is read into memory after the size is stable, checked for JPEG SOI,
  decoded from RAM and freed before the output buffer is allocated
- Status stages: reading card, decoding, sharpening, encoding, writing
- Built-in styles include Standard/Portrait/Landscape/Neutral/Faithful/Mono
  and first-pass Gold 200, Classic Chrome, Vision3 250D, 2383, Tri-X 400,
  CineStill 800T, Portra 800 and Newspaper looks
- User styles load from `ML/PSTYLES/*.PST` (text, up to 32); the Style list
  grows dynamically
- `Shoot -> Picture Styles -> Editor` edits tone points, gains, saturation,
  sharpness, mono, mono weights and mono tone; names/codes are automatic;
  Save/Delete/Reload/Apply
- camera WB/ISO can be stored per style and is applied once when the style is
  selected; module unload restores the saved pre-style values when unchanged
- No live editor preview, no in-camera text input, no CR2 decode and no EXIF
  copy in this milestone

1. **ML-native post-JPEG restyle**
   - Decode to YUV12, apply LUT/matrix/unsharp/mono, encode with
     `jpeg_rom_encode_yuv()`.
   - Reuses `yuv12_*` and `src/jpeg-rom.h`; no Canon develop state.
   - Approximate, but portable and safe.
   - Implemented in `modules/ps_post` for JPEG only.

2. **ML-native capture-time look**
   - Apply the same math to the captured YUV before JPEG encode.
   - Closer to Canon, but needs a hook in the capture/develop path and more
     memory/time.

3. **Reuse Canon DPU image-optimize**
   - Only for numeric brightness/contrast/saturation/hue/sharpness.
   - Does not provide Picture Style presets; print-specific global state.

4. **Reuse Canon develop path**
   - Highest fidelity, highest risk: expects capture buffers, hardware state
     and Canon task context.  Not recommended until the parameter block and
     hardware requirements are fully mapped.

For a 450D module, keep per-pixel loops divide-free and table-driven (AGENTS
rule).  A full-size L frame is 18.2 MB in YUV12 before the JPEG tail; plan
memory accordingly.

---

## 9. Risks and limits

- Post-JPEG restyling cannot undo clipped highlights, baked sharpening or
  chroma subsampling.
- The base look may be fixed in the DPATH/LUCKY hardware and not extractable.
- Canon's DPU path is print-specific and may not be callable safely from a
  module.
- The 450D is slow and memory-limited; a full-size post-JPEG pass needs
  measured timing before it can be a menu feature.
- The 24-byte records are user offsets; treating them as the whole style will
  produce a wrong look.

---

## 10. References

- `platform/450D.110/docs/PITFALLS.md` section 4 (Picture Style case study).
- `platform/450D.110/docs/ROM_JPEG_OPTIMIZATIONS.md`.
- `platform/450D.110/docs/investigations/rom-jpeg/README.md`.
- `/home/$HOME/work/ROM1.BIN` parameter block at `0xFFF90428`.
- `src/picstyle-noauto.c`, `src/property.h`, `src/lens.c`.
