/**
 * ps_post_capture - optional capture-time Picture Style.
 *
 * Patches JpegEncodePath (0xFFBF9040) and applies the selected style to the
 * developed YUV frame just before it is encoded, instead of re-encoding the
 * JPEG afterwards.
 *
 * The patch is a short branch to an erased-ROM trampoline at 0xFFEC0060
 * (the same mechanism romjpeg uses at 0xFFEC0000).  The trampoline builds the
 * absolute address of ps_capture_hook with four MOV/ORR instructions and a
 * MOV PC, so it lives entirely in the I-cache: a data literal would be faked
 * in the D-cache and erased by the cache cleans in this module or by FIO.
 *
 * Frame map for the 450D (verified on hardware):
 *   base    depends on JPEG size:
 *             L 0x10A00080, M 0x10A14E40, S 0x10A1D400
 *           (uncached aliases of 0x00A..., VXWORKS bit 28)
 *   format  UYVY (Cb Y0 Cr Y1), luma unsigned, chroma signed (0 = neutral)
 *   stride  8544 bytes = 4272 px
 *   size    4272 x 2848 x 2 = 24,333,312 bytes
 *
 * The encoder's ch10 write arm points 28/48 bytes before the row-aligned L/S
 * origins; using the M base for L left the first 10 rows unstyled.
 *
 * This is opt-in and off by default: it delays the capture by about 9 s for
 * the full-frame write; the hook itself finishes in under a second.  It
 * modifies image data in place.  A five-row sanity check runs before anything
 * is written.
 */

#include "ps_post.h"

#include <dryos.h>
#include <menu.h>
#include <property.h>
#include <lens.h>

#include "patch.h"

#define PS_CAP_TARGET       0xFFBF9040u
#define PS_CAP_ORIG         0xE92D40F0u
#define PS_CAP_RET          0xFFBF9044u

/* Erased ROM, 0xFFEC0000-0xFFEC011F is all 0xFF.  romjpeg owns 0x00, 0x20
 * and 0x40; 0x60 is the next free slot.  The trampoline is five instructions,
 * 0x60-0x73. */
#define PS_CAP_CAVE         0xFFEC0060u
#define PS_CAP_CAVE_ORIG    0xFFFFFFFFu

/* The developed frame origin depends on the JPEG size.  These were measured
 * from the encoder ch10 write arm in L/M/S mode:
 *   L: 0x10A00080 (= M - 10 rows)
 *   M: 0x10A14E40
 *   S: 0x10A1D400 (= M + 4 rows)
 * The write arm itself is a small header before the row-aligned origin. */
#define PS_FRAME_BASE_L     0x10A00080u
#define PS_FRAME_BASE_M     0x10A14E40u
#define PS_FRAME_BASE_S     0x10A1D400u
#define PS_FRAME_STRIDE     8544u
#define PS_FRAME_ROWS       2848u

extern int ps_cap_enabled;      /* CONFIG_INT in ps_post.c */

static volatile int ps_cap_installed;
static volatile uint32_t ps_cap_last_ms;
static volatile uint32_t ps_cap_guard;
static volatile uint32_t ps_cap_calls;
static volatile uint32_t ps_cap_applied;
static volatile uint32_t ps_cap_total_ms;
static volatile uint32_t ps_cap_last_sig;
static volatile uint32_t ps_cap_q1;
static volatile uint32_t ps_cap_q2;
static volatile uint32_t ps_cap_q3;
static volatile uint32_t ps_auto_last_ms;
static volatile int ps_cap_log_pending;
static volatile uint32_t ps_cap_log_q2;
static volatile uint32_t ps_cap_log_base;
static volatile uint32_t ps_cap_log_guard;
static volatile int ps_cap_log_rows;
static volatile int ps_cap_log_cache;
static volatile int ps_cap_log_calls;
static volatile int ps_cap_log_applied;
static volatile int ps_cap_log_ms;
int ps_cap_rows_limit;
int ps_cap_dry;
extern int ps_cap_cache;      /* CONFIG_INT in ps_post.c */

/* The 450D keeps the remembered JPEG size in PROP_PIC_QUALITY (2f) and
 * PROP_PIC_QUALITY3 (31) even when the camera is set to RAW.  Only
 * PROP_PIC_QUALITY2 (30) carries the actual capture format: in RAW-only it
 * is 0x03060000 (raw bits 0x60000, no JPEG bit 0x10000), while 2f/31 still
 * read L Fine.  The hook previously looked at 2f only, decided "JPEG" and
 * overwrote the raw buffer.  Cache 30/31 here and require the JPEG bit in
 * all three before writing. */
/* PROP_PIC_QUALITY2/3 are updated by the handlers in ps_post.c. */
extern volatile uint32_t ps_quality2;
extern volatile uint32_t ps_quality3;

static void ps_quality_seed(void)
{
    uint32_t raw = 0;
    size_t len = 0;

    if (lens_get_quality_prop_450d(1, &raw, &len))
        ps_quality2 = raw;
    if (lens_get_quality_prop_450d(2, &raw, &len))
        ps_quality3 = raw;
}

/* Quality changes made in the Canon menu do not always deliver a property
 * notification to module handlers on this port, so the cached 30/31 values
 * can stay at the boot-time format.  Re-read them directly when the menu is
 * opened and from the seconds clock (ps_post.c). */
void ps_capture_refresh_quality(void)
{
    ps_quality_seed();
}

static const int ps_cap_rows_values[] = { 0, 64, 512, 1024 };

const char *ps_cap_rows_choices[] = { "ALL", "64", "512", "1024" };

static int ps_cap_branch(uint32_t target, uint32_t dest, uint32_t *out)
{
    int32_t delta = (int32_t)(dest - target - 8);

    if (delta < -0x2000000 || delta > 0x1FFFFFC)
        return 0;

    *out = 0xEA000000u | ((uint32_t)(delta >> 2) & 0xFFFFFFu);
    return 1;
}

/* ARMv5 has no MOVW/MOVT.  A byte shifted by 8/16/24 is a valid ARM rotated
 * immediate, so the absolute hook address can be built with four instructions
 * (plus MOV PC). */
static uint32_t ps_cap_imm_byte(uint32_t v, int shift)
{
    uint32_t b = (v >> shift) & 0xFFu;
    unsigned rot = (32 - shift) & 31;
    return ((rot / 2) << 8) | b;
}

/* Five-point tone curve from the style table, linear between the points at
 * 0, 64, 128, 192 and 255.  Kept in registers, so no LUT cache pressure. */
static inline int ps_cap_curve(const uint8_t *c, int y)
{
    int v;

    if (y < 64)
        v = c[0] + (((int)c[1] - (int)c[0]) * y >> 6);
    else if (y < 128)
        v = c[1] + (((int)c[2] - (int)c[1]) * (y - 64) >> 6);
    else if (y < 192)
        v = c[2] + (((int)c[3] - (int)c[2]) * (y - 128) >> 6);
    else
        v = c[3] + (((int)c[4] - (int)c[3]) * (y - 192) >> 6);

    if (v < 0)
        v = 0;
    else if (v > 255)
        v = 255;

    return v;
}

typedef ps_yuv_ctx ps_cap_ctx;

/* Built once per shot in ps_yuv_build(); never divided per pixel.  Shared
 * with the fast post path. */
uint16_t ps_cap_vib_lut[256];
uint16_t ps_cap_ws_lut[256];
uint16_t ps_cap_wh_lut[256];
uint8_t ps_cap_curve_lut[256];
int16_t ps_cap_split_y[256];

static inline int ps_clamp255(int v)
{
    if (v < 0) return 0;
    if (v > 255) return 255;
    return v;
}

static inline int ps_clamp_c(int v)
{
    if (v < -128) return -128;
    if (v > 127) return 127;
    return v;
}

/* Build A_in * diag(gains) * A_inv in Q12, from the style's Q8 gains. */
/* A style that changes nothing can skip the whole frame pass.  This saves the
 * ~10 s frame read/write for a neutral style.  The only pixel difference is
 * the five-point curve's top-end quirk: {0,64,128,192,255} maps 253..255 to
 * 253..254, while the skip leaves those levels untouched. */
static int ps_cap_style_noop(const ps_style_t *st)
{
    static const uint8_t identity[5] = { 0, 64, 128, 192, 255 };

    if (st->mono)
        return 0;
    if (st->r_gain != 256 || st->g_gain != 256 || st->b_gain != 256)
        return 0;
    if (st->saturation != 256 || st->sharpness != 0)
        return 0;
    if (st->vibrance != 0)
        return 0;
    if (st->split_shadow[0] || st->split_shadow[1] || st->split_shadow[2] ||
        st->split_high[0] || st->split_high[1] || st->split_high[2])
        return 0;

    for (int i = 0; i < 5; i++)
        if (st->curve[i] != identity[i])
            return 0;

    return 1;
}

void ps_yuv_build(ps_yuv_ctx *c, const ps_style_t *st)
{
    static const int32_t a[3][3] =
    {
        { 1225,  2404,  466 },
        { -692, -1356, 2048 },
        { 2048, -1716, -332 },
    };
    static const int32_t ai[3][3] =
    {
        { 4096,     0,  5743 },
        { 4096, -1409, -2925 },
        { 4096,  7258,     0 },
    };

    int32_t k[3];
    k[0] = st->r_gain;
    k[1] = st->g_gain;
    k[2] = st->b_gain;

    for (int i = 0; i < 3; i++)
    {
        for (int j = 0; j < 3; j++)
        {
            int32_t s = 0;
            for (int n = 0; n < 3; n++)
            {
                int32_t t = (a[i][n] * k[n]) >> 8;
                s += (t * ai[n][j]) >> 12;
            }
            c->m[i * 3 + j] = s;
        }
    }

    for (int i = 0; i < 5; i++)
        c->curve[i] = st->curve[i];

    /* 256-entry version for the fast post path; the capture hook keeps the
     * five-point interpolation in registers. */
    ps_build_curve(st, ps_cap_curve_lut);

    c->sat = st->saturation;
    c->mono = st->mono ? 1 : 0;

    /* Mono follows the post/editor maths: the style's RGB weights on the
     * decoded RGB, then the curve.  Gains and saturation are ignored.  Fold
     * the weights and the YUV->RGB matrix (ai) into one Q12 row so the pixel
     * loop stays at three multiplies and no division. */
    if (c->mono)
    {
        int32_t mr = st->mono_r;
        int32_t mg = st->mono_g;
        int32_t mb = st->mono_b;
        for (int j = 0; j < 3; j++)
            c->mono_row[j] =
                (mr * ai[0][j] + mg * ai[1][j] + mb * ai[2][j] + 128) >> 8;
    }

    c->ident = st->r_gain == 256 && st->g_gain == 256 && st->b_gain == 256;
    c->sharp_thr = st->sharp_threshold;

    int has_tone = st->mono &&
        (st->mono_tone[0] || st->mono_tone[1] || st->mono_tone[2]);
    c->tone = has_tone;
    if (has_tone)
    {
        int tr = st->mono_tone[0];
        int tg = st->mono_tone[1];
        int tb = st->mono_tone[2];
        c->tone_y  = (77 * tr + 150 * tg + 29 * tb + 128) >> 8;
        c->tone_cb = (-43 * tr - 85 * tg + 128 * tb + 128) >> 8;
        c->tone_cr = (128 * tr - 107 * tg - 21 * tb + 128) >> 8;
    }

    int has_tint =
        st->split_shadow[0] || st->split_shadow[1] || st->split_shadow[2] ||
        st->split_high[0] || st->split_high[1] || st->split_high[2];

    c->vib = !c->mono && st->vibrance != 0;
    c->split = !c->mono && has_tint;

    if (c->vib)
        ps_build_vibrance_lut(st->vibrance, ps_cap_vib_lut);

    if (c->split)
    {
        ps_build_split_luts(st->split_balance, ps_cap_ws_lut, ps_cap_wh_lut);

        int sr = st->split_shadow[0];
        int sg = st->split_shadow[1];
        int sb = st->split_shadow[2];
        c->sh_y  = (77 * sr + 150 * sg + 29 * sb + 128) >> 8;
        c->sh_cb = (-43 * sr - 85 * sg + 128 * sb + 128) >> 8;
        c->sh_cr = (128 * sr - 107 * sg - 21 * sb + 128) >> 8;

        sr = st->split_high[0];
        sg = st->split_high[1];
        sb = st->split_high[2];
        c->hi_y  = (77 * sr + 150 * sg + 29 * sb + 128) >> 8;
        c->hi_cb = (-43 * sr - 85 * sg + 128 * sb + 128) >> 8;
        c->hi_cr = (128 * sr - 107 * sg - 21 * sb + 128) >> 8;

        for (int y = 0; y < 256; y++)
            ps_cap_split_y[y] = (int16_t)((c->sh_y * ps_cap_ws_lut[y] +
                                           c->hi_y * ps_cap_wh_lut[y] +
                                           128) >> 8);
    }
}

/* One UYVY word: Cb Y0 Cr Y1. */
static inline uint32_t ps_cap_word(uint32_t w, const ps_cap_ctx *c)
{
    int y0 = (int)((w >> 8) & 0xFF);
    int y1 = (int)((w >> 24) & 0xFF);
    int cb = (int)(int8_t)(w & 0xFF);
    int cr = (int)(int8_t)((w >> 16) & 0xFF);
    int ya = (y0 + y1) >> 1;

    int y0g, y1g, cbg, crg;

    if (c->mono)
    {
        /* Weighted RGB, then the curve, then the tint - the same order as the
         * post/editor path.  mono_row already includes the YUV->RGB matrix and
         * the style weights; gains and saturation are deliberately ignored. */
        int yy0 = (c->mono_row[0] * y0 + c->mono_row[1] * cb +
                   c->mono_row[2] * cr) >> 12;
        int yy1 = (c->mono_row[0] * y1 + c->mono_row[1] * cb +
                   c->mono_row[2] * cr) >> 12;

        y0g = ps_cap_curve(c->curve, ps_clamp255(yy0));
        y1g = ps_cap_curve(c->curve, ps_clamp255(yy1));
        cbg = 0;
        crg = 0;

        if (c->tone)
        {
            int yt = (y0g + y1g) >> 1;

            y0g = ps_clamp255(y0g + ((c->tone_y * y0g + 128) >> 8));
            y1g = ps_clamp255(y1g + ((c->tone_y * y1g + 128) >> 8));
            cbg = ps_clamp_c((c->tone_cb * yt + 128) >> 8);
            crg = ps_clamp_c((c->tone_cr * yt + 128) >> 8);
        }
    }
    else
    {
        if (c->ident)
        {
            /* The builder produces this exact Q12 matrix for gains 256:
             * [4095 -2 0; 0 4095 -3; 0 1 4096]. */
            y0g = (4095 * y0 - 2 * cb) >> 12;
            y1g = (4095 * y1 - 2 * cb) >> 12;
            cbg = (4095 * cb - 3 * cr) >> 12;
            crg = (cb + (cr << 12)) >> 12;
        }
        else
        {
            y0g = (c->m[0] * y0 + c->m[1] * cb + c->m[2] * cr) >> 12;
            y1g = (c->m[0] * y1 + c->m[1] * cb + c->m[2] * cr) >> 12;
            cbg = (c->m[3] * ya + c->m[4] * cb + c->m[5] * cr) >> 12;
            crg = (c->m[6] * ya + c->m[7] * cb + c->m[8] * cr) >> 12;
        }

        y0g = ps_cap_curve(c->curve, ps_clamp255(y0g));
        y1g = ps_cap_curve(c->curve, ps_clamp255(y1g));

        if (c->sat != 256)
        {
            cbg = (cbg * c->sat) >> 8;
            crg = (crg * c->sat) >> 8;
        }
        cbg = ps_clamp_c(cbg);
        crg = ps_clamp_c(crg);
    }

    if (c->vib)
    {
        int m = cbg < 0 ? -cbg : cbg;
        int t = crg < 0 ? -crg : crg;
        if (t > m) m = t;

        int idx = m << 1;          /* 0..256 -> 0..255 LUT */
        if (idx > 255) idx = 255;

        int f = ps_cap_vib_lut[idx];
        cbg = ps_clamp_c((cbg * f) >> 8);
        crg = ps_clamp_c((crg * f) >> 8);
    }

    if (c->split)
    {
        int ws0 = ps_cap_ws_lut[y0g];
        int ws1 = ps_cap_ws_lut[y1g];
        int wh0 = ps_cap_wh_lut[y0g];
        int wh1 = ps_cap_wh_lut[y1g];

        y0g = ps_clamp255(y0g + ((c->sh_y * ws0 + c->hi_y * wh0 + 128) >> 8));
        y1g = ps_clamp255(y1g + ((c->sh_y * ws1 + c->hi_y * wh1 + 128) >> 8));

        int wsa = (ws0 + ws1) >> 1;
        int wha = (wh0 + wh1) >> 1;

        cbg = ps_clamp_c(cbg + ((c->sh_cb * wsa + c->hi_cb * wha + 128) >> 8));
        crg = ps_clamp_c(crg + ((c->sh_cr * wsa + c->hi_cr * wha + 128) >> 8));
    }

    return (uint32_t)(uint8_t)cbg
         | ((uint32_t)(uint8_t)y0g << 8)
         | ((uint32_t)(uint8_t)crg << 16)
         | ((uint32_t)(uint8_t)y1g << 24);
}

static int ps_cap_ok_at(uint32_t a)
{
    if (a < 0x1000 || a >= 0x20000000u)
        return 0;

    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)a;

    int lmin = 255, lmax = 0, uniform = 1;
    uint32_t first = p[0];

    for (int i = 0; i < 256; i++)
    {
        uint32_t b = p[i];

        if (i & 1)          /* luma byte in UYVY */
        {
            if ((int)b < lmin) lmin = (int)b;
            if ((int)b > lmax) lmax = (int)b;
        }

        if (b != first)
            uniform = 0;
    }

    if (uniform)
        return 0;
    if (lmax - lmin < 8)
        return 0;

    return 1;
}

static int ps_cap_frame_ok(uint32_t base, uint32_t *mask)
{
    uint32_t off[5];
    off[0] = 0;
    off[1] = (PS_FRAME_ROWS / 4) * PS_FRAME_STRIDE;
    off[2] = (PS_FRAME_ROWS / 2) * PS_FRAME_STRIDE;
    off[3] = (PS_FRAME_ROWS * 3 / 4) * PS_FRAME_STRIDE;
    off[4] = (PS_FRAME_ROWS - 1) * PS_FRAME_STRIDE;

    /* Four x positions per row: a single flat patch (sky, shadow, wall) must
     * not reject a perfectly good frame. */
    const uint32_t quarter = PS_FRAME_STRIDE / 4;

    uint32_t m = 0;
    for (int k = 0; k < 5; k++)
    {
        int ok = 0;
        for (int s = 0; s < 4 && !ok; s++)
            ok = ps_cap_ok_at(base + off[k] + (uint32_t)s * quarter);

        if (ok)
            m |= (1u << k);
    }

    *mask = m;

    int passed = 0;
    for (int k = 0; k < 5; k++)
        if (m & (1u << k))
            passed++;

    return (passed >= 4);
}

static inline int ps_cap_sharp(int y, int prev, int next, int amt, int thr)
{
    int blur = (prev + 2 * y + next) >> 2;
    int d = y - blur;

    if (thr > 0 && d > -thr && d < thr)
        return y;

    return ps_clamp255(y + ((d * amt) >> 8));
}

/* Static row buffer: 8544 bytes = one frame row.  Keeps the sharpen pass out
 * of the uncached frame memory. */
static uint32_t ps_cap_rowbuf[PS_FRAME_STRIDE / 4];

static uint32_t ps_cap_frame_base(void)
{
    /* 2f bits 8-11: 0 = L, 1 = M, 2 = S.  Unknown values fall back to M;
     * the frame guard then rejects a wrong buffer instead of styling it. */
    switch (((uint32_t)pic_quality >> 8) & 0xF)
    {
        case 0:
            return PS_FRAME_BASE_L;
        case 2:
            return PS_FRAME_BASE_S;
        default:
            return PS_FRAME_BASE_M;
    }
}

static void ps_cap_row(uint32_t base, const ps_cap_ctx *c, int amt)
{
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)base;
    uint32_t n = PS_FRAME_STRIDE / 4;

    if (amt <= 0)
    {
        for (uint32_t i = 0; i < n; i++)
            p[i] = ps_cap_word(p[i], c);
        return;
    }

    for (uint32_t i = 0; i < n; i++)
        ps_cap_rowbuf[i] = ps_cap_word(p[i], c);

    for (uint32_t i = 0; i < n; i++)
    {
        uint32_t w = ps_cap_rowbuf[i];
        int y0 = (int)((w >> 8) & 0xFF);
        int y1 = (int)((w >> 24) & 0xFF);

        int prev0 = (i > 0) ? (int)((ps_cap_rowbuf[i - 1] >> 24) & 0xFF) : y0;
        int next1 = (i + 1 < n) ? (int)((ps_cap_rowbuf[i + 1] >> 8) & 0xFF) : y1;

        int o0 = y0;
        y0 = ps_cap_sharp(y0, prev0, y1, amt, c->sharp_thr);
        y1 = ps_cap_sharp(y1, o0, next1, amt, c->sharp_thr);

        /* Keep chroma (bytes 0 and 2), replace luma (bytes 1 and 3). */
        p[i] = (w & 0x00FF00FFu)
             | ((uint32_t)y0 << 8)
             | ((uint32_t)y1 << 24);
    }
}

/* Cached-line variant: read and write the frame through the cacheable alias
 * and flush only the frame's own lines.  A global clean_d_cache() would
 * discard ROM data fakes used by other patches; the per-line maintenance
 * does not touch them. */
static void ps_cap_row_cached(uint32_t base, const ps_cap_ctx *c, int amt)
{
    uintptr_t ca = (uintptr_t)base & ~(uintptr_t)0x10000000u;
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)ca;
    uint32_t n = PS_FRAME_STRIDE / 4;   /* 2136 words = 267 lines */

    /* Canon wrote the frame through the uncached alias; drop stale lines
     * before the CPU reads it. */
    for (uint32_t off = 0; off < PS_FRAME_STRIDE; off += 32)
        clean_invalidate_d_cache_line((void *)(ca + off));

    uint32_t wprev = 0;
    uint32_t wcur = ps_cap_word(p[0], c);
    uint32_t wnext = (n > 1) ? ps_cap_word(p[1], c) : 0;

    for (uint32_t i = 0; i < n; i++)
    {
        int y0 = (int)((wcur >> 8) & 0xFF);
        int y1 = (int)((wcur >> 24) & 0xFF);

        if (amt > 0)
        {
            int prev0 = (i > 0) ? (int)((wprev >> 24) & 0xFF) : y0;
            int next1 = (i + 1 < n) ? (int)((wnext >> 8) & 0xFF) : y1;
            int o0 = y0;

            y0 = ps_cap_sharp(y0, prev0, y1, amt, c->sharp_thr);
            y1 = ps_cap_sharp(y1, o0, next1, amt, c->sharp_thr);
        }

        p[i] = (wcur & 0x00FF00FFu)
             | ((uint32_t)y0 << 8)
             | ((uint32_t)y1 << 24);

        wprev = wcur;
        wcur = wnext;
        if (i + 2 < n)
            wnext = ps_cap_word(p[i + 2], c);

        if ((i & 7) == 7)
            clean_invalidate_d_cache_line((void *)(ca + (i & ~7u) * 4));
    }
}

/* Cheap content signature of the frame, from sampled luma bytes.  Used to
 * detect repeat entries for the same frame within one shot. */
static uint32_t ps_cap_sig(uint32_t base)
{
    const uint32_t step = (PS_FRAME_ROWS * PS_FRAME_STRIDE) / 32;
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)base;

    uint32_t h = 2166136261u;

    for (uint32_t k = 0; k < 32; k++)
    {
        uint32_t b = p[k * step + 1];   /* luma byte */
        h ^= b;
        h *= 16777619u;
    }

    return h;
}

void ps_capture_apply(uint32_t *regs)
{
    (void)regs;

    ps_cap_calls++;

    /* JpegEncodePath is used for the developed still frame, but also for the
     * embedded preview in RAW-only, where the fixed frame map does not apply.
     * Property 30 carries the actual capture format:
     *   0x03010000  JPEG only   -> style
     *   0x03060000  RAW only    -> skip
     *   0x03070000  RAW+JPEG    -> skip
     * A RAW+JPEG probe shows separate DMA paths, but styling the JPEG still
     * produced a corrupted output image in testing; the CR2 itself stayed
     * intact.  Keep RAW+JPEG skipped until the actual JPEG frame path is
     * identified.  Property 2f supplies the JPEG size (L/M/S) for the frame
     * origin. */
    uint32_t q1 = (uint32_t)pic_quality;
    uint32_t q2 = ps_quality2;
    uint32_t q3 = ps_quality3;

    ps_cap_q1 = q1;
    ps_cap_q2 = q2;
    ps_cap_q3 = q3;

    if (!(q2 & 0x10000) || (q2 & 0x60000))
    {
        ps_cap_guard = 0x200;
        ps_cap_last_ms = 0;
        return;
    }

    /* Auto post observer: the same patch is kept installed while auto post
     * is on, but it only marks the shot.  The worker task waits for the file
     * to appear and runs the post path. */
    if (ps_auto_post && !ps_cap_enabled)
    {
        uint32_t now = (uint32_t)get_ms_clock_value();
        if ((uint32_t)(now - ps_auto_last_ms) > 1000)
        {
            ps_auto_pending = 1;
            ps_auto_last_ms = now;
        }
        ps_cap_guard = 0x800;
        return;
    }

    const ps_style_t *st = ps_style_get(ps_style_idx);
    if (!st)
    {
        ps_cap_guard = 0x100;
        return;
    }

    if (ps_cap_style_noop(st))
    {
        ps_cap_guard = 0x400;
        ps_cap_last_ms = 0;
        ps_cap_last_sig = 0;
        return;
    }

    const uint32_t base = ps_cap_frame_base();

    uint32_t mask = 0;
    if (!ps_cap_frame_ok(base, &mask))
    {
        ps_cap_guard = mask;
        ps_cap_last_ms = 0;
        return;
    }

    uint32_t sig = ps_cap_sig(base);
    if (sig == ps_cap_last_sig)
    {
        /* Same frame: JpegEncodePath is entered several times per shot. */
        ps_cap_guard = mask;
        return;
    }

    /* New frame: per-shot counters start here. */
    ps_cap_calls = 1;
    ps_cap_applied = 0;
    ps_cap_total_ms = 0;

    ps_cap_guard = mask;

    if (ps_cap_dry)
    {
        ps_cap_last_sig = sig;
        return;
    }

    ps_cap_ctx ctx;
    ps_yuv_build(&ctx, st);

    int amt = st->sharpness * 28;
    if (amt > 255)
        amt = 255;

    uint32_t rows = (uint32_t)PS_FRAME_ROWS;
    int limit = ps_cap_rows_values[ps_cap_rows_limit & 3];
    if (limit > 0 && (uint32_t)limit < rows)
        rows = (uint32_t)limit;

    uint32_t t0 = (uint32_t)get_ms_clock_value();

    for (uint32_t r = 0; r < rows; r++)
    {
        if (ps_cap_cache)
            ps_cap_row_cached(base + r * PS_FRAME_STRIDE, &ctx, amt);
        else
            ps_cap_row(base + r * PS_FRAME_STRIDE, &ctx, amt);
    }

    if (ps_cap_cache)
        drain_write_buffer();

    /* The frame is the uncached alias (0x10A14E40 = UNCACHEABLE(0x00A14E40)),
     * so the stores are already in DRAM.  A global clean_d_cache() here would
     * be wasted and would erase ROM data fakes used by other patches. */

    ps_cap_last_ms = (uint32_t)get_ms_clock_value() - t0;
    ps_cap_total_ms += ps_cap_last_ms;
    ps_cap_applied++;
    ps_cap_last_sig = ps_cap_sig(base);

    /* Do not log from the capture context: FIO can block.  Snapshot the
     * values and let ps_quality_cbr() write the line from the clock task. */
    ps_cap_log_q2 = q2;
    ps_cap_log_base = base;
    ps_cap_log_guard = ps_cap_guard;
    ps_cap_log_rows = (int)rows;
    ps_cap_log_cache = ps_cap_cache;
    ps_cap_log_calls = (int)ps_cap_calls;
    ps_cap_log_applied = (int)ps_cap_applied;
    ps_cap_log_ms = (int)ps_cap_last_ms;
    ps_cap_log_pending = 1;
}

void ps_capture_log_flush(void)
{
    if (!ps_cap_log_pending)
        return;

    ps_cap_log_pending = 0;

    uint32_t q2 = ps_cap_log_q2;
    uint32_t base = ps_cap_log_base;
    uint32_t guard = ps_cap_log_guard;
    int rows = ps_cap_log_rows;
    int cache = ps_cap_log_cache;
    int calls = ps_cap_log_calls;
    int applied = ps_cap_log_applied;
    int ms = ps_cap_log_ms;

    ps_log("capture: q2=%x base=%x g=%x rows=%d cache=%d i=%d a=%d ms=%d",
           (unsigned)q2, (unsigned)base, (unsigned)guard,
           rows, cache, calls, applied, ms);
}

/* Entered from the 0xFFEC0060 trampoline, i.e. before JpegEncodePath's own
 * prologue.  The tail replays that prologue and returns to 0xFFBF9044. */
void ps_capture_hook(void) __attribute__((naked, used));
void ps_capture_hook(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl ps_capture_apply\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D40F0\n"
        ".word 0xE51FF004\n"
        ".word 0xFFBF9044\n"
    );
}

static void ps_cap_install(void)
{
    if (ps_cap_installed)
        return;

    uint32_t hook = (uint32_t)(uintptr_t)ps_capture_hook;
    uint32_t branch;

    if (!ps_cap_branch(PS_CAP_TARGET, PS_CAP_CAVE, &branch))
    {
        ps_log("capture hook: cave unreachable");
        return;
    }

    /* mov r12,#lo; orr r12,r12,#byte1..3; mov pc,r12.  Every word is patched
     * in the I-cache, so the D-cache cleans in this module and in FIO cannot
     * erase the trampoline (a data literal at cave+4 could be lost). */
    uint32_t code[5];
    code[0] = 0xE3A0C000u | (hook & 0xFFu);
    code[1] = 0xE38CC000u | ps_cap_imm_byte(hook, 8);
    code[2] = 0xE38CC000u | ps_cap_imm_byte(hook, 16);
    code[3] = 0xE38CC000u | ps_cap_imm_byte(hook, 24);
    code[4] = 0xE1A0F00Cu;   /* mov pc, r12 */

    ps_log("capture hook: hook=%x cave=%x branch=%x",
           (int)hook, (int)PS_CAP_CAVE, (int)branch);

    uint32_t mask = 0;
    for (int i = 0; i < 5; i++)
    {
        int e = patch_instruction(PS_CAP_CAVE + (uint32_t)i * 4,
                                  PS_CAP_CAVE_ORIG, code[i],
                                  "ps_post capture cave");
        if (e != 0)
            mask |= 1u << i;
    }

    int e6 = patch_instruction(PS_CAP_TARGET, PS_CAP_ORIG, branch,
                               "ps_post capture hook");
    if (e6 != 0)
        mask |= 1u << 5;

    ps_log("capture hook: patch mask=%x code=%x %x %x %x %x",
           (int)mask, (int)code[0], (int)code[1], (int)code[2],
           (int)code[3], (int)code[4]);

    if (mask == 0)
    {
        ps_cap_installed = 1;
        ps_log("capture hook: on");
        return;
    }

    /* Never leave a half-installed hook behind. */
    if (!(mask & (1u << 5)))
        unpatch_memory(PS_CAP_TARGET);
    for (int i = 4; i >= 0; i--)
        if (!(mask & (1u << i)))
            unpatch_memory(PS_CAP_CAVE + (uint32_t)i * 4);

    ps_log("capture hook: patch failed");
}

static void ps_cap_remove(void)
{
    if (!ps_cap_installed)
        return;

    /* Restore the entry point first.  If this fails, leave the cave in place
     * so a shot cannot branch into erased ROM. */
    if (unpatch_memory(PS_CAP_TARGET) != 0)
    {
        ps_log("capture hook: off failed");
        return;
    }

    int errs = 0;
    for (int i = 0; i < 5; i++)
        if (unpatch_memory(PS_CAP_CAVE + (uint32_t)i * 4) != 0)
            errs++;

    ps_cap_installed = 0;
    ps_log("capture hook: off (cave errors=%d)", errs);
}

MENU_UPDATE_FUNC(ps_cap_display)
{
    if (ps_cap_enabled)
    {
        /* 0x200: RAW-only preview, skipped.  0x400: neutral style, no
         * frame pass needed. */
        if (ps_cap_guard == 0x200)
            MENU_SET_VALUE("ON RAW skip");
        else if (ps_cap_guard == 0x400)
            MENU_SET_VALUE("ON no-op");
        else
            MENU_SET_VALUE("ON g=%x i%d a%d %dms", (int)ps_cap_guard,
                           (int)ps_cap_calls, (int)ps_cap_applied,
                           (int)ps_cap_total_ms);
    }
    else
        MENU_SET_VALUE("OFF");
}

MENU_UPDATE_FUNC(ps_cap_q1_display)
{
    MENU_SET_VALUE("%x", (int)ps_cap_q1);
}

MENU_UPDATE_FUNC(ps_cap_q23_display)
{
    MENU_SET_VALUE("%x %x", (int)ps_cap_q2, (int)ps_cap_q3);
}

void ps_capture_refresh_install(void)
{
    int want = ps_cap_enabled || ps_auto_post;

    if (!want)
    {
        ps_cap_remove();
        return;
    }

    ps_quality_seed();
    ps_cap_install();

    if (!ps_cap_installed)
    {
        ps_cap_enabled = 0;
        ps_auto_post = 0;
        ps_log("capture hook: patch failed; hook and auto post off");
    }
}

MENU_SELECT_FUNC(ps_cap_toggle)
{
    (void)priv;
    (void)delta;

    ps_cap_enabled = !ps_cap_enabled;

    if (ps_cap_enabled)
    {
        /* Auto post and the capture hook are mutually exclusive. */
        ps_auto_post = 0;
        ps_auto_pending = 0;
    }

    ps_cap_calls = 0;
    ps_cap_applied = 0;
    ps_cap_total_ms = 0;
    ps_cap_last_ms = 0;
    ps_cap_guard = 0;
    ps_cap_last_sig = 0;
    ps_cap_q1 = 0;
    ps_cap_q2 = 0;
    ps_cap_q3 = 0;

    /* The patch is shared with Auto post.  Turning the style hook off keeps
     * it installed while auto post is on. */
    ps_capture_refresh_install();

    /* Apply the current style's WB/ISO when the hook becomes active, or
     * restore the pre-style state when it is turned off. */
    ps_cam_hook_changed();
}

void ps_capture_init(void)
{
    ps_cap_installed = 0;

    /* CONFIG_INT values are loaded before module init, so a persisted hook
     * or auto post can be installed at boot.  If patching fails, clear both
     * settings so the menu does not claim they are active. */
    ps_capture_refresh_install();
}

void ps_capture_deinit(void)
{
    ps_cap_remove();
    /* Keep ps_cap_enabled as-is: it is the persisted setting, and the hook is
     * reinstalled by ps_capture_init() on the next load. */
}
