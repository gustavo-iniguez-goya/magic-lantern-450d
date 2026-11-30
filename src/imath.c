/* integer math */

#include "dryos.h"
#include "math.h"

int powi(int base, int power)
{
    int result = 1;
    while (power)
    {
        if (power & 1)
            result *= base;
        power >>= 1;
        base *= base;
    }
    return result;
}

int log2i(int x)
{
    int result = 0;
    while (x >>= 1) result++;
    return result;
}

int log10i(int x)
{
    int result = 0;
    while(x /= 10) result++;
    return result;
}

/* 100 * log2(v), integer-only.  ARM9 has no FPU and this runs per histogram
 * bin, so use a Q12 mantissa approximation instead of log2f(). */
uint32_t log_length(int v)
{
    if (v <= 0) return 0;

    int e = log2i(v);                       /* floor(log2(v)) */

    /* mantissa m = v / 2^e, scaled by 4096: m in [4096, 8192) */
    uint32_t m;
    if (e <= 12)
        m = (uint32_t)v << (12 - e);
    else
        m = (uint32_t)v >> (e - 12);

    /* log2(m/4096) * 4096 for m in [4096, 8192).  The quadratic is fitted
     * at t = 0, 2048 and 4096 (max error about 0.01, i.e. 1 unit here). */
    uint32_t t = m - 4096;
    uint32_t frac = (t * 5489) >> 12;
    frac -= (((t * t) >> 12) * 1393) >> 12;

    return (uint32_t)e * 100 + ((frac * 100) >> 12);
}
