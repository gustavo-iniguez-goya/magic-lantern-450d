/* Spatial sharpness pass.  Built-in styles are independent card resources;
 * this file only provides the internal default and the maths helpers. */

#include "ps_post.h"

#include <stdlib.h>
#include <string.h>

static const ps_style_t ps_internal_default =
{
    .name = "Standard", .code = "STD",
    .curve = { 0, 64, 128, 192, 255 },
    .r_gain = 256, .g_gain = 256, .b_gain = 256,
    .saturation = 256,
    .vibrance = 0, .split_balance = 128,
    .split_shadow = { 0, 0, 0 },
    .split_high = { 0, 0, 0 },
    .sharpness = 3, .sharp_threshold = 0,
    .mono = 0, .mono_r = 77, .mono_g = 150, .mono_b = 29,
    .mono_tone = { 0, 0, 0 },
    .wb_mode = -1, .wb_kelvin = 5200, .wb_gm = 0, .wb_ba = 0,
    .wb_gain_r = 0, .wb_gain_g = 0, .wb_gain_b = 0,
    .iso = -1,
};

const ps_style_t *ps_default_style(void)
{
    return &ps_internal_default;
}

static inline int ps_clamp8(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

/* Built once per style, never called from a pixel loop. */
void ps_build_vibrance_lut(int vibrance, uint16_t lut[256])
{
    for (int m = 0; m < 256; m++)
    {
        int f = 256 + (vibrance * (255 - m)) / 255;
        if (f < 0)
            f = 0;
        else if (f > 512)
            f = 512;
        lut[m] = (uint16_t)f;
    }
}

void ps_build_split_luts(int balance, uint16_t shadow[256],
                         uint16_t highlight[256])
{
    if (balance < 0)
        balance = 0;
    else if (balance > 255)
        balance = 255;

    for (int y = 0; y < 256; y++)
    {
        int ws = 0;
        int wh = 0;

        if (y < balance && balance > 0)
            ws = ((balance - y) * 256) / balance;
        if (y > balance && balance < 255)
            wh = ((y - balance) * 256) / (255 - balance);

        shadow[y] = (uint16_t)ws;
        highlight[y] = (uint16_t)wh;
    }
}

void ps_build_split_delta(const ps_style_t *style, int16_t lut[3][256])
{
    if (!style || !lut)
        return;

    uint16_t shadow[256];
    uint16_t highlight[256];
    ps_build_split_luts(style->split_balance, shadow, highlight);

    for (int y = 0; y < 256; y++)
    {
        int ws = shadow[y];
        int wh = highlight[y];

        lut[0][y] = (int16_t)((style->split_shadow[0] * ws +
                               style->split_high[0] * wh + 128) >> 8);
        lut[1][y] = (int16_t)((style->split_shadow[1] * ws +
                               style->split_high[1] * wh + 128) >> 8);
        lut[2][y] = (int16_t)((style->split_shadow[2] * ws +
                               style->split_high[2] * wh + 128) >> 8);
    }
}

void ps_build_curve(const ps_style_t *style, uint8_t curve[256])
{
    if (!style || !curve)
        return;

    for (int i = 0; i < 256; i++)
    {
        int seg = i >> 6;          /* 0..3 */
        int frac = i & 63;
        int y0 = style->curve[seg];
        int y1 = style->curve[seg + 1];
        int y = y0 + (((y1 - y0) * frac) >> 6);
        curve[i] = (uint8_t)ps_clamp8(y);
    }
}

/* Extract one luma row from packed YUV12: U,Y0,V,Y1,Y2,Y3 groups. */
static void ps_get_y_row(const uint8_t *yuv, int stride, int w, int y,
                         uint8_t *out)
{
    const uint8_t *p = yuv + (uint32_t)y * (uint32_t)stride;
    for (int x = 0; x < w; x += 4)
    {
        out[x + 0] = p[1];
        out[x + 1] = p[3];
        out[x + 2] = p[4];
        out[x + 3] = p[5];
        p += 6;
    }
}

static void ps_put_y_row(uint8_t *yuv, int stride, int w, int y,
                         const uint8_t *in)
{
    uint8_t *p = yuv + (uint32_t)y * (uint32_t)stride;
    for (int x = 0; x < w; x += 4)
    {
        p[1] = in[x + 0];
        p[3] = in[x + 1];
        p[4] = in[x + 2];
        p[5] = in[x + 3];
        p += 6;
    }
}

void ps_sharpen_yuv(uint8_t *yuv, int w, int h, int amount, int threshold)
{
    if (!yuv || w <= 0 || h <= 0 || amount <= 0)
        return;

    if (w & 3)
        return;

    if (amount > 256)
        amount = 256;
    if (threshold < 0)
        threshold = 0;
    else if (threshold > 255)
        threshold = 255;

    int stride = (w * 3) / 2;
    uint8_t *rows = malloc((size_t)w * 4);
    if (!rows)
        return;

    uint8_t *r0 = rows;
    uint8_t *r1 = rows + w;
    uint8_t *r2 = rows + w * 2;
    uint8_t *out = rows + w * 3;

    ps_get_y_row(yuv, stride, w, 0, r0);
    ps_get_y_row(yuv, stride, w, 0, r1);
    ps_get_y_row(yuv, stride, w, h > 1 ? 1 : 0, r2);

#define PS_SHARP_ONE(X, LEFT, RIGHT) \
    do { \
        int c_ = r1[(X)]; \
        int blur_ = (4 * c_ + r0[(X)] + r2[(X)] + (LEFT) + (RIGHT) + 4) >> 3; \
        int delta_ = c_ - blur_; \
        int v_ = c_; \
        if (!(threshold > 0 && delta_ > -threshold && delta_ < threshold)) \
            v_ = c_ + ((delta_ * amount + 128) >> 8); \
        out[(X)] = (uint8_t)ps_clamp8(v_); \
    } while (0)

    for (int y = 0; y < h; y++)
    {
        if (w < 4)
        {
            for (int x = 0; x < w; x++)
            {
                int c = r1[x];
                int up = r0[x];
                int down = r2[x];
                int left = r1[x > 0 ? x - 1 : 0];
                int right = r1[x < w - 1 ? x + 1 : w - 1];

                int blur = (4 * c + up + down + left + right + 4) >> 3;
                int delta = c - blur;
                int v = c;
                if (!(threshold > 0 && delta > -threshold && delta < threshold))
                    v = c + ((delta * amount + 128) >> 8);
                out[x] = (uint8_t)ps_clamp8(v);
            }
        }
        else
        {
            PS_SHARP_ONE(0, r1[0], r1[1]);

            int x = 1;
            for (; x + 3 < w - 1; x += 4)
            {
                PS_SHARP_ONE(x + 0, r1[x - 1], r1[x + 1]);
                PS_SHARP_ONE(x + 1, r1[x + 0], r1[x + 2]);
                PS_SHARP_ONE(x + 2, r1[x + 1], r1[x + 3]);
                PS_SHARP_ONE(x + 3, r1[x + 2], r1[x + 4]);
            }

            for (; x < w - 1; x++)
                PS_SHARP_ONE(x, r1[x - 1], r1[x + 1]);

            PS_SHARP_ONE(w - 1, r1[w - 2], r1[w - 1]);
        }

        ps_put_y_row(yuv, stride, w, y, out);

        uint8_t *tmp = r0;
        r0 = r1;
        r1 = r2;
        r2 = tmp;

        int next = y + 2;
        if (next >= h)
            next = h - 1;
        ps_get_y_row(yuv, stride, w, next, r2);
    }

#undef PS_SHARP_ONE

    free(rows);
}
