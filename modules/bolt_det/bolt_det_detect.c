/* EXIF thumbnail extraction, picojpeg/native decoder wrappers, temporal
 * background and per-frame scoring. */

#include "bolt_det.h"
#include <mem.h>
#include "picojpeg.h"
#include "jpeg_common.h"
#include "exif-thumb.h"
#ifdef FEATURE_ROM_JPEG_DECODER
#include <jpeg-rom-decode.h>
#endif

#define BOLT_SCAN_BLOCK       16
#define BOLT_SCAN_BLOCK_COLS  ((BOLT_MAX_SCAN_W + BOLT_SCAN_BLOCK - 1) / BOLT_SCAN_BLOCK)
#define BOLT_SCAN_BLOCK_ROWS  ((BOLT_MAX_SCAN_H + BOLT_SCAN_BLOCK - 1) / BOLT_SCAN_BLOCK)
#define BOLT_SCAN_BLOCKS      (BOLT_SCAN_BLOCK_COLS * BOLT_SCAN_BLOCK_ROWS)

typedef struct
{
    uint8_t* luma;
    int w;
    int h;
} bolt_luma_t;

typedef struct
{
    int max_luma;
    int res_count;
    int bright_count;
    int max_res_block;
    int max_bright_block;
} bolt_confirm_metrics_t;

static int bolt_read_jpeg_file(const char* path, uint8_t** data, int* size);

static uint8_t* bolt_scratch_buf;

#ifdef FEATURE_ROM_JPEG_DECODER
/* Set once per bolt_detect_run().  Only the JPEG 1/8 source uses the ROM
 * decoder; the thumbnail source stays on picojpeg.  Never switch backends
 * inside one run. */
static int bolt_hw_jpeg_active;

/* Decode with the ROM decoder, aligning the source if needed.  The aligned
 * copy is temporary and can be freed as soon as the call returns. */
static int bolt_hw_decode(const uint8_t* jpeg, int size, int scale, int max_kb,
                          jpeg_rom_image_t* img)
{
    if (!jpeg || size <= 0 || !img)
        return BOLT_DET_ERR_ARGS;

    int maxkb = max_kb;
    if (maxkb < 256)
        maxkb = 4096;

    const uint8_t* src = jpeg;
    uint8_t* copy = 0;

    if ((uintptr_t)src & 31u)
    {
        copy = fio_malloc((size_t)size + 32);
        if (!copy)
            return BOLT_DET_ERR_ALLOC;

        src = (uint8_t *)(((uintptr_t)copy + 31u) & ~(uintptr_t)31u);
        memcpy((void*)src, jpeg, size);
    }

    int r = jpeg_rom_decode_buffer_ex(src, size, scale, maxkb, 0, img);
    if (copy)
        fio_free(copy);

    return r;
}

/* Luma at (x, y) in the packed U,Y0,V,Y1,Y2,Y3 layout.  Requires a width
 * multiple of four, which bolt_decode_hw_screen()/confirm enforce. */
static inline int bolt_hw_y_at(const jpeg_rom_image_t* img, int x, int y)
{
    const uint8_t* p = img->yuv + (uint32_t)y * (uint32_t)img->stride +
                       (uint32_t)(x >> 2) * 6;

    switch (x & 3)
    {
        case 0:  return p[1];
        case 1:  return p[3];
        case 2:  return p[4];
        default: return p[5];
    }
}

/* Decode at scale 4 and average each 4x4 group into a 1/16 luma plane.
 * The smaller plane keeps the native path inside shoot_malloc: 12 frames at
 * 267x178 are about 570 KB instead of 2.3 MB at 1/8.  No full scale-4 luma
 * copy is allocated. */
static int bolt_decode_hw_screen(const uint8_t* jpeg, int size, int max_kb,
                                 uint8_t** luma, int* ow, int* oh)
{
    if (!jpeg || size <= 0 || !luma || !ow || !oh)
        return BOLT_DET_ERR_ARGS;

    *luma = 0;
    *ow = 0;
    *oh = 0;

    jpeg_rom_image_t img;
    int r = bolt_hw_decode(jpeg, size, 4, max_kb, &img);
    if (r != JPEG_ROM_DECODE_OK)
        return r;

    int w = img.w;
    int h = img.h;

    if (w <= 0 || h <= 0 || (w & 3) ||
        w > BOLT_MAX_FULL_W || h > BOLT_MAX_FULL_H)
    {
        jpeg_rom_decode_free(&img);
        return BOLT_DET_ERR_PLANE_SIZE;
    }

    int w4 = w / 4;
    int h4 = h / 4;

    if (w4 <= 0 || h4 <= 0 || w4 > BOLT_MAX_SCAN_W ||
        h4 > BOLT_MAX_SCAN_H || (w4 * h4) > BOLT_MAX_SCAN_PIXELS)
    {
        jpeg_rom_decode_free(&img);
        return BOLT_DET_ERR_PLANE_SIZE;
    }

    uint8_t* out = malloc(w4 * h4);
    if (!out)
    {
        jpeg_rom_decode_free(&img);
        return BOLT_DET_ERR_ALLOC;
    }

    for (int y = 0; y < h4; y++)
    {
        const uint8_t* row = img.yuv +
                             (uint32_t)(y * 4) * (uint32_t)img.stride;

        for (int x = 0; x < w4; x++)
        {
            int sum = 0;

            for (int yy = 0; yy < 4; yy++)
            {
                const uint8_t* g = row + (uint32_t)yy *
                                   (uint32_t)img.stride +
                                   (uint32_t)x * 6;
                sum += g[1] + g[3] + g[4] + g[5];
            }

            out[y * w4 + x] = (uint8_t)((sum + 8) >> 4);
        }
    }

    jpeg_rom_decode_free(&img);

    *luma = out;
    *ow = w4;
    *oh = h4;
    return 0;
}
#endif

/* Column map for comparing a decoded pixel against the background image.
 * The old code did one 32-bit division per pixel; at 1/4 scale on a 12 MP
 * frame that is ~760k divisions per decode (PITFALLS 3.21).  Built once per
 * decode, indexed by the full-resolution column. */
static int16_t bolt_bgx_map[BOLT_MAX_FULL_W + 4];

/* Same trick for normalising luma planes of different sizes; every plane is
 * bounded by BOLT_MAX_SCAN_W/H (see bolt_decode_jpeg8). */
static int16_t bolt_resample_x[BOLT_MAX_SCAN_W];
static int16_t bolt_resample_y[BOLT_MAX_SCAN_H];

/* Experiment timing: CPU time spent inside the decoder loops, excluding
 * card I/O.  Reset by bolt_detect_run() and logged when Log is enabled. */
static uint32_t bolt_decode_cpu_ms;
static int bolt_decode_cpu_frames;

static void bolt_decode_timing_add(uint32_t t0)
{
    bolt_decode_cpu_ms += get_ms_clock_value() - t0;
    bolt_decode_cpu_frames++;
}

static int bolt_ensure_buffers(void)
{
    if (!bolt_scratch_buf)
        bolt_scratch_buf = malloc(BOLT_MAX_THUMB_PIXELS);

    return bolt_scratch_buf != 0;
}

static void bolt_free_buffers(void)
{
    if (bolt_scratch_buf)
    {
        free(bolt_scratch_buf);
        bolt_scratch_buf = 0;
    }
}

/* ------------------------------------------------------------------------- */
/* small picojpeg memory source                                              */
/* ------------------------------------------------------------------------- */




/* Shared MCU-to-luma conversion for a normal (non-reduced) baseline JPEG.
 * The caller owns `out` and has already allocated `w * h` bytes. */
static int bolt_decode_jpeg_pixels(pjpeg_image_info_t* info,
                                   uint8_t* out, int w, int h)
{
    if (!info || !out || w <= 0 || h <= 0)
        return BOLT_DET_ERR_ARGS;

    int mcu_w = info->m_MCUWidth;
    int mcu_h = info->m_MCUHeight;

    if (mcu_w < 8 || mcu_h < 8 || (mcu_w & 7) || (mcu_h & 7))
        return BOLT_DET_ERR_LAYOUT;

    int blocks_x = mcu_w / 8;
    int blocks_y = mcu_h / 8;
    int expected_mcus = info->m_MCUSPerRow * info->m_MCUSPerCol;
    int decoded_mcus = 0;
    int mcu_counter = 0;

    if (info->m_comps != 1 && info->m_comps != 3)
        return BOLT_DET_ERR_LAYOUT;

    if (!info->m_pMCUBufR ||
        (info->m_comps == 3 && (!info->m_pMCUBufG || !info->m_pMCUBufB)))
        return BOLT_DET_ERR_LAYOUT;

    if (expected_mcus <= 0 || expected_mcus > BOLT_MAX_MCUS ||
        blocks_x <= 0 || blocks_y <= 0 || (blocks_x * blocks_y) > 4)
        return BOLT_DET_ERR_LAYOUT;

    for (int my = 0; my < info->m_MCUSPerCol; my++)
    {
        for (int mx = 0; mx < info->m_MCUSPerRow; mx++)
        {
            unsigned char status = pjpeg_decode_mcu();
            if (status == PJPG_NO_MORE_BLOCKS)
            {
                if (decoded_mcus < expected_mcus)
                    return BOLT_DET_ERR_TRUNCATED;
                goto done;
            }
            if (status)
                return BOLT_DET_ERR_PICO(status);

            decoded_mcus++;

            for (int by = 0; by < blocks_y; by++)
            {
                for (int bx = 0; bx < blocks_x; bx++)
                {
                    int block = by * blocks_x + bx;
                    int off = (info->m_scanType == PJPG_YH1V2)
                            ? (block ? 128 : 0)
                            : block * 64;

                    const uint8_t* R = info->m_pMCUBufR + off;
                    const uint8_t* G = info->m_pMCUBufG + off;
                    const uint8_t* B = info->m_pMCUBufB + off;

                    int gx = mx * mcu_w + bx * 8;
                    int gy = my * mcu_h + by * 8;

                    for (int y = 0; y < 8; y++)
                    {
                        int py = gy + y;
                        if (py >= h)
                            break;

                        for (int x = 0; x < 8; x++)
                        {
                            int px = gx + x;
                            if (px >= w)
                                break;

                            int idx = y * 8 + x;
                            int luma;

                            if (info->m_comps == 1)
                                luma = R[idx];
                            else
                                luma = (77 * R[idx] + 150 * G[idx] +
                                        29 * B[idx]) >> 8;

                            out[py * w + px] = (uint8_t)luma;
                        }
                    }
                }
            }

            if ((++mcu_counter & 0x3F) == 0 &&
                (bolt_shutdown || bolt_cancel || PLAY_MODE))
                return BOLT_DET_ERR_ABORTED;
        }
    }

    if (decoded_mcus != expected_mcus)
        return BOLT_DET_ERR_TRUNCATED;

done:
    return 0;
}

/* Decode a baseline JPEG into `out`.  `cap` is the luma plane size in bytes. */
static int bolt_decode_jpeg(const uint8_t* data, int size,
                            uint8_t* out, int cap, int max_w, int max_h,
                            int* ow, int* oh)
{
    if (!data || size <= 0 || !out || cap <= 0 || !ow || !oh)
        return BOLT_DET_ERR_ARGS;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (jpeg_rom_backend_acquire(JPEG_BACKEND_PICO) != JPEG_ROM_DECODE_OK)
        return BOLT_DET_ERR_BACKEND_BUSY;
#endif

    jpeg_src_t src;
    src.data = (const uint8_t*)ml_dma_snapshot(data);
    src.size = size;
    src.pos = 0;

    pjpeg_image_info_t info;
    uint32_t t0 = get_ms_clock_value();
    unsigned char status = pjpeg_decode_init(&info, jpeg_common_need_bytes,
                                             &src, 0);
    if (status)
        return BOLT_DET_ERR_PICO(status);

    int w = info.m_width;
    int h = info.m_height;

    if (w <= 0 || h <= 0 || w > max_w || h > max_h || (w * h) > cap)
        return BOLT_DET_ERR_PLANE_SIZE;

    int r = bolt_decode_jpeg_pixels(&info, out, w, h);
    bolt_decode_timing_add(t0);
    if (r)
        return r;

    *ow = w;
    *oh = h;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Candidate selection helpers.  Each caller keeps its original policy. */
static const exif_jpeg_t* bolt_first_tag(const exif_scan_t* scan, uint16_t tag)
{
    if (!scan)
        return 0;

    for (int i = 0; i < scan->count; i++)
    {
        if (scan->jpeg[i].tag == tag)
            return &scan->jpeg[i];
    }

    return 0;
}

/* CR2 IFD0 preview: largest 0x0111/0x0201 candidate in IFD0/IFD1.  IFD3 is
 * the lossless RAW stream and is deliberately excluded. */
static const exif_jpeg_t* bolt_cr2_preview(const exif_scan_t* scan)
{
    if (!scan)
        return 0;

    const exif_jpeg_t* best = 0;

    for (int i = 0; i < scan->count; i++)
    {
        const exif_jpeg_t* j = &scan->jpeg[i];

        if (j->ifd > 1 || j->count != 1)
            continue;
        if (j->tag != EXIF_TAG_JPEG_IF && j->tag != EXIF_TAG_STRIP)
            continue;

        if (!best || j->length > best->length)
            best = j;
    }

    return best;
}

/* Scan a CR2 with the 1 MB window used by the original code.  If that finds
 * no candidate and `whole_fallback` is set, retry on the whole file, matching
 * the old behavior. */
static int bolt_scan_cr2(const char* path, exif_scan_t* scan, int whole_fallback)
{
    if (!bolt_wait_menu_closed() || bolt_shutdown || bolt_cancel || PLAY_MODE)
        return BOLT_DET_ERR_UNSAFE;

    uint32_t fsize = 0;
    if (FIO_GetFileSize(path, &fsize) != 0)
        return BOLT_DET_ERR_FILE_SIZE;
    if (fsize < 4 || fsize > BOLT_MAX_JPEG_BYTES)
        return BOLT_DET_ERR_FILE_RANGE;

    int want = (fsize < BOLT_CR2_HEADER_SIZE)
             ? (int)fsize : BOLT_CR2_HEADER_SIZE;

    uint8_t* hdr = fio_malloc(BOLT_CR2_HEADER_SIZE);
    if (!hdr)
        return BOLT_DET_ERR_ALLOC;

    FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
    {
        fio_free(hdr);
        return BOLT_DET_ERR_OPEN;
    }

    int total = 0;
    while (total < want)
    {
        int remaining = want - total;
        int r = FIO_ReadFile(f, hdr + total, remaining);
        if (r <= 0 || r > remaining)
            break;
        total += r;
    }
    FIO_CloseFile(f);

    if (total != want)
    {
        fio_free(hdr);
        return BOLT_DET_ERR_SHORT_READ;
    }

    exif_scan_buffer(hdr, total, fsize, 0, scan);
    fio_free(hdr);

    int parsed = 0;
    for (int i = 0; i < scan->count; i++)
    {
        if (scan->jpeg[i].tag == EXIF_TAG_JPEG_IF ||
            scan->jpeg[i].tag == EXIF_TAG_STRIP)
            parsed++;
    }

    if (parsed || !whole_fallback || (uint32_t)total >= fsize)
        return 0;

    /* Preserve the old whole-file retry when the IFD is outside the window. */
    uint8_t* full = 0;
    int full_size = 0;
    int r = bolt_read_jpeg_file(path, &full, &full_size);
    if (r)
        return r;

    exif_scan_buffer(full, full_size, fsize, 0, scan);
    fio_free(full);
    return 0;
}

int bolt_decode_thumbnail(const char* path, uint8_t** luma, int* w, int* h)
{
    if (!path || !luma || !w || !h)
        return BOLT_DET_ERR_ARGS;

    *luma = 0;
    *w = 0;
    *h = 0;

    if (!bolt_ensure_buffers())
    {
        bolt_free_buffers();
        return BOLT_DET_ERR_THUMB_BUFFERS;
    }

    if (!bolt_wait_menu_closed() || bolt_shutdown || bolt_cancel || PLAY_MODE)
        return BOLT_DET_ERR_UNSAFE;

    exif_scan_t scan;
    int sr = exif_scan_file(path, 1, &scan);
    if (sr != 0)
        return BOLT_DET_ERR_EXIF;

    const exif_jpeg_t* pick = bolt_first_tag(&scan, EXIF_TAG_JPEG_IF);
    if (!pick)
        pick = bolt_first_tag(&scan, EXIF_TAG_NONE);
    if (!pick)
        return BOLT_DET_ERR_EXIF;

    uint8_t* jpeg = 0;
    if (exif_read_segment(path, pick->offset, pick->length, &jpeg) != 0)
        return BOLT_DET_ERR_EXIF;

    int r = bolt_decode_jpeg(jpeg, (int)pick->length, bolt_scratch_buf,
                             BOLT_MAX_THUMB_PIXELS,
                             BOLT_MAX_THUMB_W, BOLT_MAX_THUMB_H, w, h);
    fio_free(jpeg);
    if (r != 0)
        return r;

    uint8_t* out = malloc(*w * *h);
    if (!out)
    {
        *w = 0;
        *h = 0;
        return BOLT_DET_ERR_ALLOC;
    }

    memcpy(out, bolt_scratch_buf, *w * *h);
    *luma = out;
    return 0;
}

/* CR2 IFD1 thumbnail.  The IFD0 preview is used by bolt_decode_jpeg8(). */
static int bolt_decode_cr2_thumbnail(const char* path, uint8_t** luma,
                                     int* w, int* h)
{
    if (!path || !luma || !w || !h)
        return BOLT_DET_ERR_ARGS;

    *luma = 0;
    *w = 0;
    *h = 0;

    if (!bolt_ensure_buffers())
    {
        bolt_free_buffers();
        return BOLT_DET_ERR_THUMB_BUFFERS;
    }

    if (!bolt_wait_menu_closed() || bolt_shutdown || bolt_cancel || PLAY_MODE)
        return BOLT_DET_ERR_UNSAFE;

    exif_scan_t scan;
    int sr = bolt_scan_cr2(path, &scan, 1);
    if (sr != 0)
        return sr;

    const exif_jpeg_t* pick = bolt_first_tag(&scan, EXIF_TAG_JPEG_IF);
    if (!pick)
        return BOLT_DET_ERR_EXIF;

    uint8_t* jpeg = 0;
    if (exif_read_segment(path, pick->offset, pick->length, &jpeg) != 0)
        return BOLT_DET_ERR_EXIF;

    int r = bolt_decode_jpeg(jpeg, (int)pick->length, bolt_scratch_buf,
                             BOLT_MAX_THUMB_PIXELS,
                             BOLT_MAX_THUMB_W, BOLT_MAX_THUMB_H, w, h);
    fio_free(jpeg);
    if (r != 0)
        return r;

    uint8_t* out = malloc(*w * *h);
    if (!out)
    {
        *w = 0;
        *h = 0;
        return BOLT_DET_ERR_ALLOC;
    }

    memcpy(out, bolt_scratch_buf, *w * *h);
    *luma = out;
    return 0;
}

static int bolt_decode_image_thumbnail(const char* path, int is_raw,
                                       uint8_t** luma, int* w, int* h)
{
    if (is_raw)
        return bolt_decode_cr2_thumbnail(path, luma, w, h);

    return bolt_decode_thumbnail(path, luma, w, h);
}

/* ------------------------------------------------------------------------- */
/* whole-file decodes: JPEG 1/8 screening and 1/4-scale confirmation        */
/* ------------------------------------------------------------------------- */

/* Read one complete JPEG for a deep/full decode.  The whole-file buffer is
 * temporary; the caller frees it after picojpeg has consumed the stream. */
static int bolt_read_jpeg_file(const char* path, uint8_t** data, int* size)
{
    if (!path || !data || !size)
        return BOLT_DET_ERR_ARGS;

    *data = 0;
    *size = 0;

    if (!bolt_wait_menu_closed() || bolt_shutdown || bolt_cancel || PLAY_MODE)
        return BOLT_DET_ERR_UNSAFE;

    uint32_t fsize = 0;
    if (FIO_GetFileSize(path, &fsize) != 0)
        return BOLT_DET_ERR_FILE_SIZE;
    if (fsize < 4 || fsize > BOLT_MAX_JPEG_BYTES)
        return BOLT_DET_ERR_FILE_RANGE;

    /* FIO/DMA can write up to a sector past the requested length
     * (PITFALLS 15.2b); keep 1 KB of slack. */
    uint8_t* buf = fio_malloc(fsize + 1024);
    if (!buf)
        return BOLT_DET_ERR_SOURCE_ALLOC;

    FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
    {
        fio_free(buf);
        return BOLT_DET_ERR_OPEN;
    }

    int total = 0;
    while (total < (int)fsize)
    {
        int remaining = (int)fsize - total;
        int r = FIO_ReadFile(f, buf + total, remaining);
        if (r <= 0 || r > remaining)
            break;
        total += r;
    }

    FIO_CloseFile(f);

    if (total != (int)fsize || bolt_shutdown || bolt_cancel || PLAY_MODE)
    {
        fio_free(buf);
        return BOLT_DET_ERR_SHORT_READ;
    }

    *data = buf;
    *size = (int)fsize;
    return 0;
}

/* Load the JPEG stream to decode.  For a .JPG this is the file itself; for a
 * .CR2 it is the largest embedded JPEG preview.  `hold` is the fio_malloc
 * allocation and must be freed by the caller after decoding. */
static int bolt_load_image_jpeg(const char* path, int is_raw,
                                const uint8_t** jpeg, int* jpeg_len,
                                uint8_t** hold)
{
    if (!path || !jpeg || !jpeg_len || !hold)
        return BOLT_DET_ERR_ARGS;

    *jpeg = 0;
    *jpeg_len = 0;
    *hold = 0;

    if (!is_raw)
    {
        uint8_t* data = 0;
        int size = 0;
        int r = bolt_read_jpeg_file(path, &data, &size);
        if (r)
            return r;

        *hold = data;
        *jpeg = data;
        *jpeg_len = size;
        return 0;
    }

    exif_scan_t scan;
    int sr = bolt_scan_cr2(path, &scan, 1);
    if (sr != 0)
        return sr;

    const exif_jpeg_t* preview = bolt_cr2_preview(&scan);
    if (!preview)
        return BOLT_DET_ERR_NO_PREVIEW;

    uint8_t* segment = 0;
    if (exif_read_segment(path, preview->offset, preview->length,
                          &segment) != 0)
        return BOLT_DET_ERR_NO_PREVIEW;

    *hold = segment;
    *jpeg = segment;
    *jpeg_len = (int)preview->length;
    return 0;
}

/* Decode a full JPEG and keep only the 1/8-scale (DC-only) luma plane.
 * picojpeg's reduce mode fills one pixel per 8x8 block, so this is much
 * cheaper than a full IDCT while still giving ~534x356 pixels on a 450D. */
static int bolt_decode_jpeg8(const char* path, int is_raw,
                             uint8_t** luma, int* ow, int* oh)
{
    if (!path || !luma || !ow || !oh)
        return BOLT_DET_ERR_ARGS;

    *luma = 0;
    *ow = 0;
    *oh = 0;

    const uint8_t* jpeg = 0;
    int size = 0;
    uint8_t* hold = 0;
    int rr = bolt_load_image_jpeg(path, is_raw, &jpeg, &size, &hold);
    if (rr)
        return rr;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (bolt_hw_jpeg_active)
    {
        /* The ROM decoder has no DC-only mode.  Decode at 1/4 scale and
         * average each 2x2 group to the 1/8 luma plane used by the temporal
         * background.  This keeps the existing scoring thresholds and the
         * 534x356 plane for a 12 MP still, without a full scale-4 luma copy. */
        uint8_t* out = 0;
        int w = 0;
        int h = 0;
        uint32_t t0 = get_ms_clock_value();

        int r = bolt_decode_hw_screen(jpeg, size, bolt_det_hw_max_kb,
                                      &out, &w, &h);
        bolt_decode_timing_add(t0);
        fio_free(hold);

        if (r != 0)
            return r;

        *luma = out;
        *ow = w;
        *oh = h;
        return 0;
    }
#endif

#ifdef FEATURE_ROM_JPEG_DECODER
    if (jpeg_rom_backend_acquire(JPEG_BACKEND_PICO) != JPEG_ROM_DECODE_OK)
    {
        fio_free(hold);
        return BOLT_DET_ERR_BACKEND_BUSY;
    }
#endif

    jpeg_src_t src;
    src.data = (const uint8_t*)ml_dma_snapshot(jpeg);
    src.size = size;
    src.pos = 0;

    pjpeg_image_info_t info;
    uint32_t t0 = get_ms_clock_value();
    unsigned char status = pjpeg_decode_init(&info, jpeg_common_need_bytes,
                                             &src, 1);
    if (status)
    {
        bolt_decode_timing_add(t0);
        fio_free(hold);
        return BOLT_DET_ERR_PICO(status);
    }

    int mcu_w = info.m_MCUWidth;
    int mcu_h = info.m_MCUHeight;

    if (mcu_w < 8 || mcu_h < 8 || (mcu_w & 7) || (mcu_h & 7))
    {
        bolt_decode_timing_add(t0);
        fio_free(hold);
        return BOLT_DET_ERR_LAYOUT;
    }

    int blocks_x = mcu_w / 8;
    int blocks_y = mcu_h / 8;
    int expected_mcus = info.m_MCUSPerRow * info.m_MCUSPerCol;

    if ((info.m_comps != 1 && info.m_comps != 3) ||
        !info.m_pMCUBufR ||
        (info.m_comps == 3 && (!info.m_pMCUBufG || !info.m_pMCUBufB)) ||
        expected_mcus <= 0 || expected_mcus > BOLT_MAX_MCUS ||
        blocks_x <= 0 || blocks_y <= 0 || (blocks_x * blocks_y) > 4)
    {
        bolt_decode_timing_add(t0);
        fio_free(hold);
        return BOLT_DET_ERR_LAYOUT;
    }

    int w = info.m_MCUSPerRow * blocks_x;
    int h = info.m_MCUSPerCol * blocks_y;

    if (w <= 0 || h <= 0 || w > BOLT_MAX_SCAN_W || h > BOLT_MAX_SCAN_H ||
        (w * h) > BOLT_MAX_SCAN_PIXELS)
    {
        bolt_decode_timing_add(t0);
        fio_free(hold);
        return BOLT_DET_ERR_PLANE_SIZE;
    }

    uint8_t* out = malloc(w * h);
    if (!out)
    {
        bolt_decode_timing_add(t0);
        fio_free(hold);
        return BOLT_DET_ERR_ALLOC;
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
                    bolt_decode_timing_add(t0);
                    free(out);
                    fio_free(hold);
                    return BOLT_DET_ERR_TRUNCATED;
                }
                goto done;
            }
            if (status)
            {
                bolt_decode_timing_add(t0);
                free(out);
                fio_free(hold);
                return BOLT_DET_ERR_PICO(status);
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
                    int gx = mx * blocks_x + bx;
                    int gy = my * blocks_y + by;

                    if (gx >= w || gy >= h)
                        continue;

                    int luma;

                    if (info.m_comps == 1)
                        luma = info.m_pMCUBufR[off];
                    else
                        luma = (77 * info.m_pMCUBufR[off] +
                                150 * info.m_pMCUBufG[off] +
                                29 * info.m_pMCUBufB[off]) >> 8;

                    out[gy * w + gx] = (uint8_t)luma;
                }
            }

            if ((++mcu_counter & 0x7F) == 0)
            {
                if (bolt_shutdown || bolt_cancel || PLAY_MODE)
                {
                    bolt_decode_timing_add(t0);
                    free(out);
                    fio_free(hold);
                    return BOLT_DET_ERR_ABORTED;
                }

                /* 1/8 decode is also CPU-heavy enough to starve the GUI if
                 * it runs as one uninterrupted pass. */
                msleep(1);
            }
        }
    }

    if (decoded_mcus != expected_mcus)
    {
        bolt_decode_timing_add(t0);
        free(out);
        fio_free(hold);
        return BOLT_DET_ERR_TRUNCATED;
    }

done:
    bolt_decode_timing_add(t0);
    fio_free(hold);
    *luma = out;
    *ow = w;
    *oh = h;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* temporal median / scoring                                                 */
/* ------------------------------------------------------------------------- */

/* Indexed by Sensitivity: Low, Medium, High, Faint.  Faint is deliberately
 * below the noise floor of the other modes, but requires a compact residual
 * cluster so cloud texture and hot pixels do not automatically pass. */
static const int bolt_rel_delta[4]      = { 80, 60, 40, 10 };
static const int bolt_min_res_pixels[4] = { 150, 60, 20, 20 };
static const int bolt_mean_delta[4]     = { 20, 12, 8, 4 };
static const int bolt_min_cluster[4]    = { 0, 0, 0, 8 };

#ifdef FEATURE_ROM_JPEG_DECODER
/* 1/4-scale confirmation through the ROM decoder.  Metrics match the picojpeg
 * quarter path: one sample per 4x4 full-resolution cell, grouped into 16x16
 * full-resolution blocks. */
static int bolt_confirm_frame_hw(const char* path, int is_raw,
                                 const uint8_t* bg,
                                 int bg_w, int bg_h, int sens,
                                 int seq, int total,
                                 bolt_confirm_metrics_t* m)
{
    if (!path || !m)
        return BOLT_DET_ERR_ARGS;

    memset(m, 0, sizeof(*m));

    const uint8_t* jpeg = 0;
    int size = 0;
    uint8_t* hold = 0;

    int r = bolt_load_image_jpeg(path, is_raw, &jpeg, &size, &hold);
    if (r)
        return r;

    jpeg_rom_image_t img;
    r = bolt_hw_decode(jpeg, size, 4, bolt_det_hw_max_kb, &img);
    fio_free(hold);
    if (r != JPEG_ROM_DECODE_OK)
        return r;

    int w = img.w;
    int h = img.h;
    int full_w = w * 4;
    int full_h = h * 4;

    if (w <= 0 || h <= 0 || (w & 3) ||
        full_w > BOLT_MAX_FULL_W || full_h > BOLT_MAX_FULL_H)
    {
        jpeg_rom_decode_free(&img);
        return BOLT_DET_ERR_FRAME_SIZE;
    }

    int block_cols = (full_w + 15) / 16;
    int block_rows = (full_h + 15) / 16;
    size_t nblocks = (size_t)block_cols * block_rows;

    uint8_t* res_blocks = malloc(nblocks);
    uint8_t* bright_blocks = malloc(nblocks);

    if (!res_blocks || !bright_blocks)
    {
        free(res_blocks);
        free(bright_blocks);
        jpeg_rom_decode_free(&img);
        return BOLT_DET_ERR_ALLOC;
    }

    memset(res_blocks, 0, nblocks);
    memset(bright_blocks, 0, nblocks);

    int rel = bolt_rel_delta[sens];
    int use_bg = bg && bg_w > 0 && bg_h > 0;

    if (use_bg)
    {
        for (int px = 0; px < full_w + 4; px++)
        {
            int bx = (int)((long)px * bg_w / full_w);
            if (bx >= bg_w)
                bx = bg_w - 1;
            bolt_bgx_map[px] = (int16_t)bx;
        }
    }

    uint32_t started = get_ms_clock_value();
    uint32_t last_status = started;

    for (int gy = 0; gy < h; gy++)
    {
        int py = gy * 4;
        int bgy = use_bg ? (int)((long)py * bg_h / full_h) : 0;
        if (use_bg && bgy >= bg_h)
            bgy = bg_h - 1;

        for (int gx = 0; gx < w; gx++)
        {
            int v = bolt_hw_y_at(&img, gx, gy);

            if (v > m->max_luma)
                m->max_luma = v;

            int px = gx * 4;
            int block_index = (py >> 4) * block_cols + (px >> 4);

            if (v >= 250)
            {
                m->bright_count++;
                if (block_index >= 0 && block_index < (int)nblocks &&
                    bright_blocks[block_index] < 255)
                    bright_blocks[block_index]++;
            }

            if (use_bg)
            {
                int bgx = bolt_bgx_map[px];
                int residual = v - (int)bg[bgy * bg_w + bgx];

                if (residual >= rel)
                {
                    m->res_count++;
                    if (block_index >= 0 && block_index < (int)nblocks &&
                        res_blocks[block_index] < 255)
                        res_blocks[block_index]++;
                }
            }
        }

        if ((gy & 0x3F) == 0)
        {
            uint32_t now = get_ms_clock_value();

            if (bolt_shutdown || bolt_cancel || PLAY_MODE)
            {
                r = BOLT_DET_ERR_ABORTED;
                goto done;
            }

            if ((uint32_t)(now - started) > BOLT_CONFIRM_TIMEOUT_MS)
            {
                r = BOLT_DET_ERR_CONFIRM_TIMEOUT;
                goto done;
            }

            if ((int32_t)(now - last_status) >= 500)
            {
                char msg[64];
                if (total > 0)
                    snprintf(msg, sizeof(msg),
                             "BoltDet: confirming %d/%d", seq, total);
                else
                    snprintf(msg, sizeof(msg), "BoltDet: confirming...");
                statusbar_message(msg, 0);
                last_status = now;
            }

            msleep(1);
        }
    }

done:
    if (r == 0)
    {
        for (size_t i = 0; i < nblocks; i++)
        {
            if (res_blocks[i] > m->max_res_block)
                m->max_res_block = res_blocks[i];
            if (bright_blocks[i] > m->max_bright_block)
                m->max_bright_block = bright_blocks[i];
        }
    }

    free(res_blocks);
    free(bright_blocks);
    jpeg_rom_decode_free(&img);
    return r;
}
#endif

/* Confirm a low-res candidate by streaming the JPEG (or CR2 preview) MCU by
 * MCU.  `reduce` selects full (0) or 1/4-scale luma (2).  No full-frame luma
 * buffer is allocated: only one 16x16 block counter per full-res grid cell,
 * so peak memory stays close to the JPEG file buffer.  With JPEG 1/8
 * screening, each background sample is the average of an 8x8 block and maps
 * directly onto the full-res or 1/4-scale pixels. */
static int bolt_confirm_frame(const char* path, int is_raw,
                              const uint8_t* bg,
                              int bg_w, int bg_h, int sens,
                              int seq, int total, int reduce,
                              bolt_confirm_metrics_t* m)
{
    if (!path || !m)
        return BOLT_DET_ERR_ARGS;

    if (reduce != 0 && reduce != 2)
        return BOLT_DET_ERR_ARGS;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (bolt_hw_jpeg_active)
    {
        if (reduce != 2)
            return BOLT_DET_ERR_ARGS;

        return bolt_confirm_frame_hw(path, is_raw, bg, bg_w, bg_h,
                                     sens, seq, total, m);
    }
#endif

    memset(m, 0, sizeof(*m));

    const uint8_t* jpeg = 0;
    int size = 0;
    uint8_t* hold = 0;

    int r = bolt_load_image_jpeg(path, is_raw, &jpeg, &size, &hold);
    if (r)
        return r;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (jpeg_rom_backend_acquire(JPEG_BACKEND_PICO) != JPEG_ROM_DECODE_OK)
    {
        fio_free(hold);
        return BOLT_DET_ERR_BACKEND_BUSY;
    }
#endif

    jpeg_src_t src;
    src.data = (const uint8_t*)ml_dma_snapshot(jpeg);
    src.size = size;
    src.pos = 0;

    pjpeg_image_info_t info;
    unsigned char status = pjpeg_decode_init(&info, jpeg_common_need_bytes,
                                             &src, (unsigned char)reduce);
    if (status)
    {
        fio_free(hold);
        return BOLT_DET_ERR_PICO(status);
    }

    int full_w = info.m_width;
    int full_h = info.m_height;

    if (full_w <= 0 || full_h <= 0 ||
        full_w > BOLT_MAX_FULL_W || full_h > BOLT_MAX_FULL_H)
    {
        fio_free(hold);
        return BOLT_DET_ERR_FRAME_SIZE;
    }

    int quarter = (reduce == 2);

    /* A 12 MP full JPEG takes too long and has triggered Canon error 99 on
     * this port.  The 1/4-scale path is cheap enough to allow full-size
     * JPEGs, including 12 MP stills without a CR2 sidecar. */
    if (!quarter && (long)full_w * full_h > BOLT_CONFIRM_MAX_PIXELS)
    {
        fio_free(hold);
        return BOLT_DET_ERR_CONFIRM_TOO_LARGE;
    }

    int mcu_w = info.m_MCUWidth;
    int mcu_h = info.m_MCUHeight;
    int blocks_x = mcu_w / 8;
    int blocks_y = mcu_h / 8;
    int expected_mcus = info.m_MCUSPerRow * info.m_MCUSPerCol;

    if (mcu_w < 8 || mcu_h < 8 || (mcu_w & 7) || (mcu_h & 7) ||
        (info.m_comps != 1 && info.m_comps != 3) ||
        !info.m_pMCUBufR ||
        (info.m_comps == 3 && (!info.m_pMCUBufG || !info.m_pMCUBufB)) ||
        expected_mcus <= 0 || expected_mcus > BOLT_MAX_MCUS ||
        blocks_x <= 0 || blocks_y <= 0 || (blocks_x * blocks_y) > 4)
    {
        fio_free(hold);
        return BOLT_DET_ERR_LAYOUT;
    }

    int w = quarter ? (full_w + 3) / 4 : full_w;
    int h = quarter ? (full_h + 3) / 4 : full_h;
    int block_cols = (full_w + 15) / 16;
    int block_rows = (full_h + 15) / 16;
    size_t nblocks = (size_t)block_cols * block_rows;

    uint8_t* res_blocks = malloc(nblocks);
    uint8_t* bright_blocks = malloc(nblocks);

    if (!res_blocks || !bright_blocks)
    {
        free(res_blocks);
        free(bright_blocks);
        fio_free(hold);
        return BOLT_DET_ERR_ALLOC;
    }

    memset(res_blocks, 0, nblocks);
    memset(bright_blocks, 0, nblocks);

    int rel = bolt_rel_delta[sens];
    int use_bg = bg && bg_w > 0 && bg_h > 0;

    if (use_bg)
    {
        /* Same value the loop used to divide for: px * bg_w / full_w,
         * clamped to bg_w - 1.  px can reach full_w + 2 on the 1/4 path. */
        for (int px = 0; px < full_w + 4; px++)
        {
            int bx = (int)((long)px * bg_w / full_w);
            if (bx >= bg_w)
                bx = bg_w - 1;
            bolt_bgx_map[px] = (int16_t)bx;
        }
    }

    int decoded_mcus = 0;
    int mcu_counter = 0;
    uint32_t started = get_ms_clock_value();
    uint32_t last_status = started;

    for (int my = 0; my < info.m_MCUSPerCol; my++)
    {
        for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
        {
            status = pjpeg_decode_mcu();
            if (status == PJPG_NO_MORE_BLOCKS)
            {
                if (decoded_mcus < expected_mcus)
                    r = BOLT_DET_ERR_TRUNCATED;
                goto decode_done;
            }
            if (status)
            {
                r = BOLT_DET_ERR_PICO(status);
                goto decode_done;
            }

            decoded_mcus++;

            if (quarter)
            {
                int qw = mcu_w / 4;
                int qh = mcu_h / 4;

                for (int qy = 0; qy < qh; qy++)
                {
                    int gy = my * qh + qy;
                    if (gy >= h)
                        continue;

                    int py = gy * 4;
                    int bgy = use_bg
                            ? (int)((long)py * bg_h / full_h) : 0;
                    if (use_bg && bgy >= bg_h)
                        bgy = bg_h - 1;

                    for (int qx = 0; qx < qw; qx++)
                    {
                        int gx = mx * qw + qx;
                        if (gx >= w)
                            continue;

                        int px = gx * 4;
                        int v = info.m_pMCUBufR[qy * qw + qx];

                        if (v > m->max_luma)
                            m->max_luma = v;

                        int block_index = (py >> 4) * block_cols +
                                          (px >> 4);

                        if (v >= 250)
                        {
                            m->bright_count++;
                            if (bright_blocks[block_index] < 255)
                                bright_blocks[block_index]++;
                        }

                        if (use_bg)
                        {
                            int bgx = bolt_bgx_map[px];

                            int residual = v - (int)bg[bgy * bg_w + bgx];
                            if (residual >= rel)
                            {
                                m->res_count++;
                                if (res_blocks[block_index] < 255)
                                    res_blocks[block_index]++;
                            }
                        }
                    }
                }
            }
            else
            {
                for (int by = 0; by < blocks_y; by++)
                {
                    for (int bx = 0; bx < blocks_x; bx++)
                    {
                        int block = by * blocks_x + bx;
                        int off = (info.m_scanType == PJPG_YH1V2)
                                ? (block ? 128 : 0)
                                : block * 64;

                        const uint8_t* R = info.m_pMCUBufR + off;
                        const uint8_t* G = info.m_pMCUBufG + off;
                        const uint8_t* B = info.m_pMCUBufB + off;

                        int gx = mx * mcu_w + bx * 8;
                        int gy = my * mcu_h + by * 8;

                        for (int y = 0; y < 8; y++)
                        {
                            int py = gy + y;
                            if (py >= h)
                                break;

                            int bgy = use_bg
                                    ? (int)((long)py * bg_h / full_h) : 0;
                            if (use_bg && bgy >= bg_h)
                                bgy = bg_h - 1;

                            for (int x = 0; x < 8; x++)
                            {
                                int px = gx + x;
                                if (px >= w)
                                    break;

                                int idx = y * 8 + x;
                                int v;

                                if (info.m_comps == 1)
                                    v = R[idx];
                                else
                                    v = (77 * R[idx] + 150 * G[idx] +
                                         29 * B[idx]) >> 8;

                                if (v > m->max_luma)
                                    m->max_luma = v;

                                int block_index = (py >> 4) * block_cols +
                                                  (px >> 4);

                                if (v >= 250)
                                {
                                    m->bright_count++;
                                    if (bright_blocks[block_index] < 255)
                                        bright_blocks[block_index]++;
                                }

                                if (use_bg)
                                {
                                    int bgx = bolt_bgx_map[px];

                                    int residual = v - (int)bg[bgy * bg_w + bgx];
                                    if (residual >= rel)
                                    {
                                        m->res_count++;
                                        if (res_blocks[block_index] < 255)
                                            res_blocks[block_index]++;
                                    }
                                }
                            }
                        }
                    }
                }
            }

            if ((++mcu_counter & 0x3F) == 0)
            {
                uint32_t now = get_ms_clock_value();

                if (bolt_shutdown || bolt_cancel || PLAY_MODE)
                {
                    r = BOLT_DET_ERR_ABORTED;
                    goto decode_done;
                }

                if ((uint32_t)(now - started) > BOLT_CONFIRM_TIMEOUT_MS)
                {
                    r = BOLT_DET_ERR_CONFIRM_TIMEOUT;
                    goto decode_done;
                }

                if ((int32_t)(now - last_status) >= 500)
                {
                    char msg[64];
                    if (total > 0)
                        snprintf(msg, sizeof(msg),
                                 "BoltDet: confirming %d/%d", seq, total);
                    else
                        snprintf(msg, sizeof(msg),
                                 "BoltDet: confirming...");
                    statusbar_message(msg, 0);
                    last_status = now;
                }

                /* Give the GUI, poll task and card tasks a chance to run. */
                msleep(1);
            }
        }
    }

    if (decoded_mcus != expected_mcus)
        r = BOLT_DET_ERR_TRUNCATED;

decode_done:
    if (r == 0)
    {
        for (size_t i = 0; i < nblocks; i++)
        {
            if (res_blocks[i] > m->max_res_block)
                m->max_res_block = res_blocks[i];
            if (bright_blocks[i] > m->max_bright_block)
                m->max_bright_block = bright_blocks[i];
        }
    }

    free(res_blocks);
    free(bright_blocks);
    fio_free(hold);
    return r;
}

static int bolt_confirm_accept(const bolt_confirm_metrics_t* m, int sens,
                               int have_bg, int reduce)
{
    if (!m)
        return 0;

    int min_pixels = bolt_min_res_pixels[sens];
    int min_cluster = bolt_min_cluster[sens];
    int scale = (reduce == 2) ? BOLT_CONFIRM_QUARTER_SCALE : 1;

    if (min_cluster < 2)
        min_cluster = 2;

    if (have_bg && (m->res_count * scale) >= min_pixels &&
        m->max_res_block >= min_cluster)
        return 1;

    if (m->max_luma >= 250 &&
        (m->bright_count * scale) >= 200 &&
        m->max_bright_block >= (reduce == 2 ? 1 : 4))
        return 1;

    return 0;
}

static int bolt_median_bg(bolt_luma_t* lumas, int n, int w, int h,
                          uint8_t* bg)
{
    if (!lumas || !bg || n <= 0 || w <= 0 || h <= 0)
        return 0;

    if (n > BOLT_MEDIAN_MAX)
        n = BOLT_MEDIAN_MAX;

    if (w > BOLT_MAX_SCAN_W || h > BOLT_MAX_SCAN_H)
        return 0;

    int npix = w * h;
    long sum = 0;
    uint8_t vals[BOLT_MEDIAN_MAX];

    for (int p = 0; p < npix; p++)
    {
        int k = 0;

        for (int f = 0; f < n; f++)
        {
            if (lumas[f].luma)
                vals[k++] = lumas[f].luma[p];
        }

        if (k <= 0)
        {
            bg[p] = 0;
            continue;
        }

        uint8_t median;

        if (k == 1)
        {
            median = vals[0];
        }
        else if (k == 2)
        {
            /* With only two frames the upper median can be the strike frame
             * itself.  The darker sample is a better background estimate. */
            median = vals[0] < vals[1] ? vals[0] : vals[1];
        }
        else
        {
            /* Insertion sort a tiny fixed array; k is at most 32. */
            for (int i = 1; i < k; i++)
            {
                uint8_t v = vals[i];
                int j = i - 1;
                while (j >= 0 && vals[j] > v)
                {
                    vals[j + 1] = vals[j];
                    j--;
                }
                vals[j + 1] = v;
            }

            median = vals[k / 2];
        }

        bg[p] = median;
        sum += bg[p];
    }

    return (int)(sum / npix);
}

static void bolt_free_lumas(bolt_luma_t* lumas, int n)
{
    for (int i = 0; i < n; i++)
    {
        if (lumas[i].luma)
        {
            free(lumas[i].luma);
            lumas[i].luma = 0;
        }
    }
}

/* Mixed folders are common: a JPG 1/8 plane and a CR2 preview 1/8 plane have
 * different dimensions.  Normalise every frame to the largest plane in the
 * window with nearest-neighbour sampling so the temporal median and scoring
 * can compare them. */
static int bolt_resample_luma(bolt_luma_t* L, int w, int h)
{
    if (!L || !L->luma || L->w <= 0 || L->h <= 0 || w <= 0 || h <= 0)
        return 0;

    if (L->w == w && L->h == h)
        return 1;

    if (w > BOLT_MAX_SCAN_W || h > BOLT_MAX_SCAN_H)
        return 0;

    uint8_t* out = malloc(w * h);
    if (!out)
        return 0;

    ml_scale_map_1d(bolt_resample_x, w, L->w);
    ml_scale_map_1d(bolt_resample_y, h, L->h);

    for (int y = 0; y < h; y++)
    {
        int sy = (int)bolt_resample_y[y];
        const uint8_t* row = L->luma + sy * L->w;

        for (int x = 0; x < w; x++)
            out[y * w + x] = row[(int)bolt_resample_x[x]];
    }

    free(L->luma);
    L->luma = out;
    L->w = w;
    L->h = h;
    return 1;
}

int bolt_detect_run(bolt_job_t* job)
{
    if (!job || job->count <= 0)
        return 0;

    if (job->count > BOLT_MAX_QUEUE)
        return BOLT_DET_ERR_START;

    int source = bolt_det_source;
    if (source != BOLT_SOURCE_JPEG8)
        source = BOLT_SOURCE_THUMB;

    int hw = 0;
#ifdef FEATURE_ROM_JPEG_DECODER
    hw = (source == BOLT_SOURCE_JPEG8) && bolt_det_hw_jpeg;

    if (jpeg_rom_backend_acquire(hw ? JPEG_BACKEND_ROM : JPEG_BACKEND_PICO)
        != JPEG_ROM_DECODE_OK)
    {
        bolt_logf("decoder backend already used this boot; reboot");
        bolt_set_status("decoder busy; reboot");
        return BOLT_DET_ERR_START;
    }

    bolt_hw_jpeg_active = hw;
#endif

    /* Spike B: bolt_det only needs luma.  Full decodes (thumbnails and
     * confirmation) skip chroma IDCT/upsampling; the 1/8 reduce path is
     * left unchanged so its output stays identical to the baseline. */
    if (!hw)
        pjpeg_set_luma_only(1);

    if (source == BOLT_SOURCE_THUMB && !bolt_ensure_buffers())
    {
        bolt_free_buffers();
        return BOLT_DET_ERR_START;
    }

    int total = job->count;
    int found = 0;
    int rejected = 0;
    int confirm_errors = 0;
    int scored_upto = 0;
    int strong_skipped = 0;
    int window_max = BOLT_MEDIAN_MAX;
    uint32_t run_started = get_ms_clock_value();
    uint32_t confirm_ms = 0;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (hw)
    {
        window_max = bolt_det_hw_window;
        if (window_max < BOLT_MEDIAN_OVERLAP + 1)
            window_max = BOLT_MEDIAN_OVERLAP + 1;
        if (window_max > BOLT_MEDIAN_MAX)
            window_max = BOLT_MEDIAN_MAX;
    }
#endif

    bolt_decode_cpu_ms = 0;
    bolt_decode_cpu_frames = 0;

    bolt_logf("decoder=%s source=%s window=%d",
              hw ? "hw-scale4" : "picojpeg",
              source == BOLT_SOURCE_JPEG8 ? "jpeg8" : "thumb",
              window_max);
    bolt_logf("mem start mfree=%d afree=%d",
              GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

    int sens = bolt_det_sensitivity;
    if (sens < 0 || sens > 3)
        sens = 1;               /* match the menu's "Medium" display */

    /* Native screening uses a 1/16 plane (4x4 average of the scale-4 image),
     * so residual/bright/cluster pixel counts scale by about four.  Picojpeg
     * keeps its 1/8 plane and the original thresholds. */
    int thresh_div = 1;
#ifdef FEATURE_ROM_JPEG_DECODER
    if (bolt_hw_jpeg_active)
        thresh_div = 4;
#endif

    int min_res = (bolt_min_res_pixels[sens] + thresh_div - 1) /
                  thresh_div;
    int min_cluster = (bolt_min_cluster[sens] + thresh_div - 1) /
                      thresh_div;
    int strong_pixels = BOLT_STRONG_RES_PIXELS / thresh_div;
    int bright_pixels = 200 / thresh_div;

    bolt_logf("screening plane=%s thresh/=%d minres=%d minclust=%d "
              "strong=%d bright=%d",
              thresh_div == 4 ? "1/16" : "1/8", thresh_div,
              min_res, min_cluster, strong_pixels, bright_pixels);

    bolt_progress_update(0, total);

    while (scored_upto < total && !bolt_shutdown && !bolt_cancel)
    {
        int window_start = (scored_upto == 0)
                         ? 0
                         : scored_upto - BOLT_MEDIAN_OVERLAP;
        if (window_start < 0)
            window_start = 0;

        int window_end = window_start + window_max;
        if (window_end > total)
            window_end = total;

        bolt_logf("window %d..%d of %d", window_start, window_end - 1, total);

        bolt_luma_t lumas[BOLT_MEDIAN_MAX];
        memset(lumas, 0, sizeof(lumas));

        int valid = 0;
        int ref_w = 0;
        int ref_h = 0;

        /* Load the window.  Frames in the overlap are loaded again as
         * background context but are not scored twice. */
        for (int i = window_start; i < window_end; i++)
        {
            if (bolt_shutdown || bolt_cancel || PLAY_MODE)
                break;

            uint8_t* luma = 0;
            int w = 0, h = 0;

            int r = (source == BOLT_SOURCE_JPEG8)
                  ? bolt_decode_jpeg8(job->frames[i].path,
                                      job->frames[i].is_raw, &luma, &w, &h)
                  : bolt_decode_image_thumbnail(job->frames[i].path,
                                                job->frames[i].is_raw,
                                                &luma, &w, &h);

            if (r == 0)
            {
                lumas[i - window_start].luma = luma;
                lumas[i - window_start].w = w;
                lumas[i - window_start].h = h;
                valid++;
            }
            else
            {
                BOLT_TRACE("frame decode unavailable (%d): %s",
                           r, job->frames[i].path);
                bolt_logf("%s: no decodable %s (%d)",
                          job->frames[i].path,
                          source == BOLT_SOURCE_JPEG8 ? "JPEG 1/8" : "thumbnail",
                          r);
            }

            if (i + 1 > bolt_progress_current)
                bolt_progress_update(i + 1, total);
        }

        /* Normalise mixed JPG/1/8 and CR2-preview/1/8 sizes to a common
         * plane.  This is a warning-free, one-line event, not per-frame
         * "mismatch" noise. */
        ref_w = 0;
        ref_h = 0;

        for (int i = 0; i < BOLT_MEDIAN_MAX; i++)
        {
            if (!lumas[i].luma)
                continue;
            if (lumas[i].w > ref_w)
                ref_w = lumas[i].w;
            if (lumas[i].h > ref_h)
                ref_h = lumas[i].h;
        }

        int resampled = 0;

        for (int i = 0; i < BOLT_MEDIAN_MAX; i++)
        {
            if (!lumas[i].luma ||
                (lumas[i].w == ref_w && lumas[i].h == ref_h))
                continue;

            if (bolt_resample_luma(&lumas[i], ref_w, ref_h))
            {
                resampled++;
            }
            else
            {
                free(lumas[i].luma);
                lumas[i].luma = 0;
                valid--;
            }
        }

        if (resampled > 0)
        {
            BOLT_TRACE("normalized %d mixed frames to %dx%d",
                       resampled, ref_w, ref_h);
            bolt_logf("mixed frame sizes normalized to %dx%d (%d frames)",
                      ref_w, ref_h, resampled);
        }

        bolt_logf("planes valid=%d size=%dx%d bytes=%d",
                  valid, ref_w, ref_h, valid * ref_w * ref_h);

        if (valid <= 0)
        {
            bolt_free_lumas(lumas, BOLT_MEDIAN_MAX);
            scored_upto = window_end;
            continue;
        }

        uint8_t* bg = 0;
        int bg_mean = 0;

        if (valid >= 2)
        {
            bg = malloc(ref_w * ref_h);
            if (bg)
            {
                bg_mean = bolt_median_bg(lumas, window_end - window_start,
                                         ref_w, ref_h, bg);
            }
            else
            {
                BOLT_TRACE("cannot allocate background buffer");
                bolt_logf("cannot allocate background buffer; "
                          "using single-frame rule");
            }
        }

        int npix = ref_w * ref_h;

        uint8_t flags[BOLT_MEDIAN_MAX];
        uint8_t strong_flags[BOLT_MEDIAN_MAX];
        int saved_res_block[BOLT_MEDIAN_MAX];
        int saved_raw[BOLT_MEDIAN_MAX];
        int saved_norm[BOLT_MEDIAN_MAX];

        memset(flags, 0, sizeof(flags));
        memset(strong_flags, 0, sizeof(strong_flags));
        memset(saved_res_block, 0, sizeof(saved_res_block));
        memset(saved_raw, 0, sizeof(saved_raw));
        memset(saved_norm, 0, sizeof(saved_norm));

        bolt_logf("mem window loaded mfree=%d afree=%d",
                  GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

        for (int i = scored_upto; i < window_end; i++)
        {
            if (bolt_shutdown || bolt_cancel || PLAY_MODE)
                break;

            bolt_luma_t* L = &lumas[i - window_start];
            const uint8_t* cur = L->luma;
            if (!cur)
                continue;

            int sum = 0;
            int max_luma = 0;
            int bright = 0;

            for (int p = 0; p < npix; p++)
            {
                int v = cur[p];
                sum += v;
                if (v > max_luma)
                    max_luma = v;
                if (v >= 250)
                    bright++;
            }

            int frame_mean = (sum + npix / 2) / npix;
            int raw_count = 0;
            int norm_count = 0;
            int mean_delta = frame_mean - bg_mean;
            int max_res_block = 0;
            int flag = 0;

            if (bg && valid >= 2)
            {
                int rel = bolt_rel_delta[sens];
                int block_cols = (ref_w + BOLT_SCAN_BLOCK - 1) /
                                 BOLT_SCAN_BLOCK;
                int block_rows = (ref_h + BOLT_SCAN_BLOCK - 1) /
                                 BOLT_SCAN_BLOCK;
                uint16_t block_counts[BOLT_SCAN_BLOCKS];

                memset(block_counts, 0, sizeof(block_counts));

                for (int y = 0; y < ref_h; y++)
                {
                    const uint8_t* cur_row = cur + y * ref_w;
                    const uint8_t* bg_row = bg + y * ref_w;
                    int by = y / BOLT_SCAN_BLOCK;

                    for (int x = 0; x < ref_w; x++)
                    {
                        int raw = (int)cur_row[x] - (int)bg_row[x];

                        if (raw >= rel)
                        {
                            raw_count++;
                            int bi = by * block_cols +
                                     x / BOLT_SCAN_BLOCK;
                            if (bi >= 0 && bi < BOLT_SCAN_BLOCKS)
                                block_counts[bi]++;
                        }

                        int norm = raw - mean_delta;
                        if (norm >= rel)
                            norm_count++;
                    }
                }

                int used_blocks = block_cols * block_rows;
                if (used_blocks > BOLT_SCAN_BLOCKS)
                    used_blocks = BOLT_SCAN_BLOCKS;

                for (int b = 0; b < used_blocks; b++)
                {
                    if (block_counts[b] > max_res_block)
                        max_res_block = block_counts[b];
                }

                int cluster_ok = 1;
                if (min_cluster > 0)
                    cluster_ok = (max_res_block >= min_cluster);

                flag = cluster_ok &&
                       ((raw_count >= min_res) ||
                        (norm_count >= min_res) ||
                        (mean_delta >= bolt_mean_delta[sens]));
            }
            else
            {
                flag = (max_luma >= 250) && (bright >= bright_pixels);
            }

            const char* slash = strrchr(job->frames[i].path, '/');
            const char* name = slash ? slash + 1 : job->frames[i].path;

            bolt_logf("%s/%s max=%d mean=%d bright=%d raw=%d norm=%d "
                      "clust=%d bg=%d md=%d flag=%d",
                      job->frames[i].folder, name, max_luma, frame_mean,
                      bright, raw_count, norm_count, max_res_block,
                      bg ? 1 : 0, mean_delta, flag);

            int strong = (max_res_block >= BOLT_STRONG_RES_BLOCK) &&
                         (raw_count >= strong_pixels ||
                          norm_count >= strong_pixels);

            int li = i - window_start;
            flags[li] = (uint8_t)(flag ? 1 : 0);
            strong_flags[li] = (uint8_t)(strong ? 1 : 0);
            saved_res_block[li] = max_res_block;
            saved_raw[li] = raw_count;
            saved_norm[li] = norm_count;

            bolt_progress_update(i + 1, total);
        }

        /* Confirmation and copying are card-I/O heavy.  Release the luma
         * planes first so only the background remains; this keeps the
         * native scale-4 confirm decode well clear of the shoot pool. */
        bolt_free_lumas(lumas, BOLT_MEDIAN_MAX);

        bolt_logf("mem planes freed mfree=%d afree=%d",
                  GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

        int have_bg = (source == BOLT_SOURCE_JPEG8) && bg && valid >= 2;

        for (int i = scored_upto; i < window_end; i++)
        {
            if (bolt_shutdown || bolt_cancel || PLAY_MODE)
                break;

            int li = i - window_start;
            int flag = flags[li];
            if (!flag)
                continue;

            int strong = strong_flags[li];

            if (bolt_det_confirm && bolt_det_strong_skip && strong)
            {
                strong_skipped++;
                bolt_logf("%s: strong candidate, confirm skipped "
                          "(resblk=%d raw=%d norm=%d)",
                          job->frames[i].path, saved_res_block[li],
                          saved_raw[li], saved_norm[li]);
                BOLT_TRACE("strong confirm skip: %s",
                           job->frames[i].path);
            }
            else if (bolt_det_confirm)
            {
                char confirm_msg[64];
                snprintf(confirm_msg, sizeof(confirm_msg),
                         "BoltDet: confirming %d/%d", i + 1, total);
                statusbar_message(confirm_msg, 0);
                bolt_logf("%s: confirm start", job->frames[i].path);

                bolt_confirm_metrics_t cm;

                /* Prefer a CR2 preview when one exists: it is smaller and
                 * faster than a 12 MP JPEG even at 1/4 scale. */
                char confirm_path[BOLT_MAX_PATH];
                int confirm_raw = job->frames[i].is_raw;
                snprintf(confirm_path, sizeof(confirm_path), "%s",
                         job->frames[i].path);

                if (!bolt_wait_menu_closed())
                {
                    flag = 0;
                    rejected++;
                    continue;
                }

                if (!confirm_raw)
                {
                    char* dot = strrchr(confirm_path, '.');
                    if (dot && (int)(dot - confirm_path) + 4 <
                               (int)sizeof(confirm_path))
                    {
                        strcpy(dot, ".CR2");
                        if (is_file(confirm_path))
                        {
                            confirm_raw = 1;
                            bolt_logf("%s: confirming via CR2 preview",
                                      job->frames[i].path);
                        }
                        else
                        {
                            snprintf(confirm_path, sizeof(confirm_path),
                                     "%s", job->frames[i].path);
                        }
                    }
                }

                uint32_t confirm_started = get_ms_clock_value();
                int cr = bolt_confirm_frame(confirm_path,
                                            confirm_raw,
                                            have_bg ? bg : 0,
                                            have_bg ? ref_w : 0,
                                            have_bg ? ref_h : 0,
                                            sens, i + 1, total,
                                            BOLT_CONFIRM_REDUCE, &cm);
                confirm_ms += get_ms_clock_value() - confirm_started;

                if (cr == 0)
                {
                    int accepted = bolt_confirm_accept(&cm, sens, have_bg,
                                                       BOLT_CONFIRM_REDUCE);

                    bolt_logf("%s: confirm max=%d res=%d bright=%d "
                              "resblk=%d brightblk=%d bg=%d q=%d ok=%d",
                              job->frames[i].path, cm.max_luma,
                              cm.res_count, cm.bright_count,
                              cm.max_res_block, cm.max_bright_block,
                              have_bg, BOLT_CONFIRM_REDUCE, accepted);

                    if (!accepted)
                    {
                        flag = 0;
                        rejected++;
                    }
                }
                else if (cr == BOLT_DET_ERR_CONFIRM_TOO_LARGE)
                {
                    /* Full-res confirmation only: the 4 MP cap is disabled
                     * on the 1/4-scale path. */
                    flag = 0;
                    rejected++;
                    BOLT_TRACE("confirm skipped (full-res cap): %s",
                               job->frames[i].path);
                    bolt_logf("%s: potential candidate, but confirm "
                              "skipped, full-res cap",
                              job->frames[i].path);
                }
                else
                {
                    /* A real decode failure/timeout is not a verified
                     * match: reject it. */
                    confirm_errors++;
                    flag = 0;
                    rejected++;
                    BOLT_TRACE("confirm decode failed (%d): %s",
                               cr, job->frames[i].path);
                    if (cr == BOLT_DET_ERR_CONFIRM_TIMEOUT)
                        bolt_logf("%s: confirm timeout, candidate rejected",
                                  job->frames[i].path);
                    else
                        bolt_logf("%s: confirm decode failed (%d), "
                                  "candidate rejected",
                                  job->frames[i].path, cr);
                }
            }

            if (flag)
            {
                found++;

                if (bolt_det_action == BOLT_ACTION_REPORT)
                {
                    bolt_report_frame(job->frames[i].path);
                    bolt_reportf("%s: match (report only)",
                                 job->frames[i].path);
                }
                else
                {
                    int r = bolt_output_frame(&job->frames[i],
                                              bolt_det_save_raw,
                                              bolt_det_action);
                    if (r < 0)
                    {
                        bolt_save_errors++;
                        bolt_logf("%s: output failed (%d)",
                                  job->frames[i].path, r);
                        BOLT_TRACE("output failed (%d) for %s",
                                   r, job->frames[i].path);
                    }
                }
            }
        }

        if (bg)
            free(bg);

        scored_upto = window_end;
    }

    bolt_progress_update(total, total);

    {
        uint32_t run_ms = get_ms_clock_value() - run_started;
        int frames = bolt_decode_cpu_frames;
        int avg_ms = frames ? (int)(bolt_decode_cpu_ms / (uint32_t)frames) : 0;

        bolt_logf("timing total=%dms decode=%dms frames=%d avg=%dms confirm=%dms",
                  (int)run_ms, (int)bolt_decode_cpu_ms, frames, avg_ms,
                  (int)confirm_ms);
    }

    bolt_logf("detect done frames=%d found=%d rejected=%d "
              "confirm_errors=%d strong_skipped=%d save_errors=%d cancel=%d",
              total, found, rejected, confirm_errors, strong_skipped,
              bolt_save_errors, bolt_cancel);
    bolt_logf("mem end mfree=%d afree=%d",
              GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

    /* The header/scratch buffers are only needed while decoding.  A later
     * scan allocates them again through bolt_ensure_buffers(). */
    bolt_free_buffers();

    return found;
}
