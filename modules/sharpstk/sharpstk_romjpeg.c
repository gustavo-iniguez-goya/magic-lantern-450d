/* Optional JPEG output for sharpstk, using the 450D ROM hardware encoder. */

#include "sharpstk.h"
#include <jpeg-rom.h>

#ifdef FEATURE_ROM_JPEG_ENCODER

#define SHARPSTK_JPEG_MAX_BYTES (4 * 1024 * 1024)

static void sharpstk_jpeg_warn(const char* msg)
{
    sharpstk_set_warning(MENU_WARN_ADVICE, "%s", msg);
}

int sharpstk_write_jpeg(const char* path, uint8_t* yuv, int w, int h)
{
    if (!path || !yuv || w <= 0 || h <= 0 || (w & 3) ||
        ((uintptr_t)yuv & 31u))
    {
        sharpstk_logf("jpeg: invalid input buffer or width");
        return 0;
    }

    uint8_t* raw = malloc(SHARPSTK_JPEG_MAX_BYTES + 64);
    int from_fio = 0;
    if (!raw)
    {
        raw = fio_malloc(SHARPSTK_JPEG_MAX_BYTES + 64);
        from_fio = 1;
    }
    if (!raw)
    {
        sharpstk_logf("jpeg: output allocation failed");
        return 0;
    }

    uint8_t* jpg = (uint8_t *)(((uintptr_t)raw + 31u) & ~(uintptr_t)31u);
    uint32_t t0 = get_ms_clock_value();
    uint32_t size = 0;
    int r = JPEG_ROM_EUNSAFE;

    /* The encoder may still be flushing the previous capture/job. */
    for (int i = 0; i < 30 && r == JPEG_ROM_EUNSAFE; i++)
    {
        r = jpeg_rom_encode_yuv(yuv, w, h, jpg,
                                SHARPSTK_JPEG_MAX_BYTES, &size);
        if (r == JPEG_ROM_EUNSAFE)
            msleep(100);
    }

    uint32_t dt = get_ms_clock_value() - t0;

    if (r == JPEG_ROM_ETIMEOUT)
    {
        sharpstk_logf("jpeg: encoder timeout; reboot before retrying");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "JPEG encode timed out; reboot.");
        if (from_fio) fio_free(raw); else free(raw);
        return 0;
    }

    if (r != JPEG_ROM_OK || size == 0)
    {
        sharpstk_logf("jpeg: encode failed %d (%dx%d)", r, w, h);
        if (from_fio) fio_free(raw); else free(raw);
        return 0;
    }

    FILE* f = FIO_CreateFile(path);
    if (!f)
    {
        sharpstk_logf("jpeg: create %s failed", path);
        if (from_fio) fio_free(raw); else free(raw);
        return 0;
    }

    int ok = (FIO_WriteFile(f, jpg, (int)size) == (int)size);
    FIO_CloseFile(f);

    if (!ok)
    {
        FIO_RemoveFile(path);
        sharpstk_logf("jpeg: write %s failed", path);
        if (from_fio) fio_free(raw); else free(raw);
        return 0;
    }

    sharpstk_logf("jpeg: %s %d bytes %dx%d (%d ms)",
                  path, (int)size, w, h, (int)dt);

    if (from_fio) fio_free(raw); else free(raw);
    return 1;
}

#endif /* FEATURE_ROM_JPEG_ENCODER */
