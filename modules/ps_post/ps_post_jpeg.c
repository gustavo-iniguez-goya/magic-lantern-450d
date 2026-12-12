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
#include <exif-thumb.h>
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
static int16_t ps_post_split_lut[3][256];

/* Last Apply to last JPEG run, for the status line and the timing log. */
uint32_t ps_last_apply_ms;

static uint32_t ps_t_w;
static uint32_t ps_t_h;
static uint32_t ps_t_read_ms;
static uint32_t ps_t_decode_ms;
static uint32_t ps_t_style_ms;
static uint32_t ps_t_sharp_ms;
static uint32_t ps_t_encode_ms;
static uint32_t ps_t_write_ms;

static void ps_timing_reset(void)
{
    ps_t_w = 0;
    ps_t_h = 0;
    ps_t_read_ms = 0;
    ps_t_decode_ms = 0;
    ps_t_style_ms = 0;
    ps_t_sharp_ms = 0;
    ps_t_encode_ms = 0;
    ps_t_write_ms = 0;
}

/* Post scale menu: 0 = auto, 1 = 1/2, 2 = 1/4.  The ROM decoder wants the
 * actual divisor. */
#ifdef FEATURE_ROM_JPEG_DECODER
static int ps_decode_scale(void)
{
    if (ps_post_scale == 1)
        return 2;
    if (ps_post_scale == 2)
        return 4;
    return 0;
}
#endif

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
                if (++stable >= 2)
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

    /* Direct overwrite: the source path is the output path, so the single
     * encoded JPEG is written over the original. */
    if (ps_overwrite_src)
    {
        int r = snprintf(out, out_len, "%s", src);
        return (r > 0 && r < out_len) ? 0 : -4;
    }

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

/* Minimal EXIF APP1 carrying only the source orientation tag.  The ROM
 * encoder writes a bare JPEG, so this keeps portrait shots upright without
 * copying the rest of the source EXIF or its stale thumbnail. */
#define PS_EXIF_APP1_LEN 36

static int ps_out_orientation;

static int ps_source_orientation(const char *path)
{
    exif_scan_t scan;

    memset(&scan, 0, sizeof(scan));
    if (exif_scan_file(path, 0, &scan) != 0)
        return 0;
    if (scan.abi_magic != EXIF_SCAN_ABI_MAGIC)
        return 0;

    int o = scan.orientation;
    return (o >= 2 && o <= 8) ? o : 0;
}

static uint32_t ps_add_orientation(uint8_t *jpg, uint32_t size, uint32_t cap)
{
    int o = ps_out_orientation;

    if (o < 2 || o > 8)
        return size;
    if (!jpg || size < 2 || size + PS_EXIF_APP1_LEN > cap)
        return size;
    if (jpg[0] != 0xFF || jpg[1] != 0xD8)
        return size;

    uint8_t seg[PS_EXIF_APP1_LEN];
    uint8_t *p = seg;

    *p++ = 0xFF;
    *p++ = 0xE1;
    *p++ = 0x00;
    *p++ = 0x22;                       /* segment length 34 */
    memcpy(p, "Exif", 4);
    p += 4;
    *p++ = 0;
    *p++ = 0;
    *p++ = 'I'; *p++ = 'I';            /* little-endian TIFF */
    *p++ = 0x2A; *p++ = 0x00;
    *p++ = 0x08; *p++ = 0x00; *p++ = 0x00; *p++ = 0x00;
    *p++ = 0x01; *p++ = 0x00;          /* one IFD0 entry */
    *p++ = 0x12; *p++ = 0x01;          /* Orientation */
    *p++ = 0x03; *p++ = 0x00;          /* SHORT */
    *p++ = 0x01; *p++ = 0x00; *p++ = 0x00; *p++ = 0x00;
    *p++ = (uint8_t)ps_out_orientation;
    *p++ = 0;
    *p++ = 0;
    *p++ = 0;
    *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 0;   /* next IFD */

    if (p != seg + PS_EXIF_APP1_LEN)
        return size;

    memmove(jpg + 2 + PS_EXIF_APP1_LEN, jpg + 2, size - 2);
    memcpy(jpg + 2, seg, PS_EXIF_APP1_LEN);
    return size + PS_EXIF_APP1_LEN;
}

static int ps_write_output(const char *out_path, uint8_t *jpg, uint32_t size)
{
    uint32_t new_size;

    if (!out_path || !jpg || size == 0)
        return -1;

    new_size = ps_add_orientation(jpg, size, PS_JPEG_MAX);
    if (new_size != size)
    {
        /* The APP1 was inserted with CPU writes; flush those lines before
         * FIO/DMA reads the buffer. */
        ml_dma_commit(jpg);
        size = new_size;
    }

    if (ps_overwrite_src)
        ps_log("overwrite %s size=%d orientation=%d", out_path,
               (int)size, ps_out_orientation);

    FILE *of = FIO_CreateFile(out_path);
    if (!of)
        return -102;

    int wrote = FIO_WriteFile(of, jpg, (int)size);
    FIO_CloseFile(of);

    if (wrote != (int)size)
    {
        FIO_RemoveFile(out_path);
        return -103;
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* Canon card index / thumbnail refresh                                      */
/* ------------------------------------------------------------------------- */

static int ps_parse_jpg_name(const char *name, int *fn);

int ps_refresh_rescan_rc;
int ps_refresh_rsc_rc;

#ifdef CONFIG_450D
extern int FC_ReScanFile(uint32_t handle);
extern int RemoveFileCacheItem(uint32_t handle);
#endif

static int ps_ci_prefix(const char *s, const char *prefix)
{
    if (!s || !prefix)
        return 0;

    while (*prefix)
    {
        char a = *s++;
        char b = *prefix++;

        if (a >= 'a' && a <= 'z')
            a -= 'a' - 'A';
        if (b >= 'a' && b <= 'z')
            b -= 'a' - 'A';
        if (a != b)
            return 0;
    }

    return 1;
}

/* Build the packed Canon FC handle for a DCF still:
 * drive<<30 | object class(1)<<28 | dir<<18 | file<<4 | byFileType.
 * byFileType 0 means the whole shot (JPG + CR2). */
static int ps_fc_handle_for_path(const char *path, uint32_t *handle)
{
    if (!path || !handle)
        return 0;

    const char *p = path;
    int drive = 2;              /* B: on the 450D */

    if (p[0] && p[1] == ':')
    {
        if (p[0] == 'A' || p[0] == 'a')
            drive = 0;
        else if (p[0] == 'B' || p[0] == 'b')
            drive = 2;
        else
            return 0;
        p += 2;
    }

    while (*p == '/')
        p++;
    if (!ps_ci_prefix(p, "DCIM/"))
        return 0;
    p += 5;

    int dir = 0;
    for (int i = 0; i < 3; i++)
    {
        if (p[i] < '0' || p[i] > '9')
            return 0;
        dir = dir * 10 + (p[i] - '0');
    }
    p += 3;

    if (!ps_ci_prefix(p, "CANON"))
        return 0;
    p += 5;
    if (*p != '/')
        return 0;
    p++;

    if (strchr(p, '/'))
        return 0;

    int file = 0;
    if (!ps_parse_jpg_name(p, &file))
        return 0;

    *handle = ((uint32_t)drive << 30) | (1u << 28) |
              ((uint32_t)dir << 18) | ((uint32_t)file << 4);
    return 1;
}

int ps_refresh_canon_path(const char *path)
{
    ps_refresh_rescan_rc = -1;
    ps_refresh_rsc_rc = -1;

#ifdef CONFIG_450D
    uint32_t handle = 0;

    if (!ps_fc_handle_for_path(path, &handle))
    {
        ps_log("refresh: not a DCF still %s", path ? path : "?");
        return 0;
    }

    ps_overlay_stage("Refreshing");
    ps_statusbar("PicStyles: refreshing", 0);

    ps_refresh_rescan_rc = FC_ReScanFile(handle);
    ps_refresh_rsc_rc = RemoveFileCacheItem(handle);

    ps_log("refresh %s handle=%08x rescan=%d rsc=%d",
           path, (unsigned)handle, ps_refresh_rescan_rc, ps_refresh_rsc_rc);
    return 1;
#else
    (void)path;
    return 0;
#endif
}

/* ------------------------------------------------------------------------- */
/* decode / transform / encode                                               */
/* ------------------------------------------------------------------------- */
/* native decode -> style -> encode                                          */
/* ------------------------------------------------------------------------- */

#ifdef FEATURE_ROM_JPEG_DECODER

#define PS_F_GAIN   0x01
#define PS_F_SAT    0x02
#define PS_F_VIB    0x04
#define PS_F_SPLIT  0x08
#define PS_F_TONE   0x10

typedef struct
{
    const uint8_t *curve;
    const uint16_t *vib;
    const int16_t (*split)[256];
    int r_gain, g_gain, b_gain;
    int saturation;
    int mono_r, mono_g, mono_b;
    int tone_r, tone_g, tone_b;
    unsigned flags;
} ps_pixel_ctx;

static inline uint32_t ps_pack_rgb(int r, int g, int b)
{
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16);
}

static inline __attribute__((always_inline))
uint32_t ps_style_mono(const ps_pixel_ctx *c, int r, int g, int b)
{
    int yy = (c->mono_r * r + c->mono_g * g + c->mono_b * b + 128) >> 8;
    yy = c->curve[ps_clamp8(yy)];

    if (c->flags & PS_F_TONE)
    {
        int rr = ps_clamp8(yy + ((c->tone_r * yy + 128) >> 8));
        int gg = ps_clamp8(yy + ((c->tone_g * yy + 128) >> 8));
        int bb = ps_clamp8(yy + ((c->tone_b * yy + 128) >> 8));
        return ps_pack_rgb(rr, gg, bb);
    }

    return ps_pack_rgb(yy, yy, yy);
}

/* Mono without tone: the output is a single luma value, so skip the RGB
 * packing and the YUV luma conversion entirely. */
static inline __attribute__((always_inline))
int ps_style_mono_y(const ps_pixel_ctx *c, int r, int g, int b)
{
    int yy = (c->mono_r * r + c->mono_g * g + c->mono_b * b + 128) >> 8;
    return c->curve[ps_clamp8(yy)];
}

static inline __attribute__((always_inline))
uint32_t ps_style_color(const ps_pixel_ctx *c, int r, int g, int b)
{
    int r2 = r;
    int g2 = g;
    int b2 = b;

    if (c->flags & PS_F_GAIN)
    {
        r2 = (r2 * c->r_gain + 128) >> 8;
        g2 = (g2 * c->g_gain + 128) >> 8;
        b2 = (b2 * c->b_gain + 128) >> 8;
    }

    if (c->flags & PS_F_SAT)
    {
        int yy = (77 * r2 + 150 * g2 + 29 * b2 + 128) >> 8;
        int sat = c->saturation;

        r2 = yy + (((r2 - yy) * sat + 128) >> 8);
        g2 = yy + (((g2 - yy) * sat + 128) >> 8);
        b2 = yy + (((b2 - yy) * sat + 128) >> 8);
    }

    int rr = c->curve[ps_clamp8(r2)];
    int gg = c->curve[ps_clamp8(g2)];
    int bb = c->curve[ps_clamp8(b2)];

    if (c->flags & (PS_F_VIB | PS_F_SPLIT))
    {
        int r3 = rr;
        int g3 = gg;
        int b3 = bb;

        if (c->flags & PS_F_VIB)
        {
            int mx = r3 > g3 ? r3 : g3;
            int mn = r3 < g3 ? r3 : g3;
            if (b3 > mx) mx = b3;
            if (b3 < mn) mn = b3;

            int f = c->vib[mx - mn];
            int yy = (77 * r3 + 150 * g3 + 29 * b3 + 128) >> 8;

            r3 = ps_clamp8(yy + (((r3 - yy) * f + 128) >> 8));
            g3 = ps_clamp8(yy + (((g3 - yy) * f + 128) >> 8));
            b3 = ps_clamp8(yy + (((b3 - yy) * f + 128) >> 8));
        }

        if (c->flags & PS_F_SPLIT)
        {
            int yy = (77 * r3 + 150 * g3 + 29 * b3 + 128) >> 8;

            r3 = ps_clamp8(r3 + c->split[0][yy]);
            g3 = ps_clamp8(g3 + c->split[1][yy]);
            b3 = ps_clamp8(b3 + c->split[2][yy]);
        }

        rr = r3;
        gg = g3;
        bb = b3;
    }

    return ps_pack_rgb(rr, gg, bb);
}

/* ------------------------------------------------------------------------- */
/* fast YUV model (same maths as the capture hook)                           */
/* ------------------------------------------------------------------------- */

/* One row of styled luma, used by the horizontal sharpen pass. */
static uint8_t ps_fast_yrow[PS_MAX_W];

static void ps_fast_row(uint8_t *row, int w, const ps_yuv_ctx *c, int amt)
{
    for (int x = 0; x < w; x += 4)
    {
        uint8_t *p = row + (uint32_t)(x / 4) * 6;
        int cb = (int8_t)p[0];
        int cr = (int8_t)p[2];
        int y0 = p[1];
        int y1 = p[3];
        int y2 = p[4];
        int y3 = p[5];
        int ya = (y0 + y1 + y2 + y3 + 2) >> 2;
        int yg0, yg1, yg2, yg3;
        int cbg, crg;

        if (c->mono)
        {
            yg0 = ps_cap_curve_lut[ps_clamp8(
                (c->mono_row[0] * y0 + c->mono_row[1] * cb +
                 c->mono_row[2] * cr) >> 12)];
            yg1 = ps_cap_curve_lut[ps_clamp8(
                (c->mono_row[0] * y1 + c->mono_row[1] * cb +
                 c->mono_row[2] * cr) >> 12)];
            yg2 = ps_cap_curve_lut[ps_clamp8(
                (c->mono_row[0] * y2 + c->mono_row[1] * cb +
                 c->mono_row[2] * cr) >> 12)];
            yg3 = ps_cap_curve_lut[ps_clamp8(
                (c->mono_row[0] * y3 + c->mono_row[1] * cb +
                 c->mono_row[2] * cr) >> 12)];

            cbg = 0;
            crg = 0;

            if (c->tone)
            {
                int yt = (yg0 + yg1 + yg2 + yg3 + 2) >> 2;

                yg0 = ps_clamp8(yg0 + ((c->tone_y * yg0 + 128) >> 8));
                yg1 = ps_clamp8(yg1 + ((c->tone_y * yg1 + 128) >> 8));
                yg2 = ps_clamp8(yg2 + ((c->tone_y * yg2 + 128) >> 8));
                yg3 = ps_clamp8(yg3 + ((c->tone_y * yg3 + 128) >> 8));
                cbg = ps_clamp_s8((c->tone_cb * yt + 128) >> 8);
                crg = ps_clamp_s8((c->tone_cr * yt + 128) >> 8);
            }
        }
        else
        {
            if (c->ident)
            {
                yg0 = (4095 * y0 - 2 * cb) >> 12;
                yg1 = (4095 * y1 - 2 * cb) >> 12;
                yg2 = (4095 * y2 - 2 * cb) >> 12;
                yg3 = (4095 * y3 - 2 * cb) >> 12;
                cbg = (4095 * cb - 3 * cr) >> 12;
                crg = (cb + (cr << 12)) >> 12;
            }
            else
            {
                yg0 = (c->m[0] * y0 + c->m[1] * cb + c->m[2] * cr) >> 12;
                yg1 = (c->m[0] * y1 + c->m[1] * cb + c->m[2] * cr) >> 12;
                yg2 = (c->m[0] * y2 + c->m[1] * cb + c->m[2] * cr) >> 12;
                yg3 = (c->m[0] * y3 + c->m[1] * cb + c->m[2] * cr) >> 12;
                cbg = (c->m[3] * ya + c->m[4] * cb + c->m[5] * cr) >> 12;
                crg = (c->m[6] * ya + c->m[7] * cb + c->m[8] * cr) >> 12;
            }

            yg0 = ps_cap_curve_lut[ps_clamp8(yg0)];
            yg1 = ps_cap_curve_lut[ps_clamp8(yg1)];
            yg2 = ps_cap_curve_lut[ps_clamp8(yg2)];
            yg3 = ps_cap_curve_lut[ps_clamp8(yg3)];

            if (c->sat != 256)
            {
                cbg = (cbg * c->sat) >> 8;
                crg = (crg * c->sat) >> 8;
            }
            cbg = ps_clamp_s8(cbg);
            crg = ps_clamp_s8(crg);
        }

        if (c->vib)
        {
            int m = cbg < 0 ? -cbg : cbg;
            int t = crg < 0 ? -crg : crg;
            if (t > m)
                m = t;

            int idx = m << 1;
            if (idx > 255)
                idx = 255;

            int f = ps_cap_vib_lut[idx];
            cbg = ps_clamp_s8((cbg * f) >> 8);
            crg = ps_clamp_s8((crg * f) >> 8);
        }

        if (c->split)
        {
            int ws0 = ps_cap_ws_lut[yg0];
            int ws1 = ps_cap_ws_lut[yg1];
            int ws2 = ps_cap_ws_lut[yg2];
            int ws3 = ps_cap_ws_lut[yg3];
            int wh0 = ps_cap_wh_lut[yg0];
            int wh1 = ps_cap_wh_lut[yg1];
            int wh2 = ps_cap_wh_lut[yg2];
            int wh3 = ps_cap_wh_lut[yg3];

            yg0 = ps_clamp8(yg0 + ps_cap_split_y[yg0]);
            yg1 = ps_clamp8(yg1 + ps_cap_split_y[yg1]);
            yg2 = ps_clamp8(yg2 + ps_cap_split_y[yg2]);
            yg3 = ps_clamp8(yg3 + ps_cap_split_y[yg3]);

            int wsa = (ws0 + ws1 + ws2 + ws3 + 2) >> 2;
            int wha = (wh0 + wh1 + wh2 + wh3 + 2) >> 2;

            cbg = ps_clamp_s8(cbg + ((c->sh_cb * wsa + c->hi_cb * wha + 128) >> 8));
            crg = ps_clamp_s8(crg + ((c->sh_cr * wsa + c->hi_cr * wha + 128) >> 8));
        }

        p[0] = (uint8_t)(int8_t)cbg;
        p[1] = (uint8_t)yg0;
        p[2] = (uint8_t)(int8_t)crg;
        p[3] = (uint8_t)yg1;
        p[4] = (uint8_t)yg2;
        p[5] = (uint8_t)yg3;

        ps_fast_yrow[x + 0] = (uint8_t)yg0;
        ps_fast_yrow[x + 1] = (uint8_t)yg1;
        ps_fast_yrow[x + 2] = (uint8_t)yg2;
        ps_fast_yrow[x + 3] = (uint8_t)yg3;
    }

    if (amt > 0)
    {
        for (int x = 0; x < w; x++)
        {
            int yv = ps_fast_yrow[x];
            int prev = ps_fast_yrow[x > 0 ? x - 1 : 0];
            int next = ps_fast_yrow[x < w - 1 ? x + 1 : w - 1];
            int blur = (prev + 2 * yv + next) >> 2;
            int d = yv - blur;

            if (!(c->sharp_thr > 0 && d > -c->sharp_thr && d < c->sharp_thr))
                yv = ps_clamp8(yv + ((d * amt) >> 8));

            ps_fast_yrow[x] = (uint8_t)yv;
        }

        for (int x = 0; x < w; x += 4)
        {
            uint8_t *p = row + (uint32_t)(x / 4) * 6;
            p[1] = ps_fast_yrow[x + 0];
            p[3] = ps_fast_yrow[x + 1];
            p[4] = ps_fast_yrow[x + 2];
            p[5] = ps_fast_yrow[x + 3];
        }
    }
}

static int ps_process_jpeg_native(const char* path,
                                  const ps_style_t* style,
                                  char* out_path)
{
    if (!path || !style || !out_path)
        return -1;

    uint32_t t_decode = get_ms_clock_value();

    jpeg_rom_image_t img;
    int dr = jpeg_rom_decode_file(path, ps_decode_scale(), ps_hw_max_kb, &img);
    if (dr == JPEG_ROM_DECODE_ESCALE)
        dr = jpeg_rom_decode_file(path, 0, ps_hw_max_kb, &img);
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

    ps_t_decode_ms = get_ms_clock_value() - t_decode;
    ps_t_w = (uint32_t)w;
    ps_t_h = (uint32_t)h;

    /* The ROM decoder allocates its output with fio_malloc(), i.e. through
     * the uncached alias.  Reading and writing the whole frame that way is
     * several times slower than cached access, so snapshot once at the DMA
     * boundary and do the CPU passes through the cacheable alias.  The
     * encoder below still gets the original pointer; it flushes the cache
     * before the hardware job reads the frame. */
    uint8_t *work = (uint8_t *)ml_dma_snapshot(img.yuv);

    ps_log("frame %dx%d yuv=%x work=%x canon=%d", w, h,
           (unsigned)(uintptr_t)img.yuv, (unsigned)(uintptr_t)work,
           (int)img.canon);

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
        ps_build_split_delta(style, ps_post_split_lut);

    ps_pixel_ctx ctx;
    ctx.curve = curve;
    ctx.vib = ps_post_vib_lut;
    ctx.split = ps_post_split_lut;
    ctx.r_gain = style->r_gain;
    ctx.g_gain = style->g_gain;
    ctx.b_gain = style->b_gain;
    ctx.saturation = style->saturation;
    ctx.mono_r = style->mono_r;
    ctx.mono_g = style->mono_g;
    ctx.mono_b = style->mono_b;
    ctx.tone_r = style->mono_tone[0];
    ctx.tone_g = style->mono_tone[1];
    ctx.tone_b = style->mono_tone[2];
    ctx.flags = 0;
    if (has_gain) ctx.flags |= PS_F_GAIN;
    if (has_sat) ctx.flags |= PS_F_SAT;
    if (has_vib) ctx.flags |= PS_F_VIB;
    if (has_split) ctx.flags |= PS_F_SPLIT;
    if (has_tone) ctx.flags |= PS_F_TONE;

    ps_statusbar("PicStyles: styling", 0);
    ps_overlay_stage("Styling");

    uint32_t t_style = get_ms_clock_value();

    /* Modes: 0 = colour, 1 = mono + tone, 2 = mono without tone.  The mode
     * is a literal, so the dead branches fold away.  Four explicit pixel
     * bodies measured faster than a rolled loop on this CPU. */
#define PS_ONE_PIXEL(MODE, YV, OUT) \
    do { \
        int yv_ = (YV); \
        int r_ = ps_clamp8(yv_ + ((1436 * v) >> 10)); \
        int g_ = ps_clamp8(yv_ - ((352 * u + 731 * v) >> 10)); \
        int b_ = ps_clamp8(yv_ + ((1815 * u) >> 10)); \
        int y_; \
        if ((MODE) == 2) \
        { \
            y_ = ps_style_mono_y(&ctx, r_, g_, b_); \
        } \
        else \
        { \
            uint32_t pk_ = ((MODE) == 0) ? ps_style_color(&ctx, r_, g_, b_) \
                                         : ps_style_mono(&ctx, r_, g_, b_); \
            int rr_ = (int)(pk_ & 0xFF); \
            int gg_ = (int)((pk_ >> 8) & 0xFF); \
            int bb_ = (int)((pk_ >> 16) & 0xFF); \
            y_ = ps_yv(rr_, gg_, bb_); \
            sr += rr_; \
            sg += gg_; \
            sb += bb_; \
        } \
        (OUT) = y_; \
    } while (0)

#define PS_ROW_LOOP(MODE) \
    do { \
        for (int y = 0; y < h; y++) \
        { \
            if ((y & 31) == 0 && ps_post_cancel) \
            { \
                /* Flush partial styled rows before the buffer returns to \
                 * the allocator and may be reused for DMA. */ \
                ml_dma_commit(work); \
                jpeg_rom_decode_free(&img); \
                return -90; \
            } \
            uint8_t *srcrow = work + (uint32_t)y * (uint32_t)stride; \
            for (int x = 0; x < w; x += 4) \
            { \
                uint8_t *p = srcrow + (uint32_t)(x / 4) * 6; \
                int u = (int8_t)p[0]; \
                int v = (int8_t)p[2]; \
                int sr = 0, sg = 0, sb = 0; \
                int y0, y1, y2, y3; \
                PS_ONE_PIXEL(MODE, p[1], y0); \
                PS_ONE_PIXEL(MODE, p[3], y1); \
                PS_ONE_PIXEL(MODE, p[4], y2); \
                PS_ONE_PIXEL(MODE, p[5], y3); \
                (void)sr; \
                (void)sg; \
                (void)sb; \
                int uo = 0; \
                int vo = 0; \
                if ((MODE) != 2) \
                { \
                    int ar = (sr + 2) >> 2; \
                    int ag = (sg + 2) >> 2; \
                    int ab = (sb + 2) >> 2; \
                    uo = ps_uv(ar, ag, ab); \
                    vo = ps_vv(ar, ag, ab); \
                } \
                p[0] = (uint8_t)(int8_t)uo; \
                p[1] = (uint8_t)y0; \
                p[2] = (uint8_t)(int8_t)vo; \
                p[3] = (uint8_t)y1; \
                p[4] = (uint8_t)y2; \
                p[5] = (uint8_t)y3; \
            } \
        } \
    } while (0)

    if (!style->mono)
        PS_ROW_LOOP(0);
    else if (has_tone)
        PS_ROW_LOOP(1);
    else
        PS_ROW_LOOP(2);

#undef PS_ROW_LOOP
#undef PS_ONE_PIXEL

    ps_t_style_ms = get_ms_clock_value() - t_style;

    ps_statusbar("PicStyles: sharpening", 0);
    ps_overlay_stage("Sharpening");
    uint32_t t_sharp = get_ms_clock_value();
    int amount = (int)style->sharpness * 32;
    ps_sharpen_yuv(work, w, h, amount, style->sharp_threshold);
    ps_t_sharp_ms = get_ms_clock_value() - t_sharp;

    /* Make the styled frame visible to the hardware encoder. */
    ml_dma_commit(work);

    ps_statusbar("PicStyles: encoding", 0);
    ps_overlay_stage("Encoding");
    uint8_t* jpg = yuv12_alloc(PS_JPEG_MAX);
    if (!jpg)
    {
        jpeg_rom_decode_free(&img);
        return -132;
    }

    uint32_t t_encode = get_ms_clock_value();
    uint32_t out_size = 0;
    int er = JPEG_ROM_EUNSAFE;
    for (int i = 0; i < 150 && er == JPEG_ROM_EUNSAFE; i++)
    {
        er = jpeg_rom_encode_yuv(img.yuv, w, h, jpg, PS_JPEG_MAX, &out_size);
        if (er == JPEG_ROM_EUNSAFE)
            msleep(20);
    }
    ps_t_encode_ms = get_ms_clock_value() - t_encode;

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

    ps_statusbar("PicStyles: writing", 0);
    ps_overlay_stage("Writing");
    uint32_t t_write = get_ms_clock_value();
    int wr = ps_write_output(out_path, jpg, out_size);

    yuv12_free(jpg);
    jpeg_rom_decode_free(&img);

    ps_t_write_ms = get_ms_clock_value() - t_write;

    if (wr)
        return wr;

    return 0;
}

static int ps_process_jpeg_fast(const char* path, const ps_style_t* style,
                                char* out_path)
{
    if (!path || !style || !out_path)
        return -1;

    uint32_t t_decode = get_ms_clock_value();

    jpeg_rom_image_t img;
    int dr = jpeg_rom_decode_file(path, ps_decode_scale(), ps_hw_max_kb, &img);
    if (dr == JPEG_ROM_DECODE_ESCALE)
        dr = jpeg_rom_decode_file(path, 0, ps_hw_max_kb, &img);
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

    ps_t_decode_ms = get_ms_clock_value() - t_decode;
    ps_t_w = (uint32_t)w;
    ps_t_h = (uint32_t)h;

    uint8_t *work = (uint8_t *)ml_dma_snapshot(img.yuv);

    ps_log("frame %dx%d yuv=%x work=%x canon=%d", w, h,
           (unsigned)(uintptr_t)img.yuv, (unsigned)(uintptr_t)work,
           (int)img.canon);

    ps_yuv_ctx ctx;
    ps_yuv_build(&ctx, style);

    int amt = style->sharpness * 28;
    if (amt > 255)
        amt = 255;

    ps_statusbar("PicStyles: styling (YUV)", 0);
    ps_overlay_stage("Styling");

    uint32_t t_style = get_ms_clock_value();

    for (int y = 0; y < h; y++)
    {
        if ((y & 31) == 0 && ps_post_cancel)
        {
            ml_dma_commit(work);
            jpeg_rom_decode_free(&img);
            return -90;
        }

        ps_fast_row(work + (uint32_t)y * (uint32_t)stride, w, &ctx, amt);
    }

    /* The sharpening is fused into ps_fast_row(). */
    ps_t_style_ms = get_ms_clock_value() - t_style;
    ps_t_sharp_ms = 0;

    ml_dma_commit(work);

    ps_statusbar("PicStyles: encoding", 0);
    ps_overlay_stage("Encoding");
    uint8_t* jpg = yuv12_alloc(PS_JPEG_MAX);
    if (!jpg)
    {
        jpeg_rom_decode_free(&img);
        return -132;
    }

    uint32_t t_encode = get_ms_clock_value();
    uint32_t out_size = 0;
    int er = JPEG_ROM_EUNSAFE;
    for (int i = 0; i < 150 && er == JPEG_ROM_EUNSAFE; i++)
    {
        er = jpeg_rom_encode_yuv(img.yuv, w, h, jpg, PS_JPEG_MAX, &out_size);
        if (er == JPEG_ROM_EUNSAFE)
            msleep(20);
    }
    ps_t_encode_ms = get_ms_clock_value() - t_encode;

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

    ps_statusbar("PicStyles: writing", 0);
    ps_overlay_stage("Writing");
    uint32_t t_write = get_ms_clock_value();
    int wr = ps_write_output(out_path, jpg, out_size);

    yuv12_free(jpg);
    jpeg_rom_decode_free(&img);

    ps_t_write_ms = get_ms_clock_value() - t_write;

    if (wr)
        return wr;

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
    ps_last_apply_ms = 0;
    ps_out_orientation = 0;
    ps_timing_reset();

    uint32_t t_start = get_ms_clock_value();

    if (ps_make_output_path(path, style, out_path, out_len) != 0)
        return -4;

    ps_statusbar("PicStyles: reading card", 0);
    ps_overlay_stage("Reading card");

#ifdef FEATURE_ROM_JPEG_DECODER
    if (ps_hw_jpeg)
    {
        /* Only wait for a stable size here; jpeg_rom_decode_file() reads the
         * file itself.  Reading it into RAM first would be a second full
         * card read (the old path then usually had to re-read because the
         * fio_malloc buffer was not 32-byte aligned). */
        uint32_t size = 0;
        int wr = ps_wait_file_stable(path, &size);
        ps_t_read_ms = get_ms_clock_value() - t_start;
        if (wr)
            return wr;

        ps_last_src_size = size;

        if (ps_overwrite_src)
            ps_out_orientation = ps_source_orientation(path);

        int hr = ps_post_model
               ? ps_process_jpeg_fast(path, style, out_path)
               : ps_process_jpeg_native(path, style, out_path);

        ps_last_apply_ms = get_ms_clock_value() - t_start;
        ps_log("timing hw=1 model=%d %dx%d read=%d dec=%d style=%d sharp=%d enc=%d write=%d total=%d",
               ps_post_model,
               (int)ps_t_w, (int)ps_t_h,
               (int)ps_t_read_ms, (int)ps_t_decode_ms,
               (int)ps_t_style_ms, (int)ps_t_sharp_ms,
               (int)ps_t_encode_ms, (int)ps_t_write_ms,
               (int)ps_last_apply_ms);

        if (hr == 0 && ps_overwrite_src && ps_refresh_index)
            ps_refresh_canon_path(out_path);

        return hr;
    }
#endif

    uint8_t *src_data = 0;
    uint32_t src_size = 0;
    int rr = ps_read_source(path, &src_data, &src_size);
    ps_t_read_ms = get_ms_clock_value() - t_start;
    if (rr)
        return rr;

    if (ps_post_cancel)
    {
        fio_free(src_data);
        return -90;
    }

    if (ps_overwrite_src)
        ps_out_orientation = ps_source_orientation(path);

#ifdef FEATURE_ROM_JPEG_DECODER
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
        ps_build_split_delta(style, ps_post_split_lut);

    int stride = (int)yuv12_stride(w4);
    int decoded_mcus = 0;
    int mcu_counter = 0;
    int failed = 0;

    ps_t_w = (uint32_t)w4;
    ps_t_h = (uint32_t)h;

    ps_statusbar("PicStyles: decoding", 0);
    ps_overlay_stage("Decoding");

    uint32_t t_decode = get_ms_clock_value();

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

                                        r3 = ps_clamp8(r3 + ps_post_split_lut[0][yy]);
                                        g3 = ps_clamp8(g3 + ps_post_split_lut[1][yy]);
                                        b3 = ps_clamp8(b3 + ps_post_split_lut[2][yy]);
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
    ps_t_decode_ms = get_ms_clock_value() - t_decode;

    ps_statusbar("PicStyles: decoding finished", 0);
    ps_overlay_stage("Decoding finished");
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

    ps_statusbar("PicStyles: sharpening", 0);
    ps_overlay_stage("Sharpening");
    uint32_t t_sharp = get_ms_clock_value();
    int amount = (int)style->sharpness * 32;
    ps_sharpen_yuv(yuv, w4, h, amount, style->sharp_threshold);
    ps_t_sharp_ms = get_ms_clock_value() - t_sharp;

    ps_statusbar("PicStyles: encoding", 0);
    ps_overlay_stage("Encoding");

    uint8_t *jpg = yuv12_alloc(PS_JPEG_MAX);
    if (!jpg)
    {
        yuv12_free(yuv);
        return -132;
    }

    uint32_t t_encode = get_ms_clock_value();
    uint32_t out_size = 0;
    int er = JPEG_ROM_EUNSAFE;
    for (int i = 0; i < 150 && er == JPEG_ROM_EUNSAFE; i++)
    {
        er = jpeg_rom_encode_yuv(yuv, w4, h, jpg, PS_JPEG_MAX, &out_size);
        if (er == JPEG_ROM_EUNSAFE)
            msleep(20);
    }
    ps_t_encode_ms = get_ms_clock_value() - t_encode;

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

    ps_statusbar("PicStyles: writing", 0);
    ps_overlay_stage("Writing");
    uint32_t t_write = get_ms_clock_value();
    int wr = ps_write_output(out_path, jpg, out_size);

    yuv12_free(jpg);
    yuv12_free(yuv);

    ps_t_write_ms = get_ms_clock_value() - t_write;

    if (wr)
        return wr;

    ps_last_apply_ms = get_ms_clock_value() - t_start;
    ps_log("timing hw=0 %dx%d read=%d dec+style=%d sharp=%d enc=%d write=%d total=%d",
           (int)ps_t_w, (int)ps_t_h,
           (int)ps_t_read_ms, (int)ps_t_decode_ms,
           (int)ps_t_sharp_ms, (int)ps_t_encode_ms,
           (int)ps_t_write_ms, (int)ps_last_apply_ms);

    if (ps_overwrite_src && ps_refresh_index)
        ps_refresh_canon_path(out_path);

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
