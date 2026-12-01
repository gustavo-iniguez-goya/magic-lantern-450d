/**
 * Decode one JPEG/CR2 for imgview.
 *
 * Order: ROM full image -> ROM embedded thumbnail -> picojpeg (1/8).
 * A picojpeg fallback is one-way for the boot; the core guard then refuses
 * every later ROM acquire until reboot.
 */

#include <dryos.h>
#include <fio-ml.h>
#include <mem.h>
#include <string.h>
#include <stdio.h>

#include "imgview.h"

#ifdef FEATURE_ROM_JPEG_DECODER

#include "picojpeg.h"
#include "jpeg_common.h"
#include "exif-thumb.h"

static int imgview_is_cr2(const char* path)
{
    if (!path)
        return 0;

    int n = (int)strlen(path);
    if (n < 5 || path[n - 4] != '.')
        return 0;

    char a = path[n - 3];
    char b = path[n - 2];
    char c = path[n - 1];

    return (a == 'c' || a == 'C') && (b == 'r' || b == 'R') &&
           (c == '2' || c == '2');
}

static int imgview_scale_retry(int rc)
{
    return rc == JPEG_ROM_DECODE_EMEM || rc == JPEG_ROM_DECODE_ESCALE;
}

/* The packed YUV output is only valid as 4-pixel groups.  The decoder
 * requires an even width, but a foreign JPEG can land on an even width that
 * is not a multiple of four; reject that and let the fallback handle it. */
static int imgview_yuv_ok(const jpeg_rom_image_t* img)
{
    if (!img || !img->yuv || img->w < 4 || img->h < 1)
        return 0;
    if (img->w & 3)
        return 0;
    if (img->stride < img->w * 3 / 2)
        return 0;
    return 1;
}

static int imgview_scale_list(int scale, int* out, int max)
{
    int n = 0;

    if (scale == 1)
    {
        if (n < max) out[n++] = 1;
        if (n < max) out[n++] = 2;
        if (n < max) out[n++] = 4;
        if (n < max) out[n++] = 8;
        if (n < max) out[n++] = 0;
    }
    else if (scale == 2)
    {
        if (n < max) out[n++] = 2;
        if (n < max) out[n++] = 4;
        if (n < max) out[n++] = 8;
        if (n < max) out[n++] = 0;
    }
    else if (scale == 4)
    {
        if (n < max) out[n++] = 4;
        if (n < max) out[n++] = 8;
        if (n < max) out[n++] = 0;
    }
    else if (scale == 8)
    {
        if (n < max) out[n++] = 8;
        if (n < max) out[n++] = 0;
    }
    else
    {
        if (n < max) out[n++] = 0;
    }

    return n;
}

static int imgview_rom_file(const char* path, int scale, int max_kb,
                            unsigned flags, jpeg_rom_image_t* out)
{
    int scales[5];
    int n = imgview_scale_list(scale, scales, COUNT(scales));
    int last = JPEG_ROM_DECODE_EINVAL;

    for (int i = 0; i < n; i++)
    {
        int rc = jpeg_rom_decode_file_ex(path, scales[i], max_kb, flags, out);
        if (rc == JPEG_ROM_DECODE_OK)
            return rc;

        last = rc;
        if (!imgview_scale_retry(rc))
            break;
    }

    return last;
}

static int imgview_rom_buf(const uint8_t* data, int size, int scale,
                           int max_kb, unsigned flags, jpeg_rom_image_t* out)
{
    int scales[5];
    int n = imgview_scale_list(scale, scales, COUNT(scales));
    int last = JPEG_ROM_DECODE_EINVAL;

    for (int i = 0; i < n; i++)
    {
        int rc = jpeg_rom_decode_buffer_ex(data, size, scales[i], max_kb,
                                           flags, out);
        if (rc == JPEG_ROM_DECODE_OK)
            return rc;

        last = rc;
        if (!imgview_scale_retry(rc))
            break;
    }

    return last;
}

/* The ROM decoder expects a 32-byte aligned source.  exif_read_segment()
 * returns an FIO buffer whose alignment is not guaranteed. */
static int imgview_rom_buf_aligned(const uint8_t* data, int size, int scale,
                                   int max_kb, unsigned flags,
                                   jpeg_rom_image_t* out)
{
    const uint8_t* src = data;
    uint8_t* copy = 0;

    if ((uintptr_t)src & 31u)
    {
        copy = fio_malloc((size_t)size + 32);
        if (!copy)
            return JPEG_ROM_DECODE_EMEM;

        src = (const uint8_t*)(((uintptr_t)copy + 31u) & ~(uintptr_t)31u);
        memcpy((void*)src, data, size);
    }

    int rc = imgview_rom_buf(src, size, scale, max_kb, flags, out);
    if (copy)
        fio_free(copy);

    return rc;
}

static const exif_jpeg_t* imgview_exif_pick(const exif_scan_t* scan,
                                            int want_small)
{
    const exif_jpeg_t* pick = 0;

    /* Prefer a tagged IFD0/IFD1 preview.  The SOI fallback can be an
     * unrelated JPEG inside the header window, so only use it when no
     * tagged candidate exists. */
    for (int i = 0; i < scan->count; i++)
    {
        const exif_jpeg_t* j = &scan->jpeg[i];

        if (j->length == 0 || j->ifd > 1 || j->count != 1)
            continue;
        if (j->tag != EXIF_TAG_JPEG_IF && j->tag != EXIF_TAG_STRIP)
            continue;

        if (!pick)
        {
            pick = j;
            continue;
        }

        if (want_small)
        {
            if (j->length < pick->length)
                pick = j;
        }
        else
        {
            if (j->length > pick->length)
                pick = j;
        }
    }

    if (pick)
        return pick;

    for (int i = 0; i < scan->count; i++)
    {
        const exif_jpeg_t* j = &scan->jpeg[i];

        if (j->length == 0 || j->tag != EXIF_TAG_NONE)
            continue;

        if (!pick)
        {
            pick = j;
            continue;
        }

        if (want_small)
        {
            if (j->length < pick->length)
                pick = j;
        }
        else
        {
            if (j->length > pick->length)
                pick = j;
        }
    }

    return pick;
}

static int imgview_rom_cr2(const char* path, int scale, int max_kb,
                           unsigned flags, jpeg_rom_image_t* out)
{
    exif_scan_t scan;
    if (exif_scan_file(path, 1, &scan) != 0)
        return -1;

    const exif_jpeg_t* pick = imgview_exif_pick(&scan, 0);
    if (!pick)
        return -1;

    uint8_t* seg = 0;
    if (exif_read_segment(path, pick->offset, pick->length, &seg) != 0)
        return -1;

    int rc = imgview_rom_buf_aligned(seg, (int)pick->length, scale, max_kb,
                                     flags, out);
    fio_free(seg);
    return rc;
}

static int imgview_rom_thumb(const char* path, int max_kb, unsigned flags,
                             jpeg_rom_image_t* out)
{
    exif_scan_t scan;
    if (exif_scan_file(path, 1, &scan) != 0)
        return -1;

    const exif_jpeg_t* pick = imgview_exif_pick(&scan, 1);
    if (!pick)
        return -1;

    uint8_t* seg = 0;
    if (exif_read_segment(path, pick->offset, pick->length, &seg) != 0)
        return -1;

    /* Scale 0 lets the decoder fit the thumbnail even when the only
     * candidate is a large embedded preview. */
    int rc = imgview_rom_buf_aligned(seg, (int)pick->length, 0, max_kb, flags,
                                     out);
    fio_free(seg);
    return rc;
}

static int imgview_pico_data(const uint8_t* data, int size,
                             imgview_image_t* out)
{
    if (!data || size <= 0)
        return -1;

    jpeg_dec_t d;
    int r = jpeg_open(&d, (const uint8_t*)ml_dma_snapshot(data), size, 1);
    if (r != 0)
        return r;

    int w = d.info.m_MCUSPerRow * d.blocks_x;
    int h = d.info.m_MCUSPerCol * d.blocks_y;

    if (w <= 0 || h <= 0 || w > 1280 || h > 1024 ||
        ((long)w * h) > 1200000L)
        return -2;

    uint8_t* rgb = malloc((size_t)w * (size_t)h * 3);
    if (!rgb)
        return -20;

    int yield = 0;
    while ((r = jpeg_next(&d)) == 1)
    {
        jpeg_mcu_rgb8(&d, rgb, w, h);

        if (++yield >= 512)
        {
            yield = 0;
            if (imgview_shutdown)
            {
                free(rgb);
                return -99;
            }
            msleep(1);
        }
    }

    if (r < 0 || jpeg_finish(&d) != 0)
    {
        free(rgb);
        return (r < 0) ? r : -4;
    }

    out->kind = IMGVIEW_SRC_RGB;
    out->rgb = rgb;
    out->w = w;
    out->h = h;
    out->scale = 8;
    out->fallback = 1;
    return 0;
}

static int imgview_pico_path(const char* path, int cr2,
                             imgview_image_t* out)
{
    if (cr2)
    {
        exif_scan_t scan;
        if (exif_scan_file(path, 1, &scan) != 0)
            return -1;

        const exif_jpeg_t* pick = imgview_exif_pick(&scan, 0);
        if (!pick)
            return -1;

        uint8_t* seg = 0;
        if (exif_read_segment(path, pick->offset, pick->length, &seg) != 0)
            return -1;

        int rc = imgview_pico_data(seg, (int)pick->length, out);
        fio_free(seg);
        return rc;
    }

    int size = 0;
    uint8_t* data = read_entire_file(path, &size);
    if (!data)
    {
        /* read_entire_file() returns NULL both for a missing/unreadable file
         * and for a failed buffer allocation.  The path came from a directory
         * scan, so a file that exists but could not be buffered is a memory
         * failure, not an invalid request. */
        uint32_t fsize = 0;
        if (FIO_GetFileSize(path, &fsize) == 0 && fsize > 0)
            return JPEG_ROM_DECODE_EMEM;
        return -1;
    }
    if (size <= 0)
        return -1;

    int rc = imgview_pico_data(data, size, out);
    fio_free(data);
    return rc;
}

int imgview_decode(const char* path, int scale, int max_kb,
                   int allow_fallback, unsigned flags, imgview_image_t* out)
{
    if (!path || !out)
        return -1;

    memset(out, 0, sizeof(*out));

    if (max_kb < IMGVIEW_MIN_KB)
        max_kb = IMGVIEW_MIN_KB;
    if (max_kb > IMGVIEW_MAX_KB)
        max_kb = IMGVIEW_MAX_KB;

    int cr2 = imgview_is_cr2(path);
    int backend = jpeg_rom_backend_current();
    int use_pico = (backend == JPEG_BACKEND_PICO);
    int rc = -1;

    if (!use_pico)
    {
        if (cr2)
            rc = imgview_rom_cr2(path, scale, max_kb, flags, &out->img);
        else
            rc = imgview_rom_file(path, scale, max_kb, flags, &out->img);

        if (rc == JPEG_ROM_DECODE_OK && imgview_yuv_ok(&out->img))
        {
            out->kind = IMGVIEW_SRC_YUV;
            out->w = out->img.w;
            out->h = out->img.h;
            out->scale = out->img.scale;
            out->fallback = 0;
            return 0;
        }

        if (rc == JPEG_ROM_DECODE_OK)
        {
            imgview_logf("rom layout unusable %dx%d stride=%d",
                         out->img.w, out->img.h, out->img.stride);
            jpeg_rom_decode_free(&out->img);
            rc = JPEG_ROM_DECODE_ESIZE;
        }

        imgview_logf("rom fail rc=%d path=%s retry=%d",
                     rc, path, jpeg_rom_decode_can_retry());

        if (rc == JPEG_ROM_DECODE_EUNSAFE || rc == JPEG_ROM_DECODE_EBUSY)
            return rc;

        if (rc == JPEG_ROM_DECODE_ESWITCH)
        {
            use_pico = 1;
        }
        else
        {
            if (jpeg_rom_decode_can_retry())
            {
                int trc = imgview_rom_thumb(path, max_kb, flags, &out->img);
                if (trc == JPEG_ROM_DECODE_OK && imgview_yuv_ok(&out->img))
                {
                    out->kind = IMGVIEW_SRC_YUV;
                    out->w = out->img.w;
                    out->h = out->img.h;
                    out->scale = out->img.scale;
                    out->fallback = 0;
                    imgview_logf("rom thumb ok %dx%d scale=%d",
                                 out->w, out->h, out->scale);
                    return 0;
                }

                if (trc == JPEG_ROM_DECODE_OK)
                {
                    imgview_logf("thumb layout unusable %dx%d",
                                 out->img.w, out->img.h);
                    jpeg_rom_decode_free(&out->img);
                    trc = JPEG_ROM_DECODE_ESIZE;
                }

                if (trc == JPEG_ROM_DECODE_EUNSAFE ||
                    trc == JPEG_ROM_DECODE_EBUSY)
                    return trc;

                imgview_logf("rom thumb fail rc=%d retry=%d",
                             trc, jpeg_rom_decode_can_retry());
            }

            /* Out of memory is not a codec limitation: picojpeg would need the
             * same source buffer plus an RGB frame, and switching the backend
             * is one-way until reboot.  Latch pico only for format/size
             * failures, so a later image (or recovered heap) can still use the
             * ROM decoder. */
            if (rc == JPEG_ROM_DECODE_EMEM)
            {
                imgview_logf("rom out of memory; pico fallback not latched");
                return rc;
            }

            if (!allow_fallback)
                return rc;

            if (!jpeg_rom_decode_can_retry())
            {
                imgview_logf("fallback blocked: engine stuck");
                return rc;
            }

            int brc = jpeg_rom_backend_fallback_pico();
            if (brc != JPEG_ROM_DECODE_OK)
            {
                imgview_logf("fallback refused rc=%d", brc);
                return rc;
            }

            imgview_logf("pico fallback; backend=pico; reboot for ROM modules");
            use_pico = 1;
        }
    }

    if (use_pico)
    {
        int prc = imgview_pico_path(path, cr2, out);
        if (prc == JPEG_ROM_DECODE_OK || prc == 0)
        {
            imgview_logf("pico ok %dx%d scale=8", out->w, out->h);
            return 0;
        }

        imgview_logf("pico fail rc=%d path=%s", prc, path);
        return prc;
    }

    return rc;
}

void imgview_image_free(imgview_image_t* img)
{
    if (!img)
        return;

    if (img->kind == IMGVIEW_SRC_YUV)
        jpeg_rom_decode_free(&img->img);
    else if (img->kind == IMGVIEW_SRC_RGB && img->rgb)
        free(img->rgb);

    memset(img, 0, sizeof(*img));
}

#else /* !FEATURE_ROM_JPEG_DECODER */

int imgview_decode(const char* path, int scale, int max_kb,
                   int allow_fallback, unsigned flags, imgview_image_t* out)
{
    (void)path;
    (void)scale;
    (void)max_kb;
    (void)allow_fallback;
    (void)flags;

    if (out)
        memset(out, 0, sizeof(*out));

    return -1;
}

void imgview_image_free(imgview_image_t* img)
{
    if (img)
        memset(img, 0, sizeof(*img));
}

#endif
