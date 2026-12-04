/*
 * pano_align - luma pyramid and multiscale shift/angle search.
 *
 * One step-4 and one step-16 luma image are built per frame, then every
 * consecutive pair is matched coarse (step 16) -> medium (step 4) -> full
 * resolution.  Coarse/medium use SAD; the final percentage uses NCC.
 */

#include "pano.h"
#include "pano_align.h"
#include "pano_yuv.h"
#include <math.h>

#define P2_MEDIUM_STEP              4
#define P2_COARSE_STEP              16
#define P2_SEARCH_Y_PCT             5
#define P2_MIN_SEARCH_SAMPLES       64
#define P2_MAX_CANDIDATES           2

#define P2_THETA_REFINE_RAD         0.0523599f  /* 3 degrees */
#define P2_THETA_REFINE_STEP_RAD    0.00174533f /* 0.1 degrees */
#define P2_MIN_GOOD_SAMPLES         64

static uint8_t* pano_make_luma(const pano_image_t* img, int step,
                                int transpose, int* lw, int* lh);

static void pano_free_lumas(uint8_t** med, uint8_t** crs, int count)
{
    /* Luma is cacheable and is freed before the canvas allocation.  Clean the
     * dirty lines while the blocks are still owned, so a later DMA buffer
     * cannot be corrupted by an eviction from this memory. */
    if (count > 0)
        clean_d_cache();

    for (int i = 0; i < count; i++)
    {
        if (crs && crs[i]) free(crs[i]);
        if (med && med[i]) free(med[i]);
        if (crs) crs[i] = 0;
        if (med) med[i] = 0;
    }
}

/* Medium luma is sampled at step 4 directly from the Y plane; the coarse
 * level is a 4x4 subsample of it (step 16), so no second pass over the
 * uncached frame is needed. */
static int pano_build_lumas(const pano_image_t* frames, int count,
                             int vertical,
                             uint8_t** med, uint8_t** crs,
                             int* mw_out, int* mh_out,
                             int* cw_out, int* ch_out)
{
    int mw = 0, mh = 0;

    for (int i = 0; i < count; i++)
    {
        int w = 0, h = 0;
        med[i] = pano_make_luma(&frames[i], P2_MEDIUM_STEP, vertical,
                                 &w, &h);
        if (!med[i])
        {
            pano_logf("luma %d/%d %dx%d failed", i + 1, count, w, h);
            pano_free_lumas(med, crs, count);
            return 0;
        }

        if (i == 0)
        {
            mw = w;
            mh = h;
        }
        else if (w != mw || h != mh)
        {
            pano_logf("luma size mismatch %d/%d", i + 1, count);
            pano_free_lumas(med, crs, count);
            return 0;
        }
    }

    int cw = (mw + 3) / 4;
    int ch = (mh + 3) / 4;

    for (int i = 0; i < count; i++)
    {
        uint8_t* p = tmp_malloc((size_t)cw * ch);
        if (!p)
        {
            pano_logf("coarse luma %d/%d failed", i + 1, count);
            pano_free_lumas(med, crs, count);
            return 0;
        }

        for (int y = 0; y < ch; y++)
        {
            const uint8_t* src = med[i] + (size_t)(y * 4) * mw;
            uint8_t* dst = p + (size_t)y * cw;

            for (int x = 0; x < cw; x++)
                dst[x] = src[x * 4];
        }

        crs[i] = p;
    }

    *mw_out = mw;
    *mh_out = mh;
    *cw_out = cw;
    *ch_out = ch;
    return 1;
}

static uint8_t* pano_make_luma(const pano_image_t* img, int step,
                                int transpose, int* lw, int* lh)
{
    if (!img || !img->rgb || img->fmt != P2_FMT_YUV12 ||
        !lw || !lh || step < 1)
        return 0;

    int sw = (img->w + step - 1) / step;
    int sh = (img->h + step - 1) / step;
    if (sw <= 0 || sh <= 0)
        return 0;

    int w = transpose ? sh : sw;
    int h = transpose ? sw : sh;

    uint8_t* out = tmp_malloc((size_t)w * h);
    if (!out)
        return 0;

    if (!transpose)
    {
        for (int y = 0; y < h; y++)
        {
            const uint8_t* row = pano_yuv_row(img, y * step);
            uint8_t* dst = out + (size_t)y * w;

            for (int x = 0; x < w; x++)
                dst[x] = (uint8_t)pano_yuv_y_at(row, x * step);
        }
    }
    else
    {
        /* T(u,v) = I(v,u): u is the source row.  The inner loop walks the
         * source x axis within one source row, so the row pointer is fixed
         * and the grid is small (about h/4 x w/4). */
        for (int u = 0; u < w; u++)
        {
            const uint8_t* row = pano_yuv_row(img, u * step);

            for (int v = 0; v < h; v++)
                out[(size_t)v * w + u] =
                    (uint8_t)pano_yuv_y_at(row, v * step);
        }
    }

    *lw = w;
    *lh = h;
    return out;
}

/* One coarse and one medium luma image per frame, built once for the whole
 * plan.  The old pairwise search rebuilt two full step-2 luma images for
 * every pair and evaluated ~300M samples at 1/2; the multiscale search below
 * needs about 3M. */
typedef struct
{
    int x;
    int y;
    uint32_t sad;
    int n;
} pano_cand_t;

static uint32_t pano_sad_u8(const uint8_t* a, const uint8_t* b,
                            int lw, int lh, int dx, int dy,
                            int sx, int sy, int* out_n)
{
    if (!a || !b || dx <= 0 || dx >= lw || sx < 1 || sy < 1)
        return P2_SAD_MAX;

    int y0 = dy > 0 ? dy : 0;
    int y1 = dy < 0 ? lh + dy : lh;
    if (y0 >= y1)
        return P2_SAD_MAX;

    uint32_t sad = 0;
    int n = 0;

    int ys = ((y0 + sy - 1) / sy) * sy;
    int xs = ((dx + sx - 1) / sx) * sx;

    for (int y = ys; y < y1; y += sy)
    {
        const uint8_t* ar = a + (size_t)y * lw;
        const uint8_t* br = b + (size_t)(y - dy) * lw;

        for (int x = xs; x < lw; x += sx)
        {
            int d = (int)ar[x] - (int)br[x - dx];
            if (d < 0) d = -d;
            sad += (uint32_t)d;
            n++;
        }
    }

    if (n < P2_MIN_SEARCH_SAMPLES)
        return P2_SAD_MAX;

    if (out_n) *out_n = n;
    return sad;
}

static uint32_t pano_sad_yuv(const pano_image_t* a, const pano_image_t* b,
                             int dx, int dy, int sx, int sy, int* out_n)
{
    if (!a || !b || a->fmt != P2_FMT_YUV12 || b->fmt != P2_FMT_YUV12 ||
        a->w != b->w || a->h != b->h || dx <= 0 || dx >= a->w ||
        sx < 1 || sy < 1)
        return P2_SAD_MAX;

    int w = a->w;
    int h = a->h;
    int y0 = dy > 0 ? dy : 0;
    int y1 = dy < 0 ? h + dy : h;
    if (y0 >= y1)
        return P2_SAD_MAX;

    uint32_t sad = 0;
    int n = 0;

    int ys = ((y0 + sy - 1) / sy) * sy;
    int xs = ((dx + sx - 1) / sx) * sx;

    for (int y = ys; y < y1; y += sy)
    {
        const uint8_t* ar = pano_yuv_row(a, y);
        const uint8_t* br = pano_yuv_row(b, y - dy);

        for (int x = xs; x < w; x += sx)
        {
            int d = pano_yuv_y_at(ar, x) - pano_yuv_y_at(br, x - dx);
            if (d < 0) d = -d;
            sad += (uint32_t)d;
            n++;
        }
    }

    if (n < P2_MIN_SEARCH_SAMPLES)
        return P2_SAD_MAX;

    if (out_n) *out_n = n;
    return sad;
}

static float pano_ncc_yuv(const pano_image_t* a, const pano_image_t* b,
                           int dx, int dy, int sx, int sy, int min_count)
{
    if (!a || !b || a->fmt != P2_FMT_YUV12 || b->fmt != P2_FMT_YUV12 ||
        a->w != b->w || a->h != b->h || dx <= 0 || dx >= a->w ||
        sx < 1 || sy < 1)
        return -2.0f;

    int w = a->w;
    int h = a->h;
    int y0 = dy > 0 ? dy : 0;
    int y1 = dy < 0 ? h + dy : h;
    if (y0 >= y1)
        return -2.0f;

    long long sa = 0, sb = 0, sab = 0, saa = 0, sbb = 0;
    long n = 0;

    int ys = ((y0 + sy - 1) / sy) * sy;
    int xs = ((dx + sx - 1) / sx) * sx;

    for (int y = ys; y < y1; y += sy)
    {
        const uint8_t* ar = pano_yuv_row(a, y);
        const uint8_t* br = pano_yuv_row(b, y - dy);

        for (int x = xs; x < w; x += sx)
        {
            int A = pano_yuv_y_at(ar, x);
            int B = pano_yuv_y_at(br, x - dx);

            sa += A;
            sb += B;
            sab += (long long)A * B;
            saa += (long long)A * A;
            sbb += (long long)B * B;
            n++;
        }
    }

    if (n < min_count)
        return -2.0f;

    float nf = (float)n;
    float num = nf * (float)sab - (float)sa * (float)sb;
    float va = nf * (float)saa - (float)sa * (float)sa;
    float vb = nf * (float)sbb - (float)sb * (float)sb;

    if (va <= 0.0f || vb <= 0.0f)
        return 0.0f;

    return num / sqrtf(va * vb);
}

/* Vertical-pan counterparts used for the full-resolution refinement and the
 * final NCC.  The main shift is dy (> 0) while the perpendicular dx may be
 * zero or negative, so the generic helpers above (which require dx > 0)
 * cannot be used directly.  a[y][x] is compared with b[y-dy][x-dx]. */
static uint32_t pano_sad_yuv_v(const pano_image_t* a, const pano_image_t* b,
                               int dx, int dy, int sx, int sy, int* out_n)
{
    if (!a || !b || a->fmt != P2_FMT_YUV12 || b->fmt != P2_FMT_YUV12 ||
        a->w != b->w || a->h != b->h || dy <= 0 || dy >= a->h ||
        sx < 1 || sy < 1)
        return P2_SAD_MAX;

    int w = a->w;
    int h = a->h;

    int x0 = dx > 0 ? dx : 0;
    int x1 = dx < 0 ? w + dx : w;
    if (x0 >= x1)
        return P2_SAD_MAX;

    uint32_t sad = 0;
    int n = 0;

    int ys = ((dy + sy - 1) / sy) * sy;
    int xs = ((x0 + sx - 1) / sx) * sx;

    for (int y = ys; y < h; y += sy)
    {
        const uint8_t* ar = pano_yuv_row(a, y);
        const uint8_t* br = pano_yuv_row(b, y - dy);

        for (int x = xs; x < x1; x += sx)
        {
            int d = pano_yuv_y_at(ar, x) - pano_yuv_y_at(br, x - dx);
            if (d < 0) d = -d;
            sad += (uint32_t)d;
            n++;
        }
    }

    if (n < P2_MIN_SEARCH_SAMPLES)
        return P2_SAD_MAX;

    if (out_n) *out_n = n;
    return sad;
}

static float pano_ncc_yuv_v(const pano_image_t* a, const pano_image_t* b,
                            int dx, int dy, int sx, int sy, int min_count)
{
    if (!a || !b || a->fmt != P2_FMT_YUV12 || b->fmt != P2_FMT_YUV12 ||
        a->w != b->w || a->h != b->h || dy <= 0 || dy >= a->h ||
        sx < 1 || sy < 1)
        return -2.0f;

    int w = a->w;
    int h = a->h;

    int x0 = dx > 0 ? dx : 0;
    int x1 = dx < 0 ? w + dx : w;
    if (x0 >= x1)
        return -2.0f;

    long long sa = 0, sb = 0, sab = 0, saa = 0, sbb = 0;
    long n = 0;

    int ys = ((dy + sy - 1) / sy) * sy;
    int xs = ((x0 + sx - 1) / sx) * sx;

    for (int y = ys; y < h; y += sy)
    {
        const uint8_t* ar = pano_yuv_row(a, y);
        const uint8_t* br = pano_yuv_row(b, y - dy);

        for (int x = xs; x < x1; x += sx)
        {
            int A = pano_yuv_y_at(ar, x);
            int B = pano_yuv_y_at(br, x - dx);

            sa += A;
            sb += B;
            sab += (long long)A * B;
            saa += (long long)A * A;
            sbb += (long long)B * B;
            n++;
        }
    }

    if (n < min_count)
        return -2.0f;

    float nf = (float)n;
    float num = nf * (float)sab - (float)sa * (float)sb;
    float va = nf * (float)saa - (float)sa * (float)sa;
    float vb = nf * (float)sbb - (float)sb * (float)sb;

    if (va <= 0.0f || vb <= 0.0f)
        return 0.0f;

    return num / sqrtf(va * vb);
}

static int pano_cand_mean_less(uint32_t sad, int n, const pano_cand_t* c)
{
    return (uint64_t)sad * (uint64_t)c->n <
           (uint64_t)c->sad * (uint64_t)n;
}

/* ------------------------------------------------------------------------- */
/* background-plane selection (translation)                                  */
/* ------------------------------------------------------------------------- */

/* A hand-held pan is often a sideways camera move, not a pure rotation: near
 * objects shift more than the far background.  One translation cannot align
 * both, and the global SAD/NCC is dominated by the near, higher-contrast
 * content.  The result is a duplicated strip of the near plane at the seam
 * and a badly placed background.
 *
 * Measure the shift in horizontal bands, then use the smallest reliable dx
 * (the far plane) when the bands disagree.  When the camera rotated in place
 * all bands agree and the global result is kept. */

#define P2_PLANE_BANDS              6
#define P2_PLANE_MIN_NCC            0.50f
#define P2_PLANE_DY_MED             8   /* medium px around the global dy */
#define P2_PLANE_REFINE_MED         4   /* medium px around the band best */
#define P2_PLANE_MIN_BAND_ROWS      8

/* Band-limited variants of pano_sad_u8()/pano_ncc_yuv().  y_first/y_last are
 * rows of a; b is sampled at y-dy. */
static uint32_t pano_sad_band(const uint8_t* a, const uint8_t* b,
                              int lw, int lh, int y_first, int y_last,
                              int dx, int dy, int sx, int sy, int* out_n)
{
    if (!a || !b || dx <= 0 || dx >= lw || sx < 1 || sy < 1)
        return P2_SAD_MAX;
    if (y_first < 0) y_first = 0;
    if (y_last > lh) y_last = lh;
    if (y_first >= y_last)
        return P2_SAD_MAX;

    int y0 = y_first;
    int y1 = y_last;
    if (dy > 0 && y0 < dy) y0 = dy;
    if (dy < 0 && y1 > lh + dy) y1 = lh + dy;
    if (y0 >= y1)
        return P2_SAD_MAX;

    uint32_t sad = 0;
    int n = 0;

    int ys = ((y0 + sy - 1) / sy) * sy;
    int xs = ((dx + sx - 1) / sx) * sx;

    for (int y = ys; y < y1; y += sy)
    {
        const uint8_t* ar = a + (size_t)y * lw;
        const uint8_t* br = b + (size_t)(y - dy) * lw;

        for (int x = xs; x < lw; x += sx)
        {
            int d = (int)ar[x] - (int)br[x - dx];
            if (d < 0) d = -d;
            sad += (uint32_t)d;
            n++;
        }
    }

    if (n < P2_MIN_SEARCH_SAMPLES)
        return P2_SAD_MAX;

    if (out_n) *out_n = n;
    return sad;
}

static float pano_ncc_band(const uint8_t* a, const uint8_t* b,
                           int lw, int lh, int y_first, int y_last,
                           int dx, int dy, int sx, int sy, int min_count)
{
    if (!a || !b || dx <= 0 || dx >= lw || sx < 1 || sy < 1)
        return -2.0f;
    if (y_first < 0) y_first = 0;
    if (y_last > lh) y_last = lh;
    if (y_first >= y_last)
        return -2.0f;

    int y0 = y_first;
    int y1 = y_last;
    if (dy > 0 && y0 < dy) y0 = dy;
    if (dy < 0 && y1 > lh + dy) y1 = lh + dy;
    if (y0 >= y1)
        return -2.0f;

    long long sa = 0, sb = 0, sab = 0, saa = 0, sbb = 0;
    long n = 0;

    int ys = ((y0 + sy - 1) / sy) * sy;
    int xs = ((dx + sx - 1) / sx) * sx;

    for (int y = ys; y < y1; y += sy)
    {
        const uint8_t* ar = a + (size_t)y * lw;
        const uint8_t* br = b + (size_t)(y - dy) * lw;

        for (int x = xs; x < lw; x += sx)
        {
            int A = ar[x];
            int B = br[x - dx];

            sa += A;
            sb += B;
            sab += (long long)A * B;
            saa += (long long)A * A;
            sbb += (long long)B * B;
            n++;
        }
    }

    if (n < min_count)
        return -2.0f;

    float nf = (float)n;
    float num = nf * (float)sab - (float)sa * (float)sb;
    float va = nf * (float)saa - (float)sa * (float)sa;
    float vb = nf * (float)sbb - (float)sb * (float)sb;

    if (va <= 0.0f || vb <= 0.0f)
        return 0.0f;

    return num / sqrtf(va * vb);
}

/* The bands are measured on the step-4 luma (a4/b4), not on the step-16
 * coarse image: at 1/4 a coarse row is only ~7 pixels tall and the top bands
 * alias badly.  dx/dy arrive and leave in frame pixels; the band search runs
 * in step-4 pixels and converts on the way out. */
static void pano_pick_background(const uint8_t* a4, const uint8_t* b4,
                                 int w4, int h4,
                                 int gx, int gy,
                                 int* out_dx, int* out_dy)
{
    if (!a4 || !b4 || w4 <= 0 || h4 <= 0)
        return;

    int min_ov = w4 * P2_MIN_OVERLAP_PCT / 100;
    if (min_ov < 8) min_ov = 8;

    int lo = w4 * 5 / 100;
    if (lo < 1) lo = 1;
    int hi = w4 - min_ov;
    if (hi <= lo)
        return;

    int gx4 = gx / P2_MEDIUM_STEP;
    int gy4 = gy / P2_MEDIUM_STEP;

    int win = w4 / 4;
    if (win < 24) win = 24;

    int x0 = gx4 - win;
    int x1 = gx4 + win;
    if (x0 < lo) x0 = lo;
    if (x1 > hi) x1 = hi;
    if (x1 <= x0)
        return;

    int bdx[P2_PLANE_BANDS];
    int bdy[P2_PLANE_BANDS];
    int bpct[P2_PLANE_BANDS];
    int bok[P2_PLANE_BANDS];

    for (int i = 0; i < P2_PLANE_BANDS; i++)
    {
        bdx[i] = -1;
        bdy[i] = 0;
        bpct[i] = 0;
        bok[i] = 0;
    }

    int accepted = 0;
    int dx_min = 0;
    int dx_max = 0;

    for (int i = 0; i < P2_PLANE_BANDS; i++)
    {
        int cy0 = i * h4 / P2_PLANE_BANDS;
        int cy1 = (i + 1) * h4 / P2_PLANE_BANDS;
        if (cy1 - cy0 < P2_PLANE_MIN_BAND_ROWS)
            continue;

        uint32_t best_sad = P2_SAD_MAX;
        int best_x = x0;
        int best_y = gy4;
        int best_n = 0;

        for (int dy = gy4 - P2_PLANE_DY_MED;
             dy <= gy4 + P2_PLANE_DY_MED; dy += 2)
        {
            for (int dx = x0; dx <= x1; dx++)
            {
                int n = 0;
                uint32_t sad = pano_sad_band(a4, b4, w4, h4,
                                             cy0, cy1, dx, dy, 4, 4, &n);
                if (sad == P2_SAD_MAX)
                    continue;

                if (best_sad == P2_SAD_MAX ||
                    (uint64_t)sad * (uint64_t)best_n <
                    (uint64_t)best_sad * (uint64_t)n)
                {
                    best_sad = sad;
                    best_x = dx;
                    best_y = dy;
                    best_n = n;
                }
            }

            if (pano_shutdown)
                return;
        }

        if (best_sad == P2_SAD_MAX)
            continue;

        uint32_t rsad = P2_SAD_MAX;
        int rdx = best_x;
        int rdy = best_y;
        int rn = 0;

        for (int dy = best_y - P2_PLANE_REFINE_MED;
             dy <= best_y + P2_PLANE_REFINE_MED; dy++)
        {
            for (int dx = best_x - P2_PLANE_REFINE_MED;
                 dx <= best_x + P2_PLANE_REFINE_MED; dx++)
            {
                if (dx < lo || dx > hi)
                    continue;

                int n = 0;
                uint32_t sad = pano_sad_band(a4, b4, w4, h4, cy0, cy1,
                                             dx, dy, 2, 2, &n);
                if (sad == P2_SAD_MAX)
                    continue;

                if (rsad == P2_SAD_MAX ||
                    (uint64_t)sad * (uint64_t)rn <
                    (uint64_t)rsad * (uint64_t)n)
                {
                    rsad = sad;
                    rdx = dx;
                    rdy = dy;
                    rn = n;
                }
            }
        }

        if (rsad == P2_SAD_MAX)
            continue;

        float ncc = pano_ncc_band(a4, b4, w4, h4, cy0, cy1,
                                  rdx, rdy, 2, 2, 400);
        int pct = (int)(ncc * 100.0f + (ncc >= 0.0f ? 0.5f : -0.5f));
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;

        bdx[i] = rdx;
        bdy[i] = rdy;
        bpct[i] = pct;

        if (ncc >= P2_PLANE_MIN_NCC)
        {
            bok[i] = 1;
            if (!accepted)
            {
                dx_min = rdx;
                dx_max = rdx;
            }
            else
            {
                if (rdx < dx_min) dx_min = rdx;
                if (rdx > dx_max) dx_max = rdx;
            }
            accepted++;
        }

        if (pano_shutdown)
            return;
    }

    int chosen = -1;
    int chosen_ncc = -100;

    int min_spread = w4 / 16;
    if (min_spread < 8)
        min_spread = 8;

    if (accepted && dx_max - dx_min >= min_spread)
    {
        for (int i = 0; i < P2_PLANE_BANDS; i++)
        {
            if (!bok[i])
                continue;

            if (chosen < 0 || bdx[i] < bdx[chosen] ||
                (bdx[i] - bdx[chosen] <= 2 &&
                 bdx[i] >= bdx[chosen] && bpct[i] > chosen_ncc))
            {
                chosen = i;
                chosen_ncc = bpct[i];
            }
        }
    }

    pano_logf("plane %d/%d %d/%d %d/%d %d/%d %d/%d %d/%d -> dx=%d",
               bdx[0] > 0 ? bdx[0] * P2_MEDIUM_STEP : -1, bpct[0],
               bdx[1] > 0 ? bdx[1] * P2_MEDIUM_STEP : -1, bpct[1],
               bdx[2] > 0 ? bdx[2] * P2_MEDIUM_STEP : -1, bpct[2],
               bdx[3] > 0 ? bdx[3] * P2_MEDIUM_STEP : -1, bpct[3],
               bdx[4] > 0 ? bdx[4] * P2_MEDIUM_STEP : -1, bpct[4],
               bdx[5] > 0 ? bdx[5] * P2_MEDIUM_STEP : -1, bpct[5],
               chosen >= 0 ? bdx[chosen] * P2_MEDIUM_STEP : gx);

    if (chosen < 0)
        return;

    *out_dx = bdx[chosen] * P2_MEDIUM_STEP;
    *out_dy = bdy[chosen] * P2_MEDIUM_STEP;
}

static void pano_cand_add(pano_cand_t* c, int* count,
                           int x, int y, uint32_t sad, int n)
{
    if (sad == P2_SAD_MAX || n <= 0)
        return;

    for (int i = 0; i < *count; i++)
    {
        int ddx = x - c[i].x;
        int ddy = y - c[i].y;
        if (ddx < 0) ddx = -ddx;
        if (ddy < 0) ddy = -ddy;

        if (ddx <= 4 && ddy <= 2)
        {
            if (pano_cand_mean_less(sad, n, &c[i]))
            {
                c[i].x = x;
                c[i].y = y;
                c[i].sad = sad;
                c[i].n = n;
            }
            return;
        }
    }

    if (*count < P2_MAX_CANDIDATES)
    {
        c[*count].x = x;
        c[*count].y = y;
        c[*count].sad = sad;
        c[*count].n = n;
        (*count)++;
        return;
    }

    int worst = 0;
    for (int i = 1; i < *count; i++)
    {
        if (pano_cand_mean_less(c[worst].sad, c[worst].n, &c[i]))
            worst = i;
    }

    if (pano_cand_mean_less(sad, n, &c[worst]))
    {
        c[worst].x = x;
        c[worst].y = y;
        c[worst].sad = sad;
        c[worst].n = n;
    }
}

/* Full search on the 1/16-level luma.  Two well-separated peaks are kept so
 * a repeated texture does not force a wrong shift. */
static void pano_coarse_search(const uint8_t* a, const uint8_t* b,
                                int lw, int lh,
                                pano_cand_t* out, int* out_count)
{
    *out_count = 0;

    int min_ov = lw * P2_MIN_OVERLAP_PCT / 100;
    if (min_ov < 8) min_ov = 8;

    int lo = lw * 5 / 100;
    if (lo < 1) lo = 1;
    int hi = lw - min_ov;
    if (hi <= lo + 2)
        return;

    int yr = lh * P2_SEARCH_Y_PCT / 100;
    if (yr < 2) yr = 2;
    if (yr > 8) yr = 8;

    for (int dy = -yr; dy <= yr; dy++)
    {
        for (int dx = lo; dx <= hi; dx++)
        {
            int n = 0;
            uint32_t sad = pano_sad_u8(a, b, lw, lh, dx, dy, 2, 2, &n);
            pano_cand_add(out, out_count, dx, dy, sad, n);
        }

        if (pano_shutdown)
            return;
    }
}

static int pano_find_shift_luma(const uint8_t* a16, const uint8_t* b16,
                                 int w16, int h16,
                                 const uint8_t* a4, const uint8_t* b4,
                                 int w4, int h4,
                                 const pano_image_t* fa,
                                 const pano_image_t* fb,
                                 int plane, int vertical,
                                 int* out_dx, int* out_dy, int* out_pct)
{
    pano_cand_t cand[P2_MAX_CANDIDATES];
    int nc = 0;

    pano_coarse_search(a16, b16, w16, h16, cand, &nc);
    if (!nc)
        return 0;

    int min_ov = w4 * P2_MIN_OVERLAP_PCT / 100;
    if (min_ov < 8) min_ov = 8;

    int lo = w4 * 5 / 100;
    if (lo < 1) lo = 1;
    int hi = w4 - min_ov;

    int yr = h4 * P2_SEARCH_Y_PCT / 100;
    if (yr < 2) yr = 2;
    if (yr > 24) yr = 24;

    uint32_t best_sad = P2_SAD_MAX;
    int best_x = lo;
    int best_y = 0;
    int best_n = 0;

    for (int c = 0; c < nc; c++)
    {
        int cx = cand[c].x * (P2_COARSE_STEP / P2_MEDIUM_STEP);
        int cy = cand[c].y * (P2_COARSE_STEP / P2_MEDIUM_STEP);

        int x0 = cx - 4;
        int x1 = cx + 4;
        int y0 = cy - 4;
        int y1 = cy + 4;

        if (x0 < lo) x0 = lo;
        if (x1 > hi) x1 = hi;
        if (y0 < -yr) y0 = -yr;
        if (y1 > yr) y1 = yr;

        for (int dy = y0; dy <= y1; dy++)
        {
            for (int dx = x0; dx <= x1; dx++)
            {
                int n = 0;
                uint32_t sad = pano_sad_u8(a4, b4, w4, h4, dx, dy,
                                           2, 4, &n);
                if (sad == P2_SAD_MAX)
                    continue;

                if (best_sad == P2_SAD_MAX ||
                    (uint64_t)sad * (uint64_t)best_n <
                    (uint64_t)best_sad * (uint64_t)n)
                {
                    best_sad = sad;
                    best_x = dx;
                    best_y = dy;
                    best_n = n;
                }
            }
        }

        if (pano_shutdown)
            return 0;
    }

    if (best_sad == P2_SAD_MAX)
        return 0;

    int fcx = best_x * P2_MEDIUM_STEP;
    int fcy = best_y * P2_MEDIUM_STEP;

    /* The coarse/medium stages run on the transposed luma for a vertical
     * pan: T-x is the original y axis and T-y is the original x axis. */
    int bx0 = vertical ? fcy : fcx;
    int by0 = vertical ? fcx : fcy;

    uint32_t fsad = P2_SAD_MAX;
    int rx = bx0;
    int ry = by0;
    int fn = 0;

    for (int ddy = -2; ddy <= 2; ddy++)
    {
        for (int ddx = -2; ddx <= 2; ddx++)
        {
            int n = 0;
            int tdx = bx0 + ddx;
            int tdy = by0 + ddy;
            uint32_t sad = vertical
                         ? pano_sad_yuv_v(fa, fb, tdx, tdy, 4, 8, &n)
                         : pano_sad_yuv(fa, fb, tdx, tdy, 4, 8, &n);
            if (sad == P2_SAD_MAX)
                continue;

            if (fsad == P2_SAD_MAX ||
                (uint64_t)sad * (uint64_t)fn <
                (uint64_t)fsad * (uint64_t)n)
            {
                fsad = sad;
                rx = tdx;
                ry = tdy;
                fn = n;
            }
        }
    }

    if (fsad == P2_SAD_MAX)
        return 0;

    if (plane == P2_PLANE_BACKGROUND)
    {
        int pgx = vertical ? ry : rx;
        int pgy = vertical ? rx : ry;

        pano_pick_background(a4, b4, w4, h4, pgx, pgy, &pgx, &pgy);

        if (vertical)
        {
            rx = pgy;
            ry = pgx;
        }
        else
        {
            rx = pgx;
            ry = pgy;
        }
    }

    float ncc = vertical
              ? pano_ncc_yuv_v(fa, fb, rx, ry, 4, 8, P2_MIN_SEARCH_SAMPLES)
              : pano_ncc_yuv(fa, fb, rx, ry, 4, 8, P2_MIN_SEARCH_SAMPLES);
    int pct = (int)(ncc * 100.0f + (ncc >= 0.0f ? 0.5f : -0.5f));
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;

    *out_dx = rx;
    *out_dy = ry;
    if (out_pct)
        *out_pct = pct;
    return 1;
}

static int pano_refine_theta(const uint8_t* la, const uint8_t* lb,
                              int lw, int lh,
                              float f_px, float theta_center, float theta_max,
                              float* theta_out, int* sad_out)
{
    if (!la || !lb || lw <= 0 || lh <= 0)
        return 0;

    float* phi = tmp_malloc((size_t)lw * sizeof(float));
    float* tanphi = tmp_malloc((size_t)lw * sizeof(float));
    float* sinphi = tmp_malloc((size_t)lw * sizeof(float));
    float* cosphi = tmp_malloc((size_t)lw * sizeof(float));
    float* x2buf = tmp_malloc((size_t)lw * sizeof(float));
    float* yrbuf = tmp_malloc((size_t)lw * sizeof(float));

    if (!phi || !tanphi || !sinphi || !cosphi || !x2buf || !yrbuf)
    {
        if (phi) free(phi);
        if (tanphi) free(tanphi);
        if (sinphi) free(sinphi);
        if (cosphi) free(cosphi);
        if (x2buf) free(x2buf);
        if (yrbuf) free(yrbuf);
        return 0;
    }

    float f_low = f_px / (float)P2_MEDIUM_STEP;
    float cx = ((float)lw - 1.0f) * 0.5f;
    float cy = ((float)lh - 1.0f) * 0.5f;

    for (int x = 0; x < lw; x++)
    {
        phi[x] = atanf(((float)x - cx) / f_low);
        tanphi[x] = tanf(phi[x]);
        sinphi[x] = sinf(phi[x]);
        cosphi[x] = cosf(phi[x]);
    }

    float lo = theta_center - P2_THETA_REFINE_RAD;
    float hi = theta_center + P2_THETA_REFINE_RAD;
    if (lo < 0.005f) lo = 0.005f;
    if (hi > theta_max) hi = theta_max;

    float best_theta = theta_center;
    uint32_t best_sad = P2_SAD_MAX;

    for (float t = lo; t <= hi + 1e-6f; t += P2_THETA_REFINE_STEP_RAD)
    {
        float tant = tanf(t);
        float sint = sinf(t);
        float cost = cosf(t);

        for (int x = 0; x < lw; x++)
        {
            float den = 1.0f + tanphi[x] * tant;
            float c2 = cosphi[x] * cost + sinphi[x] * sint;

            if (fabsf(den) < 0.01f || c2 <= 0.01f)
            {
                x2buf[x] = -1.0e9f;
                yrbuf[x] = 0.0f;
            }
            else
            {
                x2buf[x] = cx + f_low * ((tanphi[x] - tant) / den);
                yrbuf[x] = cosphi[x] / c2;
            }
        }

        uint32_t sad = 0;
        long count = 0;

        for (int y = 0; y < lh; y += 2)
        {
            float yc = (float)y - cy;

            for (int x = 0; x < lw; x += 2)
            {
                float x2 = x2buf[x];
                if (x2 < 0.0f || x2 >= (float)(lw - 1))
                    continue;

                float y2 = cy + yc * yrbuf[x];
                if (y2 < 0.0f || y2 >= (float)(lh - 1))
                    continue;

                int ix = (int)(x2 + 0.5f);
                int iy = (int)(y2 + 0.5f);
                int d = (int)la[(size_t)y * lw + x] -
                        (int)lb[(size_t)iy * lw + ix];

                if (d < 0) d = -d;
                sad += (uint32_t)d;
                count++;
            }
        }

        if (count >= P2_MIN_GOOD_SAMPLES)
        {
            uint32_t mean = (uint32_t)(sad / (uint32_t)count);
            if (mean < best_sad)
            {
                best_sad = mean;
                best_theta = t;
            }
        }

        if (pano_shutdown)
            break;
    }

    free(yrbuf);
    free(x2buf);
    free(cosphi);
    free(sinphi);
    free(tanphi);
    free(phi);

    if (best_sad == P2_SAD_MAX)
        return 0;

    *theta_out = best_theta;
    if (sad_out)
        *sad_out = (int)best_sad;
    return 1;
}

int pano_align_plan(const pano_image_t* frames, int count,
                    int model, int overlap_percent, int refine,
                    int focal_mm, int sensor_um, int plane, int vertical,
                    pano_pair_t* pair, int* min_match)
{
    int w = frames[0].w;
    int h = frames[0].h;
    int axis_len = vertical ? h : w;
    int overlap = axis_len * overlap_percent / 100;

    if (overlap < P2_MIN_OVERLAP_PX) overlap = P2_MIN_OVERLAP_PX;
    if (overlap > axis_len - P2_MIN_OVERLAP_PX)
        overlap = axis_len - P2_MIN_OVERLAP_PX;

    /* Cylindrical is a yaw model; a vertical pan is handled as translation. */
    if (vertical)
        model = P2_MODEL_TRANSLATION;

    float f_px = 0.0f;
    float phi_half = 0.0f;
    float theta_max = 0.0f;

    if (model == P2_MODEL_CYLINDRICAL)
    {
        if (focal_mm <= 0 || focal_mm > P2_FOCAL_MAX_MM)
            return P2_ERR_NO_FOCAL;
        if (sensor_um <= 0) sensor_um = 22300;

        f_px = (float)focal_mm * (float)w * 1000.0f / (float)sensor_um;
        if (f_px < 1.0f)
            return P2_ERR_NO_FOCAL;

        phi_half = atanf(((float)w * 0.5f) / f_px);
        theta_max = 2.0f * phi_half - 0.005f;
    }

    *min_match = 100;

    uint8_t* med[P2_MAX_FRAMES] = {0};
    uint8_t* crs[P2_MAX_FRAMES] = {0};
    int mw = 0, mh = 0, cw = 0, ch = 0;
    int have_luma = 0;

    if (refine)
    {
        have_luma = pano_build_lumas(frames, count, vertical, med, crs,
                                      &mw, &mh, &cw, &ch);
        if (!have_luma)
        {
            pano_logf("alignment luma unavailable; retry lower");
            return P2_ERR_NO_MEMORY;
        }
    }

    for (int i = 1; i < count; i++)
    {
        pair[i - 1].dx = vertical ? 0 : axis_len - overlap;
        pair[i - 1].dy = vertical ? axis_len - overlap : 0;
        pair[i - 1].match = 0;
        pair[i - 1].theta = (1.0f - (float)overlap_percent * 0.01f) *
                            (2.0f * phi_half);

        int find_ms = 0, theta_ms = 0;

        if (refine && have_luma)
        {
            int sx = 0, sy = 0, match = 0;
            uint32_t tf0 = get_ms_clock_value();
            int got = pano_find_shift_luma(crs[i - 1], crs[i], cw, ch,
                                            med[i - 1], med[i], mw, mh,
                                            &frames[i - 1], &frames[i],
                                            (model == P2_MODEL_TRANSLATION)
                                                ? plane : P2_PLANE_FOREGROUND,
                                            vertical, &sx, &sy, &match);
            find_ms = (int)(get_ms_clock_value() - tf0);

            int main_shift = vertical ? sy : sx;

            if (got && main_shift > P2_MIN_OVERLAP_PX &&
                main_shift < axis_len - P2_MIN_OVERLAP_PX)
            {
                pair[i - 1].dx = sx;
                pair[i - 1].dy = sy;
                pair[i - 1].match = match;

                if (model == P2_MODEL_CYLINDRICAL)
                {
                    float theta = 2.0f * atanf((float)sx / (2.0f * f_px));
                    float refined = theta;
                    int sad = 0;
                    uint32_t tt0 = get_ms_clock_value();

                    if (pano_refine_theta(med[i - 1], med[i], mw, mh,
                                           f_px, theta, theta_max,
                                           &refined, &sad))
                        theta = refined;
                    theta_ms = (int)(get_ms_clock_value() - tt0);

                    pair[i - 1].theta = theta;
                }

                if (match > 0 && match < *min_match)
                    *min_match = match;
            }
            else
            {
                pair[i - 1].match = 0;
            }
        }

        if (model == P2_MODEL_CYLINDRICAL)
        {
            if (pair[i - 1].theta <= 0.0f ||
                pair[i - 1].theta >= theta_max)
                pair[i - 1].theta = (1.0f -
                    (float)overlap_percent * 0.01f) * (2.0f * phi_half);
        }

        if (vertical)
        {
            if (pair[i - 1].dx < -w / 8) pair[i - 1].dx = -w / 8;
            if (pair[i - 1].dx > w / 8) pair[i - 1].dx = w / 8;
            if (pair[i - 1].dy < P2_MIN_OVERLAP_PX)
                pair[i - 1].dy = P2_MIN_OVERLAP_PX;
            if (pair[i - 1].dy > h - P2_MIN_OVERLAP_PX)
                pair[i - 1].dy = h - P2_MIN_OVERLAP_PX;
        }
        else
        {
            if (pair[i - 1].dx < P2_MIN_OVERLAP_PX)
                pair[i - 1].dx = P2_MIN_OVERLAP_PX;
            if (pair[i - 1].dx > w - P2_MIN_OVERLAP_PX)
                pair[i - 1].dx = w - P2_MIN_OVERLAP_PX;
            if (pair[i - 1].dy < -h / 8) pair[i - 1].dy = -h / 8;
            if (pair[i - 1].dy > h / 8) pair[i - 1].dy = h / 8;
        }

        pano_logf("pair %d/%d %s dx=%d dy=%d theta=%d.%dmdeg match=%d pct "
                  "find=%dms theta=%dms",
                   i, count - 1, vertical ? "v" : "h",
                   pair[i - 1].dx, pair[i - 1].dy,
                   (int)(pair[i - 1].theta * 180000.0f / P2_PI) / 1000,
                   ((int)(pair[i - 1].theta * 180000.0f / P2_PI) % 1000) / 100,
                   pair[i - 1].match, find_ms, theta_ms);

        /* Keep the pair lines on card: a crash in the next phase must not
         * lose the alignment result. */
        pano_log_flush();
    }

    pano_free_lumas(med, crs, count);
    return 0;
}


