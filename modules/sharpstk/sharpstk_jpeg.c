/* EXIF thumbnail extraction, luma conversion and packed YUV12 crop decode. */

#include "sharpstk.h"
#include <mem.h>
#include <yuv12.h>
#include "picojpeg.h"
#include "jpeg_common.h"
#include "exif-thumb.h"
#ifdef FEATURE_ROM_JPEG_DECODER
#include <jpeg-rom-decode.h>
#endif

static uint8_t* sharpstk_scratch_rgb;

/* Luma index inside one packed YUV12 6-byte group: U, Y0, V, Y1, Y2, Y3. */
static const uint8_t sharpstk_yuv_yidx[4] = { 1, 3, 4, 5 };

void sharpstk_yuv_to_luma(const uint8_t* yuv, int stride, int w, int h,
                          uint8_t* luma)
{
    if (!yuv || !luma || stride <= 0 || w <= 0 || h <= 0)
        return;

    for (int y = 0; y < h; y++)
    {
        const uint8_t* src = yuv + (size_t)y * stride;
        uint8_t* dst = luma + (size_t)y * w;

        for (int x = 0; x < w; x += 4)
        {
            size_t off = (size_t)(x >> 2) * 6;
            if (off + 6 > (size_t)stride)
                break;

            int n = w - x;
            if (n > 4)
                n = 4;

            for (int i = 0; i < n; i++)
                dst[x + i] = src[off + sharpstk_yuv_yidx[i]];
        }
    }
}

static void sharpstk_rgb_to_luma(const uint8_t* rgb, int w, int h,
                                 uint8_t* luma)
{
    if (!rgb || !luma || w <= 0 || h <= 0)
        return;

    int npix = w * h;
    for (int i = 0; i < npix; i++)
    {
        int o = i * 3;
        luma[i] = (uint8_t)((77 * rgb[o + 0] + 150 * rgb[o + 1] +
                             29 * rgb[o + 2]) >> 8);
    }
}

/* Convert RGB24 to packed YUV12 in place.  The caller must have at least
 * w*h*3 bytes and w must be a multiple of 4.  The destination is 2-byte
 * aligned when the buffer is (yuv12_alloc always is). */
static void sharpstk_rgb_to_yuv_inplace(uint8_t* rgb, int w, int h)
{
    if (!rgb || w <= 0 || h <= 0 || (w & 3))
        return;

    int row_bytes = (w * 3) / 2;

    for (int y = 0; y < h; y++)
    {
        const uint8_t* src = rgb + (size_t)y * w * 3;
        uint8_t* dst = rgb + (size_t)y * row_bytes;

        for (int x = 0; x < w; x += 4)
        {
            const uint8_t* s = src + (size_t)x * 3;

            int r0 = s[0], g0 = s[1], b0 = s[2];
            int r1 = s[3], g1 = s[4], b1 = s[5];
            int r2 = s[6], g2 = s[7], b2 = s[8];
            int r3 = s[9], g3 = s[10], b3 = s[11];

            int y0 = yuv12_luma(r0, g0, b0);
            int y1 = yuv12_luma(r1, g1, b1);
            int y2 = yuv12_luma(r2, g2, b2);
            int y3 = yuv12_luma(r3, g3, b3);

            int r = (r0 + r1 + r2 + r3 + 2) >> 2;
            int g = (g0 + g1 + g2 + g3 + 2) >> 2;
            int b = (b0 + b1 + b2 + b3 + 2) >> 2;
            int u = yuv12_chroma_u(r, g, b);
            int v = yuv12_chroma_v(r, g, b);

            uint16_t* q = (uint16_t *)(dst + (size_t)(x >> 2) * 6);
            q[0] = (uint16_t)((uint8_t)(int8_t)u | ((uint16_t)y0 << 8));
            q[1] = (uint16_t)((uint8_t)(int8_t)v | ((uint16_t)y1 << 8));
            q[2] = (uint16_t)((uint16_t)y2 | ((uint16_t)y3 << 8));
        }
    }
}

static int sharpstk_ensure_buffers(void)
{
    if (!sharpstk_scratch_rgb)
        sharpstk_scratch_rgb = malloc(SHARPSTK_MAX_THUMB_PIXELS * 3);

    return sharpstk_scratch_rgb != 0;
}

void sharpstk_release_buffers(void)
{
    if (sharpstk_scratch_rgb)
    {
        free(sharpstk_scratch_rgb);
        sharpstk_scratch_rgb = 0;
    }
}

/* ------------------------------------------------------------------------- */
/* picojpeg memory source                                                    */
/* ------------------------------------------------------------------------- */

/* Decode a baseline JPEG into an RGB buffer.  The thumbnail is small
 * (normally 160x120 or 256x192), so it is copied MCU by MCU. */
static int sharpstk_decode_jpeg_rgb(const uint8_t* data, int size,
                                    uint8_t* out, int cap,
                                    int* ow, int* oh)
{
    if (!data || size <= 0 || !out || cap <= 0 || !ow || !oh)
        return -1;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (jpeg_rom_backend_acquire(JPEG_BACKEND_PICO) != JPEG_ROM_DECODE_OK)
        return -20;
#endif

    jpeg_dec_t d;
    int r = jpeg_open(&d, (const uint8_t*)ml_dma_snapshot(data), size, 0);
    if (r != 0)
        return r;

    int w = d.info.m_width;
    int h = d.info.m_height;

    if (w > SHARPSTK_MAX_THUMB_W || h > SHARPSTK_MAX_THUMB_H ||
        (w * h) > SHARPSTK_MAX_THUMB_PIXELS || (w * h * 3) > cap)
        return -2;

    while ((r = jpeg_next(&d)) == 1)
        jpeg_mcu_rgb(&d, out, w, h);

    if (r < 0)
        return r;
    if (jpeg_finish(&d) != 0)
        return -4;

    *ow = w;
    *oh = h;
    return 0;
}

static int sharpstk_read_jpeg_file(const char* path, uint8_t** data, int* size)
{
    if (!path || !data || !size)
        return -1;

    *data = 0;
    *size = 0;

    if (!sharpstk_wait_menu_closed() || sharpstk_shutdown)
        return -1;

    uint32_t fsize = 0;
    if (FIO_GetFileSize(path, &fsize) != 0)
        return -2;
    if (fsize < 4 || fsize > SHARPSTK_MAX_JPEG_BYTES)
        return -3;

    int rsize = 0;
    uint8_t* buf = read_entire_file(path, &rsize);
    if (!buf)
        return -4;

    if ((uint32_t)rsize != fsize || sharpstk_shutdown)
    {
        fio_free(buf);
        return -6;
    }

    *data = buf;
    *size = rsize;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* native ROM decoder                                                        */
/* ------------------------------------------------------------------------- */

#ifdef FEATURE_ROM_JPEG_DECODER
/* Decode a thumbnail JPEG segment with the ROM decoder.  EXIF thumbnails are
 * small; this keeps the whole run on one backend when HW JPEG is ON.  Only
 * the luma plane is returned. */
static int sharpstk_decode_hw_thumb(const uint8_t* data, int size,
                                    uint8_t** luma, int* w, int* h)
{
    if (!data || size <= 0 || !luma || !w || !h)
        return -1;

    *luma = 0;
    *w = 0;
    *h = 0;

    const uint8_t* src = data;
    uint8_t* copy = 0;

    if ((uintptr_t)src & 31u)
    {
        copy = fio_malloc((size_t)size + 32);
        if (!copy)
            return -5;

        src = (uint8_t *)(((uintptr_t)copy + 31u) & ~(uintptr_t)31u);
        memcpy((void*)src, data, size);
    }

    jpeg_rom_image_t img;
    int r = jpeg_rom_decode_buffer_ex(src, size, 1, 1024, 0, &img);
    if (copy)
        fio_free(copy);

    if (r != JPEG_ROM_DECODE_OK)
        return r;

    int iw = img.w;
    int ih = img.h;

    if (iw <= 0 || ih <= 0 ||
        iw > SHARPSTK_MAX_THUMB_W || ih > SHARPSTK_MAX_THUMB_H ||
        (iw * ih) > SHARPSTK_MAX_THUMB_PIXELS)
    {
        jpeg_rom_decode_free(&img);
        return -2;
    }

    uint8_t* out = malloc((size_t)iw * ih);
    if (!out)
    {
        jpeg_rom_decode_free(&img);
        return -5;
    }

    /* The ROM decoder can report a width that is not a multiple of four.
     * Leave the few trailing samples black rather than uninitialized. */
    memset(out, 0, (size_t)iw * ih);
    sharpstk_yuv_to_luma(img.yuv, img.stride, iw, ih, out);
    jpeg_rom_decode_free(&img);

    *luma = out;
    *w = iw;
    *h = ih;
    return 0;
}
#endif

/* ------------------------------------------------------------------------- */
/* Thumbnail extraction                                                      */
/* ------------------------------------------------------------------------- */

int sharpstk_decode_thumbnail_luma(const char* path, uint8_t** luma,
                                   int* w, int* h)
{
    if (!path || !luma || !w || !h)
        return -1;

    *luma = 0;
    *w = 0;
    *h = 0;

    if (!sharpstk_wait_menu_closed())
        return -1;

    exif_scan_t scan;
    int sr = exif_scan_file(path, 1, &scan);
    if (sr != 0)
        return -4;

    /* Preserve the original policy: first thumbnail in IFD order, then the
     * second-SOI fallback. */
    const exif_jpeg_t* pick = 0;
    for (int i = 0; i < scan.count; i++)
    {
        if (scan.jpeg[i].tag == EXIF_TAG_JPEG_IF)
        {
            pick = &scan.jpeg[i];
            break;
        }
    }
    if (!pick)
    {
        for (int i = 0; i < scan.count; i++)
        {
            if (scan.jpeg[i].tag == EXIF_TAG_NONE)
            {
                pick = &scan.jpeg[i];
                break;
            }
        }
    }
    if (!pick)
        return -4;

    uint8_t* jpeg = 0;
    if (exif_read_segment(path, pick->offset, pick->length, &jpeg) != 0)
        return -4;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (sharpstk_hw_jpeg)
    {
        int hr = sharpstk_decode_hw_thumb(jpeg, (int)pick->length, luma, w, h);
        fio_free(jpeg);
        return hr;
    }
#endif

    if (!sharpstk_ensure_buffers())
    {
        fio_free(jpeg);
        sharpstk_release_buffers();
        return -2;
    }

    int r = sharpstk_decode_jpeg_rgb(jpeg, (int)pick->length,
                                     sharpstk_scratch_rgb,
                                     SHARPSTK_MAX_THUMB_PIXELS * 3, w, h);
    fio_free(jpeg);

    if (r != 0)
        return r;

    uint8_t* out = malloc((size_t)*w * *h);
    if (!out)
    {
        *w = 0;
        *h = 0;
        return -5;
    }

    sharpstk_rgb_to_luma(sharpstk_scratch_rgb, *w, *h, out);
    *luma = out;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* full-res crop, scoring, alignment and sharpening                          */
/* ------------------------------------------------------------------------- */

static int sharpstk_parse_jpeg_dims(const uint8_t* b, int n, int* w, int* h)
{
    if (!b || !w || !h || n < 4 || b[0] != 0xFF || b[1] != 0xD8)
        return 0;

    int i = 2;
    while (i + 1 < n)
    {
        if (b[i] != 0xFF)
        {
            i++;
            continue;
        }

        while (i < n && b[i] == 0xFF)
            i++;
        if (i >= n)
            break;

        int marker = b[i++];

        if (marker == 0xD8 || marker == 0xD9 || marker == 0x01 ||
            (marker >= 0xD0 && marker <= 0xD7))
            continue;

        if (i + 2 > n)
            break;

        int seglen = (b[i] << 8) | b[i + 1];
        if (seglen < 2)
            break;

        if (marker == 0xC0 || marker == 0xC1 || marker == 0xC2)
        {
            if (i + 7 > n)
                return 0;
            *h = (b[i + 3] << 8) | b[i + 4];
            *w = (b[i + 5] << 8) | b[i + 6];
            return *w > 0 && *h > 0 && *w <= 20000 && *h <= 20000;
        }

        if (marker == 0xDA)
            break;

        i += seglen;
    }

    return 0;
}

static uint8_t sharpstk_dim_buf[SHARPSTK_JPEG_HEADER_SIZE];

int sharpstk_get_jpeg_size(const char* path, int* w, int* h)
{
    if (!path || !w || !h)
        return -1;

    *w = 0;
    *h = 0;

    if (!sharpstk_wait_menu_closed() || sharpstk_shutdown)
        return -1;

    FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
        return -2;

    int n = FIO_ReadFile(f, sharpstk_dim_buf, SHARPSTK_JPEG_HEADER_SIZE);
    FIO_CloseFile(f);

    if (n < 4)
        return -3;

    const uint8_t* snap = (const uint8_t*)ml_dma_snapshot(sharpstk_dim_buf);

    return sharpstk_parse_jpeg_dims(snap, n, w, h) ? 0 : -4;
}

#ifdef FEATURE_ROM_JPEG_DECODER
static int sharpstk_extract_crop_hw(const char* path,
                                    int cx, int cy, int cw, int ch,
                                    int scale,
                                    uint8_t** yuv, int* ow, int* oh,
                                    int* iw, int* ih)
{
    if (!path || !yuv || !ow || !oh || !iw || !ih)
        return -1;

    *yuv = 0;
    *ow = *oh = 0;
    *iw = *ih = 0;

    if (scale != 1 && scale != 2)
        return -1;

    /* Packed chroma groups are 4 pixels wide. */
    if ((cx & 3) || (cw & 3))
        return -1;

    if (!sharpstk_wait_menu_closed() || sharpstk_shutdown)
        return -1;

    int maxkb = sharpstk_hw_max_kb;
    if (maxkb < 256)
        maxkb = 6144;

    jpeg_rom_image_t img;
    int r = jpeg_rom_decode_file_ex(path, scale, maxkb, 0, &img);
    if (r != JPEG_ROM_DECODE_OK)
    {
        sharpstk_logf("hw crop decode failed %s: %d", path, r);
        return (r == JPEG_ROM_DECODE_EMEM) ? -20 : -30;
    }

    int w = img.w;
    int h = img.h;

    if (w <= 0 || h <= 0 ||
        w > SHARPSTK_MAX_IMAGE_W || h > SHARPSTK_MAX_IMAGE_H)
    {
        jpeg_rom_decode_free(&img);
        return -2;
    }

    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    if (cw <= 0 || ch <= 0)
    {
        jpeg_rom_decode_free(&img);
        return -2;
    }
    if (cx + cw > w) cw = w - cx;
    if (cy + ch > h) ch = h - cy;
    if (cw <= 0 || ch <= 0 || (cw & 3))
    {
        jpeg_rom_decode_free(&img);
        return -2;
    }

    uint32_t row_bytes = (uint32_t)cw * 3u / 2u;
    uint8_t* out = yuv12_alloc((size_t)row_bytes * (uint32_t)ch);
    if (!out)
    {
        jpeg_rom_decode_free(&img);
        return -20;
    }

    for (int y = cy; y < cy + ch; y++)
    {
        if (sharpstk_shutdown)
        {
            yuv12_free(out);
            jpeg_rom_decode_free(&img);
            return -22;
        }

        const uint8_t* src = img.yuv +
            (size_t)y * (uint32_t)img.stride + (size_t)cx * 3u / 2u;
        memcpy(out + (size_t)(y - cy) * row_bytes, src, row_bytes);
    }

    jpeg_rom_decode_free(&img);

    *yuv = out;
    *ow = cw;
    *oh = ch;
    *iw = w;
    *ih = h;
    return 0;
}
#endif

int sharpstk_extract_crop(const char* path, int cx, int cy, int cw, int ch,
                          int scale,
                          uint8_t** yuv, int* ow, int* oh,
                          int* iw, int* ih)
{
    if (!path || !yuv || !ow || !oh || !iw || !ih)
        return -1;

    *yuv = 0;
    *ow = *oh = 0;
    *iw = *ih = 0;

    /* Packed chroma groups are 4 pixels wide. */
    if ((cx & 3) || (cw & 3))
        return -1;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (sharpstk_hw_jpeg)
        return sharpstk_extract_crop_hw(path, cx, cy, cw, ch, scale,
                                        yuv, ow, oh, iw, ih);
#endif

    if (scale != 1)
        return -1;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (jpeg_rom_backend_acquire(JPEG_BACKEND_PICO) != JPEG_ROM_DECODE_OK)
        return -20;
#endif

    uint8_t* data = 0;
    int size = 0;
    int rr = sharpstk_read_jpeg_file(path, &data, &size);
    if (rr)
        return rr;

    if (sharpstk_shutdown)
    {
        fio_free(data);
        return -22;
    }

    jpeg_src_t src;
    src.data = (const uint8_t*)ml_dma_snapshot(data);
    src.size = size;
    src.pos = 0;

    pjpeg_image_info_t info;
    unsigned char status = pjpeg_decode_init(&info, jpeg_common_need_bytes,
                                             &src, 0);
    if (status)
    {
        fio_free(data);
        return -10 - status;
    }

    int w = info.m_width;
    int h = info.m_height;

    if (w <= 0 || h <= 0 || w > SHARPSTK_MAX_IMAGE_W || h > SHARPSTK_MAX_IMAGE_H)
    {
        fio_free(data);
        return -2;
    }

    if (info.m_comps != 1 && info.m_comps != 3)
    {
        fio_free(data);
        return -3;
    }

    int mcu_w = info.m_MCUWidth;
    int mcu_h = info.m_MCUHeight;
    int blocks_x = mcu_w / 8;
    int blocks_y = mcu_h / 8;
    int expected_mcus = info.m_MCUSPerRow * info.m_MCUSPerCol;

    if (mcu_w < 8 || mcu_h < 8 || (mcu_w & 7) || (mcu_h & 7) ||
        blocks_x <= 0 || blocks_y <= 0 || (blocks_x * blocks_y) > 4 ||
        info.m_MCUSPerRow <= 0 || info.m_MCUSPerCol <= 0 ||
        expected_mcus <= 0)
    {
        fio_free(data);
        return -3;
    }

    if (!info.m_pMCUBufR ||
        (info.m_comps == 3 && (!info.m_pMCUBufG || !info.m_pMCUBufB)))
    {
        fio_free(data);
        return -3;
    }

    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    if (cw <= 0 || ch <= 0)
    {
        fio_free(data);
        return -2;
    }
    if (cx + cw > w) cw = w - cx;
    if (cy + ch > h) ch = h - cy;
    if (cw <= 0 || ch <= 0 || (cw & 3))
    {
        fio_free(data);
        return -2;
    }

    /* Decode RGB into a 32-byte-aligned block, then convert the crop to
     * packed YUV12 in place.  Only the first cw*ch*3/2 bytes are used. */
    uint8_t* out = yuv12_alloc((size_t)cw * ch * 3);
    if (!out)
    {
        fio_free(data);
        return -20;
    }

    int decoded_mcus = 0;
    int mcu_counter = 0;

    for (int my = 0; my < info.m_MCUSPerCol; my++)
    {
        for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
        {
            status = pjpeg_decode_mcu();
            if (status == PJPG_NO_MORE_BLOCKS)
            {
                if (decoded_mcus < expected_mcus)
                {
                    yuv12_free(out);
                    fio_free(data);
                    return -4;
                }
                goto decode_done;
            }
            if (status)
            {
                yuv12_free(out);
                fio_free(data);
                return -10 - status;
            }

            decoded_mcus++;

            for (int by = 0; by < blocks_y; by++)
            {
                for (int bx = 0; bx < blocks_x; bx++)
                {
                    int block = by * blocks_x + bx;
                    int off = (info.m_scanType == PJPG_YH1V2)
                            ? (block ? 128 : 0)
                            : block * 64;

                    const uint8_t* R = info.m_pMCUBufR + off;
                    const uint8_t* G = (info.m_comps == 1)
                                     ? info.m_pMCUBufR
                                     : info.m_pMCUBufG;
                    const uint8_t* B = (info.m_comps == 1)
                                     ? info.m_pMCUBufR
                                     : info.m_pMCUBufB;
                    G += off;
                    B += off;

                    int gx = mx * mcu_w + bx * 8;
                    int gy = my * mcu_h + by * 8;

                    for (int y = 0; y < 8; y++)
                    {
                        int py = gy + y;
                        if (py >= h)
                            break;
                        if (py < cy || py >= cy + ch)
                            continue;

                        for (int x = 0; x < 8; x++)
                        {
                            int px = gx + x;
                            if (px >= w)
                                break;
                            if (px < cx || px >= cx + cw)
                                continue;

                            int idx = y * 8 + x;
                            int o = ((py - cy) * cw + (px - cx)) * 3;

                            out[o + 0] = R[idx];
                            out[o + 1] = G[idx];
                            out[o + 2] = B[idx];
                        }
                    }
                }
            }

            if ((++mcu_counter & 0x3F) == 0 && sharpstk_shutdown)
            {
                yuv12_free(out);
                fio_free(data);
                return -22;
            }
        }
    }

decode_done:
    if (decoded_mcus != expected_mcus)
    {
        yuv12_free(out);
        fio_free(data);
        return -4;
    }

    fio_free(data);
    sharpstk_rgb_to_yuv_inplace(out, cw, ch);

    *yuv = out;
    *ow = cw;
    *oh = ch;
    *iw = w;
    *ih = h;
    return 0;
}

static int sharpstk_otsu_threshold(const uint8_t* luma, int stride,
                                   int cx0, int cy0, int cw, int ch,
                                   int polarity_dark)
{
    int hist[256];
    memset(hist, 0, sizeof(hist));

    for (int y = 0; y < ch; y++)
    {
        const uint8_t* row = luma + (cy0 + y) * stride + cx0;
        for (int x = 0; x < cw; x++)
        {
            int v = row[x];
            if (polarity_dark)
                v = 255 - v;
            hist[v]++;
        }
    }

    int npix = cw * ch;
    uint64_t sum = 0;
    for (int i = 0; i < 256; i++)
        sum += (uint64_t)i * hist[i];

    uint64_t sum_b = 0;
    uint64_t w_b = 0;
    uint64_t max_var = 0;
    int best = 0;

    for (int t = 0; t < 256; t++)
    {
        w_b += hist[t];
        if (w_b == 0)
            continue;

        uint64_t w_f = (uint64_t)npix - w_b;
        if (w_f == 0)
            break;

        sum_b += (uint64_t)t * hist[t];

        int m_b = (int)(sum_b / w_b);
        int m_f = (int)((sum - sum_b) / w_f);
        uint64_t diff = (uint64_t)(m_b > m_f ? m_b - m_f : m_f - m_b);
        uint64_t var = w_b * w_f * diff * diff;

        if (var > max_var)
        {
            max_var = var;
            best = t;
        }
    }

    return best;
}

int sharpstk_find_target_bbox(const uint8_t* luma, int w, int h,
                              int cx0, int cy0, int cw, int ch,
                              int polarity_dark, int threshold_pct,
                              int min_area_permille, int max_area_permille,
                              int* x0, int* y0, int* x1, int* y1)
{
    if (!luma || w <= 0 || h <= 0 || !x0 || !y0 || !x1 || !y1)
        return -1;

    if (cx0 < 0)
    {
        cw += cx0;
        cx0 = 0;
    }
    if (cy0 < 0)
    {
        ch += cy0;
        cy0 = 0;
    }
    if (cx0 + cw > w) cw = w - cx0;
    if (cy0 + ch > h) ch = h - cy0;
    if (cw <= 0 || ch <= 0)
        return -1;

    int npix = cw * ch;

    if (threshold_pct < 0) threshold_pct = 0;
    if (threshold_pct > 100) threshold_pct = 100;
    if (min_area_permille < 0) min_area_permille = 0;
    if (max_area_permille > 1000) max_area_permille = 1000;
    if (max_area_permille < min_area_permille)
        max_area_permille = min_area_permille;

    int max_v = 0;
    for (int y = 0; y < ch; y++)
    {
        const uint8_t* row = luma + (cy0 + y) * w + cx0;
        for (int x = 0; x < cw; x++)
        {
            int v = row[x];
            if (polarity_dark)
                v = 255 - v;
            if (v > max_v)
                max_v = v;
        }
    }

    if (max_v < 16)
        return -1;

    int thr;
    if (threshold_pct == 0)
    {
        thr = sharpstk_otsu_threshold(luma, w, cx0, cy0, cw, ch,
                                      polarity_dark);
        if (thr < 1)
            thr = max_v * 2 / 3;
        if (thr < 1)
            thr = 1;
    }
    else
    {
        thr = max_v * threshold_pct / 100;
        if (thr < 1) thr = 1;
        if (thr > 254) thr = 254;
    }

    uint8_t* seen = malloc((size_t)npix);
    int* queue = malloc((size_t)npix * sizeof(int));
    if (seen)
        memset(seen, 0, (size_t)npix);

    if (!seen || !queue)
    {
        /* Fallback: bbox of all pixels above the threshold. */
        int minx = w, miny = h, maxx = -1, maxy = -1;
        int count = 0;

        for (int y = 0; y < ch; y++)
        {
            const uint8_t* row = luma + (cy0 + y) * w + cx0;
            for (int x = 0; x < cw; x++)
            {
                int v = row[x];
                if (polarity_dark)
                    v = 255 - v;
                if (v < thr)
                    continue;

                count++;
                int px = cx0 + x;
                int py = cy0 + y;
                if (px < minx) minx = px;
                if (px > maxx) maxx = px;
                if (py < miny) miny = py;
                if (py > maxy) maxy = py;
            }
        }

        if (seen) free(seen);
        if (queue) free(queue);

        if (maxx < 0)
            return -1;

        int area = count * 1000 / npix;
        if (area < min_area_permille || area > max_area_permille)
            return -1;

        *x0 = minx; *y0 = miny; *x1 = maxx; *y1 = maxy;
        return 0;
    }

    int best_count = 0;
    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;

    for (int p = 0; p < npix; p++)
    {
        int lx0 = p % cw;
        int ly0 = p / cw;
        int v0 = luma[(cy0 + ly0) * w + cx0 + lx0];
        if (polarity_dark)
            v0 = 255 - v0;
        if (v0 < thr || seen[p])
            continue;

        int head = 0;
        int tail = 0;
        queue[tail++] = p;
        seen[p] = 1;

        int count = 0;
        int minx = w, miny = h, maxx = 0, maxy = 0;

        while (head < tail)
        {
            int q = queue[head++];
            int lx = q % cw;
            int ly = q / cw;
            int x = cx0 + lx;
            int y = cy0 + ly;

            count++;
            if (x < minx) minx = x;
            if (x > maxx) maxx = x;
            if (y < miny) miny = y;
            if (y > maxy) maxy = y;

            if (lx > 0)
            {
                int n = q - 1;
                int v = luma[(cy0 + ly) * w + cx0 + lx - 1];
                if (polarity_dark) v = 255 - v;
                if (!seen[n] && v >= thr) { seen[n] = 1; queue[tail++] = n; }
            }
            if (lx + 1 < cw)
            {
                int n = q + 1;
                int v = luma[(cy0 + ly) * w + cx0 + lx + 1];
                if (polarity_dark) v = 255 - v;
                if (!seen[n] && v >= thr) { seen[n] = 1; queue[tail++] = n; }
            }
            if (ly > 0)
            {
                int n = q - cw;
                int v = luma[(cy0 + ly - 1) * w + cx0 + lx];
                if (polarity_dark) v = 255 - v;
                if (!seen[n] && v >= thr) { seen[n] = 1; queue[tail++] = n; }
            }
            if (ly + 1 < ch)
            {
                int n = q + cw;
                int v = luma[(cy0 + ly + 1) * w + cx0 + lx];
                if (polarity_dark) v = 255 - v;
                if (!seen[n] && v >= thr) { seen[n] = 1; queue[tail++] = n; }
            }
        }

        int area = count * 1000 / npix;
        if (area < min_area_permille || area > max_area_permille)
            continue;

        if (count > best_count)
        {
            best_count = count;
            bx0 = minx; by0 = miny; bx1 = maxx; by1 = maxy;
        }
    }

    free(queue);
    free(seen);

    if (best_count < 4)
        return -1;

    *x0 = bx0; *y0 = by0; *x1 = bx1; *y1 = by1;
    return 0;
}

uint32_t sharpstk_score_luma(const uint8_t* luma, int w, int h)
{
    if (!luma || w < 3 || h < 3)
        return 0;

    uint64_t sum = 0;
    uint32_t count = 0;

    for (int y = 1; y + 1 < h; y++)
    {
        for (int x = 1; x + 1 < w; x++)
        {
            int idx = y * w + x;
            int m = luma[idx];
            int lap = 4 * m - luma[idx - 1] - luma[idx + 1] -
                      luma[idx - w] - luma[idx + w];
            if (lap < 0) lap = -lap;
            sum += (uint32_t)lap;
            count++;
        }
    }

    if (!count)
        return 0;

    return (uint32_t)(sum / count);
}

int sharpstk_centroid_luma(const uint8_t* luma, int w, int h,
                           int* cx_q8, int* cy_q8)
{
    if (!luma || w <= 0 || h <= 0 || !cx_q8 || !cy_q8)
        return -1;

    int npix = w * h;
    int max_luma = 0;
    for (int i = 0; i < npix; i++)
    {
        if (luma[i] > max_luma)
            max_luma = luma[i];
    }

    int thr = max_luma / 2;
    if (thr < 48) thr = 48;

    uint64_t sw = 0;
    uint64_t sx = 0;
    uint64_t sy = 0;

    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            int v = luma[y * w + x];
            if (v <= thr)
                continue;

            int weight = v - thr;
            sw += (uint32_t)weight;
            sx += (uint64_t)x * (uint32_t)weight;
            sy += (uint64_t)y * (uint32_t)weight;
        }
    }

    if (sw < 256)
        return -1;

    *cx_q8 = (int)((sx * 256 + sw / 2) / sw);
    *cy_q8 = (int)((sy * 256 + sw / 2) / sw);
    return 0;
}

static int sharpstk_roi_dims(int w, int h, int search,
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

static uint32_t sharpstk_sad_roi(const uint8_t* ref, const uint8_t* cur,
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

int sharpstk_make_ref_roi(const uint8_t* luma, int w, int h, int search,
                          uint8_t** roi, int* rw, int* rh, int* rx, int* ry)
{
    if (!luma || !roi || !rw || !rh || !rx || !ry)
        return -1;

    *roi = 0;
    *rw = *rh = *rx = *ry = 0;

    if (!sharpstk_roi_dims(w, h, search, rw, rh, rx, ry))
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

int sharpstk_align_correlation(const uint8_t* luma, int w, int h,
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

    /* Reject a flat reference ROI: correlation would be meaningless. */
    uint32_t grad = 0;
    int gcount = 0;
    for (int y = 0; y < rh; y++)
    {
        const uint8_t* p = ref + y * rw;
        for (int x = 0; x + 1 < rw; x++)
        {
            int d = (int)p[x + 1] - (int)p[x];
            if (d < 0) d = -d;
            grad += (uint32_t)d;
            gcount++;
        }
    }

    if (gcount <= 0 || grad / gcount < 3)
        return -1;

    uint32_t best = 0xFFFFFFFF;
    int bx = 0, by = 0;

    for (int sy = -search; sy <= search; sy++)
    {
        for (int sx = -search; sx <= search; sx++)
        {
            uint32_t sad = sharpstk_sad_roi(ref, luma, rw, rh, w,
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

    /* If the best shift is no better than zero shift, let the centroid
     * handle the residual; this avoids locking onto noise. */
    uint32_t sad0 = sharpstk_sad_roi(ref, luma, rw, rh, w, rx, ry);
    if (best >= sad0)
        return -1;

    uint32_t l = sharpstk_sad_roi(ref, luma, rw, rh, w, rx + bx - 1, ry + by);
    uint32_t r = sharpstk_sad_roi(ref, luma, rw, rh, w, rx + bx + 1, ry + by);
    uint32_t u = sharpstk_sad_roi(ref, luma, rw, rh, w, rx + bx, ry + by - 1);
    uint32_t d = sharpstk_sad_roi(ref, luma, rw, rh, w, rx + bx, ry + by + 1);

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

static inline int sharpstk_yuv_y(const uint8_t* yuv, int stride, int w, int h,
                                 int x, int y)
{
    if (x < 0) x = 0;
    else if (x >= w) x = w - 1;
    if (y < 0) y = 0;
    else if (y >= h) y = h - 1;

    const uint8_t* p = yuv + (size_t)y * stride + (size_t)(x >> 2) * 6;
    return p[sharpstk_yuv_yidx[x & 3]];
}

static inline void sharpstk_yuv_set_y(uint8_t* yuv, int stride, int x, int y,
                                      int v)
{
    uint8_t* p = yuv + (size_t)y * stride + (size_t)(x >> 2) * 6;
    p[sharpstk_yuv_yidx[x & 3]] = (uint8_t)v;
}

/* 1/nws in Q16.  The weighted average is (a*ws + v*ew) / nws, so this
 * removes the per-pixel integer division on the ARM9.  The weighted sum is
 * at most nws*255 and the reciprocal is 65536/nws, so the product stays
 * near 16.7 million, well inside 32 bits.  Magnitude is used so signed
 * chroma also fits. */
static uint32_t sharpstk_recip[256];
static int sharpstk_recip_ready;

static void sharpstk_recip_init(void)
{
    if (sharpstk_recip_ready)
        return;

    for (int i = 1; i < 256; i++)
        sharpstk_recip[i] = (65536u + (uint32_t)i / 2u) / (uint32_t)i;

    sharpstk_recip_ready = 1;
}

static inline int sharpstk_blend_value(int acc, int val, int ws, int ew,
                                       int nws)
{
    if (ws <= 0)
        return val;

    int sum = acc * ws + val * ew;
    uint32_t mag = (sum < 0) ? (uint32_t)(-sum) : (uint32_t)sum;
    uint32_t out = (mag * sharpstk_recip[nws] + 32768u) >> 16;

    return (sum < 0) ? -(int)out : (int)out;
}

void sharpstk_blend_crop(uint8_t* acc, uint8_t* weight, int w, int h,
                         const uint8_t* cur, int cur_w, int cur_h,
                         int dx_q8, int dy_q8, int frame_weight, int force)
{
    if (!acc || !weight || !cur || w <= 0 || h <= 0 ||
        cur_w <= 0 || cur_h <= 0 || (w & 3) || (cur_w & 3))
        return;

    if (frame_weight < 1) frame_weight = 1;
    if (frame_weight > 255) frame_weight = 255;

    sharpstk_recip_init();

    int acc_stride = (w * 3) / 2;
    int cur_stride = (cur_w * 3) / 2;
    int cur_groups = cur_w >> 2;

    for (int y = 0; y < h; y++)
    {
        int sy_q8 = (y << 8) + dy_q8;
        int sy = sy_q8 >> 8;
        int fy = sy_q8 & 255;

        if (sy < 0) { sy = 0; fy = 0; }
        else if (sy >= cur_h - 1) { sy = cur_h - 1; fy = 0; }

        int sy1 = sy + 1;
        if (sy1 >= cur_h) sy1 = cur_h - 1;

        int wy0 = 256 - fy;
        const uint8_t* row0 = cur + (size_t)sy * cur_stride;
        const uint8_t* row1 = cur + (size_t)sy1 * cur_stride;

        for (int x = 0; x < w; x += 4)
        {
            /* Chroma is one sample per 4-pixel group.  Map the output group
             * origin to the source group origin and interpolate at that
             * reduced resolution. */
            int sg_q8 = ((x << 8) + dx_q8) >> 2;
            int sg = sg_q8 >> 8;
            int fg = sg_q8 & 255;

            if (sg < 0) { sg = 0; fg = 0; }
            else if (sg >= cur_groups - 1)
            {
                sg = cur_groups - 1;
                fg = 0;
            }

            int sg1 = sg + 1;
            if (sg1 >= cur_groups) sg1 = cur_groups - 1;

            int wx0 = 256 - fg;
            const uint8_t* p00 = row0 + (size_t)sg * 6;
            const uint8_t* p10 = row0 + (size_t)sg1 * 6;
            const uint8_t* p01 = row1 + (size_t)sg * 6;
            const uint8_t* p11 = row1 + (size_t)sg1 * 6;

            int u = (int8_t)p00[0] * wx0 * wy0 +
                    (int8_t)p10[0] * fg * wy0 +
                    (int8_t)p01[0] * wx0 * fy +
                    (int8_t)p11[0] * fg * fy;
            int v = (int8_t)p00[2] * wx0 * wy0 +
                    (int8_t)p10[2] * fg * wy0 +
                    (int8_t)p01[2] * wx0 * fy +
                    (int8_t)p11[2] * fg * fy;

            u = (u + (1 << 15)) >> 16;
            v = (v + (1 << 15)) >> 16;

            if (u < -128) u = -128;
            if (u > 127) u = 127;
            if (v < -128) v = -128;
            if (v > 127) v = 127;

            int wuv = 0;
            for (int i = 0; i < 4; i++)
                wuv += weight[y * w + x + i];
            wuv = (wuv + 2) >> 2;

            int nwuv = wuv + frame_weight;
            if (nwuv > 255) nwuv = 255;
            int ewuv = nwuv - wuv;

            uint8_t* a = acc + (size_t)y * acc_stride + (size_t)(x >> 2) * 6;

            if (wuv <= 0 || ewuv > 0)
            {
                int uo = wuv <= 0 ? u : sharpstk_blend_value(
                    (int8_t)a[0], u, wuv, ewuv, nwuv);
                int vo = wuv <= 0 ? v : sharpstk_blend_value(
                    (int8_t)a[2], v, wuv, ewuv, nwuv);

                a[0] = (uint8_t)(int8_t)uo;
                a[2] = (uint8_t)(int8_t)vo;
            }

            for (int i = 0; i < 4; i++)
            {
                int px = x + i;
                int sx_q8 = (px << 8) + dx_q8;
                int sx = sx_q8 >> 8;
                int fx = sx_q8 & 255;

                if (sx < 0) { sx = 0; fx = 0; }
                else if (sx >= cur_w - 1)
                {
                    sx = cur_w - 1;
                    fx = 0;
                }

                int sx1 = sx + 1;
                if (sx1 >= cur_w) sx1 = cur_w - 1;

                int y00 = sharpstk_yuv_y(cur, cur_stride, cur_w, cur_h,
                                         sx, sy);
                int y10 = sharpstk_yuv_y(cur, cur_stride, cur_w, cur_h,
                                         sx1, sy);
                int y01 = sharpstk_yuv_y(cur, cur_stride, cur_w, cur_h,
                                         sx, sy1);
                int y11 = sharpstk_yuv_y(cur, cur_stride, cur_w, cur_h,
                                         sx1, sy1);
                int ywx0 = 256 - fx;

                int yv = (y00 * ywx0 * wy0 +
                          y10 * fx * wy0 +
                          y01 * ywx0 * fy +
                          y11 * fx * fy + (1 << 15)) >> 16;

                int idx = y * w + px;
                int ws = force ? 0 : weight[idx];
                int nws = ws + frame_weight;
                if (nws > 255) nws = 255;
                int ew = nws - ws;

                if (ws <= 0 || ew > 0)
                {
                    int yo = ws <= 0 ? yv : sharpstk_blend_value(
                        a[sharpstk_yuv_yidx[i]], yv, ws, ew, nws);
                    a[sharpstk_yuv_yidx[i]] = (uint8_t)yo;
                }

                weight[idx] = (uint8_t)nws;
            }
        }
    }
}

int sharpstk_unsharp_yuv(uint8_t* yuv, int w, int h, int amount)
{
    if (!yuv || w < 3 || h < 3 || amount <= 0 || (w & 3))
        return 0;

    if (amount > 100) amount = 100;

    uint8_t* luma = malloc((size_t)w * h);
    if (!luma)
        return 0;

    int stride = (w * 3) / 2;
    sharpstk_yuv_to_luma(yuv, stride, w, h, luma);

    int amount_q8 = amount * 256 / 100;

    for (int y = 0; y < h; y++)
    {
        int y0 = (y > 0) ? y - 1 : y;
        int y1 = (y + 1 < h) ? y + 1 : y;

        for (int x = 0; x < w; x++)
        {
            int x0 = (x > 0) ? x - 1 : x;
            int x1 = (x + 1 < w) ? x + 1 : x;

            int sum = luma[y0 * w + x0] + luma[y0 * w + x] +
                      luma[y0 * w + x1] + luma[y * w + x0] +
                      luma[y * w + x] + luma[y * w + x1] +
                      luma[y1 * w + x0] + luma[y1 * w + x] +
                      luma[y1 * w + x1];

            /* 1/9 in Q16, computed once per pixel instead of a division. */
            int blur = (sum * 7281 + 32768) >> 16;
            int delta = luma[y * w + x] - blur;
            int v = luma[y * w + x] + ((delta * amount_q8) >> 8);

            if (v < 0) v = 0;
            if (v > 255) v = 255;

            sharpstk_yuv_set_y(yuv, stride, x, y, v);
        }
    }

    free(luma);
    return 1;
}
