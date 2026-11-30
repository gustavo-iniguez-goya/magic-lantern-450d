/* Integer math routines */

#ifndef _imath_h_
#define _imath_h_

#include <stdint.h>

int powi(int base, int power);
int log2i(int x);
int log10i(int x);

// mod like in math... x mod n is from 0 to n-1
//~ #define MOD(x,m) ((((int)x) % ((int)m) + ((int)m)) % ((int)m))

#define MOD(x,m) \
   ({ int _x = (x); \
      int _m = (m); \
     (_x % _m + _m) % _m; })


#define MIN(a,b) \
   ({ __typeof__ ((a)+(b)) _a = (a); \
      __typeof__ ((a)+(b)) _b = (b); \
     _a < _b ? _a : _b; })

#define MIN_DUMB(a,b) ((a) < (b) ? (a) : (b))

#define MAX(a,b) \
   ({ __typeof__ ((a)+(b)) _a = (a); \
       __typeof__ ((a)+(b)) _b = (b); \
     _a > _b ? _a : _b; })

#define COERCE(x,lo,hi) MAX(MIN((x),(hi)),(lo))


#define ABS(a) \
   ({ __typeof__ (a) _a = (a); \
     _a > 0 ? _a : -_a; })

#define SGN(a) \
   ({ __typeof__ (a) _a = (a); \
     _a > 0 ? 1 : _a < 0 ? -1 : 0; })

#define SGNX(a) ((a) > 0 ? 1 : -1)

/* signed integer scaling with rounding */
/* reversible: RSCALE(RSCALE(x,num,den),den,num) = x for any num > den > 0 (except overflows) */
/* tested for 1 <= den <= num < 1000, -1000 < x < 1000 */
/* tip: passing unsigned arguments should let the compiler optimize out the sign checking */
#define RSCALE(x,num,den) (((x) * (num) + SGNX(x) * (den)/2) / (den))

/*
 * Nearest-neighbour index map.
 *
 * Fills map[0 .. n_out-1] with map[i] = (i * n_in) / n_out, clamped to
 * n_in - 1, so a scaling loop can read map[] instead of dividing per pixel.
 *
 * This matters on this port: modules are built with -Os, and GCC does not
 * expand a constant division into a multiply at -Os (the sequence is bigger
 * than a library call), so every division in a per-pixel loop becomes a call
 * to __aeabi_idiv.  In lvstack that was 172,800 calls per frame and a ~350 ms
 * stall; see PITFALLS 3.21.
 *
 * Costs n_out divisions, so call it once per size change, not per frame.
 */
static inline void ml_scale_map_1d(int16_t* map, int n_out, int n_in)
{
    if (!map || n_out <= 0 || n_in <= 0)
        return;

    for (int i = 0; i < n_out; i++)
    {
        int v = (i * n_in) / n_out;
        if (v >= n_in)
            v = n_in - 1;
        map[i] = (int16_t)v;
    }
}

/*
 * Nearest-neighbour tile edges.
 *
 * Fills map[0 .. n_out] (n_out + 1 entries) with map[i] = (i * n_in) / n_out.
 * Unlike ml_scale_map_1d(), the result holds tile boundaries rather than
 * sample centres: a tile i covers map[i] .. map[i + 1] - 1, and the last entry
 * is exactly n_in.  Use it for scaling rectangles/blocks without a division
 * per pixel (PITFALLS 3.21).
 */
static inline void ml_scale_edges_1d(int16_t* map, int n_out, int n_in)
{
    if (!map || n_out <= 0 || n_in <= 0)
        return;

    for (int i = 0; i <= n_out; i++)
        map[i] = (int16_t)((i * n_in) / n_out);
}

/*
 * Fit a w x h image inside max_w x max_h, preserving aspect ratio.
 *
 * Returns a size that never exceeds the box and is at least 1x1.  Call it
 * once per size change; the divisions are not cheap (PITFALLS 3.21).
 */
static inline void ml_fit_inside(int w, int h, int max_w, int max_h,
                                 int* dw, int* dh)
{
    int x = max_w;
    int y = max_h;

    if (w > 0 && h > 0)
    {
        if ((long)w * max_h > (long)h * max_w)
            y = (h * max_w) / w;
        else
            x = (w * max_h) / h;
    }

    if (x < 1) x = 1;
    if (y < 1) y = 1;
    if (x > max_w) x = max_w;
    if (y > max_h) y = max_h;

    *dw = x;
    *dh = y;
}

/*
 * Cover a dw x dh area with a w x h image, preserving aspect ratio.
 *
 * Returns the source window size; the caller centre-crops it with
 * crop = (window - area) / 2.  Call it once per size change.
 */
static inline void ml_fit_cover(int w, int h, int dw, int dh,
                                int* sw, int* sh)
{
    int cw = dw;
    int ch = (w > 0) ? (h * dw) / w : dh;

    if (ch < dh)
    {
        ch = dh;
        cw = (h > 0) ? (w * dh) / h : dw;
    }

    if (cw < dw) cw = dw;
    if (ch < dh) ch = dh;

    *sw = cw;
    *sh = ch;
}

// fixed point formatting for printf's

// to be used with "%s%d.%d" - for values with one decimal place
#define FMT_FIXEDPOINT1(x)  (x) < 0 ? "-" :                 "", ABS(x)/10, ABS(x)%10
#define FMT_FIXEDPOINT1S(x) (x) < 0 ? "-" : (x) > 0 ? "+" : "", ABS(x)/10, ABS(x)%10

// to be used with "%s%d.%02d" - for values with two decimal places
#define FMT_FIXEDPOINT2(x)  (x) < 0 ? "-" :                 "", ABS(x)/100, ABS(x)%100
#define FMT_FIXEDPOINT2S(x) (x) < 0 ? "-" : (x) > 0 ? "+" : "", ABS(x)/100, ABS(x)%100

// to be used with "%s%d.%03d" - for values with three decimal places
#define FMT_FIXEDPOINT3(x)  (x) < 0 ? "-" :                 "", ABS(x)/1000, ABS(x)%1000
#define FMT_FIXEDPOINT3S(x) (x) < 0 ? "-" : (x) > 0 ? "+" : "", ABS(x)/1000, ABS(x)%1000

// to be used with "%s%d.%04d" - for values with three decimal places
#define FMT_FIXEDPOINT4(x)  (x) < 0 ? "-" :                 "", ABS(x)/10000, ABS(x)%10000
#define FMT_FIXEDPOINT4S(x) (x) < 0 ? "-" : (x) > 0 ? "+" : "", ABS(x)/10000, ABS(x)%10000

// to be used with "%s%d.%05d" - for values with three decimal places
#define FMT_FIXEDPOINT5(x)  (x) < 0 ? "-" :                 "", ABS(x)/100000, ABS(x)%100000
#define FMT_FIXEDPOINT5S(x) (x) < 0 ? "-" : (x) > 0 ? "+" : "", ABS(x)/100000, ABS(x)%100000

/* log2(x) * 100 */
uint32_t log_length(int v);

#endif /* _imath_h_ */
