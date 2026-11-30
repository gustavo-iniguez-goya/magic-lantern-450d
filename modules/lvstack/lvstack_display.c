/**
 * lvstack display: draw the running average into the 450D's BMP overlay.
 *
 * The VxWorks overlay is 4-bit and stored as 360x240 bytes.  Each byte holds
 * two horizontal pixels (low nibble = even x, high nibble = odd x), and each
 * byte row covers two display lines, so the effective resolution is 720x240.
 * ML's 16-colour palette gives us 7 usable grays (9-F) or a false-colour
 * ramp (9,3,4,2,6,F).
 */

#include "lvstack.h"

volatile int lvstack_lut_dirty = 1;

static uint8_t lvstack_lut[256];
static int lvstack_lut_mode = -1;
static int lvstack_lut_boost = -1;

static const uint8_t lvstack_bayer[16] =
{
    0,  8,  2, 10,
    12, 4, 14,  6,
    3, 11,  1,  9,
    15, 7, 13,  5
};

static void lvstack_build_lut(void)
{
    int boost = (lvstack_boost == LVSTACK_BOOST_4X) ? 4 :
                (lvstack_boost == LVSTACK_BOOST_2X) ? 2 : 1;

    for (int v = 0; v < 256; v++)
    {
        int x = v * boost;
        if (x > 255) x = 255;

        int idx;

        if (lvstack_mode == LVSTACK_MODE_HEAT)
        {
            /* black -> blue -> cyan -> green -> yellow -> white */
            if (x < 8)        idx = 0x9;
            else if (x < 40)  idx = 0x3;
            else if (x < 80)  idx = 0x4;
            else if (x < 140) idx = 0x2;
            else if (x < 200) idx = 0x6;
            else              idx = 0xF;
        }
        else
        {
            /* ML's gray ramp: 9=0, A=28, B=64, C=127, D=170, E=212, F=255 */
            if (x < 14)        idx = 0x9;
            else if (x < 46)   idx = 0xA;
            else if (x < 95)   idx = 0xB;
            else if (x < 148)  idx = 0xC;
            else if (x < 191)  idx = 0xD;
            else if (x < 233)  idx = 0xE;
            else               idx = 0xF;
        }

        lvstack_lut[v] = (uint8_t)idx;
    }

    lvstack_lut_mode = lvstack_mode;
    lvstack_lut_boost = lvstack_boost;
    lvstack_lut_dirty = 0;
}

/*
 * Upscale maps.  The straightforward render uses two constant divisions per
 * output byte (plus one per row).  This module is built with -Os, and GCC
 * deliberately does not expand a constant division into a multiply at -Os
 * because the sequence is bigger, so each one became a call to __aeabi_idiv:
 * 172,800 calls per frame, ~370 ms, holding bmp_lock and blanking the overlay
 * for that long.  Precompute the maps once per accumulator size instead
 * (PITFALLS 3.21, ml_scale_map_1d()).
 */
static int16_t map_sx[720];     /* output subpixel -> accumulator column */
static int16_t map_sy[240];     /* output row -> accumulator row */
static int map_w = -1;
static int map_h = -1;

static int lvstack_build_maps(int aw, int ah)
{
    if (aw == map_w && ah == map_h)
        return 1;

    if (aw <= 0 || ah <= 0 || aw > LVSTACK_ACC_MAX_W || ah > LVSTACK_ACC_MAX_H)
        return 0;

    ml_scale_map_1d(map_sx, 720, aw);
    ml_scale_map_1d(map_sy, 240, ah);

    map_w = aw;
    map_h = ah;
    return 1;
}

static int lvstack_render_into(uint8_t* bvram)
{
    if (!lv || !DISPLAY_IS_ON)
        return 0;

    int aw = lvstack_acc_w;
    int ah = lvstack_acc_h;
    if (!lvstack_accum || aw <= 0 || ah <= 0 || lvstack_frames <= 0)
        return 0;

    if (!bvram)
        return 0;

#ifdef CONFIG_VXWORKS
    if (!lvstack_build_maps(aw, ah))
        return 0;

    const uint8_t* lut = lvstack_lut;

    for (int by = 0; by < 240; by++)
    {
        const uint8_t* arow = lvstack_accum + (int)map_sy[by] * aw;
        uint8_t* row = bvram + by * BMPPITCH;
        int bayer_row = (by & 3) << 2;

        for (int bx = 0; bx < 360; bx++)
        {
            int d = ((int)lvstack_bayer[bayer_row | (bx & 3)] - 8) >> 1;

            int v0 = arow[(int)map_sx[bx * 2]] + d;
            int v1 = arow[(int)map_sx[bx * 2 + 1]] + d;
            if (v0 < 0) v0 = 0;
            if (v1 < 0) v1 = 0;
            if (v0 > 255) v0 = 255;
            if (v1 > 255) v1 = 255;

            row[bx] = (uint8_t)((lut[v1] << 4) | lut[v0]);
        }
    }
#else
    (void)aw;
    (void)ah;
#endif

    return 1;
}

/*
 * Draw/render instrumentation.  The counters are monotonic totals; the decode
 * task reports deltas per log window.  gap/ms/lock/copy/pal/render are rolling
 * maxima that the logger resets after reading them.
 */
volatile int lvstack_paint_count;
volatile int lvstack_flip_count;
volatile int lvstack_draw_gap;
volatile int lvstack_draw_ms;
volatile int lvstack_lock_ms;
volatile int lvstack_copy_ms;
volatile int lvstack_pal_ms;
volatile int lvstack_render_ms;

/*
 * Double-buffered overlay cache.  lvstack_image is the front buffer that the
 * draw task copies to the BMP; lvstack_image_back is the one the decode task
 * renders into.  The render flips the two pointers, so it no longer needs
 * bmp_lock and cannot blank the overlay while it runs (PITFALLS 3.21).
 * lvstack_draw_src is the buffer a paint is currently copying: the render
 * refuses to reuse it, so a paint can never read a half-written image.
 */
static uint8_t* volatile lvstack_draw_src;

int lvstack_render_image(void)
{
    if (lvstack_lut_dirty ||
        lvstack_lut_mode != lvstack_mode ||
        lvstack_lut_boost != lvstack_boost)
        lvstack_build_lut();

    uint8_t* back = lvstack_image_back;
    if (!back || back == lvstack_draw_src)
        return 0;

    uint32_t t0 = get_ms_clock_value();
    int ok = lvstack_render_into(back);
    int dt = (int)(get_ms_clock_value() - t0);
    if (dt > lvstack_render_ms)
        lvstack_render_ms = dt;

    if (ok)
    {
        /* Publish: the finished buffer becomes the front one. */
        lvstack_image_back = lvstack_image;
        lvstack_image = back;
        lvstack_image_ready = 1;
    }
    return ok;
}

void lvstack_draw_image(void)
{
    static uint8_t* prev_real;
    static uint32_t last_paint_ms;

    /* Read the front pointer once: the render may flip it mid-copy, and the
     * buffer we start on stays valid for the whole copy. */
    uint8_t* img = lvstack_image;

    if (!img || !lvstack_image_ready || !lv || !DISPLAY_IS_ON ||
        gui_menu_shown() || bmp_is_drawing_to_idle())
        return;

    uint8_t* real = bmp_vram_real();
    if (!real)
        return;

    uint32_t t0 = get_ms_clock_value();

    /* Canon swaps the real BMP pointer; count how often it moves so a log
     * can show whether we are painting a different buffer every frame. */
    if (real != prev_real)
    {
        prev_real = real;
        lvstack_flip_count++;
    }

    /* Longest interval between two paints: this is the time the overlay can
     * be missing from the screen, whatever erased it. */
    if (last_paint_ms)
    {
        uint32_t dt = t0 - last_paint_ms;
        if ((int)dt > lvstack_draw_gap)
            lvstack_draw_gap = (int)dt;
    }
    last_paint_ms = t0;

    /* The BMP buffer is uncacheable; a cacheable alias of it measured no
     * faster (see PITFALLS 3.21), so keep the plain copy.  Hold bmp_lock only
     * for the copy itself: the render runs under the same lock and a long
     * critical section blanks the overlay. */
    AcquireRecursiveLock(bmp_lock, 0);
    uint32_t t1 = get_ms_clock_value();

    lvstack_draw_src = img;
    memcpy(BMP_VRAM_START(real), img, BMP_VRAM_SIZE);
    lvstack_draw_src = 0;

    uint32_t t2 = get_ms_clock_value();
    ReleaseRecursiveLock(bmp_lock);

    /* Canon may change the palette while repainting LV, so force ML's palette
     * after every copy.  Measured on the 450D: set_ml_palette() costs 1-27 ms
     * here; set_ml_palette_if_dirty() costs 21-61 ms because Canon resets the
     * palette every LV frame, so it still writes, but through the BmpDDev
     * semaphore.  Keep the direct call (PITFALLS 17.7). */
    set_ml_palette();
    uint32_t t3 = get_ms_clock_value();

    int lk = (int)(t1 - t0);
    int cp = (int)(t2 - t1);
    int pl = (int)(t3 - t2);
    if (lk > lvstack_lock_ms) lvstack_lock_ms = lk;
    if (cp > lvstack_copy_ms) lvstack_copy_ms = cp;
    if (pl > lvstack_pal_ms)   lvstack_pal_ms = pl;

    int dtp = (int)(t3 - t0);
    if (dtp > lvstack_draw_ms)
        lvstack_draw_ms = dtp;

    lvstack_overlay_shown = 1;
    lvstack_paint_count++;
}

void lvstack_clear_display(void)
{
    lvstack_image_ready = 0;

    if (!lv || !DISPLAY_IS_ON || gui_menu_shown())
        return;

    BMP_LOCK(
        if (!gui_menu_shown())
        {
            clrscr();
            lvstack_overlay_shown = 0;
        }
    )
}
