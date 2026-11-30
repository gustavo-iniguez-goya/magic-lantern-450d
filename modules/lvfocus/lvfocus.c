/**
 * lvfocus - LiveView focus peaking for the 450D.
 *
 * The YUV LV buffers at YUV422_LV_BUFFER_1/2 are not the live image on this
 * port, and the BMP is a transparent overlay.  The LiveView JPEG buffer
 * (MEM(0x8304)/MEM(0x8308)) is live; this module copies it, decodes a
 * reduced luma plane with picojpeg and lets lvfocus_draw paint edges into
 * the BMP.
 */

#include "lvfocus.h"
#include "picojpeg.h"
#include "jpeg_common.h"
#include <fio-ml.h>

extern int prop_get_value(unsigned property, void** addr, size_t* len);

static volatile int lvfocus_shutdown;
static volatile int lvfocus_decode_alive = 1;
static volatile int lvfocus_draw_alive = 1;
static uint8_t* lvfocus_jpeg_buf;
static uint8_t* lvfocus_jpeg_raw;
static uint8_t  lvfocus_luma[LVFOCUS_MAX_LUMA_W * LVFOCUS_MAX_LUMA_H];
static uint8_t  lvfocus_edge_map[LVFOCUS_MAX_LUMA_W * LVFOCUS_MAX_LUMA_H];
static uint8_t  lvfocus_work_mask[LVFOCUS_MASK_BYTES];

int             lvfocus_focus_quality = 0;
int             lvfocus_focus_score = 0;
static int      lvfocus_focus_max = LVFOCUS_FOCUS_FLOOR;
static int      lvfocus_focus_stable;
static int      lvfocus_focus_green;
static uint32_t lvfocus_decode_count;
static uint32_t lvfocus_last_beep;
static int      lvfocus_mode_warned;
static int      lvfocus_last_smin;
static int      lvfocus_last_elig;




static int lvfocus_decode(const uint8_t* data, int size, int detail,
                          int* ow, int* oh)
{
    if (!data || size <= 0 || !ow || !oh)
        return -1;

    jpeg_src_t src;
    src.data = data;
    src.size = size;
    src.pos = 0;

    pjpeg_image_info_t info;

    /* Fast: 1/8 DC image.  Detail: picojpeg2 true 1/4 luma-only image
     * (2x2 per 8x8 block, from DC + first AC). */
    unsigned char status = pjpeg_decode_init(&info, jpeg_common_need_bytes,
                                             &src, detail ? 2 : 1);
    if (status)
        return -10 - status;

    int mcu_w = info.m_MCUWidth;
    int mcu_h = info.m_MCUHeight;
    int expected = info.m_MCUSPerRow * info.m_MCUSPerCol;

    if (mcu_w < 8 || mcu_h < 8 || (mcu_w & 7) || (mcu_h & 7) ||
        expected <= 0 || !info.m_pMCUBufR)
        return -2;

    int w, h;
    int decoded = 0;
    int mcu_counter = 0;

    if (detail)
    {
        if ((mcu_w & 3) || (mcu_h & 3))
            return -2;

        int mw = mcu_w / 4;
        int mh = mcu_h / 4;
        w = info.m_MCUSPerRow * mw;
        h = info.m_MCUSPerCol * mh;

        if (w <= 0 || h <= 0 ||
            w > LVFOCUS_MAX_LUMA_W || h > LVFOCUS_MAX_LUMA_H)
            return -2;

        for (int my = 0; my < info.m_MCUSPerCol; my++)
        {
            for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
            {
                status = pjpeg_decode_mcu();
                if (status == PJPG_NO_MORE_BLOCKS)
                {
                    if (decoded < expected)
                        return -4;
                    goto done;
                }
                if (status)
                    return -10 - status;

                decoded++;

                const uint8_t* buf = info.m_pMCUBufR;
                for (int yy = 0; yy < mh; yy++)
                {
                    int dy = my * mh + yy;
                    memcpy(&lvfocus_luma[dy * w + mx * mw],
                           buf + yy * mw, mw);
                }

                if ((++mcu_counter & 0x3F) == 0)
                {
                    if (lvfocus_shutdown)
                        return -22;
                    msleep(1);
                }
            }
        }
    }
    else
    {
        int blocks_x = mcu_w / 8;
        int blocks_y = mcu_h / 8;
        w = info.m_MCUSPerRow * blocks_x;
        h = info.m_MCUSPerCol * blocks_y;

        if (blocks_x <= 0 || blocks_y <= 0 ||
            w <= 0 || h <= 0 ||
            w > LVFOCUS_MAX_LUMA_W || h > LVFOCUS_MAX_LUMA_H)
            return -2;

        if ((info.m_comps != 1 && info.m_comps != 3) ||
            (info.m_comps == 3 &&
             (!info.m_pMCUBufG || !info.m_pMCUBufB)))
            return -3;

        for (int my = 0; my < info.m_MCUSPerCol; my++)
        {
            for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
            {
                status = pjpeg_decode_mcu();
                if (status == PJPG_NO_MORE_BLOCKS)
                {
                    if (decoded < expected)
                        return -4;
                    goto done;
                }
                if (status)
                    return -10 - status;

                decoded++;

                for (int by = 0; by < blocks_y; by++)
                {
                    for (int bx = 0; bx < blocks_x; bx++)
                    {
                        int block = by * blocks_x + bx;
                        int off = (info.m_scanType == PJPG_YH1V2)
                                ? (block ? 128 : 0)
                                : block * 64;
                        int gx = mx * blocks_x + bx;
                        int gy = my * blocks_y + by;
                        if (gx >= w || gy >= h)
                            continue;

                        int value;
                        if (info.m_comps == 1)
                            value = info.m_pMCUBufR[off];
                        else
                            value = (77 * info.m_pMCUBufR[off] +
                                     150 * info.m_pMCUBufG[off] +
                                     29 * info.m_pMCUBufB[off]) >> 8;

                        lvfocus_luma[gy * w + gx] = (uint8_t)value;
                    }
                }

                if ((++mcu_counter & 0x3F) == 0)
                {
                    if (lvfocus_shutdown)
                        return -22;
                    msleep(1);
                }
            }
        }
    }

done:
    if (decoded != expected)
        return -4;

    *ow = w;
    *oh = h;
    return 0;
}

static int lvfocus_build_mask(const uint8_t* luma, int w, int h)
{
    if (!luma || w < 3 || h < 3)
        return 0;

    int x0 = 1, y0 = 1, x1 = w - 1, y1 = h - 1;
    if (lvfocus_roi)
    {
        /* Centre 50% horizontally and vertically. */
        x0 = w / 4;
        x1 = w - w / 4;
        y0 = h / 4;
        y1 = h - h / 4;
    }
    if (x1 <= x0 + 2 || y1 <= y0 + 2)
        return 0;

    int hist[64] = { 0 };
    int total = (x1 - x0) * (y1 - y0);
    if (total <= 0)
        return 0;

    memset(lvfocus_work_mask, 0, sizeof(lvfocus_work_mask));

    int sharp = COERCE(lvfocus_sharp, 0, 100);
    int smin = 20 + sharp * 2;
    int elig = 0;

    for (int y = y0; y < y1; y++)
    {
        const uint8_t* row = luma + y * w;
        const uint8_t* up  = row - w;
        const uint8_t* dn  = row + w;

        for (int x = x0; x < x1; x++)
        {
            int al = ABS(4 * row[x] - row[x-1] - row[x+1] - up[x] - dn[x]);
            if (al > 255) al = 255;

            int gx = ABS(row[x+1] - row[x-1]);
            int gy = ABS(dn[x] - up[x]);
            int g = gx + gy;
            if (g > 255) g = 255;

            /* Sharpness gate: curvature relative to slope.  A blurred ramp
             * has a small Laplacian for its gradient; a step edge does not.
             * Division-free form of  al / (g + 8) >= smin / 256. */
            int ok = (al >= 4) && (al * 256 >= smin * (g + 8));
            uint8_t ev = ok ? (uint8_t)al : 0;

            lvfocus_edge_map[y * w + x] = ev;
            hist[ev >> 3]++;
            if (ok)
                elig++;
        }
    }

    lvfocus_last_smin = smin;
    lvfocus_last_elig = elig;

    int want = (total * lvfocus_thr) / 100;
    if (want < 1) want = 1;
    if (want > total) want = total;

    int acc = 0;
    int thr = 0;
    for (int b = 63; b >= 0; b--)
    {
        acc += hist[b];
        if (acc >= want)
        {
            thr = b * 8;
            break;
        }
    }
    if (thr < 1) thr = 1;
    lvfocus_last_thr = thr;

    int edges = 0;
    for (int y = y0; y < y1; y++)
    {
        for (int x = x0; x < x1; x++)
        {
            if (lvfocus_edge_map[y * w + x] < thr)
                continue;
            int bit = y * w + x;
            lvfocus_work_mask[bit >> 3] |= 1 << (bit & 7);
            edges++;
        }
    }

    return edges;
}

static int lvfocus_measure_focus(const uint8_t* luma, int w, int h)
{
    int fx, fy, fw, fh;
    get_afframe_rect(&fx, &fy, &fw, &fh);

    /* Expand the AF rectangle by 50% on each side.  At 1/8 the box is only
     * a handful of pixels; a slightly larger region gives a stable score. */
    int ex = fw / 2;
    int ey = fh / 2;
    fx -= ex; fy -= ey;
    fw += 2 * ex; fh += 2 * ey;

    int x0 = fx * w / 720;
    int x1 = (fx + fw) * w / 720;
    int y0 = fy * h / 480;
    int y1 = (fy + fh) * h / 480;

    /* Keep a usable minimum area even for a very small AF frame. */
    int min_w = w / 5;
    int min_h = h / 5;
    if (x1 - x0 < min_w)
    {
        int c = (x0 + x1) / 2;
        x0 = c - min_w / 2;
        x1 = x0 + min_w;
    }
    if (y1 - y0 < min_h)
    {
        int c = (y0 + y1) / 2;
        y0 = c - min_h / 2;
        y1 = y0 + min_h;
    }

    if (x0 < 1) x0 = 1;
    if (y0 < 1) y0 = 1;
    if (x1 > w - 1) x1 = w - 1;
    if (y1 > h - 1) y1 = h - 1;
    if (x1 <= x0 || y1 <= y0)
        return 0;

    long sum = 0;
    int n = 0;
    for (int y = y0; y < y1; y++)
    {
        const uint8_t* row = luma + y * w;
        const uint8_t* up  = row - w;
        const uint8_t* dn  = row + w;
        for (int x = x0; x < x1; x++)
        {
            sum += ABS(4 * row[x] - row[x-1] - row[x+1] - up[x] - dn[x]);
            n++;
        }
    }

    int score = n ? (int)(sum / n) : 0;
    lvfocus_focus_score = score;

    if (score > lvfocus_focus_max)
    {
        lvfocus_focus_max = score;
        lvfocus_focus_stable = 0;
    }
    else
    {
        lvfocus_focus_max = lvfocus_focus_max * 99 / 100;
        if (lvfocus_focus_stable < 100)
            lvfocus_focus_stable++;
    }

    if (lvfocus_focus_max < LVFOCUS_FOCUS_FLOOR)
        lvfocus_focus_max = LVFOCUS_FOCUS_FLOOR;

    int q = score * 100 / lvfocus_focus_max;
    lvfocus_focus_quality = COERCE(q, 0, 100);

    /* Green only after the score has stopped climbing (two decodes without
     * a new maximum).  Otherwise every frame during a focus sweep is "the
     * sharpest so far" and the indicator would be permanently green.
     * Hysteresis keeps it from flickering around the threshold. */
    int threshold = lvfocus_focus_green ? 80 : 90;
    lvfocus_focus_green = lvfocus_focus_stable >= 2 &&
                          lvfocus_focus_quality >= threshold &&
                          score >= LVFOCUS_FOCUS_MIN_GREEN;
    return score;
}

static int lvfocus_is_focused(void)
{
    return lvfocus_focus_green;
}

static int lvfocus_prop_int(uint32_t prop)
{
    void* data = 0;
    size_t len = 0;
    if (prop_get_value(prop, &data, &len) == 0 && data && len >= 4)
        return *(int*)data;
    return -1;
}

static int lvfocus_step(void)
{
    uint32_t t0 = get_ms_clock_value();
    uint32_t size1 = MEM(LVFOCUS_JPEG_SIZE_ADDR);
    uint8_t* src = (uint8_t*)MEM(LVFOCUS_JPEG_BUF_ADDR);

    if (!size1 || !src || size1 < 4 || size1 > LVFOCUS_MAX_JPEG)
    {
        snprintf(lvfocus_status, sizeof(lvfocus_status), "no LV JPEG");
        return -1;
    }

    if (!lvfocus_jpeg_buf)
    {
        /* The ROM decoder wraps this buffer in PackMemory and reads it with
         * DMA; keep it 32-byte aligned. */
        lvfocus_jpeg_raw = fio_malloc(LVFOCUS_MAX_JPEG + 32);
        if (!lvfocus_jpeg_raw)
        {
            snprintf(lvfocus_status, sizeof(lvfocus_status), "no mem");
            return -2;
        }
        lvfocus_jpeg_buf = (uint8_t *)
            (((uintptr_t)lvfocus_jpeg_raw + 31u) & ~(uintptr_t)31u);
    }

    /* fio_malloc() is MEM_TEMPORARY; if Canon reclaimed it, the LV JPEG
     * pointer can land inside our buffer.  Do not copy into ourselves. */
    if ((uint32_t)src >= (uint32_t)lvfocus_jpeg_raw &&
        (uint32_t)src < (uint32_t)lvfocus_jpeg_raw + LVFOCUS_MAX_JPEG + 32)
    {
        snprintf(lvfocus_status, sizeof(lvfocus_status), "src aliases buffer");
        return -6;
    }

    /* The raw LV JPEG buffer is uncacheable; snapshot it through the cacheable
     * alias and copy/decode through cacheable memory. */
    const uint8_t* src_cache = (const uint8_t*)ml_dma_snapshot(src);
    uint8_t* jpeg_cache = (uint8_t*)CACHEABLE(lvfocus_jpeg_buf);

    memcpy(jpeg_cache, src_cache, size1);

    uint32_t size2 = MEM(LVFOCUS_JPEG_SIZE_ADDR);
    if (size1 != size2)
    {
        snprintf(lvfocus_status, sizeof(lvfocus_status), "torn frame");
        return -3;
    }

    if (jpeg_cache[0] != 0xFF || jpeg_cache[1] != 0xD8)
    {
        snprintf(lvfocus_status, sizeof(lvfocus_status), "not a JPEG");
        return -4;
    }

    int w = 0, h = 0;
    int detail = (lvfocus_mode == LVFOCUS_MODE_PICO14);
    int rr = lvfocus_decode(jpeg_cache, (int)size1, detail, &w, &h);
    if (rr && detail)
    {
        /* Detail can fail on an unexpected LV JPEG size or an unsupported
         * reduced-IDCT path; fall back to Fast for the rest of the session. */
        detail = 0;
        lvfocus_mode = LVFOCUS_MODE_PICO18;
        rr = lvfocus_decode(jpeg_cache, (int)size1, detail, &w, &h);
    }
    if (rr)
    {
        snprintf(lvfocus_status, sizeof(lvfocus_status), "err %d", rr);
        return rr;
    }

    int edges = lvfocus_build_mask(lvfocus_luma, w, h);
    lvfocus_map_publish(lvfocus_work_mask, w, h, edges, lvfocus_last_thr);

    int score = lvfocus_measure_focus(lvfocus_luma, w, h);

    static int prev_focused;
    int now = get_ms_clock_value();
    int focused = lvfocus_is_focused();
    if (lvfocus_beep && focused && !prev_focused &&
        now - lvfocus_last_beep > 500)
    {
        beep();
        info_led_blink(1, 50, 0);
        lvfocus_last_beep = now;
    }
    prev_focused = focused;

    /* Detail is still slow; if a 1/4 decode takes longer than 6 s, fall back
     * to Fast instead of leaving the display effectively frozen. */
    int dt = get_ms_clock_value() - t0;
    if (lvfocus_mode == LVFOCUS_MODE_PICO14 && dt > 6000)
    {
        if (!lvfocus_mode_warned)
        {
            ML_TRACE(1, "[LVF] picojpeg Detail too slow (dt=%d ms), using Fast",
                     dt);
            lvfocus_mode_warned = 1;
        }
        lvfocus_mode = LVFOCUS_MODE_PICO18;
    }

    lvfocus_decode_count++;

    int fs    = lvfocus_prop_int(PROP_LV_FOCUS_STATUS);
    int fst   = lvfocus_prop_int(PROP_LV_FOCUS_STATE);
    int fb    = lvfocus_prop_int(PROP_LV_FOCUS_BAD);
    int fdone = lvfocus_prop_int(PROP_LV_FOCUS_DONE);

    int fd0 = -1, fd1 = -1, fd2 = -1, fd3 = -1;
    void* fdata = 0;
    size_t flen = 0;
    if (prop_get_value(PROP_LV_FOCUS_DATA, &fdata, &flen) == 0 &&
        fdata && flen >= 16)
    {
        int* v = (int*)fdata;
        fd0 = v[0]; fd1 = v[1]; fd2 = v[2]; fd3 = v[3];
    }

    snprintf(lvfocus_status, sizeof(lvfocus_status), "%dx%d f%d%s e%d",
             w, h, lvfocus_focus_quality, focused ? "*" : "", edges);

    ML_TRACE(2, "[LVF] n=%d dt=%d size=%d w=%d h=%d mode=%d "
                "edges=%d thr=%d smin=%d elig=%d roi=%d score=%d "
                "fmax=%d stable=%d fq=%d green=%d fd=%d fl=%d",
             (int)lvfocus_decode_count, dt, (int)size1, w, h, lvfocus_mode,
             edges, lvfocus_last_thr, lvfocus_last_smin, lvfocus_last_elig,
             lvfocus_roi, score, lvfocus_focus_max, lvfocus_focus_stable,
             lvfocus_focus_quality, focused, lens_info.focus_dist,
             lens_info.focal_len);

    ML_TRACE(2, "[LVF2] fs=%d fst=%d fb=%d fdone=%d fdata=%d,%d,%d,%d",
             fs, fst, fb, fdone, fd0, fd1, fd2, fd3);

    return 0;
}

static int lvfocus_gate(void)
{
    return lvfocus_enabled &&
           lv && !PLAY_MODE && !QR_MODE &&
           !gui_menu_shown() && get_global_draw() &&
           !is_intervalometer_running();
}

static void lvfocus_decode_task(void* unused)
{
    msleep(1000);

    while (!lvfocus_shutdown)
    {
        if (lvfocus_gate())
        {
            lvfocus_step();     /* step sets lvfocus_status on errors */
        }

        int delay = lvfocus_rate == 0 ? 100 :
                    lvfocus_rate == 1 ? 200 : 500;
        msleep(delay);
    }

    lvfocus_decode_alive = 0;
}

static void lvfocus_draw_task(void* unused)
{
    msleep(1000);

    int k = 0;
    while (!lvfocus_shutdown)
    {
        if (lvfocus_gate())
        {
            /* Restore last cycle's focus box/bar, then redraw the dots and
             * the new focus box/bar on top. */
            lvfocus_overlay_restore();
            lvfocus_draw_map();

            int q = lvfocus_focus_quality;
            int color = lvfocus_is_focused() ? COLOR_GREEN1 :
                        q >= 40 ? COLOR_YELLOW : COLOR_RED;
            uint8_t vc = (uint8_t)(D2V(color) & 0x0F);
            uint8_t c4 = (uint8_t)((vc << 4) | vc);

            int fx, fy, fw, fh;
            get_afframe_rect(&fx, &fy, &fw, &fh);

            /* get_afframe_rect() returns normalized 720x480 coordinates. */
            int bx = N2BM_X(fx);
            int by = N2BM_Y(fy);
            int bw = N2BM_DX(fw);
            int bh = N2BM_DY(fh);

            bx = COERCE(bx, BMP_W_MINUS, BMP_W_PLUS - 5);
            by = COERCE(by, BMP_H_MINUS, BMP_H_PLUS - 5);
            bw = COERCE(bw, 4, BMP_W_PLUS - bx - 1);
            bh = COERCE(bh, 4, BMP_H_PLUS - by - 1);

            lvfocus_overlay_rect(c4, bx, by, bx + bw - 1, by + bh - 1);

            if (lvfocus_show_status && (k & 7) == 0)
            {
                BMP_LOCK(
                    bmp_printf(FONT(FONT_MONO_20, color, 0),
                               os.x0 + 10, os.y0 + 8,
                               "LVF %s", lvfocus_status);
                )

                /* Focus bar: 104 px wide, one percent per pixel. */
                int bar_x = os.x0 + 10;
                int bar_y = os.y0 + 34;
                int bar_w = 104;
                int bar_h = 9;
                lvfocus_overlay_rect(c4, bar_x, bar_y,
                                     bar_x + bar_w - 1, bar_y + bar_h - 1);
                int fill_w = (q * (bar_w - 2)) / 100;
                if (fill_w > 0)
                    lvfocus_overlay_fill(c4, bar_x + 1, bar_y + 1,
                                         bar_x + fill_w, bar_y + bar_h - 2);
            }
        }
        else
        {
            lvfocus_overlay_restore();
            lvfocus_map_restore();

            /* Fresh scene when LV/peaking is left. */
            lvfocus_focus_max = LVFOCUS_FOCUS_FLOOR;
            lvfocus_focus_stable = 0;
            lvfocus_focus_green = 0;
            lvfocus_focus_quality = 0;
            lvfocus_focus_score = 0;
        }

        k++;
        msleep(20);
    }

    lvfocus_overlay_restore();
    lvfocus_map_restore();
    lvfocus_draw_alive = 0;
}

static unsigned int lvfocus_init(void)
{
    lvfocus_menu_init();
    task_create("lvfocus_dec", 0x1c, 0x4000, lvfocus_decode_task, 0);
    task_create("lvfocus_drw", 0x1b, 0x2000, lvfocus_draw_task, 0);
    return 0;
}

static unsigned int lvfocus_deinit(void)
{
    lvfocus_shutdown = 1;

    for (int i = 0; i < 100 && (lvfocus_decode_alive || lvfocus_draw_alive); i++)
        msleep(50);

    lvfocus_overlay_restore();
    lvfocus_map_restore();

    if (lvfocus_jpeg_raw)
    {
        fio_free(lvfocus_jpeg_raw);
        lvfocus_jpeg_raw = 0;
        lvfocus_jpeg_buf = 0;
    }

    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(lvfocus_init)
    MODULE_DEINIT(lvfocus_deinit)
    MODULE_LONGNAME("LV focus peaking")
MODULE_INFO_END()

MODULE_CBRS_START()
    /* Polled from lvfocus_task; CBR_SHOOT_TASK does not fire on this port. */
MODULE_CBRS_END()
