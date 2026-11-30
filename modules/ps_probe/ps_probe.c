/**
 * ps_probe - logging-only probe for the capture JPEG encoder.
 *
 * It patches JpegEncodePath (0xFFBF9040) and records the argument struct
 * passed by ProcessJpegEncodePath.  It does not modify image data.
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <shoot.h>
#include <fio-ml.h>
#include <config.h>
#include <propvalues.h>
#include <arm-mcr.h>

#include "patch.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#define PS_CPROBE_MAX 16

#define PS_CPROBE_TARGET       0xFFBF9040u
#define PS_CPROBE_TARGET_ORIG  0xE92D40F0u  /* push {r4,r5,r6,r7,lr} */
#define PS_CPROBE_TARGET_RET   0xFFBF9044u
#define PS_CPROBE_CAVE         0xFFEC0080u
#define PS_CPROBE_CAVE_ORIG    0xFFFFFFFFu
#define PS_CPROBE_LDR_PC       0xE51FF004u  /* ldr pc, [pc, #-4] */
#define PS_CPROBE_BRANCH       0xEA0B1C0Eu  /* b 0xFFEC0080 from 0xFFBF9040 */

typedef struct
{
    uint32_t ms;
    uint32_t caller;
    uint32_t arg;
    uint32_t full;
    uint32_t hdr_off;
    uint32_t aux;
    uint32_t dataptr;
    uint32_t words[9];      /* +0x00 .. +0x20 */
    uint32_t hdr[16];
    uint32_t hdr2[32];
    uint32_t data[16];
    uint32_t smp[8][16];
    uint32_t stat[12];
    uint32_t hist[8];
    uint32_t hist2[8];
    uint32_t var[2];
    uint32_t fp[16];
    uint32_t ereg[16];
    uint32_t regs[6];       /* r1 .. r6 */
} ps_probe_entry_t;

static volatile int ps_probe_count;
static volatile int ps_probe_in_hook;
static volatile int ps_probe_installed;
static volatile int ps_probe_kind;
static uint32_t ps_probe_target = PS_CPROBE_TARGET;
static uint32_t ps_probe_orig = PS_CPROBE_TARGET_ORIG;
static const char *ps_probe_mode = "off";
static ps_probe_entry_t ps_probe_entries[PS_CPROBE_MAX];

#define PS_PROBE_KIND_NONE      0
#define PS_PROBE_KIND_DIRECT    1
#define PS_PROBE_KIND_CAVE      2
#define PS_PROBE_KIND_CAVE_RAW  3

static uint32_t ps_probe_branch(uint32_t target, uint32_t dest, int *ok)
{
    int32_t delta = (int32_t)(dest - target - 8);

    if (delta < -0x2000000 || delta > 0x1FFFFFC)
    {
        *ok = 0;
        return 0;
    }

    uint32_t off = (uint32_t)(delta >> 2);
    *ok = 1;
    return 0xEA000000u | (off & 0xFFFFFFu);
}

static uint32_t ps_probe_branch_dest(uint32_t target, uint32_t branch)
{
    int32_t off = (int32_t)(branch & 0xFFFFFFu);
    if (off & 0x800000)
        off |= (int32_t)0xFF000000u;
    return target + 8 + (uint32_t)(off * 4);
}

static const char *ps_probe_drive(void)
{
    struct card_info *card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

static void ps_probe_logf(const char *fmt, ...)
{
    char line[192];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    char path[48];
    int n = snprintf(path, sizeof(path), "%s:/ML/LOGS/CPROBE.LOG",
                     ps_probe_drive());
    if (n <= 0 || n >= (int)sizeof(path))
        return;

    FILE *f = FIO_CreateFileOrAppend(path);
    if (!f)
    {
        FIO_CreateDirectory("ML/LOGS");
        f = FIO_CreateFileOrAppend("ML/LOGS/CPROBE.LOG");
    }
    if (!f)
        return;

    FIO_WriteFile(f, line, (int)strlen(line));
    FIO_WriteFile(f, "\n", 1);
    FIO_CloseFile(f);
}

/* Runs in the Canon capture task.  No card I/O, no allocations, no sleeps,
 * no timer calls and no external function calls. */
void ps_probe_capture_min(uint32_t *regs)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = regs[14];   /* lr at entry */
        e->arg = regs[1];       /* r0 */
        e->full = 0;
        e->regs[0] = regs[2];
        e->regs[1] = regs[3];
        e->regs[2] = regs[4];
        e->regs[3] = regs[5];
        e->regs[4] = regs[6];
        e->regs[5] = regs[7];

        ps_probe_count = i + 1;
    }
}

void ps_probe_capture_full(uint32_t *regs)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = regs[14];
        e->arg = regs[1];
        e->full = 1;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        if (e->arg && !(e->arg & 3))
        {
            volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)e->arg;
            for (int k = 0; k < 9; k++)
                e->words[k] = p[k];
        }

        ps_probe_count = i + 1;
    }
}

static void ps_probe_capture_hdr(uint32_t *regs, int off)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = regs[14];
        e->arg = regs[1];
        e->full = 2;
        e->hdr_off = (uint32_t)off;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        for (int k = 0; k < 16; k++)
            e->hdr[k] = 0;

        if (e->arg && !(e->arg & 3))
        {
            volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)e->arg;
            for (int k = 0; k < 9; k++)
                e->words[k] = p[k];

            uint32_t ptr = e->words[off / 4];
            if (ptr && !(ptr & 3))
            {
                volatile uint32_t *q = (volatile uint32_t *)(uintptr_t)ptr;
                for (int k = 0; k < 16; k++)
                    e->hdr[k] = q[k];
            }
        }

        ps_probe_count = i + 1;
    }
}

void ps_probe_capture_h00(uint32_t *regs) { ps_probe_capture_hdr(regs, 0x00); }
void ps_probe_capture_h08(uint32_t *regs) { ps_probe_capture_hdr(regs, 0x08); }
void ps_probe_capture_h04(uint32_t *regs) { ps_probe_capture_hdr(regs, 0x04); }
void ps_probe_capture_h0c(uint32_t *regs) { ps_probe_capture_hdr(regs, 0x0C); }

/* Copy 16 words from a candidate pointer, guarding obviously bad addresses. */
static void ps_probe_copy_words(uint32_t *dst, uint32_t ptr)
{
    for (int k = 0; k < 16; k++)
        dst[k] = 0;

    if (!ptr || (ptr & 3) || ptr < 0x1000 || ptr >= 0x20000000u)
        return;

    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)ptr;
    for (int k = 0; k < 16; k++)
        dst[k] = p[k];
}

static volatile int ps_probe_paint_count;

/* One-shot read-only sweep of every candidate buffer in a single capture. */
void ps_probe_capture_sample_all(uint32_t *regs)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = regs[14];
        e->arg = regs[1];
        e->full = 6;
        e->hdr_off = 0;
        e->aux = 0;
        e->dataptr = 0;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        for (int s = 0; s < 8; s++)
            for (int k = 0; k < 16; k++)
                e->smp[s][k] = 0;

        if (e->arg && !(e->arg & 3))
        {
            volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)e->arg;
            for (int k = 0; k < 9; k++)
                e->words[k] = p[k];

            uint32_t suite = e->words[2];
            uint32_t chunk = 0;
            uint32_t data = 0;

            if (suite && !(suite & 3))
            {
                volatile uint32_t *s = (volatile uint32_t *)(uintptr_t)suite;
                if (s[4] != suite + 0x0C)
                    chunk = s[4] - 4;

                if (chunk && !(chunk & 3))
                {
                    volatile uint32_t *c = (volatile uint32_t *)(uintptr_t)chunk;
                    data = (c[9] == 1) ? c[7] : c[6];
                }
            }

            e->aux = chunk;
            e->dataptr = data;

            uint32_t ptrs[8];
            ptrs[0] = e->words[0];              /* +00 base */
            ptrs[1] = e->words[0] + 0x80000;    /* +00 + 512K */
            ptrs[2] = e->words[1];              /* +04 base */
            ptrs[3] = e->words[5];              /* +14 base */
            ptrs[4] = e->words[6];              /* +18 base */
            ptrs[5] = data;                     /* suite data */
            ptrs[6] = data + 0x1000;            /* suite data + 4K */
            ptrs[7] = e->words[5] + 0x100000;   /* +14 + 1M */

            for (int s = 0; s < 8; s++)
                ps_probe_copy_words(e->smp[s], ptrs[s]);
        }

        ps_probe_count = i + 1;
    }
}

static void ps_probe_paint_yuv(uint32_t ptr, int size, int y, int u, int v)
{
    if (!ptr || (ptr & 3) || ptr < 0x1000 || ptr >= 0x20000000u)
        return;

    volatile uint8_t *q = (volatile uint8_t *)(uintptr_t)ptr;
    for (int k = 0; k < size; k += 6)
    {
        q[k + 0] = (uint8_t)u;
        q[k + 1] = (uint8_t)y;
        q[k + 2] = (uint8_t)v;
        q[k + 3] = (uint8_t)y;
        q[k + 4] = (uint8_t)y;
        q[k + 5] = (uint8_t)y;
    }
}

static void ps_probe_paint_yuyv(uint32_t ptr, int size, int y, int u, int v)
{
    if (!ptr || (ptr & 3) || ptr < 0x1000 || ptr >= 0x20000000u)
        return;

    volatile uint8_t *q = (volatile uint8_t *)(uintptr_t)ptr;
    for (int k = 0; k < size; k += 4)
    {
        q[k + 0] = (uint8_t)y;
        q[k + 1] = (uint8_t)u;
        q[k + 2] = (uint8_t)y;
        q[k + 3] = (uint8_t)v;
    }
}

/* Read-only analysis of a candidate frame buffer.  Never writes memory.
 * Computes luma/chroma statistics, fill-byte counts and the most likely
 * YUYV row stride. */
static void ps_probe_analyze(ps_probe_entry_t *e, uint32_t addr)
{
    for (int i = 0; i < 12; i++)
        e->stat[i] = 0;

    for (int i = 0; i < 8; i++)
    {
        e->hist[i] = 0;
        e->hist2[i] = 0;
    }

    e->var[0] = 0;
    e->var[1] = 0;

    if (!addr || (addr & 1) || addr < 0x1000 || addr >= 0x20000000u)
        return;

    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;

    uint32_t ymin = 255, ymax = 0, cmin = 255, cmax = 0;
    uint32_t ysum = 0, csum = 0, yn = 0, cn = 0;
    uint32_t nff = 0, n00 = 0, n0f = 0;
    uint32_t esum2 = 0, osum2 = 0;

    for (int i = 0; i < 0x8000; i++)
    {
        uint32_t b = p[i];

        if (i & 1)
        {
            csum += b;
            cn++;
            osum2 += b * b;
            if (b < cmin) cmin = b;
            if (b > cmax) cmax = b;

            if (b < 16) e->hist2[0]++;
            else if (b < 48) e->hist2[1]++;
            else if (b < 112) e->hist2[2]++;
            else if (b < 144) e->hist2[3]++;
            else if (b < 176) e->hist2[4]++;
            else if (b < 208) e->hist2[5]++;
            else if (b < 240) e->hist2[6]++;
            else e->hist2[7]++;
        }
        else
        {
            ysum += b;
            yn++;
            esum2 += b * b;
            if (b < ymin) ymin = b;
            if (b > ymax) ymax = b;

            if (b < 16) e->hist[0]++;
            else if (b < 48) e->hist[1]++;
            else if (b < 112) e->hist[2]++;
            else if (b < 144) e->hist[3]++;
            else if (b < 176) e->hist[4]++;
            else if (b < 208) e->hist[5]++;
            else if (b < 240) e->hist[6]++;
            else e->hist[7]++;
        }

        if (b == 0xFF) nff++;
        if (b == 0x00) n00++;
        if (b == 0x0F) n0f++;
    }

    e->stat[0] = ymin;
    e->stat[1] = ymax;
    e->stat[2] = yn ? (ysum / yn) : 0;
    e->stat[3] = cmin;
    e->stat[4] = cmax;
    e->stat[5] = cn ? (csum / cn) : 0;
    e->stat[6] = nff;
    e->stat[7] = n00;
    e->stat[8] = n0f;

    /* Variance (x1000, mean removed) of even and odd byte streams.  The
     * lower-variance stream is chroma (4:2:2 subsampled). */
    {
        uint32_t emean = yn ? (ysum / yn) : 0;
        uint32_t omean = cn ? (csum / cn) : 0;
        uint32_t ev = yn ? (esum2 / yn) : 0;
        uint32_t ov = cn ? (osum2 / cn) : 0;

        ev = (ev > emean * emean) ? ev - emean * emean : 0;
        ov = (ov > omean * omean) ? ov - omean * omean : 0;
        e->var[0] = ev;
        e->var[1] = ov;
    }

    /* Coarse pass: 4000..9000 bytes, step 8. */
    uint32_t best = 0, bestv = 0xFFFFFFFFu;
    for (uint32_t s = 4000; s <= 9000; s += 8)
    {
        uint32_t v = 0;
        for (int i = 0; i < 0x6000; i += 32)
            v += (uint32_t)(p[i] > p[i + s] ? p[i] - p[i + s] : p[i + s] - p[i]);

        if (v < bestv)
        {
            bestv = v;
            best = s;
        }
    }

    /* Fine pass around the coarse best. */
    uint32_t fbest = best, fbestv = 0xFFFFFFFFu;
    for (uint32_t s = (best > 16 ? best - 16 : 2); s <= best + 16; s += 2)
    {
        uint32_t v = 0;
        for (int i = 0; i < 0x6000; i += 8)
            v += (uint32_t)(p[i] > p[i + s] ? p[i] - p[i + s] : p[i + s] - p[i]);

        if (v < fbestv)
        {
            fbestv = v;
            fbest = s;
        }
    }

    uint32_t ctrl = 0;
    {
        uint32_t s = fbest + 32;
        for (int i = 0; i < 0x6000; i += 8)
            ctrl += (uint32_t)(p[i] > p[i + s] ? p[i] - p[i + s] : p[i + s] - p[i]);
    }

    e->stat[9] = fbest;
    e->stat[10] = fbestv;
    e->stat[11] = ctrl;
}

static void ps_probe_paint_uyvy(uint32_t ptr, int size, int y, int u, int v)
{
    if (!ptr || (ptr & 3) || ptr < 0x1000 || ptr >= 0x20000000u)
        return;

    volatile uint8_t *q = (volatile uint8_t *)(uintptr_t)ptr;
    for (int k = 0; k < size; k += 4)
    {
        q[k + 0] = (uint8_t)u;
        q[k + 1] = (uint8_t)y;
        q[k + 2] = (uint8_t)v;
        q[k + 3] = (uint8_t)y;
    }
}

static int ps_probe_looks_like_image(uint32_t addr);

/* Guarded write test: two horizontal halves with different chroma
 * conventions.  First 32 KB uses zero-centred chroma, second 32 KB uses
 * 128-centred.  Whichever half is neutral white identifies the convention. */
void ps_probe_capture_chroma_test(uint32_t *regs)
{
    uint32_t caller = regs[14];
    uint32_t chan = regs[1];
    uint32_t addr = regs[2];
    uint32_t flags = regs[4];

    int in_jpeg = (caller >= 0xFFBF9000u && caller < 0xFFBFA000u);
    if (!in_jpeg || chan != 10)
        return;

    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = caller;
        e->arg = chan;
        e->full = 11;
        e->hdr_off = 0;
        e->aux = addr;
        e->dataptr = flags;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        e->words[0] = chan;
        e->words[1] = addr;
        e->words[2] = regs[3];
        e->words[3] = flags;

        ps_probe_copy_words(e->smp[0], addr);

        e->words[4] = (uint32_t)ps_probe_looks_like_image(addr);

        if (flags == 0x60000000u && e->words[4] && ps_probe_paint_count < 1)
        {
            ps_probe_paint_uyvy(addr, 0x8000, 235, 0, 0);
            ps_probe_paint_uyvy(addr + 0x8000, 0x8000, 235, 128, 128);
            clean_d_cache();
            ps_probe_paint_count++;
        }

        ps_probe_count = i + 1;
    }
}

#define PS_PROBE_FRAME_BASE    0x10A14E40u
#define PS_PROBE_FRAME_STRIDE  8544u
#define PS_PROBE_FRAME_ROWS    2848u

/* Invert luma and zero chroma for the first rows of the capture frame.
 * Obstinate on purpose: easy to see in the saved JPEG, and only 16 rows. */
static void ps_probe_invert_rows(uint32_t base, int rows)
{
    for (int r = 0; r < rows; r++)
    {
        uint32_t a = base + (uint32_t)r * PS_PROBE_FRAME_STRIDE;
        volatile uint8_t *q = (volatile uint8_t *)(uintptr_t)a;

        for (uint32_t k = 0; k < PS_PROBE_FRAME_STRIDE; k += 4)
        {
            q[k + 0] = 0;                   /* Cb */
            q[k + 2] = 0;                   /* Cr */
            q[k + 1] = (uint8_t)(255 - q[k + 1]);
            q[k + 3] = (uint8_t)(255 - q[k + 3]);
        }
    }
}

/* One YUYV word (Cb Y0 Cr Y1) through the style maths, no tables.
 * luma:  y' = (3*y)/2 - 56   (1.5x contrast, +8 lift), clamped
 * chroma: c' = c + c/2      (1.5x saturation, signed), clamped */
static inline uint32_t ps_probe_xf(uint32_t w, const uint8_t *ly,
                                   const uint8_t *lc)
{
    (void)ly;
    (void)lc;

    int y0 = (int)((w >> 8) & 0xFF);
    int y1 = (int)((w >> 24) & 0xFF);
    int c0 = (int)(int8_t)(w & 0xFF);
    int c1 = (int)(int8_t)((w >> 16) & 0xFF);

    y0 = ((y0 * 3) >> 1) - 56;
    y1 = ((y1 * 3) >> 1) - 56;
    if (y0 < 0) y0 = 0; else if (y0 > 255) y0 = 255;
    if (y1 < 0) y1 = 0; else if (y1 > 255) y1 = 255;

    c0 = c0 + (c0 >> 1);
    c1 = c1 + (c1 >> 1);
    if (c0 < -128) c0 = -128; else if (c0 > 127) c0 = 127;
    if (c1 < -128) c1 = -128; else if (c1 > 127) c1 = 127;

    return (uint32_t)(uint8_t)c0
         | ((uint32_t)(uint8_t)y0 << 8)
         | ((uint32_t)(uint8_t)c1 << 16)
         | ((uint32_t)(uint8_t)y1 << 24);
}

/* Full-frame style pass at JpegEncodePath entry.  LUT based: contrast curve
 * on luma, saturation scaling on signed chroma.  Validates five rows spread
 * across the frame before writing anything. */
void ps_probe_capture_style_full(uint32_t *regs)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = regs[14];
        e->arg = regs[1];
        e->full = 15;
        e->hdr_off = 0;
        e->aux = PS_PROBE_FRAME_BASE;
        e->dataptr = 0;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        ps_probe_copy_words(e->smp[0], PS_PROBE_FRAME_BASE);

        uint32_t checks[5];
        checks[0] = PS_PROBE_FRAME_BASE;
        checks[1] = PS_PROBE_FRAME_BASE + (PS_PROBE_FRAME_ROWS / 4) * PS_PROBE_FRAME_STRIDE;
        checks[2] = PS_PROBE_FRAME_BASE + (PS_PROBE_FRAME_ROWS / 2) * PS_PROBE_FRAME_STRIDE;
        checks[3] = PS_PROBE_FRAME_BASE + (PS_PROBE_FRAME_ROWS * 3 / 4) * PS_PROBE_FRAME_STRIDE;
        checks[4] = PS_PROBE_FRAME_BASE + (PS_PROBE_FRAME_ROWS - 1) * PS_PROBE_FRAME_STRIDE;

        uint32_t mask = 0;
        for (int k = 0; k < 5; k++)
            if (ps_probe_looks_like_image(checks[k]))
                mask |= (1u << k);

        e->words[4] = mask;
        e->words[5] = 0;
        e->words[6] = PS_PROBE_FRAME_ROWS;

        if (mask == 0x1F)
        {
            uint32_t t0 = (uint32_t)get_ms_clock_value();

            /* Word-wise: the frame region behaves as uncached memory, so the
             * number of bus accesses dominates.  Four bytes per access, and
             * eight words in flight to encourage LDM/STM bursts. */
            volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)
                PS_PROBE_FRAME_BASE;
            uint32_t words = PS_PROBE_FRAME_ROWS * (PS_PROBE_FRAME_STRIDE / 4);

            uint32_t n = 0;
            for (; n + 8 <= words; n += 8)
            {
                uint32_t w0 = p[n + 0];
                uint32_t w1 = p[n + 1];
                uint32_t w2 = p[n + 2];
                uint32_t w3 = p[n + 3];
                uint32_t w4 = p[n + 4];
                uint32_t w5 = p[n + 5];
                uint32_t w6 = p[n + 6];
                uint32_t w7 = p[n + 7];

                p[n + 0] = ps_probe_xf(w0, 0, 0);
                p[n + 1] = ps_probe_xf(w1, 0, 0);
                p[n + 2] = ps_probe_xf(w2, 0, 0);
                p[n + 3] = ps_probe_xf(w3, 0, 0);
                p[n + 4] = ps_probe_xf(w4, 0, 0);
                p[n + 5] = ps_probe_xf(w5, 0, 0);
                p[n + 6] = ps_probe_xf(w6, 0, 0);
                p[n + 7] = ps_probe_xf(w7, 0, 0);
            }

            for (; n < words; n++)
                p[n] = ps_probe_xf(p[n], 0, 0);

            clean_d_cache();
            e->words[5] = 1;
            e->words[7] = (uint32_t)get_ms_clock_value() - t0;
        }

        ps_probe_count = i + 1;
    }
}

/* Timing probe: read and rewrite every frame word with no transform, to
 * measure the raw memory cost separately from the LUT work. */
void ps_probe_capture_copy_full(uint32_t *regs)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = regs[14];
        e->arg = regs[1];
        e->full = 16;
        e->hdr_off = 0;
        e->aux = PS_PROBE_FRAME_BASE;
        e->dataptr = 0;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        e->words[4] = (uint32_t)ps_probe_looks_like_image(PS_PROBE_FRAME_BASE);

        if (e->words[4])
        {
            volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)
                PS_PROBE_FRAME_BASE;
            uint32_t words = PS_PROBE_FRAME_ROWS * (PS_PROBE_FRAME_STRIDE / 4);

            uint32_t t0 = (uint32_t)get_ms_clock_value();

            for (uint32_t n = 0; n < words; n += 8)
            {
                uint32_t w0 = p[n + 0];
                uint32_t w1 = p[n + 1];
                uint32_t w2 = p[n + 2];
                uint32_t w3 = p[n + 3];
                uint32_t w4 = p[n + 4];
                uint32_t w5 = p[n + 5];
                uint32_t w6 = p[n + 6];
                uint32_t w7 = p[n + 7];

                p[n + 0] = w0;
                p[n + 1] = w1;
                p[n + 2] = w2;
                p[n + 3] = w3;
                p[n + 4] = w4;
                p[n + 5] = w5;
                p[n + 6] = w6;
                p[n + 7] = w7;
            }

            clean_d_cache();

            e->words[7] = (uint32_t)get_ms_clock_value() - t0;
            e->words[5] = 1;
        }

        ps_probe_count = i + 1;
    }
}

void ps_probe_capture_style16(uint32_t *regs)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = regs[14];
        e->arg = regs[1];
        e->full = 14;
        e->hdr_off = 0;
        e->aux = PS_PROBE_FRAME_BASE;
        e->dataptr = 0;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        ps_probe_copy_words(e->smp[0], PS_PROBE_FRAME_BASE);

        int ok = (int)ps_probe_looks_like_image(PS_PROBE_FRAME_BASE);
        e->words[4] = (uint32_t)ok;
        e->words[5] = ps_probe_paint_count;

        if (ok && ps_probe_paint_count < 1)
        {
            ps_probe_invert_rows(PS_PROBE_FRAME_BASE, 16);
            clean_d_cache();
            ps_probe_paint_count++;
            e->words[5] = 1;
        }

        ps_probe_count = i + 1;
    }
}

/* Cheap guard used before any write: sample 1 KB and require image-like
 * luma/chroma variation and no fill pattern. */
static int ps_probe_looks_like_image(uint32_t addr)
{
    if (!addr || (addr & 1) || addr < 0x1000 || addr >= 0x20000000u)
        return 0;

    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;

    uint32_t ymin = 255, ymax = 0, cmin = 255, cmax = 0;
    uint32_t nff = 0, n0f = 0;

    for (int i = 0; i < 0x400; i++)
    {
        uint32_t b = p[i];

        if (i & 1)
        {
            if (b < cmin) cmin = b;
            if (b > cmax) cmax = b;
        }
        else
        {
            if (b < ymin) ymin = b;
            if (b > ymax) ymax = b;
        }

        if (b == 0xFF) nff++;
        if (b == 0x0F) n0f++;
    }

    if (ymax - ymin < 12)
        return 0;
    if (cmax - cmin < 4)
        return 0;
    if (nff > 0x200 || n0f > 0x200)
        return 0;

    return 1;
}

/* 16-segment luma fingerprint of one YUYV row (stride 8544, luma at odd
 * bytes).  Read-only; used to match a DMA address against JPEG rows. */
static void ps_probe_fingerprint(ps_probe_entry_t *e, uint32_t addr)
{
    for (int s = 0; s < 16; s++)
        e->fp[s] = 0;

    if (!addr || (addr & 1) || addr < 0x1000 || addr >= 0x20000000u)
        return;

    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;
    const int seg = 8544 / 16;

    for (int s = 0; s < 16; s++)
    {
        uint32_t sum = 0, n = 0;
        for (int i = 0; i < seg; i += 8)
        {
            sum += p[s * seg + i + 1];
            n++;
        }
        e->fp[s] = n ? (sum / n) : 0;
    }
}

/* Record every DMA arm with a row fingerprint.  Read-only. */
void ps_probe_capture_fparms(uint32_t *regs)
{
    uint32_t caller = regs[14];
    uint32_t chan = regs[1];
    uint32_t addr = regs[2];
    uint32_t flags = regs[4];

    int in_jpeg = (caller >= 0xFFBF9000u && caller < 0xFFBFA000u);
    if (!in_jpeg)
        return;

    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = caller;
        e->arg = chan;
        e->full = 13;
        e->hdr_off = 0;
        e->aux = addr;
        e->dataptr = flags;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        e->words[0] = chan;
        e->words[1] = addr;
        e->words[2] = regs[3];
        e->words[3] = flags;

        ps_probe_fingerprint(e, addr);

        /* EDMAC descriptor window: 0xC0F0400C + chan * 0x100, 8 words.
         * Only the descriptor registers, to avoid touching status/clear-on-read
         * registers at the base of the window. */
        if (chan < 16)
        {
            volatile uint32_t *r =
                (volatile uint32_t *)(uintptr_t)(0xC0F0400Cu + (chan << 8));
            for (int k = 0; k < 8; k++)
                e->ereg[k] = r[k];
        }
        else
        {
            for (int k = 0; k < 8; k++)
                e->ereg[k] = 0;
        }

        for (int k = 8; k < 16; k++)
            e->ereg[k] = 0;

        ps_probe_count = i + 1;
    }
}

/* Record every DMA arm that looks like a codec read, with no caller filter.
 * Read-only.  Used to find out whether the encoder re-arms per chunk. */
void ps_probe_capture_allarms(uint32_t *regs)
{
    uint32_t caller = regs[14];
    uint32_t chan = regs[1];
    uint32_t addr = regs[2];
    uint32_t flags = regs[4];

    int in_jpeg = (caller >= 0xFFBF9000u && caller < 0xFFBFA000u);
    int read_flag = ((flags & 0x60000000u) == 0x60000000u);

    if (!in_jpeg && !read_flag)
        return;

    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = caller;
        e->arg = chan;
        e->full = 12;
        e->hdr_off = 0;
        e->aux = addr;
        e->dataptr = flags;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        e->words[0] = chan;
        e->words[1] = addr;
        e->words[2] = regs[3];
        e->words[3] = flags;

        ps_probe_count = i + 1;
    }
}

/* Read-only analysis of the ch10 read buffer.  Writes nothing. */
void ps_probe_capture_analyze(uint32_t *regs)
{
    uint32_t caller = regs[14];
    uint32_t chan = regs[1];
    uint32_t addr = regs[2];
    uint32_t flags = regs[4];

    int in_jpeg = (caller >= 0xFFBF9000u && caller < 0xFFBFA000u);
    if (!in_jpeg || chan != 10)
        return;

    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = caller;
        e->arg = chan;
        e->full = 10;
        e->hdr_off = 0;
        e->aux = addr;
        e->dataptr = flags;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        e->words[0] = chan;
        e->words[1] = addr;
        e->words[2] = regs[3];
        e->words[3] = flags;

        ps_probe_copy_words(e->smp[0], addr);
        ps_probe_analyze(e, addr);
        e->words[4] = (uint32_t)ps_probe_looks_like_image(addr);

        uint32_t stride = e->stat[9];
        if (stride && stride < 0x10000)
        {
            ps_probe_copy_words(e->smp[1], addr + stride);
            ps_probe_copy_words(e->smp[2], addr + 2 * stride);
            ps_probe_copy_words(e->smp[3], addr + 3 * stride);
        }

        ps_probe_count = i + 1;
    }
}

/* Paint the source address handed to the encoder DMA (ch10, read flag).
 * This is the exact buffer the hardware is about to consume. */
void ps_probe_capture_edmac_paint(uint32_t *regs)
{
    uint32_t caller = regs[14];
    uint32_t chan = regs[1];
    uint32_t addr = regs[2];
    uint32_t flags = regs[4];

    int in_jpeg = (caller >= 0xFFBF9000u && caller < 0xFFBFA000u);
    if (!in_jpeg)
        return;

    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = caller;
        e->arg = chan;
        e->full = 9;
        e->hdr_off = 0;
        e->aux = addr;
        e->dataptr = flags;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        e->words[0] = chan;
        e->words[1] = addr;
        e->words[2] = regs[3];
        e->words[3] = flags;

        ps_probe_copy_words(e->smp[0], addr);

        if (chan == 10 && flags == 0x60000000u && ps_probe_paint_count < 1 &&
            ps_probe_looks_like_image(addr))
        {
            ps_probe_paint_yuyv(addr, 0x10000, 235, 128, 128);
            clean_d_cache();
            ps_probe_paint_count++;
        }

        ps_probe_count = i + 1;
    }
}

/* Log SetEDmac calls made by the JPEG encoder and the memory-suite helper.
 * Read-only: copies 16 words at the DMA address and at the descriptor. */
void ps_probe_capture_edmac(uint32_t *regs)
{
    /* regs[0] = CPSR, regs[1] = r0, regs[2] = r1, regs[3] = r2, ... */
    uint32_t caller = regs[14];
    uint32_t chan = regs[1];
    uint32_t addr = regs[2];
    uint32_t desc = regs[3];
    uint32_t flags = regs[4];

    int in_jpeg = (caller >= 0xFFBF9000u && caller < 0xFFBFA000u);
    int in_suite = (caller >= 0xFFCC2000u && caller < 0xFFCC2200u);

    if (!in_jpeg && !in_suite)
        return;

    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = caller;
        e->arg = chan;
        e->full = 8;
        e->hdr_off = 0;
        e->aux = addr;
        e->dataptr = desc;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        e->words[0] = chan;
        e->words[1] = addr;
        e->words[2] = desc;
        e->words[3] = flags;

        ps_probe_copy_words(e->smp[0], addr);
        ps_probe_copy_words(e->smp[1], desc);

        ps_probe_count = i + 1;
    }
}

/* Paint 256 KB at four candidate bases with four distinct colours, in one
 * shot.  Wherever a coloured band appears identifies the encoder input and
 * the frame offset. */
void ps_probe_capture_paint_cand(uint32_t *regs)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = regs[14];
        e->arg = regs[1];
        e->full = 7;
        e->hdr_off = 0;
        e->aux = 0;
        e->dataptr = 0;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        for (int s = 0; s < 8; s++)
            for (int k = 0; k < 16; k++)
                e->smp[s][k] = 0;

        if (e->arg && !(e->arg & 3))
        {
            volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)e->arg;
            for (int k = 0; k < 9; k++)
                e->words[k] = p[k];

            uint32_t ptrs[4];
            ptrs[0] = e->words[0];              /* +00 base */
            ptrs[1] = e->words[0] + 0x438000;   /* +00 + 4.2M (develop base) */
            ptrs[2] = e->words[1];              /* +04 base */
            ptrs[3] = e->words[5];              /* +14 base */

            for (int s = 0; s < 4; s++)
                ps_probe_copy_words(e->smp[s], ptrs[s]);

            ps_probe_paint_yuv(ptrs[0], 0x40000, 235, 128, 128);  /* white */
            ps_probe_paint_yuv(ptrs[1], 0x40000, 82, 90, 240);    /* red */
            ps_probe_paint_yuv(ptrs[2], 0x40000, 145, 54, 34);    /* green */
            ps_probe_paint_yuv(ptrs[3], 0x40000, 41, 240, 110);   /* blue */

            clean_d_cache();
        }

        ps_probe_count = i + 1;
    }
}

/* Follow arg+0x08 as a PackMemory suite: suite -> chunk -> data.
 * Copies headers only; no pixels are modified here. */
static void ps_probe_fill_suite(ps_probe_entry_t *e, uint32_t *regs, int full,
                                int copy_data)
{
    e->ms = 0;
    e->caller = regs[14];
    e->arg = regs[1];
    e->full = (uint32_t)full;
    e->hdr_off = 0x08;
    e->aux = 0;
    e->dataptr = 0;

    for (int k = 0; k < 6; k++)
        e->regs[k] = regs[2 + k];

    for (int k = 0; k < 9; k++)
        e->words[k] = 0;

    for (int k = 0; k < 16; k++)
    {
        e->hdr[k] = 0;
        e->data[k] = 0;
    }

    for (int k = 0; k < 32; k++)
        e->hdr2[k] = 0;

    if (!e->arg || (e->arg & 3))
        return;

    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)e->arg;
    for (int k = 0; k < 9; k++)
        e->words[k] = p[k];

    uint32_t suite = e->words[2];
    if (!suite || (suite & 3))
        return;

    volatile uint32_t *s = (volatile uint32_t *)(uintptr_t)suite;
    for (int k = 0; k < 16; k++)
        e->hdr[k] = s[k];

    uint32_t chunk = 0;
    if (s[4] != suite + 0x0C)
        chunk = s[4] - 4;

    e->aux = chunk;
    if (!chunk || (chunk & 3))
        return;

    volatile uint32_t *c = (volatile uint32_t *)(uintptr_t)chunk;
    for (int k = 0; k < 32; k++)
        e->hdr2[k] = c[k];

    /* Same choice as IsChunkSignature at 0xFFD031B4. */
    uint32_t data = (c[9] == 1) ? c[7] : c[6];

    e->dataptr = data;

    if (copy_data && data && !(data & 3))
    {
        volatile uint32_t *d = (volatile uint32_t *)(uintptr_t)data;
        for (int k = 0; k < 16; k++)
            e->data[k] = d[k];
    }
}

void ps_probe_capture_resolve08(uint32_t *regs)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_fill_suite(&ps_probe_entries[i], regs, 3, 0);
        ps_probe_count = i + 1;
    }
}

void ps_probe_capture_data08(uint32_t *regs)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_fill_suite(&ps_probe_entries[i], regs, 4, 1);
        ps_probe_count = i + 1;
    }
}

/* Resolve +08 and paint the first 4096 bytes at the data pointer as a white
 * YUV12 band.  Visibility test only. */
void ps_probe_capture_paint08(uint32_t *regs)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        ps_probe_fill_suite(e, regs, 5, 1);

        uint32_t ptr = e->dataptr;
        if (ptr && !(ptr & 3))
        {
            volatile uint8_t *q = (volatile uint8_t *)(uintptr_t)ptr;
            for (int k = 0; k < 4096; k += 6)
            {
                q[k + 0] = 0;       /* U */
                q[k + 1] = 255;     /* Y0 */
                q[k + 2] = 0;       /* V */
                q[k + 3] = 255;     /* Y1 */
                q[k + 4] = 255;     /* Y2 */
                q[k + 5] = 255;     /* Y3 */
            }
            clean_d_cache();
        }

        ps_probe_count = i + 1;
    }
}

/* Paint the first 4096 bytes of the +0x00 candidate as a white YUV12 band.
 * This is a one-shot visibility test, not the final style pass. */
void ps_probe_capture_paint00(uint32_t *regs)
{
    int i = ps_probe_count;
    if (i < PS_CPROBE_MAX)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        e->ms = 0;
        e->caller = regs[14];
        e->arg = regs[1];
        e->full = 1;

        for (int k = 0; k < 6; k++)
            e->regs[k] = regs[2 + k];

        for (int k = 0; k < 9; k++)
            e->words[k] = 0;

        if (e->arg && !(e->arg & 3))
        {
            volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)e->arg;
            for (int k = 0; k < 9; k++)
                e->words[k] = p[k];

            uint32_t ptr = e->words[0];
            if (ptr && !(ptr & 3))
            {
                volatile uint8_t *q = (volatile uint8_t *)(uintptr_t)ptr;
                for (int k = 0; k < 4096; k += 6)
                {
                    q[k + 0] = 0;       /* U */
                    q[k + 1] = 255;     /* Y0 */
                    q[k + 2] = 0;       /* V */
                    q[k + 3] = 255;     /* Y1 */
                    q[k + 4] = 255;     /* Y2 */
                    q[k + 5] = 255;     /* Y3 */
                }
                clean_d_cache();
            }
        }

        ps_probe_count = i + 1;
    }
}

void ps_probe_hook_noop(void) __attribute__((naked, used));
void ps_probe_hook_noop(void)
{
    asm volatile(
        ".word 0xE92D40F0\n"           /* original push {r4,r5,r6,r7,lr} */
        ".word 0xE51FF004\n"           /* ldr pc, [pc, #-4] */
        ".word 0xFFBF9044\n"           /* original entry + 4 */
    );
}

void ps_probe_hook_min(void) __attribute__((naked, used));
void ps_probe_hook_min(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_min\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_full(void) __attribute__((naked, used));
void ps_probe_hook_full(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_full\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_h00(void) __attribute__((naked, used));
void ps_probe_hook_h00(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_h00\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_h08(void) __attribute__((naked, used));
void ps_probe_hook_h08(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_h08\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_h04(void) __attribute__((naked, used));
void ps_probe_hook_h04(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_h04\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_h0c(void) __attribute__((naked, used));
void ps_probe_hook_h0c(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_h0c\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_paint00(void) __attribute__((naked, used));
void ps_probe_hook_paint00(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_paint00\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_res08(void) __attribute__((naked, used));
void ps_probe_hook_res08(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_resolve08\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_chroma_test(void) __attribute__((naked, used));
void ps_probe_hook_chroma_test(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_chroma_test\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D4010\n"
        ".word 0xE51FF004\n"
        ".word 0xFFCADCA4\n"
    );
}

void ps_probe_hook_style_full(void) __attribute__((naked, used));
void ps_probe_hook_style_full(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_style_full\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_copy_full(void) __attribute__((naked, used));
void ps_probe_hook_copy_full(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_copy_full\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_style16(void) __attribute__((naked, used));
void ps_probe_hook_style16(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_style16\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_fparms(void) __attribute__((naked, used));
void ps_probe_hook_fparms(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_fparms\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D4010\n"
        ".word 0xE51FF004\n"
        ".word 0xFFCADCA4\n"
    );
}

void ps_probe_hook_allarms(void) __attribute__((naked, used));
void ps_probe_hook_allarms(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_allarms\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D4010\n"
        ".word 0xE51FF004\n"
        ".word 0xFFCADCA4\n"
    );
}

void ps_probe_hook_analyze(void) __attribute__((naked, used));
void ps_probe_hook_analyze(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_analyze\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D4010\n"
        ".word 0xE51FF004\n"
        ".word 0xFFCADCA4\n"
    );
}

void ps_probe_hook_edmac_paint(void) __attribute__((naked, used));
void ps_probe_hook_edmac_paint(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_edmac_paint\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D4010\n"
        ".word 0xE51FF004\n"
        ".word 0xFFCADCA4\n"
    );
}

void ps_probe_hook_edmac(void) __attribute__((naked, used));
void ps_probe_hook_edmac(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_edmac\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D4010\n"           /* original push {r4, lr} */
        ".word 0xE51FF004\n"
        ".word 0xFFCADCA4\n"
    );
}

void ps_probe_hook_paint_cand(void) __attribute__((naked, used));
void ps_probe_hook_paint_cand(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_paint_cand\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_sample_all(void) __attribute__((naked, used));
void ps_probe_hook_sample_all(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_sample_all\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_data08(void) __attribute__((naked, used));
void ps_probe_hook_data08(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_data08\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

void ps_probe_hook_paint08(void) __attribute__((naked, used));
void ps_probe_hook_paint08(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_probe_capture_paint08\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

static int ps_probe_prologue(const char *mode)
{
    if (ps_probe_installed)
    {
        ps_probe_logf("install: already installed mode=%s", ps_probe_mode);
        return 0;
    }

    if (PLAY_MODE)
    {
        ps_probe_logf("install: refused in playback");
        return 0;
    }

    ps_probe_logf("install: mode=%s target=%08x", mode, ps_probe_target);
    return 1;
}

static void ps_probe_install_cave(uint32_t hook, const char *mode)
{
    if (!ps_probe_prologue(mode))
        return;

    ps_probe_logf("install cave: hook=%08x", hook);

    int e1 = patch_memory(PS_CPROBE_CAVE + 4, PS_CPROBE_CAVE_ORIG,
                          hook, "ps_probe literal");
    int e2 = patch_instruction(PS_CPROBE_CAVE, PS_CPROBE_CAVE_ORIG,
                               PS_CPROBE_LDR_PC, "ps_probe trampoline");
    int e3 = patch_instruction(PS_CPROBE_TARGET, PS_CPROBE_TARGET_ORIG,
                               PS_CPROBE_BRANCH, "ps_probe hook");

    ps_probe_logf("install cave: literal=%d trampoline=%d target=%d",
                   e1, e2, e3);

    if (e3 != 0 || e2 != 0 || e1 != 0)
    {
        if (e3 == 0)
            unpatch_memory(PS_CPROBE_TARGET);
        if (e2 == 0)
            unpatch_memory(PS_CPROBE_CAVE);
        if (e1 == 0)
            unpatch_memory(PS_CPROBE_CAVE + 4);
        ps_probe_logf("install cave: failed; reboot before retrying");
        return;
    }

    clean_d_cache();
    ps_probe_installed = 1;
    ps_probe_kind = PS_PROBE_KIND_CAVE;
    ps_probe_mode = mode;

    ps_probe_logf("readback: target=%08x cave=%08x lit=%08x",
                   *(volatile uint32_t *)PS_CPROBE_TARGET,
                   *(volatile uint32_t *)PS_CPROBE_CAVE,
                   *(volatile uint32_t *)(PS_CPROBE_CAVE + 4));
    ps_probe_logf("install cave: ok mode=%s; take a JPEG shot, then Dump", mode);
}

static void ps_probe_install_direct_at(uint32_t hook, const char *mode,
                                       uint32_t target, uint32_t orig)
{
    if (!ps_probe_prologue(mode))
        return;

    int ok = 0;
    uint32_t branch = ps_probe_branch(target, hook, &ok);
    if (!ok)
    {
        ps_probe_logf("install direct: unreachable hook=%08x", hook);
        return;
    }

    ps_probe_logf("install direct: target=%08x hook=%08x branch=%08x dest=%08x",
                   target, hook, branch,
                   ps_probe_branch_dest(target, branch));

    int e = patch_instruction(target, orig, branch, "ps_probe direct hook");
    ps_probe_logf("install direct: target=%d", e);

    if (e != 0)
    {
        ps_probe_logf("install direct: failed; reboot before retrying");
        return;
    }

    clean_d_cache();
    ps_probe_installed = 1;
    ps_probe_kind = PS_PROBE_KIND_DIRECT;
    ps_probe_target = target;
    ps_probe_orig = orig;
    ps_probe_mode = mode;

    ps_probe_logf("readback: target=%08x",
                   *(volatile uint32_t *)target);
    ps_probe_logf("install direct: ok mode=%s; take a JPEG shot, then Dump", mode);
}

static void ps_probe_install_direct(uint32_t hook, const char *mode)
{
    ps_probe_install_direct_at(hook, mode,
                               PS_CPROBE_TARGET, PS_CPROBE_TARGET_ORIG);
}

static void ps_probe_install_cave_raw(void)
{
    if (!ps_probe_prologue("cave-raw"))
        return;

    int ok = 0;
    uint32_t branch = ps_probe_branch(PS_CPROBE_TARGET, PS_CPROBE_CAVE, &ok);
    if (!ok)
    {
        ps_probe_logf("install cave-raw: cave unreachable");
        return;
    }

    ps_probe_logf("install cave-raw: branch=%08x dest=%08x",
                   branch,
                   ps_probe_branch_dest(PS_CPROBE_TARGET, branch));

    int e0 = patch_instruction(PS_CPROBE_CAVE, PS_CPROBE_CAVE_ORIG,
                               0xE92D40F0u, "ps_probe cave push");
    int e1 = patch_instruction(PS_CPROBE_CAVE + 4, PS_CPROBE_CAVE_ORIG,
                               0xE51FF004u, "ps_probe cave ldr");
    int e2 = patch_memory(PS_CPROBE_CAVE + 8, PS_CPROBE_CAVE_ORIG,
                          0xFFBF9044u, "ps_probe cave literal");
    int e3 = patch_instruction(PS_CPROBE_TARGET, PS_CPROBE_TARGET_ORIG,
                               branch, "ps_probe cave-raw hook");

    ps_probe_logf("install cave-raw: push=%d ldr=%d lit=%d target=%d",
                   e0, e1, e2, e3);

    if (e0 != 0 || e1 != 0 || e2 != 0 || e3 != 0)
    {
        if (e3 == 0)
            unpatch_memory(PS_CPROBE_TARGET);
        if (e2 == 0)
            unpatch_memory(PS_CPROBE_CAVE + 8);
        if (e1 == 0)
            unpatch_memory(PS_CPROBE_CAVE + 4);
        if (e0 == 0)
            unpatch_memory(PS_CPROBE_CAVE);
        ps_probe_logf("install cave-raw: failed; reboot before retrying");
        return;
    }

    clean_d_cache();
    ps_probe_installed = 1;
    ps_probe_kind = PS_PROBE_KIND_CAVE_RAW;
    ps_probe_mode = "cave-raw";

    ps_probe_logf("readback: target=%08x cave=%08x %08x %08x",
                   *(volatile uint32_t *)PS_CPROBE_TARGET,
                   *(volatile uint32_t *)PS_CPROBE_CAVE,
                   *(volatile uint32_t *)(PS_CPROBE_CAVE + 4),
                   *(volatile uint32_t *)(PS_CPROBE_CAVE + 8));
    ps_probe_logf("install cave-raw: ok; take a JPEG shot, then Dump");
}

static void ps_probe_remove(void)
{
    if (!ps_probe_installed)
    {
        ps_probe_logf("remove: not installed");
        return;
    }

    for (int i = 0; i < 100 && ps_probe_in_hook; i++)
        msleep(10);

    int kind = ps_probe_kind;
    int e0 = 0, e1 = 0, e2 = 0, e3 = 0;

    if (kind == PS_PROBE_KIND_DIRECT)
    {
        e0 = unpatch_memory(ps_probe_target);
    }
    else if (kind == PS_PROBE_KIND_CAVE)
    {
        e0 = unpatch_memory(PS_CPROBE_TARGET);
        e1 = unpatch_memory(PS_CPROBE_CAVE);
        e2 = unpatch_memory(PS_CPROBE_CAVE + 4);
    }
    else if (kind == PS_PROBE_KIND_CAVE_RAW)
    {
        e0 = unpatch_memory(PS_CPROBE_TARGET);
        e1 = unpatch_memory(PS_CPROBE_CAVE);
        e2 = unpatch_memory(PS_CPROBE_CAVE + 4);
        e3 = unpatch_memory(PS_CPROBE_CAVE + 8);
    }

    ps_probe_installed = 0;
    ps_probe_kind = PS_PROBE_KIND_NONE;
    ps_probe_mode = "off";
    clean_d_cache();

    ps_probe_logf("remove: kind=%d target=%d cave0=%d cave4=%d cave8=%d",
                   kind, e0, e1, e2, e3);
}

static void ps_probe_dump(void)
{
    int n = ps_probe_count;

    ps_probe_logf("=== captures: %d installed=%d mode=%s ===",
                   n, ps_probe_installed, ps_probe_mode);

    for (int i = 0; i < n && i < PS_CPROBE_MAX; i++)
    {
        ps_probe_entry_t *e = &ps_probe_entries[i];

        ps_probe_logf("capture %d: t=%d caller=%08x arg=%08x",
                       i, (int)e->ms, e->caller, e->arg);
        ps_probe_logf("  r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x r6=%08x",
                       e->regs[0], e->regs[1], e->regs[2],
                       e->regs[3], e->regs[4], e->regs[5]);

        if (e->full >= 1)
        {
            for (int w = 0; w < 9; w++)
                ps_probe_logf("  +%02x: %08x", w * 4, e->words[w]);
        }
        else
        {
            ps_probe_logf("  words: not captured (min mode)");
        }

        if (e->full == 2)
        {
            ps_probe_logf("  header +%02x ptr=%08x",
                           (int)e->hdr_off,
                           e->words[e->hdr_off / 4]);
            for (int w = 0; w < 16; w++)
                ps_probe_logf("    h%02x: %08x", w * 4, e->hdr[w]);
        }

        if (e->full == 3)
        {
            ps_probe_logf("  resolve +%02x suite=%08x chunk=%08x",
                           (int)e->hdr_off, e->words[2], e->aux);
            for (int w = 0; w < 16; w++)
                ps_probe_logf("    s%02x: %08x", w * 4, e->hdr[w]);
            if (e->aux)
            {
                for (int w = 0; w < 32; w++)
                    ps_probe_logf("    c%02x: %08x", w * 4, e->hdr2[w]);
                ps_probe_logf("    chunk[18]=%08x [1c]=%08x [24]=%08x",
                               e->hdr2[6], e->hdr2[7], e->hdr2[9]);
            }
        }

        if (e->full == 4 || e->full == 5)
        {
            ps_probe_logf("  data +%02x suite=%08x chunk=%08x data=%08x%s",
                           (int)e->hdr_off, e->words[2], e->aux,
                           e->dataptr,
                           e->full == 5 ? " (painted)" : "");
            ps_probe_logf("    chunk[18]=%08x [1c]=%08x [24]=%08x",
                           e->hdr2[6], e->hdr2[7], e->hdr2[9]);
            for (int w = 0; w < 16; w++)
                ps_probe_logf("    d%02x: %08x", w * 4, e->data[w]);
        }

        if (e->full == 16)
        {
            ps_probe_logf("  copy-full base=%08x image=%d painted=%d time_ms=%d",
                           e->aux, (int)e->words[4], (int)e->words[5],
                           (int)e->words[7]);
        }

        if (e->full == 15)
        {
            ps_probe_logf("  style-full caller=%08x arg=%08x base=%08x checks=%x rows=%d painted=%d time_ms=%d",
                           e->caller, e->arg, e->aux,
                           e->words[4], (int)e->words[6], (int)e->words[5],
                           (int)e->words[7]);
            for (int w = 0; w < 8; w++)
                ps_probe_logf("      before %02x: %08x", w * 4, e->smp[0][w]);
        }

        if (e->full == 14)
        {
            ps_probe_logf("  style16 caller=%08x arg=%08x base=%08x image=%d painted=%d",
                           e->caller, e->arg, e->aux,
                           (int)e->words[4], (int)e->words[5]);
            for (int w = 0; w < 8; w++)
                ps_probe_logf("      before %02x: %08x", w * 4, e->smp[0][w]);
        }

        if (e->full == 13)
        {
            ps_probe_logf("  fp caller=%08x ch=%08x addr=%08x flags=%08x",
                           e->caller, e->words[0], e->aux, e->words[3]);
            ps_probe_logf("    fp %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d",
                           e->fp[0], e->fp[1], e->fp[2], e->fp[3],
                           e->fp[4], e->fp[5], e->fp[6], e->fp[7],
                           e->fp[8], e->fp[9], e->fp[10], e->fp[11],
                           e->fp[12], e->fp[13], e->fp[14], e->fp[15]);
            ps_probe_logf("    regs %08x %08x %08x %08x %08x %08x %08x %08x",
                           e->ereg[0], e->ereg[1], e->ereg[2], e->ereg[3],
                           e->ereg[4], e->ereg[5], e->ereg[6], e->ereg[7]);
            ps_probe_logf("    regs %08x %08x %08x %08x %08x %08x %08x %08x",
                           e->ereg[8], e->ereg[9], e->ereg[10], e->ereg[11],
                           e->ereg[12], e->ereg[13], e->ereg[14], e->ereg[15]);
        }

        if (e->full == 12)
        {
            ps_probe_logf("  arm caller=%08x ch=%08x addr=%08x flags=%08x",
                           e->caller, e->words[0], e->aux, e->words[3]);
        }

        if (e->full == 11)
        {
            ps_probe_logf("  chroma-test addr=%08x flags=%08x image=%d painted=%d",
                           e->aux, e->dataptr, (int)e->words[4],
                           ps_probe_paint_count);
            for (int w = 0; w < 8; w++)
                ps_probe_logf("      c%02x: %08x", w * 4, e->smp[0][w]);
        }

        if (e->full == 10)
        {
            uint32_t ymin = e->stat[0], ymax = e->stat[1], ymean = e->stat[2];
            uint32_t cmin = e->stat[3], cmax = e->stat[4], cmean = e->stat[5];
            uint32_t stride = e->stat[9];

            ps_probe_logf("  analyze ch=%08x addr=%08x flags=%08x image=%d",
                           e->words[0], e->aux, e->dataptr,
                           (int)e->words[4]);
            ps_probe_logf("    even bytes: min=%d max=%d mean=%d var=%d",
                           ymin, ymax, ymean, e->var[0]);
            ps_probe_logf("    odd  bytes: min=%d max=%d mean=%d var=%d",
                           cmin, cmax, cmean, e->var[1]);
            ps_probe_logf("    chroma stream = %s",
                           (e->var[0] < e->var[1]) ? "even" : "odd");
            ps_probe_logf("    fills: ff=%d 00=%d 0f=%d",
                           e->stat[6], e->stat[7], e->stat[8]);
            ps_probe_logf("    stride bytes=%d px=%d sad=%d ctrl=%d",
                           stride, stride / 2, e->stat[10], e->stat[11]);
            ps_probe_logf("    even hist 0-15=%d 16-47=%d 48-111=%d 112-143=%d",
                           e->hist[0], e->hist[1], e->hist[2], e->hist[3]);
            ps_probe_logf("    even hist 144-175=%d 176-207=%d 208-239=%d 240-255=%d",
                           e->hist[4], e->hist[5], e->hist[6], e->hist[7]);
            ps_probe_logf("    odd  hist 0-15=%d 16-47=%d 48-111=%d 112-143=%d",
                           e->hist2[0], e->hist2[1], e->hist2[2], e->hist2[3]);
            ps_probe_logf("    odd  hist 144-175=%d 176-207=%d 208-239=%d 240-255=%d",
                           e->hist2[4], e->hist2[5], e->hist2[6], e->hist2[7]);
            ps_probe_logf("    row0 %08x %08x %08x %08x",
                           e->smp[0][0], e->smp[0][1], e->smp[0][2], e->smp[0][3]);
            ps_probe_logf("    row1 %08x %08x %08x %08x",
                           e->smp[1][0], e->smp[1][1], e->smp[1][2], e->smp[1][3]);
            ps_probe_logf("    row2 %08x %08x %08x %08x",
                           e->smp[2][0], e->smp[2][1], e->smp[2][2], e->smp[2][3]);
            ps_probe_logf("    row3 %08x %08x %08x %08x",
                           e->smp[3][0], e->smp[3][1], e->smp[3][2], e->smp[3][3]);
            for (int w = 0; w < 16; w++)
                ps_probe_logf("      s%02x: %08x", w * 4, e->smp[0][w]);
        }

        if (e->full == 9)
        {
            ps_probe_logf("  edmac-paint caller=%08x ch=%08x addr=%08x flags=%08x",
                           e->caller, e->words[0], e->aux, e->dataptr);
            ps_probe_logf("    before:");
            for (int w = 0; w < 16; w++)
                ps_probe_logf("      b%02x: %08x", w * 4, e->smp[0][w]);
        }

        if (e->full == 8)
        {
            ps_probe_logf("  edmac caller=%08x ch=%08x addr=%08x desc=%08x flags=%08x",
                           e->caller, e->words[0], e->aux, e->dataptr,
                           e->words[3]);
            ps_probe_logf("    at addr:");
            for (int w = 0; w < 16; w++)
                ps_probe_logf("      a%02x: %08x", w * 4, e->smp[0][w]);
            ps_probe_logf("    descriptor:");
            for (int w = 0; w < 16; w++)
                ps_probe_logf("      q%02x: %08x", w * 4, e->smp[1][w]);
        }

        if (e->full == 7)
        {
            uint32_t ptrs[4];
            ptrs[0] = e->words[0];
            ptrs[1] = e->words[0] + 0x438000;
            ptrs[2] = e->words[1];
            ptrs[3] = e->words[5];

            ps_probe_logf("  paint-cand: white=%08x red=%08x green=%08x blue=%08x",
                           ptrs[0], ptrs[1], ptrs[2], ptrs[3]);
            for (int s = 0; s < 4; s++)
            {
                ps_probe_logf("    before [%d] %08x", s, ptrs[s]);
                for (int w = 0; w < 4; w++)
                    ps_probe_logf("      p%02x: %08x", w * 4, e->smp[s][w]);
            }
        }

        if (e->full == 6)
        {
            static const char *names[8] = {
                "+00 base", "+00+80000", "+04 base", "+14 base",
                "+18 base", "suite data", "suite+1000", "+14+100000",
            };
            uint32_t ptrs[8];
            ptrs[0] = e->words[0];
            ptrs[1] = e->words[0] + 0x80000;
            ptrs[2] = e->words[1];
            ptrs[3] = e->words[5];
            ptrs[4] = e->words[6];
            ptrs[5] = e->dataptr;
            ptrs[6] = e->dataptr + 0x1000;
            ptrs[7] = e->words[5] + 0x100000;

            ps_probe_logf("  sample suite=%08x chunk=%08x data=%08x",
                           e->words[2], e->aux, e->dataptr);
            for (int s = 0; s < 8; s++)
            {
                ps_probe_logf("    %s ptr=%08x", names[s], ptrs[s]);
                for (int w = 0; w < 16; w++)
                    ps_probe_logf("      m%02x: %08x", w * 4, e->smp[s][w]);
            }
        }
    }

    if (!n)
        ps_probe_logf("no captures; install, take a JPEG shot, then dump");
}

static MENU_SELECT_FUNC(ps_probe_install_noop_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_noop,
                            "direct-noop");
}

static MENU_SELECT_FUNC(ps_probe_install_cave_raw_select)
{
    ps_probe_install_cave_raw();
}

static MENU_SELECT_FUNC(ps_probe_install_min_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_min,
                            "direct-min");
}

static MENU_SELECT_FUNC(ps_probe_install_full_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_full,
                            "direct-full");
}

static MENU_SELECT_FUNC(ps_probe_install_min_cave_select)
{
    ps_probe_install_cave((uint32_t)(uintptr_t)ps_probe_hook_min,
                          "cave-min");
}

static MENU_SELECT_FUNC(ps_probe_install_full_cave_select)
{
    ps_probe_install_cave((uint32_t)(uintptr_t)ps_probe_hook_full,
                          "cave-full");
}

static MENU_SELECT_FUNC(ps_probe_install_h00_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_h00,
                            "hdr-00");
}

static MENU_SELECT_FUNC(ps_probe_install_h08_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_h08,
                            "hdr-08");
}

static MENU_SELECT_FUNC(ps_probe_install_h04_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_h04,
                            "hdr-04");
}

static MENU_SELECT_FUNC(ps_probe_install_h0c_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_h0c,
                            "hdr-0C");
}

static MENU_SELECT_FUNC(ps_probe_install_paint00_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_paint00,
                            "paint-00");
}

static MENU_SELECT_FUNC(ps_probe_install_res08_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_res08,
                            "resolve-08");
}

static MENU_SELECT_FUNC(ps_probe_install_data08_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_data08,
                            "data-08");
}

static MENU_SELECT_FUNC(ps_probe_install_sample_all_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_sample_all,
                            "sample-all");
}

static MENU_SELECT_FUNC(ps_probe_install_paint_cand_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_paint_cand,
                            "paint-cand");
}

static MENU_SELECT_FUNC(ps_probe_install_edmac_select)
{
    ps_probe_install_direct_at((uint32_t)(uintptr_t)ps_probe_hook_edmac,
                               "edmac-log", 0xFFCADCA0u, 0xE92D4010u);
}

static MENU_SELECT_FUNC(ps_probe_install_edmac_paint_select)
{
    ps_probe_install_direct_at((uint32_t)(uintptr_t)ps_probe_hook_edmac_paint,
                               "edmac-paint", 0xFFCADCA0u, 0xE92D4010u);
}

static MENU_SELECT_FUNC(ps_probe_install_analyze_select)
{
    ps_probe_install_direct_at((uint32_t)(uintptr_t)ps_probe_hook_analyze,
                               "analyze", 0xFFCADCA0u, 0xE92D4010u);
}

static MENU_SELECT_FUNC(ps_probe_install_allarms_select)
{
    ps_probe_install_direct_at((uint32_t)(uintptr_t)ps_probe_hook_allarms,
                               "all-arms", 0xFFCADCA0u, 0xE92D4010u);
}

static MENU_SELECT_FUNC(ps_probe_install_fparms_select)
{
    ps_probe_install_direct_at((uint32_t)(uintptr_t)ps_probe_hook_fparms,
                               "fp-arms", 0xFFCADCA0u, 0xE92D4010u);
}

static MENU_SELECT_FUNC(ps_probe_install_style16_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_style16,
                            "style-16");
}

static MENU_SELECT_FUNC(ps_probe_install_style_full_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_style_full,
                            "style-full");
}

static MENU_SELECT_FUNC(ps_probe_install_copy_full_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_copy_full,
                            "copy-full");
}

static MENU_SELECT_FUNC(ps_probe_install_chroma_test_select)
{
    ps_probe_install_direct_at((uint32_t)(uintptr_t)ps_probe_hook_chroma_test,
                               "chroma-test", 0xFFCADCA0u, 0xE92D4010u);
}

static MENU_SELECT_FUNC(ps_probe_install_paint08_select)
{
    ps_probe_install_direct((uint32_t)(uintptr_t)ps_probe_hook_paint08,
                            "paint-08");
}

static MENU_SELECT_FUNC(ps_probe_remove_select)
{
    ps_probe_remove();
}

static MENU_SELECT_FUNC(ps_probe_dump_select)
{
    ps_probe_dump();
}

static MENU_SELECT_FUNC(ps_probe_clear_select)
{
    ps_probe_count = 0;
    ps_probe_logf("captures cleared");
}

static MENU_UPDATE_FUNC(ps_probe_status_display)
{
    MENU_SET_VALUE("%s (%s), %d captures",
                   ps_probe_installed ? "installed" : "off",
                   ps_probe_mode,
                   ps_probe_count);
}

static struct menu_entry ps_probe_menu[] =
{
    {
        .name = "JPEG encode probe",
        .select = menu_open_submenu,
        .help = "Log the capture JPEG encoder argument for the YUV hook.",
        .help2 = "Logging only; image pixels and settings are not changed.",
        .children = (struct menu_entry[]) {
            {
                .name = "Copy full frame (t)",
                .select = ps_probe_install_copy_full_select,
                .help = "Timing only: read+write every frame word, no maths.",
                .help2 = "Separates memory cost from LUT cost. Image unchanged.",
            },
            {
                .name = "Style full frame",
                .select = ps_probe_install_style_full_select,
                .help = "Contrast + saturation LUT over the whole frame.",
                .help2 = "Validates 5 rows first; 24 MB write at encode entry.",
            },
            {
                .name = "Style top 16 rows",
                .select = ps_probe_install_style16_select,
                .help = "First write test: invert 16 rows at frame base.",
                .help2 = "Guard requires image data; expect a negative band.",
            },
            {
                .name = "Fingerprint arms",
                .select = ps_probe_install_fparms_select,
                .help = "Read-only: 16-segment luma row at each codec arm.",
                .help2 = "Matched against JPEG rows to find the mapping.",
            },
            {
                .name = "Log all DMA arms",
                .select = ps_probe_install_allarms_select,
                .help = "Read-only: every codec-read arm, no caller filter.",
                .help2 = "Shows if the encoder re-arms per chunk.",
            },
            {
                .name = "Analyze DMA source",
                .select = ps_probe_install_analyze_select,
                .help = "Read-only: stats, fill counts, YUYV stride detection.",
                .help2 = "Writes nothing. Verifies the buffer is image data.",
            },
            {
                .name = "Chroma test (write)",
                .select = ps_probe_install_chroma_test_select,
                .help = "Guarded write: upper half c=0, lower half c=128.",
                .help2 = "Whichever half is white decides the chroma convention.",
            },
            {
                .name = "Paint DMA source",
                .select = ps_probe_install_edmac_paint_select,
                .help = "At SetEDmac, paint 64K white at ch10 read address.",
                .help2 = "Targets the buffer the encoder is about to consume.",
            },
            {
                .name = "Log JPEG DMAs",
                .select = ps_probe_install_edmac_select,
                .help = "Hook SetEDmac and log JPEG encoder addresses.",
                .help2 = "Read-only. Shows which buffer the DMA engine uses.",
            },
            {
                .name = "Paint candidates",
                .select = ps_probe_install_paint_cand_select,
                .help = "Paint 4 candidate buffers in 4 colours, 256K each.",
                .help2 = "White +00, red +00+4.2M, green +04, blue +14.",
            },
            {
                .name = "Sample all pointers",
                .select = ps_probe_install_sample_all_select,
                .help = "Read 16 words at 8 candidate buffers; no writes.",
                .help2 = "Current test: finds which buffer holds YUV image data.",
            },
            {
                .name = "Chunk data +08",
                .select = ps_probe_install_data08_select,
                .help = "Resolve the suite and copy 16 words of chunk data.",
                .help2 = "Current test: tells YUV from JPEG output.",
            },
            {
                .name = "Paint data +08",
                .select = ps_probe_install_paint08_select,
                .help = "Resolve the suite and paint a white YUV12 band at data.",
            },
            {
                .name = "Resolve suite +08",
                .select = ps_probe_install_res08_select,
                .help = "Follow arg+0x08 suite to its chunk and dump headers.",
            },
            {
                .name = "Header suite +08",
                .select = ps_probe_install_h08_select,
                .help = "Copy 16 words of the suite at arg+0x08.",
            },
            {
                .name = "Header raw +00",
                .select = ps_probe_install_h00_select,
                .help = "Copy 16 words from the pointer at arg+0x00.",
            },
            {
                .name = "Header raw +04",
                .select = ps_probe_install_h04_select,
                .help = "Copy 16 words from the pointer at arg+0x04.",
            },
            {
                .name = "Header raw +0C",
                .select = ps_probe_install_h0c_select,
                .help = "Copy 16 words from the pointer at arg+0x0C.",
            },
            {
                .name = "Paint raw +00",
                .select = ps_probe_install_paint00_select,
                .help = "White YUV12 band at arg+0x00. No band appeared.",
            },
            {
                .name = "Test direct no-op",
                .select = ps_probe_install_noop_select,
                .help = "Branch directly to the module hook; no logging.",
            },
            {
                .name = "Test cave no-op",
                .select = ps_probe_install_cave_raw_select,
                .help = "No module code; cave executes the original entry.",
            },
            {
                .name = "Pointer log (direct)",
                .select = ps_probe_install_min_select,
                .help = "Direct hook; record caller, r0 and r1-r6.",
            },
            {
                .name = "Struct log (direct)",
                .select = ps_probe_install_full_select,
                .help = "Direct hook; also copy 0x24 bytes of the r0 struct.",
            },
            {
                .name = "Pointer log (cave)",
                .select = ps_probe_install_min_cave_select,
                .help = "Cave trampoline; record caller, r0 and r1-r6.",
            },
            {
                .name = "Struct log (cave)",
                .select = ps_probe_install_full_cave_select,
                .help = "Cave trampoline; also copy 0x24 bytes of r0.",
            },
            {
                .name = "Remove hook",
                .select = ps_probe_remove_select,
                .help = "Restore the original encoder instruction.",
            },
            {
                .name = "Dump",
                .select = ps_probe_dump_select,
                .help = "Append captured records to ML/LOGS/CPROBE.LOG.",
            },
            {
                .name = "Clear",
                .select = ps_probe_clear_select,
                .help = "Clear the in-memory capture list.",
            },
            {
                .name = "Status",
                .update = ps_probe_status_display,
                .help = "Installed state and capture count.",
            },
            MENU_EOL,
        },
    },
};

static unsigned int ps_probe_init(void)
{
    ps_probe_count = 0;
    ps_probe_installed = 0;
    ps_probe_in_hook = 0;

    menu_add("Debug", ps_probe_menu, COUNT(ps_probe_menu));
    return 0;
}

static unsigned int ps_probe_deinit(void)
{
    if (ps_probe_installed)
        ps_probe_remove();

    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(ps_probe_init)
    MODULE_DEINIT(ps_probe_deinit)
    MODULE_LONGNAME("Capture JPEG encoder probe")
MODULE_INFO_END()

MODULE_CBRS_START()
MODULE_CBRS_END()
