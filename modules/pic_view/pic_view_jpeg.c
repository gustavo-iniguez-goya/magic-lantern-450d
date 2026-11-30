/* JPEG / CR2 preview for the picture viewer.
 *
 * JPEG files use the EXIF thumbnail stored by the camera.  Files without a
 * usable thumbnail are decoded at 1/8 scale in a background task.  CR2 files
 * use the largest embedded preview (IFD0), with the small IFD1 thumbnail as
 * the fallback; the preview is also decoded at 1/8 scale.
 *
 * The embedded-JPEG scanner is shared core code (src/exif-thumb.c);
 * picojpeg supplies the decoder.
 */

#include <dryos.h>
#include <bmp.h>
#include <vram.h>
#include <imgconv.h>
#include <mem.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#include "picojpeg.h"
#include "jpeg_common.h"
#include "exif-thumb.h"
#include "pic_view_jpeg.h"

#define PV_THUMB_MAX_W      320
#define PV_THUMB_MAX_H      240
#define PV_THUMB_MAX_PIXELS (PV_THUMB_MAX_W * PV_THUMB_MAX_H)

/* Status line: the file manager draws the path on the last FONT_MED line
 * (y = BMP_SCREEN_HEIGHT - font_med.height); put the status just above it. */
#define PV_STATUS_FONT      FONT_SANS_28
#define PV_STATUS_LINE_H    (fontspec_height(PV_STATUS_FONT))
#define PV_STATUS_Y         (BMP_SCREEN_HEIGHT - font_med.height - PV_STATUS_LINE_H)

/* The log is written immediately and closed, so a camera hang does not
 * lose the lines already written. */
static void pv_log(const char* fmt, ...)
{
    char line[192];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    if (n < 0)
        return;
    if (n > (int)sizeof(line) - 1)
        n = sizeof(line) - 1;

    FILE* f = FIO_CreateFileOrAppend("B:/ML/LOGS/PICVIEW.LOG");
    if (!f)
        return;

    FIO_WriteFile(f, line, n);
    FIO_WriteFile(f, "\n", 1);
    FIO_CloseFile(f);
}

/* ------------------------------------------------------------------------- */
/* Asynchronous 1/8-scale decode                                             */
/* ------------------------------------------------------------------------- */

/* The 1/8-scale decode takes several seconds.  Running it from the menu
 * task blocks the GUI and, because the BMP overlay is only flushed after
 * the handler returns, the status text would appear after the image.  A
 * low-priority worker keeps the menu responsive and lets us show the
 * status while the file is being decoded. */

#define PV_JOB_IDLE      0
#define PV_JOB_RUNNING   1
#define PV_JOB_DONE      2

#define PV_JOB_CANCELED  (-99)

#define PV_JOB_FILE_1_8  0
#define PV_JOB_CR2       1

static volatile int pv_job_state = PV_JOB_IDLE;
static volatile int pv_job_cancel;
static volatile int pv_job_kind;
static volatile uint32_t pv_job_offset;
static volatile uint32_t pv_job_len;
static uint8_t* volatile pv_job_rgb;
static volatile int pv_job_w;
static volatile int pv_job_h;
static volatile int pv_job_rc;
static volatile int pv_job_logged;
static volatile uint32_t pv_job_time;
static char pv_job_file[128];

static void pv_show_loading(void)
{
    const char* msg = (pv_job_kind == PV_JOB_CR2)
                    ? "Loading CR2, wait..."
                    : "Loading JPEG, wait...";

    bmp_printf(FONT(PV_STATUS_FONT, COLOR_WHITE, COLOR_BG),
               0, PV_STATUS_Y, "%s", msg);
}

static void pv_clear_loading(void)
{
    bmp_fill(COLOR_BG, 0, PV_STATUS_Y, BMP_SCREEN_WIDTH, PV_STATUS_LINE_H);
}

static void pv_job_reset(void)
{
    pv_job_rgb = 0;
    pv_job_w = 0;
    pv_job_h = 0;
    pv_job_rc = 0;
    pv_job_logged = 0;
    pv_job_time = 0;
    pv_job_cancel = 0;
    pv_job_kind = PV_JOB_FILE_1_8;
    pv_job_offset = 0;
    pv_job_len = 0;
    pv_job_file[0] = 0;
    pv_job_state = PV_JOB_IDLE;
}

/* ------------------------------------------------------------------------- */
/* Embedded JPEG selection                                                   */
/* ------------------------------------------------------------------------- */

/* First candidate with the requested tag.  stacker/sharpstk/bolt and the
 * original pic_view parser all take the first thumbnail in IFD order. */
static const exif_jpeg_t* pv_first_tag(const exif_scan_t* scan, uint16_t tag)
{
    if (!scan)
        return 0;

    for (int i = 0; i < scan->count; i++)
    {
        if (scan->jpeg[i].tag == tag)
            return &scan->jpeg[i];
    }

    return 0;
}

/* CR2: largest embedded preview in IFD0/IFD1.  IFD2/IFD3 hold the lossless
 * RAW payload, which also starts with FF D8 FF, so they are excluded. */
static const exif_jpeg_t* pv_cr2_preview(const exif_scan_t* scan)
{
    if (!scan)
        return 0;

    const exif_jpeg_t* best = 0;

    for (int i = 0; i < scan->count; i++)
    {
        const exif_jpeg_t* j = &scan->jpeg[i];

        if (j->ifd > 1 || j->count != 1)
            continue;
        if (j->tag != EXIF_TAG_JPEG_IF && j->tag != EXIF_TAG_STRIP)
            continue;

        if (!best || j->length > best->length)
            best = j;
    }

    return best;
}

/* ------------------------------------------------------------------------- */
/* picojpeg thumbnail decode                                                 */
/* ------------------------------------------------------------------------- */

/* Decode a baseline JPEG into a freshly allocated RGB888 buffer.  `data` must
 * be CPU-visible (use ml_dma_snapshot after an FIO/DMA read). */
static int pv_decode_jpeg_rgb(const uint8_t* data, int size,
                              uint8_t** out, int* ow, int* oh)
{
    if (!data || size <= 0 || !out || !ow || !oh)
        return -1;

    *out = 0;
    *ow = 0;
    *oh = 0;

    jpeg_dec_t d;
    int r = jpeg_open(&d, data, size, 0);
    if (r != 0)
        return r;

    int w = d.info.m_width;
    int h = d.info.m_height;

    if (w > PV_THUMB_MAX_W || h > PV_THUMB_MAX_H ||
        (w * h) > PV_THUMB_MAX_PIXELS)
        return -2;

    uint8_t* rgb = malloc((size_t)w * h * 3);
    if (!rgb)
        return -20;

    while ((r = jpeg_next(&d)) == 1)
        jpeg_mcu_rgb(&d, rgb, w, h);

    if (r < 0 || jpeg_finish(&d) != 0)
    {
        free(rgb);
        return (r < 0) ? r : -4;
    }

    *out = rgb;
    *ow = w;
    *oh = h;
    return 0;
}

/* Read a whole JPEG for the 1/8-scale fallback.  Core read_entire_file()
 * already applies the sector slack and allocator tiers (PITFALLS 15.2b). */
static int pv_read_entire(const char* path, uint8_t** out, int* out_size)
{
    *out = 0;
    *out_size = 0;

    if (!path)
        return -1;

    int size = 0;
    uint8_t* buf = read_entire_file(path, &size);
    if (!buf)
        return -3;
    if (size < 4)
    {
        fio_free(buf);
        return -2;
    }

    *out = buf;
    *out_size = size;
    return 0;
}

/* Decode a JPEG buffer at 1/8 scale: one RGB sample per 8x8 block.  Used
 * for large JPEGs and the CR2 preview. */
static int pv_decode_jpeg_rgb8_data(const uint8_t* data, int size,
                                    uint8_t** out, int* ow, int* oh)
{
    if (!data || size <= 0 || !out || !ow || !oh)
        return -1;

    *out = 0;
    *ow = 0;
    *oh = 0;

    jpeg_dec_t d;
    int t0 = get_ms_clock_value();
    int r = jpeg_open(&d, (const uint8_t*)ml_dma_snapshot(data), size, 1);
    if (r != 0)
        return r;

    if (d.info.m_width > 8192 || d.info.m_height > 8192)
        return -2;

    int w = d.info.m_MCUSPerRow * d.blocks_x;
    int h = d.info.m_MCUSPerCol * d.blocks_y;

    if (w <= 0 || h <= 0 || w > 1024 || h > 1024 ||
        (w * h) > 1200000)
        return -2;

    uint8_t* rgb = malloc((size_t)w * h * 3);
    if (!rgb)
        return -20;

    int yield_count = 0;

    while ((r = jpeg_next(&d)) == 1)
    {
        jpeg_mcu_rgb8(&d, rgb, w, h);

        /* Yield periodically so the menu stays responsive and a new file
         * selection can cancel the decode. */
        if (++yield_count >= 512)
        {
            yield_count = 0;
            if (pv_job_cancel)
            {
                free(rgb);
                return PV_JOB_CANCELED;
            }
            msleep(1);
        }
    }

    if (r < 0)
    {
        free(rgb);
        return r;
    }
    if (jpeg_finish(&d) != 0)
    {
        free(rgb);
        return -4;
    }

    pv_log("jpeg8 %dx%d in %dms", w, h, get_ms_clock_value() - t0);

    *out = rgb;
    *ow = w;
    *oh = h;
    return 0;
}

static int pv_decode_jpeg_rgb8(const char* path, uint8_t** out, int* ow, int* oh)
{
    if (!path || !out || !ow || !oh)
        return -1;

    uint8_t* data = 0;
    int size = 0;
    int rr = pv_read_entire(path, &data, &size);
    if (rr != 0)
        return rr;

    int r = pv_decode_jpeg_rgb8_data(data, size, out, ow, oh);
    fio_free(data);
    return r;
}

static void pv_jpeg8_task(void* unused)
{
    (void)unused;

    uint8_t* rgb = 0;
    int w = 0;
    int h = 0;
    int rc;

    if (pv_job_kind == PV_JOB_CR2)
    {
        uint8_t* jpeg = 0;

        rc = exif_read_segment(pv_job_file, pv_job_offset, pv_job_len, &jpeg);
        if (rc == 0)
        {
            /* The IFD1 thumbnail fits the full decoder; the IFD0 preview
             * does not, so it falls through to the 1/8 path. */
            rc = pv_decode_jpeg_rgb(jpeg, (int)pv_job_len, &rgb, &w, &h);
            if (rc == -2)
                rc = pv_decode_jpeg_rgb8_data(jpeg, (int)pv_job_len,
                                              &rgb, &w, &h);
            fio_free(jpeg);
        }
    }
    else
    {
        rc = pv_decode_jpeg_rgb8(pv_job_file, &rgb, &w, &h);
    }

    if (pv_job_cancel)
    {
        if (rgb)
            free(rgb);
        rc = PV_JOB_CANCELED;
        rgb = 0;
        w = 0;
        h = 0;
    }

    pv_job_rgb = rgb;
    pv_job_w = w;
    pv_job_h = h;
    pv_job_rc = rc;
    pv_job_time = get_ms_clock_value();
    pv_job_state = PV_JOB_DONE;
}

static int pv_job_start(const char* filename, int kind,
                        uint32_t offset, uint32_t len)
{
    if (pv_job_state == PV_JOB_RUNNING)
    {
        if (strncmp(pv_job_file, filename, sizeof(pv_job_file)) != 0)
            pv_job_cancel = 1;
        return 0;
    }

    /* A finished job's result belongs to the previous file. */
    if (pv_job_rgb)
        free((void*)pv_job_rgb);

    pv_job_reset();

    strncpy(pv_job_file, filename, sizeof(pv_job_file) - 1);
    pv_job_file[sizeof(pv_job_file) - 1] = 0;

    pv_job_kind = kind;
    pv_job_offset = offset;
    pv_job_len = len;
    pv_job_state = PV_JOB_RUNNING;

    if (!task_create("pv_jpeg8", 0x1c, 0x3000, pv_jpeg8_task, 0))
    {
        pv_job_state = PV_JOB_IDLE;
        pv_job_file[0] = 0;
        return -1;
    }

    pv_log("jpeg8 task started kind=%d off=%d len=%d",
           kind, (int)offset, (int)len);
    return 0;
}

/* Release a running background decode (module shutdown). */
void pic_view_jpeg_cancel(void)
{
    if (pv_job_state == PV_JOB_RUNNING)
    {
        pv_job_cancel = 1;
        for (int i = 0; i < 200 && pv_job_state == PV_JOB_RUNNING; i++)
            msleep(10);
    }

    if (pv_job_rgb)
    {
        free((void*)pv_job_rgb);
        pv_job_rgb = 0;
    }
    pv_job_reset();
}

/* ------------------------------------------------------------------------- */
/* YUV422 drawing                                                            */
/* ------------------------------------------------------------------------- */

#ifdef CONFIG_450D
/*
 * Canon playback does not display YUV422_LV_BUFFER_1 on this port.  It
 * renders the JPEG into a dynamic Vram descriptor instead.  The descriptors
 * are 20 bytes apart at 0x30528:
 *
 *   +0x00 base address
 *   +0x04 stride in pixels (BaseW)
 *   +0x08 width
 *   +0x0c height (buffer rows; the display doubles rows)
 *   +0x10 mode (0/2 are active/inactive states, not formats)
 *
 * The packed YUV surface is descriptor 1 on this camera.  0x3073c/0x30740/
 * 0x30744/0x30748 hold the visible image rectangle x/y/w/h.
 * See platform/450D.110/docs/investigations/rom-jpeg/.
 */
#define PV_VRAM_DESC0       0x30528
#define PV_VRAM_IMG_X       0x3073c
#define PV_VRAM_IMG_Y       0x30740
#define PV_VRAM_IMG_W       0x30744
#define PV_VRAM_IMG_H       0x30748

static int pv_vram_valid(uint32_t base, uint32_t stride)
{
    if (!base || (base & 3) || (stride < 2) || (stride > 4096) ||
        (stride & 1))
        return 0;
    return 1;
}

/* Validated geometry of one packed-YUV playback surface. */
typedef struct
{
    uint32_t base;   /* surface base address */
    int stride420;   /* packed row stride in bytes */
    int full_h;      /* buffer rows in the descriptor */
    int full_groups; /* 4-pixel groups in a full row */
    int vw;          /* width we draw, clamped to the map arrays */
    int vh;          /* buffer rows we draw, ditto */
} pv_vram_layout_t;

/* Nearest-neighbour scale maps for the playback surfaces.  Built once per
 * size change, never per pixel (PITFALLS 3.21). */
static int16_t pv_vram_xmap[BMP_SCREEN_WIDTH];
static int16_t pv_vram_ymap[BMP_SCREEN_HEIGHT];

static int pv_vram_layout(int desc, pv_vram_layout_t* l)
{
    uint32_t d = PV_VRAM_DESC0 + desc * 20;
    uint32_t base = MEM(d);
    uint32_t stride = MEM(d + 4);
    uint32_t desc_w = MEM(d + 8);
    uint32_t desc_h = MEM(d + 12);
    uint32_t mode = MEM(d + 16);

    if (!pv_vram_valid(base, stride) || mode > 2)
        return 0;

    if (desc_w < 4 || desc_w > 4096 || desc_h < 2 || desc_h > 2048)
        return 0;

    /* Fill the whole playback surface.  The image-player rectangle leaves
     * the top 24 buffer rows (48 display rows) black, which shows up as the
     * ML tab-height band.  The full 720x480 area is what we want here. */
    int full_w = MIN((int)stride, (int)desc_w);
    int full_h = (int)desc_h;
    if (full_w < 4 || (full_w % 4) || full_h < 2)
        return 0;

    /* The maps are screen sized; a larger surface would overrun them. */
    int vw = MIN(full_w, BMP_SCREEN_WIDTH) & ~3;
    int vh = MIN(full_h, BMP_SCREEN_HEIGHT / 2);
    if (vw < 4 || vh < 2)
        return 0;

    l->base = base;
    l->stride420 = full_w * 3 / 2;
    l->full_h = full_h;
    l->full_groups = full_w / 4;
    l->vw = vw;
    l->vh = vh;
    return 1;
}

static void pv_vram_build_maps(const pv_vram_layout_t* l, int w, int h)
{
    /* Scale the source to the full display area, preserving aspect by
     * covering and centre-cropping.  vh buffer rows = 2*vh display rows. */
    int dw = l->vw;
    int dh = l->vh * 2;

    int sw, sh;
    ml_fit_cover(w, h, dw, dh, &sw, &sh);

    int crop_x = (sw - dw) / 2;
    int crop_y = (sh - dh) / 2;

    for (int x = 0; x < dw; x++)
    {
        int sx = ((long)(x + crop_x) * w) / sw;
        pv_vram_xmap[x] = (int16_t)MIN(sx, w - 1);
    }
    for (int y = 0; y < dh; y++)
    {
        int sy = ((long)(y + crop_y) * h) / sh;
        pv_vram_ymap[y] = (int16_t)MIN(sy, h - 1);
    }
}

/* The playback buffer is packed YUV: one 6-byte group per four horizontal
 * pixels, U, Y0, V, Y1, Y2, Y3.  Row stride is width*3/2.  The descriptor
 * height is the buffer row count; the display doubles rows, so one buffer
 * row covers two display rows. */
static void pv_vram_fill(const pv_vram_layout_t* l)
{
    uint8_t* vram = (uint8_t*)l->base;

    for (int r = 0; r < l->full_h; r++)
    {
        uint8_t* p = vram + r * l->stride420;
        for (int g = 0; g < l->full_groups; g++, p += 6)
        {
            p[0] = 0;
            p[1] = 16;
            p[2] = 0;
            p[3] = 16;
            p[4] = 16;
            p[5] = 16;
        }
    }
}

static void pv_vram_draw(const pv_vram_layout_t* l, const uint8_t* rgb, int w)
{
    uint8_t* vram = (uint8_t*)l->base;
    int groups = l->vw / 4;

    for (int r = 0; r < l->vh; r++)
    {
        int sy = pv_vram_ymap[r * 2];
        const uint8_t* srow = rgb + (size_t)sy * w * 3;
        uint8_t* p = vram + r * l->stride420;

        for (int g = 0; g < groups; g++, p += 6)
        {
            int x = g * 4;
            int sx0 = pv_vram_xmap[x + 0];
            int sx1 = pv_vram_xmap[x + 1];
            int sx2 = pv_vram_xmap[x + 2];
            int sx3 = pv_vram_xmap[x + 3];

            const uint8_t* p0 = srow + sx0 * 3;
            const uint8_t* p1 = srow + sx1 * 3;
            const uint8_t* p2 = srow + sx2 * 3;
            const uint8_t* p3 = srow + sx3 * 3;

            int r0 = p0[0], g0 = p0[1], b0 = p0[2];
            int y0 = (77 * r0 + 150 * g0 + 29 * b0) >> 8;
            int y1 = (77 * p1[0] + 150 * p1[1] + 29 * p1[2]) >> 8;
            int y2 = (77 * p2[0] + 150 * p2[1] + 29 * p2[2]) >> 8;
            int y3 = (77 * p3[0] + 150 * p3[1] + 29 * p3[2]) >> 8;

            int u = (-43 * r0 - 85 * g0 + 128 * b0) >> 8;
            int v = (128 * r0 - 107 * g0 - 21 * b0) >> 8;

            p[0] = (uint8_t)u;
            p[1] = (uint8_t)y0;
            p[2] = (uint8_t)v;
            p[3] = (uint8_t)y1;
            p[4] = (uint8_t)y2;
            p[5] = (uint8_t)y3;
        }
    }
}

/* Both descriptor slots show the same image.  Copy the finished rows into
 * the second surface instead of converting the frame again. */
static void pv_vram_copy(const pv_vram_layout_t* src, const pv_vram_layout_t* dst)
{
    uint8_t* s = (uint8_t*)src->base;
    uint8_t* d = (uint8_t*)dst->base;
    int bytes = src->full_groups * 6;

    for (int r = 0; r < src->full_h; r++)
        memcpy(d + r * dst->stride420, s + r * src->stride420, bytes);
}

static int pv_draw_rgb_vram(const uint8_t* rgb, int w, int h)
{
    if (!rgb || w <= 0 || h <= 0)
        return 0;

    pv_vram_layout_t l0, l1;
    int d0 = pv_vram_layout(0, &l0);
    int d1 = pv_vram_layout(1, &l1);

    if (!d0 && !d1)
        return 0;

    const pv_vram_layout_t* main = d0 ? &l0 : &l1;
    pv_vram_build_maps(main, w, h);
    pv_vram_fill(main);
    pv_vram_draw(main, rgb, w);

    if (d0 && d1 && l1.base != l0.base)
    {
        if (l1.stride420 == l0.stride420 && l1.full_h == l0.full_h &&
            l1.full_groups == l0.full_groups &&
            l1.vw == l0.vw && l1.vh == l0.vh)
        {
            pv_vram_copy(&l0, &l1);
        }
        else
        {
            pv_vram_build_maps(&l1, w, h);
            pv_vram_fill(&l1);
            pv_vram_draw(&l1, rgb, w);
        }
    }

    /* ml_dma_commit() is a global dcache clean; one call covers both. */
    ml_dma_commit(0);

    pv_log("vram draw desc0=%d desc1=%d", d0, d1);
    return 1;
}

#endif

/* LiveView-buffer fallback.  This is the stock pic_view path and is still
 * used if the playback Vram cannot be identified. */
static void pv_put_yuv(uint32_t* lvram, int x, int y, uint32_t uyvy)
{
    int pixoff = LV(x, y) / 2;
    uint32_t* dst = &lvram[pixoff / 2];
    uint32_t mask = (pixoff % 2) ? 0xffFF00FF : 0x00FFffFF;
    *dst = (uyvy & mask) | (*dst & ~mask);
}

static void pv_fill_visible(uint32_t* lvram, uint32_t uyvy)
{
    for (int y = 0; y < BMP_SCREEN_HEIGHT; y++)
    {
        uint32_t* row = (uint32_t*)((uint8_t*)lvram + LV(0, y));
        for (int x = 0; x < BMP_SCREEN_WIDTH / 2; x++)
            row[x] = uyvy;
    }
}

static int pv_draw_rgb_yuv(const uint8_t* rgb, int w, int h)
{
    if (!rgb || w <= 0 || h <= 0)
        return 0;

    struct vram_info* vram = get_yuv422_vram();
    if (!vram->vram)
        return 0;

    uint32_t* lvram = (uint32_t*)vram->vram;

    /* Fit inside the 720x480 screen without stretching the aspect ratio. */
    int dw, dh;
    ml_fit_inside(w, h, BMP_SCREEN_WIDTH, BMP_SCREEN_HEIGHT, &dw, &dh);

    int ox = (BMP_SCREEN_WIDTH - dw) / 2;
    int oy = (BMP_SCREEN_HEIGHT - dh) / 2;

    pv_fill_visible(lvram, rgb2yuv422(0, 0, 0));

    static int16_t xmap[BMP_SCREEN_WIDTH];
    static int16_t ymap[BMP_SCREEN_HEIGHT];

    ml_scale_map_1d(xmap, dw, w);
    ml_scale_map_1d(ymap, dh, h);

    for (int y = 0; y < dh; y++)
    {
        const uint8_t* row = rgb + (size_t)ymap[y] * w * 3;

        for (int x = 0; x < dw; x++)
        {
            const uint8_t* p = row + (size_t)xmap[x] * 3;
            pv_put_yuv(lvram, ox + x, oy + y,
                       rgb2yuv422(p[0], p[1], p[2]));
        }
    }

    /* The 450D YUV viewer buffer is only reachable through a cacheable
     * alias.  Without a write-back the display engine keeps showing the
     * previous image (the next viewer call would flush it, making the
     * screen lag one file behind). */
    ml_dma_commit(lvram);

    return 1;
}

int pic_view_draw_rgb(const uint8_t* rgb, int w, int h)
{
#ifdef CONFIG_450D
    int ok = pv_draw_rgb_vram(rgb, w, h);
    pv_log("draw vram=%d", ok);
    if (ok)
    {
        pv_log("draw path=vram");
        return 1;
    }
    pv_log("draw path=yuv");
#endif
    return pv_draw_rgb_yuv(rgb, w, h);
}

/* ------------------------------------------------------------------------- */
/* Public entry                                                              */
/* ------------------------------------------------------------------------- */

static int pv_fail(const char* msg)
{
    pv_log("FAIL: %s", msg);
    bmp_printf(FONT_MED, 0, 200, "%s", msg);
    return 0;
}

int pic_view_jpeg_show(char* filename)
{
    if (!filename)
        return pv_fail("JPEG: cannot read file");

    /* Drop a cached preview that has not been used for a while (the menu
     * re-runs the handler about once per second while the file is shown). */
    if (pv_job_state == PV_JOB_DONE && pv_job_rgb &&
        get_ms_clock_value() - pv_job_time > 5000)
    {
        free((void*)pv_job_rgb);
        pv_job_reset();
    }

    /* Handle a background decode or its cached result before touching the
     * file again. */
    if (pv_job_state != PV_JOB_IDLE)
    {
        if (strncmp(pv_job_file, filename, sizeof(pv_job_file)) != 0)
        {
            /* The selection changed.  Let the worker finish, then start
             * over for the new file. */
            pv_job_cancel = 1;
            if (pv_job_state == PV_JOB_RUNNING)
            {
                pv_show_loading();
                return 2;
            }

            if (pv_job_rgb)
                free((void*)pv_job_rgb);
            pv_job_reset();
        }
        else if (pv_job_state == PV_JOB_RUNNING)
        {
            pv_show_loading();
            return 2;
        }
        else
        {
            uint8_t* rgb = (uint8_t*)pv_job_rgb;
            int w = pv_job_w;
            int h = pv_job_h;
            int rc = pv_job_rc;

            if (rc == PV_JOB_CANCELED)
            {
                pv_log("jpeg8 canceled; restarting");
                pv_job_reset();
                /* fall through to start a new decode */
            }
            else if (rc != 0 || !rgb)
            {
                pv_log("jpeg8 fail rc=%d", rc);
                if (rgb)
                    free(rgb);
                pv_job_reset();
                pv_clear_loading();
                if (rc == -20)
                    return pv_fail("JPEG: not enough memory");
                return pv_fail("JPEG: decode failed");
            }
            else
            {
                if (!pv_job_logged)
                {
                    pv_log("decode ok %dx%d", w, h);
                    pv_job_logged = 1;
                }

                int ok = pic_view_draw_rgb(rgb, w, h);
                pv_job_time = get_ms_clock_value();
                pv_clear_loading();

                if (!ok)
                {
                    pv_log("draw ok=0");
                    free(rgb);
                    pv_job_reset();
                    return pv_fail("JPEG: display failed");
                }

                /* Keep the decoded image cached: the file manager redraws
                 * the selected file every second. */
                return 1;
            }
        }
    }

    /* Any stale status from a previous slow file. */
    pv_clear_loading();

    pv_log("=== show %s ===", filename);

    exif_scan_t scan;
    int sr = exif_scan_file(filename, 1, &scan);
    if (sr != 0)
    {
        pv_log("scan fail rc=%d", sr);
        return pv_fail("JPEG: cannot read file");
    }

    pv_log("scan format=%d count=%d tiff=%d dims=%dx%d",
           scan.format, scan.count, (int)scan.tiff_offset,
           scan.pixel_w, scan.pixel_h);

    if (scan.format == EXIF_FORMAT_TIFF)
    {
        /* CR2: largest preview first; the IFD1 thumbnail is the fallback. */
        const exif_jpeg_t* pick = pv_cr2_preview(&scan);
        if (!pick)
            pick = pv_first_tag(&scan, EXIF_TAG_JPEG_IF);
        if (!pick)
            pick = pv_first_tag(&scan, EXIF_TAG_NONE);

        if (!pick)
        {
            pv_log("cr2 no embedded preview");
            return pv_fail("CR2: no preview");
        }

        pv_log("cr2 pick off=%d len=%d ifd=%d tag=%04x",
               (int)pick->offset, (int)pick->length,
               pick->ifd, pick->tag);

        if (pv_job_start(filename, PV_JOB_CR2,
                         pick->offset, pick->length) != 0)
            return pv_fail("CR2: cannot start decode");

        pv_show_loading();
        return 2;
    }

    const exif_jpeg_t* thumb = pv_first_tag(&scan, EXIF_TAG_JPEG_IF);
    if (!thumb)
        thumb = pv_first_tag(&scan, EXIF_TAG_NONE);

    if (!thumb)
    {
        pv_log("thumb fail; fallback jpeg8");
        if (pv_job_start(filename, PV_JOB_FILE_1_8, 0, 0) != 0)
            return pv_fail("JPEG: cannot start decode");
        pv_show_loading();
        return 2;
    }

    pv_log("thumb ok off=%d len=%d",
           (int)thumb->offset, (int)thumb->length);

    uint8_t* jpeg = 0;
    int jr = exif_read_segment(filename, thumb->offset, thumb->length, &jpeg);
    if (jr != 0)
    {
        pv_log("thumb read fail rc=%d; fallback jpeg8", jr);
        if (pv_job_start(filename, PV_JOB_FILE_1_8, 0, 0) != 0)
            return pv_fail("JPEG: cannot start decode");
        pv_show_loading();
        return 2;
    }

    uint8_t* rgb = 0;
    int w = 0;
    int h = 0;
    int r = pv_decode_jpeg_rgb(jpeg, (int)thumb->length, &rgb, &w, &h);
    fio_free(jpeg);

    if (r != 0)
    {
        pv_log("decode fail rc=%d", r);
        if (r == -20)
            return pv_fail("JPEG: not enough memory");
        return pv_fail("JPEG: decode failed");
    }

    pv_log("decode ok %dx%d", w, h);

    int ok = pic_view_draw_rgb(rgb, w, h);
    pv_log("draw ok=%d", ok);

    free(rgb);

    if (!ok)
        return pv_fail("JPEG: display failed");

    return 1;
}
