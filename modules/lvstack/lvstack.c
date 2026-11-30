/**
 * lvstack - LiveView running-average prototype.
 *
 * Polls the LiveView JPEG buffer (MEM(0x8304) size, MEM(0x8308) pointer),
 * decodes it directly with picojpeg and maintains a 4x4-binned 8-bit
 * exponential running average.  The average is drawn into the 450D's 4-bit
 * BMP overlay (720x480, stored as 360x240 bytes), so the live view appears as
 * a slowly-improving long exposure while framing faint objects.
 *
 * Deliberately does NOT patch ROM 0xFFAD586C: mj_rec leaves its own hook
 * installed after Stop, so a second hook owner would either fail or disable
 * mj_rec.  Polling at 50 ms is plenty for a stacking preview.
 *
 * No alignment and no file output in this prototype.  Tripod use.
 */

#include <module.h>
#include <dryos.h>
#include <debug.h>
#include <mem.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <fio-ml.h>
#include <string.h>
#include <stdarg.h>

#include "lvstack.h"

#define LVSTACK_TRACE(fmt, ...) ML_TRACE(2, "[LVSTACK] " fmt, ## __VA_ARGS__)

#define LVSTACK_POLL_MS 50

/* config */
CONFIG_INT("lvstack.frames", lvstack_frames_index, 2);   /* 0=8, 1=16, 2=32, 3=64, 4=128 */
CONFIG_INT("lvstack.mode", lvstack_mode, 0);             /* Gray / Heat */
CONFIG_INT("lvstack.boost", lvstack_boost, 0);           /* 1x / 2x / 4x */
CONFIG_INT("lvstack.log", lvstack_log_enabled, 0);       /* B:/ML/LOGS/LVSTACK.LOG, off by default */

/* shared state */
volatile int lvstack_running;
volatile int lvstack_start_request;
volatile int lvstack_stop_request;
volatile int lvstack_worker_busy;
volatile int lvstack_task_alive;
volatile int lvstack_frames;
volatile int lvstack_drops;
volatile int lvstack_decode_errors;
volatile int lvstack_fps;
volatile int lvstack_acc_w;
volatile int lvstack_acc_h;
volatile int lvstack_overlay_shown;
volatile int lvstack_image_ready;
char lvstack_status[64] = "idle";

uint8_t* lvstack_accum;
uint8_t* lvstack_image;
uint8_t* lvstack_image_back;

static uint8_t* jpeg_buf;

static volatile int lvstack_draw_alive;

/* Gate diagnostics: the draw task must not fail silently. */
extern int get_global_draw(void);
extern int get_global_draw_setting(void);
extern int lv_disp_mode;
static int lvstack_gate_logged;
static struct task* lvstack_dec_task;
static struct task* lvstack_drw_task;

/* Stable state: no copy buffer and no temporary/DMA allocation.  Decoding
 * directly from Canon's buffer with picojpeg reduce=1 (DC) is fast enough and
 * avoids the reclaimed-fio, SRM-pressure, EDMAC-timeout and 160 KB BSS
 * problems seen in earlier builds. */
static volatile int lvstack_quit;
static uint32_t last_frame_ms;
static uint32_t last_log_ms;
static uint32_t last_bad_log_ms;
static uint32_t last_copy_ms;
static uint32_t last_flush_ms;
static uint32_t last_decode_ms;
static int log_prev_paints;
static int log_prev_flips;

static int lvstack_get_frames_index(void)
{
    int i = lvstack_frames_index;
    if (i < 0) i = 0;
    if (i > 4) i = 4;
    return i;
}

int lvstack_get_shift(void)
{
    return lvstack_get_frames_index() + 3;  /* 8 -> 3, 128 -> 7 */
}

void lvstack_set_status(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(lvstack_status, sizeof(lvstack_status), fmt, ap);
    va_end(ap);
}

/* Persistent event log.  This is the only card I/O in the module.  Keep it
 * out of the read/decode window: card writes there were slow enough that
 * Canon replaced the JPEG before the copy finished, so every frame was torn.
 * Log after a frame completes, plus start/stop and errors. */
static void lv_logf(const char* fmt, ...)
{
    if (!lvstack_log_enabled)
        return;

    if (gui_menu_shown())
        return;

    char msg[360];
    va_list ap;

    int n = snprintf(msg, sizeof(msg), "[LVSTACK] ");
    if (n < 0 || n >= (int)sizeof(msg))
        return;

    va_start(ap, fmt);
    vsnprintf(msg + n, sizeof(msg) - n, fmt, ap);
    va_end(ap);

    FILE* f = FIO_CreateFileOrAppend("B:/ML/LOGS/LVSTACK.LOG");
    if (!f)
    {
        static int log_dir_created = 0;
        if (!log_dir_created)
        {
            FIO_CreateDirectory("ML/LOGS");
            log_dir_created = 1;
        }
        f = FIO_CreateFileOrAppend("ML/LOGS/LVSTACK.LOG");
    }
    if (!f)
    {
        DryosDebugMsg(0, 3, "[LVSTACK] cannot open log file");
        return;
    }

    FIO_WriteFile(f, msg, strlen(msg));
    FIO_WriteFile(f, "\n", 1);
    FIO_CloseFile(f);
}

/* Canon's LV JPEG ends with EOI.  Some sizes include a little padding, so
 * accept EOI anywhere in the last 32 bytes.  This rejects most torn copies
 * before picojpeg sees them. */
static int lvstack_has_eoi(const uint8_t* b, int size)
{
    if (!b || size < 4)
        return 0;

    int start = size - 32;
    if (start < 0)
        start = 0;

    for (int i = size - 2; i >= start; i--)
        if (b[i] == 0xFF && b[i + 1] == 0xD9)
            return 1;

    return 0;
}

/* ------------------------------------------------------------------------- */
/* buffers                                                                   */
/* ------------------------------------------------------------------------- */

static void lvstack_free_buffers(void)
{
    if (jpeg_buf) { free(jpeg_buf); jpeg_buf = 0; }
    if (lvstack_accum) { free(lvstack_accum); lvstack_accum = 0; }

    lvstack_acc_w = 0;
    lvstack_acc_h = 0;
}

static int lvstack_do_start(void)
{
    if (lvstack_running)
        return 0;

    if (lvstack_quit)
        return -4;

    lvstack_stop_request = 0;
    lvstack_free_buffers();

    /* Stable JPEG copy buffer.  The LV JPEG can be ~254 KB here, so use
     * 320 KB.  srm_malloc() is not temporary; fio_malloc() is the fallback.
     * Decode from the copy, never from Canon's buffer that changes under us. */
    jpeg_buf = srm_malloc(LVSTACK_JPEG_BUF + 0x800);
    int jpeg_is_srm = (jpeg_buf != 0);
    if (!jpeg_buf)
        jpeg_buf = fio_malloc(LVSTACK_JPEG_BUF + 0x800);

    lvstack_accum = malloc(LVSTACK_ACC_MAX_W * LVSTACK_ACC_MAX_H);

    /* Two full-screen 4-bit caches (86,400 bytes each), kept across Stop and
     * freed at deinit.  The decode task renders into the back one and then
     * flips the pointers, so the render never holds bmp_lock and the draw task
     * can always copy the front one to the real BMP. */
    if (!lvstack_image)
        lvstack_image = malloc(BMP_VRAM_SIZE);
    if (!lvstack_image_back)
        lvstack_image_back = malloc(BMP_VRAM_SIZE);

    lv_logf("start alloc acc=%x jpeg=%x srm=%d img=%x/%x free=%d/%d",
            (unsigned)lvstack_accum, (unsigned)jpeg_buf, jpeg_is_srm,
            (unsigned)lvstack_image, (unsigned)lvstack_image_back,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

    if (!lvstack_accum || !jpeg_buf || !lvstack_image || !lvstack_image_back)
    {
        lvstack_set_status("out of memory");
        lv_logf("start alloc FAILED acc=%x jpeg=%x img=%x/%x free=%d/%d",
                (unsigned)lvstack_accum, (unsigned)jpeg_buf,
                (unsigned)lvstack_image, (unsigned)lvstack_image_back,
                GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
        LVSTACK_TRACE("alloc failed acc=%x jpeg=%x img=%x/%x free=%d/%d",
                      (unsigned)lvstack_accum, (unsigned)jpeg_buf,
                      (unsigned)lvstack_image, (unsigned)lvstack_image_back,
                      GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
        lvstack_free_buffers();
        return -1;
    }

    memset(lvstack_accum, 0, LVSTACK_ACC_MAX_W * LVSTACK_ACC_MAX_H);
    lvstack_acc_w = 0;
    lvstack_acc_h = 0;
    lvstack_frames = 0;
    lvstack_drops = 0;
    lvstack_decode_errors = 0;
    lvstack_fps = 0;
    lvstack_overlay_shown = 0;
    lvstack_image_ready = 0;
    lvstack_gate_logged = 0;
    last_frame_ms = 0;
    last_copy_ms = 0;
    last_flush_ms = 0;
    last_decode_ms = 0;
    last_log_ms = get_ms_clock_value();
    log_prev_paints = (int)lvstack_paint_count;
    log_prev_flips = (int)lvstack_flip_count;

    lvstack_running = 1;
    lvstack_set_status("polling");
    lvstack_lut_dirty = 1;

    lv_logf("start ok free=%d/%d", GetFreeMemForMalloc(),
            GetFreeMemForAllocateMemory());
    LVSTACK_TRACE("started free=%d/%d", GetFreeMemForMalloc(),
                  GetFreeMemForAllocateMemory());

    //bmp_printf(FONT_MED, 0, 20, "Live stack: polling");
    return 0;
}

static void lvstack_do_stop(void)
{
    lvstack_running = 0;
    lvstack_image_ready = 0;

    for (int i = 0; i < 200 && lvstack_worker_busy; i++)
        msleep(10);

    lvstack_free_buffers();
    lvstack_frames = 0;
    lvstack_fps = 0;
    lvstack_set_status("stopped");
    lv_logf("stop free=%d/%d", GetFreeMemForMalloc(),
            GetFreeMemForAllocateMemory());
    LVSTACK_TRACE("stopped free=%d/%d", GetFreeMemForMalloc(),
                  GetFreeMemForAllocateMemory());
}

/* ------------------------------------------------------------------------- */
/* worker                                                                    */
/* ------------------------------------------------------------------------- */

static void lvstack_decode_task(void* unused)
{
    (void)unused;
    lvstack_task_alive = 1;
    LVSTACK_TRACE("decode task started");

    uint32_t fps_ms = get_ms_clock_value();
    int fps_frames = 0;
    uint32_t no_frame_ms = 0;
    uint32_t last_poll_ms = 0;

    while (!lvstack_quit)
    {
        if (lvstack_stop_request)
        {
            lvstack_stop_request = 0;
            lvstack_do_stop();
        }

        if (lvstack_start_request && !lvstack_running)
        {
            if (gui_menu_shown())
            {
                lvstack_set_status("close menu to start");
                msleep(50);
                continue;
            }

            lvstack_start_request = 0;
            lvstack_do_start();
            fps_ms = get_ms_clock_value();
            fps_frames = 0;
            last_poll_ms = 0;
        }
        else if (lvstack_running && lvstack_start_request)
        {
            lvstack_start_request = 0;
        }

        if (!lvstack_running)
        {
            if (lvstack_overlay_shown && lv && !gui_menu_shown())
                lvstack_clear_display();
            msleep(50);
            continue;
        }

        /* Stop and free when the user leaves LiveView.  Do not touch the BMP
         * overlay during the teardown: writing it while Canon switches modes
         * was one of the paths to the black/frozen screen. */
        if (!lv)
        {
            lvstack_running = 0;
            lvstack_image_ready = 0;
            lvstack_stop_request = 1;
            /* Release the 320 KB JPEG copy (SRM) immediately so Canon has it
             * back while leaving LiveView. */
            lvstack_free_buffers();
            lvstack_set_status("LV off");
            msleep(50);
            continue;
        }

        /* Pause while the ML menu is open: the menu shares the BMP overlay
         * and the CPU, and there is no reason to decode behind it. */
        if (gui_menu_shown())
        {
            msleep(50);
            continue;
        }

        uint32_t now = get_ms_clock_value();
        if (now - last_poll_ms < LVSTACK_POLL_MS)
        {
            msleep(5);
            continue;
        }
        last_poll_ms = now;

        uint32_t size = MEM(0x8304);
        const uint8_t* src = (const uint8_t*)MEM(0x8308);

        if (size < 4 || size > LVSTACK_JPEG_MAX || !src ||
            (uint32_t)src < 0x1000 || (uint32_t)src >= 0x20000000)
        {
            if (now - no_frame_ms >= 1000)
            {
                no_frame_ms = now;
                lvstack_set_status("no LV frames");
            }
            if (now - last_bad_log_ms >= 1000)
            {
                last_bad_log_ms = now;
                lv_logf("bad frame size=%d src=%x", (int)size, (unsigned)src);
            }
            msleep(20);
            continue;
        }

        if (size > LVSTACK_JPEG_BUF)
        {
            lvstack_drops++;
            if (now - last_bad_log_ms >= 1000)
            {
                last_bad_log_ms = now;
                lv_logf("JPEG too large size=%d max=%d",
                        (int)size, LVSTACK_JPEG_BUF);
            }
            msleep(20);
            continue;
        }

        uint8_t* jpeg_cache = (uint8_t*)CACHEABLE(jpeg_buf);

        if (jpeg_buf &&
            (((uint32_t)src >= (uint32_t)jpeg_buf &&
              (uint32_t)src < (uint32_t)jpeg_buf + LVSTACK_JPEG_BUF) ||
             ((uint32_t)src >= (uint32_t)jpeg_cache &&
              (uint32_t)src < (uint32_t)jpeg_cache + LVSTACK_JPEG_BUF)))
        {
            lvstack_drops++;
            if (now - last_bad_log_ms >= 1000)
            {
                last_bad_log_ms = now;
                lv_logf("src aliases jpeg buffer size=%d src=%x jpeg=%x",
                        (int)size, (unsigned)src, (unsigned)jpeg_buf);
            }
            msleep(20);
            continue;
        }

        /* Read Canon's JPEG through the cacheable alias after invalidating the
         * data cache.  The raw pointer is uncacheable on this port; reading it
         * directly made a 136 KB copy take 13-80 ms, longer than the LV frame
         * interval.  The cacheable alias makes the copy a few milliseconds.
         * Time the flush separately: it is a whole-cache operation and used to
         * be invisible in copy=. */
        uint32_t flush_start = get_ms_clock_value();
        clean_d_cache();
        last_flush_ms = get_ms_clock_value() - flush_start;
        const uint8_t* src_cache = (const uint8_t*)CACHEABLE(src);

        /* Check markers in Canon's buffer, then copy at once.  No card I/O
         * between the size read and the copy. */
        if (src_cache[0] != 0xFF || src_cache[1] != 0xD8 ||
            !lvstack_has_eoi(src_cache, (int)size))
        {
            lvstack_drops++;
            if (now - last_bad_log_ms >= 1000)
            {
                last_bad_log_ms = now;
                lv_logf("bad JPEG size=%d src=%x head=%02x%02x tail=%02x%02x",
                        (int)size, (unsigned)src,
                        src_cache[0], src_cache[1],
                        src_cache[size - 2], src_cache[size - 1]);
            }
            msleep(20);
            continue;
        }

        int r = -1;

        lvstack_worker_busy = 1;

        uint32_t copy_start = get_ms_clock_value();
        memcpy(jpeg_cache, src_cache, size);
        last_copy_ms = get_ms_clock_value() - copy_start;

        uint32_t size2 = MEM(0x8304);
        const uint8_t* src2 = (const uint8_t*)MEM(0x8308);

        if (size2 != size || src2 != src)
        {
            lvstack_drops++;
            if (now - last_bad_log_ms >= 1000)
            {
                last_bad_log_ms = now;
                lv_logf("torn copy size=%d src=%x size2=%d src2=%x copy=%dms",
                        (int)size, (unsigned)src, (int)size2, (unsigned)src2,
                        (int)last_copy_ms);
            }
        }
        else if (jpeg_cache[0] != 0xFF || jpeg_cache[1] != 0xD8 ||
                 !lvstack_has_eoi(jpeg_cache, (int)size))
        {
            lvstack_drops++;
            if (now - last_bad_log_ms >= 1000)
            {
                last_bad_log_ms = now;
                lv_logf("bad copy size=%d copy=%dms", (int)size,
                        (int)last_copy_ms);
            }
        }
        else
        {
            uint32_t dec_start = get_ms_clock_value();
            r = lvstack_decode_accumulate(jpeg_cache, (int)size);
            last_decode_ms = get_ms_clock_value() - dec_start;
        }

        lvstack_worker_busy = 0;

        if (r == 0)
        {
            lvstack_frames++;
            last_frame_ms = now;

            if (lvstack_frames == 1)
            {
                int aw = lvstack_acc_w;
                int ah = lvstack_acc_h;
                int mn = 255, mx = 0;
                long sum = 0;
                int n = 0;

                if (aw > 0 && ah > 0 && lvstack_accum)
                {
                    n = aw * ah;
                    for (int i = 0; i < n; i++)
                    {
                        int v = lvstack_accum[i];
                        if (v < mn) mn = v;
                        if (v > mx) mx = v;
                        sum += v;
                    }
                }

                lv_logf("first frame ok size=%d src=%x copy=%dms dec=%dms "
                        "min=%d max=%d avg=%d free=%d/%d",
                        (int)size, (unsigned)src, (int)last_copy_ms,
                        (int)last_decode_ms, mn, mx,
                        n ? (int)(sum / n) : -1,
                        GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
            }

            if (lvstack_running)
                lvstack_render_image();
            lvstack_set_status("polling");
        }
        else if (r != -1)
        {
            lvstack_decode_errors++;
            lvstack_set_status("decode error %d", r);
            if (lvstack_decode_errors <= 10 ||
                (lvstack_decode_errors % 100) == 0)
                lv_logf("decode error %d size=%d src=%x total=%d",
                        r, (int)size, (unsigned)src,
                        (int)lvstack_decode_errors);
            LVSTACK_TRACE("decode error %d size=%d", r, (int)size);
        }

        if (now - last_log_ms >= 1000)
        {
            uint32_t win = now - last_log_ms;
            int paints = (int)lvstack_paint_count - log_prev_paints;
            int flips = (int)lvstack_flip_count - log_prev_flips;
            int gap = (int)lvstack_draw_gap;
            int draw = (int)lvstack_draw_ms;
            int lk = (int)lvstack_lock_ms;
            int cp = (int)lvstack_copy_ms;
            int pl = (int)lvstack_pal_ms;
            int rnd = (int)lvstack_render_ms;

            log_prev_paints = (int)lvstack_paint_count;
            log_prev_flips = (int)lvstack_flip_count;
            lvstack_draw_gap = 0;
            lvstack_draw_ms = 0;
            lvstack_lock_ms = 0;
            lvstack_copy_ms = 0;
            lvstack_pal_ms = 0;
            lvstack_render_ms = 0;

            last_log_ms = now;
            lv_logf("run t=%d lv=%d menu=%d frames=%d fps=%d drops=%d "
                    "derr=%d copy=%dms flush=%dms dec=%dms paint=%d/s "
                    "gap=%dms draw=%dms lk=%dms cp=%dms pal=%dms rnd=%dms "
                    "flip=%d/s shown=%d idle=%d bmp=%x "
                    "gd=%d gdset=%d disp=%d pm=%d qr=%d rdy=%d dalive=%d "
                    "lvdisp=%d real=%x size=%d src=%x free=%d/%d",
                    (int)now, lv ? 1 : 0, gui_menu_shown() ? 1 : 0,
                    (int)lvstack_frames, (int)lvstack_fps,
                    (int)lvstack_drops, (int)lvstack_decode_errors,
                    (int)last_copy_ms, (int)last_flush_ms,
                    (int)last_decode_ms,
                    win ? paints * 1000 / (int)win : 0, gap, draw,
                    lk, cp, pl, rnd,
                    win ? flips * 1000 / (int)win : 0,
                    (int)lvstack_overlay_shown,
                    bmp_is_drawing_to_idle(), (unsigned)bmp_vram(),
                    get_global_draw(), get_global_draw_setting(),
                    DISPLAY_IS_ON, PLAY_MODE, QR_MODE,
                    (int)lvstack_image_ready, (int)lvstack_draw_alive,
                    lv_disp_mode, (unsigned)bmp_vram_real(),
                    (int)size, (unsigned)src,
                    GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
        }

        uint32_t t = get_ms_clock_value();
        if (t - fps_ms >= 1000)
        {
            lvstack_fps = lvstack_frames - fps_frames;
            fps_frames = lvstack_frames;
            fps_ms = t;
        }

        msleep(1);
    }

    lvstack_task_alive = 0;
}

/* 0 = ready to paint; otherwise the first condition that failed. */
static int lvstack_draw_gate(void)
{
    if (!lvstack_running)     return 1;
    if (!lvstack_image_ready) return 2;
    if (!lv)                  return 3;
    if (!DISPLAY_IS_ON)       return 4;
    if (PLAY_MODE)            return 5;
    if (QR_MODE)              return 6;
    if (!get_global_draw())   return 7;
    return 0;
}

static void lvstack_draw_task(void* unused)
{
    (void)unused;
    lvstack_draw_alive = 1;
    LVSTACK_TRACE("draw task started");

    while (!lvstack_quit)
    {
        if (gui_menu_shown())
        {
            /* The ML menu owns the overlay.  Our image lives in the
             * offscreen cache, so keep it ready and resume after close. */
            msleep(50);
            continue;
        }

        int gate = lvstack_draw_gate();
        if (!gate)
        {
            lvstack_draw_image();
        }
        else if (!lvstack_gate_logged && lvstack_running &&
                 lvstack_image_ready)
        {
            /* Report once per Start instead of drawing nothing silently. */
            lvstack_gate_logged = 1;
            lv_logf("draw gate blocked %d: gd=%d gdset=%d disp=%d pm=%d "
                    "qr=%d lvdisp=%d real=%x dec=%x drw=%x",
                    gate, get_global_draw(), get_global_draw_setting(),
                    DISPLAY_IS_ON, PLAY_MODE, QR_MODE, lv_disp_mode,
                    (unsigned)bmp_vram_real(),
                    (unsigned)lvstack_dec_task, (unsigned)lvstack_drw_task);
        }

        msleep(20);
    }

    lvstack_draw_alive = 0;
}

/* ------------------------------------------------------------------------- */
/* module lifecycle                                                          */
/* ------------------------------------------------------------------------- */

static unsigned int lvstack_init(void)
{
    lvstack_quit = 0;
    lvstack_running = 0;
    lvstack_start_request = 0;
    lvstack_stop_request = 0;
    lvstack_worker_busy = 0;
    lvstack_task_alive = 0;
    lvstack_frames = 0;
    lvstack_drops = 0;
    lvstack_decode_errors = 0;
    lvstack_fps = 0;
    lvstack_overlay_shown = 0;
    lvstack_image_ready = 0;
    lvstack_accum = 0;
    lvstack_image = 0;
    lvstack_image_back = 0;
    jpeg_buf = 0;
    last_frame_ms = 0;
    last_log_ms = 0;
    last_bad_log_ms = 0;
    last_decode_ms = 0;
    lvstack_set_status("idle");

    lvstack_menu_add();

    /* Decode at low priority; the 20 ms draw task repaints the cached image
     * over Canon's LV refresh (same split as lvfocus). */
    lvstack_dec_task = task_create("lvstack_dec", 0x1c, 0x8000, lvstack_decode_task, 0);
    lvstack_drw_task = task_create("lvstack_drw", 0x1b, 0x4000, lvstack_draw_task, 0);
    LVSTACK_TRACE("tasks dec=%x drw=%x", (unsigned)lvstack_dec_task,
                  (unsigned)lvstack_drw_task);

    LVSTACK_TRACE("module init");
    return 0;
}

static unsigned int lvstack_deinit(void)
{
    lvstack_quit = 1;
    lvstack_running = 0;
    lvstack_stop_request = 1;

    /* Let both tasks leave their loops before freeing anything. */
    for (int i = 0; i < 300 && lvstack_task_alive; i++)
        msleep(10);
    for (int i = 0; i < 300 && lvstack_draw_alive; i++)
        msleep(10);

    for (int i = 0; i < 200 && lvstack_worker_busy; i++)
        msleep(10);

    if (!lvstack_task_alive && !lvstack_draw_alive)
        lvstack_free_buffers();
    else
    {
        lv_logf("deinit task still alive dec=%d draw=%d",
                lvstack_task_alive, lvstack_draw_alive);
        LVSTACK_TRACE("deinit: task still alive dec=%d draw=%d",
                      lvstack_task_alive, lvstack_draw_alive);
    }

    lvstack_clear_display();

    if (!lvstack_task_alive && !lvstack_draw_alive)
    {
        if (lvstack_image) { free(lvstack_image); lvstack_image = 0; }
        if (lvstack_image_back) { free(lvstack_image_back); lvstack_image_back = 0; }
    }

    lv_logf("deinit free=%d/%d", GetFreeMemForMalloc(),
            GetFreeMemForAllocateMemory());

    LVSTACK_TRACE("module deinit");
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(lvstack_init)
    MODULE_DEINIT(lvstack_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(lvstack_log_enabled)
    MODULE_CONFIG(lvstack_frames_index)
    MODULE_CONFIG(lvstack_mode)
    MODULE_CONFIG(lvstack_boost)
MODULE_CONFIGS_END()
