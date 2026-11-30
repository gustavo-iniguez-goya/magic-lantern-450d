# 450D playback packed-YUV display

Verified on hardware with `pic_view` (2026-11-16) and the Doom bring-up
(2026-11-18).

This document describes the display path used in playback and menu review.
It is not the LiveView buffer and not the BMP overlay.

## Quick rules

1. In playback, write the Vram descriptor table at `0x30528`, not
   `get_yuv422_vram()->vram`.
2. The table has two packed-YUV slots (descriptor 0 and descriptor 1).
   Descriptor 1 is the normal playback surface, but either slot can be
   scanned depending on the playback state.  Write both for a reliable
   takeover.
3. Render once into descriptor 1, then copy the finished packed-YUV frame
   into descriptor 0.  If the geometries differ, render into each valid
   slot separately.
4. Call `ml_dma_commit()` (or `clean_d_cache()`) after the writes.  Without
   the cache write-back the display can keep showing the previous frame.
5. Text drawn over this surface must use `COLOR_BG` (transparent palette
   index 8) as its background, and must be erased with
   `bmp_fill(COLOR_BG, ...)`.

## Surface selection

The 450D uses different display surfaces depending on the camera state.

| State | Surface | Notes |
|---|---|---|
| LiveView | `get_yuv422_vram()->vram` | UYVY LV buffer.  Not the playback surface. |
| Playback / menu review | Vram descriptor table at `0x30528` | Packed YUV 4:2:2.  Two slots. |
| ML text, menus, overlays | BMP overlay | Composited over the YUV surface. |

Photo-mode windows and notify boxes use a different path; see
`platform/450D.110/docs/PHOTO_MODE_WINDOWS.md`.

Writes to the LV buffer in playback are invisible: the screen keeps showing
Canon's previous image.  This is the first thing to check when an image or
test pattern does not appear.

## Descriptor table

The table starts at `0x30528`.  Entries are 20 bytes apart.

| Offset | Field |
|---|---|
| `+0x00` | base address |
| `+0x04` | stride in pixels |
| `+0x08` | width in pixels |
| `+0x0c` | height in buffer rows |
| `+0x10` | mode |

Observed on the 450D playback surface:

```
desc0 base=0x1067e640 stride=720 w=720 h=240 mode=0
desc1 base=0x107164cc stride=720 w=720 h=240 mode=2
```

The bases differ, but the geometry is identical.  Modes 0 and 2 are buffer
states, not pixel formats.  Do not use `mode` alone to decide which slot is
visible; both were valid packed-YUV surfaces in the same run.  No reliable
active-slot flag was identified in these states; write both rather than
trying to guess.

### Validity checks

Use the same checks as the working presenters:

- base is non-NULL and 4-byte aligned;
- stride is 4..4096 and even;
- width is 4..4096 and a multiple of 4;
- height is 2..2048;
- mode is 0..2.

After `enter_play_mode()`, poll briefly (up to about 2 seconds in 50 ms
steps) if no slot is valid yet.  Canon fills the table shortly after the
mode switch.

## Pixel format

The playback surface is packed YUV 4:2:2.  One 6-byte group covers four
horizontal pixels:

```
U, Y0, V, Y1, Y2, Y3
```

- Row stride is `width * 3 / 2` bytes.  For 720 pixels this is 1080 bytes.
- The descriptor height is the buffer row count.  The display doubles rows,
  so 240 buffer rows cover 480 display rows.
- Do not use a 2x2 YUV420 layout; it writes twice the stride and scrambles
  the image.

The visible rectangle at `0x3073c/0x30740/0x30744/0x30748` leaves the top
24 buffer rows (48 display rows) unused for the image player.  That shows as
a black band the height of the ML tab strip.  For a full-screen viewer, draw
from buffer row 0 with the full descriptor height.

## Write both descriptor slots

The playback view can scan either slot.  Writing only descriptor 1 is not
reliable: the screen can keep showing descriptor 0's content, for example
the selected card image.  A camera key or half-shutter press can then switch
the scanout and make the newly written slot appear.  That is the signature
of a single-slot write, not of a slow renderer.

The working recipe is:

```c
read_desc(0, &d0);
read_desc(1, &d1);

struct dg_desc *primary = d1.valid ? &d1 : &d0;
struct dg_desc *other   = (primary == &d1 && d0.valid) ? &d0 : NULL;
int w, h;

if (!desc_geom(primary, &w, &h))
    return;

render(primary, src);                 /* convert once */

if (other && same_geometry(primary, other))
{
    memcpy(CACHEABLE(other->base), CACHEABLE(primary->base),
           (size_t)(w * 3 / 2) * h);
}
else if (other)
{
    render(other, src);
}

ml_dma_commit(NULL);                  /* clean_d_cache() */
```

Notes:

- `desc_geom()` clamps the descriptor geometry to the writable width and
  height; `same_geometry()` must compare those clamped values, not only the
  raw descriptor fields.
- If one slot is invalid, render only the valid one.
- `pic_view` uses the same rule: `pv_draw_rgb_vram()` writes descriptor 0
  and descriptor 1.

### Performance

Convert once, then copy.  For 720x240 the frame is `720 * 3 / 2 * 240` =
259,200 bytes.  A second copy is much cheaper than a second palette
conversion.

`doomtest` measured these present times in the same run:

| Path | Present time |
|---|---|
| Convert into both slots | 33.5 ms |
| Convert into one slot | 17.0 ms |
| Convert once, copy to both slots | 29.9 ms |

The relative difference matters more than the absolute numbers.  The Doom
presenter uses convert-once plus copy and shows the game immediately.

## Cache maintenance

Call `ml_dma_commit()` after writing the buffer even when the destination is
accessed through the cacheable alias.  It performs a global data-cache
write-back (`clean_d_cache()`).

- One call after both slots have been written is enough.
- Without it, the display can show the previous frame.
- The descriptor table itself is stable during a run; the common failure is
  the wrong slot, not a changing base.

## BMP overlay and text

ML text and menus are drawn on the BMP overlay, not into the YUV buffer.

- Use `COLOR_BG` (palette index 8) as the text background.
- Erase a region with `bmp_fill(COLOR_BG, ...)`.
- `COLOR_BLACK` maps to palette index 9, which is opaque black on this port
  and leaves a solid strip over the image.
- Keep overlay work short; a full redraw can visibly compete with the YUV
  present.

## Symptoms and causes

| Symptom | Cause |
|---|---|
| Image appears only after a camera key or half-shutter press | Scanout is on the other descriptor slot.  Write both. |
| Writes to `get_yuv422_vram()->vram` do nothing in playback | Wrong surface.  Use the descriptor table. |
| Screen stays on the previous frame | Missing `ml_dma_commit()` / cache write-back. |
| Double-width or scrambled image | YUV420 or a 2x2 layout was used.  Use packed 4:2:2. |
| Black band at the top | Image-player visible rectangle starts below buffer row 24.  Draw from row 0. |
| Only one descriptor works in one run | Descriptor selection is state-dependent.  Test both-slot writes. |

## Test procedure

For `doomtest`:

- `doomtest` calls these slots "planes": `Planes = 0` writes both,
  `Planes = 1` writes descriptor 1 only, `Planes = 2` writes descriptor 0
  only.
- `Planes = 0` (both slots) is the reliable takeover mode.
- `Planes = 1` (descriptor 1 only) and `Planes = 2` (descriptor 0 only) are
  diagnostics.  A single-slot run can be invisible depending on which slot
  is scanned.
- An earlier `doomtest` run with `Planes = 1` looked correct because that
  run's state scanned descriptor 1.  A later Doom run hit the other state.
  A single-slot success is therefore not evidence that one slot is enough.
- Do not press keys during the hold test; a key can switch the scanout and
  change the state under test.
- The log's `changes d0=0 d1=0` means the descriptor bases and modes were
  stable.  If single-slot output is invisible, the problem is slot selection,
  not descriptor instability.

## References

- `modules/pic_view/pic_view_jpeg.c`: `pv_draw_rgb_vram()` writes both
  descriptors.
- `modules/doom/dg_yuv.c`: `dg_yuv_present()` renders once and copies to
  the second slot.
- `modules/doomtest/dt_display.c`: descriptor reader, packed-YUV presenter
  and plane-selection test.
