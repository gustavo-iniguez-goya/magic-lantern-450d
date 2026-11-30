/**
 * imgview canvas rendering and playback descriptor presentation.
 *
 * The canvas is 720x240 packed YUV12 (one 6-byte group per four pixels:
 * U, Y0, V, Y1, Y2, Y3).  The playback display doubles rows, so the canvas
 * covers the 720x480 screen.
 */

#include <bmp.h>
#include <mem.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "imgview.h"

#define IMGVIEW_DESC_TABLE 0x30528

typedef struct
{
    uint32_t base;
    int stride420;
    int rows;
    int groups;
} imgview_desc_t;

static const uint8_t imgview_black[6] = { 0, 16, 0, 16, 16, 16 };
static const uint8_t imgview_yoff[4] = { 1, 3, 4, 5 };

/* One line at the very bottom of the screen, drawn on the BMP overlay so it
 * does not touch the packed-YUV frame. */
#define IMGVIEW_STATUS_Y (BMP_SCREEN_HEIGHT - font_med.height)
static char imgview_status_text[IMGVIEW_MAX_PATH + 40];

void imgview_status_line_repaint(void)
{
    if (!DISPLAY_IS_ON)
        return;

    /* Canon resets the palette on its screen blits. */
    set_ml_palette();
    bmp_fill(COLOR_BG, 0, IMGVIEW_STATUS_Y, BMP_SCREEN_WIDTH,
             font_med.height);
    if (imgview_status_text[0])
        bmp_printf(FONT(FONT_MED, COLOR_WHITE, COLOR_BG), 0, IMGVIEW_STATUS_Y,
                   "%s", imgview_status_text);
}

void imgview_status_line_show(const char* fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(imgview_status_text, sizeof(imgview_status_text), fmt, ap);
    va_end(ap);

    imgview_status_line_repaint();
}

void imgview_status_line_clear(void)
{
    imgview_status_text[0] = 0;
    imgview_status_line_repaint();
}

int imgview_status_line_is_error(void)
{
    return strncmp(imgview_status_text, "Error:", 6) == 0;
}

static int16_t imgview_xmap[IMGVIEW_CANVAS_W];
static int16_t imgview_ymap[IMGVIEW_CANVAS_H * 2];

static int imgview_desc_get(int index, imgview_desc_t* d)
{
    uint32_t a = IMGVIEW_DESC_TABLE + (uint32_t)index * 20u;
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

void imgview_canvas_black(uint8_t* canvas)
{
    if (!canvas)
        return;

    for (int i = 0; i < IMGVIEW_CANVAS_BYTES; i += 6)
        memcpy(canvas + i, imgview_black, 6);
}

static void imgview_desc_black(const imgview_desc_t* d)
{
    uint8_t* p = (uint8_t*)d->base;

    for (int r = 0; r < d->rows; r++)
    {
        uint8_t* row = p + (size_t)r * d->stride420;

        for (int g = 0; g < d->groups; g++, row += 6)
            memcpy(row, imgview_black, 6);
    }
}

static void imgview_desc_copy(const imgview_desc_t* d, const uint8_t* canvas)
{
    int rows = d->rows < IMGVIEW_CANVAS_H ? d->rows : IMGVIEW_CANVAS_H;
    int groups = d->groups < (IMGVIEW_CANVAS_W / 4)
               ? d->groups : (IMGVIEW_CANVAS_W / 4);
    int bytes = groups * 6;

    for (int r = 0; r < rows; r++)
    {
        memcpy((uint8_t*)d->base + (size_t)r * d->stride420,
               canvas + (size_t)r * IMGVIEW_CANVAS_STRIDE,
               (size_t)bytes);
    }
}

int imgview_display_show(const uint8_t* canvas)
{
    if (!canvas)
        return 0;

    imgview_desc_t d0;
    imgview_desc_t d1;
    int v0 = imgview_desc_get(0, &d0);
    int v1 = imgview_desc_get(1, &d1);

    if (!v0 && !v1)
    {
        imgview_logf("no valid playback descriptor");
        return 0;
    }

    if (v0)
    {
        imgview_desc_black(&d0);
        imgview_desc_copy(&d0, canvas);
    }
    if (v1)
    {
        imgview_desc_black(&d1);
        imgview_desc_copy(&d1, canvas);
    }

    ml_dma_commit(0);

    static int logged;
    if (!logged)
    {
        imgview_logf("desc0=%d %dx%d desc1=%d %dx%d",
                     v0, v0 ? d0.groups * 4 : 0, v0 ? d0.rows : 0,
                     v1, v1 ? d1.groups * 4 : 0, v1 ? d1.rows : 0);
        logged = 1;
    }

    return 1;
}

int imgview_render(uint8_t* canvas, const imgview_image_t* img)
{
    if (!canvas || !img || img->w <= 0 || img->h <= 0)
        return -1;

    if (img->kind == IMGVIEW_SRC_YUV)
    {
        if (!img->img.yuv || (img->w & 3) ||
            img->img.stride < img->w * 3 / 2)
            return -1;
    }
    else if (img->kind == IMGVIEW_SRC_RGB)
    {
        if (!img->rgb)
            return -1;
    }
    else
    {
        return -1;
    }

    imgview_canvas_black(canvas);

    int dw = 0;
    int dh = 0;
    ml_fit_inside(img->w, img->h, IMGVIEW_CANVAS_W, IMGVIEW_CANVAS_H * 2,
                  &dw, &dh);

    if (dw > IMGVIEW_CANVAS_W)
        dw = IMGVIEW_CANVAS_W;
    if (dh > IMGVIEW_CANVAS_H * 2)
        dh = IMGVIEW_CANVAS_H * 2;
    if (dw < 1 || dh < 1)
        return -1;

    /* Keep the image origin on a 4-pixel group boundary. */
    int bx = ((IMGVIEW_CANVAS_W - dw) / 2) & ~3;
    int by = ((IMGVIEW_CANVAS_H * 2 - dh) / 2) / 2;
    int rows = dh / 2;

    if (by < 0)
        by = 0;
    if (rows < 1)
        rows = 1;
    if (by + rows > IMGVIEW_CANVAS_H)
        rows = IMGVIEW_CANVAS_H - by;
    if (rows < 1)
        return -1;

    ml_scale_map_1d(imgview_xmap, dw, img->w);
    ml_scale_map_1d(imgview_ymap, dh, img->h);

    int groups = dw / 4;
    if (dw & 3)
        groups++;

    int base_group = bx / 4;

    for (int r = 0; r < rows; r++)
    {
        int sy = imgview_ymap[r * 2];
        uint8_t* out = canvas + (size_t)(by + r) * IMGVIEW_CANVAS_STRIDE;

        if (img->kind == IMGVIEW_SRC_YUV)
        {
            const uint8_t* srow = img->img.yuv +
                                  (size_t)sy * (size_t)img->img.stride;

            for (int g = 0; g < groups; g++)
            {
                int x0 = g * 4;
                if (x0 >= dw)
                    break;

                int sx0 = imgview_xmap[x0 + 0];
                int sx1 = imgview_xmap[x0 + 1 < dw ? x0 + 1 : dw - 1];
                int sx2 = imgview_xmap[x0 + 2 < dw ? x0 + 2 : dw - 1];
                int sx3 = imgview_xmap[x0 + 3 < dw ? x0 + 3 : dw - 1];

                const uint8_t* p0 = srow + (size_t)(sx0 >> 2) * 6;
                uint8_t* q = out + (size_t)(base_group + g) * 6;

                q[0] = p0[0];
                q[2] = p0[2];
                q[1] = srow[(size_t)(sx0 >> 2) * 6 + imgview_yoff[sx0 & 3]];
                q[3] = srow[(size_t)(sx1 >> 2) * 6 + imgview_yoff[sx1 & 3]];
                q[4] = srow[(size_t)(sx2 >> 2) * 6 + imgview_yoff[sx2 & 3]];
                q[5] = srow[(size_t)(sx3 >> 2) * 6 + imgview_yoff[sx3 & 3]];
            }
        }
        else if (img->kind == IMGVIEW_SRC_RGB)
        {
            const uint8_t* srow = img->rgb +
                                  (size_t)sy * (size_t)img->w * 3u;

            for (int g = 0; g < groups; g++)
            {
                int x0 = g * 4;
                if (x0 >= dw)
                    break;

                int sx0 = imgview_xmap[x0 + 0];
                int sx1 = imgview_xmap[x0 + 1 < dw ? x0 + 1 : dw - 1];
                int sx2 = imgview_xmap[x0 + 2 < dw ? x0 + 2 : dw - 1];
                int sx3 = imgview_xmap[x0 + 3 < dw ? x0 + 3 : dw - 1];

                const uint8_t* p0 = srow + (size_t)sx0 * 3;
                const uint8_t* p1 = srow + (size_t)sx1 * 3;
                const uint8_t* p2 = srow + (size_t)sx2 * 3;
                const uint8_t* p3 = srow + (size_t)sx3 * 3;

                int r0 = p0[0], g0 = p0[1], b0 = p0[2];
                int y1 = (77 * p1[0] + 150 * p1[1] + 29 * p1[2]) >> 8;
                int y2 = (77 * p2[0] + 150 * p2[1] + 29 * p2[2]) >> 8;
                int y3 = (77 * p3[0] + 150 * p3[1] + 29 * p3[2]) >> 8;

                uint8_t* q = out + (size_t)(base_group + g) * 6;
                q[0] = (uint8_t)((-43 * r0 - 85 * g0 + 128 * b0) >> 8);
                q[1] = (uint8_t)((77 * r0 + 150 * g0 + 29 * b0) >> 8);
                q[2] = (uint8_t)((128 * r0 - 107 * g0 - 21 * b0) >> 8);
                q[3] = (uint8_t)y1;
                q[4] = (uint8_t)y2;
                q[5] = (uint8_t)y3;
            }
        }
        else
        {
            return -1;
        }
    }

    return 0;
}
