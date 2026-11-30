/**
 * 450D presentation for doomgeneric.
 *
 * The display is the playback packed-YUV Vram descriptor table at 0x30528,
 * the same surface used by pic_view.  Doom renders into an 8-bit 360x240
 * buffer; this file maps it through the current Doom palette into 4:2:2 YUV
 * and writes the 720x240 playback descriptors.
 *
 * The playback view can be scanning either descriptor.  Descriptor 1 is the
 * normal playback YUV surface, but in some states descriptor 0 is the one on
 * screen (the card image).  Render once into descriptor 1, then copy the
 * finished frame into descriptor 0 as well, so the game is visible without
 * having to press a key to switch buffers.  pic_view uses the same rule.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include <dryos.h>
#include <mem.h>
#include <propvalues.h>

#include "dg_yuv.h"
#include "dg_log.h"

#define DG_VRAM_DESC0   0x30528
#define DG_DESC_COUNT   2
#define DG_SRC_W        360
#define DG_SRC_H        240
#define DG_MAX_W        720

extern unsigned char dg_palette_rgb[256 * 3];

struct dg_desc
{
    uint32_t base;
    uint32_t stride;
    uint32_t w;
    uint32_t h;
    uint32_t mode;
    int valid;
};

static struct dg_desc dg_descs[DG_DESC_COUNT];
static uint32_t dg_lut[256];
static int dg_ready;
static int dg_last_copy = -1;

static void dg_read_desc(int i, struct dg_desc *d)
{
    uint32_t a = DG_VRAM_DESC0 + (uint32_t)i * 20;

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

static int dg_desc_geom(const struct dg_desc *d, int *w, int *h)
{
    int ww;
    int hh;

    if (!d->valid)
        return 0;

    ww = MIN((int)d->stride, (int)d->w) & ~3;
    hh = (int)d->h;

    if (ww > DG_MAX_W) ww = DG_MAX_W;
    if (hh > DG_SRC_H) hh = DG_SRC_H;
    if (ww < 4 || hh < 2)
        return 0;

    *w = ww;
    *h = hh;
    return 1;
}

int dg_yuv_init(void)
{
    dg_ready = 0;

    /* Canon sets up the playback descriptors shortly after the mode
     * switch.  Normally they are already valid here, but poll briefly in
     * case the task got scheduled before the Vram table was filled. */
    for (int tries = 0; tries < 40; tries++)
    {
        int any = 0;

        for (int i = 0; i < DG_DESC_COUNT; i++)
        {
            dg_read_desc(i, &dg_descs[i]);
            if (dg_descs[i].valid)
                any = 1;
        }

        if (any)
            break;

        msleep(50);
    }

    for (int i = 0; i < DG_DESC_COUNT; i++)
    {
        int w = 0;
        int h = 0;

        if (dg_descs[i].valid && !dg_desc_geom(&dg_descs[i], &w, &h))
            dg_descs[i].valid = 0;

        dg_logf("desc%d valid=%d base=%08x stride=%d w=%d h=%d mode=%d",
                i, dg_descs[i].valid, (unsigned)dg_descs[i].base,
                (int)dg_descs[i].stride, (int)w, h,
                (int)dg_descs[i].mode);

        if (dg_descs[i].valid)
            dg_ready = 1;
    }

    return dg_ready ? 0 : -1;
}

int dg_yuv_ok(void)
{
    return dg_ready;
}

static void dg_build_lut(void)
{
    for (int i = 0; i < 256; i++)
    {
        int r = dg_palette_rgb[i * 3 + 0];
        int g = dg_palette_rgb[i * 3 + 1];
        int b = dg_palette_rgb[i * 3 + 2];

        int y = (77 * r + 150 * g + 29 * b) >> 8;
        int u = (-43 * r - 85 * g + 128 * b) >> 8;
        int v = (128 * r - 107 * g - 21 * b) >> 8;

        dg_lut[i] = (uint32_t)(y & 0xFF)
                  | ((uint32_t)(u & 0xFF) << 8)
                  | ((uint32_t)(v & 0xFF) << 16);
    }
}

static int dg_render_to(const struct dg_desc *d, const uint8_t *src)
{
    int w;
    int h;

    if (!dg_desc_geom(d, &w, &h))
        return 0;

    int groups = w / 4;
    int pairs = groups / 2;
    int stride420 = w * 3 / 2;

    uint8_t *base = (uint8_t*)CACHEABLE(d->base);

    for (int r = 0; r < h; r++)
    {
        const uint8_t *srow = src + r * DG_SRC_W;
        uint32_t *wrow = (uint32_t*)(base + r * stride420);

        for (int g = 0; g < pairs; g++)
        {
            uint32_t a = dg_lut[srow[g * 4 + 0]];
            uint32_t b = dg_lut[srow[g * 4 + 1]];
            uint32_t c = dg_lut[srow[g * 4 + 2]];
            uint32_t e = dg_lut[srow[g * 4 + 3]];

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
            uint32_t a = dg_lut[srow[g * 2]];
            uint32_t b = dg_lut[srow[g * 2 + 1]];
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

    return 1;
}

static int dg_same_geom(const struct dg_desc *a, const struct dg_desc *b)
{
    int aw;
    int ah;
    int bw;
    int bh;

    return dg_desc_geom(a, &aw, &ah)
        && dg_desc_geom(b, &bw, &bh)
        && aw == bw && ah == bh;
}

void dg_yuv_present(const uint8_t *src)
{
    struct dg_desc *primary;
    struct dg_desc *secondary;
    int copied = 0;

    if (!src) return;

    dg_read_desc(0, &dg_descs[0]);
    dg_read_desc(1, &dg_descs[1]);

    if (dg_descs[1].valid)
    {
        primary = &dg_descs[1];
        secondary = dg_descs[0].valid ? &dg_descs[0] : NULL;
    }
    else if (dg_descs[0].valid)
    {
        primary = &dg_descs[0];
        secondary = NULL;
    }
    else
    {
        dg_ready = 0;
        return;
    }

    dg_build_lut();

    if (!dg_render_to(primary, src))
    {
        dg_ready = 0;
        return;
    }

    if (secondary)
    {
        if (dg_same_geom(primary, secondary))
        {
            int w;
            int h;

            dg_desc_geom(primary, &w, &h);

            if (secondary->base != primary->base)
            {
                memcpy((void*)CACHEABLE(secondary->base),
                       (const void*)CACHEABLE(primary->base),
                       (size_t)(w * 3 / 2) * h);
                copied = 1;
            }
        }
        else
        {
            dg_render_to(secondary, src);
        }
    }

    if (copied != dg_last_copy)
    {
        dg_logf("present primary=desc%d copy=%d",
                primary == &dg_descs[1] ? 1 : 0, copied);
        dg_last_copy = copied;
    }

    ml_dma_commit((void*)0);
    dg_ready = 1;
}
