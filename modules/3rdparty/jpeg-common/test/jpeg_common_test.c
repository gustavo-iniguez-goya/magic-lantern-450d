/*
 * Host test: the jpeg-common helpers must produce exactly the same output as
 * the per-module decoders they replaced (pic_view, pano, lvstack).
 *
 * The ref_* functions below are FROZEN COPIES of that old code.  Do not
 * modernise them, optimise them or convert them to jpeg_common - they are
 * the oracle.  If a helper and the oracle disagree, one of them changed
 * behaviour and that needs a deliberate decision.
 *
 * Four modes are compared for every input:
 *   - full-resolution RGB888      (stacker / sharpstk / pic_view thumbnail)
 *   - full-resolution luma plane  (pano / bolt_det)
 *   - 1/8 block-resolution RGB    (pic_view preview)
 *   - 1/8 block-resolution luma   (lvstack accumulator)
 *
 * Usage:
 *   ./jpeg_common_test              two embedded 160x120 / 320x240 fixtures
 *   ./jpeg_common_test a.jpg b.JPG  any number of real files
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "picojpeg.h"
#include "jpeg_common.h"

/* Generated ROM-JPEG investigation fixtures (small, synthetic, exact). */
#include "rj_test_jpeg.h"
#include "rj_test_jpeg_320.h"

/* ------------------------------------------------------------------ */
/* reference: the old per-module implementations                       */
/* ------------------------------------------------------------------ */

typedef struct { const uint8_t* data; int size; int pos; } ref_src_t;

static unsigned char ref_need_bytes(unsigned char* buf, unsigned char buf_size,
                                    unsigned char* bytes_read, void* data)
{
    ref_src_t* src = data;
    int left = src->size - src->pos;
    int n = buf_size;
    if (n > left) n = left;
    if (n < 0) n = 0;
    if (n > 0) memcpy(buf, src->data + src->pos, n);
    src->pos += n;
    *bytes_read = (unsigned char)n;
    return 0;
}

static int ref_decode_rgb(const uint8_t* data, int size, uint8_t* out,
                          int* ow, int* oh)
{
    ref_src_t src = { data, size, 0 };
    pjpeg_image_info_t info;
    if (pjpeg_decode_init(&info, ref_need_bytes, &src, 0))
        return -1;

    int w = info.m_width, h = info.m_height;
    int blocks_x = info.m_MCUWidth / 8;
    int blocks_y = info.m_MCUHeight / 8;

    for (int my = 0; my < info.m_MCUSPerCol; my++)
    for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
    {
        int status = pjpeg_decode_mcu();
        if (status == PJPG_NO_MORE_BLOCKS) goto done;
        if (status) return -1;

        for (int by = 0; by < blocks_y; by++)
        for (int bx = 0; bx < blocks_x; bx++)
        {
            int block = by * blocks_x + bx;
            int off = (info.m_scanType == PJPG_YH1V2)
                    ? (block ? 128 : 0) : block * 64;
            const uint8_t* R = info.m_pMCUBufR + off;
            const uint8_t* G = (info.m_comps == 1) ? R : info.m_pMCUBufG + off;
            const uint8_t* B = (info.m_comps == 1) ? R : info.m_pMCUBufB + off;

            int gx = mx * info.m_MCUWidth + bx * 8;
            int gy = my * info.m_MCUHeight + by * 8;

            for (int y = 0; y < 8; y++)
            {
                int py = gy + y;
                if (py >= h) break;
                for (int x = 0; x < 8; x++)
                {
                    int px = gx + x;
                    if (px >= w) break;
                    int idx = y * 8 + x;
                    int o = (py * w + px) * 3;
                    out[o + 0] = R[idx];
                    out[o + 1] = G[idx];
                    out[o + 2] = B[idx];
                }
            }
        }
    }
done:
    *ow = w; *oh = h;
    return 0;
}

static int ref_decode_luma(const uint8_t* data, int size, uint8_t* out,
                           int* ow, int* oh)
{
    ref_src_t src = { data, size, 0 };
    pjpeg_image_info_t info;
    if (pjpeg_decode_init(&info, ref_need_bytes, &src, 0))
        return -1;

    int w = info.m_width, h = info.m_height;
    int blocks_x = info.m_MCUWidth / 8;
    int blocks_y = info.m_MCUHeight / 8;

    for (int my = 0; my < info.m_MCUSPerCol; my++)
    for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
    {
        int status = pjpeg_decode_mcu();
        if (status == PJPG_NO_MORE_BLOCKS) goto done;
        if (status) return -1;

        for (int by = 0; by < blocks_y; by++)
        for (int bx = 0; bx < blocks_x; bx++)
        {
            int block = by * blocks_x + bx;
            int off = (info.m_scanType == PJPG_YH1V2)
                    ? (block ? 128 : 0) : block * 64;
            const uint8_t* R = info.m_pMCUBufR + off;
            const uint8_t* G = info.m_pMCUBufG ? info.m_pMCUBufG + off : 0;
            const uint8_t* B = info.m_pMCUBufB ? info.m_pMCUBufB + off : 0;

            int gx = mx * info.m_MCUWidth + bx * 8;
            int gy = my * info.m_MCUHeight + by * 8;

            for (int y = 0; y < 8; y++)
            {
                int py = gy + y;
                if (py >= h) break;
                for (int x = 0; x < 8; x++)
                {
                    int px = gx + x;
                    if (px >= w) break;
                    int idx = y * 8 + x;
                    int luma = (info.m_comps == 1) ? R[idx]
                             : (77 * R[idx] + 150 * G[idx] + 29 * B[idx]) >> 8;
                    out[py * w + px] = (uint8_t)luma;
                }
            }
        }
    }
done:
    *ow = w; *oh = h;
    return 0;
}

static int ref_decode_rgb8(const uint8_t* data, int size, uint8_t* out,
                           int* ow, int* oh)
{
    ref_src_t src = { data, size, 0 };
    pjpeg_image_info_t info;
    if (pjpeg_decode_init(&info, ref_need_bytes, &src, 1))
        return -1;

    int blocks_x = info.m_MCUWidth / 8;
    int blocks_y = info.m_MCUHeight / 8;
    int w = info.m_MCUSPerRow * blocks_x;
    int h = info.m_MCUSPerCol * blocks_y;

    for (int my = 0; my < info.m_MCUSPerCol; my++)
    for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
    {
        int status = pjpeg_decode_mcu();
        if (status == PJPG_NO_MORE_BLOCKS) goto done;
        if (status) return -1;

        for (int by = 0; by < blocks_y; by++)
        for (int bx = 0; bx < blocks_x; bx++)
        {
            int block = by * blocks_x + bx;
            int off = (info.m_scanType == PJPG_YH1V2)
                    ? (block ? 128 : 0) : block * 64;
            int gx = mx * blocks_x + bx;
            int gy = my * blocks_y + by;
            const uint8_t* R = info.m_pMCUBufR + off;
            const uint8_t* G = (info.m_comps == 1) ? R : info.m_pMCUBufG + off;
            const uint8_t* B = (info.m_comps == 1) ? R : info.m_pMCUBufB + off;
            int o = (gy * w + gx) * 3;
            out[o + 0] = R[0];
            out[o + 1] = G[0];
            out[o + 2] = B[0];
        }
    }
done:
    *ow = w; *oh = h;
    return 0;
}

static int ref_decode_luma8(const uint8_t* data, int size, uint8_t* out,
                            int aw, int ah)
{
    ref_src_t src = { data, size, 0 };
    pjpeg_image_info_t info;
    if (pjpeg_decode_init(&info, ref_need_bytes, &src, 1))
        return -1;

    int blocks_x = info.m_MCUWidth / 8;
    int blocks_y = info.m_MCUHeight / 8;

    for (int my = 0; my < info.m_MCUSPerCol; my++)
    for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
    {
        int status = pjpeg_decode_mcu();
        if (status == PJPG_NO_MORE_BLOCKS) break;
        if (status) return -1;

        for (int by = 0; by < blocks_y; by++)
        for (int bx = 0; bx < blocks_x; bx++)
        {
            int block = by * blocks_x + bx;
            int off = (info.m_scanType == PJPG_YH1V2)
                    ? (block ? 128 : 0) : block * 64;
            int ax = mx * blocks_x + bx;
            int ay = my * blocks_y + by;
            if (ax >= aw || ay >= ah) continue;
            int luma = (info.m_comps == 1) ? info.m_pMCUBufR[off]
                     : (77 * info.m_pMCUBufR[off] + 150 * info.m_pMCUBufG[off] +
                        29 * info.m_pMCUBufB[off]) >> 8;
            out[ay * aw + ax] = (uint8_t)luma;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* comparison                                                          */
/* ------------------------------------------------------------------ */

#define TEST_SKIP (-1)

static int test_one(const char* name, const uint8_t* jpg, int size)
{
    int fails = 0;

    jpeg_dec_t d;
    int r = jpeg_open(&d, jpg, size, 0);
    if (r != 0)
    {
        if (r == -10 - PJPG_UNSUPPORTED_MODE)
        {
            printf("skip %-28s (progressive JPEG)\n", name);
            return TEST_SKIP;
        }
        printf("%s: open failed (%d)\n", name, r);
        return 1;
    }

    /* full-resolution RGB */
    {
        int w = d.info.m_width, h = d.info.m_height;
        uint8_t* a = malloc((size_t)w * h * 3);
        uint8_t* b = malloc((size_t)w * h * 3);
        if (!a || !b) { free(a); free(b); return 1; }
        memset(a, 0xAA, (size_t)w * h * 3);

        while ((r = jpeg_next(&d)) == 1)
            jpeg_mcu_rgb(&d, a, w, h);
        if (r < 0 || jpeg_finish(&d))
        {
            printf("%s: rgb decode failed\n", name);
            fails++;
        }

        int rw = 0, rh = 0;
        if (ref_decode_rgb(jpg, size, b, &rw, &rh))
        {
            printf("%s: reference rgb failed\n", name);
            fails++;
        }
        else if (rw != w || rh != h)
        {
            printf("%s: rgb dims differ (%dx%d vs %dx%d)\n", name, w, h, rw, rh);
            fails++;
        }
        else if (memcmp(a, b, (size_t)w * h * 3))
        {
            printf("%s: RGB DIFFERS\n", name);
            fails++;
        }
        else
        {
            printf("ok   %-28s rgb   %dx%d\n", name, w, h);
        }
        free(a); free(b);
    }

    /* full-resolution luma */
    {
        jpeg_dec_t d;
        jpeg_open(&d, jpg, size, 0);
        int w = d.info.m_width, h = d.info.m_height;
        uint8_t* a = calloc(1, (size_t)w * h);
        uint8_t* b = calloc(1, (size_t)w * h);
        if (!a || !b) { free(a); free(b); return 1; }

        int r;
        while ((r = jpeg_next(&d)) == 1)
            jpeg_mcu_luma(&d, a, w, h);
        if (r < 0 || jpeg_finish(&d))
        {
            printf("%s: luma decode failed\n", name);
            fails++;
        }

        int rw = 0, rh = 0;
        if (ref_decode_luma(jpg, size, b, &rw, &rh) || rw != w || rh != h)
        {
            printf("%s: reference luma failed\n", name);
            fails++;
        }
        else if (memcmp(a, b, (size_t)w * h))
        {
            printf("%s: LUMA DIFFERS\n", name);
            fails++;
        }
        else
        {
            printf("ok   %-28s luma  %dx%d\n", name, w, h);
        }
        free(a); free(b);
    }

    /* 1/8 block-resolution RGB */
    {
        jpeg_dec_t d;
        jpeg_open(&d, jpg, size, 1);
        int w = d.info.m_MCUSPerRow * d.blocks_x;
        int h = d.info.m_MCUSPerCol * d.blocks_y;
        uint8_t* a = malloc((size_t)w * h * 3);
        uint8_t* b = malloc((size_t)w * h * 3);
        if (!a || !b) { free(a); free(b); return 1; }
        memset(a, 0xAA, (size_t)w * h * 3);

        int r;
        while ((r = jpeg_next(&d)) == 1)
            jpeg_mcu_rgb8(&d, a, w, h);
        if (r < 0 || jpeg_finish(&d))
        {
            printf("%s: rgb8 decode failed\n", name);
            fails++;
        }

        int rw = 0, rh = 0;
        if (ref_decode_rgb8(jpg, size, b, &rw, &rh))
        {
            printf("%s: reference rgb8 failed\n", name);
            fails++;
        }
        else if (rw != w || rh != h)
        {
            printf("%s: rgb8 dims differ (%dx%d vs %dx%d)\n", name, w, h, rw, rh);
            fails++;
        }
        else if (memcmp(a, b, (size_t)w * h * 3))
        {
            printf("%s: RGB8 DIFFERS\n", name);
            fails++;
        }
        else
        {
            printf("ok   %-28s rgb8  %dx%d\n", name, w, h);
        }
        free(a); free(b);
    }

    /* 1/8 luma (lvstack style) */
    {
        jpeg_dec_t d;
        jpeg_open(&d, jpg, size, 1);
        int aw = d.info.m_MCUSPerRow * d.blocks_x;
        int ah = d.info.m_MCUSPerCol * d.blocks_y;
        uint8_t* a = calloc(1, (size_t)aw * ah);
        uint8_t* b = calloc(1, (size_t)aw * ah);
        if (!a || !b) { free(a); free(b); return 1; }

        int r;
        while ((r = jpeg_next(&d)) == 1)
        {
            for (int by = 0; by < d.blocks_y; by++)
            for (int bx = 0; bx < d.blocks_x; bx++)
            {
                const uint8_t* R = jpeg_block(&d, by, bx, 0);
                const uint8_t* G = (d.info.m_comps == 1)
                                 ? R : jpeg_block(&d, by, bx, 1);
                const uint8_t* B = (d.info.m_comps == 1)
                                 ? R : jpeg_block(&d, by, bx, 2);
                int ax = d.mx * d.blocks_x + bx;
                int ay = d.my * d.blocks_y + by;
                if (ax >= aw || ay >= ah || !R || !G || !B) continue;
                a[ay * aw + ax] = (uint8_t)((77 * R[0] + 150 * G[0] +
                                             29 * B[0]) >> 8);
            }
        }
        if (r < 0 || jpeg_finish(&d))
        {
            printf("%s: luma8 decode failed\n", name);
            fails++;
        }

        ref_decode_luma8(jpg, size, b, aw, ah);
        if (memcmp(a, b, (size_t)aw * ah))
        {
            printf("%s: LUMA8 DIFFERS\n", name);
            fails++;
        }
        else
        {
            printf("ok   %-28s luma8 %dx%d\n", name, aw, ah);
        }
        free(a); free(b);
    }

    return fails;
}

static uint8_t* load_file(const char* path, int* out_size)
{
    *out_size = 0;

    FILE* f = fopen(path, "rb");
    if (!f)
        return 0;

    if (fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return 0;
    }
    long size = ftell(f);
    if (size < 4 || size > 64 * 1024 * 1024)
    {
        fclose(f);
        return 0;
    }
    rewind(f);

    uint8_t* buf = malloc((size_t)size);
    if (!buf)
    {
        fclose(f);
        return 0;
    }

    size_t got = fread(buf, 1, (size_t)size, f);
    fclose(f);

    if (got != (size_t)size || buf[0] != 0xFF || buf[1] != 0xD8)
    {
        free(buf);
        return 0;
    }

    *out_size = (int)size;
    return buf;
}

int main(int argc, char** argv)
{
    int fails = 0;
    int skipped = 0;

    if (argc > 1)
    {
        for (int i = 1; i < argc; i++)
        {
            int size = 0;
            uint8_t* data = load_file(argv[i], &size);
            if (!data)
            {
                printf("skip %-28s (not a readable JPEG)\n", argv[i]);
                skipped++;
                continue;
            }
            int rc = test_one(argv[i], data, size);
            if (rc == TEST_SKIP)
                skipped++;
            else if (rc > 0)
                fails += rc;
            free(data);
        }
    }
    else
    {
        int rc = test_one("fixture 160x120", rj_test_jpeg, RJ_TEST_JPEG_SIZE);
        if (rc == TEST_SKIP) skipped++; else if (rc > 0) fails += rc;

        rc = test_one("fixture 320x240", rj_test_jpeg_320,
                      RJ_TEST_JPEG_320_SIZE);
        if (rc == TEST_SKIP) skipped++; else if (rc > 0) fails += rc;
    }

    if (skipped)
        printf("\n%d input(s) skipped\n", skipped);

    if (fails)
    {
        printf("\nFAILURES: %d\n", fails);
        return 1;
    }

    printf("\nall tests passed\n");
    return 0;
}
