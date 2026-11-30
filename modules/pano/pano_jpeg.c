/*
 * pano_jpeg - decode the source JPEGs at the selected reduced resolution.
 *
 * Two paths:
 *  - the 450D ROM decoder when it is already the selected backend (fast,
 *    scale 2/4/8);
 *  - picojpeg full decode with nearest-neighbour downsampling (works in the
 *    default picojpeg build, but is slow).
 *
 * Frames are stored as packed YUV12.  ROM landscape keeps the decoder's YUV
 * directly; pico and portrait build a rotated RGB temporary and convert it.
 */

#include "pano.h"
#include "picojpeg.h"
#include "jpeg_common.h"
#include <yuv12.h>

#ifdef FEATURE_ROM_JPEG_DECODER
#include <jpeg-rom-decode.h>
#endif

#define P2_MAX_SOURCE_W 4352
#define P2_MAX_SOURCE_H 2880

/* EXIF Orientation (tag 0x0112) values.  The name says how the stored image
 * must be turned to display upright. */
#define P2_ORIENT_NORMAL        1   /* as stored */
#define P2_ORIENT_FLIP_H        2   /* mirror horizontal */
#define P2_ORIENT_ROTATE_180    3
#define P2_ORIENT_FLIP_V        4   /* mirror vertical */
#define P2_ORIENT_TRANSPOSE     5   /* mirror horizontal + rotate 270 CW */
#define P2_ORIENT_ROTATE_90     6   /* rotate 90 CW */
#define P2_ORIENT_TRANSVERSE    7   /* mirror horizontal + rotate 90 CW */
#define P2_ORIENT_ROTATE_270    8   /* rotate 270 CW */
#define P2_ORIENT_MAX           P2_ORIENT_ROTATE_270

/* 5-8 swap the stored width and height. */
#define P2_ORIENT_SWAPS_AXES(o) \
    ((o) >= P2_ORIENT_TRANSPOSE && (o) <= P2_ORIENT_ROTATE_270)

/* ------------------------------------------------------------------------- */
/* buffer allocation                                                         */
/* ------------------------------------------------------------------------- */

/* pano's own 64-byte aligned allocator.
 *
 * - dma=1 uses MEM_DMA: the caller always gets the uncacheable alias for the
 *   ROM encoder and the canvas it reads.  The canvas reaches the encoder, so
 *   it must stay uncached.
 * - dma=0 stays cacheable: frames, RGB temporaries and luma are only touched
 *   by the CPU, and byte-wise uncached access is what made decode/compose so
 *   slow.  MEM_TEMPORARY keeps an exhausted shoot request from sliding into
 *   the srm pool, and the explicit size cap keeps it below the srm minimum.
 * - 64 bytes of headroom plus the core's 32-byte memcheck zone keep the
 *   hidden raw pointer and the first payload bytes out of the header line.
 * The 64-byte alignment still satisfies the ROM JPEG encoder (32 bytes). */
static void* pano_buf_alloc(size_t bytes, int dma, const char* what)
{
    if (!bytes)
        return 0;

    if (bytes + 2 * P2_RGB_HEADROOM + 1024 >= P2_SRM_MIN_ALLOC_BYTES)
    {
        pano_logf("buf %s %dKB would reach srm; refusing",
                   what ? what : "?", (int)(bytes >> 10));
        return 0;
    }

    unsigned flags = MEM_TEMPORARY | (dma ? MEM_DMA : 0);
    void* raw = __mem_malloc(bytes + 2 * P2_RGB_HEADROOM + 128,
                             flags, __FILE__, __LINE__);
    if (!raw)
    {
        pano_logf("buf %s %dKB%s: no shoot memory",
                   what ? what : "?", (int)(bytes >> 10),
                   dma ? " dma" : "");
        return 0;
    }

    const char* owner = mem_block_allocator_name(raw);
    if (owner && strcmp(owner, "srm_malloc") == 0)
    {
        pano_logf("buf %s %dKB fell into srm; refusing",
                   what ? what : "?", (int)(bytes >> 10));
        free(raw);
        return 0;
    }

    uintptr_t p = ((uintptr_t)raw + P2_RGB_HEADROOM + 63) &
                  ~(uintptr_t)63;
    ((void**)p)[-1] = raw;

    pano_logf("buf %s %dKB%s raw=%x alloc=%s", what ? what : "?",
               (int)(bytes >> 10), dma ? " dma" : "",
               (unsigned)(uintptr_t)raw, owner ? owner : "?");
    return (void*)p;
}

void* pano_rgb_alloc(size_t bytes, const char* what)
{
    return pano_buf_alloc(bytes, 1, what);
}

void* pano_cpu_alloc(size_t bytes, const char* what)
{
    return pano_buf_alloc(bytes, 0, what);
}

void pano_rgb_free(void* p)
{
    if (p)
        free(((void**)p)[-1]);
}

/* RGB24 -> packed YUV12 (U,Y0,V,Y1,Y2,Y3 per 4 horizontal pixels). */
static void pano_rgb_to_yuv12(const uint8_t* rgb, int w, int h,
                              uint8_t* yuv, int stride)
{
    int w4 = (w + 3) & ~3;

    for (int y = 0; y < h; y++)
    {
        const uint8_t* s = rgb + (size_t)y * w * 3;
        uint8_t* d = yuv + (size_t)y * stride;

        for (int x = 0; x < w4; x += 4)
        {
            int i0 = x < w ? x : w - 1;
            int i1 = x + 1 < w ? x + 1 : w - 1;
            int i2 = x + 2 < w ? x + 2 : w - 1;
            int i3 = x + 3 < w ? x + 3 : w - 1;

            const uint8_t* p0 = s + (size_t)i0 * 3;
            const uint8_t* p1 = s + (size_t)i1 * 3;
            const uint8_t* p2 = s + (size_t)i2 * 3;
            const uint8_t* p3 = s + (size_t)i3 * 3;

            int y0 = yuv12_luma(p0[0], p0[1], p0[2]);
            int y1 = yuv12_luma(p1[0], p1[1], p1[2]);
            int y2 = yuv12_luma(p2[0], p2[1], p2[2]);
            int y3 = yuv12_luma(p3[0], p3[1], p3[2]);

            int r = (p0[0] + p1[0] + p2[0] + p3[0] + 2) >> 2;
            int g = (p0[1] + p1[1] + p2[1] + p3[1] + 2) >> 2;
            int b = (p0[2] + p1[2] + p2[2] + p3[2] + 2) >> 2;

            int u = yuv12_chroma_u(r, g, b);
            int v = yuv12_chroma_v(r, g, b);

            d[0] = (uint8_t)(int8_t)u;
            d[1] = (uint8_t)y0;
            d[2] = (uint8_t)(int8_t)v;
            d[3] = (uint8_t)y1;
            d[4] = (uint8_t)y2;
            d[5] = (uint8_t)y3;
            d += 6;
        }
    }
}

/* Convert the rotated RGB frame to the packed YUV12 frame and release the
 * RGB temporary.  The YUV buffer is half the size, so this is where the
 * memory saving is realised. */
static int pano_finish_frame(pano_image_t* img, uint8_t* rgb, int w, int h)
{
    if (!img || !rgb || w <= 0 || h <= 0)
    {
        if (rgb) pano_rgb_free(rgb);
        return P2_ERR_ARG;
    }

    int stride = (int)yuv12_stride(w);
    uint8_t* yuv = pano_cpu_alloc((size_t)stride * h, "frame");
    if (!yuv)
    {
        pano_rgb_free(rgb);
        return P2_ERR_NO_MEMORY;
    }

    pano_rgb_to_yuv12(rgb, w, h, yuv, stride);
    clean_d_cache();
    pano_rgb_free(rgb);

    img->rgb = yuv;
    img->w = w;
    img->h = h;
    img->stride = stride;
    img->fmt = P2_FMT_YUV12;
    img->top = 0;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* file helper                                                               */
/* ------------------------------------------------------------------------- */

static int pano_read_file(const char* path, uint8_t** data, int* size)
{
    if (!path || !data || !size)
        return P2_ERR_ARG;

    *data = 0;
    *size = 0;

    if (!pano_wait_menu_closed())
        return P2_ERR_CANCELLED;

    uint32_t fsize = 0;
    if (FIO_GetFileSize(path, &fsize) != 0)
        return P2_ERR_SIZE;
    if (fsize < 4 || fsize > P2_MAX_JPEG_BYTES)
        return P2_ERR_TOO_LARGE;

    /* FIO may write a sector past the requested size (PITFALLS 15.2b).  A
     * cacheable RGB/frame may just have been freed; flush it before a DMA
     * buffer can reuse the same memory. */
    clean_d_cache();
    uint8_t* buf = fio_malloc((size_t)fsize + P2_FIO_SLACK + P2_FIO_ALIGN);
    if (!buf)
        return P2_ERR_NO_MEMORY;

    FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
    {
        fio_free(buf);
        return P2_ERR_OPEN;
    }

    int total = 0;
    while (total < (int)fsize)
    {
        int want = (int)fsize - total;
        int r = FIO_ReadFile(f, buf + total, want);
        if (r <= 0 || r > want)
            break;
        total += r;
    }

    FIO_CloseFile(f);

    if (total != (int)fsize)
    {
        fio_free(buf);
        return P2_ERR_SHORT_READ;
    }

    *data = buf;
    *size = (int)fsize;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* picojpeg path                                                             */
/* ------------------------------------------------------------------------- */

static int pano_pico_guard(void)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    int cur = jpeg_rom_backend_current();
    if (cur == JPEG_BACKEND_ROM)
        return JPEG_ROM_DECODE_ESWITCH;

    int r = jpeg_rom_backend_acquire(JPEG_BACKEND_PICO);
    return (r == JPEG_ROM_DECODE_OK) ? 0 : r;
#else
    return 0;
#endif
}

/* Destination coordinate for a stored-orientation pixel.  The inverse of the
 * EXIF rotation mapping used by pano_rotate_frame(). */
static inline void pano_map_dst(int orientation, int dx, int dy,
                                 int dw, int dh, int* rx, int* ry)
{
    switch (orientation)
    {
        case P2_ORIENT_FLIP_H:
            *rx = dw - 1 - dx; *ry = dy; break;
        case P2_ORIENT_ROTATE_180:
            *rx = dw - 1 - dx; *ry = dh - 1 - dy; break;
        case P2_ORIENT_FLIP_V:
            *rx = dx; *ry = dh - 1 - dy; break;
        case P2_ORIENT_TRANSPOSE:
            *rx = dy; *ry = dx; break;
        case P2_ORIENT_ROTATE_90:
            *rx = dh - 1 - dy; *ry = dx; break;
        case P2_ORIENT_TRANSVERSE:
            *rx = dh - 1 - dy; *ry = dw - 1 - dx; break;
        case P2_ORIENT_ROTATE_270:
            *rx = dy; *ry = dw - 1 - dx; break;
        default: *rx = dx; *ry = dy; break;
    }
}

static int pano_decode_pico(const char* path, int scale, int orientation,
                             pano_image_t* img)
{
    int r = pano_pico_guard();
    if (r)
        return r;

    uint8_t* data = 0;
    int size = 0;
    r = pano_read_file(path, &data, &size);
    if (r)
        return r;

    if (pano_shutdown)
    {
        fio_free(data);
        return P2_ERR_CANCELLED;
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
        return P2_ERR_JPEG(status);
    }

    int w = info.m_width;
    int h = info.m_height;

    if (w <= 0 || h <= 0 || w > P2_MAX_SOURCE_W || h > P2_MAX_SOURCE_H)
    {
        fio_free(data);
        return P2_ERR_SIZE;
    }

    if (info.m_comps != 1 && info.m_comps != 3)
    {
        fio_free(data);
        return P2_ERR_JPEG_LAYOUT;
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
        return P2_ERR_JPEG_LAYOUT;
    }

    if (!info.m_pMCUBufR ||
        (info.m_comps == 3 && (!info.m_pMCUBufG || !info.m_pMCUBufB)))
    {
        fio_free(data);
        return P2_ERR_JPEG_LAYOUT;
    }

    int dw = (w + scale - 1) / scale;
    int dh = (h + scale - 1) / scale;

    if (dw <= 0 || dh <= 0 || dw > P2_MAX_DIM || dh > P2_MAX_DIM)
    {
        fio_free(data);
        return P2_ERR_SIZE;
    }

    int swap = P2_ORIENT_SWAPS_AXES(orientation);
    int ow = swap ? dh : dw;
    int oh = swap ? dw : dh;

    uint8_t* out = pano_cpu_alloc((size_t)ow * oh * 3, "frame");
    if (!out)
    {
        fio_free(data);
        return P2_ERR_NO_MEMORY;
    }

    memset(out, 0, (size_t)ow * oh * 3);

    int shift = (scale == P2_SCALE_EIGHTH) ? P2_SCALE_EIGHTH_SHIFT :
                (scale == P2_SCALE_HALF) ? P2_SCALE_HALF_SHIFT :
                P2_SCALE_QUARTER_SHIFT;
    int mask = scale - 1;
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
                    pano_rgb_free(out);
                    fio_free(data);
                    return P2_ERR_JPEG_TRUNCATED;
                }
                goto done;
            }
            if (status)
            {
                pano_rgb_free(out);
                fio_free(data);
                return P2_ERR_JPEG(status);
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
                                     ? info.m_pMCUBufR + off
                                     : info.m_pMCUBufG + off;
                    const uint8_t* B = (info.m_comps == 1)
                                     ? info.m_pMCUBufR + off
                                     : info.m_pMCUBufB + off;

                    int gx = mx * mcu_w + bx * 8;
                    int gy = my * mcu_h + by * 8;

                    for (int y = 0; y < 8; y++)
                    {
                        int sy = gy + y;
                        if (sy >= h)
                            break;
                        if (sy & mask)
                            continue;

                        for (int x = 0; x < 8; x++)
                        {
                            int sx = gx + x;
                            if (sx >= w)
                                break;
                            if (sx & mask)
                                continue;

                            int idx = y * 8 + x;
                            int rx, ry;
                            pano_map_dst(orientation, sx >> shift, sy >> shift,
                                          dw, dh, &rx, &ry);
                            uint8_t* d = out +
                                ((size_t)ry * ow + rx) * 3;

                            d[0] = R[idx];
                            d[1] = G[idx];
                            d[2] = B[idx];
                        }
                    }
                }
            }

            if ((++mcu_counter & P2_SHUTDOWN_CHECK_MASK) == 0 && pano_shutdown)
            {
                pano_rgb_free(out);
                fio_free(data);
                return P2_ERR_CANCELLED;
            }
        }
    }

done:
    if (decoded_mcus != expected_mcus)
    {
        pano_rgb_free(out);
        fio_free(data);
        return P2_ERR_JPEG_TRUNCATED;
    }

    fio_free(data);

    if (pano_finish_frame(img, out, ow, oh))
        return P2_ERR_NO_MEMORY;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* ROM path                                                                  */
/* ------------------------------------------------------------------------- */

#ifdef FEATURE_ROM_JPEG_DECODER
static int pano_decode_rom(const char* path, int scale, int orientation,
                            pano_image_t* img)
{
    /* The 450D ROM path at 1/8 writes beyond the nominal 534x356 output
     * buffer (the MCU padding is not bounded by the 256 KB tail either).
     * Pano clamps ROM 1/8 to 1/4; refuse it here if a caller slips through. */
    if (scale == P2_SCALE_EIGHTH)
        return P2_ERR_TOO_LARGE;

    int r = jpeg_rom_backend_acquire(JPEG_BACKEND_ROM);
    if (r != JPEG_ROM_DECODE_OK)
        return r;

    int max_kb = (scale == P2_SCALE_HALF) ? P2_ROM_MAX_KB_HALF
                                          : P2_ROM_MAX_KB;
    jpeg_rom_image_t src;
    r = jpeg_rom_decode_file(path, scale, max_kb, &src);
    if (r != JPEG_ROM_DECODE_OK)
        return r;

    int w = src.w;
    int h = src.h;

    if (w <= 0 || h <= 0 || w > P2_MAX_DIM || h > P2_MAX_DIM)
    {
        jpeg_rom_decode_free(&src);
        return P2_ERR_SIZE;
    }

    /* Landscape: the ROM decoder already returns packed YUV12 in exactly the
     * layout the stitch uses.  Copy it into a cacheable frame and skip both
     * the YUV->RGB and RGB->YUV passes. */
    int stride = (int)yuv12_stride(w);
    if (orientation == P2_ORIENT_NORMAL && (w & 3) == 0 && src.stride == stride)
    {
        uint8_t* yuv = pano_cpu_alloc((size_t)stride * h, "frame");
        if (!yuv)
        {
            jpeg_rom_decode_free(&src);
            return P2_ERR_NO_MEMORY;
        }

        memcpy(yuv, src.yuv, (size_t)stride * h);
        jpeg_rom_decode_free(&src);

        img->rgb = yuv;
        img->w = w;
        img->h = h;
        img->stride = stride;
        img->fmt = P2_FMT_YUV12;
        img->top = 0;
        return 0;
    }

    int swap = P2_ORIENT_SWAPS_AXES(orientation);
    int ow = swap ? h : w;
    int oh = swap ? w : h;

    uint8_t* rgb = pano_cpu_alloc((size_t)ow * oh * 3 + P2_ALLOC_PAD,
                                   "frame");
    if (!rgb)
    {
        jpeg_rom_decode_free(&src);
        return P2_ERR_NO_MEMORY;
    }

    if (orientation == P2_ORIENT_NORMAL)
    {
        for (int y = 0; y < h; y++)
        {
            const uint8_t* row = src.yuv + (uint32_t)y * (uint32_t)src.stride;
            yuv12_row_to_rgb(row, rgb + (size_t)y * w * 3, w);
        }
    }
    else
    {
        uint8_t* line = tmp_malloc((size_t)w * 3);
        if (!line)
        {
            pano_rgb_free(rgb);
            jpeg_rom_decode_free(&src);
            return P2_ERR_NO_MEMORY;
        }

        for (int sy = 0; sy < h; sy++)
        {
            const uint8_t* row = src.yuv + (uint32_t)sy * (uint32_t)src.stride;
            yuv12_row_to_rgb(row, line, w);

            for (int sx = 0; sx < w; sx++)
            {
                int rx, ry;
                pano_map_dst(orientation, sx, sy, w, h, &rx, &ry);
                uint8_t* d = rgb + ((size_t)ry * ow + rx) * 3;
                const uint8_t* s = line + (size_t)sx * 3;
                d[0] = s[0];
                d[1] = s[1];
                d[2] = s[2];
            }
        }

        tmp_free(line);
    }

    jpeg_rom_decode_free(&src);

    if (pano_finish_frame(img, rgb, ow, oh))
        return P2_ERR_NO_MEMORY;
    return 0;
}
#endif

/* ------------------------------------------------------------------------- */
/* public                                                                    */
/* ------------------------------------------------------------------------- */

int pano_decode(const char* path, int scale, int orientation,
                 pano_image_t* img)
{
    if (!path || !img ||
        (scale != P2_SCALE_HALF && scale != P2_SCALE_QUARTER &&
         scale != P2_SCALE_EIGHTH))
        return P2_ERR_ARG;

    if (orientation < P2_ORIENT_NORMAL || orientation > P2_ORIENT_MAX)
        orientation = P2_ORIENT_NORMAL;

    img->rgb = 0;
    img->w = 0;
    img->h = 0;
    img->stride = 0;
    img->fmt = P2_FMT_RGB;
    img->top = 0;

    int decoder = pano_decoder;
    if (decoder < 0 || decoder >= P2_DECODER_COUNT)
        decoder = P2_DECODER_AUTO;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (decoder == P2_DECODER_ROM)
        return pano_decode_rom(path, scale, orientation, img);

    if (decoder == P2_DECODER_AUTO)
    {
        /* Auto prefers ROM.  Only use picojpeg when another module already
         * claimed the Pico backend; a free backend is taken by ROM here. */
        if (jpeg_rom_backend_current() == JPEG_BACKEND_PICO)
            return pano_decode_pico(path, scale, orientation, img);
        return pano_decode_rom(path, scale, orientation, img);
    }
#else
    if (decoder == P2_DECODER_ROM)
        return P2_ERR_ROM_NOT_BUILT;
#endif

    return pano_decode_pico(path, scale, orientation, img);
}

void pano_image_free(pano_image_t* img)
{
    if (!img)
        return;

    if (img->rgb)
    {
        clean_d_cache();
        pano_rgb_free(img->rgb);
        img->rgb = 0;
    }
    img->w = 0;
    img->h = 0;
    img->stride = 0;
    img->fmt = P2_FMT_RGB;
    img->top = 0;
}

/* Reorient a decoded frame for the EXIF Orientation tag.  The cacheable
 * buffer uses pano_cpu_alloc() so pano_image_free() can release it. */
int pano_rotate_frame(pano_image_t* img, int orientation)
{
    if (!img || !img->rgb || img->w <= 0 || img->h <= 0 ||
        img->fmt != P2_FMT_RGB)
        return P2_ERR_ARG;
    if (orientation < P2_ORIENT_FLIP_H || orientation > P2_ORIENT_MAX)
        return 0;

    int w = img->w;
    int h = img->h;
    int swap = P2_ORIENT_SWAPS_AXES(orientation);
    int ow = swap ? h : w;
    int oh = swap ? w : h;

    uint8_t* out = pano_cpu_alloc((size_t)ow * oh * 3, "rotate");
    if (!out)
        return P2_ERR_NO_MEMORY;

    for (int y = 0; y < oh; y++)
    {
        for (int x = 0; x < ow; x++)
        {
            int sx = x;
            int sy = y;

            switch (orientation)
            {
                case P2_ORIENT_FLIP_H:
                    sx = w - 1 - x; sy = y; break;
                case P2_ORIENT_ROTATE_180:
                    sx = w - 1 - x; sy = h - 1 - y; break;
                case P2_ORIENT_FLIP_V:
                    sx = x; sy = h - 1 - y; break;
                case P2_ORIENT_TRANSPOSE:
                    sx = y; sy = x; break;
                case P2_ORIENT_ROTATE_90:
                    sx = y; sy = h - 1 - x; break;
                case P2_ORIENT_TRANSVERSE:
                    sx = w - 1 - y; sy = h - 1 - x; break;
                case P2_ORIENT_ROTATE_270:
                    sx = w - 1 - y; sy = x; break;
                default: break;
            }

            const uint8_t* src = img->rgb +
                ((size_t)sy * w + sx) * 3;
            uint8_t* dst = out + ((size_t)y * ow + x) * 3;
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
        }
    }

    clean_d_cache();
    pano_rgb_free(img->rgb);
    img->rgb = out;
    img->w = ow;
    img->h = oh;
    img->stride = 0;
    img->fmt = P2_FMT_RGB;
    img->top = 0;
    return 0;
}

const char* pano_decoder_name(void)
{
    int decoder = pano_decoder;
    if (decoder < 0 || decoder >= P2_DECODER_COUNT)
        decoder = P2_DECODER_AUTO;

    if (decoder == P2_DECODER_PICO)
        return "Pico";

    if (decoder == P2_DECODER_ROM)
    {
#ifdef FEATURE_ROM_JPEG_DECODER
        return "ROM";
#else
        return "ROM (n/a)";
#endif
    }

#ifdef FEATURE_ROM_JPEG_DECODER
    /* Auto uses ROM unless another module already claimed Pico. */
    return (jpeg_rom_backend_current() == JPEG_BACKEND_PICO)
         ? "Auto: Pico" : "Auto: ROM";
#else
    return "Auto: Pico";
#endif
}

int pano_decoder_available(void)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    return 1;
#else
    return 0;
#endif
}

/* True when the next pano_decode() will take the ROM path.  Used to decide
 * whether the 1/4 overlap probe is cheap enough to run. */
int pano_decoder_is_rom(void)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    int decoder = pano_decoder;
    if (decoder < 0 || decoder >= P2_DECODER_COUNT)
        decoder = P2_DECODER_AUTO;

    if (decoder == P2_DECODER_ROM)
        return 1;
    if (decoder == P2_DECODER_AUTO)
        return jpeg_rom_backend_current() != JPEG_BACKEND_PICO;
#endif
    return 0;
}
