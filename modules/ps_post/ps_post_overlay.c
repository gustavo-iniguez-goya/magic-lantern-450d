/* Full-screen "Applying <style>" progress page for post processing.
 *
 * Photo-mode only, following platform/450D.110/docs/PHOTO_MODE_WINDOWS.md:
 * render into the idle buffer, snapshot an 86 KB cache, and repaint the
 * current real buffer every 20 ms while the page is active.  The front-buffer
 * gate stops Canon from blitting over the page.
 *
 * The page shows ML/PSTYLES/<CODE>.BMP when that file exists; otherwise it
 * draws a generated film strip whose frames are the style's shadow / mid /
 * highlight colours.  The BMP must be 8-bit and use the ML 4-bit palette
 * indices (the BMP palette is ignored). */

#include "ps_post.h"

#include <dryos.h>
#include <bmp.h>
#include <gui-common.h>
#include <lens.h>
#include <shoot.h>
#include <mem.h>
#include <fio-ml.h>
#include <statusbar.h>

#include <stdio.h>
#include <string.h>

int ps_progress_screen;

#define PS_OV_BOX_W 160
#define PS_OV_BOX_H 110

static uint8_t *ps_ov_cache;
static uint8_t *ps_ov_icon_bits;
static int ps_ov_icon_ok;
static ps_style_t ps_ov_style_copy;
static char ps_ov_style[PS_NAME_LEN];
static char ps_ov_stage[32];

static uint8_t ps_ov_curve[256];
static uint16_t ps_ov_ws[256];
static uint16_t ps_ov_wh[256];

static volatile int ps_ov_active;
static volatile int ps_ov_stop;
static volatile int ps_ov_alive;
static volatile int ps_ov_front_held;
static volatile int ps_ov_render_pending;
static volatile int ps_ov_cache_valid;
static volatile int ps_ov_rendering;
static volatile int ps_ov_suppressed;

static int ps_ov_clamp8(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

static int ps_ov_may_draw(void)
{
    if (!DISPLAY_IS_ON)
        return 0;
    if (lv)
        return 0;
    if (gui_menu_shown())
        return 0;
    if (PLAY_MODE || QR_MODE)
        return 0;
    if (bmp_is_drawing_to_idle())
        return 0;
    return 1;
}

/* The page owns the strip only while it is actually on screen.  If the menu,
 * LiveView, playback or the display takes over, release it. */
static int ps_ov_page_visible(void)
{
    return ps_ov_active && ps_ov_cache_valid &&
           DISPLAY_IS_ON && !lv && !gui_menu_shown() &&
           !PLAY_MODE && !QR_MODE;
}

static void ps_ov_suppress_refresh(void)
{
    if (ps_ov_page_visible())
    {
        /* Expires after ~2 s; refresh it from the 20 ms task. */
        interval_statusbar_suppress(1);
        ps_ov_suppressed = 1;
    }
    else if (ps_ov_suppressed)
    {
        interval_statusbar_suppress(0);
        ps_ov_suppressed = 0;
    }
}

static void ps_ov_build_tables(void)
{
    ps_build_curve(&ps_ov_style_copy, ps_ov_curve);

    if (!ps_ov_style_copy.mono)
        ps_build_split_luts(ps_ov_style_copy.split_balance,
                            ps_ov_ws, ps_ov_wh);
}

static void ps_ov_swatch_rgb(int gray, int *r, int *g, int *b)
{
    const ps_style_t *s = &ps_ov_style_copy;
    int rr, gg, bb;

    if (s->mono)
    {
        int y = ps_ov_curve[ps_ov_clamp8(gray)];

        if (s->mono_tone[0] || s->mono_tone[1] || s->mono_tone[2])
        {
            rr = ps_ov_clamp8(y + ((s->mono_tone[0] * y + 128) >> 8));
            gg = ps_ov_clamp8(y + ((s->mono_tone[1] * y + 128) >> 8));
            bb = ps_ov_clamp8(y + ((s->mono_tone[2] * y + 128) >> 8));
        }
        else
        {
            rr = gg = bb = y;
        }
    }
    else
    {
        rr = ps_ov_curve[ps_ov_clamp8((gray * s->r_gain + 128) >> 8)];
        gg = ps_ov_curve[ps_ov_clamp8((gray * s->g_gain + 128) >> 8)];
        bb = ps_ov_curve[ps_ov_clamp8((gray * s->b_gain + 128) >> 8)];

        if (s->split_shadow[0] || s->split_shadow[1] || s->split_shadow[2] ||
            s->split_high[0] || s->split_high[1] || s->split_high[2])
        {
            int yy = (77 * rr + 150 * gg + 29 * bb + 128) >> 8;
            int ws = ps_ov_ws[yy];
            int wh = ps_ov_wh[yy];

            rr = ps_ov_clamp8(rr + ((s->split_shadow[0] * ws +
                                     s->split_high[0] * wh + 128) >> 8));
            gg = ps_ov_clamp8(gg + ((s->split_shadow[1] * ws +
                                     s->split_high[1] * wh + 128) >> 8));
            bb = ps_ov_clamp8(bb + ((s->split_shadow[2] * ws +
                                     s->split_high[2] * wh + 128) >> 8));
        }
    }

    *r = rr;
    *g = gg;
    *b = bb;
}

/* Approximate the ML 16-colour palette; the BMP screen cannot show arbitrary
 * RGB, so pick the nearest named colour. */
static uint32_t ps_ov_nearest_color(int r, int g, int b)
{
    static const struct
    {
        int r, g, b;
        uint32_t color;
    } colors[] =
    {
        { 255, 255, 255, COLOR_WHITE },
        {   0,   0,   0, COLOR_BLACK },
        {  40,  40,  40, COLOR_GRAY(10) },
        {  90,  90,  90, COLOR_GRAY(30) },
        { 145, 145, 145, COLOR_GRAY(55) },
        { 190, 190, 190, COLOR_GRAY(80) },
        { 225, 225, 225, COLOR_GRAY(95) },
        { 255,   0,   0, COLOR_RED },
        {   0, 204,   0, COLOR_GREEN1 },
        {   0, 128,   0, COLOR_GREEN2 },
        {   0,   0, 255, COLOR_BLUE },
        {   0, 255, 255, COLOR_CYAN },
        { 255,   0, 255, COLOR_MAGENTA },
        { 255, 255,   0, COLOR_YELLOW },
        { 255, 144,   0, COLOR_ORANGE },
    };

    int best = 0;
    int best_d = 0x7FFFFFFF;

    for (int i = 0; i < (int)(sizeof(colors) / sizeof(colors[0])); i++)
    {
        int dr = r - colors[i].r;
        int dg = g - colors[i].g;
        int db = b - colors[i].b;
        int d = dr * dr + dg * dg + db * db;

        if (d < best_d)
        {
            best_d = d;
            best = i;
        }
    }

    return colors[best].color;
}

/*
 * Draw the default film icon.
 */
static void ps_ov_draw_fallback_icon(int x, int y, int w, int h)
{
    int frame_w = (w - 16 - 8) / 3;
    int frame_h = h - 34;
    int fx = x + 8;
    int fy = y + 18;

    bmp_fill(COLOR_GRAY(25), x, y, w, h);

    /* Sprocket holes. */
    for (int i = 0; i < 6; i++)
    {
        int hx = x + 10 + (i * (w - 20)) / 5;

        bmp_fill(COLOR_BLACK, hx, y + 4, 8, 7);
        bmp_fill(COLOR_BLACK, hx, y + h - 11, 8, 7);
    }

    for (int i = 0; i < 3; i++)
    {
        int gray = (i == 0) ? 48 : (i == 1 ? 128 : 208);
        int r, g, b;

        ps_ov_swatch_rgb(gray, &r, &g, &b);

        int px = fx + i * (frame_w + 4);
        bmp_fill(ps_ov_nearest_color(r, g, b), px, fy, frame_w, frame_h);
        bmp_draw_rect(COLOR_BLACK, px, fy, frame_w, frame_h);
    }
}

static uint16_t ps_ov_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t ps_ov_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Decode an uncompressed 4/8/24/32-bit BMP into ML COLOR_* codes in the
 * 160x110 box, preserving aspect ratio.  The BMP palette is used for 4/8-bit
 * files; colours are then mapped to the nearest ML 16-colour entry. */
static int ps_ov_decode_icon(const char *path)
{
    if (!ps_ov_icon_bits)
        return 0;

    int size = 0;
    uint8_t *raw = read_entire_file(path, &size);
    if (!raw)
        return 0;

    if (size < 54 || size > 1024 * 1024)
    {
        fio_free(raw);
        return 0;
    }

    const uint8_t *d = (const uint8_t *)ml_dma_snapshot(raw);
    int ok = 0;

    uint32_t off = ps_ov_rd32(d + 10);
    uint32_t hdr = ps_ov_rd32(d + 14);
    int32_t w = (int32_t)ps_ov_rd32(d + 18);
    int32_t h = (int32_t)ps_ov_rd32(d + 22);
    uint16_t bpp = ps_ov_rd16(d + 28);
    uint32_t comp = ps_ov_rd32(d + 30);

    if (d[0] != 'B' || d[1] != 'M' || hdr < 40 || comp != 0)
        goto out;
    if (hdr > (uint32_t)size)
        goto out;
    if (w <= 0 || w > 1024 || h == 0 || h < -1024 || h > 1024)
        goto out;
    if (bpp != 4 && bpp != 8 && bpp != 24 && bpp != 32)
        goto out;

    int top_down = h < 0;
    int ah = top_down ? -h : h;
    int stride = ((bpp * (int)w + 31) / 32) * 4;

    if (off > (uint32_t)size ||
        (uint32_t)stride * (uint32_t)ah > (uint32_t)size - off)
        goto out;

    uint32_t pal_color[256];
    int pal_n = 0;

    if (bpp <= 8)
    {
        pal_n = (int)ps_ov_rd32(d + 46);
        if (pal_n == 0)
            pal_n = 1 << bpp;
        if (pal_n > 256)
            pal_n = 256;

        uint32_t pal_off = 14 + hdr;
        if (pal_off + (uint32_t)pal_n * 4 > (uint32_t)size)
            goto out;

        for (int i = 0; i < pal_n; i++)
        {
            const uint8_t *e = d + pal_off + i * 4;
            pal_color[i] = ps_ov_nearest_color(e[2], e[1], e[0]);
        }
    }

    int dw = PS_OV_BOX_W;
    int dh = PS_OV_BOX_H;

    if ((int)w * PS_OV_BOX_H > ah * PS_OV_BOX_W)
        dh = (ah * PS_OV_BOX_W) / (int)w;
    else
        dw = ((int)w * PS_OV_BOX_H) / ah;

    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;

    int ox = (PS_OV_BOX_W - dw) / 2;
    int oy = (PS_OV_BOX_H - dh) / 2;

    uint16_t xmap[PS_OV_BOX_W];
    uint16_t ymap[PS_OV_BOX_H];

    for (int i = 0; i < dw; i++)
        xmap[i] = (uint16_t)((i * (int)w) / dw);
    for (int j = 0; j < dh; j++)
        ymap[j] = (uint16_t)((j * ah) / dh);

    memset(ps_ov_icon_bits, COLOR_BLACK, PS_OV_BOX_W * PS_OV_BOX_H);

    for (int ty = 0; ty < dh; ty++)
    {
        int sy = ymap[ty];
        int row = top_down ? sy : ah - 1 - sy;
        const uint8_t *rowp = d + off + (uint32_t)row * (uint32_t)stride;

        for (int tx = 0; tx < dw; tx++)
        {
            int sx = xmap[tx];
            uint32_t color = COLOR_BLACK;

            if (bpp == 4)
            {
                int idx = (rowp[sx >> 1] >> ((sx & 1) ? 0 : 4)) & 0x0F;
                if (idx < pal_n)
                    color = pal_color[idx];
            }
            else if (bpp == 8)
            {
                int idx = rowp[sx];
                if (idx < pal_n)
                    color = pal_color[idx];
            }
            else
            {
                const uint8_t *q = rowp + (uint32_t)sx * (bpp / 8);
                if (bpp == 32 && q[3] < 128)
                    color = COLOR_BLACK;
                else
                    color = ps_ov_nearest_color(q[2], q[1], q[0]);
            }

            ps_ov_icon_bits[(oy + ty) * PS_OV_BOX_W + (ox + tx)] =
                (uint8_t)color;
        }
    }

    ok = 1;

out:
    fio_free(raw);
    return ok;
}

static void ps_ov_load_icon(void)
{
    ps_ov_icon_ok = 0;

    if (!ps_ov_icon_bits)
        return;

    char code[PS_CODE_LEN];
    snprintf(code, sizeof(code), "%s", ps_ov_style_copy.code);
    if (!code[0])
        return;

    struct card_info *card = get_shooting_card();
    const char *drive = (card && card->drive_letter && card->drive_letter[0])
                      ? card->drive_letter : "B";

    char path[64];
    int n = snprintf(path, sizeof(path), "%s:/ML/PSTYLES/%s.BMP",
                     drive, code);
    if (n <= 0 || n >= (int)sizeof(path))
        return;

    ps_ov_icon_ok = ps_ov_decode_icon(path);
}

static int ps_ov_render(void)
{
    if (!ps_ov_cache)
        return 0;
    if (ps_ov_rendering)
        return 0;
    if (!ps_ov_may_draw())
        return 0;

    ps_ov_rendering = 1;

    int ok = 0;

    bmp_draw_to_idle(1);
    uint8_t *vram = bmp_vram();
    if (vram)
    {
        const int cx = BMP_SCREEN_WIDTH / 2;
        const int box_w = PS_OV_BOX_W;
        const int box_h = PS_OV_BOX_H;
        const int box_x = cx - box_w / 2;
        const int box_y = 60;

        BMP_LOCK(
            bmp_fill(COLOR_BLACK, 0, 0, BMP_SCREEN_WIDTH, BMP_SCREEN_HEIGHT);

            if (ps_ov_icon_ok)
            {
                for (int ty = 0; ty < box_h; ty++)
                    for (int tx = 0; tx < box_w; tx++)
                        bmp_putpixel_fast(vram, box_x + tx, box_y + ty,
                                          ps_ov_icon_bits[ty * box_w + tx]);
            }
            else
            {
                ps_ov_draw_fallback_icon(box_x, box_y, box_w, box_h);
            }

            bmp_printf(FONT(FONT_LARGE | FONT_ALIGN_CENTER,
                            COLOR_WHITE, COLOR_BLACK),
                       cx, 205, "Applying %s", ps_ov_style);
            //bmp_printf(FONT(FONT_MED_LARGE | FONT_ALIGN_CENTER,
            //                COLOR_WHITE, COLOR_BLACK),
            //           cx, 255, "%s", ps_ov_style);
            //bmp_printf(FONT(FONT_MED | FONT_ALIGN_CENTER,
            //                COLOR_WHITE, COLOR_BLACK),
            //           cx, 305, "picture style");

            if (ps_ov_stage[0])
                bmp_printf(FONT(FONT_MED | FONT_ALIGN_CENTER,
                                COLOR_WHITE, COLOR_BLACK),
                           cx, 365, "%s", ps_ov_stage);

            //bmp_printf(FONT(FONT_SMALL | FONT_ALIGN_CENTER,
            //                COLOR_WHITE, COLOR_BLACK),
            //           cx, 435, "Please wait");

            memcpy(ps_ov_cache, vram, BMP_VRAM_SIZE);
            ok = 1;
        )
    }

    bmp_draw_to_idle(0);
    ps_ov_cache_valid = ok;
    ps_ov_rendering = 0;
    return ok;
}

static void ps_ov_paint(void)
{
    if (!ps_ov_active || !ps_ov_cache || !ps_ov_cache_valid)
        return;
    if (!ps_ov_may_draw())
        return;

    uint8_t *real = bmp_vram_real();
    if (!real)
        return;

    canon_gui_disable_front_buffer();
    ps_ov_front_held = 1;

    BMP_LOCK(
        memcpy(BMP_VRAM_START(real), ps_ov_cache, BMP_VRAM_SIZE);
    )

#ifdef CONFIG_VXWORKS
    /* Canon reinstalls its palette on its own screen blits. */
    set_ml_palette();
#endif

    canon_gui_disable_front_buffer();
}

static void ps_ov_task(void *unused)
{
    (void)unused;

    ps_ov_alive = 1;

    while (!ps_ov_stop && !ml_shutdown_requested)
    {
        if (!ps_ov_active)
        {
            if (ps_ov_suppressed)
            {
                interval_statusbar_suppress(0);
                ps_ov_suppressed = 0;
            }
            msleep(100);
            continue;
        }

        if (ps_ov_render_pending && ps_ov_render())
            ps_ov_render_pending = 0;

        ps_ov_suppress_refresh();
        ps_ov_paint();
        msleep(20);
    }

    ps_ov_alive = 0;
}

void ps_overlay_init(void)
{
    ps_ov_stop = 0;
    ps_ov_alive = 0;
    ps_ov_active = 0;
    ps_ov_front_held = 0;
    ps_ov_render_pending = 0;
    ps_ov_cache_valid = 0;
    ps_ov_rendering = 0;
    ps_ov_suppressed = 0;
    ps_ov_cache = 0;
    ps_ov_icon_bits = 0;
    ps_ov_icon_ok = 0;
    ps_ov_style[0] = 0;
    ps_ov_stage[0] = 0;

    if (!task_create("ps_overlay", 0x1a, 0x2000, ps_ov_task, 0))
        ps_log("overlay: task create failed");
}

void ps_overlay_deinit(void)
{
    ps_ov_stop = 1;
    ps_overlay_hide();

    for (int i = 0; i < 40 && ps_ov_alive; i++)
        msleep(50);

    if (ps_ov_icon_bits)
    {
        free(ps_ov_icon_bits);
        ps_ov_icon_bits = 0;
    }

    if (ps_ov_cache)
    {
        free(ps_ov_cache);
        ps_ov_cache = 0;
    }
}

void ps_overlay_show(const ps_style_t *style)
{
    if (!ps_progress_screen || !style)
        return;

    /* Wait for any in-flight render from the previous page before replacing
     * the style tables it reads. */
    for (int i = 0; i < 200 && ps_ov_rendering; i++)
        msleep(1);

    ps_ov_style_copy = *style;
    ps_ov_build_tables();

    if (!ps_ov_icon_bits)
        ps_ov_icon_bits = malloc(PS_OV_BOX_W * PS_OV_BOX_H);

    ps_ov_load_icon();

    snprintf(ps_ov_style, sizeof(ps_ov_style), "%s", style->name);
    ps_ov_stage[0] = 0;
    ps_ov_render_pending = 1;
    ps_ov_cache_valid = 0;
    ps_ov_active = 1;

    if (!ps_ov_cache)
        ps_ov_cache = malloc(BMP_VRAM_SIZE);

    if (!ps_ov_cache)
    {
        ps_ov_active = 0;
        return;
    }

    if (ps_ov_render())
        ps_ov_render_pending = 0;

    ps_ov_paint();
    ps_ov_suppress_refresh();
}

void ps_overlay_stage(const char *stage)
{
    if (!ps_ov_active)
        return;

    snprintf(ps_ov_stage, sizeof(ps_ov_stage), "%s", stage ? stage : "");
    ps_ov_render_pending = 1;
}

void ps_overlay_hide(void)
{
    if (!ps_ov_active)
    {
        if (ps_ov_suppressed)
        {
            interval_statusbar_suppress(0);
            ps_ov_suppressed = 0;
        }
        return;
    }

    ps_ov_active = 0;
    ps_ov_render_pending = 0;
    ps_ov_cache_valid = 0;

    if (ps_ov_suppressed)
    {
        interval_statusbar_suppress(0);
        ps_ov_suppressed = 0;
    }

    if (ps_ov_front_held)
    {
        /* If the ML menu took the gate, let menu_close() own it. */
        if (!gui_menu_shown())
            canon_gui_enable_front_buffer(1);
        ps_ov_front_held = 0;
    }
}

int ps_overlay_active(void)
{
    return ps_ov_active && ps_ov_cache_valid;
}
