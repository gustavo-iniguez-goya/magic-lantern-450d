/**
 * cine - decode stills, composite the moving band, encode and append.
 */

#include "cine.h"
#include <jpeg-rom.h>
#include "picojpeg.h"
#include "jpeg_common.h"
#ifdef FEATURE_ROM_JPEG_DECODER
#include <jpeg-rom-decode.h>
#endif

static int cine_frame_nums[CINE_MAX_FRAME_LIST];

/* ------------------------------------------------------------------------- */
/* file input                                                                */
/* ------------------------------------------------------------------------- */

static int cine_read_file_into(const char* path, uint8_t* buf, uint32_t cap,
                               uint32_t* out_size)
{
    if (!path || !path[0] || !buf || !out_size || cine_shutdown || cine_cancel)
        return 0;

    uint32_t fsize = 0;
    if (FIO_GetFileSize(path, &fsize) != 0 || fsize == 0 ||
        fsize > cap || fsize > CINE_MAX_JPEG_BYTES)
        return 0;

    FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
        return 0;

    uint32_t got = 0;
    while (got < fsize)
    {
        int n = FIO_ReadFile(f, buf + got, (int)(fsize - got));
        if (n <= 0)
        {
            FIO_CloseFile(f);
            return 0;
        }
        got += (uint32_t)n;
    }

    FIO_CloseFile(f);
    *out_size = fsize;
    return 1;
}

static int cine_parse_jpeg_dims(const uint8_t* b, uint32_t n,
                                uint32_t* w, uint32_t* h)
{
    if (!b || !w || !h || n < 4 || b[0] != 0xFF || b[1] != 0xD8)
        return 0;

    uint32_t i = 2;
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

        unsigned int marker = b[i++];

        if (marker == 0xD8 || marker == 0xD9 || marker == 0x01 ||
            (marker >= 0xD0 && marker <= 0xD7))
            continue;

        if (i + 2 > n)
            break;

        uint32_t seglen = ((uint32_t)b[i] << 8) | b[i + 1];
        if (seglen < 2)
            break;

        if (marker == 0xC0 || marker == 0xC1 || marker == 0xC2)
        {
            if (i + 7 > n)
                return 0;
            *h = ((uint32_t)b[i + 3] << 8) | b[i + 4];
            *w = ((uint32_t)b[i + 5] << 8) | b[i + 6];
            return *w > 0 && *h > 0 && *w <= 20000 && *h <= 20000;
        }

        if (marker == 0xDA)
            break;

        i += seglen;
    }

    return 0;
}

static uint8_t cine_dim_buf[65536];

static int cine_read_jpeg_dims(const char* path, uint32_t* w, uint32_t* h)
{
    if (!path || !path[0] || !w || !h)
        return 0;

    FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
        return 0;

    int n = FIO_ReadFile(f, cine_dim_buf, sizeof(cine_dim_buf));
    FIO_CloseFile(f);

    if (n < 4)
        return 0;

    return cine_parse_jpeg_dims(cine_dim_buf, (uint32_t)n, w, h);
}

static int cine_is_s_size(uint32_t w, uint32_t h)
{
    return w > 0 && h > 0 &&
           (w & 3) == 0 &&
           w <= CINE_MAX_W && h <= CINE_MAX_H &&
           w * h <= CINE_MAX_PIXELS;
}

/* ------------------------------------------------------------------------- */
/* picojpeg -> packed YUV12                                                  */
/* ------------------------------------------------------------------------- */




static inline int cine_yuv_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline int cine_yv(int r, int g, int b)
{
    return cine_yuv_clamp((77 * r + 150 * g + 29 * b + 128) >> 8, 0, 255);
}

static inline int cine_uv(int r, int g, int b)
{
    return cine_yuv_clamp((-43 * r - 85 * g + 128 * b + 128) >> 8,
                          -128, 127);
}

static inline int cine_vv(int r, int g, int b)
{
    return cine_yuv_clamp((128 * r - 107 * g - 21 * b + 128) >> 8,
                          -128, 127);
}

static int cine_decode_jpeg(const uint8_t* data, uint32_t size,
                            uint8_t* yuv, int w, int h)
{
    if (!data || size < 4 || !yuv || w <= 0 || h <= 0)
        return -1;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (jpeg_rom_backend_acquire(JPEG_BACKEND_PICO) != JPEG_ROM_DECODE_OK)
        return -20;
#endif

    jpeg_src_t src;
    src.data = data;
    src.size = (int)size;
    src.pos = 0;

    pjpeg_image_info_t info;
    unsigned char status = pjpeg_decode_init(&info, jpeg_common_need_bytes,
                                             &src, 0);
    if (status)
        return -10 - status;

    if (info.m_width != w || info.m_height != h)
    {
        CINE_TRACE("JPEG size changed: %dx%d expected %dx%d",
                   info.m_width, info.m_height, w, h);
        return -2;
    }

    if (info.m_comps != 1 && info.m_comps != 3)
        return -3;

    int mcu_w = info.m_MCUWidth;
    int mcu_h = info.m_MCUHeight;
    int blocks_x = mcu_w / 8;
    int blocks_y = mcu_h / 8;
    int expected_mcus = info.m_MCUSPerRow * info.m_MCUSPerCol;

    if (mcu_w < 8 || mcu_h < 8 || (mcu_w & 7) || (mcu_h & 7) ||
        blocks_x <= 0 || blocks_y <= 0 || (blocks_x * blocks_y) > 4 ||
        info.m_MCUSPerRow <= 0 || info.m_MCUSPerCol <= 0 ||
        expected_mcus <= 0)
        return -3;

    if (!info.m_pMCUBufR ||
        (info.m_comps == 3 && (!info.m_pMCUBufG || !info.m_pMCUBufB)))
        return -3;

    int stride = (int)yuv12_stride(w);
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
                    return -4;
                goto done;
            }
            if (status)
                return -10 - status;

            decoded_mcus++;

            /* The DIGIC III looks frozen if a full decode never yields.
             * msleep(1) costs roughly one 100 ms system tick on this port, so
             * yield every 1024 MCUs rather than every few dozen. */
            if ((++mcu_counter & 0x3FF) == 0)
            {
                if (cine_shutdown || cine_cancel)
                    return -5;
                msleep(1);
            }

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

                        uint8_t* row = yuv + (uint32_t)py * (uint32_t)stride;

                        for (int x = 0; x < 8; x += 4)
                        {
                            int px = gx + x;
                            if (px >= w)
                                break;

                            int rr[4], gg[4], bb[4];
                            for (int i = 0; i < 4; i++)
                            {
                                int sx = x + i;
                                int srcx = sx;
                                if (gx + sx >= w)
                                    srcx = w - 1 - gx;
                                if (srcx < 0) srcx = 0;
                                if (srcx > 7) srcx = 7;

                                int idx = y * 8 + srcx;
                                rr[i] = R[idx];
                                gg[i] = G[idx];
                                bb[i] = B[idx];
                            }

                            int y0 = cine_yv(rr[0], gg[0], bb[0]);
                            int y1 = cine_yv(rr[1], gg[1], bb[1]);
                            int y2 = cine_yv(rr[2], gg[2], bb[2]);
                            int y3 = cine_yv(rr[3], gg[3], bb[3]);

                            int r = (rr[0] + rr[1] + rr[2] + rr[3] + 2) >> 2;
                            int g = (gg[0] + gg[1] + gg[2] + gg[3] + 2) >> 2;
                            int b = (bb[0] + bb[1] + bb[2] + bb[3] + 2) >> 2;
                            int u = cine_uv(r, g, b);
                            int v = cine_vv(r, g, b);

                            uint8_t* p = row + (uint32_t)(px / 4) * 6;
                            p[0] = (uint8_t)(int8_t)u;
                            p[1] = (uint8_t)y0;
                            p[2] = (uint8_t)(int8_t)v;
                            p[3] = (uint8_t)y1;
                            p[4] = (uint8_t)y2;
                            p[5] = (uint8_t)y3;
                        }
                    }
                }
            }
        }
    }

    if (decoded_mcus != expected_mcus)
        return -4;

done:
    return 0;
}

/* ------------------------------------------------------------------------- */
/* decoder selection                                                         */
/* ------------------------------------------------------------------------- */

/* Returns 0 and sets *hw, or a negative backend error.  Native runs never
 * mix picojpeg and the ROM decoder in one boot. */
static int cine_select_decoder(int* hw)
{
    if (!hw)
        return -1;

    *hw = 0;

#ifdef FEATURE_ROM_JPEG_DECODER
    int r;

    if (cine_hw_jpeg)
    {
        r = jpeg_rom_backend_acquire(JPEG_BACKEND_ROM);
        if (r != JPEG_ROM_DECODE_OK)
            return r;
        *hw = 1;
        return 0;
    }

    r = jpeg_rom_backend_acquire(JPEG_BACKEND_PICO);
    if (r != JPEG_ROM_DECODE_OK)
        return r;
#endif

    return 0;
}

#ifdef FEATURE_ROM_JPEG_DECODER
static int cine_decode_jpeg_hw(const uint8_t* data, uint32_t size,
                               int scale, int max_kb,
                               jpeg_rom_image_t* img)
{
    if (!data || size < 4 || !img)
        return -1;

    int maxkb = max_kb;
    if (maxkb < 256)
        maxkb = 4096;

    int r = jpeg_rom_decode_buffer_ex(data, (int)size, scale, maxkb, 0, img);
    if (r != JPEG_ROM_DECODE_OK)
    {
        cine_logf("hw decode failed: %d", r);
        return r;
    }

    return 0;
}

static const char* cine_hw_error_text(int r)
{
    switch (r)
    {
        case JPEG_ROM_DECODE_EUNSAFE:
            return "HW JPEG needs shooting mode";
        case JPEG_ROM_DECODE_EBUSY:
        case JPEG_ROM_DECODE_ETIMEOUT:
            return "decoder busy; reboot";
        case JPEG_ROM_DECODE_EMEM:
            return "out of memory (hw)";
        case JPEG_ROM_DECODE_ESCALE:
            return "hw scale unsupported";
        case JPEG_ROM_DECODE_ESIZE:
            return "hw frame size unsupported";
        default:
            return "hw decode failed";
    }
}
#endif

/* ------------------------------------------------------------------------- */
/* MJPEG AVI source                                                          */
/* ------------------------------------------------------------------------- */

typedef struct
{
    FILE* fd;
    uint32_t pos;
    uint32_t file_size;
    int fps;
} cine_av_reader_t;

static uint32_t cine_le32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int cine_read_exact(FILE* fd, uint8_t* buf, uint32_t size)
{
    uint32_t got = 0;
    while (got < size)
    {
        int n = FIO_ReadFile(fd, buf + got, (int)(size - got));
        if (n <= 0)
            return 0;
        got += (uint32_t)n;
    }
    return 1;
}

static int cine_av_reader_open(const char* path, cine_av_reader_t* rd)
{
    if (!path || !path[0] || !rd)
        return 0;

    memset(rd, 0, sizeof(*rd));

    uint32_t fsize = 0;
    if (FIO_GetFileSize(path, &fsize) != 0 || fsize < 32 ||
        fsize > 0x7FFFFFFFul)
        return 0;

    FILE* fd = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!fd)
        return 0;

    uint8_t* hdr = fio_malloc(65536);
    if (!hdr)
    {
        FIO_CloseFile(fd);
        return 0;
    }

    int n = FIO_ReadFile(fd, hdr, 65536);
    if (n < 32)
    {
        fio_free(hdr);
        FIO_CloseFile(fd);
        return 0;
    }

    int movi = -1;
    for (int i = 0; i + 4 <= n; i++)
    {
        if (memcmp(hdr + i, "movi", 4) == 0)
        {
            movi = i;
            break;
        }
    }

    rd->fps = 0;
    if (n >= 36)
    {
        uint32_t usec = cine_le32(hdr + 32);
        if (usec >= 1000 && usec <= 1000000)
            rd->fps = (int)(1000000ul / usec);
    }

    fio_free(hdr);

    if (movi < 0)
    {
        FIO_CloseFile(fd);
        return 0;
    }

    rd->fd = fd;
    rd->pos = (uint32_t)movi + 4;
    rd->file_size = fsize;
    return 1;
}

static void cine_av_reader_close(cine_av_reader_t* rd)
{
    if (rd && rd->fd)
    {
        FIO_CloseFile(rd->fd);
        rd->fd = 0;
    }
}

/* Return 1 for a video frame, 0 at the end, -1 on error. */
static int cine_av_reader_next(cine_av_reader_t* rd, uint8_t* buf,
                               uint32_t cap, uint32_t* out_size)
{
    if (!rd || !rd->fd || !buf || !out_size)
        return -1;

    while (rd->pos + 8 <= rd->file_size)
    {
        uint8_t hdr[8];

        if (FIO_SeekSkipFile(rd->fd, rd->pos, SEEK_SET) < 0)
            return -1;
        if (!cine_read_exact(rd->fd, hdr, 8))
            return -1;

        uint32_t sz = cine_le32(hdr + 4);
        if (sz > CINE_MAX_JPEG_BYTES)
            return -1;

        int is_video = hdr[0] >= '0' && hdr[0] <= '9' &&
                       hdr[1] >= '0' && hdr[1] <= '9' &&
                       hdr[2] == 'd' &&
                       (hdr[3] == 'c' || hdr[3] == 'b');

        if (is_video)
        {
            if (sz == 0 || sz > cap)
                return -1;

            if (FIO_SeekSkipFile(rd->fd, rd->pos + 8, SEEK_SET) < 0)
                return -1;
            if (!cine_read_exact(rd->fd, buf, sz))
                return -1;

            *out_size = sz;
            rd->pos += 8 + sz + (sz & 1);
            return 1;
        }

        if (memcmp(hdr, "idx1", 4) == 0 ||
            memcmp(hdr, "RIFF", 4) == 0)
            return 0;

        rd->pos += 8 + sz + (sz & 1);
    }

    return 0;
}

/* Advance past one video frame without reading its JPEG data. */
static int cine_av_reader_skip(cine_av_reader_t* rd)
{
    if (!rd || !rd->fd)
        return -1;

    while (rd->pos + 8 <= rd->file_size)
    {
        uint8_t hdr[8];

        if (FIO_SeekSkipFile(rd->fd, rd->pos, SEEK_SET) < 0)
            return -1;
        if (!cine_read_exact(rd->fd, hdr, 8))
            return -1;

        uint32_t sz = cine_le32(hdr + 4);
        if (sz > CINE_MAX_JPEG_BYTES)
            return -1;

        int is_video = hdr[0] >= '0' && hdr[0] <= '9' &&
                       hdr[1] >= '0' && hdr[1] <= '9' &&
                       hdr[2] == 'd' &&
                       (hdr[3] == 'c' || hdr[3] == 'b');

        if (is_video)
        {
            if (sz == 0)
                return -1;
            rd->pos += 8 + sz + (sz & 1);
            return 1;
        }

        if (memcmp(hdr, "idx1", 4) == 0 ||
            memcmp(hdr, "RIFF", 4) == 0)
            return 0;

        rd->pos += 8 + sz + (sz & 1);
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* region and compositing                                                    */
/* ------------------------------------------------------------------------- */

static void cine_region_rect(int pos, int size, int w, int h, cine_rect_t* r)
{
    int div = (size == CINE_SIZE_QUARTER) ? 4
            : (size == CINE_SIZE_EIGHTH) ? 8 : 2;
    int rw = w / div;
    int rh = h / div;

    if (size == CINE_SIZE_56)
    {
        rw = w - (w / 6);
        rh = h - (h / 6);
    }
    else if (size == CINE_SIZE_34)
    {
        rw = w - (w / 4);
        rh = h - (h / 4);
    }

    rw &= ~3;
    if (rw < 4) rw = 4;
    if (rw > w) rw = w;
    if (rh < 1) rh = 1;
    if (rh > h) rh = h;

    switch (pos)
    {
        case CINE_POS_TOP:
            r->x = 0;
            r->y = 0;
            r->w = w;
            r->h = rh;
            break;
        case CINE_POS_LEFT:
            r->x = 0;
            r->y = 0;
            r->w = rw;
            r->h = h;
            break;
        case CINE_POS_RIGHT:
            r->x = w - rw;
            r->y = 0;
            r->w = rw;
            r->h = h;
            break;
        case CINE_POS_CENTRE:
            r->x = (w - rw) / 2;
            r->x &= ~3;
            r->y = (h - rh) / 2;
            r->w = rw;
            r->h = rh;
            break;
        case CINE_POS_BOTTOM:
        default:
            r->x = 0;
            r->y = h - rh;
            r->w = w;
            r->h = rh;
            break;
    }
}

static inline int cine_alpha_at(int x, int y, const cine_rect_t* r,
                                int feather)
{
    if (x >= r->x && x < r->x + r->w &&
        y >= r->y && y < r->y + r->h)
        return 255;

    if (feather <= 0)
        return 0;

    int dx = 0;
    int dy = 0;

    if (x < r->x)
        dx = r->x - x;
    else if (x >= r->x + r->w)
        dx = x - (r->x + r->w - 1);

    if (y < r->y)
        dy = r->y - y;
    else if (y >= r->y + r->h)
        dy = y - (r->y + r->h - 1);

    int d = dx > dy ? dx : dy;
    if (d >= feather)
        return 0;

    return 255 - (d * 255) / feather;
}

static inline int cine_blend(int a, int cur, int bg)
{
    if (a <= 0)
        return bg;
    if (a >= 255)
        return cur;
    return (cur * a + bg * (255 - a) + 127) / 255;
}

static int cine_composite(const uint8_t* bg, uint8_t* cur,
                          int w, int h, const cine_rect_t* r, int feather)
{
    uint32_t stride = yuv12_stride(w);

    for (int y = 0; y < h; y++)
    {
        if ((y & 0xFF) == 0)
        {
            if (cine_shutdown || cine_cancel)
                return -1;
            if (y)
                msleep(1);
        }

        uint8_t* crow = cur + (uint32_t)y * stride;
        const uint8_t* brow = bg + (uint32_t)y * stride;

        for (int x = 0; x < w; x += 4)
        {
            int a0 = cine_alpha_at(x,     y, r, feather);
            int a1 = cine_alpha_at(x + 1, y, r, feather);
            int a2 = cine_alpha_at(x + 2, y, r, feather);
            int a3 = cine_alpha_at(x + 3, y, r, feather);

            uint8_t* c = crow + (uint32_t)(x / 4) * 6;
            const uint8_t* b = brow + (uint32_t)(x / 4) * 6;

            if (!a0 && !a1 && !a2 && !a3)
            {
                memcpy(c, b, 6);
                continue;
            }

            if (a0 == 255 && a1 == 255 && a2 == 255 && a3 == 255)
                continue;

            int ag = (a0 + a1 + a2 + a3 + 2) >> 2;

            c[0] = (uint8_t)(int8_t)cine_blend(ag, (int8_t)c[0], (int8_t)b[0]);
            c[1] = (uint8_t)cine_blend(a0, c[1], b[1]);
            c[2] = (uint8_t)(int8_t)cine_blend(ag, (int8_t)c[2], (int8_t)b[2]);
            c[3] = (uint8_t)cine_blend(a1, c[3], b[3]);
            c[4] = (uint8_t)cine_blend(a2, c[4], b[4]);
            c[5] = (uint8_t)cine_blend(a3, c[5], b[5]);
        }
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* hardware JPEG encode                                                      */
/* ------------------------------------------------------------------------- */

static int cine_encode_yuv_retry(const uint8_t* yuv, int w, int h,
                                 uint8_t* jpg, uint32_t cap,
                                 uint32_t* out_size)
{
#ifdef FEATURE_ROM_JPEG_ENCODER
    int r = JPEG_ROM_EUNSAFE;

    for (int i = 0; i < 30; i++)
    {
        if (cine_shutdown || cine_cancel)
            return JPEG_ROM_EUNSAFE;

        r = jpeg_rom_encode_yuv(yuv, w, h, jpg, cap, out_size);

        if (r != JPEG_ROM_EUNSAFE && r != JPEG_ROM_EBUSY)
            break;

        msleep(100);
    }

    return r;
#else
    (void)yuv;
    (void)w;
    (void)h;
    (void)jpg;
    (void)cap;
    (void)out_size;
    return -1;
#endif
}

/* ------------------------------------------------------------------------- */
/* worker                                                                    */
/* ------------------------------------------------------------------------- */

static void cine_job_error(const char* fmt, ...)
{
    char body[56];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    cine_set_status("%s", body);
    cine_logf("%s", cine_status);
    cine_state = CINE_STATE_ERROR;
    cine_status_hold(0);
}

/* ------------------------------------------------------------------------- */
/* tween helpers                                                             */
/* ------------------------------------------------------------------------- */

static uint32_t cine_band_stride(const cine_rect_t* r)
{
    return (uint32_t)((r->w / 4) * 6);
}

static void cine_band_copy(uint8_t* dst, const uint8_t* frame,
                           uint32_t frame_stride, const cine_rect_t* r)
{
    uint32_t bs = cine_band_stride(r);
    for (int y = 0; y < r->h; y++)
    {
        memcpy(dst + (uint32_t)y * bs,
               frame + (uint32_t)(r->y + y) * frame_stride +
                       (uint32_t)(r->x / 4) * 6,
               bs);
    }
}

static void cine_band_paste(uint8_t* frame, const uint8_t* band,
                            uint32_t frame_stride, const cine_rect_t* r)
{
    uint32_t bs = cine_band_stride(r);
    for (int y = 0; y < r->h; y++)
    {
        memcpy(frame + (uint32_t)(r->y + y) * frame_stride +
                       (uint32_t)(r->x / 4) * 6,
               band + (uint32_t)y * bs, bs);
    }
}

static void cine_band_blend_into(uint8_t* frame, const uint8_t* a,
                                 const uint8_t* b, uint32_t frame_stride,
                                 const cine_rect_t* r, int alpha)
{
    uint32_t bs = cine_band_stride(r);
    for (int y = 0; y < r->h; y++)
    {
        uint8_t* d = frame + (uint32_t)(r->y + y) * frame_stride +
                     (uint32_t)(r->x / 4) * 6;
        const uint8_t* pa = a + (uint32_t)y * bs;
        const uint8_t* pb = b + (uint32_t)y * bs;

        for (uint32_t x = 0; x < bs; x += 6)
        {
            d[x + 0] = (uint8_t)(int8_t)cine_blend(
                alpha, (int8_t)pa[x + 0], (int8_t)pb[x + 0]);
            d[x + 1] = (uint8_t)cine_blend(alpha, pa[x + 1], pb[x + 1]);
            d[x + 2] = (uint8_t)(int8_t)cine_blend(
                alpha, (int8_t)pa[x + 2], (int8_t)pb[x + 2]);
            d[x + 3] = (uint8_t)cine_blend(alpha, pa[x + 3], pb[x + 3]);
            d[x + 4] = (uint8_t)cine_blend(alpha, pa[x + 4], pb[x + 4]);
            d[x + 5] = (uint8_t)cine_blend(alpha, pa[x + 5], pb[x + 5]);
        }
    }
}

static int cine_write_frame(cine_avi_t* avi, const uint8_t* yuv,
                            int w, int h, uint8_t* jpg, uint32_t* out_size)
{
    int r = cine_encode_yuv_retry(yuv, w, h, jpg, CINE_JPEG_CAP, out_size);
    if (r != 0)
        return r;

    if (cine_avi_append_mem(avi, jpg, *out_size) != 0)
        return -100;

    return 0;
}

static void cine_run_folder_job(void)
{
    cine_state = CINE_STATE_RUNNING;
    cine_progress_current = 0;
    cine_progress_total = 0;
    cine_log_reset();

    if (cine_encoder_stuck)
    {
        cine_job_error("encoder timeout: reboot");
        return;
    }

    cine_set_status("starting...");

    int fi = cine_folder_index;
    if (fi < 0 || fi >= cine_folder_count)
    {
        cine_job_error("no folder selected");
        return;
    }

    cine_folder_t folder = cine_folders[fi];
    int pos_cfg = cine_pos;
    int size_cfg = cine_size;
    int feather_cfg = cine_feather_index;
    int frames_cfg = cine_frames_index;
    int fps_cfg = cine_fps_index;

    char prefix[CINE_MAX_PREFIX];
    snprintf(prefix, sizeof(prefix), "%s", folder.prefix);

    cine_set_status("scanning folder");
    cine_logf("scanning selected folder %s prefix=%s", folder.path, prefix);

    int nn = cine_collect_jpegs(folder.path, prefix, cine_frame_nums,
                                CINE_MAX_FRAME_LIST, prefix, sizeof(prefix));
    if (nn < 2)
    {
        cine_job_error("need 2+ JPEGs");
        cine_logf("folder %s has %d JPEGs", folder.path, nn);
        return;
    }

    cine_logf("folder %s prefix=%s jpegs=%d", folder.path, prefix, nn);

    int want = cine_frames_value(frames_cfg);
    int length_sec = cine_length_seconds(cine_length_index);
    int fps = cine_fps_value(fps_cfg);
    int tween = cine_tween_count;

    if (tween < 0)
        tween = 0;
    if (tween > 3)
        tween = 3;

    int run_start = 0;
    int run_end = 0;
    uint32_t last_w = 0;
    uint32_t last_h = 0;

    if (cine_start_frame > 0)
    {
        int start_pos = -1;
        for (int i = 0; i < nn; i++)
        {
            if (cine_frame_nums[i] == cine_start_frame)
            {
                start_pos = i;
                break;
            }
        }

        if (start_pos < 0)
        {
            cine_job_error("start file %04d not found", cine_start_frame);
            return;
        }

        char dim_path[CINE_MAX_PATH];
        uint32_t dw = 0;
        uint32_t dh = 0;
        cine_make_path(folder.path, prefix, cine_frame_nums[start_pos],
                       dim_path, sizeof(dim_path));
        if (!cine_read_jpeg_dims(dim_path, &dw, &dh))
        {
            cine_job_error("cannot read start file");
            return;
        }
        if (!cine_is_s_size(dw, dh))
        {
            cine_job_error("start %04d is %dx%d; use S",
                           cine_frame_nums[start_pos], (int)dw, (int)dh);
            return;
        }

        run_start = start_pos;
        run_end = start_pos + 1;
        while (run_end < nn)
        {
            cine_make_path(folder.path, prefix, cine_frame_nums[run_end],
                           dim_path, sizeof(dim_path));
            uint32_t jw = 0;
            uint32_t jh = 0;
            if (!cine_read_jpeg_dims(dim_path, &jw, &jh) ||
                !cine_is_s_size(jw, jh))
                break;
            run_end++;
        }

        if ((run_end - run_start) < 2)
        {
            cine_job_error("need 2+ S frames from start");
            return;
        }

        cine_logf("start file %04d -> run %04d..%04d",
                  cine_frame_nums[start_pos],
                  cine_frame_nums[run_start],
                  cine_frame_nums[run_end - 1]);
    }
    else
    {
        /* Pick the newest contiguous run of S-size frames.  A folder can
         * contain an older L/M sequence followed by the intended S run. */
        int scan_start = (nn > (CINE_MAX_OUTPUT_FRAMES + 32))
                       ? nn - (CINE_MAX_OUTPUT_FRAMES + 32) : 0;

        cine_set_status("checking sizes");
        cine_logf("checking S-size runs from frame %04d",
                  cine_frame_nums[scan_start]);

        for (int i = scan_start; i < nn; )
        {
            char dim_path[CINE_MAX_PATH];
            uint32_t dw = 0;
            uint32_t dh = 0;

            cine_make_path(folder.path, prefix, cine_frame_nums[i],
                           dim_path, sizeof(dim_path));
            if (!cine_read_jpeg_dims(dim_path, &dw, &dh))
            {
                i++;
                continue;
            }

            last_w = dw;
            last_h = dh;

            if (!cine_is_s_size(dw, dh))
            {
                cine_logf("skip %04d %dx%d", cine_frame_nums[i],
                          (int)dw, (int)dh);
                i++;
                continue;
            }

            int j = i + 1;
            while (j < nn)
            {
                cine_make_path(folder.path, prefix, cine_frame_nums[j],
                               dim_path, sizeof(dim_path));
                uint32_t jw = 0;
                uint32_t jh = 0;
                if (!cine_read_jpeg_dims(dim_path, &jw, &jh) ||
                    !cine_is_s_size(jw, jh))
                    break;
                j++;
            }

            if ((j - i) >= 2)
            {
                run_start = i;
                run_end = j;
            }

            i = j;
        }

        if (run_end <= run_start)
        {
            if (last_w && last_h)
                cine_job_error("S size only (%dx%d); use S",
                               (int)last_w, (int)last_h);
            else
                cine_job_error("no S-size frames");
            return;
        }
    }

    int available = run_end - run_start;
    int count;

    if (length_sec > 0)
    {
        int target = fps * length_sec;
        if (target < 2)
            target = 2;
        if (target > CINE_MAX_OUTPUT_FRAMES)
            target = CINE_MAX_OUTPUT_FRAMES;

        int target_src = (target + tween) / (tween + 1);
        if (target_src * (tween + 1) - tween < target)
            target_src++;
        if (target_src < 2)
            target_src = 2;

        count = target_src;
        if (count > available)
            count = available;

        cine_logf("length=%ds fps=%d target=%d source=%d available=%d",
                  length_sec, fps, target, target_src, available);
    }
    else
    {
        count = (want > 0 && want < available) ? want : available;
        if (count > CINE_MAX_OUTPUT_FRAMES)
            count = CINE_MAX_OUTPUT_FRAMES;
    }

    if (count < 2)
    {
        cine_job_error("need 2+ S frames");
        return;
    }

    if (tween > 0)
    {
        int max_src_frames = CINE_MAX_OUTPUT_FRAMES / (tween + 1);
        if (max_src_frames < 2)
            max_src_frames = 2;
        if (count > max_src_frames)
        {
            cine_logf("tween %d caps source frames at %d",
                      tween, max_src_frames);
            count = max_src_frames;
        }
    }

    int first_idx = (cine_start_frame > 0) ? run_start : (run_end - count);
    int bg_idx = first_idx;

    if (cine_background_frame > 0)
    {
        int found = -1;
        for (int i = 0; i < nn; i++)
        {
            if (cine_frame_nums[i] == cine_background_frame)
            {
                found = i;
                break;
            }
        }

        if (found < 0)
        {
            cine_job_error("background file %04d not found",
                           cine_background_frame);
            return;
        }

        bg_idx = found;
    }

    cine_logf("start frame %04d background frame %04d",
              cine_frame_nums[first_idx], cine_frame_nums[bg_idx]);
    cine_logf("using frames %04d..%04d (%d of %d) tween=%d",
              cine_frame_nums[first_idx], cine_frame_nums[first_idx + count - 1],
              count, available, tween);

    cine_progress_total = count;

    uint32_t max_src = 0;
    char path[CINE_MAX_PATH];

    for (int i = 0; i < count; i++)
    {
        cine_make_path(folder.path, prefix, cine_frame_nums[first_idx + i],
                       path, sizeof(path));
        if (!path[0])
        {
            cine_job_error("path too long");
            return;
        }

        uint32_t sz = 0;
        if (FIO_GetFileSize(path, &sz) != 0 || sz == 0 ||
            sz > CINE_MAX_JPEG_BYTES)
        {
            cine_job_error("cannot read frame %d", i + 1);
            return;
        }

        if (sz > max_src)
            max_src = sz;
    }

    if (bg_idx != first_idx)
    {
        cine_make_path(folder.path, prefix, cine_frame_nums[bg_idx],
                       path, sizeof(path));
        uint32_t sz = 0;
        if (!path[0] ||
            FIO_GetFileSize(path, &sz) != 0 || sz == 0 ||
            sz > CINE_MAX_JPEG_BYTES)
        {
            cine_job_error("cannot read background frame");
            return;
        }
        if (sz > max_src)
            max_src = sz;
    }

    uint8_t* src_raw = fio_malloc(max_src + 1024 + 32);
    uint8_t* src = src_raw
                 ? (uint8_t *)(((uintptr_t)src_raw + 31u) & ~(uintptr_t)31u)
                 : 0;
    uint8_t* bg = 0;
    uint8_t* cur = 0;
    uint8_t* jpg = 0;
    uint8_t* prev_band = 0;
    uint8_t* next_band = 0;
    cine_avi_t* avi = 0;
    uint32_t yuv_bytes = 0;
    char out_path[CINE_MAX_PATH] = "";
    int error = 0;
    int aborted = 0;
    int hw = 0;

    if (!src)
    {
        cine_job_error("out of memory (source)");
        return;
    }

    {
        int sr = cine_select_decoder(&hw);
        if (sr != 0)
        {
            cine_job_error("decoder busy; reboot");
            fio_free(src_raw);
            return;
        }
    }

#ifdef FEATURE_ROM_JPEG_DECODER
    jpeg_rom_image_t bg_img;
    jpeg_rom_image_t frame_img;
    memset(&bg_img, 0, sizeof(bg_img));
    memset(&frame_img, 0, sizeof(frame_img));
#endif

    cine_logf("source buffer=%d bytes frames=%d", (int)max_src, count);

    cine_make_path(folder.path, prefix, cine_frame_nums[first_idx],
                   path, sizeof(path));

    cine_set_status("reading start frame");
    cine_logf("reading start frame %s", path);

    uint32_t first_size = 0;
    if (!cine_read_file_into(path, src, max_src, &first_size))
    {
        cine_job_error("cannot read start frame");
        goto cleanup;
    }

    uint32_t w = 0;
    uint32_t h = 0;
    if (!cine_parse_jpeg_dims(src, first_size, &w, &h))
    {
        cine_job_error("cannot parse start JPEG");
        goto cleanup;
    }

    cine_logf("start dimensions %dx%d", (int)w, (int)h);

    if ((w & 3) || w > CINE_MAX_W || h > CINE_MAX_H ||
        w * h > CINE_MAX_PIXELS)
    {
        cine_job_error("S size only (%dx%d); use S",
                       (int)w, (int)h);
        CINE_TRACE("unsupported size %dx%d", (int)w, (int)h);
        goto cleanup;
    }

    uint32_t bg_size = first_size;

    if (bg_idx != first_idx)
    {
        cine_make_path(folder.path, prefix, cine_frame_nums[bg_idx],
                       path, sizeof(path));
        cine_set_status("reading background");
        cine_logf("reading background %s", path);

        if (!cine_read_file_into(path, src, max_src, &bg_size))
        {
            cine_job_error("cannot read background frame");
            goto cleanup;
        }

        uint32_t bw = 0;
        uint32_t bh = 0;
        if (!cine_parse_jpeg_dims(src, bg_size, &bw, &bh))
        {
            cine_job_error("cannot parse background JPEG");
            goto cleanup;
        }

        if (bw != w || bh != h)
        {
            cine_job_error("background %dx%d != start %dx%d",
                           (int)bw, (int)bh, (int)w, (int)h);
            goto cleanup;
        }

        cine_logf("background dimensions %dx%d", (int)bw, (int)bh);
    }
    else
    {
        cine_logf("background = start frame %s", path);
    }

    if (hw)
    {
#ifdef FEATURE_ROM_JPEG_DECODER
        cine_set_status("decoding background");
        cine_logf("decoding background (hw scale=%d cap=%d)",
                  cine_hw_scale, cine_hw_max_kb);

        int dr = cine_decode_jpeg_hw(src, bg_size, cine_hw_scale,
                                     cine_hw_max_kb, &bg_img);
        if (dr != 0)
        {
            if (cine_cancel || cine_shutdown)
            {
                cine_set_status("cancelled");
                cine_logf("%s", cine_status);
                cine_state = CINE_STATE_DONE;
                cine_status_hold(0);
                goto cleanup;
            }
            cine_job_error("%s", cine_hw_error_text(dr));
            goto cleanup;
        }

        if (bg_idx != first_idx &&
            ((uint32_t)bg_img.w != w || (uint32_t)bg_img.h != h))
        {
            cine_job_error("background hw %dx%d != start %dx%d",
                           bg_img.w, bg_img.h, (int)w, (int)h);
            goto cleanup;
        }

        w = (uint32_t)bg_img.w;
        h = (uint32_t)bg_img.h;
        if ((w & 3) || w > CINE_MAX_W || h > CINE_MAX_H ||
            w * h > CINE_MAX_PIXELS)
        {
            cine_job_error("hw size %dx%d unsupported", (int)w, (int)h);
            goto cleanup;
        }

        yuv_bytes = yuv12_bytes(w, h);
        if (bg_img.bytes < yuv_bytes)
        {
            cine_job_error("hw background size mismatch");
            goto cleanup;
        }

        bg = yuv12_alloc(yuv_bytes);
        if (!bg)
        {
            cine_job_error("out of memory (background)");
            goto cleanup;
        }

        /* Keep the frozen frame in a stable buffer.  The ROM decoder may
         * reuse its output allocation for the next decoded frame. */
        memcpy(bg, bg_img.yuv, yuv_bytes);
        jpeg_rom_decode_free(&bg_img);

        jpg = yuv12_alloc(CINE_JPEG_CAP);
        if (!jpg)
        {
            cine_job_error("out of memory (frames)");
            goto cleanup;
        }

        cine_logf("background decoded (hw) %dx%d", (int)w, (int)h);
#else
        cine_job_error("HW JPEG needs native build");
        goto cleanup;
#endif
    }
    else
    {
        yuv_bytes = yuv12_bytes(w, h);
        cine_set_status("allocating buffers");
        cine_logf("allocating buffers yuv=%d jpeg=%d", (int)yuv_bytes, (int)CINE_JPEG_CAP);

        bg = yuv12_alloc(yuv_bytes);
        cur = yuv12_alloc(yuv_bytes);
        jpg = yuv12_alloc(CINE_JPEG_CAP);

        if (!bg || !cur || !jpg)
        {
            cine_job_error("out of memory (frames)");
            goto cleanup;
        }

        cine_logf("buffers allocated");

        cine_set_status("decoding background");
        cine_logf("decoding background");

        if (cine_decode_jpeg(src, bg_size, bg, w, h) != 0)
        {
            if (cine_cancel || cine_shutdown)
            {
                cine_set_status("cancelled");
                cine_logf("%s", cine_status);
                cine_state = CINE_STATE_DONE;
                cine_status_hold(0);
                goto cleanup;
            }
            cine_job_error("cannot decode background");
            goto cleanup;
        }

        cine_logf("background decoded");
    }

    cine_output_path(folder.path, cine_frame_nums[first_idx],
                     out_path, sizeof(out_path));
    if (!out_path[0])
    {
        cine_job_error("cannot choose output name");
        goto cleanup;
    }

    cine_set_status("creating AVI");
    cine_logf("creating AVI %s", out_path);

    avi = cine_avi_create(out_path, fps, w, h);
    if (!avi)
    {
        cine_job_error("cannot create AVI");
        goto cleanup;
    }

    cine_logf("AVI created");

    cine_rect_t rect;
    cine_region_rect(pos_cfg, size_cfg, (int)w, (int)h, &rect);
    int feather = cine_feather_pixels(feather_cfg);

    if (tween > 0)
    {
        uint32_t band_bytes = cine_band_stride(&rect) * (uint32_t)rect.h;
        cine_logf("allocating tween bands bytes=%d", (int)band_bytes);
        prev_band = yuv12_alloc(band_bytes);
        next_band = yuv12_alloc(band_bytes);
        if (!prev_band || !next_band)
        {
            cine_job_error("out of memory (tween)");
            goto cleanup;
        }
    }

    CINE_TRACE("job %s frames=%d fps=%d %dx%d region=%d,%d %dx%d feather=%d tween=%d",
               out_path, count, fps, (int)w, (int)h,
               rect.x, rect.y, rect.w, rect.h, feather, tween);
    cine_logf("job %s frames=%d fps=%d %dx%d region=%d,%d %dx%d feather=%d tween=%d",
              out_path, count, fps, (int)w, (int)h,
              rect.x, rect.y, rect.w, rect.h, feather, tween);

    for (int i = 0; i < count; i++)
    {
        if (cine_shutdown || cine_cancel)
        {
            aborted = 1;
            break;
        }

        if (!cine_wait_menu_closed())
        {
            aborted = 1;
            break;
        }

        uint32_t frame_t0 = get_ms_clock_value();

        cine_set_status("decode %d/%d", i + 1, count);

        if (i == 0 && bg_idx == first_idx)
        {
            if (hw)
                cur = bg;
            else
                memcpy(cur, bg, yuv_bytes);
        }
        else
        {
            uint32_t sz = 0;
            int frame_idx = (i == 0) ? first_idx : (first_idx + i);
            cine_make_path(folder.path, prefix, cine_frame_nums[frame_idx],
                           path, sizeof(path));
            if (!cine_read_file_into(path, src, max_src, &sz))
            {
                if (cine_cancel || cine_shutdown)
                {
                    aborted = 1;
                    break;
                }
                CINE_TRACE("cannot read frame %d", i + 1);
                cine_job_error("cannot read frame %d", i + 1);
                error = 1;
                break;
            }

            if (hw)
            {
#ifdef FEATURE_ROM_JPEG_DECODER
                if (cine_decode_jpeg_hw(src, sz, cine_hw_scale,
                                        cine_hw_max_kb, &frame_img) != 0)
                {
                    if (cine_cancel || cine_shutdown)
                    {
                        aborted = 1;
                        break;
                    }
                    CINE_TRACE("cannot decode frame %d", i + 1);
                    cine_job_error("hw cannot decode frame %d", i + 1);
                    error = 1;
                    break;
                }

                if (frame_img.w != (int)w || frame_img.h != (int)h)
                {
                    jpeg_rom_decode_free(&frame_img);
                    cine_job_error("frame size changed at %d", i + 1);
                    error = 1;
                    break;
                }

                cur = frame_img.yuv;
#endif
            }
            else if (cine_decode_jpeg(src, sz, cur, w, h) != 0)
            {
                if (cine_cancel || cine_shutdown)
                {
                    aborted = 1;
                    break;
                }
                CINE_TRACE("cannot decode frame %d", i + 1);
                cine_job_error("cannot decode frame %d", i + 1);
                error = 1;
                break;
            }
        }

        if (bg != cur &&
            cine_composite(bg, cur, (int)w, (int)h, &rect, feather) != 0)
        {
            aborted = 1;
            break;
        }

        uint32_t jpg_size = 0;
        int wr = 0;

        if (tween > 0 && i > 0)
        {
            uint32_t stride = yuv12_stride(w);

            cine_band_copy(next_band, cur, stride, &rect);

            for (int t = 1; t <= tween; t++)
            {
                int alpha = (t * 256) / (tween + 1);
                cine_band_blend_into(cur, prev_band, next_band,
                                     stride, &rect, alpha);
                cine_set_status("tween %d/%d", t, tween);
                wr = cine_write_frame(avi, cur, (int)w, (int)h,
                                      jpg, &jpg_size);
                if (wr != 0)
                    break;
            }

            if (wr != 0)
            {
                if (cine_cancel || cine_shutdown)
                {
                    aborted = 1;
                    break;
                }
                if (wr == JPEG_ROM_ETIMEOUT)
                {
                    cine_encoder_stuck = 1;
                    cine_job_error("encoder timeout: reboot");
                }
                else if (wr == -100)
                {
                    cine_job_error("AVI write failed at %d", i + 1);
                }
                else
                {
                    cine_job_error("encode failed at %d", i + 1);
                }
                error = 1;
                break;
            }

            cine_band_paste(cur, next_band, stride, &rect);

            cine_set_status("encode %d/%d", i + 1, count);
            wr = cine_write_frame(avi, cur, (int)w, (int)h,
                                  jpg, &jpg_size);
            if (wr != 0)
            {
                if (cine_cancel || cine_shutdown)
                {
                    aborted = 1;
                    break;
                }
                if (wr == JPEG_ROM_ETIMEOUT)
                {
                    cine_encoder_stuck = 1;
                    cine_job_error("encoder timeout: reboot");
                }
                else if (wr == -100)
                {
                    cine_job_error("AVI write failed at %d", i + 1);
                }
                else
                {
                    cine_job_error("encode failed at %d", i + 1);
                }
                error = 1;
                break;
            }

            uint8_t* tmp = prev_band;
            prev_band = next_band;
            next_band = tmp;
        }
        else
        {
            cine_set_status("encode %d/%d", i + 1, count);
            wr = cine_write_frame(avi, cur, (int)w, (int)h,
                                  jpg, &jpg_size);
            if (wr != 0)
            {
                if (cine_cancel || cine_shutdown)
                {
                    aborted = 1;
                    break;
                }
                if (wr == JPEG_ROM_ETIMEOUT)
                {
                    cine_encoder_stuck = 1;
                    cine_job_error("encoder timeout: reboot");
                }
                else if (wr == -100)
                {
                    cine_job_error("AVI write failed at %d", i + 1);
                }
                else
                {
                    cine_job_error("encode failed at %d", i + 1);
                }
                error = 1;
                break;
            }

            if (tween > 0 && i == 0)
                cine_band_copy(prev_band, cur, yuv12_stride(w), &rect);
        }

        uint32_t frame_dt = get_ms_clock_value() - frame_t0;

#ifdef FEATURE_ROM_JPEG_DECODER
        if (hw && (i > 0 || bg_idx != first_idx))
        {
            jpeg_rom_decode_free(&frame_img);
            cur = 0;
        }
#endif

        cine_progress_current = i + 1;
        cine_set_status("frame %d/%d", i + 1, count);
        CINE_TRACE("frame %d/%d fn=%04d jpeg=%d dt=%dms",
                   i + 1, count, cine_frame_nums[first_idx + i], (int)jpg_size, (int)frame_dt);
        cine_logf("frame %d/%d fn=%04d jpeg=%d dt=%dms",
                  i + 1, count, cine_frame_nums[first_idx + i], (int)jpg_size, (int)frame_dt);
    }

    {
        uint32_t frames = cine_avi_frames(avi);
        int ok = cine_avi_finish(avi);
        avi = 0;

        if (frames == 0)
        {
            CINE_TRACE("removing empty AVI %s", out_path);
            FIO_RemoveFile(out_path);
        }

        if (!ok)
            error = 1;

        if (aborted)
        {
            cine_set_status("cancelled: %d frames", frames);
            cine_state = CINE_STATE_DONE;
        }
        else if (error)
        {
            if (cine_encoder_stuck)
                cine_set_status("encoder timeout: reboot");
            else
                cine_set_status("error after %d frames", frames);
            cine_state = CINE_STATE_ERROR;
        }
        else
        {
            cine_set_status("done: %d frames", frames);
            cine_progress_current = frames;
            cine_state = CINE_STATE_DONE;
        }

        statusbar_message(cine_status,
                          (cine_state == CINE_STATE_ERROR) ? 10000 : 5000);
        cine_status_hold(0);

        CINE_TRACE("job finished frames=%d status=%s", frames, cine_status);
        cine_logf("job finished frames=%d status=%s", frames, cine_status);
    }

cleanup:
    if (avi)
    {
        uint32_t f = cine_avi_frames(avi);
        cine_avi_finish(avi);
        if (f == 0 && out_path[0])
            FIO_RemoveFile(out_path);
    }
    if (next_band)
        yuv12_free(next_band);
    if (prev_band)
        yuv12_free(prev_band);
    if (jpg)
        yuv12_free(jpg);
    if (bg)
        yuv12_free(bg);
    if (!hw && cur)
        yuv12_free(cur);
#ifdef FEATURE_ROM_JPEG_DECODER
    jpeg_rom_decode_free(&frame_img);
    jpeg_rom_decode_free(&bg_img);
#endif
    if (src_raw)
        fio_free(src_raw);
}

/* ------------------------------------------------------------------------- */
/* AVI source worker                                                         */
/* ------------------------------------------------------------------------- */

static void cine_run_avi_job(void)
{
    cine_state = CINE_STATE_RUNNING;
    cine_progress_current = 0;
    cine_progress_total = 0;
    cine_log_reset();

    if (cine_encoder_stuck)
    {
        cine_job_error("encoder timeout: reboot");
        return;
    }

    cine_set_status("starting AVI...");

    if (cine_tween_count > 0)
        cine_logf("tween ignored for AVI source");

    int ai = cine_avi_index;
    if (ai < 0 || ai >= cine_avi_file_count)
    {
        cine_job_error("no AVI selected");
        return;
    }

    const char* source_path = cine_avi_files[ai].path;
    cine_logf("AVI source %s", source_path);

    cine_av_reader_t rd;
    if (!cine_av_reader_open(source_path, &rd))
    {
        cine_job_error("cannot open AVI");
        return;
    }

    uint8_t* src_raw = fio_malloc(CINE_AVI_FRAME_CAP + 1024 + 32);
    uint8_t* src = src_raw
                 ? (uint8_t *)(((uintptr_t)src_raw + 31u) & ~(uintptr_t)31u)
                 : 0;
    uint8_t* bg = 0;
    uint8_t* cur = 0;
    uint8_t* jpg = 0;
    cine_avi_t* avi = 0;
    uint32_t yuv_bytes = 0;
    char out_path[CINE_MAX_PATH] = "";
    int error = 0;
    int aborted = 0;
    int hw = 0;

    if (!src)
    {
        cine_job_error("out of memory (source)");
        cine_av_reader_close(&rd);
        return;
    }

    {
        int sr = cine_select_decoder(&hw);
        if (sr != 0)
        {
            cine_job_error("decoder busy; reboot");
            fio_free(src_raw);
            cine_av_reader_close(&rd);
            return;
        }
    }

#ifdef FEATURE_ROM_JPEG_DECODER
    jpeg_rom_image_t bg_img;
    jpeg_rom_image_t frame_img;
    memset(&bg_img, 0, sizeof(bg_img));
    memset(&frame_img, 0, sizeof(frame_img));
#endif

    int fps = rd.fps > 0 ? rd.fps : cine_fps_value(cine_fps_index);
    int start_frame = cine_start_frame;
    if (start_frame <= 0)
        start_frame = 1;

    int bg_frame = cine_background_frame;
    if (bg_frame <= 0)
        bg_frame = start_frame;

    cine_logf("AVI start frame %d background frame %d",
              start_frame, bg_frame);

    if (bg_frame > 1)
    {
        cine_set_status("skipping to background");
        for (int s = 1; s < bg_frame; s++)
        {
            int sr = cine_av_reader_skip(&rd);
            if (sr <= 0)
            {
                cine_job_error("background frame %d beyond end", bg_frame);
                goto avi_cleanup;
            }
        }
    }

    uint32_t first_size = 0;
    int fr = cine_av_reader_next(&rd, src, CINE_AVI_FRAME_CAP, &first_size);
    if (fr <= 0)
    {
        cine_job_error("no video frames");
        goto avi_cleanup;
    }

    uint32_t w = 0;
    uint32_t h = 0;
    if (!cine_parse_jpeg_dims(src, first_size, &w, &h))
    {
        cine_job_error("cannot parse AVI frame");
        goto avi_cleanup;
    }

    if ((w & 3) || w > CINE_MAX_W || h > CINE_MAX_H ||
        w * h > CINE_MAX_PIXELS)
    {
        cine_job_error("frame too large %dx%d", (int)w, (int)h);
        goto avi_cleanup;
    }

    cine_logf("AVI dimensions %dx%d fps=%d",
              (int)w, (int)h, rd.fps ? rd.fps : cine_fps_value(cine_fps_index));

    if (hw)
    {
#ifdef FEATURE_ROM_JPEG_DECODER
        cine_set_status("decoding background");
        cine_logf("decoding background (hw scale=%d cap=%d)",
                  cine_hw_scale, cine_hw_max_kb);

        int dr = cine_decode_jpeg_hw(src, first_size, cine_hw_scale,
                                     cine_hw_max_kb, &bg_img);
        if (dr != 0)
        {
            if (cine_cancel || cine_shutdown)
            {
                cine_set_status("cancelled");
                cine_logf("%s", cine_status);
                cine_state = CINE_STATE_DONE;
                cine_status_hold(0);
                goto avi_cleanup;
            }
            cine_job_error("%s", cine_hw_error_text(dr));
            goto avi_cleanup;
        }

        w = (uint32_t)bg_img.w;
        h = (uint32_t)bg_img.h;
        if ((w & 3) || w > CINE_MAX_W || h > CINE_MAX_H ||
            w * h > CINE_MAX_PIXELS)
        {
            cine_job_error("hw frame too large %dx%d", (int)w, (int)h);
            goto avi_cleanup;
        }

        yuv_bytes = yuv12_bytes(w, h);
        if (bg_img.bytes < yuv_bytes)
        {
            cine_job_error("hw background size mismatch");
            goto avi_cleanup;
        }

        bg = yuv12_alloc(yuv_bytes);
        if (!bg)
        {
            cine_job_error("out of memory (background)");
            goto avi_cleanup;
        }

        /* Keep the frozen frame in a stable buffer.  The ROM decoder may
         * reuse its output allocation for the next decoded frame. */
        memcpy(bg, bg_img.yuv, yuv_bytes);
        jpeg_rom_decode_free(&bg_img);

        jpg = yuv12_alloc(CINE_JPEG_CAP);
        if (!jpg)
        {
            cine_job_error("out of memory (frames)");
            goto avi_cleanup;
        }

        cine_logf("AVI background decoded (hw) %dx%d", (int)w, (int)h);
#else
        cine_job_error("HW JPEG needs native build");
        goto avi_cleanup;
#endif
    }
    else
    {
        yuv_bytes = yuv12_bytes(w, h);
        cine_set_status("allocating buffers");
        bg = yuv12_alloc(yuv_bytes);
        cur = yuv12_alloc(yuv_bytes);
        jpg = yuv12_alloc(CINE_JPEG_CAP);

        if (!bg || !cur || !jpg)
        {
            cine_job_error("out of memory (frames)");
            goto avi_cleanup;
        }

        cine_set_status("decoding background");
        if (cine_decode_jpeg(src, first_size, bg, w, h) != 0)
        {
            if (cine_cancel || cine_shutdown)
            {
                cine_set_status("cancelled");
                cine_logf("%s", cine_status);
                cine_state = CINE_STATE_DONE;
                cine_status_hold(0);
                goto avi_cleanup;
            }
            cine_job_error("cannot decode first AVI frame");
            goto avi_cleanup;
        }
    }

    /* Rewind to the output start.  The background frame may be elsewhere. */
    cine_av_reader_close(&rd);
    if (!cine_av_reader_open(source_path, &rd))
    {
        cine_job_error("cannot reopen AVI");
        goto avi_cleanup;
    }
    if (start_frame > 1)
    {
        for (int s = 1; s < start_frame; s++)
        {
            int sr = cine_av_reader_skip(&rd);
            if (sr <= 0)
            {
                cine_job_error("start frame %d beyond end", start_frame);
                goto avi_cleanup;
            }
        }
    }
    cine_logf("AVI output starts at frame %d", start_frame);

    cine_avi_output_path(source_path, out_path, sizeof(out_path));
    if (!out_path[0])
    {
        cine_job_error("cannot choose output name");
        goto avi_cleanup;
    }

    cine_set_status("creating AVI");
    cine_logf("creating AVI %s fps=%d", out_path, fps);

    avi = cine_avi_create(out_path, fps, w, h);
    if (!avi)
    {
        cine_job_error("cannot create AVI");
        goto avi_cleanup;
    }

    cine_rect_t rect;
    cine_region_rect(cine_pos, cine_size, (int)w, (int)h, &rect);
    int feather = cine_feather_pixels(cine_feather_index);

    int length_sec = cine_length_seconds(cine_length_index);
    int want = cine_frames_value(cine_frames_index);
    int max_count;

    if (length_sec > 0)
    {
        max_count = fps * length_sec;
        if (max_count < 2)
            max_count = 2;
        if (max_count > CINE_MAX_OUTPUT_FRAMES)
            max_count = CINE_MAX_OUTPUT_FRAMES;
        cine_progress_total = max_count;
    }
    else
    {
        max_count = (want > 0) ? want : CINE_MAX_OUTPUT_FRAMES;
        if (max_count < 2)
            max_count = 2;
        if (max_count > CINE_MAX_OUTPUT_FRAMES)
            max_count = CINE_MAX_OUTPUT_FRAMES;
        cine_progress_total = (want > 0) ? want : 0;
    }

    cine_logf("AVI job %s start=%d length=%ds frames=%d fps=%d %dx%d "
              "region=%d,%d %dx%d feather=%d",
              out_path, start_frame, length_sec, max_count, fps,
              (int)w, (int)h,
              rect.x, rect.y, rect.w, rect.h, feather);

    for (int i = 0; i < max_count; i++)
    {
        if (cine_shutdown || cine_cancel)
        {
            aborted = 1;
            break;
        }

        if (!cine_wait_menu_closed())
        {
            aborted = 1;
            break;
        }

        {
            uint32_t sz = 0;
            int r = cine_av_reader_next(&rd, src, CINE_AVI_FRAME_CAP, &sz);
            if (r == 0)
                break;
            if (r < 0)
            {
                cine_job_error("AVI read error at %d", i + 1);
                error = 1;
                break;
            }

            int reuse_bg = (i == 0 && bg_frame == start_frame);

            if (reuse_bg)
            {
                if (hw)
                    cur = bg;
                else
                    memcpy(cur, bg, yuv_bytes);
            }
            else if (hw)
            {
#ifdef FEATURE_ROM_JPEG_DECODER
                if (cine_decode_jpeg_hw(src, sz, cine_hw_scale,
                                        cine_hw_max_kb, &frame_img) != 0)
                {
                    if (cine_cancel || cine_shutdown)
                    {
                        aborted = 1;
                        break;
                    }
                    cine_job_error("hw cannot decode AVI frame %d", i + 1);
                    error = 1;
                    break;
                }

                if (frame_img.w != (int)w || frame_img.h != (int)h)
                {
                    jpeg_rom_decode_free(&frame_img);
                    cine_job_error("frame size changed at %d", i + 1);
                    error = 1;
                    break;
                }

                cur = frame_img.yuv;
#endif
            }
            else if (cine_decode_jpeg(src, sz, cur, w, h) != 0)
            {
                if (cine_cancel || cine_shutdown)
                {
                    aborted = 1;
                    break;
                }
                cine_job_error("cannot decode AVI frame %d", i + 1);
                error = 1;
                break;
            }
        }

        if (bg != cur &&
            cine_composite(bg, cur, (int)w, (int)h, &rect, feather) != 0)
        {
            aborted = 1;
            break;
        }

        uint32_t jpg_size = 0;
        cine_set_status("encode %d/%d", i + 1, max_count);
        int r = cine_encode_yuv_retry(cur, (int)w, (int)h,
                                      jpg, CINE_JPEG_CAP, &jpg_size);
        if (r != 0)
        {
            if (cine_cancel || cine_shutdown)
            {
                aborted = 1;
                break;
            }
            if (r == JPEG_ROM_ETIMEOUT)
            {
                cine_encoder_stuck = 1;
                cine_job_error("encoder timeout: reboot");
            }
            else
            {
                cine_job_error("encode failed at %d", i + 1);
            }
            error = 1;
            break;
        }

        if (cine_avi_append_mem(avi, jpg, jpg_size) != 0)
        {
            cine_job_error("AVI write failed at %d", i + 1);
            error = 1;
            break;
        }

#ifdef FEATURE_ROM_JPEG_DECODER
        if (hw && !(i == 0 && bg_frame == start_frame))
        {
            jpeg_rom_decode_free(&frame_img);
            cur = 0;
        }
#endif

        cine_progress_current = i + 1;
        cine_set_status("frame %d/%d", i + 1, max_count);
        cine_logf("AVI frame %d/%d jpeg=%d", i + 1, max_count,
                  (int)jpg_size);
    }

    {
        uint32_t frames = cine_avi_frames(avi);
        int ok = cine_avi_finish(avi);
        avi = 0;

        if (frames == 0)
        {
            FIO_RemoveFile(out_path);
        }

        if (!ok)
            error = 1;

        if (aborted)
        {
            cine_set_status("cancelled: %d frames", frames);
            cine_state = CINE_STATE_DONE;
        }
        else if (error)
        {
            if (cine_encoder_stuck)
                cine_set_status("encoder timeout: reboot");
            else
                cine_set_status("error after %d frames", frames);
            cine_state = CINE_STATE_ERROR;
        }
        else
        {
            cine_set_status("done: %d frames", frames);
            cine_progress_current = frames;
            cine_state = CINE_STATE_DONE;
        }

        statusbar_message(cine_status,
                          (cine_state == CINE_STATE_ERROR) ? 10000 : 5000);
        cine_status_hold(0);

        cine_logf("AVI job finished frames=%d status=%s", frames, cine_status);
    }

avi_cleanup:
    if (avi)
    {
        uint32_t f = cine_avi_frames(avi);
        cine_avi_finish(avi);
        if (f == 0 && out_path[0])
            FIO_RemoveFile(out_path);
    }
    if (jpg)
        yuv12_free(jpg);
    if (bg)
        yuv12_free(bg);
    if (!hw && cur)
        yuv12_free(cur);
#ifdef FEATURE_ROM_JPEG_DECODER
    jpeg_rom_decode_free(&frame_img);
    jpeg_rom_decode_free(&bg_img);
#endif
    if (src_raw)
        fio_free(src_raw);
    cine_av_reader_close(&rd);
}

void cine_run_job(void)
{
    if (cine_source == CINE_SOURCE_AVI)
        cine_run_avi_job();
    else
        cine_run_folder_job();
}
