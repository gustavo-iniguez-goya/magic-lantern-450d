/**
 * pano_jpeg - EXIF thumbnail extraction, picojpeg wrapper and edge mask.
 *
 * Reads a still (JPEG or CR2) and keeps only a small sparse edge mask of the
 * image area.  The luma plane is temporary; the mask is what the ghost uses.
 */

#include "pano.h"
#include "picojpeg.h"
#include "jpeg_common.h"
#include "exif-thumb.h"
#ifdef FEATURE_ROM_JPEG_DECODER
#include <jpeg-rom-decode.h>
#endif

/* ------------------------------------------------------------------------- */
/* buffers                                                                   */
/* ------------------------------------------------------------------------- */

static uint8_t* pano_header_buf;
static uint8_t* pano_scratch_buf;

static int pano_ensure_buffers(void)
{
    if (!pano_header_buf)
        pano_header_buf = fio_malloc(PANO_HEADER_BUF_SIZE);
    if (!pano_scratch_buf)
#ifdef FEATURE_ROM_JPEG_DECODER
        pano_scratch_buf = malloc(PANO_HW_MAX_PIXELS);
#else
        pano_scratch_buf = malloc(PANO_MAX_THUMB_PIXELS);
#endif

    return pano_header_buf && pano_scratch_buf;
}

void pano_jpeg_release_buffers(void)
{
    if (pano_header_buf)
    {
        fio_free(pano_header_buf);
        pano_header_buf = 0;
    }
    if (pano_scratch_buf)
    {
        free(pano_scratch_buf);
        pano_scratch_buf = 0;
    }
}

void pano_frame_free(pano_frame_t* frame)
{
    if (!frame)
        return;

    if (frame->edge)
    {
        free(frame->edge);
        frame->edge = 0;
    }
    if (frame->luma)
    {
        free(frame->luma);
        frame->luma = 0;
    }
    frame->w = 0;
    frame->h = 0;
    frame->lw = 0;
    frame->lh = 0;
}

/* ------------------------------------------------------------------------- */
/* small picojpeg memory source                                              */
/* ------------------------------------------------------------------------- */

/* Decode a baseline JPEG into an 8-bit luma plane.  `data` must be
 * CPU-visible. */
static int pano_decode_jpeg(const uint8_t* data, int size,
                            uint8_t* out, int cap, int* ow, int* oh)
{
    if (!data || size <= 0 || !out || cap <= 0 || !ow || !oh)
        return -1;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (jpeg_rom_backend_acquire(JPEG_BACKEND_PICO) != JPEG_ROM_DECODE_OK)
    {
        pano_logf("picojpeg: hardware decoder already used this boot");
        return -30;
    }
#endif

    jpeg_dec_t d;
    int r = jpeg_open(&d, (const uint8_t*)ml_dma_snapshot(data), size, 0);
    if (r != 0)
        return r;

    int w = d.info.m_width;
    int h = d.info.m_height;

    if (w > PANO_MAX_THUMB_W || h > PANO_MAX_THUMB_H || (w * h) > cap)
        return -2;

    while ((r = jpeg_next(&d)) == 1)
        jpeg_mcu_luma(&d, out, w, h);

    if (r < 0)
        return r;
    if (jpeg_finish(&d) != 0)
        return -4;

    *ow = w;
    *oh = h;
    return 0;
}

static int pano_read_header(const char* path, uint32_t* file_size)
{
    if (!path || !pano_header_buf || !file_size)
        return -1;

    if (!pano_wait_menu_closed())
        return -1;

    *file_size = 0;

    if (FIO_GetFileSize(path, file_size) != 0)
        return -2;

    if (*file_size < 4)
        return -3;

    FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
        return -4;

    int total = 0;
    uint32_t want = *file_size;
    if (want > PANO_HEADER_BUF_SIZE)
        want = PANO_HEADER_BUF_SIZE;

    while (total < (int)want)
    {
        int remaining = (int)want - total;
        int r = FIO_ReadFile(f, pano_header_buf + total, remaining);
        if (r <= 0 || r > remaining)
            break;
        total += r;
    }

    FIO_CloseFile(f);
    return total >= 8 ? total : -5;
}

/* Extract the embedded thumbnail.  `*owned` tells the caller to free the
 * pointer (only used when the JPEG lies beyond the header window). */
static int pano_extract_thumbnail(const char* path,
                                  const uint8_t* buf, int size,
                                  uint32_t file_size,
                                  const uint8_t** thumb, int* thumb_len,
                                  int* pixel_w, int* pixel_h, int* owned)
{
    if (!path || !buf || size < 4 || !thumb || !thumb_len ||
        !pixel_w || !pixel_h || !owned)
        return -1;

    *thumb = 0;
    *thumb_len = 0;
    *owned = 0;
    *pixel_w = 0;
    *pixel_h = 0;

    if (!pano_wait_menu_closed())
        return -1;

    exif_scan_t scan;
    if (exif_scan_buffer(buf, size, file_size, 1, &scan) != 0)
        return -1;

    *pixel_w = scan.pixel_w;
    *pixel_h = scan.pixel_h;

    /* Preserve the original policy: smallest JpegIF thumbnail below the
     * 128 KB cap, then the second-SOI fallback. */
    const exif_jpeg_t* pick = 0;
    for (int i = 0; i < scan.count; i++)
    {
        const exif_jpeg_t* j = &scan.jpeg[i];

        if (j->tag != EXIF_TAG_JPEG_IF)
            continue;
        if (j->length < 4 || j->length > PANO_MAX_THUMB_JPEG)
            continue;

        if (!pick || j->length < pick->length)
            pick = j;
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
        return -7;

    if (pick->offset + pick->length <= (uint32_t)size)
    {
        *thumb = buf + pick->offset;
        *thumb_len = (int)pick->length;
        *owned = 0;
        return 0;
    }

    uint8_t* tmp = 0;
    if (exif_read_segment(path, pick->offset, pick->length, &tmp) != 0)
        return -7;

    *thumb = tmp;
    *thumb_len = (int)pick->length;
    *owned = 1;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* crop / edge mask                                                          */
/* ------------------------------------------------------------------------- */

static void pano_trim_black_bars(const uint8_t* luma, int w, int h,
                                 int* crop_y, int* crop_h)
{
    if (!luma || w <= 0 || h <= 0 || !crop_y || !crop_h)
        return;

    *crop_y = 0;
    *crop_h = h;

    int top = 0;
    while (top < h / 4)
    {
        int sum = 0;
        int max = 0;
        const uint8_t* row = luma + top * w;
        for (int x = 0; x < w; x++)
        {
            int v = row[x];
            sum += v;
            if (v > max)
                max = v;
        }
        if (max >= 40 || sum / w >= 12)
            break;
        top++;
    }

    int bottom = h - 1;
    while (bottom > h * 3 / 4)
    {
        int sum = 0;
        int max = 0;
        const uint8_t* row = luma + bottom * w;
        for (int x = 0; x < w; x++)
        {
            int v = row[x];
            sum += v;
            if (v > max)
                max = v;
        }
        if (max >= 40 || sum / w >= 12)
            break;
        bottom--;
    }

    int ch = bottom - top + 1;
    if (top + (h - 1 - bottom) >= 3 && ch >= h / 2 && ch > 8)
    {
        *crop_y = top;
        *crop_h = ch;
    }
}

static void pano_crop_rect(const uint8_t* luma, int w, int h,
                           int pixel_w, int pixel_h,
                           int* crop_x, int* crop_y, int* crop_w, int* crop_h)
{
    if (!crop_x || !crop_y || !crop_w || !crop_h)
        return;

    *crop_x = 0;
    *crop_y = 0;
    *crop_w = w;
    *crop_h = h;

    if (w <= 0 || h <= 0)
        return;

    if (pixel_w >= 100 && pixel_h >= 100 &&
        pixel_w <= 20000 && pixel_h <= 20000)
    {
        long lhs = (long)w * pixel_h;
        long rhs = (long)h * pixel_w;

        /* Allow about 2% mismatch before cropping. */
        if (lhs * 100 > rhs * 102)
        {
            int nw = (h * pixel_w + pixel_h / 2) / pixel_h;
            if (nw >= 16 && nw < w)
            {
                *crop_x = (w - nw) / 2;
                *crop_w = nw;
            }
        }
        else if (lhs * 100 < rhs * 98)
        {
            int nh = (w * pixel_h + pixel_w / 2) / pixel_w;
            if (nh >= 16 && nh < h)
            {
                *crop_y = (h - nh) / 2;
                *crop_h = nh;
            }
        }
        return;
    }

    /* No usable EXIF dimensions: trim obvious letterbox rows. */
    pano_trim_black_bars(luma, w, h, crop_y, crop_h);
}

static void pano_build_edge_mask(const uint8_t* luma, int stride,
                                 int crop_x, int crop_y, int w, int h,
                                 uint8_t* mask)
{
    if (!luma || !mask || stride <= 0 || w < 3 || h < 3)
        return;

    int bytes = (w * h + 7) / 8;
    memset(mask, 0, bytes);

    int total = (w - 2) * (h - 2);
    if (total <= 0)
        return;

    /* Keep a fixed percentage of the strongest gradients.  This adapts to
     * bright outdoor scenes and busy foliage better than a fixed threshold. */
    static const int target_permille[PANO_DETAIL_COUNT] = { 15, 30, 60 };
    static const int floor_threshold[PANO_DETAIL_COUNT] = { 40, 32, 24 };

    int detail = pano_detail;
    if (detail < 0 || detail >= PANO_DETAIL_COUNT)
        detail = PANO_DETAIL_NORMAL;

    unsigned short hist[256];
    memset(hist, 0, sizeof(hist));

    for (int y = 1; y < h - 1; y++)
    {
        const uint8_t* row = luma + (crop_y + y) * stride + crop_x;
        const uint8_t* prev = row - stride;
        const uint8_t* next = row + stride;

        for (int x = 1; x < w - 1; x++)
        {
            int gx = (int)row[x + 1] - (int)row[x - 1];
            int gy = (int)next[x] - (int)prev[x];

            if (gx < 0) gx = -gx;
            if (gy < 0) gy = -gy;

            int g = gx + gy;
            if (g > 255)
                g = 255;
            hist[g]++;
        }
    }

    int target = total * target_permille[detail] / 1000;
    if (target < 1)
        target = 1;

    int threshold = 255;
    int accumulated = 0;

    for (int g = 255; g >= 0; g--)
    {
        accumulated += hist[g];
        if (accumulated >= target)
        {
            threshold = g;
            break;
        }
    }

    if (threshold < floor_threshold[detail])
        threshold = floor_threshold[detail];

    for (int y = 1; y < h - 1; y++)
    {
        const uint8_t* row = luma + (crop_y + y) * stride + crop_x;
        const uint8_t* prev = row - stride;
        const uint8_t* next = row + stride;

        for (int x = 1; x < w - 1; x++)
        {
            int gx = (int)row[x + 1] - (int)row[x - 1];
            int gy = (int)next[x] - (int)prev[x];

            if (gx < 0) gx = -gx;
            if (gy < 0) gy = -gy;

            if (gx + gy >= threshold)
            {
                int idx = y * w + x;
                mask[idx >> 3] |= (uint8_t)(1 << (idx & 7));
            }
        }
    }
}

/* Keep a small 8-bit copy of the cropped frame for the optional faint fill.
 * The fill only needs enough detail for a sparse stipple over the BMP
 * overlay, so HW JPEG decodes are downsampled to PANO_FILL_MAX_W/H.  A
 * failed allocation is not fatal: the edge ghost still works. */
static void pano_store_fill_luma(pano_frame_t* frame, const uint8_t* luma,
                                 int stride, int crop_x, int crop_y,
                                 int crop_w, int crop_h)
{
    if (!frame || !luma || stride <= 0 || crop_w <= 0 || crop_h <= 0)
        return;

    int lw = 0;
    int lh = 0;
    ml_fit_inside(crop_w, crop_h, PANO_FILL_MAX_W, PANO_FILL_MAX_H, &lw, &lh);

    if (lw < 1 || lh < 1)
        return;

    uint8_t* out = malloc(lw * lh);
    if (!out)
        return;

    int16_t map_x[PANO_FILL_MAX_W];
    int16_t map_y[PANO_FILL_MAX_H];
    ml_scale_map_1d(map_x, lw, crop_w);
    ml_scale_map_1d(map_y, lh, crop_h);

    for (int y = 0; y < lh; y++)
    {
        const uint8_t* src = luma + (crop_y + map_y[y]) * stride + crop_x;
        uint8_t* dst = out + y * lw;
        for (int x = 0; x < lw; x++)
            dst[x] = src[map_x[x]];
    }

    if (frame->luma)
        free(frame->luma);
    frame->luma = out;
    frame->lw = lw;
    frame->lh = lh;
}

/* ------------------------------------------------------------------------- */
/* frame load                                                                */
/* ------------------------------------------------------------------------- */

/* Build a frame mask from the luma already in pano_scratch_buf. */
#ifdef FEATURE_ROM_JPEG_DECODER
static int pano_frame_from_luma(pano_frame_t* frame, int dw, int dh,
                                int pixel_w, int pixel_h)
{
    int crop_x = 0, crop_y = 0, crop_w = dw, crop_h = dh;
    pano_crop_rect(pano_scratch_buf, dw, dh, pixel_w, pixel_h,
                   &crop_x, &crop_y, &crop_w, &crop_h);

    if (crop_x < 0 || crop_y < 0 ||
        crop_w < 3 || crop_h < 3 ||
        crop_x + crop_w > dw || crop_y + crop_h > dh)
        return -6;

    int bytes = (crop_w * crop_h + 7) / 8;
    uint8_t* mask = malloc(bytes);
    if (!mask)
        return -7;

    pano_build_edge_mask(pano_scratch_buf, dw, crop_x, crop_y,
                         crop_w, crop_h, mask);

    pano_store_fill_luma(frame, pano_scratch_buf, dw, crop_x, crop_y,
                         crop_w, crop_h);

    frame->edge = mask;
    frame->w = crop_w;
    frame->h = crop_h;
    return 0;
}
#endif

int pano_frame_load(const char* path, pano_frame_t* frame)
{
    if (!path || !frame)
        return -1;

    frame->edge = 0;
    frame->luma = 0;
    frame->w = 0;
    frame->h = 0;
    frame->lw = 0;
    frame->lh = 0;

    if (!pano_ensure_buffers())
        return -2;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (pano_hw_jpeg)
    {
        if (!pano_wait_menu_closed())
            return -1;

        const char* dot = strrchr(path, '.');
        int jpeg = dot && (dot[1] == 'J' || dot[1] == 'j') &&
                   (dot[2] == 'P' || dot[2] == 'p') &&
                   (dot[3] == 'G' || dot[3] == 'g') && dot[4] == 0;
        if (!jpeg)
        {
            pano_logf("hw: JPEG stills only (%s)", path);
            return -8;
        }

        jpeg_rom_image_t img;
        int dr = jpeg_rom_decode_file_ex(path, 0, pano_hw_max_kb, 0, &img);
        if (dr != JPEG_ROM_DECODE_OK)
        {
            pano_logf("hw decode fail ret=%d", dr);
            return (dr == JPEG_ROM_DECODE_EMEM) ? -7 : -9;
        }

        int dw = img.w;
        int dh = img.h;
        if (dw <= 0 || dh <= 0 ||
            dw > PANO_HW_MAX_W || dh > PANO_HW_MAX_H ||
            (uint32_t)dw * (uint32_t)dh > PANO_HW_MAX_PIXELS)
        {
            jpeg_rom_decode_free(&img);
            return -6;
        }

        int er = jpeg_rom_image_extract_y(&img, pano_scratch_buf,
                                          PANO_HW_MAX_PIXELS);
        jpeg_rom_decode_free(&img);
        if (er != JPEG_ROM_DECODE_OK)
            return -6;

        pano_logf("hw luma %dx%d", dw, dh);
        return pano_frame_from_luma(frame, dw, dh, dw, dh);
    }
#endif

    uint32_t file_size = 0;
    int header_size = pano_read_header(path, &file_size);
    if (header_size < 0)
        return -3;

    const uint8_t* thumb = 0;
    int thumb_len = 0;
    int pixel_w = 0, pixel_h = 0;
    int owned = 0;

    int r = pano_extract_thumbnail(path, pano_header_buf, header_size,
                                   file_size, &thumb, &thumb_len,
                                   &pixel_w, &pixel_h, &owned);
    if (r != 0)
        return -4;

    int dw = 0, dh = 0;
    r = pano_decode_jpeg(thumb, thumb_len, pano_scratch_buf,
                         PANO_MAX_THUMB_PIXELS, &dw, &dh);

    if (owned)
        fio_free((void*)thumb);

    if (r != 0)
        return r;

    int crop_x = 0, crop_y = 0, crop_w = dw, crop_h = dh;
    pano_crop_rect(pano_scratch_buf, dw, dh, pixel_w, pixel_h,
                   &crop_x, &crop_y, &crop_w, &crop_h);

    if (crop_x < 0 || crop_y < 0 ||
        crop_w < 3 || crop_h < 3 ||
        crop_x + crop_w > dw || crop_y + crop_h > dh)
        return -6;

    int bytes = (crop_w * crop_h + 7) / 8;
    uint8_t* mask = malloc(bytes);
    if (!mask)
        return -7;

    pano_build_edge_mask(pano_scratch_buf, dw, crop_x, crop_y,
                         crop_w, crop_h, mask);

    pano_store_fill_luma(frame, pano_scratch_buf, dw, crop_x, crop_y,
                         crop_w, crop_h);

    frame->edge = mask;
    frame->w = crop_w;
    frame->h = crop_h;
    return 0;
}
