/**
 * 450D ROM JPEG decoder implementation.  See src/jpeg-rom-decode.h.
 *
 * Module-safe extraction of the validated one-shot IMPD type-1 path:
 * direct PackMemory source, queue post, callback wait, type-10 release,
 * PackMemory delete, then return packed YUV to the caller.
 */

#include <dryos.h>
#include <propvalues.h>
#include <gui-common.h>
#include <fio-ml.h>
#include <mem.h>
#include <arm-mcr.h>
#include <stdint.h>
#include <string.h>

#include <yuv12.h>
#include <jpeg-rom-decode.h>

#define RJ_DEC_RD32(a) (*(volatile uint32_t *)(uintptr_t)(a))

/* Verified 450D 1.1.0 addresses. */
#define RJ_DEC_IMPD_INIT        0xFFC49C24u
#define RJ_DEC_DP_GET_RESOURCE  0xFFA8BDD8u
#define RJ_DEC_DP_RELEASE       0xFFA8BD88u
#define RJ_DEC_POST_QUEUE       0xFFCFE4C4u
#define RJ_DEC_IMPD_OPS         0xFFC46B9Cu
#define RJ_DEC_MALLOC           0xFFD0679Cu
#define RJ_DEC_ALLOC_MEMORY     0xFFD16D74u
#define RJ_DEC_FREE_MEMORY      0xFFD16DB4u
#define RJ_DEC_CREATE_PACK      0xFFAA2E48u
#define RJ_DEC_DELETE_PACK      0xFFAA3000u

#define RJ_DEC_FLAG             0x300A4
#define RJ_DEC_TASK             0x30100
#define RJ_DEC_QUEUE            0x30094
#define RJ_DEC_DRIVER           0x4E98
#define RJ_DEC_PACK             0x4EBC

#define RJ_DEC_MAX_FILE         (8u * 1024u * 1024u)
#define RJ_DEC_MAX_DIM          8192
#define RJ_DEC_SLACK            1024u

/* The hardware writes whole MCU rows/columns past the nominal sw x sh image.
 * At 1/8 (534x356) that is already more than the old 4 KB tail and it
 * overwrote the memcheck guard and the next block.  256 KB covers the
 * largest pad at 1/2 and keeps the guard outside the hardware write. */
#define RJ_DEC_OUTPUT_SLACK     (256u * 1024u)

typedef void *(*rj_dec_malloc_t)(int);
typedef void (*rj_dec_free_t)(void *);
typedef void *(*rj_dec_alloc_t)(int);
typedef int (*rj_dec_post_t)(void *, void *, int);
typedef void (*rj_dec_void_t)(void);
typedef int (*rj_dec_pack_t)(const void *, int);

static volatile int rj_dec_in_use;
static volatile int rj_dec_stuck;
static volatile int rj_dec_called;
static volatile int rj_dec_result;
static volatile int rj_dec_release_active;
static uint32_t rj_dec_block[0x44 / 4] __attribute__((aligned(32)));
static int rj_backend_used;

/* Debug only: fill a fresh decode output with 0xA5 so the caller can tell
 * whether the hardware actually wrote it.  Zero in normal operation. */
int jpeg_rom_debug_fill_output = 0;

static int rj_dec_ranges_overlap(uintptr_t a, uint32_t alen,
                                 uintptr_t b, uint32_t blen)
{
    if (!alen || !blen)
        return 0;
    return a < b + blen && b < a + alen;
}

static void rj_dec_cbr(int tag, int result)
{
    (void)tag;

    /* The type-10 release job uses the same callback; it must not overwrite
     * the real decode result. */
    if (rj_dec_release_active)
        return;

    rj_dec_result = result;
    rj_dec_called = 1;
}

int jpeg_rom_backend_acquire(int backend)
{
    if (backend != JPEG_BACKEND_PICO && backend != JPEG_BACKEND_ROM)
        return JPEG_ROM_DECODE_EINVAL;

    if (rj_backend_used == JPEG_BACKEND_NONE)
    {
        rj_backend_used = backend;
        return JPEG_ROM_DECODE_OK;
    }

    return (rj_backend_used == backend) ? JPEG_ROM_DECODE_OK
                                        : JPEG_ROM_DECODE_ESWITCH;
}

int jpeg_rom_backend_current(void)
{
    return rj_backend_used;
}

int jpeg_rom_decode_can_retry(void)
{
    return (rj_dec_in_use || rj_dec_stuck) ? 0 : 1;
}

int jpeg_rom_backend_fallback_pico(void)
{
    /* The queued job may still reference its buffers after a timeout or a
     * failed release.  Never switch backend in that state. */
    if (rj_dec_in_use || rj_dec_stuck)
        return JPEG_ROM_DECODE_EBUSY;

    if (rj_backend_used == JPEG_BACKEND_PICO)
        return JPEG_ROM_DECODE_OK;

    if (rj_backend_used != JPEG_BACKEND_NONE &&
        rj_backend_used != JPEG_BACKEND_ROM)
        return JPEG_ROM_DECODE_ESWITCH;

    /* One-way: this makes every later ROM acquire fail until reboot. */
    rj_backend_used = JPEG_BACKEND_PICO;
    return JPEG_ROM_DECODE_OK;
}

static int rj_dec_dims(const uint8_t *d, int size, int *w, int *h)
{
    if (!d || size < 4 || d[0] != 0xFF || d[1] != 0xD8)
        return JPEG_ROM_DECODE_EINVAL;

    int p = 2;
    while (p + 4 <= size)
    {
        if (d[p] != 0xFF)
        {
            p++;
            continue;
        }

        uint8_t m = d[p + 1];
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7))
        {
            p += 2;
            continue;
        }
        if (m == 0xD9)
            break;

        if (p + 4 > size)
            break;

        int len = (d[p + 2] << 8) | d[p + 3];
        if (len < 2 || p + 2 + len > size)
            break;

        if (m == 0xC0 || m == 0xC1)
        {
            if (len < 8 || p + 10 > size)
                return JPEG_ROM_DECODE_ESIZE;

            int precision = d[p + 4];
            int ih = (d[p + 5] << 8) | d[p + 6];
            int iw = (d[p + 7] << 8) | d[p + 8];
            int comps = d[p + 9];

            if (precision != 8 || comps < 1 || comps > 3)
                return JPEG_ROM_DECODE_EUNSUPPORTED;

            *w = iw;
            *h = ih;
            return JPEG_ROM_DECODE_OK;
        }

        if (m == 0xC2)
            return JPEG_ROM_DECODE_EUNSUPPORTED;  /* progressive */

        if (m == 0xDA)
            break;

        p += 2 + len;
    }

    return JPEG_ROM_DECODE_EUNSUPPORTED;
}

static uint32_t rj_dec_max_alloc(int max_kb)
{
    int kb = (max_kb > 0) ? max_kb : 4096;
    if (kb < 256)
        kb = 256;
    if (kb > 16384)
        kb = 16384;
    return (uint32_t)kb * 1024u;
}

static int rj_dec_choose_scale(int w, int h, uint32_t max_alloc)
{
    for (int scale = 1; scale <= 8; scale *= 2)
    {
        if ((w % scale) || (h % scale))
            continue;

        int sw = w / scale;
        int sh = h / scale;
        if ((sw & 1) || (sh & 1))
            continue;

        uint32_t bytes = ((uint32_t)sw * 3u / 2u) * (uint32_t)sh;
        if (bytes + RJ_DEC_OUTPUT_SLACK + 64u <= max_alloc)
            return scale;
    }

    return 0;
}

static int rj_dec_read_file(const char *path, uint8_t **out_data,
                            uint8_t **out_raw, uint32_t *out_size)
{
    *out_data = NULL;
    *out_raw = NULL;
    *out_size = 0;

    uint32_t size = 0;
    if (FIO_GetFileSize(path, &size) != 0 || size == 0 ||
        size > RJ_DEC_MAX_FILE)
        return JPEG_ROM_DECODE_ESIZE;

    uint32_t alloc = size + RJ_DEC_SLACK + 32u;
    if (alloc < 4096)
        alloc = 4096;

    uint8_t *raw = fio_malloc(alloc);
    if (!raw)
        return JPEG_ROM_DECODE_EMEM;

    uint8_t *data = (uint8_t *)(((uintptr_t)raw + 31u) & ~(uintptr_t)31u);

    FILE *f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
    {
        fio_free(raw);
        return JPEG_ROM_DECODE_EINVAL;
    }

    int rd = FIO_ReadFile(f, data, size);
    FIO_CloseFile(f);
    if (rd != (int)size)
    {
        fio_free(raw);
        return JPEG_ROM_DECODE_ESIZE;
    }

    *out_data = data;
    *out_raw = raw;
    *out_size = size;
    return JPEG_ROM_DECODE_OK;
}

static void rj_dec_free_output(jpeg_rom_image_t *img)
{
    if (!img)
        return;

    if (img->raw)
    {
        if (img->canon)
            ((rj_dec_free_t)RJ_DEC_FREE_MEMORY)(img->raw);
        else
            fio_free(img->raw);
    }

    memset(img, 0, sizeof(*img));
}

static int rj_dec_alloc_output(int sw, int sh, jpeg_rom_image_t *out)
{
    uint32_t stride = ((uint32_t)sw * 3u) / 2u;
    uint32_t bytes = stride * (uint32_t)sh;
    uint32_t alloc = bytes + RJ_DEC_OUTPUT_SLACK + 64u;

    uint8_t *raw = fio_malloc(alloc);
    int canon = 0;
    if (!raw)
    {
        raw = ((rj_dec_alloc_t)RJ_DEC_ALLOC_MEMORY)(alloc);
        canon = 1;
    }
    if (!raw)
        return JPEG_ROM_DECODE_EMEM;

    uint8_t *yuv = (uint8_t *)(((uintptr_t)raw + 31u) & ~(uintptr_t)31u);

    memset(out, 0, sizeof(*out));
    out->yuv = yuv;
    out->raw = raw;
    out->bytes = bytes;
    out->w = sw;
    out->h = sh;
    out->stride = (int)stride;
    out->scale = 0;
    out->canon = canon;
    return JPEG_ROM_DECODE_OK;
}

/* Run one type-1 job.  The caller keeps the JPEG source alive until this
 * returns; the output image is returned on success. */
static int rj_dec_run(const uint8_t *jpeg, int jpeg_size, int w, int h,
                      int scale, int max_kb, unsigned flags,
                      jpeg_rom_image_t *out)
{
    if (!jpeg || jpeg_size <= 0 || jpeg_size > (int)RJ_DEC_MAX_FILE ||
        !out || w <= 0 || h <= 0 || w > RJ_DEC_MAX_DIM || h > RJ_DEC_MAX_DIM)
        return JPEG_ROM_DECODE_EINVAL;

    if ((w & 7) || (h & 7))
        return JPEG_ROM_DECODE_ESIZE;

    if (scale != 1 && scale != 2 && scale != 4 && scale != 8)
        return JPEG_ROM_DECODE_ESCALE;

    if ((w % scale) || (h % scale))
        return JPEG_ROM_DECODE_ESCALE;

    int sw = w / scale;
    int sh = h / scale;
    if ((sw & 1) || (sh & 1) || sw <= 0 || sh <= 0)
        return JPEG_ROM_DECODE_ESCALE;

    uint32_t max_alloc = rj_dec_max_alloc(max_kb);
    uint32_t stride = ((uint32_t)sw * 3u) / 2u;
    uint32_t bytes = stride * (uint32_t)sh;
    if (bytes + RJ_DEC_OUTPUT_SLACK + 64u > max_alloc)
        return JPEG_ROM_DECODE_EMEM;

    if (rj_dec_stuck)
        return JPEG_ROM_DECODE_EBUSY;
    if (rj_dec_in_use)
        return JPEG_ROM_DECODE_EBUSY;

    if ((PLAY_MODE && !(flags & JPEG_ROM_DECODE_ALLOW_PLAY)) ||
        (gui_menu_shown() && !(flags & JPEG_ROM_DECODE_ALLOW_MENU)))
        return JPEG_ROM_DECODE_EUNSAFE;

    int backend = jpeg_rom_backend_acquire(JPEG_BACKEND_ROM);
    if (backend != JPEG_ROM_DECODE_OK)
        return backend;

    rj_dec_in_use = 1;

    if (RJ_DEC_RD32(RJ_DEC_FLAG) != 1)
    {
        ((rj_dec_void_t)RJ_DEC_IMPD_INIT)();
        msleep(200);
    }

    if (RJ_DEC_RD32(RJ_DEC_TASK) == 0)
    {
        rj_dec_in_use = 0;
        return JPEG_ROM_DECODE_ENODRIVER;
    }

    if (RJ_DEC_RD32(RJ_DEC_DRIVER) != 0)
    {
        rj_dec_in_use = 0;
        return JPEG_ROM_DECODE_EBUSY;
    }

    int rc = rj_dec_alloc_output(sw, sh, out);
    if (rc != JPEG_ROM_DECODE_OK)
    {
        rj_dec_in_use = 0;
        return rc;
    }
    out->scale = scale;

    /* The output is allocated from MEM_TEMPORARY, like the source buffer.
     * If Canon reclaimed the source, the allocator can hand back the same
     * region; the decoder would then overwrite the JPEG while reading it. */
    if (rj_dec_ranges_overlap((uintptr_t)out->yuv,
                              out->bytes + RJ_DEC_OUTPUT_SLACK + 64u,
                              (uintptr_t)jpeg, (uint32_t)jpeg_size))
    {
        rj_dec_free_output(out);
        rj_dec_in_use = 0;
        return JPEG_ROM_DECODE_EMEM;
    }

    if (jpeg_rom_debug_fill_output && out->yuv && out->bytes)
        memset(out->yuv, 0xA5, out->bytes);

    ((rj_dec_void_t)RJ_DEC_DP_GET_RESOURCE)();
    if (RJ_DEC_RD32(RJ_DEC_DRIVER) == 0)
    {
        rj_dec_free_output(out);
        rj_dec_in_use = 0;
        return JPEG_ROM_DECODE_ENODRIVER;
    }

    if (RJ_DEC_RD32(RJ_DEC_PACK) != 0)
    {
        ((rj_dec_void_t)RJ_DEC_DP_RELEASE)();
        rj_dec_free_output(out);
        rj_dec_in_use = 0;
        return JPEG_ROM_DECODE_EBUSY;
    }

    int pk = ((rj_dec_pack_t)RJ_DEC_CREATE_PACK)(jpeg, jpeg_size);
    uint32_t suite = RJ_DEC_RD32(RJ_DEC_PACK);
    if (pk != 0 || suite == 0)
    {
        if (suite)
            ((rj_dec_void_t)RJ_DEC_DELETE_PACK)();
        ((rj_dec_void_t)RJ_DEC_DP_RELEASE)();
        rj_dec_free_output(out);
        rj_dec_in_use = 0;
        return JPEG_ROM_DECODE_EFAIL;
    }

    memset(rj_dec_block, 0, sizeof(rj_dec_block));
    rj_dec_block[0x00 / 4] = suite;
    rj_dec_block[0x04 / 4] = (uint32_t)jpeg_size;
    rj_dec_block[0x08 / 4] = (uint32_t)w;
    rj_dec_block[0x0C / 4] = (uint32_t)h;
    rj_dec_block[0x14 / 4] = (uint32_t)(uintptr_t)out->yuv;
    rj_dec_block[0x18 / 4] = (uint32_t)sw;
    rj_dec_block[0x24 / 4] = (uint32_t)sw;
    rj_dec_block[0x28 / 4] = (uint32_t)sh;
    rj_dec_block[0x2C / 4] = (uint32_t)scale;
    rj_dec_block[0x30 / 4] = (uint32_t)scale;
    rj_dec_block[0x34 / 4] = 1;
    rj_dec_block[0x38 / 4] = 1;
    rj_dec_block[0x3C / 4] = 1;
    rj_dec_block[0x40 / 4] = 1;

    void *req = ((rj_dec_malloc_t)RJ_DEC_MALLOC)(0x80);
    if (!req)
    {
        ((rj_dec_void_t)RJ_DEC_DELETE_PACK)();
        ((rj_dec_void_t)RJ_DEC_DP_RELEASE)();
        rj_dec_free_output(out);
        rj_dec_in_use = 0;
        return JPEG_ROM_DECODE_EMEM;
    }

    rj_dec_called = 0;
    rj_dec_result = -1;

    uint32_t *r = (uint32_t *)req;
    r[0] = RJ_DEC_IMPD_OPS;
    r[1] = 1;
    r[2] = 0;
    r[3] = (uint32_t)(uintptr_t)rj_dec_cbr;
    r[4] = 0x4445; /* "DE" */
    memcpy((uint8_t *)req + 0x14, rj_dec_block, 0x44);

    clean_d_cache();

    uint32_t q = RJ_DEC_RD32(RJ_DEC_QUEUE);
    if (!q)
    {
        ((rj_dec_void_t)RJ_DEC_DELETE_PACK)();
        ((rj_dec_void_t)RJ_DEC_DP_RELEASE)();
        rj_dec_free_output(out);
        rj_dec_in_use = 0;
        return JPEG_ROM_DECODE_ENODRIVER;
    }

    int pr = ((rj_dec_post_t)RJ_DEC_POST_QUEUE)((void *)(uintptr_t)q, req, 0);
    if (pr != 0)
    {
        ((rj_dec_void_t)RJ_DEC_DELETE_PACK)();
        ((rj_dec_void_t)RJ_DEC_DP_RELEASE)();
        rj_dec_free_output(out);
        rj_dec_in_use = 0;
        return JPEG_ROM_DECODE_EPOST;
    }

    int waiting = 1;
    for (int i = 0; i < 300; i++)
    {
        if (rj_dec_called)
        {
            waiting = 0;
            break;
        }
        msleep(10);
    }

    ((rj_dec_void_t)RJ_DEC_DP_RELEASE)();

    if (waiting)
    {
        for (int i = 0; i < 100; i++)
        {
            if (rj_dec_called)
            {
                waiting = 0;
                break;
            }
            msleep(10);
        }
    }

    if (waiting)
    {
        /* The job may still use the request, PackMemory and output. */
        rj_dec_stuck = 1;
        rj_dec_in_use = 0;
        memset(out, 0, sizeof(*out));
        return JPEG_ROM_DECODE_ETIMEOUT;
    }

    if (rj_dec_result != 0)
    {
        ((rj_dec_void_t)RJ_DEC_DELETE_PACK)();
        rj_dec_free_output(out);
        rj_dec_in_use = 0;
        rj_dec_stuck = 1;   /* failed engine state; reboot before retry */
        return JPEG_ROM_DECODE_EFAIL;
    }

    /* Type-10 release: re-post the original request and let the handler
     * free it.  Wait for the queue to drain before deleting PackMemory. */
    rj_dec_release_active = 1;
    r[1] = 10;
    r[3] = (uint32_t)(uintptr_t)rj_dec_cbr;
    int pr2 = ((rj_dec_post_t)RJ_DEC_POST_QUEUE)((void *)(uintptr_t)q,
                                                 req, 0);

    int count = -1;
    if (pr2 == 0)
    {
        for (int i = 0; i < 50; i++)
        {
            count = (int)RJ_DEC_RD32(q + 0x18);
            if (count == 0)
                break;
            msleep(10);
        }
    }
    rj_dec_release_active = 0;

    if (pr2 != 0 || count != 0)
    {
        rj_dec_stuck = 1;
        rj_dec_in_use = 0;
        memset(out, 0, sizeof(*out));
        return JPEG_ROM_DECODE_ERELEASE;
    }

    ((rj_dec_void_t)RJ_DEC_DELETE_PACK)();
    clean_d_cache();

    rj_dec_in_use = 0;
    return JPEG_ROM_DECODE_OK;
}

int jpeg_rom_decode_file_ex(const char *path, int scale, int max_kb,
                            unsigned flags, jpeg_rom_image_t *out)
{
    if (!path || !out)
        return JPEG_ROM_DECODE_EINVAL;

    memset(out, 0, sizeof(*out));

    if ((PLAY_MODE && !(flags & JPEG_ROM_DECODE_ALLOW_PLAY)) ||
        (gui_menu_shown() && !(flags & JPEG_ROM_DECODE_ALLOW_MENU)))
        return JPEG_ROM_DECODE_EUNSAFE;

    uint8_t *data = NULL;
    uint8_t *raw = NULL;
    uint32_t size = 0;
    int rc = rj_dec_read_file(path, &data, &raw, &size);
    if (rc != JPEG_ROM_DECODE_OK)
        return rc;

    int w = 0;
    int h = 0;
    rc = rj_dec_dims(data, (int)size, &w, &h);
    if (rc != JPEG_ROM_DECODE_OK)
    {
        fio_free(raw);
        return rc;
    }

    uint32_t max_alloc = rj_dec_max_alloc(max_kb);
    int use_scale = scale;
    if (use_scale == 0)
        use_scale = rj_dec_choose_scale(w, h, max_alloc);
    if (use_scale == 0)
    {
        fio_free(raw);
        return JPEG_ROM_DECODE_ESCALE;
    }

    rc = rj_dec_run(data, (int)size, w, h, use_scale, max_kb, flags, out);

    /* On timeout/release failure the queued job may still reference the
     * source; leak it until reboot. */
    if (rc != JPEG_ROM_DECODE_ETIMEOUT && rc != JPEG_ROM_DECODE_ERELEASE)
        fio_free(raw);

    return rc;
}

int jpeg_rom_decode_file(const char *path, int scale, int max_kb,
                         jpeg_rom_image_t *out)
{
    return jpeg_rom_decode_file_ex(path, scale, max_kb, 0, out);
}

int jpeg_rom_decode_buffer_ex(const uint8_t *data, int size, int scale,
                              int max_kb, unsigned flags,
                              jpeg_rom_image_t *out)
{
    if (!data || size <= 0 || !out)
        return JPEG_ROM_DECODE_EINVAL;

    memset(out, 0, sizeof(*out));

    int w = 0;
    int h = 0;
    int rc = rj_dec_dims(data, size, &w, &h);
    if (rc != JPEG_ROM_DECODE_OK)
        return rc;

    uint32_t max_alloc = rj_dec_max_alloc(max_kb);
    int use_scale = scale;
    if (use_scale == 0)
        use_scale = rj_dec_choose_scale(w, h, max_alloc);
    if (use_scale == 0)
        return JPEG_ROM_DECODE_ESCALE;

    return rj_dec_run(data, size, w, h, use_scale, max_kb, flags, out);
}

int jpeg_rom_decode_buffer(const uint8_t *data, int size, int scale,
                           int max_kb, jpeg_rom_image_t *out)
{
    return jpeg_rom_decode_buffer_ex(data, size, scale, max_kb, 0, out);
}

void jpeg_rom_decode_free(jpeg_rom_image_t *img)
{
    rj_dec_free_output(img);
}

int jpeg_rom_image_to_yuv12(const jpeg_rom_image_t *img, uint8_t *dst,
                            uint32_t cap)
{
    if (!img || !img->yuv || !dst)
        return JPEG_ROM_DECODE_EINVAL;

    uint32_t bytes = yuv12_bytes(img->w, img->h);
    if (cap < bytes)
        return JPEG_ROM_DECODE_EMEM;

    memcpy(dst, img->yuv, bytes);
    return JPEG_ROM_DECODE_OK;
}

int jpeg_rom_image_extract_y(const jpeg_rom_image_t *img, uint8_t *dst,
                             uint32_t cap)
{
    if (!img || !img->yuv || !dst)
        return JPEG_ROM_DECODE_EINVAL;

    uint32_t bytes = (uint32_t)img->w * (uint32_t)img->h;
    if (cap < bytes)
        return JPEG_ROM_DECODE_EMEM;

    int groups = img->w / 4;
    for (int y = 0; y < img->h; y++)
    {
        const uint8_t *src = img->yuv + (uint32_t)y * (uint32_t)img->stride;
        uint8_t *row = dst + (uint32_t)y * (uint32_t)img->w;

        for (int g = 0; g < groups; g++)
        {
            const uint8_t *p = src + g * 6;
            row[g * 4 + 0] = p[1];
            row[g * 4 + 1] = p[3];
            row[g * 4 + 2] = p[4];
            row[g * 4 + 3] = p[5];
        }
    }

    return JPEG_ROM_DECODE_OK;
}

int jpeg_rom_image_to_rgb(const jpeg_rom_image_t *img, uint8_t *dst,
                          uint32_t cap)
{
    if (!img || !img->yuv || !dst)
        return JPEG_ROM_DECODE_EINVAL;

    uint32_t bytes = (uint32_t)img->w * (uint32_t)img->h * 3u;
    if (cap < bytes)
        return JPEG_ROM_DECODE_EMEM;

    for (int y = 0; y < img->h; y++)
    {
        yuv12_row_to_rgb(img->yuv + (uint32_t)y * (uint32_t)img->stride,
                         dst + (uint32_t)y * (uint32_t)img->w * 3u,
                         img->w);
    }

    return JPEG_ROM_DECODE_OK;
}
