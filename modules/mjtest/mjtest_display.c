/* Packed-YUV canvas rendering and playback descriptor presentation. */

#include <bmp.h>
#include <mem.h>
#include <stdint.h>
#include <string.h>

#include "mjtest.h"

#define MJTEST_DESC_TABLE 0x30528
#define MJTEST_MAX_GROUPS (MJTEST_CANVAS_W / 4)

typedef struct
{
    uint32_t base;
    int stride420;
    int rows;
    int groups;
} mjtest_desc_t;

static const uint8_t mjtest_black[6] = { 0, 16, 0, 16, 16, 16 };
static const uint8_t mjtest_yoff[4] = { 1, 3, 4, 5 };

static int16_t mjtest_xmap[MJTEST_CANVAS_W];
static int16_t mjtest_ymap[MJTEST_CANVAS_H * 2];
static uint16_t mjtest_uv_off[MJTEST_MAX_GROUPS];
static uint16_t mjtest_y_off[MJTEST_MAX_GROUPS][4];
static int mjtest_last_w = -1;
static int mjtest_last_h = -1;
static int mjtest_last_target_w = -1;
static int mjtest_last_by = 0;
static int mjtest_last_rows = 0;
static int mjtest_last_dw = 0;
static int mjtest_last_base_group = 0;

void mjtest_canvas_black(uint8_t* canvas)
{
    if (!canvas)
        return;

    for (int i = 0; i < MJTEST_CANVAS_BYTES; i += 6)
        memcpy(canvas + i, mjtest_black, 6);
}

static int mjtest_desc_get(int index, mjtest_desc_t* d)
{
    uint32_t a = MJTEST_DESC_TABLE + (uint32_t)index * 20u;
    uint32_t base = MEM(a + 0);
    uint32_t stride = MEM(a + 4);
    uint32_t width = MEM(a + 8);
    uint32_t height = MEM(a + 12);
    uint32_t mode = MEM(a + 16);

    if (!base || (base & 3u))
        return 0;
    if (stride < 4 || stride > 4096 || (stride & 1u))
        return 0;
    if (width < 4 || width > 4096)
        return 0;
    if (height < 2 || height > 2048 || mode > 2)
        return 0;

    int full_w = ((int)stride < (int)width) ? (int)stride : (int)width;
    if (full_w < 4 || (full_w & 3))
        return 0;

    d->base = base;
    d->stride420 = full_w * 3 / 2;
    d->rows = (int)height;
    d->groups = full_w / 4;
    return 1;
}

static void mjtest_desc_copy(const mjtest_desc_t* d, const uint8_t* canvas,
                             int x_group, int y, int groups, int rows)
{
    if (x_group < 0)
        x_group = 0;
    if (y < 0)
        y = 0;
    if (groups > d->groups - x_group)
        groups = d->groups - x_group;
    if (rows > d->rows - y)
        rows = d->rows - y;
    if (groups <= 0 || rows <= 0)
        return;

    int bytes = groups * 6;

    for (int r = 0; r < rows; r++)
    {
        memcpy((uint8_t*)d->base + (size_t)(y + r) * d->stride420 +
                   (size_t)x_group * 6,
               canvas + (size_t)(y + r) * MJTEST_CANVAS_STRIDE +
                   (size_t)x_group * 6,
               (size_t)bytes);
    }
}

int mjtest_present(const uint8_t* canvas, const mjtest_rect_t* rect)
{
    if (!canvas)
        return 0;

    mjtest_desc_t d0;
    mjtest_desc_t d1;
    int v0 = mjtest_desc_get(0, &d0);
    int v1 = mjtest_desc_get(1, &d1);

    if (!v0 && !v1)
        return 0;

    int x = 0;
    int y = 0;
    int groups = MJTEST_CANVAS_W / 4;
    int rows = MJTEST_CANVAS_H;

    if (rect)
    {
        x = rect->x_group;
        y = rect->y;
        groups = rect->groups;
        rows = rect->rows;
    }

    if (v0)
        mjtest_desc_copy(&d0, canvas, x, y, groups, rows);
    if (v1)
        mjtest_desc_copy(&d1, canvas, x, y, groups, rows);

    ml_dma_commit(0);
    return 1;
}

int mjtest_render(uint8_t* canvas, const uint8_t* yuv, int w, int h,
                  int stride, int target_w, mjtest_rect_t* rect)
{
    if (!canvas || !yuv || w < 4 || h < 1 || (w & 3) ||
        stride < w * 3 / 2 || !rect)
        return -1;

    if (target_w < 4)
        target_w = 4;
    if (target_w > MJTEST_CANVAS_W)
        target_w = MJTEST_CANVAS_W;

    int dw = 0;
    int dh = 0;
    ml_fit_inside(w, h, target_w, MJTEST_CANVAS_H * 2, &dw, &dh);

    if (dw > target_w)
        dw = target_w;
    if (dh > MJTEST_CANVAS_H * 2)
        dh = MJTEST_CANVAS_H * 2;
    if (dw < 1 || dh < 1)
        return -1;

    int bx = ((MJTEST_CANVAS_W - dw) / 2) & ~3;
    int by = ((MJTEST_CANVAS_H * 2 - dh) / 2) / 2;
    int rows = dh / 2;

    if (by < 0)
        by = 0;
    if (rows < 1)
        rows = 1;
    if (by + rows > MJTEST_CANVAS_H)
        rows = MJTEST_CANVAS_H - by;
    if (rows < 1)
        return -1;

    int groups = dw / 4;
    if (dw & 3)
        groups++;
    int base_group = bx / 4;

    if (w != mjtest_last_w || h != mjtest_last_h ||
        target_w != mjtest_last_target_w)
    {
        mjtest_canvas_black(canvas);
        mjtest_last_w = w;
        mjtest_last_h = h;
        mjtest_last_target_w = target_w;
        mjtest_last_by = by;
        mjtest_last_rows = rows;
        mjtest_last_dw = dw;
        mjtest_last_base_group = base_group;

        ml_scale_map_1d(mjtest_xmap, dw, w);
        ml_scale_map_1d(mjtest_ymap, dh, h);

        for (int g = 0; g < groups; g++)
        {
            int x0 = g * 4;
            int sx0 = mjtest_xmap[x0 < dw ? x0 : dw - 1];
            int sx1 = mjtest_xmap[(x0 + 1) < dw ? (x0 + 1) : (dw - 1)];
            int sx2 = mjtest_xmap[(x0 + 2) < dw ? (x0 + 2) : (dw - 1)];
            int sx3 = mjtest_xmap[(x0 + 3) < dw ? (x0 + 3) : (dw - 1)];

            mjtest_uv_off[g] = (uint16_t)((sx0 >> 2) * 6);
            mjtest_y_off[g][0] =
                (uint16_t)((sx0 >> 2) * 6 + mjtest_yoff[sx0 & 3]);
            mjtest_y_off[g][1] =
                (uint16_t)((sx1 >> 2) * 6 + mjtest_yoff[sx1 & 3]);
            mjtest_y_off[g][2] =
                (uint16_t)((sx2 >> 2) * 6 + mjtest_yoff[sx2 & 3]);
            mjtest_y_off[g][3] =
                (uint16_t)((sx3 >> 2) * 6 + mjtest_yoff[sx3 & 3]);
        }
    }
    else
    {
        by = mjtest_last_by;
        rows = mjtest_last_rows;
        dw = mjtest_last_dw;
        base_group = mjtest_last_base_group;
    }

    /* The decoder output is in uncached FIO memory.  Use the cacheable alias
     * so repeated reads during upscaling hit the data cache. */
    const uint8_t* src = (const uint8_t*)ml_dma_snapshot(yuv);

    for (int r = 0; r < rows; r++)
    {
        int sy = mjtest_ymap[r * 2];
        const uint8_t* srow = src + (size_t)sy * (size_t)stride;
        uint8_t* out = canvas + (size_t)(by + r) * MJTEST_CANVAS_STRIDE +
                       (size_t)base_group * 6;

        for (int g = 0; g < groups; g++)
        {
            const uint8_t* p = srow + mjtest_uv_off[g];
            int y0 = srow[mjtest_y_off[g][0]];
            int y1 = srow[mjtest_y_off[g][1]];
            int y2 = srow[mjtest_y_off[g][2]];
            int y3 = srow[mjtest_y_off[g][3]];

            uint16_t* q = (uint16_t*)(out + (size_t)g * 6);
            q[0] = (uint16_t)(p[0] | (y0 << 8));
            q[1] = (uint16_t)(p[2] | (y1 << 8));
            q[2] = (uint16_t)(y2 | (y3 << 8));
        }
    }

    rect->x_group = base_group;
    rect->y = by;
    rect->groups = groups;
    rect->rows = rows;
    return 0;
}
