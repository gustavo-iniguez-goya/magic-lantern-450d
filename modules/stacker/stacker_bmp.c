/* Minimal 24-bit BMP writer for the stacked composite. */

#include "stacker.h"

static void stacker_put16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void stacker_put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

int stacker_write_bmp(const char* path, const uint8_t* rgb, int w, int h)
{
    if (!path || !rgb || w <= 0 || h <= 0)
        return 0;

    /* Never build a BMP header from unvalidated dimensions. */
    if (w > STACKER_MAX_IMAGE_W || h > STACKER_MAX_IMAGE_H)
        return 0;

    int row_size = (w * 3 + 3) & ~3;
    if (row_size <= 0)
        return 0;

    uint32_t image_size = (uint32_t)row_size * h;
    uint32_t file_size = 54 + image_size;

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
    stacker_put32(hdr + 2, file_size);
    stacker_put32(hdr + 10, 54);
    stacker_put32(hdr + 14, 40);
    stacker_put32(hdr + 18, (uint32_t)w);
    stacker_put32(hdr + 22, (uint32_t)h);
    stacker_put16(hdr + 26, 1);
    stacker_put16(hdr + 28, 24);
    stacker_put32(hdr + 30, 0);
    stacker_put32(hdr + 34, image_size);
    stacker_put32(hdr + 38, 2835);
    stacker_put32(hdr + 42, 2835);
    stacker_put32(hdr + 46, 0);
    stacker_put32(hdr + 50, 0);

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
        if (stacker_shutdown)
        {
            ok = 0;
            break;
        }

        const uint8_t* src = rgb + (size_t)y * w * 3;
        memset(row, 0, row_size);

        for (int x = 0; x < w; x++)
        {
            row[x * 3 + 0] = src[x * 3 + 2]; /* B */
            row[x * 3 + 1] = src[x * 3 + 1]; /* G */
            row[x * 3 + 2] = src[x * 3 + 0]; /* R */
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
