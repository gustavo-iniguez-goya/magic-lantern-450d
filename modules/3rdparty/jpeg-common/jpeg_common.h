/**
 * Shared JPEG scaffolding for modules.
 *
 * This is ordinary source compiled into each module (like picojpeg), not a
 * binary library: ML modules must not depend on each other (PITFALLS 15.8).
 * The helpers are `static inline`, so a module only pays for the ones it
 * uses and no extra global symbols reach the module loader.
 *
 * It wraps picojpeg's memory-source callback, structural validation and the
 * MCU loop, so a module only writes the per-MCU work that makes it unique.
 *
 * Usage:
 *
 *     jpeg_dec_t d;
 *     int r = jpeg_open(&d, data, size, 0);
 *     if (r) return r;
 *     if (d.info.m_width > MY_MAX_W || d.info.m_height > MY_MAX_H)
 *         return -2;
 *     while ((r = jpeg_next(&d)) == 1)
 *         jpeg_mcu_rgb(&d, out, d.info.m_width, d.info.m_height);
 *     if (r < 0) return r;
 *     if (jpeg_finish(&d)) return -4;
 *
 * Errors: -1 bad arguments, -2 bad image dimensions, -3 unsupported
 * layout/components, -4 incomplete decode, -10 - pjpeg status.
 *
 * The caller owns `data`; pass a CPU-visible pointer (ml_dma_snapshot() if
 * it came from FIO/DMA).
 *
 * Include this from a single .c file per module: the inline copies are
 * per translation unit.
 */

#ifndef _jpeg_common_h_
#define _jpeg_common_h_

#include <stdint.h>
#include <string.h>

#include "picojpeg.h"

#define JPEG_MAX_MCUS (1024 * 1024)

typedef struct
{
    const uint8_t* data;
    int size;
    int pos;
} jpeg_src_t;

typedef struct
{
    jpeg_src_t src;
    pjpeg_image_info_t info;

    int mcu_w, mcu_h;
    int blocks_x, blocks_y;
    int mcus_total;
    int mcus_done;

    int mx, my;   /* current MCU position */
    int gx, gy;   /* current MCU origin, in pixels */
} jpeg_dec_t;

static inline unsigned char jpeg_common_need_bytes(unsigned char* buf,
                                                   unsigned char buf_size,
                                                   unsigned char* bytes_read,
                                                   void* data)
{
    jpeg_src_t* src = data;
    if (!src || !buf || !bytes_read)
        return 1;

    int left = src->size - src->pos;
    int n = buf_size;

    if (n > left)
        n = left;
    if (n < 0)
        n = 0;

    if (n > 0)
        memcpy(buf, src->data + src->pos, n);

    src->pos += n;
    *bytes_read = (unsigned char)n;
    return 0;
}

static inline int jpeg_open(jpeg_dec_t* d, const uint8_t* data, int size,
                            int reduce)
{
    if (!d || !data || size <= 0)
        return -1;

    memset(d, 0, sizeof(*d));
    d->src.data = data;
    d->src.size = size;

    unsigned char status = pjpeg_decode_init(&d->info, jpeg_common_need_bytes,
                                             &d->src, (unsigned char)reduce);
    if (status)
        return -10 - (int)status;

    if (d->info.m_width <= 0 || d->info.m_height <= 0)
        return -2;

    if (d->info.m_comps != 1 && d->info.m_comps != 3)
        return -3;

    /* picojpeg's MCU buffers are 256 bytes each and support at most four
     * 8x8 blocks per MCU.  Reject anything else before indexing them. */
    if (d->info.m_MCUWidth < 8 || d->info.m_MCUHeight < 8 ||
        (d->info.m_MCUWidth & 7) || (d->info.m_MCUHeight & 7))
        return -3;

    d->mcu_w = d->info.m_MCUWidth;
    d->mcu_h = d->info.m_MCUHeight;
    d->blocks_x = d->mcu_w / 8;
    d->blocks_y = d->mcu_h / 8;

    if (d->blocks_x <= 0 || d->blocks_y <= 0 ||
        (d->blocks_x * d->blocks_y) > 4)
        return -3;

    if (d->info.m_MCUSPerRow <= 0 || d->info.m_MCUSPerCol <= 0)
        return -3;

    d->mcus_total = d->info.m_MCUSPerRow * d->info.m_MCUSPerCol;
    if (d->mcus_total <= 0 || d->mcus_total > JPEG_MAX_MCUS)
        return -3;

    if (!d->info.m_pMCUBufR ||
        (d->info.m_comps == 3 && (!d->info.m_pMCUBufG || !d->info.m_pMCUBufB)))
        return -3;

    return 0;
}

static inline int jpeg_next(jpeg_dec_t* d)
{
    if (!d)
        return -1;

    /* Advance to the MCU we are about to decode.  mx/my therefore describe
     * the *current* MCU while the caller inspects its blocks. */
    if (d->mcus_done > 0)
    {
        if (++d->mx >= d->info.m_MCUSPerRow)
        {
            d->mx = 0;
            d->my++;
        }
    }

    unsigned char status = pjpeg_decode_mcu();
    if (status == PJPG_NO_MORE_BLOCKS)
        return 0;
    if (status)
        return -10 - (int)status;

    d->gx = d->mx * d->mcu_w;
    d->gy = d->my * d->mcu_h;
    d->mcus_done++;

    return 1;
}

static inline int jpeg_finish(jpeg_dec_t* d)
{
    if (!d)
        return -1;
    return (d->mcus_done == d->mcus_total) ? 0 : -4;
}

/* Sample pointer for block (bx,by) of the current MCU, component 0=R/Y,
 * 1=G, 2=B.  Valid until the next jpeg_next().  comp 1/2 are NULL for a
 * grayscale image.  For reduce != 0 the block holds one sample. */
static inline const uint8_t* jpeg_block(jpeg_dec_t* d, int by, int bx, int comp)
{
    if (!d || by < 0 || by >= d->blocks_y || bx < 0 || bx >= d->blocks_x)
        return 0;

    const uint8_t* base = (comp == 0) ? d->info.m_pMCUBufR
                        : (comp == 1) ? d->info.m_pMCUBufG
                        : (comp == 2) ? d->info.m_pMCUBufB
                        : 0;
    if (!base)
        return 0;

    /* YH1V2 keeps the two luma blocks 128 bytes apart; every other layout
     * packs whole 8x8 blocks back to back.  With reduce != 0 each block
     * holds a single sample at its offset. */
    int block = by * d->blocks_x + bx;
    int off = (d->info.m_scanType == PJPG_YH1V2)
            ? (block ? 128 : 0)
            : block * 64;
    return base + off;
}

/* Copy the current MCU into an RGB888 image of out_w x out_h. */
static inline void jpeg_mcu_rgb(jpeg_dec_t* d, uint8_t* out, int out_w,
                                int out_h)
{
    if (!d || !out || out_w <= 0 || out_h <= 0)
        return;

    for (int by = 0; by < d->blocks_y; by++)
    {
        for (int bx = 0; bx < d->blocks_x; bx++)
        {
            const uint8_t* R = jpeg_block(d, by, bx, 0);
            const uint8_t* G = (d->info.m_comps == 1)
                             ? R : jpeg_block(d, by, bx, 1);
            const uint8_t* B = (d->info.m_comps == 1)
                             ? R : jpeg_block(d, by, bx, 2);
            if (!R || !G || !B)
                continue;

            int gx = d->gx + bx * 8;
            int gy = d->gy + by * 8;
            if (gx >= out_w || gy >= out_h)
                continue;

            for (int y = 0; y < 8; y++)
            {
                int py = gy + y;
                if (py >= out_h)
                    break;

                uint8_t* row = out + ((size_t)py * out_w + gx) * 3;

                for (int x = 0; x < 8; x++)
                {
                    if (gx + x >= out_w)
                        break;

                    int idx = y * 8 + x;
                    row[x * 3 + 0] = R[idx];
                    row[x * 3 + 1] = G[idx];
                    row[x * 3 + 2] = B[idx];
                }
            }
        }
    }
}

/* Copy the current MCU's luma into an 8-bit image of out_w x out_h. */
static inline void jpeg_mcu_luma(jpeg_dec_t* d, uint8_t* out, int out_w,
                                 int out_h)
{
    if (!d || !out || out_w <= 0 || out_h <= 0)
        return;

    for (int by = 0; by < d->blocks_y; by++)
    {
        for (int bx = 0; bx < d->blocks_x; bx++)
        {
            const uint8_t* R = jpeg_block(d, by, bx, 0);
            const uint8_t* G = (d->info.m_comps == 1)
                             ? R : jpeg_block(d, by, bx, 1);
            const uint8_t* B = (d->info.m_comps == 1)
                             ? R : jpeg_block(d, by, bx, 2);
            if (!R || !G || !B)
                continue;

            int gx = d->gx + bx * 8;
            int gy = d->gy + by * 8;
            if (gx >= out_w || gy >= out_h)
                continue;

            for (int y = 0; y < 8; y++)
            {
                int py = gy + y;
                if (py >= out_h)
                    break;

                uint8_t* row = out + (size_t)py * out_w + gx;

                for (int x = 0; x < 8; x++)
                {
                    if (gx + x >= out_w)
                        break;

                    int idx = y * 8 + x;
                    int luma = (d->info.m_comps == 1)
                             ? R[idx]
                             : (77 * R[idx] + 150 * G[idx] + 29 * B[idx]) >> 8;
                    row[x] = (uint8_t)luma;
                }
            }
        }
    }
}

/* Write one RGB sample per 8x8 block into a block-resolution RGB888 image
 * (out_w = mcus_x * blocks_x, out_h = mcus_y * blocks_y). */
static inline void jpeg_mcu_rgb8(jpeg_dec_t* d, uint8_t* out, int out_w,
                                 int out_h)
{
    if (!d || !out || out_w <= 0 || out_h <= 0)
        return;

    for (int by = 0; by < d->blocks_y; by++)
    {
        for (int bx = 0; bx < d->blocks_x; bx++)
        {
            int gx = d->mx * d->blocks_x + bx;
            int gy = d->my * d->blocks_y + by;
            if (gx >= out_w || gy >= out_h)
                continue;

            const uint8_t* R = jpeg_block(d, by, bx, 0);
            const uint8_t* G = (d->info.m_comps == 1)
                             ? R : jpeg_block(d, by, bx, 1);
            const uint8_t* B = (d->info.m_comps == 1)
                             ? R : jpeg_block(d, by, bx, 2);
            if (!R || !G || !B)
                continue;

            int o = (gy * out_w + gx) * 3;
            out[o + 0] = R[0];
            out[o + 1] = G[0];
            out[o + 2] = B[0];
        }
    }
}

#endif
