/* EXIF thumbnail extraction, picojpeg decoding and the blend row
 * helpers shared with the hardware decoder (stacker_jpeg_hw.c). */

#include "stacker.h"
#include "stacker_jpeg_int.h"
#include "picojpeg.h"
#include "jpeg_common.h"
#include "exif-thumb.h"
#include <yuv12.h>
#include <mem.h>
#ifdef FEATURE_ROM_JPEG_DECODER
#include <jpeg-rom-decode.h>
#endif

#define STACKER_Y(r, g, b) yuv12_luma((r), (g), (b))
#define STACKER_U(r, g, b) yuv12_chroma_u((r), (g), (b))
#define STACKER_V(r, g, b) yuv12_chroma_v((r), (g), (b))

/* Picojpeg and the native decoder must not share a boot. */
static int stacker_pico_guard(void)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    if (jpeg_rom_backend_acquire(JPEG_BACKEND_PICO) != JPEG_ROM_DECODE_OK)
    {
        stacker_logf("picojpeg: hardware decoder already used this boot");
        return 0;
    }
#endif
    return 1;
}

static uint8_t* stacker_scratch_rgb;

static int stacker_ensure_buffers(void)
{
    if (!stacker_scratch_rgb)
        stacker_scratch_rgb = malloc(STACKER_MAX_THUMB_PIXELS * 3);

    return stacker_scratch_rgb != 0;
}

void stacker_release_buffers(void)
{
    if (stacker_scratch_rgb)
    {
        free(stacker_scratch_rgb);
        stacker_scratch_rgb = 0;
    }
}

/* ------------------------------------------------------------------------- */
/* picojpeg memory source                                                    */
/* ------------------------------------------------------------------------- */

/* Decode a baseline JPEG into an RGB buffer.  The thumbnail is small
 * (normally 160x120 or 256x192), so it is copied MCU by MCU. */
static int stacker_decode_jpeg_rgb(const uint8_t* data, int size,
                                   uint8_t* out, int cap,
                                   int* ow, int* oh)
{
    if (!data || size <= 0 || !out || cap <= 0 || !ow || !oh)
        return STACKER_EFAIL;
    if (!stacker_pico_guard())
        return STACKER_EBACKEND;

    jpeg_dec_t d;
    int r = jpeg_open(&d, (const uint8_t*)ml_dma_snapshot(data), size, 0);
    if (r != 0)
        return r;

    int w = d.info.m_width;
    int h = d.info.m_height;

    if (w > STACKER_MAX_THUMB_W || h > STACKER_MAX_THUMB_H ||
        (w * h) > STACKER_MAX_THUMB_PIXELS || (w * h * 3) > cap)
        return STACKER_EIMAGE;

    while ((r = jpeg_next(&d)) == 1)
        jpeg_mcu_rgb(&d, out, w, h);

    if (r < 0)
        return r;
    if (jpeg_finish(&d) != 0)
        return STACKER_EDECODE;

    *ow = w;
    *oh = h;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* full-size JPEG streaming                                                  */
/* ------------------------------------------------------------------------- */

static int stacker_read_jpeg_file(const char* path, uint8_t** data, int* size)
{
    if (!path || !data || !size)
        return STACKER_EFAIL;

    *data = 0;
    *size = 0;

    if (!stacker_wait_menu_closed() || stacker_shutdown)
        return STACKER_EFAIL;

    uint32_t fsize = 0;
    if (FIO_GetFileSize(path, &fsize) != 0)
        return STACKER_EIMAGE;
    if (fsize < 4 || fsize > STACKER_MAX_JPEG_BYTES)
        return STACKER_ELAYOUT;

    int rsize = 0;
    uint8_t* buf = read_entire_file(path, &rsize);
    if (!buf)
        return STACKER_EDECODE;

    if ((uint32_t)rsize != fsize || stacker_shutdown)
    {
        fio_free(buf);
        return STACKER_EREAD;
    }

    *data = buf;
    *size = rsize;
    return 0;
}

/* Decode a full JPEG at 1/8 scale (one DC sample per 8x8 block) and keep the
 * luma plane.  Adapted from bolt_det's bolt_decode_jpeg8().  This is much
 * cheaper than a full IDCT and gives ~534x356 on a 450D, which is precise
 * enough for full-resolution translation alignment. */
int stacker_decode_jpeg8_luma(const char* path, uint8_t** luma,
                              int* ow, int* oh, int* fw, int* fh)
{
    if (!path || !luma || !ow || !oh || !fw || !fh)
        return STACKER_EFAIL;
    if (!stacker_pico_guard())
        return STACKER_EBACKEND;

    *luma = 0;
    *ow = *oh = 0;
    *fw = *fh = 0;

    uint8_t* data = 0;
    int size = 0;
    int rr = stacker_read_jpeg_file(path, &data, &size);
    if (rr)
        return rr;

    if (stacker_shutdown)
    {
        fio_free(data);
        return STACKER_ECANCEL;
    }

    jpeg_src_t src;
    src.data = (const uint8_t*)ml_dma_snapshot(data);
    src.size = size;
    src.pos = 0;

    pjpeg_image_info_t info;
    unsigned char status = pjpeg_decode_init(&info, jpeg_common_need_bytes,
                                             &src, 1);
    if (status)
    {
        fio_free(data);
        return STACKER_EPJPG(status);
    }

    if (info.m_width <= 0 || info.m_height <= 0 ||
        info.m_width > STACKER_MAX_IMAGE_W ||
        info.m_height > STACKER_MAX_IMAGE_H)
    {
        fio_free(data);
        return STACKER_EIMAGE;
    }

    if (info.m_comps != 1 && info.m_comps != 3)
    {
        fio_free(data);
        return STACKER_ELAYOUT;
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
        return STACKER_ELAYOUT;
    }

    if (!info.m_pMCUBufR ||
        (info.m_comps == 3 && (!info.m_pMCUBufG || !info.m_pMCUBufB)))
    {
        fio_free(data);
        return STACKER_ELAYOUT;
    }

    int w = info.m_MCUSPerRow * blocks_x;
    int h = info.m_MCUSPerCol * blocks_y;

    if (w <= 0 || h <= 0 || w > STACKER_MAX_ALIGN_W || h > STACKER_MAX_ALIGN_H)
    {
        fio_free(data);
        return STACKER_EIMAGE;
    }

    uint8_t* out = malloc((size_t)w * h);
    if (!out)
    {
        fio_free(data);
        return STACKER_ENOMEM;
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
                    free(out);
                    fio_free(data);
                    return STACKER_EDECODE;
                }
                goto done;
            }
            if (status)
            {
                free(out);
                fio_free(data);
                return STACKER_EPJPG(status);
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

                    int value;
                    if (info.m_comps == 1)
                    {
                        value = info.m_pMCUBufR[off];
                    }
                    else
                    {
                        value = (77 * info.m_pMCUBufR[off] +
                                 150 * info.m_pMCUBufG[off] +
                                 29 * info.m_pMCUBufB[off]) >> 8;
                    }

                    out[gy * w + gx] = (uint8_t)value;
                }
            }

            if ((++mcu_counter & 0x7F) == 0)
            {
                if (stacker_shutdown)
                {
                    free(out);
                    fio_free(data);
                    return STACKER_ECANCEL;
                }
                msleep(1);
            }
        }
    }

done:
    if (decoded_mcus != expected_mcus)
    {
        free(out);
        fio_free(data);
        return STACKER_EDECODE;
    }

    fio_free(data);

    *luma = out;
    *ow = w;
    *oh = h;
    *fw = info.m_width;
    *fh = info.m_height;
    return 0;
}

int stacker_process_full_jpeg(const char* path, uint8_t** acc,
                              int* acc_w, int* acc_h,
                              int blend_mode, int blended, int zone)
{
    if (!path || !acc || !acc_w || !acc_h)
        return STACKER_EFAIL;
    if (blend_mode != STACKER_BLEND_MAX &&
        blend_mode != STACKER_BLEND_MIN &&
        blend_mode != STACKER_BLEND_AVERAGE &&
        blend_mode != STACKER_BLEND_SUM &&
        blend_mode != STACKER_BLEND_SCREEN &&
        blend_mode != STACKER_BLEND_TRAILS &&
        blend_mode != STACKER_BLEND_ZONES)
        return STACKER_EIMAGE;
    if (blend_mode == STACKER_BLEND_ZONES &&
        (zone < 0 || zone >= STACKER_ZONES))
        return STACKER_EIMAGE;
    if (!stacker_pico_guard())
        return STACKER_EBACKEND;

    uint8_t* data = 0;
    int size = 0;
    int rr = stacker_read_jpeg_file(path, &data, &size);
    if (rr)
        return rr;

    if (stacker_shutdown)
    {
        fio_free(data);
        return STACKER_ECANCEL;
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
        return STACKER_EPJPG(status);
    }

    int w = info.m_width;
    int h = info.m_height;

    if (w <= 0 || h <= 0 || w > STACKER_MAX_IMAGE_W || h > STACKER_MAX_IMAGE_H)
    {
        fio_free(data);
        return STACKER_EIMAGE;
    }

    if (info.m_comps != 1 && info.m_comps != 3)
    {
        fio_free(data);
        return STACKER_ELAYOUT;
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
        return STACKER_ELAYOUT;
    }

    if (!info.m_pMCUBufR ||
        (info.m_comps == 3 && (!info.m_pMCUBufG || !info.m_pMCUBufB)))
    {
        fio_free(data);
        return STACKER_ELAYOUT;
    }

    if (!*acc)
    {
        uint32_t bytes = yuv12_bytes(w, h);

        *acc = yuv12_alloc(bytes);
        if (!*acc)
        {
            fio_free(data);
            return STACKER_ENOMEM;
        }

        *acc_w = w;
        *acc_h = h;
        memset(*acc, 0, bytes);
    }
    else if (w != *acc_w || h != *acc_h)
    {
        fio_free(data);
        return STACKER_ESIZE;
    }

    int yuv_stride = (int)yuv12_stride(w);

    /* Zones are copied in 4-pixel YUV groups.  Snap the boundaries down to a
     * group edge so the bands meet without gaps.  The first frame is the
     * full-frame fallback background.  The right edge keeps `w` so the final
     * padded group of a non-multiple-of-4 width is included. */
    int zone_base = (blended == 0);
    int zone_x0 = 0;
    int zone_x1 = w;
    if (blend_mode == STACKER_BLEND_ZONES && !zone_base)
    {
        zone_x0 = (w * zone / STACKER_ZONES) & ~3;
        zone_x1 = (zone == STACKER_ZONES - 1)
                ? w
                : ((w * (zone + 1) / STACKER_ZONES) & ~3);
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
                fio_free(data);
                return (decoded_mcus < expected_mcus) ? -4 : 0;
            }
            if (status)
            {
                fio_free(data);
                return STACKER_EPJPG(status);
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

                        uint8_t* row = *acc + (uint32_t)py * (uint32_t)yuv_stride;

                        for (int x = 0; x < 8; x += 4)
                        {
                            int px = gx + x;
                            if (px >= w)
                                break;

                            if (blend_mode == STACKER_BLEND_ZONES &&
                                !zone_base &&
                                (px < zone_x0 || px >= zone_x1))
                                continue;

                            int rr[4], gg[4], bb[4];
                            for (int i = 0; i < 4; i++)
                            {
                                int sx = x + i;
                                int srcx = gx + sx;
                                if (srcx >= w)
                                    srcx = w - 1 - gx;
                                if (srcx < 0) srcx = 0;
                                if (srcx > 7) srcx = 7;

                                int idx = y * 8 + srcx;
                                rr[i] = R[idx];
                                gg[i] = G[idx];
                                bb[i] = B[idx];
                            }

                            int y0 = STACKER_Y(rr[0], gg[0], bb[0]);
                            int y1 = STACKER_Y(rr[1], gg[1], bb[1]);
                            int y2 = STACKER_Y(rr[2], gg[2], bb[2]);
                            int y3 = STACKER_Y(rr[3], gg[3], bb[3]);

                            int r = (rr[0] + rr[1] + rr[2] + rr[3] + 2) >> 2;
                            int g = (gg[0] + gg[1] + gg[2] + gg[3] + 2) >> 2;
                            int b = (bb[0] + bb[1] + bb[2] + bb[3] + 2) >> 2;
                            int u = STACKER_U(r, g, b);
                            int v = STACKER_V(r, g, b);

                            uint8_t* p = row + (uint32_t)(px / 4) * 6;
                            int n1 = blended + 1;

                            if (blend_mode == STACKER_BLEND_ZONES)
                            {
                                /* Collage, not a blend: the first frame is
                                 * the full background, later frames replace
                                 * only their own vertical third. */
                                p[0] = (uint8_t)(int8_t)u;
                                p[1] = (uint8_t)y0;
                                p[2] = (uint8_t)(int8_t)v;
                                p[3] = (uint8_t)y1;
                                p[4] = (uint8_t)y2;
                                p[5] = (uint8_t)y3;
                            }
                            else if (blended == 0)
                            {
                                /* Initialize directly: U/V are signed, so a
                                 * zero-filled accumulator would bias Max. */
                                p[0] = (uint8_t)(int8_t)u;
                                p[1] = (uint8_t)y0;
                                p[2] = (uint8_t)(int8_t)v;
                                p[3] = (uint8_t)y1;
                                p[4] = (uint8_t)y2;
                                p[5] = (uint8_t)y3;
                            }
                            else if (blend_mode == STACKER_BLEND_MAX)
                            {
                                if (y0 > p[1]) p[1] = (uint8_t)y0;
                                if (y1 > p[3]) p[3] = (uint8_t)y1;
                                if (y2 > p[4]) p[4] = (uint8_t)y2;
                                if (y3 > p[5]) p[5] = (uint8_t)y3;
                                if (u > (int8_t)p[0]) p[0] = (uint8_t)(int8_t)u;
                                if (v > (int8_t)p[2]) p[2] = (uint8_t)(int8_t)v;
                            }
                            else if (blend_mode == STACKER_BLEND_MIN)
                            {
                                if (y0 < p[1]) p[1] = (uint8_t)y0;
                                if (y1 < p[3]) p[3] = (uint8_t)y1;
                                if (y2 < p[4]) p[4] = (uint8_t)y2;
                                if (y3 < p[5]) p[5] = (uint8_t)y3;
                                if ((int8_t)u < (int8_t)p[0])
                                    p[0] = (uint8_t)(int8_t)u;
                                if ((int8_t)v < (int8_t)p[2])
                                    p[2] = (uint8_t)(int8_t)v;
                            }
                            else if (blend_mode == STACKER_BLEND_SUM ||
                                     blend_mode == STACKER_BLEND_SCREEN)
                            {
                                int s0, s1, s2, s3;

                                if (blend_mode == STACKER_BLEND_SUM)
                                {
                                    s0 = p[1] + y0;
                                    s1 = p[3] + y1;
                                    s2 = p[4] + y2;
                                    s3 = p[5] + y3;
                                }
                                else
                                {
                                    s0 = p[1] + y0 - (p[1] * y0 + 127) / 255;
                                    s1 = p[3] + y1 - (p[3] * y1 + 127) / 255;
                                    s2 = p[4] + y2 - (p[4] * y2 + 127) / 255;
                                    s3 = p[5] + y3 - (p[5] * y3 + 127) / 255;
                                }

                                p[1] = (uint8_t)(s0 > 255 ? 255 : s0);
                                p[3] = (uint8_t)(s1 > 255 ? 255 : s1);
                                p[4] = (uint8_t)(s2 > 255 ? 255 : s2);
                                p[5] = (uint8_t)(s3 > 255 ? 255 : s3);

                                /* Luma adds; chroma stays a running mean. */
                                p[0] = (uint8_t)(int8_t)
                                    (((int8_t)p[0] * blended + u + n1 / 2) / n1);
                                p[2] = (uint8_t)(int8_t)
                                    (((int8_t)p[2] * blended + v + n1 / 2) / n1);
                            }
                            else if (blend_mode == STACKER_BLEND_TRAILS)
                            {
                                int decay = stacker_trail_decay;
                                if (decay < 0) decay = 0;
                                if (decay > 100) decay = 100;
                                int d = decay * 255 / 100;

                                int d0 = (p[1] * d + 127) / 255;
                                int d1 = (p[3] * d + 127) / 255;
                                int d2 = (p[4] * d + 127) / 255;
                                int d3 = (p[5] * d + 127) / 255;

                                int prev_max = d0 > d1 ? d0 : d1;
                                if (d2 > prev_max) prev_max = d2;
                                if (d3 > prev_max) prev_max = d3;

                                int new_max = y0 > y1 ? y0 : y1;
                                if (y2 > new_max) new_max = y2;
                                if (y3 > new_max) new_max = y3;

                                /* Keep the chroma of whichever frame wins. */
                                if (new_max > prev_max)
                                {
                                    p[0] = (uint8_t)(int8_t)u;
                                    p[2] = (uint8_t)(int8_t)v;
                                }

                                p[1] = (uint8_t)(y0 > d0 ? y0 : d0);
                                p[3] = (uint8_t)(y1 > d1 ? y1 : d1);
                                p[4] = (uint8_t)(y2 > d2 ? y2 : d2);
                                p[5] = (uint8_t)(y3 > d3 ? y3 : d3);
                            }
                            else
                            {
                                p[0] = (uint8_t)(int8_t)
                                    (((int8_t)p[0] * blended + u + n1 / 2) / n1);
                                p[1] = (uint8_t)
                                    ((p[1] * blended + y0 + n1 / 2) / n1);
                                p[2] = (uint8_t)(int8_t)
                                    (((int8_t)p[2] * blended + v + n1 / 2) / n1);
                                p[3] = (uint8_t)
                                    ((p[3] * blended + y1 + n1 / 2) / n1);
                                p[4] = (uint8_t)
                                    ((p[4] * blended + y2 + n1 / 2) / n1);
                                p[5] = (uint8_t)
                                    ((p[5] * blended + y3 + n1 / 2) / n1);
                            }
                        }
                    }
                }
            }

            if ((++mcu_counter & 0x3F) == 0 && stacker_shutdown)
            {
                fio_free(data);
                return STACKER_ECANCEL;
            }
        }
    }

    if (decoded_mcus != expected_mcus)
    {
        fio_free(data);
        return STACKER_EDECODE;
    }

    fio_free(data);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* full-size focus stack                                                     */
/* ------------------------------------------------------------------------- */

/* The source-frame dimensions of the currently allocated focus maps.  Only
 * one focus worker runs at a time; this lets later frames reject a different
 * full-frame size after the output has been cropped. */
static int stacker_focus_src_w;
static int stacker_focus_src_h;

void stacker_focus_update_row(int y, int w,
                                     const uint8_t* above,
                                     const uint8_t* mid,
                                     const uint8_t* below,
                                     const uint8_t* rgb,
                                     uint8_t* best_rgb,
                                     uint8_t* best_sharp,
                                     int force,
                                     int dx, int dy,
                                     int crop_x0, int crop_y0,
                                     int cw, int ch)
{
    int oy = y - dy - crop_y0;
    if (oy < 0 || oy >= ch)
        return;

    int margin = stacker_focus_margin;
    if (margin < 0) margin = 0;
    if (margin > 16) margin = 16;

    for (int x = 0; x < w; x++)
    {
        int ox = x - dx - crop_x0;
        if (ox < 0 || ox >= cw)
            continue;

        int xm = (x > 0) ? x - 1 : x;
        int xp = (x + 1 < w) ? x + 1 : x;

        /* Local 3x3 Sobel focus score.  A single-pixel Laplacian lets JPEG
         * noise and misaligned edges win isolated pixels, which shows up as
         * speckles around object boundaries. */
        int gx = (above[xp] + 2 * mid[xp] + below[xp])
               - (above[xm] + 2 * mid[xm] + below[xm]);
        int gy = (below[xm] + 2 * below[x] + below[xp])
               - (above[xm] + 2 * above[x] + above[xp]);

        if (gx < 0) gx = -gx;
        if (gy < 0) gy = -gy;

        int score = (gx + gy) >> 3;
        if (score > 255) score = 255;

        int idx = oy * cw + ox;

        if (force || score > best_sharp[idx] + margin)
        {
            best_sharp[idx] = (uint8_t)score;
            best_rgb[idx * 3 + 0] = rgb[x * 3 + 0];
            best_rgb[idx * 3 + 1] = rgb[x * 3 + 1];
            best_rgb[idx * 3 + 2] = rgb[x * 3 + 2];
        }
    }
}

static void stacker_focus_compute_mcu_row(
    int y0, int mcu_h, int w, int h,
    const uint8_t* luma_ring, int row_luma_bytes,
    const uint8_t* rgb_ring, int row_rgb_bytes,
    int mid_slot, int above_slot, int below_slot,
    int above_valid, int below_valid,
    uint8_t* best_rgb, uint8_t* best_sharp, int force,
    int dx, int dy, int crop_x0, int crop_y0, int cw, int ch)
{
    for (int yy = 0; yy < mcu_h; yy++)
    {
        int y = y0 + yy;
        if (y >= h)
            break;

        const uint8_t* mid =
            luma_ring + mid_slot * row_luma_bytes + yy * w;

        const uint8_t* above;
        if (yy == 0)
        {
            above = above_valid
                  ? luma_ring + above_slot * row_luma_bytes +
                    (mcu_h - 1) * w
                  : mid;
        }
        else
        {
            above = mid - w;
        }

        const uint8_t* below;
        if (y + 1 >= h)
            below = mid;
        else if (yy < mcu_h - 1)
            below = mid + w;
        else if (below_valid)
            below = luma_ring + below_slot * row_luma_bytes;
        else
            below = mid;

        const uint8_t* rgb =
            rgb_ring + mid_slot * row_rgb_bytes + yy * w * 3;

        stacker_focus_update_row(y, w, above, mid, below, rgb,
                                 best_rgb, best_sharp, force,
                                 dx, dy, crop_x0, crop_y0, cw, ch);
    }
}


int stacker_process_full_focus(const char* path, uint8_t** best_rgb,
                               uint8_t** best_sharp,
                               int* best_w, int* best_h, int force,
                               int crop_pct, int dx, int dy)
{
    if (!path || !best_rgb || !best_sharp || !best_w || !best_h)
        return STACKER_EFAIL;
    if (!stacker_pico_guard())
        return STACKER_EBACKEND;

    uint8_t* data = 0;
    int size = 0;
    int rr = stacker_read_jpeg_file(path, &data, &size);
    if (rr)
        return rr;

    if (stacker_shutdown)
    {
        fio_free(data);
        return STACKER_ECANCEL;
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
        return STACKER_EPJPG(status);
    }

    int w = info.m_width;
    int h = info.m_height;

    if (w <= 0 || h <= 0 || w > STACKER_MAX_IMAGE_W || h > STACKER_MAX_IMAGE_H)
    {
        fio_free(data);
        return STACKER_EIMAGE;
    }

    if (info.m_comps != 1 && info.m_comps != 3)
    {
        fio_free(data);
        return STACKER_ELAYOUT;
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
        return STACKER_ELAYOUT;
    }

    if (!info.m_pMCUBufR ||
        (info.m_comps == 3 && (!info.m_pMCUBufG || !info.m_pMCUBufB)))
    {
        fio_free(data);
        return STACKER_ELAYOUT;
    }

    if (crop_pct < 1 || crop_pct > 100)
        crop_pct = 100;

    int cw = (w * crop_pct + 50) / 100;
    int ch = (h * crop_pct + 50) / 100;
    if (cw < 32) cw = 32;
    if (ch < 32) ch = 32;
    if (cw > w) cw = w;
    if (ch > h) ch = h;

    int crop_x0 = (w - cw) / 2;
    int crop_y0 = (h - ch) / 2;

    if (!*best_rgb)
    {
        stacker_focus_src_w = w;
        stacker_focus_src_h = h;

        *best_rgb = malloc((size_t)cw * ch * 3);
        *best_sharp = malloc((size_t)cw * ch);
        if (!*best_rgb || !*best_sharp)
        {
            if (*best_rgb) free(*best_rgb);
            if (*best_sharp) free(*best_sharp);
            *best_rgb = 0;
            *best_sharp = 0;
            fio_free(data);
            return STACKER_ENOMEM;
        }

        *best_w = cw;
        *best_h = ch;
        memset(*best_rgb, 0, (size_t)cw * ch * 3);
        memset(*best_sharp, 0, (size_t)cw * ch);
    }
    else if (!*best_sharp ||
             w != stacker_focus_src_w || h != stacker_focus_src_h ||
             cw != *best_w || ch != *best_h)
    {
        fio_free(data);
        return STACKER_ESIZE;
    }

    int row_luma_bytes = w * mcu_h;
    int row_rgb_bytes = row_luma_bytes * 3;
    uint8_t* luma_ring = malloc((size_t)row_luma_bytes * 3);
    uint8_t* rgb_ring = malloc((size_t)row_rgb_bytes * 3);

    if (!luma_ring || !rgb_ring)
    {
        if (luma_ring) free(luma_ring);
        if (rgb_ring) free(rgb_ring);
        fio_free(data);
        return STACKER_ENOMEM;
    }

    int decoded_mcus = 0;
    int mcu_counter = 0;

    for (int my = 0; my < info.m_MCUSPerCol; my++)
    {
        int slot = my % 3;
        uint8_t* lrow = luma_ring + slot * row_luma_bytes;
        uint8_t* rrow = rgb_ring + slot * row_rgb_bytes;

        for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
        {
            status = pjpeg_decode_mcu();
            if (status == PJPG_NO_MORE_BLOCKS)
            {
                free(luma_ring);
                free(rgb_ring);
                fio_free(data);
                return (decoded_mcus < expected_mcus) ? -4 : 0;
            }
            if (status)
            {
                free(luma_ring);
                free(rgb_ring);
                fio_free(data);
                return STACKER_EPJPG(status);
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
                    int gy = by * 8 + 0;

                    for (int y = 0; y < 8; y++)
                    {
                        int ly = gy + y;
                        if (ly >= mcu_h)
                            break;

                        for (int x = 0; x < 8; x++)
                        {
                            int px = gx + x;
                            if (px >= w)
                                break;

                            int idx = y * 8 + x;
                            int o = ly * w + px;

                            int Y = (77 * R[idx] + 150 * G[idx] +
                                     29 * B[idx]) >> 8;

                            lrow[o] = (uint8_t)Y;
                            rrow[o * 3 + 0] = R[idx];
                            rrow[o * 3 + 1] = G[idx];
                            rrow[o * 3 + 2] = B[idx];
                        }
                    }
                }
            }

            if ((++mcu_counter & 0x3F) == 0 && stacker_shutdown)
            {
                free(luma_ring);
                free(rgb_ring);
                fio_free(data);
                return STACKER_ECANCEL;
            }
        }

        if (my == 1)
        {
            /* Row 0: above is clamped to row 0, below is MCU row 1. */
            stacker_focus_compute_mcu_row(
                0, mcu_h, w, h,
                luma_ring, row_luma_bytes, rgb_ring, row_rgb_bytes,
                0, 0, 1, 0, 1,
                *best_rgb, *best_sharp, force,
                dx, dy, crop_x0, crop_y0, cw, ch);
        }
        else if (my >= 2)
        {
            /* Compute the previous MCU row; it now has rows above and below. */
            int prev = my - 1;
            stacker_focus_compute_mcu_row(
                prev * mcu_h, mcu_h, w, h,
                luma_ring, row_luma_bytes, rgb_ring, row_rgb_bytes,
                prev % 3, (prev - 1) % 3, my % 3, 1, 1,
                *best_rgb, *best_sharp, force,
                dx, dy, crop_x0, crop_y0, cw, ch);
        }
    }

    if (decoded_mcus != expected_mcus)
    {
        free(luma_ring);
        free(rgb_ring);
        fio_free(data);
        return STACKER_EDECODE;
    }

    int last = info.m_MCUSPerCol - 1;

    if (last == 0)
    {
        /* Single MCU row: both vertical neighbours are clamped. */
        stacker_focus_compute_mcu_row(
            0, mcu_h, w, h,
            luma_ring, row_luma_bytes, rgb_ring, row_rgb_bytes,
            0, 0, 0, 0, 0,
            *best_rgb, *best_sharp, force,
            dx, dy, crop_x0, crop_y0, cw, ch);
    }
    else
    {
        /* Last MCU row: above exists, below is clamped. */
        stacker_focus_compute_mcu_row(
            last * mcu_h, mcu_h, w, h,
            luma_ring, row_luma_bytes, rgb_ring, row_rgb_bytes,
            last % 3, (last - 1) % 3, last % 3, 1, 0,
            *best_rgb, *best_sharp, force,
            dx, dy, crop_x0, crop_y0, cw, ch);
    }

    free(luma_ring);
    free(rgb_ring);
    fio_free(data);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* full-size exposure fusion (HDR fuse)                                      */
/* ------------------------------------------------------------------------- */

/* Weight a sample by how well exposed it is and by local luma contrast.
 * `total` keeps the per-frame weights small enough that the 8-bit weight
 * accumulator does not saturate after a long bracket. */
static int stacker_fuse_weight(int luma, int left, int right,
                               int above, int below, int total)
{
    int lap = 4 * luma - left - right - above - below;
    if (lap < 0)
        lap = -lap;
    if (lap > 255)
        lap = 255;

    int d = luma - 128;
    if (d < 0)
        d = -d;
    int well = 255 - d * 2;
    if (well < 1)
        well = 1;

    int w = (well * (64 + lap)) / 320;
    if (w < 1)
        w = 1;
    if (total > 1)
        w = (w + total / 2) / total;
    if (w < 1)
        w = 1;
    if (w > 255)
        w = 255;
    return w;
}

static void stacker_fuse_blend_pixel(uint8_t* acc, uint8_t* weight, int idx,
                                     const uint8_t* rgb, int wgt, int force)
{
    int ws = force ? 0 : weight[idx];
    int nws = ws + wgt;
    if (nws > 255)
        nws = 255;

    int ew = nws - ws;
    if (ew <= 0)
        return;

    int o = idx * 3;
    if (ws == 0)
    {
        acc[o + 0] = rgb[0];
        acc[o + 1] = rgb[1];
        acc[o + 2] = rgb[2];
    }
    else
    {
        acc[o + 0] = (uint8_t)((acc[o + 0] * ws + rgb[0] * ew + nws / 2) / nws);
        acc[o + 1] = (uint8_t)((acc[o + 1] * ws + rgb[1] * ew + nws / 2) / nws);
        acc[o + 2] = (uint8_t)((acc[o + 2] * ws + rgb[2] * ew + nws / 2) / nws);
    }
    weight[idx] = (uint8_t)nws;
}

void stacker_fuse_update_row(int y, int w,
                                    const uint8_t* above,
                                    const uint8_t* mid,
                                    const uint8_t* below,
                                    const uint8_t* rgb,
                                    uint8_t* acc, uint8_t* weight,
                                    int total, int force)
{
    for (int x = 0; x < w; x++)
    {
        int m = mid[x];
        int a = above[x];
        int b = below[x];
        int l = (x > 0) ? mid[x - 1] : m;
        int r = (x + 1 < w) ? mid[x + 1] : m;

        int wgt = stacker_fuse_weight(m, l, r, a, b, total);
        int idx = y * w + x;

        stacker_fuse_blend_pixel(acc, weight, idx, rgb + x * 3, wgt, force);
    }
}

static void stacker_fuse_compute_mcu_row(
    int y0, int mcu_h, int w, int h,
    const uint8_t* luma_ring, int row_luma_bytes,
    const uint8_t* rgb_ring, int row_rgb_bytes,
    int mid_slot, int above_slot, int below_slot,
    int above_valid, int below_valid,
    uint8_t* acc, uint8_t* weight, int total, int force)
{
    for (int yy = 0; yy < mcu_h; yy++)
    {
        int y = y0 + yy;
        if (y >= h)
            break;

        const uint8_t* mid =
            luma_ring + mid_slot * row_luma_bytes + yy * w;

        const uint8_t* above;
        if (yy == 0)
        {
            above = above_valid
                  ? luma_ring + above_slot * row_luma_bytes +
                    (mcu_h - 1) * w
                  : mid;
        }
        else
        {
            above = mid - w;
        }

        const uint8_t* below;
        if (y + 1 >= h)
            below = mid;
        else if (yy < mcu_h - 1)
            below = mid + w;
        else if (below_valid)
            below = luma_ring + below_slot * row_luma_bytes;
        else
            below = mid;

        const uint8_t* rgb =
            rgb_ring + mid_slot * row_rgb_bytes + yy * w * 3;

        stacker_fuse_update_row(y, w, above, mid, below, rgb,
                                acc, weight, total, force);
    }
}


int stacker_process_full_fuse(const char* path, uint8_t** acc,
                              uint8_t** weight, int* acc_w, int* acc_h,
                              int force, int total)
{
    if (!path || !acc || !weight || !acc_w || !acc_h)
        return STACKER_EFAIL;
    if (!stacker_pico_guard())
        return STACKER_EBACKEND;

    uint8_t* data = 0;
    int size = 0;
    int rr = stacker_read_jpeg_file(path, &data, &size);
    if (rr)
        return rr;

    if (stacker_shutdown)
    {
        fio_free(data);
        return STACKER_ECANCEL;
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
        return STACKER_EPJPG(status);
    }

    int w = info.m_width;
    int h = info.m_height;

    if (w <= 0 || h <= 0 || w > STACKER_MAX_IMAGE_W || h > STACKER_MAX_IMAGE_H)
    {
        fio_free(data);
        return STACKER_EIMAGE;
    }

    if (info.m_comps != 1 && info.m_comps != 3)
    {
        fio_free(data);
        return STACKER_ELAYOUT;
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
        return STACKER_ELAYOUT;
    }

    if (!info.m_pMCUBufR ||
        (info.m_comps == 3 && (!info.m_pMCUBufG || !info.m_pMCUBufB)))
    {
        fio_free(data);
        return STACKER_ELAYOUT;
    }

    if (!*acc)
    {
        size_t bytes = (size_t)w * h * 3;

        *acc = malloc(bytes);
        *weight = malloc((size_t)w * h);
        if (!*acc || !*weight)
        {
            if (*acc) free(*acc);
            if (*weight) free(*weight);
            *acc = 0;
            *weight = 0;
            fio_free(data);
            return STACKER_ENOMEM;
        }

        *acc_w = w;
        *acc_h = h;
        memset(*acc, 0, bytes);
        memset(*weight, 0, (size_t)w * h);
    }
    else if (w != *acc_w || h != *acc_h)
    {
        fio_free(data);
        return STACKER_ESIZE;
    }
    else if (!*weight)
    {
        *weight = malloc((size_t)w * h);
        if (!*weight)
        {
            fio_free(data);
            return STACKER_ENOMEM;
        }
        memset(*weight, 0, (size_t)w * h);
    }

    int row_luma_bytes = w * mcu_h;
    int row_rgb_bytes = row_luma_bytes * 3;
    uint8_t* luma_ring = malloc((size_t)row_luma_bytes * 3);
    uint8_t* rgb_ring = malloc((size_t)row_rgb_bytes * 3);

    if (!luma_ring || !rgb_ring)
    {
        if (luma_ring) free(luma_ring);
        if (rgb_ring) free(rgb_ring);
        fio_free(data);
        return STACKER_ENOMEM;
    }

    int decoded_mcus = 0;
    int mcu_counter = 0;

    for (int my = 0; my < info.m_MCUSPerCol; my++)
    {
        int slot = my % 3;
        uint8_t* lrow = luma_ring + slot * row_luma_bytes;
        uint8_t* rrow = rgb_ring + slot * row_rgb_bytes;

        for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
        {
            status = pjpeg_decode_mcu();
            if (status == PJPG_NO_MORE_BLOCKS)
            {
                free(luma_ring);
                free(rgb_ring);
                fio_free(data);
                return (decoded_mcus < expected_mcus) ? -4 : 0;
            }
            if (status)
            {
                free(luma_ring);
                free(rgb_ring);
                fio_free(data);
                return STACKER_EPJPG(status);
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
                    int gy = by * 8 + 0;

                    for (int y = 0; y < 8; y++)
                    {
                        int ly = gy + y;
                        if (ly >= mcu_h)
                            break;

                        for (int x = 0; x < 8; x++)
                        {
                            int px = gx + x;
                            if (px >= w)
                                break;

                            int idx = y * 8 + x;
                            int o = ly * w + px;

                            int Y = (77 * R[idx] + 150 * G[idx] +
                                     29 * B[idx]) >> 8;

                            lrow[o] = (uint8_t)Y;
                            rrow[o * 3 + 0] = R[idx];
                            rrow[o * 3 + 1] = G[idx];
                            rrow[o * 3 + 2] = B[idx];
                        }
                    }
                }
            }

            if ((++mcu_counter & 0x3F) == 0 && stacker_shutdown)
            {
                free(luma_ring);
                free(rgb_ring);
                fio_free(data);
                return STACKER_ECANCEL;
            }
        }

        if (my == 1)
        {
            stacker_fuse_compute_mcu_row(
                0, mcu_h, w, h,
                luma_ring, row_luma_bytes, rgb_ring, row_rgb_bytes,
                0, 0, 1, 0, 1,
                *acc, *weight, total, force);
        }
        else if (my >= 2)
        {
            int prev = my - 1;
            stacker_fuse_compute_mcu_row(
                prev * mcu_h, mcu_h, w, h,
                luma_ring, row_luma_bytes, rgb_ring, row_rgb_bytes,
                prev % 3, (prev - 1) % 3, my % 3, 1, 1,
                *acc, *weight, total, force);
        }
    }

    if (decoded_mcus != expected_mcus)
    {
        free(luma_ring);
        free(rgb_ring);
        fio_free(data);
        return STACKER_EDECODE;
    }

    int last = info.m_MCUSPerCol - 1;

    if (last == 0)
    {
        stacker_fuse_compute_mcu_row(
            0, mcu_h, w, h,
            luma_ring, row_luma_bytes, rgb_ring, row_rgb_bytes,
            0, 0, 0, 0, 0,
            *acc, *weight, total, force);
    }
    else
    {
        stacker_fuse_compute_mcu_row(
            last * mcu_h, mcu_h, w, h,
            luma_ring, row_luma_bytes, rgb_ring, row_rgb_bytes,
            last % 3, (last - 1) % 3, last % 3, 1, 0,
            *acc, *weight, total, force);
    }

    free(luma_ring);
    free(rgb_ring);
    fio_free(data);
    return 0;
}

int stacker_fuse_thumbnail_rgb(const uint8_t* rgb, int w, int h,
                               uint8_t** acc, uint8_t** weight,
                               int* acc_w, int* acc_h,
                               int force, int total)
{
    if (!rgb || !acc || !weight || !acc_w || !acc_h || w <= 0 || h <= 0)
        return STACKER_EFAIL;

    if (!*acc)
    {
        *acc = malloc((size_t)w * h * 3);
        if (!*acc)
            return STACKER_ENOMEM;

        *acc_w = w;
        *acc_h = h;
        memset(*acc, 0, (size_t)w * h * 3);
    }
    else if (w != *acc_w || h != *acc_h)
    {
        return STACKER_ESIZE;
    }

    if (!*weight)
    {
        *weight = malloc((size_t)w * h);
        if (!*weight)
            return STACKER_ENOMEM;
        memset(*weight, 0, (size_t)w * h);
    }

    uint8_t* luma = malloc((size_t)w * h);
    if (!luma)
        return STACKER_ENOMEM;

    int npix = w * h;
    for (int p = 0; p < npix; p++)
    {
        int o = p * 3;
        luma[p] = (uint8_t)((77 * rgb[o + 0] + 150 * rgb[o + 1] +
                             29 * rgb[o + 2]) >> 8);
    }

    for (int y = 0; y < h; y++)
    {
        const uint8_t* mid = luma + y * w;
        const uint8_t* above = (y > 0) ? mid - w : mid;
        const uint8_t* below = (y + 1 < h) ? mid + w : mid;

        stacker_fuse_update_row(y, w, above, mid, below,
                                rgb + (size_t)y * w * 3,
                                *acc, *weight, total, force);
    }

    free(luma);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Thumbnail extraction                                                      */
/* ------------------------------------------------------------------------- */

int stacker_decode_thumbnail_rgb(const char* path, uint8_t** rgb, int* w, int* h)
{
    if (!path || !rgb || !w || !h)
        return STACKER_EFAIL;

    *rgb = 0;
    *w = 0;
    *h = 0;

    if (!stacker_ensure_buffers())
    {
        stacker_release_buffers();
        return STACKER_EIMAGE;
    }

    if (!stacker_wait_menu_closed())
        return STACKER_EFAIL;

    exif_scan_t scan;
    int sr = exif_scan_file(path, 1, &scan);
    if (sr != 0)
        return STACKER_EDECODE;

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
        return STACKER_EDECODE;

    uint8_t* jpeg = 0;
    int jr = exif_read_segment(path, pick->offset, pick->length, &jpeg);
    if (jr != 0)
        return STACKER_EDECODE;

    int r = stacker_decode_jpeg_rgb(jpeg, (int)pick->length,
                                    stacker_scratch_rgb,
                                    STACKER_MAX_THUMB_PIXELS * 3, w, h);
    fio_free(jpeg);

    if (r != 0)
        return r;

    uint8_t* out = malloc((size_t)*w * *h * 3);
    if (!out)
    {
        *w = 0;
        *h = 0;
        return STACKER_ETHUMB;
    }

    memcpy(out, stacker_scratch_rgb, (size_t)*w * *h * 3);
    *rgb = out;
    return 0;
}
