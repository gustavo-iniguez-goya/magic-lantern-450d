#include "dryos.h"
#include "yuv12.h"

uint32_t yuv12_stride(int w)
{
    int w4 = (w + 3) & ~3;
    return ((uint32_t)w4 * 3) / 2;
}

uint32_t yuv12_bytes(int w, int h)
{
    return yuv12_stride(w) * (uint32_t)h;
}

/* malloc() does not guarantee 32-byte alignment, which the ROM JPEG encoder
 * requires.  Keep the raw pointer immediately before the aligned block so
 * yuv12_free() can still release it. */
void *yuv12_alloc(size_t bytes)
{
    void *raw = malloc(bytes + 32 + sizeof(void *));
    if (!raw)
        return 0;

    uintptr_t p = ((uintptr_t)raw + sizeof(void *) + 31) & ~(uintptr_t)31;
    ((void **)p)[-1] = raw;
    return (void *)p;
}

void yuv12_free(void *p)
{
    if (p)
        free(((void **)p)[-1]);
}

static inline int yuv12_clamp(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

void yuv12_row_to_rgb(const uint8_t *yuv, uint8_t *rgb, int w)
{
    int groups = (w + 3) / 4;

    for (int grp = 0; grp < groups; grp++)
    {
        const uint8_t *p = yuv + (uint32_t)grp * 6;
        int u = (int8_t)p[0];
        int v = (int8_t)p[2];
        int yv[4] = { p[1], p[3], p[4], p[5] };

        for (int i = 0; i < 4; i++)
        {
            int px = grp * 4 + i;
            if (px >= w)
                break;

            /* JPEG YCbCr with full-range Y and signed U/V. */
            int y = yv[i];
            int r = y + ((1436 * v) >> 10);
            int g = y - ((352 * u + 731 * v) >> 10);
            int b = y + ((1815 * u) >> 10);
            uint8_t *d = rgb + (uint32_t)px * 3;

            d[0] = (uint8_t)yuv12_clamp(r);
            d[1] = (uint8_t)yuv12_clamp(g);
            d[2] = (uint8_t)yuv12_clamp(b);
        }
    }
}
