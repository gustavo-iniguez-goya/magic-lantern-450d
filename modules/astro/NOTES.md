# Astro Module - Canon EOS 450D (`450D.110`) Notes

Port-specific implementation notes for `modules/astro` on Canon EOS 450D
firmware 1.1.0 (`platform/450D.110`).

Format: ASCII only.

## 1. Image Source (LiveView JPEG)

- Per `platform/450D.110/docs/PITFALLS.md` (3.18), the 450D YUV buffers
  (`YUV422_LV_BUFFER_1`/`_2`) do not carry the live sensor image, and the
  4-bit BMP buffer is a transparent drawing surface.
- `frame_update()` reads the LiveView JPEG stream from `MEM(0x8304)` (size)
  and `MEM(0x8308)` (buffer pointer), cleans the D-cache, and copies through
  `CACHEABLE(src)` into a lazily allocated `fio_malloc(320 * 1024)` buffer
  (~3 ms vs 25-140 ms uncached, PITFALLS 17.7).
- It decodes a 1/4-scale luma plane (`reduce=2`, up to 480x360) via
  `picojpeg` (`modules/3rdparty/picojpeg2/`).
- Alias check: frames where `CACHEABLE(src)` overlaps `CACHEABLE(jpg)` are
  rejected to avoid buffer corruption if Canon reclaims temporary memory.
- Transient frame races (`size != LV_JPEG_SIZE`) are tolerated for up to two
  consecutive frames before showing `bad frame` on screen.

## 2. Flicker-Free LiveView Overlay (`PITFALLS.md` 3.20, 3A.2, 17.7)

- Canon continuously repaints/clears the shared 4-bit BMP overlay during
  LiveView, alternates between two real BMP buffers (`bmp_vram_real()`), and
  resets the hardware palette on every LV frame.
- **Split render and 10 ms full-buffer repaint:**
  - `overlay_render()` draws circles, lines and text into `bmp_vram_idle()`
    under `BMP_LOCK` using `COLOR_EMPTY` text backgrounds and hollow bar
    outlines (`bmp_draw_rect`), copies the 86 KB (`BMP_VRAM_SIZE`) frame into
    a private `malloc()` offscreen cache, and immediately zeroes the idle
    buffer so Canon's OSD is never polluted.
  - `astro_draw_task` (priority `0x1b`) wakes every **10 ms**, copies the
    entire 86 KB offscreen cache to `BMP_VRAM_START(bmp_vram_real())` under
    `BMP_LOCK`, and calls `set_ml_palette()` on every paint (`PITFALLS.md`
    3.20, 3A.2, 17.7).
  - Recommended usage: press `DISP.` in LiveView to hide Canon's bottom info
    bar (`get_global_draw()` requires Canon's LV info overlay off, PITFALLS
    17.7).
- **Safe LV teardown:** `overlay_allowed()` gates drawing on `lv`,
  `DISPLAY_IS_ON`, `!gui_menu_shown()`, `!PLAY_MODE`, `!QR_MODE`,
  `get_global_draw()` and `lv_dispsize == 1`. Leaving LiveView immediately
  clears `offscreen_ready` to prevent writes during Canon's LV teardown.

## 3. Integer-Only HFD Star Measurement (`AGENTS.md`)

- The 450D CPU (ARMv5TE) has no hardware divide (`__aeabi_idiv`) and no FPU
  (soft-float).
- `get_hfd_for_da()` uses 16x fixed-point sub-pixel centroid coordinates and
  an integer square root (`isqrt32()`), with zero floating-point operations
  and zero divisions inside per-pixel loops.

## 4. Memory Lifecycle

- `jpg` (320 KB, `fio_malloc`), `luma` (172.8 KB, `fio_malloc`) and
  `offscreen` (86.4 KB, `malloc`) are allocated lazily when Star Focus or
  Polar Alignment is enabled, never in `astro_init()`.
- All worker tasks (`starfocus_task`, `polalign_task`, `astro_draw_task`) check
  `module_stop` and are joined in `astro_deinit()` before freeing `offscreen`,
  `jpg` and `luma`.
