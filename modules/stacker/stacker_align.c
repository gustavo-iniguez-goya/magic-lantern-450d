/* Focus-stack alignment helpers.
 *
 * Adapted from modules/sharpstk/sharpstk_jpeg.c.  Modules must not link
 * against each other on this port, so the small ROI/SAD helpers are copied
 * rather than shared (PITFALLS 7.7 and 15.8).
 */

#include "stacker.h"

static int stacker_roi_dims(int w, int h, int search,
                            int* rw, int* rh, int* rx, int* ry)
{
    if (!rw || !rh || !rx || !ry || search < 1)
        return 0;

    if (w < 2 * search + 32 || h < 2 * search + 32)
        return 0;

    *rw = w - 2 * search;
    *rh = h - 2 * search;
    if (*rw > 128) *rw = 128;
    if (*rh > 128) *rh = 128;

    *rx = search + (w - 2 * search - *rw) / 2;
    *ry = search + (h - 2 * search - *rh) / 2;
    return 1;
}

static uint32_t stacker_sad_roi(const uint8_t* ref, const uint8_t* cur,
                                int rw, int rh, int stride,
                                int ox, int oy)
{
    uint32_t sad = 0;

    for (int y = 0; y < rh; y++)
    {
        const uint8_t* a = ref + y * rw;
        const uint8_t* b = cur + (oy + y) * stride + ox;

        for (int x = 0; x < rw; x++)
        {
            int d = (int)a[x] - (int)b[x];
            if (d < 0) d = -d;
            sad += (uint32_t)d;
        }
    }

    return sad;
}

int stacker_make_ref_roi_luma(const uint8_t* luma, int w, int h, int search,
                              uint8_t** roi, int* rw, int* rh,
                              int* rx, int* ry)
{
    if (!luma || !roi || !rw || !rh || !rx || !ry)
        return -1;

    *roi = 0;
    *rw = *rh = *rx = *ry = 0;

    if (!stacker_roi_dims(w, h, search, rw, rh, rx, ry))
        return -1;

    uint8_t* out = malloc((size_t)(*rw) * (*rh));
    if (!out)
        return -1;

    for (int y = 0; y < *rh; y++)
    {
        memcpy(out + y * (*rw),
               luma + ((*ry) + y) * w + (*rx),
               (size_t)(*rw));
    }

    *roi = out;
    return 0;
}

uint32_t stacker_roi_gradient(const uint8_t* roi, int rw, int rh)
{
    if (!roi || rw <= 0 || rh <= 0)
        return 0;

    uint32_t grad = 0;
    int count = 0;

    for (int y = 0; y < rh; y++)
    {
        const uint8_t* p = roi + y * rw;
        for (int x = 0; x + 1 < rw; x++)
        {
            int d = (int)p[x + 1] - (int)p[x];
            if (d < 0) d = -d;
            grad += (uint32_t)d;
            count++;
        }
    }

    return count ? grad / count : 0;
}

int stacker_align_correlation_luma(const uint8_t* luma, int w, int h,
                                   const uint8_t* ref, int rw, int rh,
                                   int rx, int ry, int search,
                                   int* dx_q8, int* dy_q8)
{
    if (!luma || !ref || !dx_q8 || !dy_q8 || rw <= 0 || rh <= 0 ||
        search < 1)
        return -1;

    if (rx - search < 0 || ry - search < 0 ||
        rx + rw + search > w || ry + rh + search > h)
        return -1;

    /* Reject a flat reference ROI: correlation would be meaningless.  The
     * 1/8-scale (DC-only) plane has naturally small gradients, so this is
     * much lower than the full-resolution threshold used by sharpstk. */
    if (stacker_roi_gradient(ref, rw, rh) < 1)
        return -1;

    uint32_t best = 0xFFFFFFFF;
    int bx = 0, by = 0;

    for (int sy = -search; sy <= search; sy++)
    {
        for (int sx = -search; sx <= search; sx++)
        {
            uint32_t sad = stacker_sad_roi(ref, luma, rw, rh, w,
                                           rx + sx, ry + sy);
            if (sad < best)
            {
                best = sad;
                bx = sx;
                by = sy;
            }
        }
    }

    if (bx == -search || bx == search || by == -search || by == search)
        return -1;

    /* If the best shift is no better than zero shift, do not lock onto
     * noise.  Zero displacement is a valid alignment result for a frame that
     * was already registered; returning it avoids marking that frame as
     * unaligned. */
    uint32_t sad0 = stacker_sad_roi(ref, luma, rw, rh, w, rx, ry);
    if (best > sad0)
        return -1;
    if (best == sad0)
    {
        *dx_q8 = 0;
        *dy_q8 = 0;
        return 0;
    }

    uint32_t l = stacker_sad_roi(ref, luma, rw, rh, w, rx + bx - 1, ry + by);
    uint32_t r = stacker_sad_roi(ref, luma, rw, rh, w, rx + bx + 1, ry + by);
    uint32_t u = stacker_sad_roi(ref, luma, rw, rh, w, rx + bx, ry + by - 1);
    uint32_t d = stacker_sad_roi(ref, luma, rw, rh, w, rx + bx, ry + by + 1);

    int denx = (int)l - 2 * (int)best + (int)r;
    int deny = (int)u - 2 * (int)best + (int)d;

    int offx = 0;
    int offy = 0;

    if (denx > 0)
        offx = (int)(((long long)((int)l - (int)r) * 128) / denx);
    if (deny > 0)
        offy = (int)(((long long)((int)u - (int)d) * 128) / deny);

    if (offx < -128) offx = -128;
    if (offx > 128) offx = 128;
    if (offy < -128) offy = -128;
    if (offy > 128) offy = 128;

    *dx_q8 = (bx << 8) + offx;
    *dy_q8 = (by << 8) + offy;
    return 0;
}

/* Convert a Q8 shift measured on the 1/8-scale plane to whole full-resolution
 * pixels.  The result is rounded to nearest. */
int stacker_align_scale_shift(int q8, int full_dim, int reduced_dim)
{
    if (full_dim <= 0 || reduced_dim <= 0)
        return 0;

    long long num = (long long)q8 * full_dim;
    long long den = (long long)reduced_dim * 256;
    long long v;

    if (num >= 0)
        v = (num + den / 2) / den;
    else
        v = -((-num + den / 2) / den);

    return (int)v;
}
