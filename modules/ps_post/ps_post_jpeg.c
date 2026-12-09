/* JPEG decode -> style transform -> ROM JPEG encode. */

#include "ps_post.h"
#include "picojpeg.h"
#include "jpeg_common.h"

#include <dryos.h>
#include <fio-ml.h>
#include <fileprefix.h>
#include <mem.h>
#include <shoot.h>
#include <jpeg-rom.h>
#include <yuv12.h>
#ifdef FEATURE_ROM_JPEG_DECODER
#include <jpeg-rom-decode.h>
#endif

#include <stdio.h>
#include <string.h>

uint32_t ps_last_src_size;

static inline int ps_clamp8(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

static inline int ps_clamp_s8(int v)
{
    return v < -128 ? -128 : (v > 127 ? 127 : v);
}

static inline int ps_yv(int r, int g, int b)
{
    return ps_clamp8((77 * r + 150 * g + 29 * b + 128) >> 8);
}

static inline int ps_uv(int r, int g, int b)
{
    return ps_clamp_s8((-43 * r - 85 * g + 128 * b + 128) >> 8);
}

static inline int ps_vv(int r, int g, int b)
{
    return ps_clamp_s8((128 * r - 107 * g - 21 * b + 128) >> 8);
}

/* Built once per image.  The pixel loop must not divide (PITFALLS 3.21). */
static uint16_t ps_post_vib_lut[256];
static uint16_t ps_post_ws_lut[256];
static uint16_t ps_post_wh_lut[256];

/* ------------------------------------------------------------------------- */
/* error names                                                               */
/* ------------------------------------------------------------------------- */

static const char *ps_pjpeg_error_name(int status)
{
    switch (status)
    {
        case PJPG_NO_MORE_BLOCKS:          return "no more blocks";
        case PJPG_BAD_DHT_COUNTS:          return "bad DHT counts";
        case PJPG_BAD_DHT_INDEX:           return "bad DHT index";
        case PJPG_BAD_DHT_MARKER:          return "bad DHT marker";
        case PJPG_BAD_DQT_MARKER:          return "bad DQT marker";
        case PJPG_BAD_DQT_TABLE:           return "bad DQT table";
        case PJPG_BAD_PRECISION:           return "bad precision";
        case PJPG_BAD_HEIGHT:              return "bad height";
        case PJPG_BAD_WIDTH:               return "bad width";
        case PJPG_TOO_MANY_COMPONENTS:     return "too many components";
        case PJPG_BAD_SOF_LENGTH:          return "bad SOF length";
        case PJPG_BAD_VARIABLE_MARKER:     return "bad variable marker";
        case PJPG_BAD_DRI_LENGTH:          return "bad DRI length";
        case PJPG_BAD_SOS_LENGTH:          return "bad SOS length";
        case PJPG_BAD_SOS_COMP_ID:         return "bad SOS component";
        case PJPG_W_EXTRA_BYTES_BEFORE_MARKER: return "extra bytes";
        case PJPG_NO_ARITHMITIC_SUPPORT:   return "arithmetic coding";
        case PJPG_UNEXPECTED_MARKER:       return "unexpected marker";
        case PJPG_NOT_JPEG:                return "not a JPEG";
        case PJPG_UNSUPPORTED_MARKER:      return "unsupported marker";
        case PJPG_BAD_DQT_LENGTH:          return "bad DQT length";
        case PJPG_TOO_MANY_BLOCKS:         return "too many blocks";
        case PJPG_UNDEFINED_QUANT_TABLE:   return "undefined quant table";
        case PJPG_UNDEFINED_HUFF_TABLE:    return "undefined Huffman table";
        case PJPG_NOT_SINGLE_SCAN:         return "not a single scan";
        case PJPG_UNSUPPORTED_COLORSPACE:  return "unsupported colourspace";
        case PJPG_UNSUPPORTED_SAMP_FACTORS: return "unsupported sampling";
        case PJPG_DECODE_ERROR:            return "decode error";
        case PJPG_BAD_RESTART_MARKER:      return "bad restart marker";
        case PJPG_ASSERTION_ERROR:         return "assertion";
        case PJPG_BAD_SOS_SPECTRAL:        return "bad spectral selection";
        case PJPG_BAD_SOS_SUCCESSIVE:      return "bad successive approximation";
        case PJPG_STREAM_READ_ERROR:       return "stream read error";
        case PJPG_NOTENOUGHMEM:            return "decoder out of memory";
        case PJPG_UNSUPPORTED_COMP_IDENT:  return "unsupported component id";
        case PJPG_UNSUPPORTED_QUANT_TABLE: return "unsupported quant table";
        case PJPG_UNSUPPORTED_MODE:        return "progressive JPEG";
        default:                           return "unknown picojpeg error";
    }
}

const char *ps_error_name(int code)
{
    if (code == 0)
        return "ok";

    if (code <= -11 && code >= -47)
        return ps_pjpeg_error_name(-(code + 10));
    if (code <= -51 && code >= -87)
        return ps_pjpeg_error_name(-(code + 50));

    switch (code)
    {
        case -1:   return "invalid argument";
        case -2:   return "file missing or too small";
        case -3:   return "file too large";
        case -4:   return "cannot build output name";
        case -5:   return "cannot open source";
        case -6:   return "short source read";
        case -7:   return "not a JPEG";
        case -120: return "bad dimensions";
        case -121: return "unsupported components";
        case -122: return "unsupported sampling";
        case -123: return "decoder buffers missing";
        case -130: return "source allocation failed";
        case -131: return "YUV allocation failed";
        case -132: return "output allocation failed";
        case -140: return "short MCU stream";
        case -141: return "MCU count mismatch";
        case -90:  return "cancelled";
        case -150: return "source not 32-byte aligned";
        case -151: return "hardware decode failed";
        case -152: return "reboot to switch JPEG decoder";
        case -153: return "hardware decoder stuck; reboot";
        case -100: return "encoder timeout (reboot)";
        case -101: return "encoder failed";
        case -102: return "cannot create output";
        case -103: return "write failed";
        default:   return "unknown error";
    }
}

/* ------------------------------------------------------------------------- */
/* memory source                                                             */
/* ------------------------------------------------------------------------- */




/* ------------------------------------------------------------------------- */
/* source file                                                               */
/* ------------------------------------------------------------------------- */

static int ps_wait_file_stable(const char *path, uint32_t *out_size)
{
    uint32_t last = 0;
    int stable = 0;

    for (int i = 0; i < 30; i++)
    {
        uint32_t size = 0;
        if (FIO_GetFileSize(path, &size) == 0 && size > 0)
        {
            if (size == last)
            {
                if (++stable >= 3)
                {
                    *out_size = size;
                    return 0;
                }
            }
            else
            {
                last = size;
                stable = 0;
            }
        }
        else
        {
            stable = 0;
        }

        if (ps_post_cancel)
            return -90;

        msleep(100);
    }

    if (last > 0)
    {
        *out_size = last;
        return 0;
    }

    return -2;
}

static int ps_read_source(const char *path, uint8_t **data, uint32_t *size)
{
    *data = 0;
    *size = 0;

    uint32_t fsize = 0;
    int wr = ps_wait_file_stable(path, &fsize);
    if (wr)
        return wr;

    if (fsize < 4)
        return -2;
    if (fsize > 16u * 1024u * 1024u)
        return -3;

    int rsize = 0;
    uint8_t *buf = read_entire_file(path, &rsize);
    if (!buf)
        return -130;

    if (rsize < 2 || (uint32_t)rsize != fsize)
    {
        fio_free(buf);
        return -6;
    }

    if (buf[0] != 0xFF || buf[1] != 0xD8)
    {
        fio_free(buf);
        return -7;
    }

    *data = buf;
    *size = (uint32_t)rsize;
    ps_last_src_size = rsize;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* output path                                                               */
/* ------------------------------------------------------------------------- */

static const char *ps_card_drive(void)
{
    struct card_info *card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

static int ps_make_output_path(const char *src, const ps_style_t *style,
                               char *out, int out_len)
{
    if (!src || !style || !out || out_len <= 0)
        return -1;

    const char *slash = strrchr(src, '/');
    const char *dot = strrchr(src, '.');
    if (!dot || (slash && dot < slash))
        return -1;

    const char *base = slash ? slash + 1 : src;
    int base_len = (int)(dot - base);
    if (base_len <= 0)
        return -1;
    if (base_len > 10)
        base_len = 10;

    char basebuf[12];
    memcpy(basebuf, base, base_len);
    basebuf[base_len] = 0;

    int r = snprintf(out, out_len, "%s:/DCIM/PSTYLE/%s_%s.JPG",
                     ps_card_drive(), basebuf, style->code);
    return (r > 0 && r < out_len) ? 0 : -4;
}

/* ------------------------------------------------------------------------- */
/* decode / transform / encode                                               */
/* ------------------------------------------------------------------------- */
/* native decode -> style -> encode                                          */
/* ------------------------------------------------------------------------- */

#ifdef FEATURE_ROM_JPEG_DECODER
static void ps_style_pixel(const ps_style_t* style, int r, int g, int b,
                           const uint8_t curve[256], int has_vib,
                           int has_split, int has_gain, int has_sat,
                           int has_tone, int* orr, int* ogg, int* obb)
{
    int rr, gg, bb;

    if (style->mono)
    {
        int yy = (style->mono_r * r + style->mono_g * g +
                  style->mono_b * b + 128) >> 8;
        yy = curve[ps_clamp8(yy)];

        if (has_tone)
        {
            rr = ps_clamp8(yy + ((style->mono_tone[0] * yy + 128) >> 8));
            gg = ps_clamp8(yy + ((style->mono_tone[1] * yy + 128) >> 8));
            bb = ps_clamp8(yy + ((style->mono_tone[2] * yy + 128) >> 8));
        }
        else
        {
            rr = gg = bb = yy;
        }
    }
    else
    {
        int r2 = r;
        int g2 = g;
        int b2 = b;

        if (has_gain)
        {
            r2 = (r * style->r_gain + 128) >> 8;
            g2 = (g * style->g_gain + 128) >> 8;
            b2 = (b * style->b_gain + 128) >> 8;
        }

        if (has_sat)
        {
            int yy = (77 * r2 + 150 * g2 + 29 * b2 + 128) >> 8;
            int sat = style->saturation;

            r2 = yy + (((r2 - yy) * sat + 128) >> 8);
            g2 = yy + (((g2 - yy) * sat + 128) >> 8);
            b2 = yy + (((b2 - yy) * sat + 128) >> 8);
        }

        rr = curve[ps_clamp8(r2)];
        gg = curve[ps_clamp8(g2)];
        bb = curve[ps_clamp8(b2)];
    }

    if (has_vib || has_split)
    {
        int r3 = rr;
        int g3 = gg;
        int b3 = bb;

        if (has_vib)
        {
            int mx = r3 > g3 ? r3 : g3;
            int mn = r3 < g3 ? r3 : g3;
            if (b3 > mx) mx = b3;
            if (b3 < mn) mn = b3;

            int f = ps_post_vib_lut[mx - mn];
            int yy = (77 * r3 + 150 * g3 + 29 * b3 + 128) >> 8;

            r3 = ps_clamp8(yy + (((r3 - yy) * f + 128) >> 8));
            g3 = ps_clamp8(yy + (((g3 - yy) * f + 128) >> 8));
            b3 = ps_clamp8(yy + (((b3 - yy) * f + 128) >> 8));
        }

        if (has_split)
        {
            int yy = (77 * r3 + 150 * g3 + 29 * b3 + 128) >> 8;
            int ws = ps_post_ws_lut[yy];
            int wh = ps_post_wh_lut[yy];

            r3 = ps_clamp8(r3 + ((style->split_shadow[0] * ws +
                                  style->split_high[0] * wh + 128) >> 8));
            g3 = ps_clamp8(g3 + ((style->split_shadow[1] * ws +
                                  style->split_high[1] * wh + 128) >> 8));
            b3 = ps_clamp8(b3 + ((style->split_shadow[2] * ws +
                                  style->split_high[2] * wh + 128) >> 8));
        }

        rr = r3;
        gg = g3;
        bb = b3;
    }

    *orr = rr;
    *ogg = gg;
    *obb = bb;
}

static int ps_process_jpeg_native(const char* path,
                                  const uint8_t* src, uint32_t src_size,
                                  const ps_style_t* style,
                                  char* out_path, int out_len)
{
    (void)out_len;

    if (!src || src_size == 0 || !style || !out_path)
        return -1;

    jpeg_rom_image_t img;
    int dr;
    if ((uintptr_t)src & 31u)
    {
        ps_log("source not 32-aligned; re-reading through decoder");
        dr = jpeg_rom_decode_file(path, 0, ps_hw_max_kb, &img);
    }
    else
    {
        dr = jpeg_rom_decode_buffer(src, (int)src_size, 0,
                                    ps_hw_max_kb, &img);
    }
    if (dr != JPEG_ROM_DECODE_OK)
    {
        ps_log("hardware decode failed: %d", dr);
        if (dr == JPEG_ROM_DECODE_ETIMEOUT ||
            dr == JPEG_ROM_DECODE_ERELEASE)
            return -153;
        return (dr == JPEG_ROM_DECODE_EMEM) ? -131 : -151;
    }

    int w = img.w;
    int h = img.h;
    int stride = img.stride;

    if (w <= 0 || h <= 0 || (w & 3) || w > PS_MAX_W || h > PS_MAX_H)
    {
        jpeg_rom_decode_free(&img);
        return -120;
    }

    uint8_t curve[256];
    ps_build_curve(style, curve);

    int has_vib = !style->mono && style->vibrance != 0;
    int has_split = !style->mono &&
        (style->split_shadow[0] || style->split_shadow[1] ||
         style->split_shadow[2] || style->split_high[0] ||
         style->split_high[1] || style->split_high[2]);
    int has_gain = style->r_gain != 256 || style->g_gain != 256 ||
                   style->b_gain != 256;
    int has_sat = style->saturation != 256;
    int has_tone = style->mono &&
        (style->mono_tone[0] || style->mono_tone[1] || style->mono_tone[2]);

    if (has_vib)
        ps_build_vibrance_lut(style->vibrance, ps_post_vib_lut);
    if (has_split)
        ps_build_split_luts(style->split_balance,
                            ps_post_ws_lut, ps_post_wh_lut);

    uint8_t* rgb = yuv12_alloc((uint32_t)w * 3u + 64u);
    if (!rgb)
    {
        jpeg_rom_decode_free(&img);
        return -131;
    }

    statusbar_message("PicStyles: styling", 0);

    for (int y = 0; y < h; y++)
    {
        if ((y & 31) == 0 && ps_post_cancel)
        {
            yuv12_free(rgb);
            jpeg_rom_decode_free(&img);
            return -90;
        }

        uint8_t* srcrow = img.yuv + (uint32_t)y * (uint32_t)stride;
        yuv12_row_to_rgb(srcrow, rgb, w);

        for (int x = 0; x < w; x += 4)
        {
            int rr[4], gg[4], bb[4];

            for (int i = 0; i < 4; i++)
            {
                const uint8_t* p = rgb + (x + i) * 3;
                ps_style_pixel(style, p[0], p[1], p[2], curve,
                               has_vib, has_split, has_gain, has_sat,
                               has_tone, &rr[i], &gg[i], &bb[i]);
            }

            int y0 = ps_yv(rr[0], gg[0], bb[0]);
            int y1 = ps_yv(rr[1], gg[1], bb[1]);
            int y2 = ps_yv(rr[2], gg[2], bb[2]);
            int y3 = ps_yv(rr[3], gg[3], bb[3]);

            int u = 0;
            int v = 0;
            if (!style->mono || has_tone)
            {
                int ar = (rr[0] + rr[1] + rr[2] + rr[3] + 2) >> 2;
                int ag = (gg[0] + gg[1] + gg[2] + gg[3] + 2) >> 2;
                int ab = (bb[0] + bb[1] + bb[2] + bb[3] + 2) >> 2;
                u = ps_uv(ar, ag, ab);
                v = ps_vv(ar, ag, ab);
            }

            uint8_t* p = srcrow + (uint32_t)(x / 4) * 6;
            p[0] = (uint8_t)(int8_t)u;
            p[1] = (uint8_t)y0;
            p[2] = (uint8_t)(int8_t)v;
            p[3] = (uint8_t)y1;
            p[4] = (uint8_t)y2;
            p[5] = (uint8_t)y3;
        }
    }

    yuv12_free(rgb);

    statusbar_message("PicStyles: sharpening", 0);
    int amount = (int)style->sharpness * 32;
    ps_sharpen_yuv(img.yuv, w, h, amount, style->sharp_threshold);

    statusbar_message("PicStyles: encoding", 0);
    uint8_t* jpg = yuv12_alloc(PS_JPEG_MAX);
    if (!jpg)
    {
        jpeg_rom_decode_free(&img);
        return -132;
    }

    uint32_t out_size = 0;
    int er = JPEG_ROM_EUNSAFE;
    for (int i = 0; i < 30 && er == JPEG_ROM_EUNSAFE; i++)
    {
        er = jpeg_rom_encode_yuv(img.yuv, w, h, jpg, PS_JPEG_MAX, &out_size);
        if (er == JPEG_ROM_EUNSAFE)
            msleep(100);
    }

    if (er == JPEG_ROM_ETIMEOUT)
    {
        yuv12_free(jpg);
        jpeg_rom_decode_free(&img);
        return -100;
    }
    if (er != JPEG_ROM_OK || out_size == 0)
    {
        yuv12_free(jpg);
        jpeg_rom_decode_free(&img);
        return -101;
    }

    statusbar_message("PicStyles: writing", 0);
    FILE* of = FIO_CreateFile(out_path);
    if (!of)
    {
        yuv12_free(jpg);
        jpeg_rom_decode_free(&img);
        return -102;
    }

    int wrote = FIO_WriteFile(of, jpg, (int)out_size);
    FIO_CloseFile(of);

    yuv12_free(jpg);
    jpeg_rom_decode_free(&img);

    if (wrote != (int)out_size)
    {
        FIO_RemoveFile(out_path);
        return -103;
    }

    return 0;
}
#endif /* FEATURE_ROM_JPEG_DECODER */

/* ------------------------------------------------------------------------- */

int ps_process_jpeg(const char *path, const ps_style_t *style,
                    char *out_path, int out_len)
{
    if (!path || !style || !out_path || out_len <= 0)
        return -1;

    ps_last_src_size = 0;

    if (ps_make_output_path(path, style, out_path, out_len) != 0)
        return -4;

    statusbar_message("PicStyles: reading card", 0);

    uint8_t *src_data = 0;
    uint32_t src_size = 0;
    int rr = ps_read_source(path, &src_data, &src_size);
    if (rr)
        return rr;

    if (ps_post_cancel)
    {
        fio_free(src_data);
        return -90;
    }

#ifdef FEATURE_ROM_JPEG_DECODER
    if (ps_hw_jpeg)
    {
        int hr = ps_process_jpeg_native(path, src_data, src_size, style,
                                        out_path, out_len);
        if (hr != -153)     /* timeout/release: job may still use source */
            fio_free(src_data);
        return hr;
    }

    if (jpeg_rom_backend_acquire(JPEG_BACKEND_PICO) != JPEG_ROM_DECODE_OK)
    {
        fio_free(src_data);
        ps_log("picojpeg: hardware decoder already used this boot");
        return -152;
    }
#endif

    jpeg_src_t src;
    src.data = (const uint8_t *)ml_dma_snapshot(src_data);
    src.size = (int)src_size;
    src.pos = 0;

    pjpeg_image_info_t info;
    unsigned char status = pjpeg_decode_init(&info, jpeg_common_need_bytes, &src, 0);
    if (status)
    {
        fio_free(src_data);
        return -10 - status;
    }

    int w = info.m_width;
    int h = info.m_height;
    if (w <= 0 || h <= 0 || w > PS_MAX_W || h > PS_MAX_H)
    {
        fio_free(src_data);
        return -120;
    }

    if (info.m_comps != 1 && info.m_comps != 3)
    {
        fio_free(src_data);
        return -121;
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
        fio_free(src_data);
        return -122;
    }

    if (!info.m_pMCUBufR ||
        (info.m_comps == 3 && (!info.m_pMCUBufG || !info.m_pMCUBufB)))
    {
        fio_free(src_data);
        return -123;
    }

    int w4 = (w + 3) & ~3;
    uint32_t yuv_bytes = yuv12_bytes(w4, h);

    uint8_t *yuv = yuv12_alloc(yuv_bytes);
    if (!yuv)
    {
        fio_free(src_data);
        return -131;
    }

    uint8_t curve[256];
    ps_build_curve(style, curve);

    int has_vib = !style->mono && style->vibrance != 0;
    int has_split = !style->mono &&
        (style->split_shadow[0] || style->split_shadow[1] ||
         style->split_shadow[2] || style->split_high[0] ||
         style->split_high[1] || style->split_high[2]);
    int has_gain = style->r_gain != 256 || style->g_gain != 256 ||
                   style->b_gain != 256;
    int has_sat = style->saturation != 256;
    int has_tone = style->mono &&
        (style->mono_tone[0] || style->mono_tone[1] || style->mono_tone[2]);

    if (has_vib)
        ps_build_vibrance_lut(style->vibrance, ps_post_vib_lut);
    if (has_split)
        ps_build_split_luts(style->split_balance,
                            ps_post_ws_lut, ps_post_wh_lut);

    int stride = (int)yuv12_stride(w4);
    int decoded_mcus = 0;
    int mcu_counter = 0;
    int failed = 0;

    statusbar_message("PicStyles: decoding", 0);

    for (int my = 0; my < info.m_MCUSPerCol && !failed; my++)
    {
        //statusbar_message("PicStyles: decoding columns", 0);
        for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
        {
            status = pjpeg_decode_mcu();
            if (status == PJPG_NO_MORE_BLOCKS)
            {
                if (decoded_mcus < expected_mcus)
                    failed = -140;
                goto decode_done;
            }
            if (status)
            {
                failed = -50 - status;
                goto decode_done;
            }

            decoded_mcus++;

            for (int by = 0; by < blocks_y; by++)
            {
                for (int bx = 0; bx < blocks_x; bx++)
                {
                    int blockno = by * blocks_x + bx;
                    int off = (info.m_scanType == PJPG_YH1V2)
                            ? (blockno ? 128 : 0)
                            : blockno * 64;

                    const uint8_t *R = info.m_pMCUBufR + off;
                    const uint8_t *G = (info.m_comps == 1)
                                     ? info.m_pMCUBufR
                                     : info.m_pMCUBufG;
                    const uint8_t *B = (info.m_comps == 1)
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

                        uint8_t *row = yuv + (uint32_t)py * (uint32_t)stride;

                        for (int x = 0; x < 8; x += 4)
                        {
                            int px = gx + x;
                            if (px >= w4)
                                break;

                            int rr[4], gg[4], bb[4];

                            for (int i = 0; i < 4; i++)
                            {
                                int sx_abs = gx + x + i;
                                if (sx_abs >= w)
                                    sx_abs = w - 1;
                                int sx = sx_abs - gx;
                                if (sx < 0)
                                    sx = 0;
                                if (sx > 7)
                                    sx = 7;

                                int idx = y * 8 + sx;
                                int r = R[idx];
                                int g = G[idx];
                                int b = B[idx];

                                if (style->mono)
                                {
                                    int yy = (style->mono_r * r +
                                              style->mono_g * g +
                                              style->mono_b * b + 128) >> 8;
                                    yy = curve[ps_clamp8(yy)];

                                    if (has_tone)
                                    {
                                        rr[i] = ps_clamp8(yy + ((style->mono_tone[0] * yy + 128) >> 8));
                                        gg[i] = ps_clamp8(yy + ((style->mono_tone[1] * yy + 128) >> 8));
                                        bb[i] = ps_clamp8(yy + ((style->mono_tone[2] * yy + 128) >> 8));
                                    }
                                    else
                                    {
                                        rr[i] = gg[i] = bb[i] = yy;
                                    }
                                }
                                else
                                {
                                    int r2 = r;
                                    int g2 = g;
                                    int b2 = b;

                                    if (has_gain)
                                    {
                                        r2 = (r * style->r_gain + 128) >> 8;
                                        g2 = (g * style->g_gain + 128) >> 8;
                                        b2 = (b * style->b_gain + 128) >> 8;
                                    }

                                    if (has_sat)
                                    {
                                        int yy = (77 * r2 + 150 * g2 + 29 * b2 + 128) >> 8;
                                        int sat = style->saturation;

                                        r2 = yy + (((r2 - yy) * sat + 128) >> 8);
                                        g2 = yy + (((g2 - yy) * sat + 128) >> 8);
                                        b2 = yy + (((b2 - yy) * sat + 128) >> 8);
                                    }

                                    rr[i] = curve[ps_clamp8(r2)];
                                    gg[i] = curve[ps_clamp8(g2)];
                                    bb[i] = curve[ps_clamp8(b2)];
                                }

                                if (has_vib || has_split)
                                {
                                    int r3 = rr[i];
                                    int g3 = gg[i];
                                    int b3 = bb[i];

                                    if (has_vib)
                                    {
                                        int mx = r3 > g3 ? r3 : g3;
                                        int mn = r3 < g3 ? r3 : g3;
                                        if (b3 > mx) mx = b3;
                                        if (b3 < mn) mn = b3;

                                        int f = ps_post_vib_lut[mx - mn];
                                        int yy = (77 * r3 + 150 * g3 + 29 * b3 + 128) >> 8;

                                        r3 = ps_clamp8(yy + (((r3 - yy) * f + 128) >> 8));
                                        g3 = ps_clamp8(yy + (((g3 - yy) * f + 128) >> 8));
                                        b3 = ps_clamp8(yy + (((b3 - yy) * f + 128) >> 8));
                                    }

                                    if (has_split)
                                    {
                                        int yy = (77 * r3 + 150 * g3 + 29 * b3 + 128) >> 8;
                                        int ws = ps_post_ws_lut[yy];
                                        int wh = ps_post_wh_lut[yy];

                                        r3 = ps_clamp8(r3 + ((style->split_shadow[0] * ws + style->split_high[0] * wh + 128) >> 8));
                                        g3 = ps_clamp8(g3 + ((style->split_shadow[1] * ws + style->split_high[1] * wh + 128) >> 8));
                                        b3 = ps_clamp8(b3 + ((style->split_shadow[2] * ws + style->split_high[2] * wh + 128) >> 8));
                                    }

                                    rr[i] = r3;
                                    gg[i] = g3;
                                    bb[i] = b3;
                                }
                            }

                            int y0 = ps_yv(rr[0], gg[0], bb[0]);
                            int y1 = ps_yv(rr[1], gg[1], bb[1]);
                            int y2 = ps_yv(rr[2], gg[2], bb[2]);
                            int y3 = ps_yv(rr[3], gg[3], bb[3]);

                            int u = 0;
                            int v = 0;

                            if (!style->mono || has_tone)
                            {
                                int ar = (rr[0] + rr[1] + rr[2] + rr[3] + 2) >> 2;
                                int ag = (gg[0] + gg[1] + gg[2] + gg[3] + 2) >> 2;
                                int ab = (bb[0] + bb[1] + bb[2] + bb[3] + 2) >> 2;
                                u = ps_uv(ar, ag, ab);
                                v = ps_vv(ar, ag, ab);
                            }

                            uint8_t *p = row + (uint32_t)(px / 4) * 6;
                            uint16_t *q = (uint16_t *)p;
                            q[0] = (uint16_t)((uint8_t)(int8_t)u | ((uint16_t)y0 << 8));
                            q[1] = (uint16_t)((uint8_t)(int8_t)v | ((uint16_t)y1 << 8));
                            q[2] = (uint16_t)((uint16_t)y2 | ((uint16_t)y3 << 8));
                        }
                    }
                }
            }

            if ((++mcu_counter & 0x7F) == 0)
            {
                if (ps_post_cancel)
                {
                    failed = -90;
                    goto decode_done;
                }
                msleep(1);
            }
        }
    }

decode_done:
    statusbar_message("PicStyles: decoding finished", 0);
    fio_free(src_data);
    src_data = 0;

    if (failed)
    {
        yuv12_free(yuv);
        return failed;
    }

    if (decoded_mcus != expected_mcus)
    {
        yuv12_free(yuv);
        return -141;
    }

    statusbar_message("PicStyles: style applied", 0);
    msleep(100);
    statusbar_message("PicStyles: sharpening", 0);
    int amount = (int)style->sharpness * 32;
    ps_sharpen_yuv(yuv, w4, h, amount, style->sharp_threshold);

    statusbar_message("PicStyles: encoding", 0);

    uint8_t *jpg = yuv12_alloc(PS_JPEG_MAX);
    if (!jpg)
    {
        yuv12_free(yuv);
        return -132;
    }

    uint32_t out_size = 0;
    int er = JPEG_ROM_EUNSAFE;
    for (int i = 0; i < 30 && er == JPEG_ROM_EUNSAFE; i++)
    {
        er = jpeg_rom_encode_yuv(yuv, w4, h, jpg, PS_JPEG_MAX, &out_size);
        if (er == JPEG_ROM_EUNSAFE)
            msleep(100);
    }

    if (er == JPEG_ROM_ETIMEOUT)
    {
        yuv12_free(jpg);
        yuv12_free(yuv);
        return -100;        /* not retryable */
    }

    if (er != JPEG_ROM_OK || out_size == 0)
    {
        yuv12_free(jpg);
        yuv12_free(yuv);
        return -101;
    }

    statusbar_message("PicStyles: writing", 0);

    FILE *of = FIO_CreateFile(out_path);
    if (!of)
    {
        yuv12_free(jpg);
        yuv12_free(yuv);
        return -102;
    }

    int wrote = FIO_WriteFile(of, jpg, (int)out_size);
    FIO_CloseFile(of);

    yuv12_free(jpg);
    yuv12_free(yuv);

    if (wrote != (int)out_size)
    {
        FIO_RemoveFile(out_path);
        return -103;
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* newest JPEG scan                                                          */
/* ------------------------------------------------------------------------- */

/* Highest number of Canon folders collected before the tree scan.  The
 * oldest entries are dropped if a card has more, so the newest folders are
 * always considered. */
#define PS_SCAN_MAX_FOLDERS 64

/* Canon still folders are exactly three digits followed by CANON, e.g.
 * 100CANON.  DCIM/PSTYLE is deliberately not included. */
static int ps_is_canon_dir_name(const char *name)
{
    if (!name)
        return 0;

    if (strlen(name) != 8)
        return 0;

    if (name[0] < '0' || name[0] > '9' ||
        name[1] < '0' || name[1] > '9' ||
        name[2] < '0' || name[2] > '9')
        return 0;

    const char *suffix = "CANON";
    for (int i = 0; i < 5; i++)
    {
        char c = name[3 + i];
        if (c >= 'a' && c <= 'z')
            c -= 'a' - 'A';
        if (c != suffix[i])
            return 0;
    }

    return 1;
}

static int ps_is_canon_dir(const char *dir)
{
    if (!dir || !dir[0])
        return 0;

    const char *base = strrchr(dir, '/');
    base = base ? base + 1 : dir;
    return ps_is_canon_dir_name(base);
}

/* "100CANON" -> 100, or -1 if the name is not a Canon still folder. */
static int ps_canon_dir_number(const char *name)
{
    if (!ps_is_canon_dir_name(name))
        return -1;

    return (name[0] - '0') * 100 + (name[1] - '0') * 10 + (name[2] - '0');
}

/* Some Canon/VxWorks builds accept a directory path only with a trailing
 * slash.  Try the path as given, then the other form. */
static struct fio_dirent *ps_find_first(const char *dir, struct fio_file *file)
{
    if (!dir || !dir[0] || !file)
        return 0;

    struct fio_dirent *dirent = FIO_FindFirstEx(dir, file);
    if (!IS_ERROR(dirent) && dirent)
        return dirent;

    int len = (int)strlen(dir);
    if (len <= 0 || dir[len - 1] == '/')
        return dirent;

    char alt[64];
    int n = snprintf(alt, sizeof(alt), "%s/", dir);
    if (n <= 0 || n >= (int)sizeof(alt))
        return dirent;

    return FIO_FindFirstEx(alt, file);
}

static int ps_parse_jpg_name(const char *name, int *fn)
{
    if (!name || !fn)
        return 0;

    int n = (int)strlen(name);
    if (n < 9 || name[n - 4] != '.')
        return 0;

    char e0 = name[n - 3];
    char e1 = name[n - 2];
    char e2 = name[n - 1];
    if (!((e0 == 'J' || e0 == 'j') &&
          (e1 == 'P' || e1 == 'p') &&
          (e2 == 'G' || e2 == 'g')))
        return 0;

    int value = 0;
    for (int i = 0; i < 4; i++)
    {
        char c = name[n - 8 + i];
        if (c < '0' || c > '9')
            return 0;
        value = value * 10 + (c - '0');
    }

    *fn = value;
    return 1;
}

static int ps_scan_dir(const char *dir, char *path, int path_len, int *best_fn)
{
    if (!dir || !dir[0] || !path || path_len <= 0 || !best_fn)
        return 0;

    if (!ps_is_canon_dir(dir))
        return 0;

    char scan[128];
    int n = (int)strlen(dir);
    int r = snprintf(scan, sizeof(scan), "%s%s", dir,
                     dir[n - 1] == '/' ? "" : "/");
    if (r <= 0 || r >= (int)sizeof(scan))
        return 0;

    int found = 0;
    int best = -1;
    char best_name[64];
    best_name[0] = 0;

    struct fio_file file;
    struct fio_dirent *dirent = ps_find_first(scan, &file);
    if (IS_ERROR(dirent) || !dirent)
        return 0;

    do
    {
        file.name[sizeof(file.name) - 1] = 0;
        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (file.mode & ATTR_DIRECTORY)
            continue;

        int fn = 0;
        if (!ps_parse_jpg_name(file.name, &fn))
            continue;

        if (fn > best)
        {
            best = fn;
            snprintf(best_name, sizeof(best_name), "%s", file.name);
            found = 1;
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    if (!found)
        return 0;

    r = snprintf(path, path_len, "%s%s", scan, best_name);
    if (r <= 0 || r >= path_len)
        return 0;

    *best_fn = best;
    return 1;
}

int ps_scan_newest_jpeg(char *path, int path_len)
{
    if (!path || path_len <= 0)
        return 0;

    path[0] = 0;

    struct card_info *card = get_shooting_card();
    const char *drive = (card && card->drive_letter && card->drive_letter[0])
                      ? card->drive_letter : "B";

    char dcim[16];
    int dr = snprintf(dcim, sizeof(dcim), "%s:/DCIM", drive);
    if (dr <= 0 || dr >= (int)sizeof(dcim))
        return 0;

    /* Pass 1: collect the Canon folder names and close the DCIM handle.
     * Some 450D FIO builds share directory-iteration state, so opening a
     * subfolder while the parent listing is still open can skip entries. */
    char names[PS_SCAN_MAX_FOLDERS][9];
    int nnames = 0;
    int capped = 0;

    struct fio_file file;
    struct fio_dirent *dirent = ps_find_first(dcim, &file);
    if (!IS_ERROR(dirent) && dirent)
    {
        do
        {
            file.name[sizeof(file.name) - 1] = 0;
            if (file.name[0] == 0 || file.name[0] == '.')
                continue;

            /* Accept NNNNCANON even when this FAT build reports directory
             * entries without ATTR_DIRECTORY (mode 0x22); the name is
             * unambiguous. */
            if (ps_canon_dir_number(file.name) < 0)
                continue;

            if (nnames < PS_SCAN_MAX_FOLDERS)
            {
                snprintf(names[nnames], sizeof(names[nnames]), "%s",
                         file.name);
                nnames++;
                continue;
            }

            /* Keep the highest-numbered folders on overflow. */
            capped = 1;

            int low = 0;
            for (int i = 1; i < nnames; i++)
                if (ps_canon_dir_number(names[i]) <
                    ps_canon_dir_number(names[low]))
                    low = i;

            if (ps_canon_dir_number(file.name) >
                ps_canon_dir_number(names[low]))
                snprintf(names[low], sizeof(names[low]), "%s", file.name);
        }
        while (FIO_FindNextEx(dirent, &file) == 0);

        FIO_FindClose(dirent);
    }

    /* Pass 2: scan each folder.  Prefer the highest-numbered folder that
     * contains a JPEG; Canon can reset file numbers when it starts a new
     * folder, so file numbers must not be compared across folders. */
    int best_folder = -1;
    int best_fn = -1;
    char best_path[128];
    best_path[0] = 0;

    for (int i = 0; i < nnames; i++)
    {
        int fnum = ps_canon_dir_number(names[i]);

        char sub[128];
        int r = snprintf(sub, sizeof(sub), "%s/%s", dcim, names[i]);
        if (r <= 0 || r >= (int)sizeof(sub))
            continue;

        char cand[128];
        int cfn = 0;
        if (!ps_scan_dir(sub, cand, sizeof(cand), &cfn))
            continue;

        if (fnum > best_folder || (fnum == best_folder && cfn > best_fn))
        {
            best_folder = fnum;
            best_fn = cfn;
            snprintf(best_path, sizeof(best_path), "%s", cand);
        }
    }

    if (best_folder >= 0)
    {
        snprintf(path, path_len, "%s", best_path);
        ps_log("scan pick %s%s", path, capped ? " (folder list capped)" : "");
        return 1;
    }

    /* Fallback: the current folder.  This port's get_dcim_dir() can be
     * stale, so it is only used when the tree scan found nothing. */
    const char *dir = get_dcim_dir();

    int fn = 0;
    if (dir && ps_scan_dir(dir, path, path_len, &fn))
    {
        ps_log("scan pick current %s", path);
        return 1;
    }

    /* Last resort: the camera's expected last-shot name. */
    if (dir && ps_is_canon_dir(dir) && card)
    {
        const char *prefix = get_file_prefix();
        if (prefix && prefix[0])
        {
            int r = snprintf(path, path_len, "%s/%s%04d.JPG",
                             dir, prefix, card->file_number);
            if (r > 0 && r < path_len)
            {
                uint32_t size = 0;
                if (FIO_GetFileSize(path, &size) == 0 && size > 0)
                {
                    ps_log("scan pick expected %s", path);
                    return 1;
                }
            }
        }
    }

    path[0] = 0;
    ps_log("scan none in %s", dcim);
    return 0;
}
