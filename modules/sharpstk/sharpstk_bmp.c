/* Minimal 24-bit BMP writer for the sharp stack. */

#include "sharpstk.h"
#include <yuv12.h>

static void sharpstk_put16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void sharpstk_put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

int sharpstk_write_bmp(const char* path, const uint8_t* yuv, int w, int h)
{
    if (!path || !yuv || w <= 0 || h <= 0)
        return 0;

    if (w > SHARPSTK_MAX_CROP || h > SHARPSTK_MAX_CROP)
        return 0;

    int row_size = (w * 3 + 3) & ~3;
    if (row_size <= 0)
        return 0;

    uint32_t image_size = (uint32_t)row_size * h;
    uint32_t file_size = 54 + image_size;
    uint32_t stride = yuv12_stride(w);

    uint8_t* hdr = fio_malloc(54);
    uint8_t* row = fio_malloc(row_size);
    if (!hdr || !row)
    {
        if (hdr) fio_free(hdr);
        if (row) fio_free(row);
        return 0;
    }

    memset(hdr, 0, 54);
    hdr[0] = 'B';
    hdr[1] = 'M';
    sharpstk_put32(hdr + 2, file_size);
    sharpstk_put32(hdr + 10, 54);
    sharpstk_put32(hdr + 14, 40);
    sharpstk_put32(hdr + 18, (uint32_t)w);
    sharpstk_put32(hdr + 22, (uint32_t)h);
    sharpstk_put16(hdr + 26, 1);
    sharpstk_put16(hdr + 28, 24);
    sharpstk_put32(hdr + 30, 0);
    sharpstk_put32(hdr + 34, image_size);
    sharpstk_put32(hdr + 38, 2835);
    sharpstk_put32(hdr + 42, 2835);
    sharpstk_put32(hdr + 46, 0);
    sharpstk_put32(hdr + 50, 0);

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
        if (sharpstk_shutdown)
        {
            ok = 0;
            break;
        }

        const uint8_t* src = yuv + (uint32_t)y * stride;
        memset(row, 0, row_size);
        yuv12_row_to_rgb(src, row, w);

        /* BMP stores rows as B, G, R. */
        for (int x = 0; x < w; x++)
        {
            uint8_t* p = row + (uint32_t)x * 3;
            uint8_t t = p[0];
            p[0] = p[2];
            p[2] = t;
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
