#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

#include "picojpeg.h"

#ifndef HAS_LUMA_ONLY
#define HAS_LUMA_ONLY 0
#endif
#ifndef USE_LUMA_ONLY
#define USE_LUMA_ONLY 0
#endif

typedef struct { const uint8_t *data; int size; int pos; } src_t;

static unsigned char need(unsigned char *buf, unsigned char buf_size,
                          unsigned char *bytes_read, void *data)
{
    src_t *s = (src_t *)data;
    int left = s->size - s->pos;
    int n = buf_size;
    if (n > left) n = left;
    if (n < 0) n = 0;
    if (n) memcpy(buf, s->data + s->pos, n);
    s->pos += n;
    *bytes_read = (unsigned char)n;
    return 0;
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static int decode(const uint8_t *data, int size, int reduce,
                  uint32_t *sum_out, uint64_t *hash_out,
                  int *w_out, int *h_out)
{
    src_t src = { data, size, 0 };
    pjpeg_image_info_t info;

#if HAS_LUMA_ONLY
    pjpeg_set_luma_only(USE_LUMA_ONLY);
#endif

    unsigned char st = pjpeg_decode_init(&info, need, &src,
                                         (unsigned char)reduce);
    if (st) {
        printf("init error %d\n", st);
        return -1;
    }

    int mw = info.m_MCUWidth, mh = info.m_MCUHeight;
    int bx = mw / 8, by = mh / 8;
    uint32_t sum = 0;
    uint64_t hash = 1469598103934665603ULL;
    int stop = 0;

    for (int my = 0; my < info.m_MCUSPerCol && !stop; my++) {
        for (int mx = 0; mx < info.m_MCUSPerRow && !stop; mx++) {
            st = pjpeg_decode_mcu();
            if (st == PJPG_NO_MORE_BLOCKS) { stop = 1; break; }
            if (st) { printf("mcu error %d\n", st); return -2; }

            for (int byi = 0; byi < by; byi++) {
                for (int bxi = 0; bxi < bx; bxi++) {
                    int block = byi * bx + bxi;
                    int off = (info.m_scanType == PJPG_YH1V2)
                            ? (block ? 128 : 0) : block * 64;

                    if (reduce) {
                        int r = info.m_pMCUBufR[off];
                        sum += r;
                        hash = (hash ^ (uint8_t)r) * 1099511628211ULL;
                    } else {
                        for (int y = 0; y < 8; y++) {
                            for (int x = 0; x < 8; x++) {
                                int idx = off + y * 8 + x;
                                int r = info.m_pMCUBufR[idx];
                                int g = info.m_pMCUBufG ? info.m_pMCUBufG[idx] : r;
                                int b = info.m_pMCUBufB ? info.m_pMCUBufB[idx] : r;
                                int v = (77 * r + 150 * g + 29 * b) >> 8;
                                sum += v;
                                hash = (hash ^ (uint8_t)v) * 1099511628211ULL;
                            }
                        }
                    }
                }
            }
        }
    }

    *sum_out = sum;
    *hash_out = hash;
    *w_out = info.m_width;
    *h_out = info.m_height;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        printf("usage: %s file.jpg iterations\n", argv[0]);
        return 1;
    }

    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = (uint8_t *)malloc(n);
    if (!data) return 1;
    if (fread(data, 1, n, f) != (size_t)n) return 1;
    fclose(f);

    int iters = atoi(argv[2]);
    for (int reduce = 0; reduce < 2; reduce++) {
        double best = 1e9;
        uint32_t sum = 0;
        uint64_t hash = 0;
        int w = 0, h = 0;

        for (int i = 0; i < iters; i++) {
            double t0 = now_ms();
            if (decode(data, (int)n, reduce, &sum, &hash, &w, &h) != 0)
                return 1;
            double t1 = now_ms();
            if (t1 - t0 < best) best = t1 - t0;
        }

        printf("%s: %8.2f ms  %dx%d  sum=%u hash=%016llx luma=%d\n",
               reduce ? "1/8 " : "full",
               best, w, h, sum, (unsigned long long)hash,
               (int)USE_LUMA_ONLY);
    }

    free(data);
    return 0;
}
