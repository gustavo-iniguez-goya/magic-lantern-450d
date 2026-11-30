# Solid photo-mode windows over the Canon screen

Verified on the 450D.110 port with the `intprog` intervalometer progress page
(2026-11-16).  Use this recipe when you need a fully opaque window in **photo
mode** (not LiveView): a full-screen page, a status panel, or a notify box
that must not flicker and must not let Canon's menu show through.

The same pattern works for ML menus (`menu_redraw_do_inner()`) and the
`intprog` page.  It is the photo-mode counterpart of the LV fast-repaint
pattern in PITFALLS 3.20 and 3.21.

Playback/menu-review display uses a different surface; see
`PLAYBACK_YUV_DESCRIPTORS.md`.

## The problem

Three independent 450D behaviours make the obvious approach fail:

1. **The real BMP pointer can change.** `bmp_vram_real()` changes about 0-5
   times per second.  All drawing helpers (`bmp_fill`, `bmp_printf`,
   `bmp_putpixel*`) call `bmp_vram()` internally.  If you capture
   `bmp_vram()` once, draw a multi-step page, and then snapshot that captured
   pointer, the render can be split between two buffers.  The cache then holds
   only the part drawn to the snapshotted buffer.
2. **Canon resets the 4-bit palette.** Canon re-installs its own palette on
   its screen blits.  The palette controls the colour and transparency of
   every entry, so if Canon's palette is left active the window can change
   colour, lose opacity, or flicker.  Force the ML palette after every paint.
3. **Canon repaints the normal screen.** Canon clears
   `WINSYS_BMP_DIRTY_BIT_NEG` (`0x4D9C`) and blits its screen.  Holding the
   bit does not stop the `End` full-screen blit, so the window has to be
   restored from a cache at a high rate.

## The recipe

Use `BMP_SCREEN_WIDTH` and `BMP_SCREEN_HEIGHT` from `src/bmp.h` for all
screen-relative layout.  Do not hard-code 720/480; the same code should follow
the platform definition.  For the 450D those constants are 720x480, and
`BMP_VRAM_SIZE` is 86,400 bytes.

### 1. Allocate an offscreen cache

Allocate one `BMP_VRAM_SIZE` buffer with `malloc` (86,400 bytes on the 450D:
720x480 pixels, 4 bits per pixel, stored as 360x240 bytes with two horizontal
pixels and two vertical lines packed per byte).  This cache is the durable
copy of the window.  Do not use the idle buffer as the cache: Canon and other
ML code use it as scratch.

### 2. Render the full window into the idle buffer

```c
bmp_draw_to_idle(1);
uint8_t *vram = bmp_vram();          /* idle buffer, stable */
if (!vram)
{
    bmp_draw_to_idle(0);
    return 0;
}

BMP_LOCK(
    bmp_fill(COLOR_BLACK, 0, 0, BMP_SCREEN_WIDTH, BMP_SCREEN_HEIGHT);
    /* window border, header, labels, values, text ... */
    memcpy(cache, vram, BMP_VRAM_SIZE);
)

bmp_draw_to_idle(0);
```

Rules:

- Set `bmp_draw_to_idle(1)` **before** capturing the pointer and before any
  draw call.
- Keep the snapshot `memcpy` inside the same `BMP_LOCK` as the drawing.
- Restore `bmp_draw_to_idle(0)` on every exit path, including early errors.
- Do not draw the full window directly into the visible buffer.

### 3. Paint the cache into the visible buffer

```c
uint8_t *real = bmp_vram_real();     /* re-read on every paint */
if (!real) return;

canon_gui_disable_front_buffer();
BMP_LOCK(
    memcpy(BMP_VRAM_START(real), cache, BMP_VRAM_SIZE);
)
set_ml_palette();                    /* force; do not use _if_dirty */
canon_gui_disable_front_buffer();
```

Rules:

- Re-read `bmp_vram_real()` on **every** paint.  Never reuse a pointer from a
  previous render or paint.
- Force `set_ml_palette()` after every copy.  `set_ml_palette_if_dirty()` is
  slower here and can skip while Canon's palette is active; see PITFALLS
  3.20/3.21.
- Paint every 10-20 ms.  Keep the `bmp_lock` hold short; do not format
  strings, read the card, or sleep under the lock.
- `bmp_idle_copy(1, 0)` is the menu's equivalent when the source is the idle
  buffer.  A plain `memcpy` to `bmp_vram_real()` is what `intprog` uses
  because its cache is a private buffer.

### 4. Update only the changed fields

For a value that changes (Tv, Av, ISO, a counter):

```c
bmp_draw_to_idle(1);
uint8_t *vram = bmp_vram();
if (!vram) { bmp_draw_to_idle(0); return 0; }

BMP_LOCK(
    bmp_fill(COLOR_BLACK, 0, y, BMP_SCREEN_WIDTH, h);
    /* redraw the value */
    copy_band_idle_to_cache(y, h);   /* intprog: ip_update_cache_band() */
)

bmp_draw_to_idle(0);
```

The band must be copied from the **idle** buffer into the cache.  Keep
`bmp_draw_to_idle(1)` set until after the band copy; the helper re-reads
`bmp_vram()`.

### 5. Gate when the window may be drawn

At minimum:

```c
if (!DISPLAY_IS_ON) return;
if (lv) return;
if (gui_menu_shown()) return;
if (bmp_is_drawing_to_idle()) return;
```

For a shooting overlay, also gate on the relevant mode flags
(`!PLAY_MODE`, `!QR_MODE`, `!sensor_cleaning`, `!ml_shutdown_requested`).

### 6. Display off / display wake

- Stop rendering and painting while `DISPLAY_IS_ON` is false, but keep the
  cache and keep the window logically active.
- Paint the cache immediately on the first tick after the display returns.
- Do not wait for a new render or a settle delay after the wake.

### 7. Ownership

- Deactivate for real ownership changes: Canon menu open, LiveView, playback,
  page disabled, camera shutdown.
- On deactivate, release the front-buffer gate if you still own it, and
  invalidate the cache.
- Do not write the BMP buffer while Canon is tearing down LiveView or entering
  playback/quick review; see PITFALLS 3.15/3.16.

## Palette details

- `COLOR_BLACK` (0x02) goes through `D2V()` to palette index 9.  ML's palette
  makes index 9 opaque black; index 8 is transparent.
- `COLOR_BLUE` (0x0B) maps to index 3, white to index 15, and so on.  Their
  colours survive Canon's palette, which is why wrong-looking overlays are
  usually a palette or buffer problem rather than a drawing bug.
- `set_ml_palette()` returns early when `DISPLAY_IS_ON` is false.  Paint only
  when the display is on.

## Notify boxes

A small notify box uses the same recipe, but paint only the box rectangle so
the live background keeps updating:

1. Render the box and its text into the idle buffer (fill only the box area;
   the rest of the idle buffer is ignored).
2. Snapshot the box band into a small cache, or keep the full 86 KB cache and
   remember the band offset and height.
3. Paint only the box band to the current `bmp_vram_real()` every 10-20 ms.
4. Stop painting when the message expires; free the cache on deinit.

For the 4-bit VxWorks layout, the band offset is `(y / 2) * BMPPITCH` and the
length is `(h / 2) * BMPPITCH`; `y` and `h` must be even (the same rule as
`ip_update_cache_band()`).

For a portable band copy use the BMP row addressing instead:

```c
int off = BM(0, y);
int bytes = BM(0, y + h) - off;
```

`BM` comes from `vram.h` (included by `dryos.h`).  On VxWorks this reduces to
the packed 4-bit formula; on DryOS it follows the 8-bit row mapping.

Copy `BMP_VRAM_SIZE`, not `BMP_SCREEN_HEIGHT * BMPPITCH`.  On DryOS the
visible 720x480 canvas is cropped and offset inside a larger 960x540 buffer,
so the full-buffer copy is the safe one.  The cache is already allocated with
`BMP_VRAM_SIZE`.

Do not paint the whole screen from a cache unless the window is meant to
replace the whole screen; that freezes the live background under the box.
Do not call `bmp_printf` directly on the visible buffer in a loop: it uses
whatever palette Canon currently has and will flicker or leave ghost text.

A transparent box (index 0 outside the text) is possible, but it needs the
underlying screen re-rendered and the palette held; prefer the opaque box.

## Diagnosis table

| Symptom | Cause | Fix |
|---|---|---|
| White text visible, window background transparent | full render split across two real buffers | render into the idle buffer |
| Labels or colours flicker/change | palette not forced after the paint | `set_ml_palette()` after every copy |
| Window flickers or blinks | repaint too slow, long `bmp_lock`, or partial redraws on the real buffer | 10-20 ms cache paint, short lock, idle-buffer bands |
| Window disappears after display wake | paint skipped while the display was off | paint immediately when `DISPLAY_IS_ON` returns |
| Only a black band appears on a value change | full render split; the band was drawn and cached from the real buffer | idle-buffer render and idle-buffer band cache |
| Window shows Canon menu through it only sometimes | real BMP pointer changed during the full render | idle-buffer render, re-read `bmp_vram_real()` per paint |

## Reference implementation

- `modules/intprog/intprog_draw.c`
  - `ip_render_page()` - full window into the idle buffer and cache.
  - `ip_render_values()` - changed bands into the idle buffer and cache.
  - `ip_copy_cache()` - cache to the current real buffer, then palette.
  - `ip_update_cache_band()` - idle band to cache.
- `src/menu.c`
  - `menu_redraw_do_inner()` - `bmp_draw_to_idle(1)` / `bmp_draw_to_idle(0)`,
    then `bmp_idle_copy(1,0)`.
  - `menu_repaint_from_idle()` - fast repaint from the idle/backup image.
- `platform/450D.110/docs/PITFALLS.md` 3.10, 3.20 and 3.21 - repaint pattern,
  palette cost, and pointer changes.
- `modules/intprog/README.md` - module-specific notes and build/install.

## Checklist

- [ ] full render goes to the idle buffer, not the real buffer
- [ ] cache snapshot is inside the same `BMP_LOCK` as the drawing
- [ ] `bmp_draw_to_idle(0)` is restored on every exit path
- [ ] `bmp_vram_real()` is re-read on every paint
- [ ] `set_ml_palette()` is forced after every paint
- [ ] paint every 10-20 ms and keep the lock short
- [ ] gate on display, LiveView, ML menu and shooting mode
- [ ] paint immediately after a display wake
- [ ] partial bands are cached from the idle buffer
- [ ] test: background stays black, Canon menu never shows through, no blink
