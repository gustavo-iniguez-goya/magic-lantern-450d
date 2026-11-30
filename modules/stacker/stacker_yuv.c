/* YUV12 output writers for stacker.  The buffer helpers and the YUV -> RGB
 * conversion live in core (src/yuv12.c) so other modules can reuse them. */

#include "stacker.h"
#include <yuv12.h>
#ifdef FEATURE_ROM_JPEG_ENCODER
#include <jpeg-rom.h>
#endif

/* BMP stores rows as B, G, R. */
static void stacker_swap_rb(uint8_t* row, int w)
{
    for (int i = 0; i < w; i++)
    {
        uint8_t* p = row + (uint32_t)i * 3;
        uint8_t t = p[0];
        p[0] = p[2];
        p[2] = t;
    }
}

int stacker_write_bmp_yuv(const char* path, const uint8_t* yuv, int w, int h)
{
    if (!path || !yuv || w <= 0 || h <= 0 ||
        w > STACKER_MAX_IMAGE_W || h > STACKER_MAX_IMAGE_H)
        return 0;

    int row_size = (w * 3 + 3) & ~3;
    if (row_size <= 0)
        return 0;

    uint32_t image_size = (uint32_t)row_size * (uint32_t)h;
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
    hdr[2] = (uint8_t)(file_size);
    hdr[3] = (uint8_t)(file_size >> 8);
    hdr[4] = (uint8_t)(file_size >> 16);
    hdr[5] = (uint8_t)(file_size >> 24);
    hdr[10] = 54;
    hdr[14] = 40;
    hdr[18] = (uint8_t)w;
    hdr[19] = (uint8_t)(w >> 8);
    hdr[20] = (uint8_t)(w >> 16);
    hdr[21] = (uint8_t)(w >> 24);
    hdr[22] = (uint8_t)h;
    hdr[23] = (uint8_t)(h >> 8);
    hdr[24] = (uint8_t)(h >> 16);
    hdr[25] = (uint8_t)(h >> 24);
    hdr[26] = 1;
    hdr[28] = 24;
    hdr[34] = (uint8_t)(image_size);
    hdr[35] = (uint8_t)(image_size >> 8);
    hdr[36] = (uint8_t)(image_size >> 16);
    hdr[37] = (uint8_t)(image_size >> 24);
    hdr[38] = 0x13;
    hdr[39] = 0x0B;
    hdr[42] = 0x13;
    hdr[43] = 0x0B;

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

        const uint8_t* src = yuv + (uint32_t)y * stride;
        memset(row, 0, row_size);
        yuv12_row_to_rgb(src, row, w);
        stacker_swap_rb(row, w);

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

#ifdef FEATURE_ROM_JPEG_ENCODER
int stacker_write_jpeg_yuv(const char* path, const uint8_t* yuv, int w, int h)
{
    if (!path || !yuv || w <= 0 || h <= 0)
        return 0;

    int w4 = (w + 3) & ~3;
    uint32_t max = 4 * 1024 * 1024;
    uint8_t* raw = malloc(max + 64);
    int from_fio = 0;
    if (!raw)
    {
        raw = fio_malloc(max + 64);
        from_fio = 1;
    }
    if (!raw)
    {
        stacker_logf("jpeg yuv: output allocation failed");
        return 0;
    }

    uint8_t* jpg = (uint8_t*)(((uintptr_t)raw + 31) & ~(uintptr_t)31);
    uint32_t t0 = get_ms_clock_value();
    uint32_t size = 0;
    int r = JPEG_ROM_EUNSAFE;

    for (int i = 0; i < 30 && r == JPEG_ROM_EUNSAFE; i++)
    {
        r = jpeg_rom_encode_yuv(yuv, w4, h, jpg, max, &size);
        if (r == JPEG_ROM_EUNSAFE)
            msleep(100);
    }

    uint32_t dt = get_ms_clock_value() - t0;

    if (r == JPEG_ROM_ETIMEOUT)
    {
        stacker_logf("jpeg yuv: encoder timeout; reboot before retrying");
        stacker_set_warning(MENU_WARN_ADVICE,
                            "JPEG encode timed out; reboot.");
        if (from_fio) fio_free(raw); else free(raw);
        return 0;
    }

    if (r != JPEG_ROM_OK || size == 0)
    {
        stacker_logf("jpeg yuv: encode failed %d (%dx%d)", r, w4, h);
        if (from_fio) fio_free(raw); else free(raw);
        return 0;
    }

    FILE* f = FIO_CreateFile(path);
    if (!f)
    {
        stacker_logf("jpeg yuv: create %s failed", path);
        if (from_fio) fio_free(raw); else free(raw);
        return 0;
    }

    int ok = (FIO_WriteFile(f, jpg, (int)size) == (int)size);
    FIO_CloseFile(f);

    if (!ok)
    {
        FIO_RemoveFile(path);
        stacker_logf("jpeg yuv: write %s failed", path);
        if (from_fio) fio_free(raw); else free(raw);
        return 0;
    }

    stacker_logf("jpeg yuv: %s %d bytes %dx%d (%d ms, src %dx%d)",
                 path, (int)size, w4, h, (int)dt, w, h);
    if (from_fio) fio_free(raw); else free(raw);
    return 1;
}
#endif /* FEATURE_ROM_JPEG_ENCODER */
