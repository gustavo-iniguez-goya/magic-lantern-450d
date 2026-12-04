/*
 * pano_stitch - multi-frame panorama merge.
 *
 * Models:
 *  - translation: shift-and-feather, no black corners;
 *  - cylindrical: rotation about the vertical axis, focal length required.
 *
 * Consecutive frames are aligned by pano_align.c (multiscale SAD/NCC).
 * The offsets/angles are accumulated into an exact canvas, then the frames
 * are composited one at a time.  Each new frame is exposure/colour matched
 * to the existing canvas and blended through a narrow Auto seam.  The
 * coverage mask also lets cylindrical Auto crop the black corners.
 */

#include "pano.h"
#include "pano_align.h"
#include "pano_yuv.h"
#include <math.h>
#include <yuv12.h>
#include <jpeg-rom.h>


#define P2_INV_COS_MAX              8.0f
#define P2_CROP_MIN_HEIGHT          32
#define P2_GAIN_MIN_Q8              128
#define P2_GAIN_MAX_Q8              512

/* ------------------------------------------------------------------------- */
/* YUV accessors                                                             */
/* ------------------------------------------------------------------------- */

/* U/V accessors; the Y helpers are shared with pano_align.c. */
static inline int pano_yuv_u_at(const uint8_t* row, int x)
{
    return (int8_t)row[(size_t)(x >> 2) * 6 + 0];
}

static inline int pano_yuv_v_at(const uint8_t* row, int x)
{
    return (int8_t)row[(size_t)(x >> 2) * 6 + 2];
}

/* ------------------------------------------------------------------------- */
/* seam selection                                                            */
/* ------------------------------------------------------------------------- */

static int pano_seam_feather(int span)
{
    int f = span * P2_SEAM_FEATHER_PCT / 100;
    if (f < 24) f = 24;
    if (f > span / 3) f = span / 3;
    if (f < 2) f = 2;
    return f;
}

static int pano_choose_seam(const uint16_t* err, int first, int last)
{
    if (!err || last <= first)
        return (first + last) / 2;

    int span = last - first + 1;
    int win = span / 64;
    if (win < 2) win = 2;
    if (win > 16) win = 16;

    int margin = span * P2_SEAM_MARGIN_PCT / 100;
    if (margin < 8) margin = 8;

    int lo = first + margin;
    int hi = last - margin;
    if (lo > hi)
    {
        lo = first + span / 2;
        hi = lo;
    }

    uint32_t best = 0xFFFFFFFFu;
    int best_x = lo;

    for (int x = lo; x <= hi; x++)
    {
        uint32_t sum = 0;
        int count = 0;

        for (int k = x - win; k <= x + win; k++)
        {
            if (k < first || k > last)
                continue;
            sum += err[k];
            count++;
        }

        if (count)
        {
            uint32_t v = sum / (uint32_t)count;
            if (v < best)
            {
                best = v;
                best_x = x;
            }
        }
    }

    return best_x;
}

static void pano_fill_seam_alpha(uint16_t* alpha, int width,
                                  int first, int last,
                                  int seam_mode, int seam)
{
    if (!alpha || width <= 0)
        return;

    if (last <= first)
    {
        for (int x = 0; x < width; x++)
            alpha[x] = (x < first) ? 0 : 256;
        return;
    }

    int feather = pano_seam_feather(last - first + 1);

    for (int x = 0; x < width; x++)
    {
        if (x < first)
        {
            alpha[x] = 0;
        }
        else if (x > last)
        {
            alpha[x] = 256;
        }
        else if (seam_mode == P2_SEAM_AUTO)
        {
            int half = feather / 2;
            int a = x - (seam - half);
            if (a <= 0) a = 0;
            if (a >= feather) a = feather;
            alpha[x] = (uint16_t)((a * 256) / feather);
        }
        else
        {
            int span = last - first;
            int a = x - first;
            alpha[x] = span > 0 ? (uint16_t)((a * 256) / span) : 256;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* multi-frame stitch                                                        */
/* ------------------------------------------------------------------------- */



static int pano_ranges_overlap(const void* a, size_t alen,
                                const void* b, size_t blen)
{
    if (!a || !b || !alen || !blen)
        return 0;

    uintptr_t ac = (uintptr_t)CACHEABLE((void*)a);
    uintptr_t bc = (uintptr_t)CACHEABLE((void*)b);

    return ac < bc + blen && bc < ac + alen;
}

static int pano_canvas_alloc(int out_w, int out_h,
                              uint8_t** rgb_out, int* stride_out,
                              uint8_t** cover_out, int* cover_stride_out)
{
    if (!rgb_out || !stride_out || !cover_out || !cover_stride_out ||
        out_w <= 0 || out_h <= 0 ||
        out_w > P2_MAX_CANVAS_DIM || out_h > P2_MAX_CANVAS_DIM)
        return P2_ERR_CANVAS;

    int stride = (int)yuv12_stride(out_w);
    uint8_t* rgb = pano_rgb_alloc((size_t)stride * out_h, "canvas");
    if (!rgb)
        return P2_ERR_NO_MEMORY;

    /* Temporary like the frames: never let the coverage mask slide into the
     * srm pool if the shoot pool is momentarily full.  One bit per pixel. */
    int cover_stride = (out_w + 7) / 8;
    uint8_t* cover = tmp_malloc((size_t)cover_stride * out_h);
    if (!cover)
    {
        pano_rgb_free(rgb);
        return P2_ERR_NO_MEMORY;
    }

    /* The canvas is uncached: zeroing the whole frame costs about
     * 0.36 s/MB.  Translation only needs the uncovered top/bottom stripes
     * zeroed (see pano_stitch()); cylindrical still needs the full clear for
     * its corners. */
    memset(cover, 0, (size_t)cover_stride * out_h);
    *rgb_out = rgb;
    *stride_out = stride;
    *cover_out = cover;
    *cover_stride_out = cover_stride;
    return 0;
}

static int pano_gain_component(int v, int g, int lo, int hi)
{
    int r = (v * g + P2_ALPHA_ROUND) >> P2_ALPHA_SHIFT;
    if (r < lo) r = lo;
    if (r > hi) r = hi;
    return r;
}

static void pano_build_gain_lut(uint8_t* lut, int g, int lo, int hi, int sign)
{
    for (int i = 0; i < 256; i++)
    {
        int v = sign ? (int)(int8_t)i : i;
        lut[i] = (uint8_t)pano_gain_component(v, g, lo, hi);
    }
}

static inline int pano_gain_y(const uint8_t* lut, int v)
{
    return lut ? lut[v] : v;
}

static inline int pano_gain_uv(const uint8_t* lut, int v)
{
    return lut ? (int)(int8_t)lut[(uint8_t)v] : v;
}

static inline void pano_store_y(uint8_t* row, int x, int v)
{
    row[(size_t)(x >> 2) * 6 + pano_yuv_y_index(x)] = (uint8_t)v;
}

static inline void pano_store_uv(uint8_t* row, int x, int u, int v)
{
    uint8_t* g = row + (size_t)(x >> 2) * 6;
    g[0] = (uint8_t)(int8_t)u;
    g[2] = (uint8_t)(int8_t)v;
}

/* Build one YUV12 group in registers and store it as three halfwords.  The
 * canvas is uncached, so replacing six byte stores with three 16-bit stores
 * is the difference between a per-pixel gain path and a usable one. */
static inline void pano_store_group(uint8_t* row, int x,
                                    int y0, int y1, int y2, int y3,
                                    int u, int v)
{
    uint16_t* d = (uint16_t*)(row + (size_t)(x >> 2) * 6);
    d[0] = (uint16_t)((uint8_t)(int8_t)u | ((uint16_t)(uint8_t)y0 << 8));
    d[1] = (uint16_t)((uint8_t)(int8_t)v | ((uint16_t)(uint8_t)y1 << 8));
    d[2] = (uint16_t)((uint8_t)y2 | ((uint16_t)(uint8_t)y3 << 8));
}

/* The YUV12 group is 6 bytes, so a group start is 2-byte aligned but not
 * necessarily 4-byte aligned.  Three halfword moves per 4 pixels are safe on
 * ARMv5 and much faster than byte-wise uncached traffic. */
static void pano_copy_groups(const uint8_t* src, uint8_t* dst, int groups)
{
    const uint16_t* s = (const uint16_t*)src;
    uint16_t* d = (uint16_t*)dst;

    while (groups-- > 0)
    {
        d[0] = s[0];
        d[1] = s[1];
        d[2] = s[2];
        s += 3;
        d += 3;
    }
}

/* Coverage is one bit per output pixel: 6.5 MB -> 0.8 MB at 6 x 1/2.  The
 * mask is cacheable and only touched once per pixel/frame. */
static inline int pano_cover_row_get(const uint8_t* row, int x)
{
    return (row[(size_t)(x >> 3)] >> (x & 7)) & 1;
}

static inline void pano_cover_row_set(uint8_t* row, int x)
{
    row[(size_t)(x >> 3)] |= (uint8_t)(1u << (x & 7));
}

static inline int pano_cover_get(const uint8_t* cover, int stride,
                                  int x, int y)
{
    return pano_cover_row_get(cover + (size_t)y * stride, x);
}

static void pano_cover_row_set_range(uint8_t* row, int x0, int x1)
{
    if (x1 < x0)
        return;

    int b0 = x0 >> 3;
    int b1 = x1 >> 3;

    if (b0 == b1)
    {
        for (int x = x0; x <= x1; x++)
            pano_cover_row_set(row, x);
        return;
    }

    int head_end = (b0 + 1) * 8;
    if (head_end > x1 + 1) head_end = x1 + 1;
    for (int x = x0; x < head_end; x++)
        pano_cover_row_set(row, x);

    if (b1 > b0 + 1)
        memset(row + b0 + 1, 0xFF, (size_t)(b1 - b0 - 1));

    for (int x = b1 * 8; x <= x1; x++)
        pano_cover_row_set(row, x);
}

/* ------------------------------------------------------------------------- */
/* vertical translation stitch                                               */
/* ------------------------------------------------------------------------- */

/* A vertical pan is the same shift-and-feather model with Y as the main
 * axis.  Frames keep their normal YUV12 layout: nothing is transposed at
 * full resolution.  The seam runs across rows, so alpha is one value per
 * row and the whole row is copied or blended at once.  Both vertical
 * directions compose top to bottom after the direction-based frame
 * reversal, exactly like both horizontal directions compose left to right. */
static int pano_stitch_vertical(const pano_image_t* frames, int count,
                                 int overlap_percent, int refine,
                                 int seam_mode, int crop_mode,
                                 pano_image_t* out, pano_geom_t* geom)
{
    int w = frames[0].w;
    int h = frames[0].h;

    pano_pair_t pair[P2_MAX_FRAMES];
    int X[P2_MAX_FRAMES];
    int Y[P2_MAX_FRAMES];

    memset(pair, 0, sizeof(pair));
    memset(X, 0, sizeof(X));
    memset(Y, 0, sizeof(Y));

    int min_match = 100;
    uint32_t tp0 = get_ms_clock_value();
    int r = pano_align_plan(frames, count, P2_MODEL_TRANSLATION,
                             overlap_percent, refine, 0, 0,
                             pano_plane, 1, pair, &min_match);
    uint32_t plan_ms = get_ms_clock_value() - tp0;
    pano_log_flush();
    if (r)
        return r;

    for (int i = 1; i < count; i++)
    {
        X[i] = X[i - 1] + pair[i - 1].dx;
        Y[i] = Y[i - 1] + pair[i - 1].dy;
    }

    int minX = X[0], maxX = X[0];
    int minY = Y[0], maxY = Y[0];

    for (int i = 1; i < count; i++)
    {
        if (X[i] < minX) minX = X[i];
        if (X[i] > maxX) maxX = X[i];
        if (Y[i] < minY) minY = Y[i];
        if (Y[i] > maxY) maxY = Y[i];
    }

    int out_w = w + maxX - minX;
    int out_h = h + maxY - minY;

    if (out_w <= 0 || out_h <= 0 ||
        out_w > P2_MAX_CANVAS_DIM || out_h > P2_MAX_CANVAS_DIM)
        return P2_ERR_CANVAS;

    int stride = (int)yuv12_stride(out_w);
    long canvas_bytes = (long)stride * out_h;
    if (canvas_bytes + 1024 >= P2_SRM_MIN_ALLOC_BYTES)
    {
        pano_logf("canvas %dx%d %dMB reaches srm; use a lower scale",
                   out_w, out_h, (int)(canvas_bytes >> 20));
        return P2_ERR_NO_MEMORY;
    }

    long frames_bytes = (long)count * frames[0].stride * h;
    long cover_bytes = (long)((out_w + 7) / 8) * out_h;
    long need = frames_bytes + canvas_bytes + cover_bytes +
                P2_MEM_MARGIN_BYTES + P2_MODULE_HEADROOM_BYTES;
    if (need > P2_SHOOT_BUDGET_BYTES)
    {
        pano_logf("stitch needs %dMB, budget %dMB; use a lower scale",
                   (int)(need >> 20),
                   (int)(P2_SHOOT_BUDGET_BYTES >> 20));
        return P2_ERR_NO_MEMORY;
    }

    uint8_t* rgb = 0;
    uint8_t* cover = 0;
    int cover_stride = 0;
    r = pano_canvas_alloc(out_w, out_h, &rgb, &stride, &cover,
                           &cover_stride);
    if (r)
        return r;

    for (int k = 0; k < count; k++)
    {
        if (pano_ranges_overlap(rgb, canvas_bytes,
                                 frames[k].rgb,
                                 (size_t)frames[k].stride * h))
        {
            pano_logf("canvas overlaps frame %d: canvas=%x frame=%x",
                       k + 1, (unsigned)(uintptr_t)rgb,
                       (unsigned)(uintptr_t)frames[k].rgb);
            clean_d_cache();
            tmp_free(cover);
            pano_rgb_free(rgb);
            return P2_ERR_NO_MEMORY;
        }
    }

    /* Only the left/right fringes can be uncovered.  A pure vertical pan has
     * none; with horizontal drift, clear outside the common column range.
     * Rounding out to whole 6-byte groups may clear a few covered pixels,
     * but the compositor rewrites every covered pixel. */
    int have = 0;
    int common_l = 0;
    int common_r = 0;

    for (int y = 0; y < out_h; y++)
    {
        int first = out_w;
        int last = -1;

        for (int k = 0; k < count; k++)
        {
            int yo = Y[k] - minY;
            if (y < yo || y >= yo + h)
                continue;

            int xo = X[k] - minX;
            if (xo < first) first = xo;
            if (xo + w - 1 > last) last = xo + w - 1;
        }

        if (last >= first)
        {
            if (!have)
            {
                common_l = first;
                common_r = last;
                have = 1;
            }
            else
            {
                if (first > common_l) common_l = first;
                if (last < common_r) common_r = last;
            }
        }
    }

    if (!have)
    {
        memset(rgb, 0, (size_t)stride * out_h);
    }
    else if (common_l > 0 || common_r + 1 < out_w)
    {
        int lb = (common_l / 4) * 6;
        int rb = (((common_r + 1) + 3) / 4) * 6;

        for (int y = 0; y < out_h; y++)
        {
            uint8_t* row = rgb + (size_t)y * stride;

            if (lb > 0)
                memset(row, 0, (size_t)lb);
            if (rb < stride)
                memset(row + rb, 0, (size_t)(stride - rb));
        }
    }

    uint16_t* alpha = tmp_malloc((size_t)out_h * sizeof(uint16_t));
    uint16_t* err = tmp_malloc((size_t)out_h * sizeof(uint16_t));

    if (!alpha || !err)
    {
        clean_d_cache();
        if (alpha) free(alpha);
        if (err) free(err);
        tmp_free(cover);
        pano_rgb_free(rgb);
        return P2_ERR_NO_MEMORY;
    }

    memset(alpha, 0, (size_t)out_h * sizeof(uint16_t));
    memset(err, 0, (size_t)out_h * sizeof(uint16_t));

    int last_seam = 0;

    uint32_t tc0 = get_ms_clock_value();
    for (int k = 0; k < count; k++)
    {
        int yo = Y[k] - minY;
        int xo = X[k] - minX;

        int gy = 256, gu = 256, gv = 256;

        if (k > 0)
        {
            int prev_top = Y[k - 1] - minY;
            int prev_bottom = prev_top + h - 1;

            int ov_t = yo > prev_top ? yo : prev_top;
            int ov_b = (yo + h - 1) < prev_bottom
                     ? (yo + h - 1) : prev_bottom;

            if (ov_t < 0) ov_t = 0;
            if (ov_b >= out_h) ov_b = out_h - 1;

            if (ov_t > ov_b)
            {
                r = P2_ERR_NO_OVERLAP;
                goto done_v;
            }

            int pxo = X[k - 1] - minX;
            int ov_l = xo > pxo ? xo : pxo;
            int ov_r = (xo < pxo ? xo : pxo) + w - 1;

            if (ov_l < 0) ov_l = 0;
            if (ov_r >= out_w) ov_r = out_w - 1;

            if (ov_l > ov_r)
            {
                r = P2_ERR_NO_OVERLAP;
                goto done_v;
            }

            /* Exposure/colour means over the vertical overlap. */
            long long sy_sum = 0, su_sum = 0, sv_sum = 0;
            long long cy_sum = 0, cu_sum = 0, cv_sum = 0;
            int samples = 0;

            for (int y = ov_t; y <= ov_b; y += 4)
            {
                int fy = y - yo;
                if (fy < 0 || fy >= h)
                    continue;

                const uint8_t* frow = pano_yuv_row(&frames[k], fy);
                const uint8_t* crow = rgb + (size_t)y * stride;

                for (int x = ov_l; x <= ov_r; x += 4)
                {
                    if (!pano_cover_get(cover, cover_stride, x, y))
                        continue;

                    int fx = x - xo;
                    if (fx < 0 || fx >= w)
                        continue;

                    sy_sum += pano_yuv_y_at(frow, fx);
                    su_sum += pano_yuv_u_at(frow, fx);
                    sv_sum += pano_yuv_v_at(frow, fx);
                    cy_sum += pano_yuv_y_at(crow, x);
                    cu_sum += pano_yuv_u_at(crow, x);
                    cv_sum += pano_yuv_v_at(crow, x);
                    samples++;
                }
            }

            if (samples > 16)
            {
                int fy_mean = (int)(sy_sum / samples);
                int fu_mean = (int)(su_sum / samples);
                int fv_mean = (int)(sv_sum / samples);
                int my_mean = (int)(cy_sum / samples);
                int mu_mean = (int)(cu_sum / samples);
                int mv_mean = (int)(cv_sum / samples);

                if (fy_mean > 0) gy = (my_mean * 256) / fy_mean;

                if (fu_mean > 8 || fu_mean < -8)
                    if ((fu_mean > 0) == (mu_mean > 0))
                        gu = (mu_mean * 256) / fu_mean;
                if (fv_mean > 8 || fv_mean < -8)
                    if ((fv_mean > 0) == (mv_mean > 0))
                        gv = (mv_mean * 256) / fv_mean;

                if (gy < P2_GAIN_MIN_Q8) gy = P2_GAIN_MIN_Q8;
                if (gy > P2_GAIN_MAX_Q8) gy = P2_GAIN_MAX_Q8;
                if (gu < P2_GAIN_MIN_Q8) gu = P2_GAIN_MIN_Q8;
                if (gu > P2_GAIN_MAX_Q8) gu = P2_GAIN_MAX_Q8;
                if (gv < P2_GAIN_MIN_Q8) gv = P2_GAIN_MIN_Q8;
                if (gv > P2_GAIN_MAX_Q8) gv = P2_GAIN_MAX_Q8;
            }

            pano_logf("frame %d gain Y=%d U=%d V=%d rows=%d..%d",
                       k + 1, gy, gu, gv, ov_t, ov_b);
            pano_log_flush();

            if (seam_mode == P2_SEAM_AUTO)
            {
                for (int y = ov_t; y <= ov_b; y++)
                {
                    uint32_t sum = 0;
                    int count2 = 0;

                    int fy = y - yo;
                    if (fy < 0 || fy >= h)
                    {
                        err[y] = 0xFFFF;
                        continue;
                    }

                    const uint8_t* frow = pano_yuv_row(&frames[k], fy);
                    const uint8_t* crow = rgb + (size_t)y * stride;

                    for (int x = ov_l; x <= ov_r; x += 4)
                    {
                        if (!pano_cover_get(cover, cover_stride, x, y))
                            continue;

                        int fx = x - xo;
                        if (fx < 0 || fx >= w)
                            continue;

                        int d = pano_yuv_y_at(crow, x) -
                                pano_yuv_y_at(frow, fx);
                        if (d < 0) d = -d;
                        sum += (uint32_t)d;
                        count2++;
                    }

                    err[y] = count2 ? (uint16_t)(sum / (uint32_t)count2)
                                    : 0xFFFF;
                }

                int seam = pano_choose_seam(err, ov_t, ov_b);
                pano_fill_seam_alpha(alpha, out_h, ov_t, ov_b,
                                      P2_SEAM_AUTO, seam);
                last_seam = seam;
            }
            else
            {
                pano_fill_seam_alpha(alpha, out_h, ov_t, ov_b,
                                      P2_SEAM_FULL, 0);
            }
        }

        uint8_t lY[256], lU[256], lV[256];
        const uint8_t* lutY = 0;
        const uint8_t* lutU = 0;
        const uint8_t* lutV = 0;

        if (gy != 256 || gu != 256 || gv != 256)
        {
            if (gy != 256)
            {
                pano_build_gain_lut(lY, gy, 0, 255, 0);
                lutY = lY;
            }
            if (gu != 256)
            {
                pano_build_gain_lut(lU, gu, -128, 127, 1);
                lutU = lU;
            }
            if (gv != 256)
            {
                pano_build_gain_lut(lV, gv, -128, 127, 1);
                lutV = lV;
            }
        }

        for (int y = yo; y < yo + h && y < out_h; y++)
        {
            if ((y & P2_SHUTDOWN_CHECK_MASK) == 0 && pano_shutdown)
            {
                r = P2_ERR_CANCELLED;
                goto done_v;
            }

            int fy = y - yo;
            const uint8_t* frow = pano_yuv_row(&frames[k], fy);
            uint8_t* drow = rgb + (size_t)y * stride;
            uint8_t* crow = cover + (size_t)y * cover_stride;

            int al = (k == 0) ? P2_ALPHA_SCALE : alpha[y];

            if (al <= 0)
            {
                /* Keep the earlier frame where it already covered; fill only
                 * the fringe this frame adds. */
                for (int x = xo; x < xo + w; x++)
                {
                    if (pano_cover_row_get(crow, x))
                        continue;

                    int fx = x - xo;
                    pano_store_y(drow, x,
                        pano_gain_y(lutY, pano_yuv_y_at(frow, fx)));
                    if ((x & 3) == 0 || x == xo)
                    {
                        pano_store_uv(drow, x,
                            pano_gain_uv(lutU, pano_yuv_u_at(frow, fx)),
                            pano_gain_uv(lutV, pano_yuv_v_at(frow, fx)));
                    }
                    pano_cover_row_set(crow, x);
                }
            }
            else if (al >= P2_ALPHA_SCALE)
            {
                if (!lutY && !lutU && !lutV && ((xo & 3) == 0))
                {
                    int groups = w >> 2;

                    if (groups > 0)
                        pano_copy_groups(frow,
                                          drow + (size_t)(xo >> 2) * 6,
                                          groups);

                    int x = groups << 2;
                    if (x < w)
                    {
                        int yv = pano_yuv_y_at(frow, x);
                        pano_store_y(drow, xo + x, yv);
                        pano_store_uv(drow, xo + x,
                                       pano_yuv_u_at(frow, x),
                                       pano_yuv_v_at(frow, x));
                        for (x++; x < w; x++)
                        {
                            yv = pano_yuv_y_at(frow, x);
                            pano_store_y(drow, xo + x, yv);
                        }
                    }
                }
                else
                {
                    /* Gain and/or an x offset that is not group aligned.
                     * Write the unaligned head byte-wise, then whole groups
                     * with 16-bit stores (the canvas is uncached), then the
                     * short tail. */
                    int x = 0;

                    while (x < w && ((xo + x) & 3))
                    {
                        int dx = xo + x;
                        int yv = pano_gain_y(lutY,
                                              pano_yuv_y_at(frow, x));
                        pano_store_y(drow, dx, yv);

                        if (x == 0)
                        {
                            pano_store_uv(drow, dx,
                                pano_gain_uv(lutU, pano_yuv_u_at(frow, x)),
                                pano_gain_uv(lutV, pano_yuv_v_at(frow, x)));
                        }
                        x++;
                    }

                    for (; x + 3 < w; x += 4)
                    {
                        int y0 = pano_gain_y(lutY, pano_yuv_y_at(frow, x));
                        int y1 = pano_gain_y(lutY, pano_yuv_y_at(frow, x + 1));
                        int y2 = pano_gain_y(lutY, pano_yuv_y_at(frow, x + 2));
                        int y3 = pano_gain_y(lutY, pano_yuv_y_at(frow, x + 3));
                        int u = pano_gain_uv(lutU, pano_yuv_u_at(frow, x));
                        int v = pano_gain_uv(lutV, pano_yuv_v_at(frow, x));

                        pano_store_group(drow, xo + x, y0, y1, y2, y3, u, v);
                    }

                    if (x < w)
                    {
                        int dx = xo + x;
                        int yv = pano_gain_y(lutY,
                                              pano_yuv_y_at(frow, x));
                        pano_store_y(drow, dx, yv);
                        pano_store_uv(drow, dx,
                            pano_gain_uv(lutU, pano_yuv_u_at(frow, x)),
                            pano_gain_uv(lutV, pano_yuv_v_at(frow, x)));
                        for (x++; x < w; x++)
                        {
                            yv = pano_gain_y(lutY,
                                              pano_yuv_y_at(frow, x));
                            pano_store_y(drow, xo + x, yv);
                        }
                    }
                }

                pano_cover_row_set_range(crow, xo, xo + w - 1);
            }
            else
            {
                int inv = P2_ALPHA_SCALE - al;

                for (int x = 0; x < w; x++)
                {
                    int dx = xo + x;
                    int sy = pano_gain_y(lutY, pano_yuv_y_at(frow, x));

                    if (!pano_cover_row_get(crow, dx))
                    {
                        pano_store_y(drow, dx, sy);
                        if ((dx & 3) == 0 || x == 0)
                        {
                            pano_store_uv(drow, dx,
                                pano_gain_uv(lutU,
                                             pano_yuv_u_at(frow, x)),
                                pano_gain_uv(lutV,
                                             pano_yuv_v_at(frow, x)));
                        }
                        pano_cover_row_set(crow, dx);
                    }
                    else
                    {
                        uint8_t* dp = drow + (size_t)(dx >> 2) * 6;
                        int yi = pano_yuv_y_index(dx);

                        dp[yi] = (uint8_t)((dp[yi] * inv + sy * al +
                                            P2_ALPHA_ROUND) >>
                                            P2_ALPHA_SHIFT);

                        if ((dx & 3) == 0 || x == 0)
                        {
                            int su = pano_gain_uv(lutU,
                                                  pano_yuv_u_at(frow, x));
                            int sv = pano_gain_uv(lutV,
                                                  pano_yuv_v_at(frow, x));
                            int cu = (int8_t)dp[0];
                            int cv = (int8_t)dp[2];
                            int nu = (cu * inv + su * al +
                                      P2_ALPHA_ROUND) >> P2_ALPHA_SHIFT;
                            int nv = (cv * inv + sv * al +
                                      P2_ALPHA_ROUND) >> P2_ALPHA_SHIFT;

                            if (nu < -128) nu = -128;
                            if (nu > 127) nu = 127;
                            if (nv < -128) nv = -128;
                            if (nv > 127) nv = 127;
                            dp[0] = (uint8_t)(int8_t)nu;
                            dp[2] = (uint8_t)(int8_t)nv;
                        }
                    }
                }
            }
        }
    }

    /* Pad to the 4-column width the hardware encoder reads. */
    int w4 = (out_w + 3) & ~3;
    if (w4 != out_w)
    {
        int last = out_w - 1;
        int li = pano_yuv_y_index(last);

        for (int y = 0; y < out_h; y++)
        {
            uint8_t* row = rgb + (size_t)y * stride;
            uint8_t* g = row + (size_t)(last >> 2) * 6;
            int yv = g[li];

            for (int x = out_w; x < w4; x++)
                g[pano_yuv_y_index(x)] = (uint8_t)yv;
        }
    }

    uint32_t comp_ms = get_ms_clock_value() - tc0;

    if (crop_mode == P2_CROP_AUTO)
        pano_logf("vertical: crop not applied");

    pano_logf("phases plan=%dms compose=%dms crop=skipped",
              (int)plan_ms, (int)comp_ms);
    pano_log_flush();

    r = 0;

done_v:
    clean_d_cache();
    free(err);
    free(alpha);
    tmp_free(cover);

    if (r)
    {
        pano_rgb_free(rgb);
        return r;
    }

    out->rgb = rgb;
    out->w = out_w;
    out->h = out_h;
    out->stride = stride;
    out->fmt = P2_FMT_YUV12;
    out->top = 0;

    geom->model = P2_MODEL_TRANSLATION;
    geom->frames = count;
    geom->dx = X[count - 1];
    geom->dy = Y[count - 1];
    geom->theta_mdeg = 0;
    geom->seam_x = last_seam;
    geom->match_pct = (min_match == 100) ? 0 : min_match;
    geom->vertical = 1;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* public                                                                    */
/* ------------------------------------------------------------------------- */

int pano_stitch(const pano_image_t* frames, int count,
                 int model, int overlap_percent, int refine,
                 int focal_mm, int sensor_um, int seam_mode, int crop_mode,
                 int vertical, pano_image_t* out, pano_geom_t* geom)
{
    if (!frames || !out || !geom || count < P2_MIN_FRAMES ||
        count > P2_MAX_FRAMES)
        return P2_ERR_ARG;

    int w = frames[0].w;
    int h = frames[0].h;

    if (!frames[0].rgb || w <= 0 || h <= 0)
        return P2_ERR_SIZE;

    for (int i = 1; i < count; i++)
    {
        if (!frames[i].rgb || frames[i].w != w || frames[i].h != h)
            return P2_ERR_SIZE_MISMATCH;
    }

    if (overlap_percent < 5) overlap_percent = 5;
    if (overlap_percent > 95) overlap_percent = 95;

    if (vertical)
        return pano_stitch_vertical(frames, count, overlap_percent, refine,
                                     seam_mode, crop_mode, out, geom);

    pano_pair_t pair[P2_MAX_FRAMES];
    int X[P2_MAX_FRAMES];
    int Y[P2_MAX_FRAMES];
    float Theta[P2_MAX_FRAMES];

    memset(pair, 0, sizeof(pair));
    memset(X, 0, sizeof(X));
    memset(Y, 0, sizeof(Y));
    memset(Theta, 0, sizeof(Theta));

    int min_match = 100;
    uint32_t tp0 = get_ms_clock_value();
    int r = pano_align_plan(frames, count, model, overlap_percent, refine,
                             focal_mm, sensor_um,
                             model == P2_MODEL_TRANSLATION
                                 ? pano_plane : P2_PLANE_FOREGROUND,
                             0, pair, &min_match);
    uint32_t plan_ms = get_ms_clock_value() - tp0;
    pano_log_flush();
    if (r)
        return r;

    for (int i = 1; i < count; i++)
    {
        X[i] = X[i - 1] + pair[i - 1].dx;
        Y[i] = Y[i - 1] + pair[i - 1].dy;
        Theta[i] = Theta[i - 1] + pair[i - 1].theta;
    }

    int minY = 0, maxY = 0;
    for (int i = 0; i < count; i++)
    {
        if (Y[i] < minY) minY = Y[i];
        if (Y[i] > maxY) maxY = Y[i];
    }

    int out_w;
    int out_h = h + maxY - minY;
    int out_top = 0;
    int tr_top = 0;
    int tr_bottom = out_h - 1;
    int tr_have = 0;
    float f_px = 0.0f;
    float phi_half = 0.0f;
    float phi_center = 0.0f;
    float out_cx = 0.0f;
    float out_cy = 0.0f;
    int out_cy_i = 0;
    int cy = (h - 1) / 2;

    if (model == P2_MODEL_CYLINDRICAL)
    {
        if (focal_mm <= 0 || focal_mm > P2_FOCAL_MAX_MM)
            return P2_ERR_NO_FOCAL;
        if (sensor_um <= 0) sensor_um = 22300;

        f_px = (float)focal_mm * (float)w * 1000.0f / (float)sensor_um;
        if (f_px < 1.0f)
            return P2_ERR_NO_FOCAL;

        phi_half = atanf(((float)w * 0.5f) / f_px);
        float theta_total = Theta[count - 1];
        float phi_min = -phi_half;
        float phi_max = theta_total + phi_half;

        phi_center = 0.5f * (phi_min + phi_max);
        out_w = (int)ceilf((phi_max - phi_min) * f_px) + 2;
        out_cx = ((float)out_w - 1.0f) * 0.5f;
        out_cy = ((float)(h - 1) * 0.5f) + (float)maxY;
        out_cy_i = (int)(out_cy + 0.5f);
    }
    else
    {
        out_w = X[count - 1] + w;
    }

    if (out_w <= 0 || out_h <= 0 ||
        out_w > P2_MAX_CANVAS_DIM || out_h > P2_MAX_CANVAS_DIM)
        return P2_ERR_CANVAS;

    /* Keep every pano buffer in the shoot pool.  A canvas that reaches the
     * srm allocator is the case that produced the memcheck ID error/leak, and
     * the frames + canvas + coverage set must fit the shoot budget. */
    int stride = (int)yuv12_stride(out_w);
    long canvas_bytes = (long)stride * out_h;
    if (canvas_bytes + 1024 >= P2_SRM_MIN_ALLOC_BYTES)
    {
        pano_logf("canvas %dx%d %dMB reaches srm; use a lower scale",
                   out_w, out_h, (int)(canvas_bytes >> 20));
        return P2_ERR_NO_MEMORY;
    }

    long frames_bytes = (long)count * frames[0].stride * h;
    long cover_bytes = (long)((out_w + 7) / 8) * out_h;
    long need = frames_bytes + canvas_bytes + cover_bytes +
                P2_MEM_MARGIN_BYTES + P2_MODULE_HEADROOM_BYTES;
    if (need > P2_SHOOT_BUDGET_BYTES)
    {
        pano_logf("stitch needs %dMB, budget %dMB; use a lower scale",
                   (int)(need >> 20),
                   (int)(P2_SHOOT_BUDGET_BYTES >> 20));
        return P2_ERR_NO_MEMORY;
    }

    uint8_t* rgb = 0;
    uint8_t* cover = 0;
    int cover_stride = 0;
    r = pano_canvas_alloc(out_w, out_h, &rgb, &stride, &cover,
                           &cover_stride);
    if (r)
        return r;

    /* The 450D shoot suites have been seen to hand back a canvas that
     * overlaps a live frame (same suite reused after the rotation temporary
     * was freed).  Never composite into a buffer that shares bytes with a
     * source frame; retry at a lower scale instead. */
    for (int k = 0; k < count; k++)
    {
        if (pano_ranges_overlap(rgb, canvas_bytes,
                                 frames[k].rgb,
                                 (size_t)frames[k].stride * h))
        {
            pano_logf("canvas overlaps frame %d: canvas=%x frame=%x",
                       k + 1, (unsigned)(uintptr_t)rgb,
                       (unsigned)(uintptr_t)frames[k].rgb);
            clean_d_cache();
            tmp_free(cover);
            pano_rgb_free(rgb);
            return P2_ERR_NO_MEMORY;
        }
    }

    if (model == P2_MODEL_TRANSLATION)
    {
        /* Common vertical range of the frame rectangles.  Zeroing only the
         * two fringes is a superset of the uncovered area, so Crop=Off stays
         * black while the full uncached canvas is never cleared. */
        for (int x = 0; x < out_w; x++)
        {
            int first = out_h;
            int last = -1;

            for (int k = 0; k < count; k++)
            {
                if (x < X[k] || x >= X[k] + w)
                    continue;

                int yo = Y[k] - minY;
                if (yo < first) first = yo;
                if (yo + h - 1 > last) last = yo + h - 1;
            }

            if (last >= first)
            {
                if (!tr_have)
                {
                    tr_top = first;
                    tr_bottom = last;
                    tr_have = 1;
                }
                else
                {
                    if (first > tr_top) tr_top = first;
                    if (last < tr_bottom) tr_bottom = last;
                }
            }
        }

        if (!tr_have)
        {
            memset(rgb, 0, (size_t)stride * out_h);
        }
        else
        {
            if (tr_top > 0)
                memset(rgb, 0, (size_t)tr_top * stride);
            if (tr_bottom + 1 < out_h)
                memset(rgb + (size_t)(tr_bottom + 1) * stride, 0,
                       (size_t)(out_h - tr_bottom - 1) * stride);
        }
    }
    else
    {
        /* Cylindrical corners: clear the whole canvas. */
        memset(rgb, 0, (size_t)stride * out_h);
    }

    uint16_t* alpha = tmp_malloc((size_t)out_w * sizeof(uint16_t));
    uint16_t* err = tmp_malloc((size_t)out_w * sizeof(uint16_t));
    int32_t* sxq = 0;
    int32_t* invc = 0;

    if (!alpha || !err)
    {
        clean_d_cache();
        if (alpha) free(alpha);
        if (err) free(err);
        tmp_free(cover);
        pano_rgb_free(rgb);
        return P2_ERR_NO_MEMORY;
    }

    if (model == P2_MODEL_CYLINDRICAL)
    {
        sxq = tmp_malloc((size_t)out_w * sizeof(int32_t));
        invc = tmp_malloc((size_t)out_w * sizeof(int32_t));
        if (!sxq || !invc)
        {
            clean_d_cache();
            if (sxq) free(sxq);
            if (invc) free(invc);
            free(alpha);
            free(err);
            tmp_free(cover);
            pano_rgb_free(rgb);
            return P2_ERR_NO_MEMORY;
        }
    }

    memset(alpha, 0, (size_t)out_w * sizeof(uint16_t));
    memset(err, 0, (size_t)out_w * sizeof(uint16_t));

    int last_seam = 0;

    uint32_t tc0 = get_ms_clock_value();
    for (int k = 0; k < count; k++)
    {
        int frame_left;
        int frame_right;

        if (model == P2_MODEL_CYLINDRICAL)
        {
            frame_left = (int)ceilf(out_cx +
                ((Theta[k] - phi_half) - phi_center) * f_px);
            frame_right = (int)floorf(out_cx +
                ((Theta[k] + phi_half) - phi_center) * f_px);
        }
        else
        {
            frame_left = X[k];
            frame_right = X[k] + w - 1;
        }

        if (frame_left < 0) frame_left = 0;
        if (frame_right >= out_w) frame_right = out_w - 1;
        if (frame_left > frame_right)
        {
            r = P2_ERR_NO_OVERLAP;
            goto done;
        }

        if (model == P2_MODEL_CYLINDRICAL)
        {
            for (int x = frame_left; x <= frame_right; x++)
            {
                float phi = phi_center +
                    ((float)x - out_cx) / f_px;
                float p = phi - Theta[k];
                float c = cosf(p);
                float inv = c > (1.0f / P2_INV_COS_MAX) ?
                            1.0f / c : P2_INV_COS_MAX;

                float sx = ((float)(w - 1) * 0.5f) + f_px * tanf(p);
                float q = sx * (float)P2_FIXED_ONE;
                if (q > 2000000000.0f) q = 2000000000.0f;
                if (q < -2000000000.0f) q = -2000000000.0f;

                sxq[x] = (int32_t)q;
                invc[x] = (int32_t)(inv * 256.0f);
            }
        }

        int gy = 256, gu = 256, gv = 256;
        int yoff = 0;

        if (model == P2_MODEL_TRANSLATION)
            yoff = Y[k] - minY;

        if (k > 0)
        {
            int ov_l;
            int ov_r;

            if (model == P2_MODEL_CYLINDRICAL)
            {
                ov_l = frame_left;
                ov_r = (int)floorf(out_cx +
                    ((Theta[k - 1] + phi_half) - phi_center) * f_px);
            }
            else
            {
                ov_l = X[k];
                ov_r = X[k - 1] + w - 1;
            }

            if (ov_l < 0) ov_l = 0;
            if (ov_r >= out_w) ov_r = out_w - 1;

            if (ov_l > ov_r)
            {
                r = P2_ERR_NO_OVERLAP;
                goto done;
            }

            long long sy_sum = 0, su_sum = 0, sv_sum = 0;
            long long cy_sum = 0, cu_sum = 0, cv_sum = 0;
            int samples = 0;

            for (int x = ov_l; x <= ov_r; x += 4)
            {
                for (int y = 0; y < out_h; y += 4)
                {
                    if (!pano_cover_get(cover, cover_stride, x, y))
                        continue;

                    int fx, fy;

                    if (model == P2_MODEL_CYLINDRICAL)
                    {
                        int yc = y - out_cy_i;
                        fx = sxq[x] >> 16;
                        fy = cy + ((yc * invc[x]) >> 8) + Y[k];
                    }
                    else
                    {
                        fx = x - X[k];
                        fy = y - yoff;
                    }

                    if (fx < 0 || fx >= w || fy < 0 || fy >= h)
                        continue;

                    const uint8_t* frow = pano_yuv_row(&frames[k], fy);
                    const uint8_t* crow = rgb + (size_t)y * stride;

                    sy_sum += pano_yuv_y_at(frow, fx);
                    su_sum += pano_yuv_u_at(frow, fx);
                    sv_sum += pano_yuv_v_at(frow, fx);
                    cy_sum += pano_yuv_y_at(crow, x);
                    cu_sum += pano_yuv_u_at(crow, x);
                    cv_sum += pano_yuv_v_at(crow, x);
                    samples++;
                }
            }

            if (samples > 16)
            {
                int fy_mean = (int)(sy_sum / samples);
                int fu_mean = (int)(su_sum / samples);
                int fv_mean = (int)(sv_sum / samples);
                int my_mean = (int)(cy_sum / samples);
                int mu_mean = (int)(cu_sum / samples);
                int mv_mean = (int)(cv_sum / samples);

                if (fy_mean > 0) gy = (my_mean * 256) / fy_mean;

                if (fu_mean > 8 || fu_mean < -8)
                    if ((fu_mean > 0) == (mu_mean > 0))
                        gu = (mu_mean * 256) / fu_mean;
                if (fv_mean > 8 || fv_mean < -8)
                    if ((fv_mean > 0) == (mv_mean > 0))
                        gv = (mv_mean * 256) / fv_mean;

                if (gy < P2_GAIN_MIN_Q8) gy = P2_GAIN_MIN_Q8;
                if (gy > P2_GAIN_MAX_Q8) gy = P2_GAIN_MAX_Q8;
                if (gu < P2_GAIN_MIN_Q8) gu = P2_GAIN_MIN_Q8;
                if (gu > P2_GAIN_MAX_Q8) gu = P2_GAIN_MAX_Q8;
                if (gv < P2_GAIN_MIN_Q8) gv = P2_GAIN_MIN_Q8;
                if (gv > P2_GAIN_MAX_Q8) gv = P2_GAIN_MAX_Q8;
            }

            pano_logf("frame %d gain Y=%d U=%d V=%d overlap=%d..%d",
                       k + 1, gy, gu, gv, ov_l, ov_r);
            pano_log_flush();

            if (seam_mode == P2_SEAM_AUTO)
            {
                for (int x = ov_l; x <= ov_r; x++)
                {
                    uint32_t sum = 0;
                    int count2 = 0;

                    for (int y = 0; y < out_h; y += 4)
                    {
                        if (!pano_cover_get(cover, cover_stride, x, y))
                            continue;

                        int fx, fy;

                        if (model == P2_MODEL_CYLINDRICAL)
                        {
                            int yc = y - out_cy_i;
                            fx = sxq[x] >> 16;
                            fy = cy + ((yc * invc[x]) >> 8) + Y[k];
                        }
                        else
                        {
                            fx = x - X[k];
                            fy = y - yoff;
                        }

                        if (fx < 0 || fx >= w || fy < 0 || fy >= h)
                            continue;

                        const uint8_t* frow = pano_yuv_row(&frames[k], fy);
                        const uint8_t* crow = rgb + (size_t)y * stride;

                        int d = pano_yuv_y_at(crow, x) -
                                pano_yuv_y_at(frow, fx);
                        if (d < 0) d = -d;
                        sum += (uint32_t)d;
                        count2++;
                    }

                    err[x] = count2 ? (uint16_t)(sum / (uint32_t)count2)
                                    : 0xFFFF;
                }

                int seam = pano_choose_seam(err, ov_l, ov_r);
                pano_fill_seam_alpha(alpha, out_w, ov_l, ov_r,
                                      P2_SEAM_AUTO, seam);
                last_seam = seam;
            }
            else
            {
                pano_fill_seam_alpha(alpha, out_w, ov_l, ov_r,
                                      P2_SEAM_FULL, 0);
            }
        }

        if (model == P2_MODEL_TRANSLATION)
        {
            /* alpha is monotonic for translation: 0, a narrow feather, then
             * 256.  Split each row into skip / feather / direct-copy runs so
             * the common case never reads the canvas and can use memcpy. */
            int skip_end = frame_left;
            int copy_start = frame_left;

            if (k > 0)
            {
                int x = frame_left;
                while (x <= frame_right && alpha[x] == 0) x++;
                skip_end = x;

                x = frame_left;
                while (x <= frame_right && alpha[x] < P2_ALPHA_SCALE) x++;
                copy_start = x;
            }

            uint8_t lY[256], lU[256], lV[256];
            const uint8_t* lutY = 0;
            const uint8_t* lutU = 0;
            const uint8_t* lutV = 0;

            if (gy != 256 || gu != 256 || gv != 256)
            {
                if (gy != 256)
                {
                    pano_build_gain_lut(lY, gy, 0, 255, 0);
                    lutY = lY;
                }
                if (gu != 256)
                {
                    pano_build_gain_lut(lU, gu, -128, 127, 1);
                    lutU = lU;
                }
                if (gv != 256)
                {
                    pano_build_gain_lut(lV, gv, -128, 127, 1);
                    lutV = lV;
                }
            }

            int fbase = X[k];

            for (int y = 0; y < out_h; y++)
            {
                if ((y & P2_SHUTDOWN_CHECK_MASK) == 0 && pano_shutdown)
                {
                    r = P2_ERR_CANCELLED;
                    goto done;
                }

                int fy = y - yoff;
                if (fy < 0 || fy >= h)
                    continue;

                const uint8_t* frow = pano_yuv_row(&frames[k], fy);
                uint8_t* drow = rgb + (size_t)y * stride;
                uint8_t* crow = cover + (size_t)y * cover_stride;

                /* 1. alpha == 0: only fill pixels the earlier frames did not
                 *    cover (the vertical fringe), never repaint blended
                 *    pixels. */
                int a0_end = skip_end;
                if (a0_end > frame_right + 1) a0_end = frame_right + 1;

                for (int x = frame_left; x < a0_end; x++)
                {
                    if (pano_cover_row_get(crow, x))
                        continue;

                    int fx = x - fbase;
                    int yv = pano_gain_y(lutY, pano_yuv_y_at(frow, fx));
                    pano_store_y(drow, x, yv);
                    if ((x & 3) == 0 || x == frame_left)
                    {
                        pano_store_uv(drow, x,
                            pano_gain_uv(lutU, pano_yuv_u_at(frow, fx)),
                            pano_gain_uv(lutV, pano_yuv_v_at(frow, fx)));
                    }
                    pano_cover_row_set(crow, x);
                }

                /* 2. Narrow feather. */
                int b0 = skip_end > frame_left ? skip_end : frame_left;
                int b1 = copy_start <= frame_right ? copy_start - 1
                                                   : frame_right;

                for (int x = b0; x <= b1; x++)
                {
                    int al = alpha[x];
                    if (al <= 0)
                        continue;

                    int fx = x - fbase;
                    int sy = pano_gain_y(lutY, pano_yuv_y_at(frow, fx));
                    uint8_t* dp = drow + (size_t)(x >> 2) * 6;

                    if (!pano_cover_row_get(crow, x) ||
                        al >= P2_ALPHA_SCALE)
                    {
                        dp[pano_yuv_y_index(x)] = (uint8_t)sy;
                        if ((x & 3) == 0 || x == frame_left)
                        {
                            pano_store_uv(drow, x,
                                pano_gain_uv(lutU, pano_yuv_u_at(frow, fx)),
                                pano_gain_uv(lutV, pano_yuv_v_at(frow, fx)));
                        }
                        pano_cover_row_set(crow, x);
                    }
                    else
                    {
                        int inv = P2_ALPHA_SCALE - al;
                        int yi = pano_yuv_y_index(x);

                        dp[yi] = (uint8_t)((dp[yi] * inv + sy * al +
                                            P2_ALPHA_ROUND) >>
                                            P2_ALPHA_SHIFT);
                        if ((x & 3) == 0 || x == frame_left)
                        {
                            int su = pano_gain_uv(lutU,
                                pano_yuv_u_at(frow, fx));
                            int sv = pano_gain_uv(lutV,
                                pano_yuv_v_at(frow, fx));
                            int cu = (int8_t)dp[0];
                            int cv = (int8_t)dp[2];
                            int nu = (cu * inv + su * al +
                                      P2_ALPHA_ROUND) >> P2_ALPHA_SHIFT;
                            int nv = (cv * inv + sv * al +
                                      P2_ALPHA_ROUND) >> P2_ALPHA_SHIFT;

                            if (nu < -128) nu = -128;
                            if (nu > 127) nu = 127;
                            if (nv < -128) nv = -128;
                            if (nv > 127) nv = 127;
                            dp[0] = (uint8_t)(int8_t)nu;
                            dp[2] = (uint8_t)(int8_t)nv;
                        }
                    }
                }

                /* 3. alpha == 256: copy the frame, with memcpy when the
                 *    source and canvas 4-pixel groups line up. */
                int c0 = copy_start > frame_left ? copy_start : frame_left;

                if (c0 <= frame_right)
                {
                    if (!lutY && !lutU && !lutV && ((fbase & 3) == 0))
                    {
                        int x = c0;
                        int end = frame_right;

                        while (x <= end && (x & 3))
                        {
                            int fx = x - fbase;
                            pano_store_y(drow, x,
                                          pano_yuv_y_at(frow, fx));
                            if ((x & 3) == 0 || x == frame_left)
                            {
                                pano_store_uv(drow, x,
                                    pano_yuv_u_at(frow, fx),
                                    pano_yuv_v_at(frow, fx));
                            }
                            x++;
                        }

                        int groups = (end - x + 1) / 4;
                        if (groups > 0)
                        {
                            int fx = x - fbase;
                            pano_copy_groups(frow + (size_t)(fx >> 2) * 6,
                                             drow + (size_t)(x >> 2) * 6,
                                             groups);
                            x += groups * 4;
                        }

                        while (x <= end)
                        {
                            int fx = x - fbase;
                            pano_store_y(drow, x,
                                          pano_yuv_y_at(frow, fx));
                            if ((x & 3) == 0 || x == frame_left)
                            {
                                pano_store_uv(drow, x,
                                    pano_yuv_u_at(frow, fx),
                                    pano_yuv_v_at(frow, fx));
                            }
                            x++;
                        }
                    }
                    else
                    {
                        int x = c0;
                        int end = frame_right;

                        while (x <= end && (x & 3))
                        {
                            int fx = x - fbase;
                            int yv = pano_gain_y(lutY,
                                pano_yuv_y_at(frow, fx));
                            pano_store_y(drow, x, yv);
                            if (x == frame_left)
                            {
                                pano_store_uv(drow, x,
                                    pano_gain_uv(lutU,
                                        pano_yuv_u_at(frow, fx)),
                                    pano_gain_uv(lutV,
                                        pano_yuv_v_at(frow, fx)));
                            }
                            x++;
                        }

                        for (; x + 3 <= end; x += 4)
                        {
                            int fx = x - fbase;
                            int y0 = pano_gain_y(lutY,
                                pano_yuv_y_at(frow, fx + 0));
                            int y1 = pano_gain_y(lutY,
                                pano_yuv_y_at(frow, fx + 1));
                            int y2 = pano_gain_y(lutY,
                                pano_yuv_y_at(frow, fx + 2));
                            int y3 = pano_gain_y(lutY,
                                pano_yuv_y_at(frow, fx + 3));
                            int u = pano_gain_uv(lutU,
                                pano_yuv_u_at(frow, fx));
                            int v = pano_gain_uv(lutV,
                                pano_yuv_v_at(frow, fx));

                            pano_store_group(drow, x, y0, y1, y2, y3, u, v);
                        }

                        while (x <= end)
                        {
                            int fx = x - fbase;
                            int yv = pano_gain_y(lutY,
                                pano_yuv_y_at(frow, fx));
                            pano_store_y(drow, x, yv);
                            if ((x & 3) == 0 || x == frame_left)
                            {
                                pano_store_uv(drow, x,
                                    pano_gain_uv(lutU,
                                        pano_yuv_u_at(frow, fx)),
                                    pano_gain_uv(lutV,
                                        pano_yuv_v_at(frow, fx)));
                            }
                            x++;
                        }
                    }

                    pano_cover_row_set_range(crow, c0, frame_right);
                }
            }
        }
        else
        {
            for (int y = 0; y < out_h; y++)
            {
                if ((y & P2_SHUTDOWN_CHECK_MASK) == 0 && pano_shutdown)
                {
                    r = P2_ERR_CANCELLED;
                    goto done;
                }

                int fy;

                if (model == P2_MODEL_TRANSLATION)
                {
                    fy = y - yoff;
                    if (fy < 0 || fy >= h)
                        continue;
                }
                else
                {
                    fy = 0;
                }

                uint8_t* crow = cover + (size_t)y * cover_stride;

                for (int x = frame_left; x <= frame_right; x++)
                {
                    int fx;

                    if (model == P2_MODEL_CYLINDRICAL)
                    {
                        int yc = y - out_cy_i;
                        fx = sxq[x] >> 16;
                        fy = cy + ((yc * invc[x]) >> 8) + Y[k];
                    }
                    else
                    {
                        fx = x - X[k];
                    }

                    if (fx < 0 || fx >= w || fy < 0 || fy >= h)
                        continue;

                    const uint8_t* frow = pano_yuv_row(&frames[k], fy);
                    int sy = pano_yuv_y_at(frow, fx);
                    int su = pano_yuv_u_at(frow, fx);
                    int sv = pano_yuv_v_at(frow, fx);

                    sy = pano_gain_component(sy, gy, 0, 255);
                    su = pano_gain_component(su, gu, -128, 127);
                    sv = pano_gain_component(sv, gv, -128, 127);

                    uint8_t* dp = rgb + (size_t)y * stride +
                                  (size_t)(x >> 2) * 6;
                    int yi = pano_yuv_y_index(x);

                    if (!pano_cover_row_get(crow, x) ||
                        k == 0 || alpha[x] >= 256)
                    {
                        dp[yi] = (uint8_t)sy;
                        if ((x & 3) == 0 || x == frame_left)
                        {
                            dp[0] = (uint8_t)(int8_t)su;
                            dp[2] = (uint8_t)(int8_t)sv;
                        }
                        pano_cover_row_set(crow, x);
                    }
                    else if (alpha[x] > 0)
                    {
                        int al = alpha[x];
                        int inv = P2_ALPHA_SCALE - al;

                        dp[yi] = (uint8_t)((dp[yi] * inv + sy * al +
                                            P2_ALPHA_ROUND) >> P2_ALPHA_SHIFT);
                        if ((x & 3) == 0 || x == frame_left)
                        {
                            int cu = (int8_t)dp[0];
                            int cv = (int8_t)dp[2];
                            int nu = (cu * inv + su * al +
                                      P2_ALPHA_ROUND) >> P2_ALPHA_SHIFT;
                            int nv = (cv * inv + sv * al +
                                      P2_ALPHA_ROUND) >> P2_ALPHA_SHIFT;
                            if (nu < -128) nu = -128;
                            if (nu > 127) nu = 127;
                            if (nv < -128) nv = -128;
                            if (nv > 127) nv = 127;
                            dp[0] = (uint8_t)(int8_t)nu;
                            dp[2] = (uint8_t)(int8_t)nv;
                        }
                    }
                }
            }
        }
    }

    /* The hardware encoder reads width rounded up to 4.  Fill the padding
     * columns with the last real pixel so the output JPEG has no black edge. */
    int w4 = (out_w + 3) & ~3;
    if (w4 != out_w)
    {
        int last = out_w - 1;
        int li = pano_yuv_y_index(last);
        for (int y = 0; y < out_h; y++)
        {
            uint8_t* row = rgb + (size_t)y * stride;
            uint8_t* g = row + (size_t)(last >> 2) * 6;
            int yv = g[li];
            for (int x = out_w; x < w4; x++)
            {
                g[pano_yuv_y_index(x)] = (uint8_t)yv;
            }
        }
    }

    uint32_t comp_ms = get_ms_clock_value() - tc0;

    /* Cylindrical (or shifted translation) black corners: crop to the
     * largest common vertical range. */
    uint32_t tcr0 = get_ms_clock_value();
    if (crop_mode == P2_CROP_AUTO)
    {
        int top = 0;
        int bottom = out_h - 1;
        int have = 0;

        if (model == P2_MODEL_TRANSLATION)
        {
            top = tr_top;
            bottom = tr_bottom;
            have = tr_have;
        }
        else
        {
            /* Row-major scan: the old column-major loop missed the D-cache
             * on every pixel and then memmove()d the whole canvas. */
            int32_t* firsts = sxq;
            int32_t* lasts = invc;

            for (int x = 0; x < out_w; x++)
            {
                firsts[x] = -1;
                lasts[x] = -1;
            }

            for (int y = 0; y < out_h; y++)
            {
                const uint8_t* cr = cover + (size_t)y * cover_stride;

                for (int x = 0; x < out_w; x++)
                {
                    if (!pano_cover_row_get(cr, x))
                        continue;
                    if (firsts[x] < 0) firsts[x] = y;
                    lasts[x] = y;
                }
            }

            for (int x = 0; x < out_w; x++)
            {
                int first = firsts[x];
                int last = lasts[x];

                if (first < 0)
                    continue;

                if (!have)
                {
                    top = first;
                    bottom = last;
                    have = 1;
                }
                else
                {
                    if (first > top) top = first;
                    if (last < bottom) bottom = last;
                }
            }
        }

        /* The ROM encoder wants a 32-byte-aligned YUV pointer.  The canvas
         * base is 64-byte aligned, so pick the first cropped row that makes
         * top * stride a multiple of 32.  This trims up to 31 extra rows
         * instead of copying the whole canvas. */
        int g = stride & 31;
        int b = 32;
        while (g)
        {
            int t = b % g;
            b = g;
            g = t;
        }
        int step = 32 / b;
        int add = (-top) & (step - 1);
        if (add && top + add <= bottom)
            top += add;

        int crop_h = bottom - top + 1;

        if (have && top <= bottom && crop_h >= P2_CROP_MIN_HEIGHT &&
            crop_h < out_h)
        {
            out_top = top;
            out_h = crop_h;
            pano_logf("crop %d rows (%d -> %d)", top, out_top + out_h, out_h);
        }
    }
    uint32_t crop_ms = get_ms_clock_value() - tcr0;

    pano_logf("phases plan=%dms compose=%dms crop=%dms",
              (int)plan_ms, (int)comp_ms, (int)crop_ms);
    pano_log_flush();

    r = 0;

done:
    clean_d_cache();
    free(invc);
    free(sxq);
    free(err);
    free(alpha);
    tmp_free(cover);

    if (r)
    {
        pano_rgb_free(rgb);
        return r;
    }

    out->rgb = rgb;
    out->w = out_w;
    out->h = out_h;
    out->stride = stride;
    out->fmt = P2_FMT_YUV12;
    out->top = out_top;

    geom->model = model;
    geom->frames = count;
    geom->dx = (model == P2_MODEL_TRANSLATION) ? X[count - 1] : 0;
    geom->dy = Y[count - 1];
    geom->theta_mdeg = (model == P2_MODEL_CYLINDRICAL)
                     ? (int)(Theta[count - 1] * 180000.0f / P2_PI + 0.5f)
                     : 0;
    geom->seam_x = last_seam;
    geom->match_pct = (min_match == 100) ? 0 : min_match;
    geom->vertical = 0;
    return 0;
}


/* ------------------------------------------------------------------------- */
/* output                                                                    */
/* ------------------------------------------------------------------------- */

static void pano_jpeg_warn(const char* msg)
{
    if (msg)
        pano_set_warning(MENU_WARN_ADVICE, "%s", msg);
}

int pano_write_jpeg(const char* path, pano_image_t* img)
{
    if (!path || !img || !img->rgb || img->w <= 0 || img->h <= 0)
        return 0;

    if (img->fmt != P2_FMT_YUV12)
        return 0;

#ifdef FEATURE_ROM_JPEG_ENCODER
    int w4 = (img->w + 3) & ~3;

    /* Separate output buffer: the frames are already freed by now, and the
     * packed YUV canvas is half the old RGB size. */
    uint8_t* jpg = pano_rgb_alloc(P2_JPEG_TAIL_BYTES, "jpeg");
    if (!jpg)
    {
        pano_jpeg_warn("No memory for JPEG output.");
        return 0;
    }

    uint32_t size = 0;
    int r = JPEG_ROM_EUNSAFE;

    const uint8_t* yuv = img->rgb + (size_t)img->top * img->stride;

    for (int i = 0; i < 30 && r == JPEG_ROM_EUNSAFE; i++)
    {
        r = jpeg_rom_encode_yuv(yuv, w4, img->h, jpg,
                                P2_JPEG_TAIL_BYTES, &size);
        if (r == JPEG_ROM_EUNSAFE)
            msleep(100);
    }

    if (r != JPEG_ROM_OK || size == 0)
    {
        pano_logf("jpeg: encode failed %d", r);
        pano_rgb_free(jpg);
        pano_jpeg_warn("JPEG encode failed.");
        return 0;
    }

    FILE* f = FIO_CreateFile(path);
    if (!f)
    {
        pano_rgb_free(jpg);
        return 0;
    }

    int ok = (FIO_WriteFile(f, jpg, (int)size) == (int)size);
    FIO_CloseFile(f);

    if (!ok)
        FIO_RemoveFile(path);
    else
        pano_logf("jpeg: %s %d bytes %dx%d", path, (int)size, w4, img->h);

    pano_rgb_free(jpg);
    return ok;
#else
    return 0;
#endif
}

static void pano_put16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void pano_put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

int pano_write_bmp(const char* path, const pano_image_t* img)
{
    if (!path || !img || !img->rgb || img->w <= 0 || img->h <= 0)
        return 0;

    int w = img->w;
    int h = img->h;
    int row_size = (w * 3 + 3) & ~3;
    if (row_size <= 0)
        return 0;

    uint32_t image_size = (uint32_t)row_size * h;
    uint32_t file_size = 54 + image_size;

    uint8_t* hdr = fio_malloc(54 + 512);
    uint8_t* row = fio_malloc((size_t)row_size + 512);
    if (!hdr || !row)
    {
        if (hdr) fio_free(hdr);
        if (row) fio_free(row);
        return 0;
    }

    memset(hdr, 0, 54);
    hdr[0] = 'B';
    hdr[1] = 'M';
    pano_put32(hdr + 2, file_size);
    pano_put32(hdr + 10, 54);
    pano_put32(hdr + 14, 40);
    pano_put32(hdr + 18, (uint32_t)w);
    pano_put32(hdr + 22, (uint32_t)h);
    pano_put16(hdr + 26, 1);
    pano_put16(hdr + 28, 24);
    pano_put32(hdr + 34, image_size);
    pano_put32(hdr + 38, 2835);
    pano_put32(hdr + 42, 2835);

    FILE* f = FIO_CreateFile(path);
    if (!f)
    {
        fio_free(hdr);
        fio_free(row);
        return 0;
    }

    int ok = (FIO_WriteFile(f, hdr, 54) == 54);

    for (int y = h - 1; ok && y >= 0; y--)
    {
        if (pano_shutdown)
        {
            ok = 0;
            break;
        }

        memset(row, 0, row_size);

        if (img->fmt == P2_FMT_YUV12)
        {
            yuv12_row_to_rgb(img->rgb +
                             (size_t)(img->top + y) * img->stride, row, w);
            for (int x = 0; x < w; x++)
            {
                uint8_t t = row[x * 3 + 0];
                row[x * 3 + 0] = row[x * 3 + 2];
                row[x * 3 + 2] = t;
            }
        }
        else
        {
            const uint8_t* src = img->rgb + (size_t)y * w * 3;
            for (int x = 0; x < w; x++)
            {
                row[x * 3 + 0] = src[x * 3 + 2];
                row[x * 3 + 1] = src[x * 3 + 1];
                row[x * 3 + 2] = src[x * 3 + 0];
            }
        }

        ok = (FIO_WriteFile(f, row, row_size) == row_size);
    }

    FIO_CloseFile(f);
    fio_free(hdr);
    fio_free(row);

    if (!ok)
    {
        FIO_RemoveFile(path);
        return 0;
    }

    return 1;
}
