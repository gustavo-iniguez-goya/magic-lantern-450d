/**
 * 450D ROM JPEG encoder implementation.  See src/jpeg-rom.h.
 *
 * This is the module-safe extraction of the type-7 probe in romjpeg.c.  It
 * deliberately has no probe logging, GUI waits or buffer allocation.  The
 * caller owns the YUV/JPEG buffers and decides when the camera is idle.
 */

#include <dryos.h>
#include <propvalues.h>
#include <lens.h>
#include <arm-mcr.h>
#include <stdint.h>
#include <string.h>

#include <fio-ml.h>

#include <jpeg-rom.h>

#define RJ_ENC_RD32(a) (*(volatile uint32_t *)(uintptr_t)(a))

/* Verified 450D 1.1.0 addresses. */
#define RJ_ENC_IMPD_INIT        0xFFC49C24u
#define RJ_ENC_DP_GET_RESOURCE  0xFFA8BDD8u
#define RJ_ENC_DP_RELEASE       0xFFA8BD88u
#define RJ_ENC_POST_QUEUE       0xFFCFE4C4u
#define RJ_ENC_IMPD_OPS         0xFFC46B9Cu
#define RJ_ENC_MALLOC           0xFFD0679Cu

#define RJ_ENC_FLAG             0x300A4
#define RJ_ENC_TASK             0x30100
#define RJ_ENC_QUEUE            0x30094
#define RJ_ENC_DRIVER           0x4E98

#define RJ_ENC_MAX_W            42080
#define RJ_ENC_MAX_H            8184
#define RJ_ENC_MAX_BYTES        (32u * 1024u * 1024u)

typedef void *(*rj_enc_malloc_t)(int);
typedef int (*rj_enc_post_t)(void *, void *, int);
typedef void (*rj_enc_void_t)(void);

static volatile int rj_enc_called;
static volatile int rj_enc_status;
static volatile int rj_enc_in_use;
static volatile int rj_enc_stuck;
static volatile uint32_t rj_enc_size;
static uint32_t rj_enc_block[0x40 / 4] __attribute__((aligned(32)));

static void rj_enc_cbr(int tag, int status)
{
    rj_enc_status = status;
    rj_enc_called = 1;
}

static int rj_enc_unsafe(void)
{
    if (PLAY_MODE)
        return 1;
    if (RECORDING)
        return 1;
    if (gui_menu_shown())
        return 1;
    if (!job_state_ready_to_take_pic())
        return 1;
    return 0;
}

static inline int rj_enc_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline int rj_enc_y(int r, int g, int b)
{
    return rj_enc_clamp((77 * r + 150 * g + 29 * b + 128) >> 8, 0, 255);
}

static inline int rj_enc_u(int r, int g, int b)
{
    return rj_enc_clamp((-43 * r - 85 * g + 128 * b + 128) >> 8, -128, 127);
}

static inline int rj_enc_v(int r, int g, int b)
{
    return rj_enc_clamp((128 * r - 107 * g - 21 * b + 128) >> 8, -128, 127);
}

static inline void rj_enc_store_group(uint8_t *p, int u, int v,
                                      int y0, int y1, int y2, int y3)
{
    /* p is 6-byte aligned from an even row stride, so 16-bit stores are
     * aligned.  Little-endian: low byte first. */
    uint16_t *q = (uint16_t *)p;
    q[0] = (uint16_t)((uint8_t)(int8_t)u | ((uint16_t)y0 << 8));
    q[1] = (uint16_t)((uint8_t)(int8_t)v | ((uint16_t)y1 << 8));
    q[2] = (uint16_t)((uint16_t)y2 | ((uint16_t)y3 << 8));
}

int jpeg_rom_rgb_to_yuv_inplace(uint8_t *rgb, int w, int h)
{
    if (!rgb || w <= 0 || h <= 0 || w > RJ_ENC_MAX_W ||
        h > RJ_ENC_MAX_H || (w & 3))
        return JPEG_ROM_EINVAL;

    /* The output loop uses aligned 16-bit stores. */
    if ((uintptr_t)rgb & 1)
        return JPEG_ROM_EALIGN;

    uint32_t yuv_bytes = ((uint32_t)w * (uint32_t)h * 3) / 2;
    if (yuv_bytes == 0)
        return JPEG_ROM_EINVAL;

    /* Safe because 4 RGB pixels (12 bytes) become 6 YUV bytes. */
    for (int y = 0; y < h; y++)
    {
        const uint8_t *src = rgb + (uint32_t)y * (uint32_t)w * 3;
        uint8_t *dst = rgb + (uint32_t)y * (uint32_t)((w * 3) / 2);

        for (int x = 0; x < w; x += 4)
        {
            const uint8_t *s = src + (uint32_t)x * 3;

            int r0 = s[0], g0 = s[1], b0 = s[2];
            int r1 = s[3], g1 = s[4], b1 = s[5];
            int r2 = s[6], g2 = s[7], b2 = s[8];
            int r3 = s[9], g3 = s[10], b3 = s[11];

            int y0 = rj_enc_y(r0, g0, b0);
            int y1 = rj_enc_y(r1, g1, b1);
            int y2 = rj_enc_y(r2, g2, b2);
            int y3 = rj_enc_y(r3, g3, b3);

            /* U/V are linear in RGB, so average RGB first and transform
             * once per 4-pixel group. */
            int r = (r0 + r1 + r2 + r3 + 2) >> 2;
            int g = (g0 + g1 + g2 + g3 + 2) >> 2;
            int b = (b0 + b1 + b2 + b3 + 2) >> 2;
            int u = rj_enc_u(r, g, b);
            int v = rj_enc_v(r, g, b);

            rj_enc_store_group(dst + (uint32_t)(x / 4) * 6,
                               u, v, y0, y1, y2, y3);
        }
    }

    return JPEG_ROM_OK;
}

int jpeg_rom_encode_yuv(const uint8_t *yuv, int w, int h,
                       uint8_t *jpg, uint32_t max_bytes,
                       uint32_t *out_size)
{
    if (!yuv || !jpg || !out_size || w <= 0 || h <= 0 ||
        w > RJ_ENC_MAX_W || h > RJ_ENC_MAX_H || (w & 3) ||
        max_bytes < 4096 || max_bytes > RJ_ENC_MAX_BYTES)
        return JPEG_ROM_EINVAL;

    if (rj_enc_stuck)
        return JPEG_ROM_EBUSY;

    if (rj_enc_in_use)
        return JPEG_ROM_EBUSY;

    if (rj_enc_unsafe())
        return JPEG_ROM_EUNSAFE;

    rj_enc_in_use = 1;

    if (RJ_ENC_RD32(RJ_ENC_DRIVER) != 0)
    {
        rj_enc_in_use = 0;
        return JPEG_ROM_EBUSY;
    }

    if (RJ_ENC_RD32(RJ_ENC_FLAG) != 1)
    {
        ((rj_enc_void_t)RJ_ENC_IMPD_INIT)();
        msleep(200);
    }

    if (RJ_ENC_RD32(RJ_ENC_TASK) == 0)
    {
        rj_enc_in_use = 0;
        return JPEG_ROM_ENODRIVER;
    }

    ((rj_enc_void_t)RJ_ENC_DP_GET_RESOURCE)();
    if (RJ_ENC_RD32(RJ_ENC_DRIVER) == 0)
    {
        rj_enc_in_use = 0;
        return JPEG_ROM_ENODRIVER;
    }

    memset(rj_enc_block, 0, sizeof(rj_enc_block));
    rj_enc_block[0x00 / 4] = 0;                 /* 12bpp packed input */
    rj_enc_block[0x04 / 4] = (uint32_t)(uintptr_t)yuv;
    rj_enc_block[0x08 / 4] = (uint32_t)w;
    rj_enc_block[0x0C / 4] = 0;
    rj_enc_block[0x10 / 4] = 0;
    rj_enc_block[0x14 / 4] = (uint32_t)w;
    rj_enc_block[0x18 / 4] = (uint32_t)h;
    rj_enc_block[0x1C / 4] = 1;
    rj_enc_block[0x20 / 4] = 1;
    rj_enc_block[0x24 / 4] = 8;
    rj_enc_block[0x28 / 4] = 8;
    rj_enc_block[0x2C / 4] = (uint32_t)(uintptr_t)jpg;
    rj_enc_block[0x30 / 4] = max_bytes;
    rj_enc_block[0x34 / 4] = 0;
    rj_enc_block[0x38 / 4] = 2;
    rj_enc_block[0x3C / 4] = (uint32_t)(uintptr_t)&rj_enc_size;

    rj_enc_called = 0;
    rj_enc_status = -1;
    rj_enc_size = 0;

    void *req = ((rj_enc_malloc_t)RJ_ENC_MALLOC)(0x80);
    if (!req)
    {
        ((rj_enc_void_t)RJ_ENC_DP_RELEASE)();
        rj_enc_in_use = 0;
        return JPEG_ROM_EFAIL;
    }

    uint32_t *r = (uint32_t *)req;
    r[0] = RJ_ENC_IMPD_OPS;
    r[1] = 7;
    r[2] = 0;
    r[3] = (uint32_t)(uintptr_t)rj_enc_cbr;
    r[4] = 0x454E; /* "EN" */
    memcpy((uint8_t *)req + 0x14, rj_enc_block, 0x40);

    clean_d_cache();

    uint32_t q = RJ_ENC_RD32(RJ_ENC_QUEUE);
    int pr = ((rj_enc_post_t)RJ_ENC_POST_QUEUE)((void *)(uintptr_t)q, req, 0);
    if (pr != 0)
    {
        ((rj_enc_void_t)RJ_ENC_DP_RELEASE)();
        rj_enc_in_use = 0;
        return JPEG_ROM_EPOST;
    }

    for (int i = 0; i < 500; i++)
    {
        if (rj_enc_called)
            break;
        msleep(10);
    }

    ((rj_enc_void_t)RJ_ENC_DP_RELEASE)();

    if (!rj_enc_called)
    {
        /* The job may still be running.  Never reuse the buffers. */
        rj_enc_stuck = 1;
        rj_enc_in_use = 0;
        return JPEG_ROM_ETIMEOUT;
    }

    rj_enc_in_use = 0;

    if (rj_enc_status != 0)
        return JPEG_ROM_EFAIL;

    clean_d_cache();

    uint32_t size = rj_enc_size;
    if (size == 0 || size > max_bytes)
    {
        size = 0;
        for (uint32_t i = 0; i + 1 < max_bytes; i++)
        {
            if (jpg[i] == 0xFF && jpg[i + 1] == 0xD9)
            {
                size = i + 2;
                break;
            }
        }
    }

    if (size == 0)
        return JPEG_ROM_EFAIL;

    *out_size = size;
    return JPEG_ROM_OK;
}

/* Same as the public converter, but pads the right edge to width w4 (a
 * multiple of 4).  The destination row stride is 1.5*w4, still well behind
 * the source row stride of 3*w. */
static int rj_rgb_to_yuv_pad(uint8_t *rgb, int w, int h, int w4)
{
    for (int y = 0; y < h; y++)
    {
        const uint8_t *src = rgb + (uint32_t)y * (uint32_t)w * 3;
        uint8_t *dst = rgb + (uint32_t)y * (uint32_t)((w4 * 3) / 2);

        for (int x = 0; x < w4; x += 4)
        {
            int sx0 = x < w ? x : w - 1;
            int sx1 = x + 1 < w ? x + 1 : w - 1;
            int sx2 = x + 2 < w ? x + 2 : w - 1;
            int sx3 = x + 3 < w ? x + 3 : w - 1;

            const uint8_t *s0 = src + (uint32_t)sx0 * 3;
            const uint8_t *s1 = src + (uint32_t)sx1 * 3;
            const uint8_t *s2 = src + (uint32_t)sx2 * 3;
            const uint8_t *s3 = src + (uint32_t)sx3 * 3;

            int r0 = s0[0], g0 = s0[1], b0 = s0[2];
            int r1 = s1[0], g1 = s1[1], b1 = s1[2];
            int r2 = s2[0], g2 = s2[1], b2 = s2[2];
            int r3 = s3[0], g3 = s3[1], b3 = s3[2];

            int y0 = rj_enc_y(r0, g0, b0);
            int y1 = rj_enc_y(r1, g1, b1);
            int y2 = rj_enc_y(r2, g2, b2);
            int y3 = rj_enc_y(r3, g3, b3);

            int r = (r0 + r1 + r2 + r3 + 2) >> 2;
            int g = (g0 + g1 + g2 + g3 + 2) >> 2;
            int b = (b0 + b1 + b2 + b3 + 2) >> 2;
            int u = rj_enc_u(r, g, b);
            int v = rj_enc_v(r, g, b);

            rj_enc_store_group(dst + (uint32_t)(x / 4) * 6,
                               u, v, y0, y1, y2, y3);
        }
    }

    return JPEG_ROM_OK;
}

int jpeg_rom_encode_rgb_inplace(uint8_t *rgb, int w, int h,
                               uint32_t alloc_bytes, uint32_t max_bytes,
                               int *out_w, uint8_t **jpg_out,
                               uint32_t *out_size)
{
    if (!rgb || !jpg_out || !out_size || w <= 0 || h <= 0 ||
        w > RJ_ENC_MAX_W || h > RJ_ENC_MAX_H)
        return JPEG_ROM_EINVAL;

    /* JpCore/EDMAC input is 32-byte aligned in Canon's own buffers. */
    if ((uintptr_t)rgb & 31)
        return JPEG_ROM_EALIGN;

    int w4 = (w + 3) & ~3;
    uint32_t yuv_bytes = ((uint32_t)w4 * (uint32_t)h * 3) / 2;
    if (yuv_bytes == 0 || alloc_bytes <= yuv_bytes + 4096)
        return JPEG_ROM_EINVAL;

    uintptr_t raw = (uintptr_t)rgb + yuv_bytes;
    uintptr_t jpg = (raw + 31) & ~(uintptr_t)31;
    uint32_t tail = alloc_bytes - (uint32_t)(jpg - (uintptr_t)rgb);
    if (tail < 4096)
        return JPEG_ROM_EINVAL;

    uint32_t max = max_bytes ? max_bytes : tail;
    if (max > tail)
        max = tail;
    if (max < 4096)
        return JPEG_ROM_EINVAL;

    int r = (w4 == w) ? jpeg_rom_rgb_to_yuv_inplace(rgb, w, h)
                      : rj_rgb_to_yuv_pad(rgb, w, h, w4);
    if (r != JPEG_ROM_OK)
        return r;

    r = jpeg_rom_encode_yuv(rgb, w4, h, (uint8_t *)jpg, max, out_size);
    if (r != JPEG_ROM_OK)
        return r;

    if (out_w)
        *out_w = w4;
    *jpg_out = (uint8_t *)jpg;
    return JPEG_ROM_OK;
}

int jpeg_rom_write_rgb_file(const char *path, uint8_t *rgb, int w, int h,
                            uint32_t alloc_bytes,
                            jpeg_rom_logf_t logf, jpeg_rom_warn_t warn)
{
    if (!path || !rgb || w <= 0 || h <= 0)
        return 0;

    uint32_t t0 = get_ms_clock_value();
    uint8_t *jpg = 0;
    uint32_t size = 0;
    int jpg_w = w;
    int copied = 0;
    uint8_t *work = 0;
    uint8_t *src = rgb;
    int r = JPEG_ROM_EUNSAFE;

    /* The worker may still be flushing the last capture.  Give it a moment,
     * but never touch the card or the encoder while playback/recording is
     * active. */
    for (int i = 0; i < 30 && r == JPEG_ROM_EUNSAFE; i++)
    {
        r = jpeg_rom_encode_rgb_inplace(src, w, h, alloc_bytes, 0,
                                        &jpg_w, &jpg, &size);
        if (r == JPEG_ROM_EUNSAFE)
            msleep(100);
    }

    if (r == JPEG_ROM_EALIGN)
    {
        /* malloc() is not guaranteed to return a 32-byte-aligned pointer.
         * Copy to an aligned scratch buffer instead of risking a bad DMA. */
        work = malloc(alloc_bytes + 64);
        if (work)
        {
            src = (uint8_t *)(((uintptr_t)work + 31) & ~(uintptr_t)31);
            memcpy(src, rgb, alloc_bytes);
            copied = 1;
            r = jpeg_rom_encode_rgb_inplace(src, w, h, alloc_bytes, 0,
                                            &jpg_w, &jpg, &size);
        }
    }

    uint32_t dt = get_ms_clock_value() - t0;

    if (r == JPEG_ROM_ETIMEOUT)
    {
        if (logf)
            logf("jpeg: encoder timeout; reboot before retrying");
        if (warn)
            warn("JPEG encode timed out; reboot.");
        if (work)
            free(work);
        return 0;
    }

    if (r != JPEG_ROM_OK || !jpg || size == 0)
    {
        if (logf)
            logf("jpeg: encode failed %d (%dx%d)", r, w, h);
        if (work)
            free(work);
        return 0;
    }

    FILE *f = FIO_CreateFile(path);
    if (!f)
    {
        if (logf)
            logf("jpeg: create %s failed", path);
        if (work)
            free(work);
        return 0;
    }

    int ok = (FIO_WriteFile(f, jpg, (int)size) == (int)size);
    FIO_CloseFile(f);

    if (!ok)
    {
        FIO_RemoveFile(path);
        if (logf)
            logf("jpeg: write %s failed", path);
        if (work)
            free(work);
        return 0;
    }

    if (logf)
        logf("jpeg: %s %d bytes %dx%d (%d ms, src %dx%d, alloc %d%s)",
             path, (int)size, jpg_w, h, (int)dt, w, h, (int)alloc_bytes,
             copied ? ", aligned copy" : "");

    if (work)
        free(work);
    return 1;
}
