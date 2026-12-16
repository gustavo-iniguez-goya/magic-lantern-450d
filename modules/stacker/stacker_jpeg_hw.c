/* Hardware (ROM IMPD) decode paths for stacker.
 *
 * All functions here use platform/450D.110/jpeg-rom-decode.c and are compiled
 * only with FEATURE_ROM_JPEG_DECODER.  The picojpeg paths stay in
 * stacker_jpeg.c; the two decoders must not share a boot. */

#include "stacker.h"
#include "stacker_jpeg_int.h"

#ifdef FEATURE_ROM_JPEG_DECODER

#include <yuv12.h>
#include <mem.h>
#include <jpeg-rom-decode.h>

/* EMEM from the ROM decoder means either its JPEG source read buffer or the
 * decoded frame buffer could not be allocated as one contiguous block from
 * the temporary/shooting pool.  Name the phase so the allocator message in
 * the log ("No allocator for ...|TMP|DMA") is unambiguous. */
static void stacker_hw_log_decode_error(const char* phase, const char* path,
                                        int r)
{
    if (r == JPEG_ROM_DECODE_EMEM)
    {
        stacker_logf("hw %s: decoder out of memory (JPEG source/frame "
                     "buffer) %s mfree=%d afree=%d",
                     phase, path, GetFreeMemForMalloc(),
                     GetFreeMemForAllocateMemory());
        return;
    }

    stacker_logf("hw %s decode failed %s: ret=%d", phase, path, r);
}

/* One packed YUV12 group holds U, Y0, V, Y1, Y2, Y3. */
static inline int stacker_hw_yuv_y_at(const uint8_t* row, int x)
{
    const uint8_t* p = row + (x >> 2) * 6;
    switch (x & 3)
    {
        case 0:  return p[1];
        case 1:  return p[3];
        case 2:  return p[4];
        default: return p[5];
    }
}

static void stacker_hw_row_luma(const uint8_t* src, uint8_t* dst, int w)
{
    int groups = w / 4;
    for (int g = 0; g < groups; g++)
    {
        const uint8_t* p = src + g * 6;
        dst[g * 4 + 0] = p[1];
        dst[g * 4 + 1] = p[3];
        dst[g * 4 + 2] = p[4];
        dst[g * 4 + 3] = p[5];
    }
}

int stacker_process_full_jpeg_hw(const char* path, uint8_t** acc,
                                 int* acc_w, int* acc_h,
                                 int blend_mode, int blended, int zone,
                                 int scale, int max_kb)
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
    if (stacker_shutdown)
        return STACKER_ECANCEL;

    jpeg_rom_image_t img;
    int r = jpeg_rom_decode_file(path, scale, max_kb, &img);
    if (r != JPEG_ROM_DECODE_OK)
    {
        stacker_hw_log_decode_error("full", path, r);
        return (r == JPEG_ROM_DECODE_EMEM) ? STACKER_ENOMEM
                                           : STACKER_EBACKEND;
    }

    int w = img.w;
    int h = img.h;
    if (w <= 0 || h <= 0 || (w & 3))
    {
        jpeg_rom_decode_free(&img);
        return STACKER_EIMAGE;
    }

    if (!*acc)
    {
        uint32_t bytes = yuv12_bytes(w, h);
        *acc = yuv12_alloc(bytes);
        if (!*acc)
        {
            jpeg_rom_decode_free(&img);
            return STACKER_ENOMEM;
        }

        *acc_w = w;
        *acc_h = h;
        memset(*acc, 0, bytes);
        stacker_logf("hw: %dx%d scale=%d bytes=%d",
                     w, h, img.scale, (int)img.bytes);
    }
    else if (w != *acc_w || h != *acc_h)
    {
        jpeg_rom_decode_free(&img);
        return STACKER_ESIZE;
    }

    int sstride = img.stride;
    int dstride = (int)yuv12_stride(w);
    int groups = w / 4;

    /* Zones are copied in 4-pixel YUV groups.  Snap the boundaries down to
     * a group edge so the three bands meet without gaps or overlap.  The
     * first frame is the full-frame fallback background, as in the
     * picojpeg zone path. */
    int zone_base = (blended == 0);
    int zone_x0 = 0;
    int zone_x1 = w;
    if (blend_mode == STACKER_BLEND_ZONES && !zone_base)
    {
        zone_x0 = (w * zone / STACKER_ZONES) & ~3;
        zone_x1 = (w * (zone + 1) / STACKER_ZONES) & ~3;
    }

    for (int y = 0; y < h; y++)
    {
        if (stacker_shutdown)
        {
            jpeg_rom_decode_free(&img);
            return STACKER_ECANCEL;
        }

        const uint8_t* src = img.yuv + (uint32_t)y * (uint32_t)sstride;
        uint8_t* dst = *acc + (uint32_t)y * (uint32_t)dstride;

        for (int g = 0; g < groups; g++)
        {
            const uint8_t* q = src + g * 6;
            uint8_t* p = dst + g * 6;
            int gx = g * 4;

            if (blend_mode == STACKER_BLEND_ZONES)
            {
                if (zone_base || (gx >= zone_x0 && gx < zone_x1))
                    memcpy(p, q, 6);
            }
            else if (blended == 0)
            {
                memcpy(p, q, 6);
            }
            else if (blend_mode == STACKER_BLEND_MAX)
            {
                if (q[1] > p[1]) p[1] = q[1];
                if (q[3] > p[3]) p[3] = q[3];
                if (q[4] > p[4]) p[4] = q[4];
                if (q[5] > p[5]) p[5] = q[5];
                if ((int8_t)q[0] > (int8_t)p[0]) p[0] = q[0];
                if ((int8_t)q[2] > (int8_t)p[2]) p[2] = q[2];
            }
            else if (blend_mode == STACKER_BLEND_MIN)
            {
                if (q[1] < p[1]) p[1] = q[1];
                if (q[3] < p[3]) p[3] = q[3];
                if (q[4] < p[4]) p[4] = q[4];
                if (q[5] < p[5]) p[5] = q[5];
                if ((int8_t)q[0] < (int8_t)p[0]) p[0] = q[0];
                if ((int8_t)q[2] < (int8_t)p[2]) p[2] = q[2];
            }
            else if (blend_mode == STACKER_BLEND_SUM ||
                     blend_mode == STACKER_BLEND_SCREEN)
            {
                int s0, s1, s2, s3;

                if (blend_mode == STACKER_BLEND_SUM)
                {
                    s0 = p[1] + q[1];
                    s1 = p[3] + q[3];
                    s2 = p[4] + q[4];
                    s3 = p[5] + q[5];
                }
                else
                {
                    s0 = p[1] + q[1] - (p[1] * q[1] + 127) / 255;
                    s1 = p[3] + q[3] - (p[3] * q[3] + 127) / 255;
                    s2 = p[4] + q[4] - (p[4] * q[4] + 127) / 255;
                    s3 = p[5] + q[5] - (p[5] * q[5] + 127) / 255;
                }

                int n1 = blended + 1;

                p[0] = (uint8_t)(int8_t)
                    (((int8_t)p[0] * blended + (int8_t)q[0] + n1 / 2) / n1);
                p[1] = (uint8_t)(s0 > 255 ? 255 : s0);
                p[2] = (uint8_t)(int8_t)
                    (((int8_t)p[2] * blended + (int8_t)q[2] + n1 / 2) / n1);
                p[3] = (uint8_t)(s1 > 255 ? 255 : s1);
                p[4] = (uint8_t)(s2 > 255 ? 255 : s2);
                p[5] = (uint8_t)(s3 > 255 ? 255 : s3);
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

                int new_max = q[1] > q[3] ? q[1] : q[3];
                if (q[4] > new_max) new_max = q[4];
                if (q[5] > new_max) new_max = q[5];

                if (new_max > prev_max)
                {
                    p[0] = q[0];
                    p[2] = q[2];
                }

                p[1] = (uint8_t)(q[1] > d0 ? q[1] : d0);
                p[3] = (uint8_t)(q[3] > d1 ? q[3] : d1);
                p[4] = (uint8_t)(q[4] > d2 ? q[4] : d2);
                p[5] = (uint8_t)(q[5] > d3 ? q[5] : d3);
            }
            else
            {
                int n1 = blended + 1;
                p[0] = (uint8_t)(int8_t)
                    (((int8_t)p[0] * blended + (int8_t)q[0] + n1 / 2) / n1);
                p[1] = (uint8_t)
                    ((p[1] * blended + q[1] + n1 / 2) / n1);
                p[2] = (uint8_t)(int8_t)
                    (((int8_t)p[2] * blended + (int8_t)q[2] + n1 / 2) / n1);
                p[3] = (uint8_t)
                    ((p[3] * blended + q[3] + n1 / 2) / n1);
                p[4] = (uint8_t)
                    ((p[4] * blended + q[4] + n1 / 2) / n1);
                p[5] = (uint8_t)
                    ((p[5] * blended + q[5] + n1 / 2) / n1);
            }
        }
    }

    int scale_used = img.scale;
    jpeg_rom_decode_free(&img);
    stacker_logf("hw: %dx%d scale=%d mfree=%d afree=%d",
                 w, h, scale_used, GetFreeMemForMalloc(),
                 GetFreeMemForAllocateMemory());
    return 0;
}

int stacker_decode_hw_luma8(const char* path, uint8_t** luma,
                            int* ow, int* oh, int* fw, int* fh)
{
    if (!path || !luma || !ow || !oh || !fw || !fh)
        return STACKER_EFAIL;

    *luma = 0;
    *ow = *oh = 0;
    *fw = *fh = 0;

    jpeg_rom_image_t img;
    int r = jpeg_rom_decode_file(path, 4, 4096, &img);
    if (r != JPEG_ROM_DECODE_OK)
    {
        stacker_hw_log_decode_error("align", path, r);
        return (r == JPEG_ROM_DECODE_EMEM) ? STACKER_ENOMEM
                                           : STACKER_EBACKEND;
    }

    int w = img.w;
    int h = img.h;
    if (w <= 0 || h <= 0 || (w & 3))
    {
        jpeg_rom_decode_free(&img);
        return STACKER_EIMAGE;
    }

    int dw = (w + 1) / 2;
    int dh = (h + 1) / 2;
    if (dw <= 0 || dh <= 0 ||
        dw > STACKER_MAX_ALIGN_W || dh > STACKER_MAX_ALIGN_H)
    {
        jpeg_rom_decode_free(&img);
        return STACKER_EIMAGE;
    }

    uint8_t* out = malloc((size_t)dw * dh);
    if (!out)
    {
        jpeg_rom_decode_free(&img);
        return STACKER_ENOMEM;
    }

    for (int y = 0; y < dh; y++)
    {
        int sy0 = y * 2;
        int sy1 = sy0 + 1 < h ? sy0 + 1 : h - 1;
        const uint8_t* r0 = img.yuv + (uint32_t)sy0 * img.stride;
        const uint8_t* r1 = img.yuv + (uint32_t)sy1 * img.stride;

        for (int x = 0; x < dw; x++)
        {
            int sx0 = x * 2;
            int sx1 = sx0 + 1 < w ? sx0 + 1 : w - 1;

            int sum = stacker_hw_yuv_y_at(r0, sx0) +
                      stacker_hw_yuv_y_at(r0, sx1) +
                      stacker_hw_yuv_y_at(r1, sx0) +
                      stacker_hw_yuv_y_at(r1, sx1);

            out[(size_t)y * dw + x] = (uint8_t)((sum + 2) >> 2);
        }
    }

    *fw = w * img.scale;
    *fh = h * img.scale;
    *luma = out;
    *ow = dw;
    *oh = dh;

    jpeg_rom_decode_free(&img);
    return 0;
}

int stacker_process_full_focus_hw(const char* path,
                                  uint8_t** best_rgb, uint8_t** best_sharp,
                                  int* best_w, int* best_h, int force,
                                  int crop_pct, int dx, int dy,
                                  int scale, int max_kb)
{
    if (!path || !best_rgb || !best_sharp || !best_w || !best_h)
        return STACKER_EFAIL;

    jpeg_rom_image_t img;
    int r = jpeg_rom_decode_file(path, scale, max_kb, &img);
    if (r != JPEG_ROM_DECODE_OK)
    {
        stacker_hw_log_decode_error("focus", path, r);
        return (r == JPEG_ROM_DECODE_EMEM) ? STACKER_ENOMEM
                                           : STACKER_EBACKEND;
    }

    int w = img.w;
    int h = img.h;
    if (w <= 0 || h <= 0 || w > STACKER_MAX_IMAGE_W ||
        h > STACKER_MAX_IMAGE_H || (w & 3))
    {
        jpeg_rom_decode_free(&img);
        return STACKER_EIMAGE;
    }

    /* Alignment runs on a 1/4-scale luma and is reported in original JPEG
     * pixels.  Convert it to this hardware output scale before shifting. */
    int s = img.scale > 0 ? img.scale : 1;
    if (s > 1)
    {
        dx = (dx >= 0) ? (dx + s / 2) / s : -((-dx + s / 2) / s);
        dy = (dy >= 0) ? (dy + s / 2) / s : -((-dy + s / 2) / s);
    }

    if (crop_pct < 1 || crop_pct > 100)
        crop_pct = 100;

    stacker_logf("hw focus: %dx%d scale=%d shift=%d,%d crop=%d%%",
                 w, h, s, dx, dy, crop_pct);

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
        *best_rgb = malloc((size_t)cw * ch * 3);
        *best_sharp = malloc((size_t)cw * ch);
        if (!*best_rgb || !*best_sharp)
        {
            if (*best_rgb) free(*best_rgb);
            if (*best_sharp) free(*best_sharp);
            *best_rgb = 0;
            *best_sharp = 0;
            jpeg_rom_decode_free(&img);
            return STACKER_ENOMEM;
        }

        *best_w = cw;
        *best_h = ch;
        memset(*best_rgb, 0, (size_t)cw * ch * 3);
        memset(*best_sharp, 0, (size_t)cw * ch);
    }
    else if (!*best_sharp || cw != *best_w || ch != *best_h)
    {
        jpeg_rom_decode_free(&img);
        return STACKER_ESIZE;
    }

    int row_luma_bytes = w;
    int row_rgb_bytes = w * 3;
    uint8_t* luma_ring = malloc((size_t)row_luma_bytes * 3);
    uint8_t* rgb_ring = malloc((size_t)row_rgb_bytes * 3);

    if (!luma_ring || !rgb_ring)
    {
        if (luma_ring) free(luma_ring);
        if (rgb_ring) free(rgb_ring);
        jpeg_rom_decode_free(&img);
        return STACKER_ENOMEM;
    }

    for (int y = 0; y < h; y++)
    {
        if (stacker_shutdown)
        {
            free(luma_ring);
            free(rgb_ring);
            jpeg_rom_decode_free(&img);
            return STACKER_ECANCEL;
        }

        int slot = y % 3;
        const uint8_t* src = img.yuv + (uint32_t)y * img.stride;
        uint8_t* lrow = luma_ring + slot * row_luma_bytes;
        uint8_t* rrow = rgb_ring + slot * row_rgb_bytes;

        stacker_hw_row_luma(src, lrow, w);
        yuv12_row_to_rgb(src, rrow, w);

        if (y == 0)
            continue;

        int cur = y - 1;
        int cur_slot = cur % 3;
        const uint8_t* mid = luma_ring + cur_slot * row_luma_bytes;
        const uint8_t* above = (cur > 0)
                             ? luma_ring + ((cur - 1) % 3) * row_luma_bytes
                             : mid;
        const uint8_t* below = luma_ring + slot * row_luma_bytes;
        const uint8_t* rgb = rgb_ring + cur_slot * row_rgb_bytes;

        stacker_focus_update_row(cur, w, above, mid, below, rgb,
                                 *best_rgb, *best_sharp, force,
                                 dx, dy, crop_x0, crop_y0, cw, ch);
    }

    /* Last row: below is clamped to itself. */
    {
        int last = h - 1;
        int last_slot = last % 3;
        const uint8_t* mid = luma_ring + last_slot * row_luma_bytes;
        const uint8_t* above = (last > 0)
                             ? luma_ring + ((last - 1) % 3) * row_luma_bytes
                             : mid;
        const uint8_t* rgb = rgb_ring + last_slot * row_rgb_bytes;

        stacker_focus_update_row(last, w, above, mid, mid, rgb,
                                 *best_rgb, *best_sharp, force,
                                 dx, dy, crop_x0, crop_y0, cw, ch);
    }

    free(luma_ring);
    free(rgb_ring);
    jpeg_rom_decode_free(&img);
    return 0;
}

int stacker_process_full_fuse_hw(const char* path, uint8_t** acc,
                                 uint8_t** weight, int* acc_w, int* acc_h,
                                 int force, int total, int scale, int max_kb)
{
    if (!path || !acc || !weight || !acc_w || !acc_h)
        return STACKER_EFAIL;

    jpeg_rom_image_t img;
    int r = jpeg_rom_decode_file(path, scale, max_kb, &img);
    if (r != JPEG_ROM_DECODE_OK)
    {
        stacker_hw_log_decode_error("hdr", path, r);
        return (r == JPEG_ROM_DECODE_EMEM) ? STACKER_ENOMEM
                                           : STACKER_EBACKEND;
    }

    int w = img.w;
    int h = img.h;
    if (w <= 0 || h <= 0 || w > STACKER_MAX_IMAGE_W ||
        h > STACKER_MAX_IMAGE_H || (w & 3))
    {
        jpeg_rom_decode_free(&img);
        return STACKER_EIMAGE;
    }

    stacker_logf("hw hdr: %dx%d scale=%d force=%d total=%d",
                 w, h, img.scale, force, total);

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
            jpeg_rom_decode_free(&img);
            return STACKER_ENOMEM;
        }

        *acc_w = w;
        *acc_h = h;
        memset(*acc, 0, bytes);
        memset(*weight, 0, (size_t)w * h);
    }
    else if (w != *acc_w || h != *acc_h || !*weight)
    {
        jpeg_rom_decode_free(&img);
        return STACKER_ESIZE;
    }

    int row_luma_bytes = w;
    int row_rgb_bytes = w * 3;
    uint8_t* luma_ring = malloc((size_t)row_luma_bytes * 3);
    uint8_t* rgb_ring = malloc((size_t)row_rgb_bytes * 3);

    if (!luma_ring || !rgb_ring)
    {
        if (luma_ring) free(luma_ring);
        if (rgb_ring) free(rgb_ring);
        jpeg_rom_decode_free(&img);
        return STACKER_ENOMEM;
    }

    for (int y = 0; y < h; y++)
    {
        if (stacker_shutdown)
        {
            free(luma_ring);
            free(rgb_ring);
            jpeg_rom_decode_free(&img);
            return STACKER_ECANCEL;
        }

        int slot = y % 3;
        const uint8_t* src = img.yuv + (uint32_t)y * img.stride;
        uint8_t* lrow = luma_ring + slot * row_luma_bytes;
        uint8_t* rrow = rgb_ring + slot * row_rgb_bytes;

        stacker_hw_row_luma(src, lrow, w);
        yuv12_row_to_rgb(src, rrow, w);

        if (y == 0)
            continue;

        int cur = y - 1;
        int cur_slot = cur % 3;
        const uint8_t* mid = luma_ring + cur_slot * row_luma_bytes;
        const uint8_t* above = (cur > 0)
                             ? luma_ring + ((cur - 1) % 3) * row_luma_bytes
                             : mid;
        const uint8_t* below = luma_ring + slot * row_luma_bytes;
        const uint8_t* rgb = rgb_ring + cur_slot * row_rgb_bytes;

        stacker_fuse_update_row(cur, w, above, mid, below, rgb,
                                *acc, *weight, total, force);
    }

    /* Last row: below is clamped to itself. */
    {
        int last = h - 1;
        int last_slot = last % 3;
        const uint8_t* mid = luma_ring + last_slot * row_luma_bytes;
        const uint8_t* above = (last > 0)
                             ? luma_ring + ((last - 1) % 3) * row_luma_bytes
                             : mid;
        const uint8_t* rgb = rgb_ring + last_slot * row_rgb_bytes;

        stacker_fuse_update_row(last, w, above, mid, mid, rgb,
                                *acc, *weight, total, force);
    }

    free(luma_ring);
    free(rgb_ring);
    jpeg_rom_decode_free(&img);
    return 0;
}

static int stacker_hw_median_int(int* vals, int n)
{
    for (int a = 1; a < n; a++)
    {
        int v = vals[a];
        int b = a - 1;
        while (b >= 0 && vals[b] > v)
        {
            vals[b + 1] = vals[b];
            b--;
        }
        vals[b + 1] = v;
    }

    if (n & 1)
        return vals[n / 2];
    return (vals[n / 2 - 1] + vals[n / 2] + 1) / 2;
}

int stacker_process_median_hw(stacker_frame_t* frames, int n,
                              uint8_t** acc, int* acc_w, int* acc_h,
                              int scale, int max_kb, int* used)
{
    if (!frames || n < 2 || !acc || !acc_w || !acc_h || !used)
        return STACKER_EFAIL;

    *used = 0;

    jpeg_rom_image_t imgs[STACKER_MEDIAN_MAX];
    memset(imgs, 0, sizeof(imgs));

    int stored = 0;
    int max_frames = n;
    if (max_frames > STACKER_MEDIAN_MAX)
        max_frames = STACKER_MEDIAN_MAX;

    int w = 0, h = 0;
    uint32_t frame_bytes = 0;
    uint8_t* out = 0;

    for (int i = 0; i < n && stored < max_frames; i++)
    {
        if (stacker_shutdown)
        {
            if (out) yuv12_free(out);
            for (int j = 0; j < stored; j++)
                jpeg_rom_decode_free(&imgs[j]);
            return STACKER_ECANCEL;
        }

        jpeg_rom_image_t img;
        int r = jpeg_rom_decode_file(frames[i].path, scale, max_kb, &img);
        if (r != JPEG_ROM_DECODE_OK)
        {
            stacker_hw_log_decode_error("median", frames[i].path, r);
            if (r == JPEG_ROM_DECODE_EMEM)
                break;
            continue;
        }

        if (stored == 0)
        {
            w = img.w;
            h = img.h;
            if (w <= 0 || h <= 0 || w > STACKER_MAX_IMAGE_W ||
                h > STACKER_MAX_IMAGE_H || (w & 3))
            {
                jpeg_rom_decode_free(&img);
                return STACKER_EIMAGE;
            }

            frame_bytes = yuv12_bytes(w, h);

            /* Reserve the output now.  Otherwise a full set of input frames
             * can consume the last free block before the result exists. */
            out = yuv12_alloc(frame_bytes);
            if (!out)
            {
                jpeg_rom_decode_free(&img);
                return STACKER_ENOMEM;
            }

            /* Keep decoding until the temporary/shoot pool refuses another
             * frame.  The output is already reserved, so a failure here
             * still leaves the frames collected so far usable. */
        }
        else if (img.w != w || img.h != h)
        {
            jpeg_rom_decode_free(&img);
            continue;
        }

        if (stored >= max_frames)
        {
            jpeg_rom_decode_free(&img);
            break;
        }

        imgs[stored++] = img;
        stacker_progress_current = stored;
        stacker_set_status("working %d/%d", stored, n);
        stacker_logf("hw median: decoded %d/%d %dx%d",
                     stored, n, w, h);
        msleep(10);
    }

    if (stored < 2)
    {
        if (out) yuv12_free(out);
        for (int j = 0; j < stored; j++)
            jpeg_rom_decode_free(&imgs[j]);
        return STACKER_EIMAGE;
    }

    int dstride = (int)yuv12_stride(w);
    int groups = w / 4;

    for (int y = 0; y < h; y++)
    {
        if (stacker_shutdown)
        {
            yuv12_free(out);
            for (int j = 0; j < stored; j++)
                jpeg_rom_decode_free(&imgs[j]);
            return STACKER_ECANCEL;
        }

        const uint8_t* rows[STACKER_MEDIAN_MAX];
        for (int j = 0; j < stored; j++)
            rows[j] = imgs[j].yuv + (uint32_t)y * imgs[j].stride;

        uint8_t* drow = out + (uint32_t)y * dstride;

        for (int g = 0; g < groups; g++)
        {
            for (int c = 0; c < 6; c++)
            {
                int vals[STACKER_MEDIAN_MAX];
                int is_signed = (c == 0 || c == 2);

                for (int j = 0; j < stored; j++)
                {
                    uint8_t v = rows[j][g * 6 + c];
                    vals[j] = is_signed ? (int)(int8_t)v : (int)v;
                }

                int med = stacker_hw_median_int(vals, stored);
                drow[g * 6 + c] = (uint8_t)(is_signed ? (int8_t)med : med);
            }
        }

        if ((y & 0x3F) == 0)
            msleep(1);
    }

    for (int j = 0; j < stored; j++)
        jpeg_rom_decode_free(&imgs[j]);

    *acc = out;
    *acc_w = w;
    *acc_h = h;
    *used = stored;
    return 0;
}


/* Streaming Robust state, one row:
 *   sums[groups*6] as uint32_t (signed chroma sums stored two's complement)
 *   mins[groups*6] as normalized uint8_t (signed chroma + 128)
 *   maxs[groups*6] as normalized uint8_t
 * Row bytes = groups * 6 * (4 + 1 + 1) = groups * 36 = w * 9. */
static int stacker_robust_norm(int v, int is_signed)
{
    int n = is_signed ? v + 128 : v;
    return n < 0 ? 0 : (n > 255 ? 255 : n);
}

int stacker_process_robust_hw(const char* path, uint8_t** state,
                              int* state_w, int* state_h, int* count,
                              int scale, int max_kb)
{
    if (!path || !state || !state_w || !state_h || !count)
        return STACKER_EFAIL;
    if (stacker_shutdown)
        return STACKER_ECANCEL;

    jpeg_rom_image_t img;
    int r = jpeg_rom_decode_file(path, scale, max_kb, &img);
    if (r != JPEG_ROM_DECODE_OK)
    {
        stacker_hw_log_decode_error("robust", path, r);
        return (r == JPEG_ROM_DECODE_EMEM) ? STACKER_ENOMEM
                                           : STACKER_EBACKEND;
    }

    int w = img.w;
    int h = img.h;
    if (w <= 0 || h <= 0 || w > STACKER_MAX_IMAGE_W ||
        h > STACKER_MAX_IMAGE_H || (w & 3))
    {
        jpeg_rom_decode_free(&img);
        return STACKER_EIMAGE;
    }

    if (!*state)
    {
        size_t bytes = (size_t)w * (size_t)h * 9u;
        uint8_t* st = malloc(bytes);
        if (!st)
        {
            jpeg_rom_decode_free(&img);
            return STACKER_ENOMEM;
        }
        *state = st;
        *state_w = w;
        *state_h = h;
        *count = 0;
    }
    else if (w != *state_w || h != *state_h)
    {
        jpeg_rom_decode_free(&img);
        return STACKER_ESIZE;
    }

    int groups = w / 4;
    int ng = groups * 6;
    size_t stride = (size_t)w * 9u;
    int first = (*count == 0);

    for (int y = 0; y < h; y++)
    {
        if (stacker_shutdown)
        {
            jpeg_rom_decode_free(&img);
            return STACKER_ECANCEL;
        }

        uint8_t* row = *state + (size_t)y * stride;
        uint32_t* sums = (uint32_t*)row;
        uint8_t* mins = row + (size_t)ng * 4u;
        uint8_t* maxs = mins + ng;
        const uint8_t* src = img.yuv + (uint32_t)y * img.stride;

        for (int g = 0; g < groups; g++)
        {
            const uint8_t* q = src + g * 6;
            int base = g * 6;

            for (int c = 0; c < 6; c++)
            {
                int is_signed = (c == 0 || c == 2);
                int v = is_signed ? (int)(int8_t)q[c] : (int)q[c];
                int norm = stacker_robust_norm(v, is_signed);
                int idx = base + c;

                if (first)
                {
                    sums[idx] = (uint32_t)v;
                    mins[idx] = (uint8_t)norm;
                    maxs[idx] = (uint8_t)norm;
                }
                else
                {
                    sums[idx] = (uint32_t)((int32_t)sums[idx] + v);
                    if (norm < (int)mins[idx])
                        mins[idx] = (uint8_t)norm;
                    if (norm > (int)maxs[idx])
                        maxs[idx] = (uint8_t)norm;
                }
            }
        }

        if ((y & 0x3F) == 0)
            msleep(1);
    }

    (*count)++;
    jpeg_rom_decode_free(&img);
    return 0;
}

int stacker_finalize_robust_hw(uint8_t** state, int w, int h, int count,
                               uint8_t** acc)
{
    if (!state || !*state || !acc || w <= 0 || h <= 0 || count <= 0 ||
        (w & 3))
        return STACKER_EFAIL;

    uint32_t out_bytes = yuv12_bytes(w, h);
    uint8_t* out = yuv12_alloc(out_bytes);
    if (!out)
        return STACKER_ENOMEM;

    int groups = w / 4;
    int ng = groups * 6;
    size_t stride = (size_t)w * 9u;
    int dstride = (int)yuv12_stride(w);
    int trim = (count >= 3);
    int denom = trim ? count - 2 : count;
    uint32_t step = (65536u + (uint32_t)(denom / 2)) / (uint32_t)denom;

    for (int y = 0; y < h; y++)
    {
        if (stacker_shutdown)
        {
            yuv12_free(out);
            return STACKER_ECANCEL;
        }

        uint8_t* row = *state + (size_t)y * stride;
        const uint32_t* sums = (const uint32_t*)row;
        const uint8_t* mins = row + (size_t)ng * 4u;
        const uint8_t* maxs = mins + ng;
        uint8_t* dst = out + (uint32_t)y * (uint32_t)dstride;

        for (int g = 0; g < groups; g++)
        {
            int base = g * 6;
            for (int c = 0; c < 6; c++)
            {
                int is_signed = (c == 0 || c == 2);
                int idx = base + c;
                int32_t total = (int32_t)sums[idx];

                if (trim)
                {
                    int minv = is_signed
                             ? (int)mins[idx] - 128 : (int)mins[idx];
                    int maxv = is_signed
                             ? (int)maxs[idx] - 128 : (int)maxs[idx];
                    total -= minv + maxv;
                }

                int32_t v = (total * (int32_t)step + 32768) >> 16;
                if (is_signed)
                {
                    if (v < -128) v = -128;
                    if (v > 127) v = 127;
                    dst[g * 6 + c] = (uint8_t)(int8_t)v;
                }
                else
                {
                    if (v < 0) v = 0;
                    if (v > 255) v = 255;
                    dst[g * 6 + c] = (uint8_t)v;
                }
            }
        }

        if ((y & 0x3F) == 0)
            msleep(1);
    }

    free(*state);
    *state = 0;
    *acc = out;
    return 0;
}

#endif /* FEATURE_ROM_JPEG_DECODER */
