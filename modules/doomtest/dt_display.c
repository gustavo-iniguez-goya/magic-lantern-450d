/**
 * doomtest - playback YUV display and timing test.
 *
 * The 450D playback surface is a dynamic Vram descriptor at 0x30528:
 *   +0x00 base, +0x04 stride in pixels, +0x08 width, +0x0c height
 *   (buffer rows, the display doubles them), +0x10 mode.
 *
 * Descriptor 1 is the packed-YUV playback surface used by pic_view.  One
 * 6-byte group covers four horizontal pixels: U, Y0, V, Y1, Y2, Y3.
 * Row stride is width*3/2; height is 240 buffer rows.
 *
 * This test renders a 360x240 8-bit "Doom-like" source through a palette LUT
 * into the descriptor, exactly as the Doom presenter would, and reports the
 * timing and descriptor stability.  It also runs a static-hold test to detect
 * Canon repainting the surface.
 */

#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <mem.h>
#include <gui-common.h>
#include <propvalues.h>
#include <powersave.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "dt_display.h"
#include "dt_log.h"

#define DT_VRAM_DESC0       0x30528
#define DT_DESC_COUNT       2

#define DT_SRC_W            360
#define DT_SRC_H            240
#define DT_YUV_MAX          (720 * 240 * 3 / 2)

#define DT_HOLD_SAMPLES     36
#define DT_HOLD_AT_MS       3000
#define DT_HOLD_WAIT_MS     800

#define DT_HUD_W            560
#define DT_HUD_H            170

struct dt_desc
{
    uint32_t base;
    uint32_t stride;
    uint32_t w;
    uint32_t h;
    uint32_t mode;
    int valid;
};

static struct dt_desc dt_desc[DT_DESC_COUNT];
static struct dt_stats dt_stats;

static uint8_t dt_src[DT_SRC_W * DT_SRC_H];
static uint8_t dt_ramp[DT_SRC_W];
static uint32_t dt_lut[256];

static uint8_t *dt_yuv;
static volatile int dt_stop;

#ifdef DOOMTEST_BIG_BSS
static uint8_t dt_big_bss[DOOMTEST_BIG_BSS];
#endif

static uint32_t dt_now(void)
{
    return (uint32_t)get_ms_clock_value();
}

static void dt_read_desc(int i, struct dt_desc *d)
{
    uint32_t a = DT_VRAM_DESC0 + (uint32_t)i * 20;

    d->base = MEM(a);
    d->stride = MEM(a + 4);
    d->w = MEM(a + 8);
    d->h = MEM(a + 12);
    d->mode = MEM(a + 16);
    d->valid = 0;

    if (!d->base || (d->base & 3)) return;
    if (d->stride < 4 || d->stride > 4096 || (d->stride & 1)) return;
    if (d->w < 4 || d->w > 4096 || (d->w & 3)) return;
    if (d->h < 2 || d->h > 2048) return;
    if (d->mode > 2) return;

    d->valid = 1;
}

static void dt_track_descs(void)
{
    for (int i = 0; i < DT_DESC_COUNT; i++)
    {
        struct dt_desc d;
        dt_read_desc(i, &d);
        dt_desc[i] = d;
        if (!d.valid) continue;

        if (d.base != dt_stats.base[i] || d.mode != dt_stats.mode[i])
        {
            /* The first observation only seeds the baseline. */
            if (dt_stats.base[i] || dt_stats.mode[i])
                dt_stats.base_changes[i]++;

            dt_stats.base[i] = d.base;
            dt_stats.mode[i] = d.mode;
        }
    }
}

static void dt_build_lut(void)
{
    for (int i = 0; i < 256; i++)
    {
        int r, g, b;

        if (i < 216)
        {
            r = ((i / 36) % 6) * 51;
            g = ((i / 6) % 6) * 51;
            b = (i % 6) * 51;
        }
        else
        {
            int v = ((i - 216) * 255) / 39;
            r = g = b = v;
        }

        int y = (77 * r + 150 * g + 29 * b) >> 8;
        int u = (-43 * r - 85 * g + 128 * b) >> 8;
        int v = (128 * r - 107 * g - 21 * b) >> 8;

        dt_lut[i] = (uint32_t)(y & 0xFF)
                  | ((uint32_t)(u & 0xFF) << 8)
                  | ((uint32_t)(v & 0xFF) << 16);
    }
}

static void dt_fill_pattern(int frame, int src_w, int h)
{
    if (src_w > DT_SRC_W) src_w = DT_SRC_W;
    if (h > DT_SRC_H) h = DT_SRC_H;
    if (src_w < 2 || h < 2) return;

    for (int y = 0; y < h; y++)
    {
        uint8_t *row = dt_src + y * DT_SRC_W;

        if (y < 24)
        {
            memcpy(row, dt_ramp, src_w);
        }
        else
        {
            int p = y + frame * 4;
            for (int x = 0; x < src_w; x++)
                row[x] = (uint8_t)(x + p);
        }
    }

    /* Moving white block and a smaller black block: easy to see at 15 fps. */
    int bw = 40;
    int bh = 40;
    if (src_w > bw + 8 && h > bh + 48)
    {
        int bx = (frame * 7) % (src_w - bw);
        int by = 40 + (frame * 3) % (h - bh - 40);

        for (int y = by; y < by + bh; y++)
            memset(dt_src + y * DT_SRC_W + bx, 255, bw);

        for (int y = by + 4; y < by + 20; y++)
            memset(dt_src + y * DT_SRC_W + bx + 4, 0, 12);
    }
}

static void dt_present_plane_byte(const struct dt_desc *d, int cacheable)
{
    int w = MIN((int)d->stride, (int)d->w) & ~3;
    int h = (int)d->h;
    if (w > 720) w = 720;
    if (h > DT_SRC_H) h = DT_SRC_H;

    int src_w = w / 2;
    if (src_w > DT_SRC_W) src_w = DT_SRC_W;
    if (w < 4 || src_w < 2) return;

    uint8_t *base = cacheable ? (uint8_t*)CACHEABLE(d->base)
                              : (uint8_t*)d->base;
    int stride420 = w * 3 / 2;
    int groups = w / 4;

    for (int r = 0; r < h; r++)
    {
        const uint8_t *srow = dt_src + r * DT_SRC_W;
        uint8_t *drow = base + r * stride420;

        for (int g = 0; g < groups; g++)
        {
            uint32_t a = dt_lut[srow[g * 2]];
            uint32_t b = dt_lut[srow[g * 2 + 1]];

            int u = (int)(int8_t)(a >> 8)  + (int)(int8_t)(b >> 8);
            int v = (int)(int8_t)(a >> 16) + (int)(int8_t)(b >> 16);

            uint8_t *p = drow + g * 6;
            p[0] = (uint8_t)(u >> 1);
            p[1] = (uint8_t)(a & 0xFF);
            p[2] = (uint8_t)(v >> 1);
            p[3] = (uint8_t)(a & 0xFF);
            p[4] = (uint8_t)(b & 0xFF);
            p[5] = (uint8_t)(b & 0xFF);
        }
    }
}

/* 32-bit store variant: four source pixels fill two 6-byte YUV groups
 * (12 bytes = three words).  The descriptor rows and base are 4-byte
 * aligned and the 1080-byte row stride is divisible by 4, so the 12-byte
 * batches are aligned too. */
static void dt_present_plane_fast(const struct dt_desc *d, int cacheable)
{
    int w = MIN((int)d->stride, (int)d->w) & ~3;
    int h = (int)d->h;
    if (w > 720) w = 720;
    if (h > DT_SRC_H) h = DT_SRC_H;

    int src_w = w / 2;
    if (src_w > DT_SRC_W) src_w = DT_SRC_W;
    if (w < 4 || src_w < 2) return;

    uint8_t *base = cacheable ? (uint8_t*)CACHEABLE(d->base)
                              : (uint8_t*)d->base;
    int stride420 = w * 3 / 2;
    int groups = w / 4;
    int pairs = groups / 2;

    for (int r = 0; r < h; r++)
    {
        const uint8_t *srow = dt_src + r * DT_SRC_W;
        uint32_t *wrow = (uint32_t*)(base + r * stride420);

        for (int g = 0; g < pairs; g++)
        {
            uint32_t a = dt_lut[srow[g * 4 + 0]];
            uint32_t b = dt_lut[srow[g * 4 + 1]];
            uint32_t c = dt_lut[srow[g * 4 + 2]];
            uint32_t e = dt_lut[srow[g * 4 + 3]];

            int uab = (int)(int8_t)(a >> 8)  + (int)(int8_t)(b >> 8);
            int vab = (int)(int8_t)(a >> 16) + (int)(int8_t)(b >> 16);
            int ucd = (int)(int8_t)(c >> 8)  + (int)(int8_t)(e >> 8);
            int vcd = (int)(int8_t)(c >> 16) + (int)(int8_t)(e >> 16);

            uint32_t y0 = a & 0xFF;
            uint32_t y1 = b & 0xFF;
            uint32_t y2 = c & 0xFF;
            uint32_t y3 = e & 0xFF;

            wrow[0] = ((uint32_t)(uab >> 1) & 0xFF) | (y0 << 8)
                    | (((uint32_t)(vab >> 1) & 0xFF) << 16) | (y0 << 24);
            wrow[1] = y1 | (y1 << 8)
                    | (((uint32_t)(ucd >> 1) & 0xFF) << 16) | (y2 << 24);
            wrow[2] = ((uint32_t)(vcd >> 1) & 0xFF) | (y2 << 8)
                    | (y3 << 16) | (y3 << 24);
            wrow += 3;
        }

        if (groups & 1)
        {
            int g = groups - 1;
            uint32_t a = dt_lut[srow[g * 2]];
            uint32_t b = dt_lut[srow[g * 2 + 1]];
            int u = (int)(int8_t)(a >> 8)  + (int)(int8_t)(b >> 8);
            int v = (int)(int8_t)(a >> 16) + (int)(int8_t)(b >> 16);
            uint8_t *p = (uint8_t*)wrow;

            p[0] = (uint8_t)(u >> 1);
            p[1] = (uint8_t)(a & 0xFF);
            p[2] = (uint8_t)(v >> 1);
            p[3] = (uint8_t)(a & 0xFF);
            p[4] = (uint8_t)(b & 0xFF);
            p[5] = (uint8_t)(b & 0xFF);
        }
    }
}

static void dt_present_plane(const struct dt_desc *d, int cacheable, int fast)
{
    if (fast)
        dt_present_plane_fast(d, cacheable);
    else
        dt_present_plane_byte(d, cacheable);
}

static int dt_present_all(int planes, int upload, int cacheable, int fast,
                          int *out_w, int *out_h)
{
    int sel[DT_DESC_COUNT];
    int n = 0;

    if (planes == 0)
    {
        sel[n++] = 0;
        sel[n++] = 1;
    }
    else if (planes == 1)
    {
        sel[n++] = 1;
    }
    else
    {
        sel[n++] = 0;
    }

    int use[DT_DESC_COUNT];
    int m = 0;
    for (int i = 0; i < n; i++)
        if (dt_desc[sel[i]].valid)
            use[m++] = sel[i];

    if (!m) return 0;

    int w = MIN((int)dt_desc[use[0]].stride, (int)dt_desc[use[0]].w) & ~3;
    int h = (int)dt_desc[use[0]].h;
    if (w > 720) w = 720;
    if (h > DT_SRC_H) h = DT_SRC_H;
    if (w < 4 || h < 2) return 0;

    *out_w = w;
    *out_h = h;

    int same = 1;
    for (int i = 1; i < m; i++)
    {
        int w2 = MIN((int)dt_desc[use[i]].stride, (int)dt_desc[use[i]].w) & ~3;
        int h2 = (int)dt_desc[use[i]].h;
        if (w2 > 720) w2 = 720;
        if (h2 > DT_SRC_H) h2 = DT_SRC_H;
        if (w2 != w || h2 != h) same = 0;
    }

    if (upload == 1 && dt_yuv && same)
    {
        struct dt_desc tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.base = (uint32_t)dt_yuv;
        tmp.stride = (uint32_t)w;
        tmp.w = (uint32_t)w;
        tmp.h = (uint32_t)h;
        tmp.mode = 0;
        tmp.valid = 1;

        dt_present_plane(&tmp, 1, fast);

        int bytes = (w * 3 / 2) * h;
        for (int i = 0; i < m; i++)
        {
            uint8_t *dst = cacheable ?
                (uint8_t*)CACHEABLE(dt_desc[use[i]].base) :
                (uint8_t*)dt_desc[use[i]].base;
            memcpy(dst, dt_yuv, bytes);
        }
    }
    else
    {
        for (int i = 0; i < m; i++)
            dt_present_plane(&dt_desc[use[i]], cacheable, fast);
    }

    return 1;
}

static void dt_hold_test(int primary)
{
    struct dt_desc *d = &dt_desc[primary];
    if (!d->valid)
    {
        dt_stats.hold_done = 1;
        return;
    }

    int w = MIN((int)d->stride, (int)d->w);
    int h = (int)d->h;
    if (w > 720) w = 720;
    if (h > DT_SRC_H) h = DT_SRC_H;

    int stride420 = w * 3 / 2;
    /* Sample through the uncacheable alias: a cacheable CPU write must not
     * hide a Canon DMA rewrite of the same buffer. */
    uint8_t *p = (uint8_t*)UNCACHEABLE(d->base);

    int off[DT_HOLD_SAMPLES];
    uint8_t snap[DT_HOLD_SAMPLES];
    int n = 0;

    int rstep = h / 6;
    int cstep = w / 6;
    if (rstep < 4) rstep = 4;
    if (cstep < 4) cstep = 4;

    for (int r = 20; r < h - 20 && n < DT_HOLD_SAMPLES; r += rstep)
    {
        for (int c = 8; c < w - 8 && n < DT_HOLD_SAMPLES; c += cstep)
        {
            int o = r * stride420 + (c * 3 / 2);
            off[n] = o;
            snap[n] = p[o];
            n++;
        }
    }

    msleep(DT_HOLD_WAIT_MS);

    struct dt_desc d2;
    dt_read_desc(primary, &d2);

    dt_stats.hold_base_changed = (d2.base != d->base) || (d2.mode != d->mode);
    dt_stats.hold_samples = n;
    dt_stats.hold_diff = 0;

    if (!dt_stats.hold_base_changed)
    {
        for (int i = 0; i < n; i++)
            if (p[off[i]] != snap[i])
                dt_stats.hold_diff++;
    }

    dt_stats.hold_done = 1;

    dt_logf("hold desc%d samples=%d diff=%d base_changed=%d",
            primary, n, dt_stats.hold_diff, dt_stats.hold_base_changed);
}

static void dt_hud(int primary, int fps10, int frames, int fill10,
                   int pres10, int clean10, int frame10,
                   int elapsed_ms, int w, int h, int stride)
{
    uint32_t fnt = FONT(FONT_SANS_23, COLOR_WHITE, COLOR_BG);
    const struct dt_stats *s = &dt_stats;

    int fps = fps10 / 10;
    int fpsr = fps10 % 10;
    int fill = fill10 / 10;
    int fillr = fill10 % 10;
    int pres = pres10 / 10;
    int presr = pres10 % 10;
    int clean = clean10 / 10;
    int cleanr = clean10 % 10;
    int frame = frame10 / 10;
    int framer = frame10 % 10;

    set_ml_palette();

    BMP_LOCK(
        bmp_fill(COLOR_BG, 0, 0, DT_HUD_W, DT_HUD_H);

        bmp_printf(fnt, 8, 4,
            "doomtest %d.%d fps  %d frames  %d ms",
            fps, fpsr, frames, elapsed_ms);

        bmp_printf(fnt, 8, 30,
            "desc%d %dx%d stride %d mode %d chg %d",
            primary, w, h, stride, (int)s->mode[primary],
            s->base_changes[primary]);

        bmp_printf(fnt, 8, 56,
            "fill %d.%d  present %d.%d  clean %d.%d ms",
            fill, fillr, pres, presr, clean, cleanr);

        bmp_printf(fnt, 8, 82,
            "frame %d.%d ms  max %d ms  fast %d",
            frame, framer, s->max_frame_ms, s->fast);

        bmp_printf(fnt, 8, 108,
            "hold diff %d/%d%s  key %d",
            s->hold_diff, s->hold_samples,
            s->hold_base_changed ? " base!" : "",
            s->last_key);

        bmp_printf(fnt, 8, 134,
            "MENU/PLAY = stop   base %08x", (unsigned)s->base[primary]);
    )

    set_ml_palette();
}

int dt_display_run(int fps, int duration_ms, int planes, int upload,
                   int cacheable, int hold, int fast)
{
    memset(&dt_stats, 0, sizeof(dt_stats));
    dt_stats.active = 1;
    dt_stats.fast = fast;
    dt_stop = 0;

    if (fps < 1) fps = 15;
    if (fps > 60) fps = 60;
    if (duration_ms < 1000) duration_ms = 1000;

    if (dt_yuv)
    {
        free(dt_yuv);
        dt_yuv = 0;
    }

    if (upload == 1)
    {
        dt_yuv = malloc(DT_YUV_MAX);
        if (!dt_yuv)
        {
            dt_logf("no memory for %d-byte YUV frame", DT_YUV_MAX);
            dt_stats.error = 5;
            goto done;
        }
    }

    dt_build_lut();
    for (int i = 0; i < DT_SRC_W; i++)
        dt_ramp[i] = (uint8_t)((i * 255) / (DT_SRC_W - 1));

#ifdef DOOMTEST_BIG_BSS
    dt_big_bss[0] = 1;
    dt_big_bss[DOOMTEST_BIG_BSS - 1] = 2;
    dt_logf("big_bss=%08x size=%d", (uint32_t)dt_big_bss, DOOMTEST_BIG_BSS);
#endif

    dt_track_descs();

    /* Canon sets up the playback surface shortly after the mode switch. */
    for (int i = 0; i < 40 && !dt_desc[0].valid && !dt_desc[1].valid; i++)
    {
        msleep(50);
        dt_track_descs();
    }

    if (!dt_desc[0].valid && !dt_desc[1].valid)
    {
        dt_logf("no valid descriptor: d0=%08x/%d d1=%08x/%d",
                (unsigned)dt_desc[0].base, (int)dt_desc[0].mode,
                (unsigned)dt_desc[1].base, (int)dt_desc[1].mode);
        dt_stats.error = 4;
        goto done;
    }

    int primary = dt_desc[1].valid ? 1 : 0;

    dt_logf("code=%08x src=%08x lut=%08x yuv=%08x",
            (uint32_t)&dt_present_plane, (uint32_t)dt_src,
            (uint32_t)dt_lut, (uint32_t)dt_yuv);

    for (int i = 0; i < DT_DESC_COUNT; i++)
    {
        dt_logf("desc%d valid=%d base=%08x stride=%d w=%d h=%d mode=%d",
                i, dt_desc[i].valid, (unsigned)dt_desc[i].base,
                (int)dt_desc[i].stride, (int)dt_desc[i].w,
                (int)dt_desc[i].h, (int)dt_desc[i].mode);
    }

    dt_logf("run fps=%d duration=%d planes=%d upload=%d cacheable=%d hold=%d fast=%d",
            fps, duration_ms, planes, upload, cacheable, hold, fast);

    uint32_t t0 = dt_now();
    uint32_t frame = 0;
    uint32_t fill_acc = 0;
    uint32_t pres_acc = 0;
    uint32_t clean_acc = 0;
    uint32_t last_hud = 0;
    uint32_t last_wake = 0;
    int max_frame = 0;
    int hold_done = !hold;
    int frame_ms = 1000 / fps;
    if (frame_ms < 1) frame_ms = 1;

    while (!dt_stop)
    {
        if (!PLAY_MODE)
        {
            dt_stats.error = 2;
            break;
        }

        if (gui_menu_shown())
        {
            dt_stats.error = 1;
            break;
        }

        if (!DISPLAY_IS_ON)
        {
            uint32_t t = dt_now();
            if ((t - last_wake) >= 1000)
            {
                last_wake = t;
                dt_logf("display off, wake request");
                display_on();
            }
            msleep(50);
            continue;
        }

        uint32_t now = dt_now();
        if ((int)(now - t0) >= duration_ms)
            break;

        dt_track_descs();

        int w = MIN((int)dt_desc[primary].stride, (int)dt_desc[primary].w) & ~3;
        int h = (int)dt_desc[primary].h;
        if (w > 720) w = 720;
        if (h > DT_SRC_H) h = DT_SRC_H;
        dt_stats.w = w;
        dt_stats.h = h;
        dt_stats.stride = (int)dt_desc[primary].stride;

        int src_w = w / 2;
        if (src_w > DT_SRC_W) src_w = DT_SRC_W;

        uint32_t a = dt_now();
        dt_fill_pattern((int)frame, src_w, h);
        uint32_t b = dt_now();

        int ok = dt_present_all(planes, upload, cacheable, fast, &w, &h);
        uint32_t c = dt_now();

        ml_dma_commit((void*)0);
        uint32_t d = dt_now();

        if (!ok)
        {
            dt_stats.error = 4;
            break;
        }

        fill_acc += b - a;
        pres_acc += c - b;
        clean_acc += d - c;

        uint32_t used = d - now;
        if ((int)used > max_frame) max_frame = (int)used;

        frame++;

        if (!hold_done && (int)(d - t0) >= DT_HOLD_AT_MS)
        {
            dt_hold_test(primary);
            hold_done = 1;
        }

        if ((d - last_hud) >= 500 || last_hud == 0)
        {
            uint32_t elapsed = d - t0;
            int fps10 = elapsed ? (int)((frame * 10000) / elapsed) : 0;
            int fill10 = frame ? (int)((fill_acc * 10) / frame) : 0;
            int pres10 = frame ? (int)((pres_acc * 10) / frame) : 0;
            int clean10 = frame ? (int)((clean_acc * 10) / frame) : 0;
            int frame10 = frame ? (int)(((fill_acc + pres_acc + clean_acc) * 10) / frame) : 0;

            dt_stats.frames = (int)frame;
            dt_stats.fps_x10 = fps10;
            dt_stats.fill_ms_x10 = fill10;
            dt_stats.present_ms_x10 = pres10;
            dt_stats.clean_ms_x10 = clean10;
            dt_stats.frame_ms_x10 = frame10;
            dt_stats.max_frame_ms = max_frame;

            dt_hud(primary, fps10, (int)frame, fill10, pres10, clean10,
                   frame10, (int)elapsed, w, h,
                   (int)dt_desc[primary].stride);

            last_hud = d ? d : 1;
        }

        uint32_t end = dt_now();
        int delay = frame_ms - (int)(end - now);
        if (delay > 0)
            msleep(delay);
    }

    {
        uint32_t elapsed = dt_now() - t0;
        int fps10 = elapsed ? (int)((frame * 10000) / elapsed) : 0;
        int fill10 = frame ? (int)((fill_acc * 10) / frame) : 0;
        int pres10 = frame ? (int)((pres_acc * 10) / frame) : 0;
        int clean10 = frame ? (int)((clean_acc * 10) / frame) : 0;
        int frame10 = frame ? (int)(((fill_acc + pres_acc + clean_acc) * 10) / frame) : 0;

        dt_stats.frames = (int)frame;
        dt_stats.fps_x10 = fps10;
        dt_stats.fill_ms_x10 = fill10;
        dt_stats.present_ms_x10 = pres10;
        dt_stats.clean_ms_x10 = clean10;
        dt_stats.frame_ms_x10 = frame10;
        dt_stats.max_frame_ms = max_frame;

        dt_logf("done err=%d frames=%d fps=%d.%d fill=%d.%d present=%d.%d clean=%d.%d frame=%d.%d max=%d",
                dt_stats.error, (int)frame,
                fps10 / 10, fps10 % 10,
                fill10 / 10, fill10 % 10,
                pres10 / 10, pres10 % 10,
                clean10 / 10, clean10 % 10,
                frame10 / 10, frame10 % 10,
                max_frame);
        dt_logf("changes d0=%d d1=%d hold=%d/%d base_changed=%d last_key=%d",
                dt_stats.base_changes[0], dt_stats.base_changes[1],
                dt_stats.hold_diff, dt_stats.hold_samples,
                dt_stats.hold_base_changed, dt_stats.last_key);
    }

done:
    if (dt_yuv)
    {
        free(dt_yuv);
        dt_yuv = 0;
    }

    dt_stats.active = 0;
    return dt_stats.error;
}

void dt_display_request_stop(void)
{
    dt_stop = 1;
}

void dt_display_note_key(int key)
{
    dt_stats.last_key = key;
}

const struct dt_stats *dt_display_stats(void)
{
    return &dt_stats;
}
