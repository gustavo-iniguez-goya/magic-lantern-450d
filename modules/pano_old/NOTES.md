# pano — panorama capture assistant

Status: **implemented (Phase 1 MVP).**

Directory: `modules/pano`
Module name: `pano`
Output: `pano.mo`
Menu: `Shoot → Panorama`

## Goal

Help take multi-shot panoramas on the 450D with consistent overlap and no
missing areas, while keeping the full-resolution originals for external
stitching.

The module is a **capture assistant**, not an in-camera stitcher:

- show a guide and a ghost of the previous frame in LiveView (edges, with an
  optional faint stippled fill);
- detect each new still automatically;
- advance the ghost after every shot;
- write an ordered sidecar listing the frames;
- let Hugin / PTGui / ICE do the actual stitching on a PC.

This is the feature compact cameras make easy with a dedicated “Stitch Assist”
or sweep mode. The 450D does not have that pipeline, but it can still give the
same *guided capture* experience.

## Why the name is `pano`

The module short name is limited to **8 characters**:

- `src/module.h`: `#define MODULE_NAME_LENGTH 8`
- `src/module.c` truncates the `.mo` filename to `MODULE_NAME_LENGTH` before
  looking up `__module_info_<name>`.

So the filename base and `MODULE_NAME` must match and be at most 8 chars.
Existing 8-char modules (`dot_tune`, `dual_iso`, `file_man`, `mlv_lite`,
`tl_video`) confirm the limit is usable.

Chosen:

- module: `pano`
- file: `ML/MODULES/pano.mo`
- `MODULE_NAME=pano`
- `MODULE_LONGNAME("Panorama assist")`
- menu: `Shoot → Panorama`
- config keys: `pano.enabled`, `pano.overlap`, `pano.direction`,
  `pano.ghost`, `pano.detail`, `pano.style`, `pano.fill`, `pano.log`, ...

Rejected names:

- `panohelp` — valid, but clumsy; wrong if stitching is added later.
- `panoma` — looks like a typo of “panorama”.
- `ghost` — describes the mechanism, not the feature, and conflicts with ML’s
  existing “Ghost image” feature.
- `panorama` — also valid (exactly 8 chars), but `pano` leaves margin and is
  easier in build/config paths.

## Why not an in-camera stitcher

Compact cameras do not run a general-purpose panorama algorithm on weaker
hardware. They use a fixed-function Canon pipeline with:

- an electronic shutter or fast frame capture;
- small JPEGs;
- in-camera stitching at reduced resolution;
- Canon’s own image-processing and JPEG encode APIs.

The 450D is missing the parts that matter here:

- no Canon stitch API exposed to ML;
- no continuous full-resolution capture — every frame is a mechanical shutter
  actuation;
- no video mode and no silent/electronic shutter;
- 12.2 MP files (4272 × 2848) and only a few MB of free ML RAM;
- no JPEG encoder in the ML symbol table (Canon’s `ExecuteJpegEncoding` is
  internal);
- no lens-distortion correction or exposure blending in ML;
- one shared 4-bit framebuffer with Canon’s GUI, so overlays are a redraw race.

The 450D ROM contains generic GUI strings such as
`SetAllCapability Layout(PANORAMA)`, but they belong to Canon’s shared GUI
library. There is no accessible stitch engine behind them. Do not chase that.

### In-camera stitch feasibility

| Approach | Result | Verdict |
|---|---|---|
| Full-resolution RGB stitch in RAM | ~36 MB per frame; impossible with ~2 MB free | No |
| Still JPEGs at 1/8 resolution | ~190 KB/frame; 10 frames ~1.9 MB; minutes of CPU; low-res output | Toy only |
| `mj_rec` MJPEG at 848 × 560 | ~0.5 MP/frame; external or post-process stitch possible | Optional Phase 2 |
| Live sweep capture | Needs `mj_rec`-style ROM patch + 16 MB buffers | Experimental, not v1 |

## 450D constraints

### Camera

- Canon EOS 450D, firmware 1.1.0, DIGIC III.
- 12.2 MP APS-C, 4272 × 2848 stills.
- ~3.5 fps, ~53 Large/Fine JPEG or ~6 RAW in a burst.
- LiveView only; no movie mode; no silent/electronic shutter.
- Mechanical shutter and mirror cycle for every still.

### Display

- LiveView JPEG stream: 848 × 560 (used by `mj_rec`).
- ML BMP overlay canvas: 720 × 480 logical, 4-bit palette.
- `BMPPITCH 360`, `BMP_VRAM_SIZE 360*240` on VxWorks.
- Shared with Canon’s GUI; ML has no separate compositor.
- `CONFIG_DISPLAY_FILTERS` and `CONFIG_CAN_REDIRECT_DISPLAY_BUFFER` are **not**
  defined on this port, so no display-filter path.
- Overlays must be drawn into the BMP and repaired if Canon repaints.

### Module / callback reality

- `CONFIG_STATE_OBJECT_HOOKS` is **not defined**.
  `CBR_VSYNC` is only called from `src/state-object.c` inside that hook, so it
  **does not fire** on the 450D.
- `CBR_SHOOT_TASK` also does not fire on this port (noted in `bolt_det` and
  `timelapse_video`).
- `CBR_KEYPRESS` **does** work: `handle_module_keys()` is called from
  `gui-common.c` on every GUI event.
- `CBR_SECONDS_CLOCK` fires once per second from `shoot.c`, but a dedicated
  polling task is simpler and already proven by `mj_rec` / `bolt_det`.
- Use a **50 ms polling task** as the main loop.

### Memory

Current traces (`ml_trace.log`):

- `malloc_free` ≈ 697 KB at idle, dropping to ≈ 548 KB after use;
- `alloc_free` ≈ 1.22 MB at idle, dropping to ≈ 1.07 MB.

A pano ghost buffer must stay well under ~200 KB.

### Exported symbols useful to a module

Available in `450D_110.sym`:

- `bmp_vram`, `bmp_vram_idle`, `bmp_printf`, `bmp_putpixel_fast`,
  `bmp_fill`, `bmp_draw_rect`, `bmp_getpixel`, `bmp_lock`
- `AcquireRecursiveLock`, `ReleaseRecursiveLock`
- `RGB_Palette`, `bmp_palette_hold`, `get_yuv422_vram`, `os`, `vram_hd`
- `menu_add`, `menu_add_base`, `NotifyBox`
- `task_create`, `msleep`, `get_ms_clock_value`, `get_seconds_clock`
- `FIO_OpenFile`, `FIO_ReadFile`, `FIO_WriteFile`, `FIO_CreateFile`,
  `FIO_CreateFileOrAppend`, `FIO_GetFileSize`, `FIO_SeekSkipFile`,
  `FIO_RemoveFile`, `FIO_CreateDirectory`
- `__mem_malloc` (`fio_malloc` is a macro), `free`, `memcpy`, `memset`
- `get_shooting_card`, `get_ml_card`, `lens_info`, `shooting_mode`,
  `is_movie_mode`, `is_intervalometer_running`
- `get_global_draw`, `gui_menu_shown`, `lv`

Not exported / avoid in a module:

- `fontspec_font`, `fontspec_height` — use `bmp_printf(FONT_MONO_20, ...)`.
- `fio_malloc` / `fio_free` names — they are macros; `__mem_malloc` and `free`
  are the actual symbols.
- `bmp_getpixel()` is unreliable for coordinates on this port; use direct
  4-bit reads/writes as `shoot.c` does.

## Building blocks already in the tree

### `modules/bolt_det`

This module already solves most of the non-overlay work:

- `bolt_decode_thumbnail(path, &luma, &w, &h)` — reads the EXIF thumbnail and
  decodes it to an 8-bit luma plane.
- `bolt_find_exif_thumb()` / `bolt_parse_tiff()` — JPEG and CR2 thumbnail
  parsing, including IFD1.
- `bolt_read_header()` — reads up to 96 KB from the file start, enough for the
  EXIF APP1 segment.
- `bolt_wait_menu_closed()` — avoids card I/O while the ML menu is open.
- `BOLT_MAX_THUMB_W 256`, `BOLT_MAX_THUMB_H 192`,
  `BOLT_JPEG_HEADER_SIZE (96 * 1024)`.
- Polling-task + menu + `CONFIG_INT` pattern that works on the 450D.

Reuse the code by copying the generic parts into `pano`, not by linking to
`bolt_det.mo`. Modules are independent; do not require `bolt_det` to be loaded.

### `picojpeg`

- Public-domain baseline JPEG decoder, already vendored in `bolt_det`.
- Does **not** support progressive JPEGs. Canon EXIF thumbnails are baseline.
- `pjpeg_decode_init(..., reduce)` supports 1/2, 1/4, 1/8 reduction, useful if
  a larger preview is decoded later.

### `modules/mj_rec`

- Already hooks Canon’s LiveView JPEG stream at 848 × 560.
- Optional Phase 2 can read an MJPEG AVI produced by `mj_rec`.
- Do **not** duplicate `mj_rec`’s ROM patch and 2 × 8 MB buffers in `pano` for
  v1.

### `modules/timelapse_video/NOTES.md`

Documents why there is no continuous full-resolution source on the 450D. The
same constraint applies here: panorama frames come from the mechanical
shutter, one still at a time.

## Architecture

### Files

```
modules/pano/
  Makefile
  README.rst
  pano.h          shared state and API
  pano.c          state machine, frame detection, polling task
  pano_config.c   config vars, DCIM scanning, paths, sidecar, log
  pano_menus.c    Shoot -> Panorama menu
  pano_jpeg.c     EXIF thumbnail + picojpeg + edge mask + fill luma
  pano_draw.c     geometry, draw, erase, color selection, fill dither
  picojpeg.c      copied from bolt_det (public domain)
  picojpeg.h
  NOTES.md
```

Module name is `pano`; build with the existing `modules/Makefile.modules`
environment (`TOP_DIR=../..`, `PLATFORM_INC=platform/450D.110`).

### Init / deinit

- `init`: `menu_add("Shoot", pano_menu, ...)`, then create a polling task.
- Keep init light: no card I/O at module load.
- `deinit`: set shutdown/cancel flags, wait for the task to exit (bounded, e.g.
  10 s), free buffers.
- No automatic ML tracing by default; use a local `PANO_TRACE` gate if needed.

### State machine

```
PANO_OFF
  ↓ enable
PANO_ARMED            waiting for the first new still
  ↓ file number changes
PANO_WAIT_FILE        file exists; wait for size to stabilise
  ↓ stable
PANO_DECODE           read header, decode thumbnail, build edge mask
  ↓ success
PANO_GHOST_READY      draw ghost; wait for next still
  ↓ file number changes
PANO_WAIT_FILE        ...
  ↓ error
PANO_ERROR            show message; keep last ghost; allow reset
```

Disable from any state: erase ghost, stop the sequence, keep the sidecar.

### File detection

- Poll `get_shooting_card()->file_number` and `folder_number` every 50 ms.
- On change, wait until the file exists and its size is stable for ~500 ms
  (same idea as `bolt_det`).
- Prefer the JPEG (`IMG_*.JPG`) if present; fall back to the CR2
  (`IMG_*.CR2`). RAW+JPEG uses the JPEG thumbnail.
- Handle file-number wrap and folder changes; do not assume `+1`.
- Do card I/O only when the ML menu is closed (`bolt_wait_menu_closed()` idea).
- If the file cannot be read, keep the previous ghost and show a soft error.

### Thumbnail and edge mask

- Read the file header (≤96 KB), parse EXIF IFD1, decode the embedded JPEG.
- Typical 450D thumbnail is 160 × 120; `bolt_det` allows up to 256 × 192.
- Store the luma plane (`w * h` bytes).
- Build a 1-bit edge mask with a small Sobel/gradient threshold.
  - Fixed threshold first; adapt later if the ghost is too noisy/sparse.
  - Edge mask size: `w * h / 8` bytes (≈3 KB at 160 × 120).
- Keep a downsampled 8-bit luma crop for the optional fill (see below); the
  full decode scratch is reused for the next frame.

**Aspect-ratio caveat:** the EXIF thumbnail may be 4:3 with black bars while
the still is 3:2. Crop/letterbox correctly before mapping to the 720 × 480
display, otherwise the ghost’s vertical scale will be wrong. Determine the
real image area from EXIF `PixelXDimension`/`PixelYDimension` if needed, or
crop to the known 3:2 aspect. Verify on hardware with a test target.

### Optional fill

`Fill = OFF / Faint / Normal` adds a stippled preview of the previous frame
under the edge trace.  It is intentionally a separate setting from
`Ghost = Edges / Off`, so the fill can be disabled without losing the edges.

- The 4-bit BMP has transparent palette entries but no alpha, so there is no
  translucent image.  The fill is an ordered luma dither: brighter source
  pixels get more dots.  `Faint` runs from about 6% coverage in shadows to
  25% in highlights; `Normal` is about twice that.  A small floor keeps dark
  areas from disappearing completely.
- Draw in physical BMP pixels.  The 450D stores two horizontal pixels per
  byte and two logical rows per physical row, so the overlay is effectively
  720 x 240.  A 1 x 1 logical checkerboard wastes four writes per physical
  pixel and lets `y` and `y + 1` overwrite each other.
- Keep only a small luma copy: it is downsampled to at most 256 x 192
  (`PANO_FILL_MAX_W/H`).  The fill does not need edge-mask resolution, and a
  sparse dither hides the downscale.  The `HW JPEG` path benefits most here;
  a 160 x 120 EXIF thumbnail gives a visibly blocky fill.
- The fill map is display to luma and is rebuilt only when the luma size or
  the geometry changes.  The draw loop has no divisions (PITFALLS 3.21).
- Set only the fill pixels; do not blit a solid strip.  Touching only dots
  keeps the LiveView image visible and does not erase other ML overlays.
- The fill shares the edge ghost's strip backup/restore.  Turning it off
  restores the strip before redrawing.
- `Faint`/`Normal` cost roughly 10-25x the edge write count.  If LiveView
  flickers or the frame rate drops, turn it off; the default is OFF.

### Overlay geometry

Use the BMP display rectangle:

- `os.x0`, `os.y0`, `os.x_ex`, `os.y_ex` from `get_yuv422_vram()`;
- `BM2N_X/Y` and `N2BM_X/Y` from `vram.h` for normalized 720 × 480 mapping.

Let:

- `W = os.x_ex`, `H = os.y_ex` — displayed image size in BMP coordinates;
- `o` — overlap fraction (0.20, 0.25, 0.33, 0.50);
- `tw`, `th` — thumbnail dimensions.

For a **left-to-right** pan, place the previous frame's right overlap strip on
the left side of LiveView:

```
dx = sx * W / tw - (1 - o) * W
dy = sy * H / th
```

Only the source's rightmost `o * tw` columns land on screen, at
`x = 0 .. o*W - 1`.

For **right-to-left**, mirror the shift:

```
dx = sx * W / tw + (1 - o) * W
```

Only the source's leftmost `o * tw` columns land on screen, at the right edge.

Rows can use the same formula vertically (`dy` shifted by `(1 - o) * H`) when
multi-row support is added.

Draw only edge-mask pixels, not the full thumbnail. The `Style` setting can
draw a narrow 2 × 2 trace (`Thin`) or the full scaled thumbnail pixel
(`Blocks`).  When `Fill` is enabled, draw its stipple first and the edges
afterwards, so the edge trace stays on top.

### Drawing

- Draw inside `BMP_LOCK(...)`.
- Skip when:
  - `!lv` (not in LiveView),
  - `PLAY_MODE` / playback,
  - `gui_menu_shown()`,
  - `!get_global_draw()`.
- Redraw interval: start at **50 ms**. If Canon clears the overlay, try 20 ms
  or 10 ms (the interval label needed 10 ms in photo mode; LiveView may be more
  stable because the BMP overlay is a separate plane).
- Color:
  - start with a fixed high-contrast palette entry (`COLOR_GREEN1` or
    `COLOR_RED`);
  - if it disappears on similar backgrounds, sample the underlying BMP
    background at a clear spot and use `RGB_Palette[]` to choose white/black,
    following the logic in `shoot.c`’s interval label;
  - `bmp_palette_hold` is exported if the palette must be held during sampling.
- Status text: `bmp_printf(FONT_MONO_20, x, y, ...)` at the top-left, transparent
  background; do not use the bottom strip used by the intervalometer.
- Do not draw a filled rectangle. Filled boxes blink on this port; sparse
  edge pixels do not.

### Erasing

Two options, in order of preference:

1. **Strip backup**: before drawing the ghost, copy the affected overlap strip
   from the BMP overlay into a 4-bit backup buffer
   (`o * 720 * 480 / 2` bytes; ≈58 KB at 1/3 overlap, ≈86 KB at 1/2). On
   disable or geometry change, copy the backup back.
2. **Full ML redraw**: call `redraw()` / `fake_simple_button(MLEV_REDRAW)`
   after disabling, so ML repaints its own overlays. Simpler, but may flicker.

Do not try to erase by drawing the background color: the background is the
LiveView image, not a known BMP color. Save/restore or full redraw only.

If Canon repaints between the backup and the restore, the restored pixels may
be stale. Test this transition on hardware; if it leaves artifacts, prefer the
full redraw path.

### Sidecar

Write a small text file so the user (or a future script) knows the frame order
and settings:

```
# ML pano sequence
# camera=Canon EOS 450D
# lens=18-55mm
# focal=18
# exposure=1/250 f/8 ISO100
# overlap=33
# direction=LR
# frames=5
IMG_0001.JPG 0
IMG_0002.JPG 1
IMG_0003.JPG 2
IMG_0004.JPG 3
IMG_0005.JPG 4
```

- Location: the shooting folder, e.g. `B:/DCIM/100CANON/PANO_0001.TXT`.
  Do not depend on an `ML/` directory being present on the card.
- Append after each accepted shot (`FIO_CreateFileOrAppend`), so a power loss
  still leaves a usable list.
- Include the overlap and direction; a future PC helper can use them.
- Do not write a Hugin `.pto` in v1; Hugin/ICE can auto-detect from the files.

### Menu

```
Shoot
  Panorama >
    Enable:      OFF / ON
    Overlap:     20 / 25 / 33 / 50 %
    Direction:   L→R / R→L (ghost on the left / right)
    Detail:      Sparse / Normal / Dense
    Style:       Thin / Blocks
    Fill:        OFF / Faint / Normal  (stipple under the edges)
    Ghost:       Edges / Off
    Log:         OFF / ON  (B:/PANO.LOG)
    Reset:       clear sequence and ghost
    Status:      idle / armed / shot 3 / ghost ready / error
```

Help text should include the capture checklist:

- M mode;
- manual focus;
- fixed WB / Picture Style;
- tripod;
- avoid changing exposure or zoom between frames;
- keep the horizon level;
- use the same focal length.

Do **not** try to set exposure from the module: ISO/shutter/aperture are
read-only on this 450D port. The module can only warn.

### Key handling

MVP is **shutter-driven**:

- arm the module from the menu;
- take shots normally with the shutter button;
- the module detects each new file and advances the ghost.

No key interception is needed, so there is no conflict with Canon’s LiveView
buttons. Optional later:

- `SET` to clear/reset the ghost;
- arrow keys to adjust overlap;
- a key to pause/resume the sequence.

If keys are added, use `CBR_KEYPRESS` (it works on this port) and only consume
the key when the ML menu is closed and the pano module is armed.

### Coexistence

- Do not draw while an ML menu, playback, or `mj_rec` recording overlay is
  active.
- Arming and periodic card scanning are gated on LiveView (`lv && !PLAY_MODE`).
  No idle card reads/writes happen outside LiveView.
- If the intervalometer is running, pano should stay idle/armed but not draw
  (or disable itself) to avoid two overlays fighting.
- Do not touch `mj_rec`’s ROM patch, LV buffers, `tl_video`, or `bolt_det`
  files.
- Deinit must stop the polling task before the module image is unloaded.
- No automatic ML trace/log by default; use the existing opt-in logging style.

## Memory budget

| Buffer | Size | Allocator |
|---|---:|---|
| JPEG header read buffer | 96 KB | `fio_malloc` (`__mem_malloc`) |
| Decode scratch luma (256 x 192 max, or HW frame) | 48 KB | `malloc` |
| Fill luma (256 x 192 max, kept per frame) | 48 KB | `malloc` |
| Edge mask (1 bpp) | 6 KB | `malloc` |
| Overlap strip backup (1/2 max) | 86 KB | `malloc` |
| Sidecar/state/strings | < 4 KB | static |
| **Total** | **≈ 288 KB** | |

This fits comfortably in the malloc pool (~0.7 MB at idle). The `fio_malloc`
header buffer is DMA-safe and reused.  The `HW JPEG` path temporarily allocates
the ROM decoder's packed YUV output and a 768 KB extraction buffer; both are
released before the next frame.

If memory is tighter than expected, reduce the fill and thumbnail limits to
160 x 120: decode luma 19 KB, fill luma 19 KB, edge mask 2.4 KB, backup
unchanged.

## Risks and unknowns

1. **Overlay persistence / flicker.** LiveView overlays should be more stable
   than the photo-mode widget row, but this must be measured. Start at 50 ms;
   fall back to 20/10 ms if Canon clears the BMP.
2. **Erase artifacts.** Restoring the strip backup after Canon repaints may
   leave stale pixels. Test disabling/changing overlap; if needed, use a full
   ML redraw.
3. **Ghost color.** A single palette color may vanish on similar backgrounds.
   Be ready to add background sampling or a two-tone outline.
4. **Thumbnail aspect / letterboxing.** A 4:3 thumbnail of a 3:2 image will
   misalign vertically unless cropped correctly.
5. **File timing.** The JPEG/CR2 may not be complete when the file number
   changes. Use size-stability and a timeout.
6. **RAW-only.** CR2 thumbnails work, but the file is larger and slower to
   open; test both JPEG and RAW+JPEG.
7. **CPU / LV frame rate.** A large ghost redraw can slow LiveView. Keep the
   edge mask sparse and the redraw rate low.  The optional fill is the largest
   cost; it is OFF by default and should be reverted if it flickers.
8. **Parallax / lens distortion.** The ghost is an alignment aid, not a
   geometric correction. Wide-angle distortion and handheld parallax will
   make edges mismatch; external stitching fixes the final geometry.
9. **No exposure control.** The module cannot set ISO/shutter/aperture on this
   port; the user must use M mode and fixed WB.
10. **Coexistence.** `mj_rec`, `tl_video`, `bolt_det`, and the intervalometer
    all draw or poll. Test them together.
11. **Module unload.** The polling task must stop cleanly; otherwise unloading
    `pano.mo` can crash.
12. **Battery / heat.** LiveView + a polling task + card reads are heavy on a
    450D; warn the user about battery use.
13. **Fill quality.** The BMP has no alpha, so the fill is a dither.  At the
    160 x 120 EXIF thumbnail resolution it will look coarse; use `HW JPEG`
    for a smoother fill.  The fill also has no exposure matching: a brighter
    or darker previous frame changes how dense the dots look.

## Phases

### Phase 1 — MVP (recommended)

- Horizontal single-row panoramas.
- JPEG or RAW+JPEG; JPEG thumbnail preferred.
- Ghost from the previous frame’s edge mask.
- Overlap 20/25/33/50%, direction L→R / R→L.
- Shutter-driven capture; automatic file detection.
- Sidecar list in the shooting folder.
- Menu, status, reset.
- No core changes; `pano.mo` built against the current `450D_110.sym`.

Success criteria:

- ghost appears and stays visible without distracting flicker;
- rotating until the ghost aligns gives a usable overlap;
- 5-shot sequence stitches in Hugin/ICE with no missing area;
- disabling/leaving LiveView leaves no residue;
- no crash on load/unload, no interference with existing modules.

### Phase 1b — refinements

- Background-aware ghost color.
- Fill tuning: density, colour and optional pre-rendered strip cache if the
  direct dither flickers on hardware.
- Multi-row (up/down) support.
- 1D correlation between the current LV luma and the previous thumbnail to
  show “rotate more / less”.
- Optional `SET` shortcut to clear/reset.
- Better thumbnail aspect handling and optional larger preview decode.

### Phase 2 — post-process stitcher (optional)

- Read a folder of still JPEGs or an `mj_rec` MJPEG AVI.
- Decode at 1/8 with `picojpeg`, estimate horizontal shift, blend, write
  PPM/BMP/TIFF.
- 848 × 560 MJPEG frames can produce a ~3 MP panorama; stills at 1/8 are
  low-res.
- No JPEG encoder, no lens correction, no exposure blending. This is a demo,
  not a replacement for external stitching.

### Phase 3 — live sweep / in-camera stitch (not recommended)

- Live sweep would need `mj_rec`-style ROM patching and 2 × 8 MB LV buffers.
- Full-resolution stitching does not fit in RAM.
- Any in-camera output would still need external conversion.
- Treat this as research, not a release feature.

## Test plan

1. Build `pano.mo`; load it; confirm the menu appears and the camera is stable.
2. Unload/reload the module several times; no crash, no leaked task.
3. Arm in LiveView; take one shot; confirm the ghost appears.
4. Take 3–5 shots while rotating; confirm the ghost advances and overlap is
   consistent.
5. Test overlap 20/33/50%; confirm the ghost geometry matches the setting.
6. Test L→R and R→L; confirm the ghost appears on the correct side.
7. Disable the ghost; confirm no residue.
8. Enable `Fill` = Faint, then Normal; confirm the stipple appears under the
   edges in the correct strip.  Switch back to OFF and confirm the strip is
   restored with no residue.
9. Repeat the fill test with `HW JPEG` ON and OFF; record the difference in
   blockiness and check that the fill does not slow LiveView noticeably.
10. Open/close the ML menu and Canon playback; confirm the ghost and fill are
   hidden and return correctly.
11. Turn on zebras/histogram; confirm the ghost and fill survive or are
   redrawn, and that the fill does not erase the other overlay.
12. Test JPEG, RAW+JPEG, and RAW-only.
13. Test file-number wrap and a new folder.
14. Run alongside `mj_rec`, `tl_video`, `bolt_det`, and the intervalometer.
15. Reboot; confirm config persistence and no corruption.
16. Take 50+ shots; watch the memory trace for leaks.
17. Stitch the resulting files in Hugin/ICE and inspect the seams.
18. Check battery/heat after a long LiveView session.

## Non-goals

- Full-resolution in-camera stitching.
- Enabling Canon’s hidden `PANORAMA` GUI layout.
- Motorized panorama-head control.
- HDR/exposure fusion or focus stacking.
- RAW development on the camera.
- Replacing Hugin/PTGui/ICE.

## Open questions

1. Default capture format: JPEG, RAW, or RAW+JPEG?
2. Single-row first, or multi-row from the start?
3. Ghost style: sparse edges, edge + faint stipple as implemented, or full
   dithered preview?  Tune the Faint/Normal densities on hardware.
4. Ghost color: fixed green/red, or background-sampled black/white?
5. Sidecar location: shooting folder (resolved; no dependency on `ML/`).
6. Is a `SET` shortcut worth the key-conflict risk?
7. Target stitcher: Hugin, PTGui, ICE, or generic?

## References

- `PITFALLS.md` 3A — status strip (`statusbar_message`), palette, screen color,
  pseudo-bold, framebuffer race.
- `PITFALLS.md` 3.14 — port-layer rules.
- `modules/timelapse_video/NOTES.md` — no continuous full-resolution source on
  the 450D.
- `modules/bolt_det/` — EXIF thumbnail, picojpeg, file stability, polling task.
- `src/module.h` — 8-char module name limit.
- `src/bmp.h` — BMP geometry, `BMP_LOCK`, `bmp_putpixel_fast`.
- `src/shoot.c` — interval label color sampling and 4-bit framebuffer reads.
- `src/state-object.c` — why `CBR_VSYNC` does not fire on this port.
