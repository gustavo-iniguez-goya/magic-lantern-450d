# 450D screenshots: packed BMP decoding and palette sources

Status: **fixed and hardware-verified on the 450D (2026-11-24).**

Scope: the core `Screenshot` feature in `src/screenshot.c`, its `Debug` menu
entry in `src/debug.c`, and the palette mirror in `src/bmp.c`.  This document
records the bugs found, which of them were global to the shared screenshot
code, which were specific to the 450D, and the rules that follow.

Related documents:

- `../../PITFALLS.md` 3.23 - short symptom/cause/rule entry.
- `../../PHOTO_MODE_WINDOWS.md` - idle-buffer repaint and palette rules.
- `../../PITFALLS.md` 3.20, 3.21 - fast repaint and per-pixel division costs.

---

## 1. Symptom

The first 450D screenshots (`VRAMx.PPM`) looked plausible enough to hide
several independent bugs:

- thin vertical black lines through the whole image;
- ML menu text black-on-black, only the selected line readable;
- header/footer bars cyan instead of dark gray;
- the Intervalometer page gray/olive/black instead of the configured
  red background, white text and black bands;
- wrong colours only on screens drawn with ML's palette, while some Canon
  screens looked approximately correct.

The image geometry, text positions and icons were otherwise correct, which is
why the faults looked like colour bugs rather than layout bugs.

---

## 2. Bugs that were global to the shared screenshot code

These were present in `src/screenshot.c` regardless of the camera, unless
noted otherwise.

### 2.1 Packed 4-bit BMP: even pixels used the whole byte

The VxWorks 4-bit BMP stores two horizontal pixels per byte:

```text
even x -> low nibble
odd  x -> high nibble
```

The screenshot code did:

```c
if (x & 1) p = (bmp_copy[x/2 + y*360]) >> 4;
else       p =  bmp_copy[x/2 + y*360];          /* missing & 0x0F */
```

With a blue fill (palette index 3) each byte is `0x33`:

- odd columns -> palette 3 -> blue;
- even columns -> palette `0x33` = 51 -> uninitialised entry -> black.

That produced a one-pixel black line every second column.  When the viewer
scaled the PPM, the stripes looked like darker bands.

Fix:

```c
int b = bmp_copy[(x >> 1) + (y >> 1) * BMPPITCH];
p = (x & 1) ? (b >> 4) : (b & 0x0F);
```

The row is also duplicated vertically; the BMP copy now uses
`BMP_VRAM_SIZE` (`360 * 240`) instead of `720 * 480`.

This bug affects every VxWorks port that compiles the packed-BMP screenshot
branch.  In this tree that is the 450D and the unmaintained 5DC (the 40D has
`CONFIG_VXWORKS` but not `FEATURE_SCREENSHOT`).

### 2.2 YUV buffer allocated and copied unconditionally

The old code did:

```c
yuv_copy = tmp_malloc(vram_lv.width * vram_lv.pitch);
memcpy(yuv_copy, lvram, vram_lv.width * vram_lv.pitch);
```

Problems:

- the buffer size is `height * pitch`, not `width * pitch`; the pitch already
  includes the row stride.  On the 450D LV buffer this copied 2.0 MB from a
  1.39 MB buffer;
- the copy happened even when the caller asked for `SCREENSHOT_BMP` only;
- a failed YUV allocation aborted the whole screenshot, including BMP-only
  captures;
- the `!lvram` check did not protect the unconditional `memcpy`.

Fix:

- copy only when YUV was requested and a valid LV surface exists;
- use `height * pitch`;
- on allocation failure keep the BMP-only screenshot;
- in the rewritten VxWorks/450D branch, merge YUV only while LiveView is
  active (`lv`), never in photo mode or playback.  Playback uses a different
  descriptor surface.  The DryOS branch keeps its existing transparency path.

### 2.3 Per-pixel palette register reads

The old loop looked up the palette for every pixel:

```c
pal = shamem_read(LCD_Palette[3*p]);
if (!pal) pal = LCD_Palette[3*p + 2];
```

That is slow, and it can mix two palettes in one image if the palette changes
mid-capture.  The rewritten VxWorks/450D branch snapshots the 16 entries once
and converts them to RGB before the pixel loop.  The DryOS branch was left
unchanged here.

### 2.4 Transparency code was disabled in the VxWorks branch

The DryOS branch had transparency handling; the VxWorks/450D branch had it
commented out.  Transparent palette entries therefore rendered as their raw
palette colour instead of showing the LV image.  The rewritten VxWorks/450D
branch treats alpha 0 as transparent and merges the LV YUV frame only in
LiveView.

### 2.5 Snapshot was not protected and the palette changed during capture

`bmp_vram()` can install ML's palette via `set_ml_palette_if_dirty()`.  A
screenshot taken after that call can capture a palette the user was not
seeing.  The 450D path now holds `bmp_palette_hold` around `bmp_vram()` and the
BMP snapshot, and restores the previous value on every exit path.

### 2.6 Menu only offered a 10-second delayed capture

The old Debug menu had one `Screenshot - 10s` entry.  The menu is now:

```text
Debug -> Screenshot -> Now
                     -> 10s
```

`Now` sets a flag handled by the debug task, so it does not block the menu
handler.  `10s` keeps the countdown for leaving the menu before capture.

---

## 3. Bugs specific to the 450D

### 3.1 `shamem_read()` is a dummy on this port

`platform/450D.110/dummy.c` provides:

```c
uint32_t shamem_read(uint32_t addr) { return 0; }
```

The screenshot code therefore always took the fallback branch:

```c
pal = shamem_read(LCD_Palette[3*p]);   /* always 0 */
if (!pal) pal = LCD_Palette[3*p + 2];
```

It was never reading the hardware palette.

### 3.2 The BMP palette registers are write-only

The 450D palette block used by `set_ml_palette()` is:

```text
0xC0F14080 + i*4    palette entry i
0xC0F14078          apply
```

The registers are written by `EngDrvOut()`/`_EngDrvOut()`, but reads of
`0xC0F14080..0xC0F140BC` return 0 on hardware.  A diagnostic palette dump
showed:

```text
active BMP palette register block 0xc0f14080
00 0x00000000
...
15 0x00000000
```

So the screenshot cannot read the active palette from those registers.

### 3.3 `LCD_Palette[]` is not the active BMP palette

The legacy `LCD_Palette[]` array (DryOS-style) is not what drives the 450D
4-bit BMP surface.  Using it as the screenshot palette produced the wrong
colours.  Example from the captured dump:

```text
index  fallback value   YUV -> RGB        PPM colour
1      0x808000ff       (126,128,128)     gray
9      0xe38389ff       (129,171,0)       olive
15     0x00000000       (0,0,0)           black
```

That is exactly the gray background, olive bands and black text seen in the
wrong Intervalometer screenshots, instead of red/white/black.

### 3.4 `PB_Palette[]` is the readable palette mirror

`PB_Palette[]` is the software mirror of the palette registers.  It has one
triple per entry:

```text
PB_Palette[i*3 + 0]  register address (0xC0F14080 + i*4)
PB_Palette[i*3 + 1]  unused/padding
PB_Palette[i*3 + 2]  palette value (alpha/Y/U/V)
```

Canon updates this array when it installs its own palette.  ML's
`set_ml_palette()` wrote the hardware registers but did **not** update the
mirror, so the mirror was stale whenever ML's palette was active.

Fix in `src/bmp.c`:

```c
EngDrvOut(0xC0F14080 + i*4, palette_pb[i]);
EngDrvOut(0xC0F14078, 1);
#ifdef CONFIG_450D
for (int i = 0; i < 16; i++)
    PB_Palette[i*3 + 2] = palette_pb[i];
#endif
```

The screenshot now reads `PB_Palette[3*i + 2]` on the 450D, with a validity
check and the old `LCD_Palette[]` fallback only if the mirror is not
populated.

### 3.5 The expected colours match the ML palette entries

With the mirror fixed, the Intervalometer page resolves to:

```text
BMP index  PB value     colour
1          0x0346de7f   red background
9          0x03000000   black bands
15         0x03eb0000   white text
```

That matches the actual camera screen.

---

## 4. What is global and what is 450D-only

| Item | Scope | Notes |
|---|---|---|
| Missing `& 0x0F` nibble mask | Global VxWorks screenshot branch | 450D and 5DC; 40D has no screenshot feature |
| `BMP_VRAM_SIZE` / `BMPPITCH` copy | Global VxWorks branch | same packed 4bpp layout |
| `height * pitch` YUV size | Global | the old `width * pitch` was wrong on every port |
| Optional YUV allocation | Global | BMP-only captures no longer fail on a YUV allocation |
| YUV merge only in LiveView | VxWorks/450D branch | DryOS keeps its existing transparency path; playback uses a different surface |
| Palette snapshot/LUT | VxWorks/450D branch | avoids per-pixel register reads; DryOS branch unchanged |
| Palette hold around `bmp_vram()` | 450D-gated | prevents `set_ml_palette_if_dirty()` changing the captured palette |
| `PB_Palette[]` mirror update | 450D-gated | 40D/5DC keep their previous palette path |
| `PB_Palette[]` as screenshot source | 450D-gated | other VxWorks ports keep `shamem_read(LCD_Palette...)` |
| `Debug -> Screenshot -> Now/10s` | Global | all ports with `FEATURE_SCREENSHOT` |
| DryOS branch YUV fixes | Global non-VxWorks | unrelated to the 450D, kept as generic fixes |

Only the 450D is built in this tree (`Makefile.user` has
`SUPPORTED_MODELS:=450D`).  The 450D-only gates exist so the shared source
does not change 40D/5DC palette behaviour when it is built elsewhere.

---

## 5. Code map

- `src/screenshot.c`
  - `screenshot_build_palette()` - 16-entry palette snapshot and RGB conversion;
    450D reads `PB_Palette[]`, other VxWorks ports keep the old path.
  - `take_screenshot()` - BMP geometry, YUV merge, palette hold and PPM output.
- `src/bmp.c`
  - `set_ml_palette()` - writes the hardware palette and (450D only) the
    `PB_Palette[]` mirror.
- `src/debug.c`
  - `Debug -> Screenshot` submenu, `screenshot_pending`, `screenshot_start()`,
    `screenshot_now_start()`.
- `src/screenshot.h`
  - updated `SCREENSHOT_BMP` / `SCREENSHOT_YUV` documentation.

---

## 6. Verification

Hardware checks used during the fix:

1. Debug menu screenshot:
   - dark-gray header/footer (`palette 10`);
   - black background (`palette 9`);
   - white text (`palette 15`).
2. Intervalometer page:
   - red background, white text, black horizontal bands.
3. File Manager / Canon-palette screen:
   - colours follow Canon's palette through the same `PB_Palette[]` mirror.
4. LiveView screenshot:
   - transparent BMP areas show the LV image; opaque areas keep their palette
     colour.
5. Diagnostic dump (temporary, removed afterwards) showed the live palette
   registers reading zero, `PB_Palette[]` containing the real palette, and the
   fallback `LCD_Palette[]` values matching the wrong PPM colours.

---

## 7. Known limitations

- Palette alpha values 1 and 2 are treated as opaque.  Only alpha 0 is
  transparent on this port.
- In photo mode, transparent BMP pixels without a LiveView surface render
  black; there is no readable Canon background layer to merge.
- The PPM is fixed at 720x480 and 24-bit RGB.  It does not use HDMI
  resolutions.
- YUV is merged only while `lv` is active; playback uses the packed YUV
  descriptor surface described in `../../PLAYBACK_YUV_DESCRIPTORS.md`.
- `PB_Palette[]` is assumed to be kept in sync by Canon when Canon installs
  its palette.  This was observed on hardware; a future Canon path that writes
  the palette without updating the mirror would make the screenshot stale.
- The palette is snapshotted at the same time as the BMP, but Canon can still
  reset the palette during the short capture window.  `bmp_palette_hold`
  prevents ML from doing so; Canon itself is not blocked.
