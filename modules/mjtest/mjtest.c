/**
 * mjtest - MJPEG playback feasibility benchmark.
 *
 * This is a diagnostic module.  It reads one MJPEG AVI from B:/DCIM, decodes
 * its 00dc JPEG frames with the 450D ROM decoder, renders them to the 720x240
 * playback canvas and presents them on the Vram descriptors.  It records the
 * read, decode, render and present time per frame and writes a summary to
 * B:/ML/LOGS/MJTEST.LOG.
 */

#include <module.h>
#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <shoot.h>
#include <gui-common.h>
#include <propvalues.h>
#include <fio-ml.h>
#include <mem.h>
#include <beep.h>
#include <statusbar.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>

#include <jpeg-rom-decode.h>

#include "mjtest.h"

CONFIG_INT("mjtest.avi",    mjtest_avi_index,   0);
CONFIG_INT("mjtest.scale",  mjtest_scale_index, 1);
CONFIG_INT("mjtest.width",  mjtest_width_index, 0);
CONFIG_INT("mjtest.fps",    mjtest_fps_index,   1);
CONFIG_INT("mjtest.frames", mjtest_frames,      120);
CONFIG_INT("mjtest.loop",   mjtest_loop,        1);
CONFIG_INT("mjtest.max_kb", mjtest_max_kb,      4096);
CONFIG_INT("mjtest.log",    mjtest_log,         1);

#define MJTEST_STATUS_Y     456
#define MJTEST_WB_RAW       0x0e

static volatile int mjtest_shutdown;
static volatile int mjtest_req_scan;
static volatile int mjtest_req_run;
static volatile int mjtest_busy;
static volatile int mjtest_cancel;
static volatile int mjtest_keys_active;
static volatile int mjtest_worker_alive;
static volatile int mjtest_decoder_stuck;

static char mjtest_status[64] = "idle";

extern int menu_redraw_blocked;

static int mjtest_avi_count;
static mjtest_avi_file_t mjtest_avi_files[MJTEST_MAX_AVI];
static const char* mjtest_avi_choices[MJTEST_MAX_AVI] = { "no AVIs" };

static void mjtest_set_status(const char* fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(mjtest_status, sizeof(mjtest_status), fmt, ap);
    va_end(ap);
}

/* PITFALLS 4.8: Canon vsnprintf has no %u/%lu/%zu/%llu.  Use %d or %x with
 * explicit int casts, including in the timing summaries below. */
static void mjtest_logf(const char* fmt, ...)
{
    char line[192];
    va_list ap;

    if (!mjtest_log)
        return;

    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    if (n < 0)
        return;
    if (n > (int)sizeof(line) - 2)
        n = (int)sizeof(line) - 2;

    line[n++] = '\n';
    line[n] = 0;

    FILE* f = FIO_CreateFileOrAppend("B:/ML/LOGS/MJTEST.LOG");
    if (!f)
        return;

    FIO_WriteFile(f, line, n);
    FIO_CloseFile(f);
}

static uint32_t mjtest_us(void)
{
    return (uint32_t)get_us_clock_value();
}

static int mjtest_scale_value(void)
{
    static const int scales[] = { 0, 1, 2, 4 };
    int i = mjtest_scale_index;

    if (i < 0 || i >= (int)(sizeof(scales) / sizeof(scales[0])))
        i = 1;
    return scales[i];
}

static int mjtest_width_value(void)
{
    if (mjtest_width_index == 0)
        return 720;
    if (mjtest_width_index == 1)
        return 640;
    return 480;
}

static int mjtest_fps_value(void)
{
    if (mjtest_fps_index == 0)
        return 0;
    if (mjtest_fps_index == 1)
        return 24;
    return 30;
}

static void mjtest_wait_menu_closed(void)
{
    for (int i = 0; i < 30 && gui_menu_shown(); i++)
        msleep(100);
}

static void mjtest_leave_play(void)
{
    if (PLAY_OR_QR_MODE)
    {
        exit_play_qr_mode();
        msleep(300);
    }

    clrscr();
    set_ml_palette();
    menu_redraw_blocked = 0;

    if (!PLAY_MODE)
        redraw();
}

static int mjtest_enter_play(void)
{
    if (!PLAY_MODE)
        enter_play_mode();

    for (int i = 0; i < 20 && !PLAY_MODE; i++)
        msleep(100);
    for (int i = 0; i < 10 && !DISPLAY_IS_ON; i++)
        msleep(100);
    msleep(200);

    if (!PLAY_MODE)
        return 0;

    clrscr();
    set_ml_palette();
    menu_redraw_blocked = 1;
    return 1;
}

static void mjtest_screen_status(const char* fmt, ...)
{
    char buf[80];
    va_list ap;

    if (!DISPLAY_IS_ON)
        return;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    set_ml_palette();
    bmp_fill(COLOR_BG, 0, MJTEST_STATUS_Y, BMP_SCREEN_WIDTH,
             font_med.height);
    bmp_printf(FONT(FONT_MED, COLOR_WHITE, COLOR_BG), 0, MJTEST_STATUS_Y,
               "%s", buf);
}

typedef struct
{
    uint32_t min;
    uint32_t max;
    uint32_t sum;
} mjtest_stat_t;

static void mjtest_stat_reset(mjtest_stat_t* s)
{
    s->min = 0xFFFFFFFFu;
    s->max = 0;
    s->sum = 0;
}

static void mjtest_stat_add(mjtest_stat_t* s, uint32_t v)
{
    if (v < s->min)
        s->min = v;
    if (v > s->max)
        s->max = v;
    s->sum += v;
}

static uint32_t mjtest_stat_avg(const mjtest_stat_t* s, uint32_t frames)
{
    return frames ? s->sum / frames : 0;
}

/* The ROM JPEG marker parser does not handle a COM segment.  ffmpeg's MJPEG
 * encoder writes one ("Lavc...").  Strip COM in place and reject progressive
 * or lossless SOF markers before the hardware decoder sees the frame. */
static int mjtest_jpeg_prepare(uint8_t* buf, uint32_t* size)
{
    if (!buf || !size || *size < 4)
        return -1;
    if (buf[0] != 0xFF || buf[1] != 0xD8)
        return -1;

    uint32_t n = *size;
    uint32_t i = 2;
    int stripped = 0;

    while (i + 4 <= n)
    {
        if (buf[i] != 0xFF)
        {
            i++;
            continue;
        }

        uint8_t m = buf[i + 1];

        if (m == 0xFF)
        {
            i++;
            continue;
        }
        if (m == 0xD8 || m == 0xD9 || (m >= 0xD0 && m <= 0xD7))
        {
            i += 2;
            continue;
        }
        if (m == 0xDA)
            break;

        uint32_t len = ((uint32_t)buf[i + 2] << 8) | buf[i + 3];
        if (len < 2 || i + 2 + len > n)
            return -1;

        if (m == 0xFE)
        {
            memmove(buf + i, buf + i + 2 + len, n - (i + 2 + len));
            n -= 2 + len;
            stripped = 1;
            continue;
        }

        /* SOF0/SOF1 are supported; progressive/lossless are not. */
        if ((m >= 0xC0 && m <= 0xCF) &&
            m != 0xC0 && m != 0xC1 && m != 0xC4 &&
            m != 0xC8 && m != 0xCC)
            return -1;

        i += 2 + len;
    }

    *size = n;
    return stripped ? 1 : 0;
}

static int mjtest_do_scan(void)
{
    mjtest_wait_menu_closed();

    mjtest_set_status("scanning");
    int n = mjtest_scan_avi_files(mjtest_avi_files, MJTEST_MAX_AVI);

    if (n < 0)
    {
        mjtest_avi_count = 0;
        mjtest_set_status("cannot open DCIM");
        mjtest_logf("scan: cannot open DCIM");
        return -1;
    }

    mjtest_avi_count = n;
    if (mjtest_avi_index < 0 || mjtest_avi_index >= mjtest_avi_count)
        mjtest_avi_index = 0;

    mjtest_set_status("%d AVIs", n);
    mjtest_logf("scan: %d AVIs", n);
    return 0;
}

static int mjtest_run_avi(void)
{
    if (mjtest_avi_count <= 0)
    {
        mjtest_set_status("no AVIs");
        return -1;
    }

    int ai = mjtest_avi_index;
    if (ai < 0 || ai >= mjtest_avi_count)
        ai = 0;

    char path[MJTEST_MAX_PATH];
    snprintf(path, sizeof(path), "%s", mjtest_avi_files[ai].path);

    uint8_t* raw = 0;
    uint8_t* src = 0;
    uint8_t* canvas = 0;
    mjtest_avi_t avi;
    memset(&avi, 0, sizeof(avi));
    jpeg_rom_image_t img;
    memset(&img, 0, sizeof(img));
    int img_valid = 0;
    int in_play = 0;
    int rc = -1;

    mjtest_stat_t read_st;
    mjtest_stat_t dec_st;
    mjtest_stat_t render_st;
    mjtest_stat_t pres_st;
    mjtest_stat_t busy_st;
    mjtest_stat_reset(&read_st);
    mjtest_stat_reset(&dec_st);
    mjtest_stat_reset(&render_st);
    mjtest_stat_reset(&pres_st);
    mjtest_stat_reset(&busy_st);

    mjtest_cancel = 0;

    if (lv || is_movie_mode())
    {
        mjtest_set_status("use photo mode");
        mjtest_logf("refused: lv=%d movie=%d", lv, is_movie_mode());
        return -1;
    }

    if (PLAY_MODE)
    {
        mjtest_leave_play();
        msleep(300);
    }

    if (!mjtest_avi_open(path, &avi))
    {
        mjtest_set_status("cannot open AVI");
        mjtest_logf("cannot open AVI %s", path);
        goto done;
    }

    uint32_t frame_cap = avi.max_frame;
    if (frame_cap < MJTEST_MAX_JPEG)
        frame_cap = MJTEST_MAX_JPEG;
    if (frame_cap > 8u * 1024u * 1024u)
        frame_cap = 8u * 1024u * 1024u;

    raw = fio_malloc(frame_cap + MJTEST_JPEG_SLACK + MJTEST_JPEG_ALIGN);
    if (!raw)
    {
        mjtest_set_status("no JPEG memory");
        mjtest_logf("jpeg buffer alloc failed cap=%d", (int)frame_cap);
        goto done;
    }
    src = (uint8_t*)(((uintptr_t)raw + MJTEST_JPEG_ALIGN - 1) &
                     ~(uintptr_t)(MJTEST_JPEG_ALIGN - 1));

    canvas = malloc(MJTEST_CANVAS_BYTES);
    if (!canvas)
    {
        mjtest_set_status("no canvas memory");
        mjtest_logf("canvas alloc failed");
        goto done;
    }
    mjtest_canvas_black(canvas);

    int scale = mjtest_scale_value();
    int max_kb = mjtest_max_kb;
    int target_w = mjtest_width_value();
    int target_fps = mjtest_fps_value();
    int frames = mjtest_frames;
    if (frames < 1)
        frames = 1;
    if (frames > 600)
        frames = 600;
    uint32_t interval_us = target_fps > 0
                         ? 1000000u / (uint32_t)target_fps : 0;

    mjtest_logf("=== MJPEG test %s ===", path);
    mjtest_logf("avi fps=%d scale=%d width=%d cap=%d max_kb=%d target=%d frames=%d loop=%d",
                avi.fps, scale, target_w, (int)frame_cap, max_kb, target_fps,
                frames, mjtest_loop);

    int used_scale = scale;
    int src_w = 0;
    int src_h = 0;
    uint32_t sz = 0;
    int frames_done = 0;
    int loops = 0;
    int late = 0;
    int com_stripped = 0;
    mjtest_rect_t rect;
    mjtest_rect_t last_rect;
    int have_rect = 0;
    memset(&rect, 0, sizeof(rect));
    memset(&last_rect, 0, sizeof(last_rect));
    uint32_t run_start = 0;
    uint32_t read_us = 0;
    uint32_t dec_us = 0;
    uint32_t render_us = 0;
    uint32_t pres_us = 0;
    uint32_t busy_us = 0;

    mjtest_keys_active = 1;

    /* First frame: photo mode, then enter playback. */
    uint32_t t_read0 = mjtest_us();
    int ar = mjtest_avi_next(&avi, src, frame_cap, &sz);
    read_us = mjtest_us() - t_read0;
    if (ar != 1)
    {
        if (ar == 0)
        {
            mjtest_set_status("no AVI frames");
            mjtest_logf("no video frame in AVI");
        }
        else
        {
            mjtest_set_status("AVI frame too large");
            mjtest_logf("first AVI frame read failed cap=%d", (int)frame_cap);
        }
        goto done;
    }

    int jrc = mjtest_jpeg_prepare(src, &sz);
    if (jrc < 0)
    {
        mjtest_set_status("unsupported JPEG");
        mjtest_logf("first frame: unsupported JPEG markers");
        goto done;
    }
    if (jrc > 0 && !com_stripped)
    {
        mjtest_logf("JPEG COM marker stripped");
        com_stripped = 1;
    }

    uint32_t t_dec0 = mjtest_us();
    int drc = jpeg_rom_decode_buffer_ex(src, (int)sz, scale, max_kb, 0, &img);
    dec_us = mjtest_us() - t_dec0;
    if (drc != JPEG_ROM_DECODE_OK)
    {
        if (!jpeg_rom_decode_can_retry())
        {
            mjtest_decoder_stuck = 1;
            mjtest_set_status("reboot required");
            mjtest_logf("decoder stuck after first decode rc=%d; reboot required",
                        drc);
        }
        else
        {
            mjtest_set_status("decode failed");
            mjtest_logf("first decode failed rc=%d", drc);
        }
        goto done;
    }
    img_valid = 1;
    used_scale = img.scale;
    src_w = img.w;
    src_h = img.h;

    uint32_t t_ren0 = mjtest_us();
    if (mjtest_render(canvas, img.yuv, img.w, img.h, img.stride,
                      target_w, &rect) != 0)
    {
        mjtest_set_status("render failed");
        mjtest_logf("first render failed");
        goto done;
    }
    render_us = mjtest_us() - t_ren0;
    jpeg_rom_decode_free(&img);
    img_valid = 0;

    if (!mjtest_enter_play())
    {
        mjtest_set_status("cannot enter playback");
        mjtest_logf("enter play failed");
        goto done;
    }
    in_play = 1;

    int presented = 0;
    for (int i = 0; i < 40; i++)
    {
        uint32_t p0 = mjtest_us();
        presented = mjtest_present(canvas, 0);
        pres_us = mjtest_us() - p0;
        if (presented)
            break;
        msleep(50);
    }

    if (!presented)
    {
        mjtest_set_status("no playback descriptor");
        mjtest_logf("no playback descriptor");
        goto done;
    }

    have_rect = 1;
    last_rect = rect;

    busy_us = read_us + dec_us + render_us + pres_us;
    mjtest_stat_add(&read_st, read_us);
    mjtest_stat_add(&dec_st, dec_us);
    mjtest_stat_add(&render_st, render_us);
    mjtest_stat_add(&pres_st, pres_us);
    mjtest_stat_add(&busy_st, busy_us);
    frames_done = 1;
    run_start = mjtest_us();

    mjtest_set_status("running");
    mjtest_screen_status("MJPEG %dx%d scale=%d  1/%d",
                         src_w, src_h, used_scale, frames);

    for (int f = 1; f < frames && !mjtest_shutdown && !mjtest_cancel; f++)
    {
        uint32_t ft0 = mjtest_us();
        ar = mjtest_avi_next(&avi, src, frame_cap, &sz);
        uint32_t ft1 = mjtest_us();

        if (ar == 0)
        {
            if (!mjtest_loop)
                break;

            mjtest_avi_close(&avi);
            if (!mjtest_avi_open(path, &avi))
            {
                mjtest_logf("reopen failed");
                break;
            }

            loops++;
            ft0 = mjtest_us();
            ar = mjtest_avi_next(&avi, src, frame_cap, &sz);
            ft1 = mjtest_us();
        }

        if (ar < 0)
        {
            mjtest_logf("AVI read error frame=%d", f);
            break;
        }
        if (ar == 0)
            break;

        read_us = ft1 - ft0;

        jrc = mjtest_jpeg_prepare(src, &sz);
        if (jrc < 0)
        {
            mjtest_logf("unsupported JPEG markers at frame=%d", f);
            break;
        }
        if (jrc > 0 && !com_stripped)
        {
            mjtest_logf("JPEG COM marker stripped");
            com_stripped = 1;
        }

        uint32_t d0 = mjtest_us();
        drc = jpeg_rom_decode_buffer_ex(src, (int)sz, scale, max_kb,
                                        JPEG_ROM_DECODE_ALLOW_PLAY, &img);
        uint32_t d1 = mjtest_us();
        dec_us = d1 - d0;

        if (drc != JPEG_ROM_DECODE_OK)
        {
            int retry = jpeg_rom_decode_can_retry();
            mjtest_logf("decode failed frame=%d rc=%d retry=%d",
                        f, drc, retry);
            if (!retry)
            {
                mjtest_decoder_stuck = 1;
                mjtest_set_status("reboot required");
                mjtest_logf("decoder stuck; reboot required");
            }
            break;
        }
        img_valid = 1;

        uint32_t r0 = mjtest_us();
        int rr = mjtest_render(canvas, img.yuv, img.w, img.h, img.stride,
                               target_w, &rect);
        uint32_t r1 = mjtest_us();
        render_us = r1 - r0;

        used_scale = img.scale;
        jpeg_rom_decode_free(&img);
        img_valid = 0;

        if (rr != 0)
        {
            mjtest_logf("render failed frame=%d", f);
            break;
        }

        int full = !have_rect ||
                   rect.x_group != last_rect.x_group ||
                   rect.y != last_rect.y ||
                   rect.groups != last_rect.groups ||
                   rect.rows != last_rect.rows;

        uint32_t p0 = mjtest_us();
        int pr = mjtest_present(canvas, full ? 0 : &rect);
        uint32_t p1 = mjtest_us();
        pres_us = p1 - p0;

        if (full && pr)
        {
            last_rect = rect;
            have_rect = 1;
        }

        if (!pr)
        {
            mjtest_logf("no playback descriptor frame=%d", f);
            break;
        }

        busy_us = p1 - ft0;
        mjtest_stat_add(&read_st, read_us);
        mjtest_stat_add(&dec_st, dec_us);
        mjtest_stat_add(&render_st, render_us);
        mjtest_stat_add(&pres_st, pres_us);
        mjtest_stat_add(&busy_st, busy_us);
        frames_done++;

        if (interval_us)
        {
            uint32_t elapsed = mjtest_us() - ft0;
            if (elapsed < interval_us)
                msleep((int)((interval_us - elapsed + 999) / 1000));
            else
                late++;
        }

        if ((f % 10) == 0)
        {
            uint32_t wall = mjtest_us() - run_start;
            uint32_t fps = wall
                         ? (uint32_t)frames_done * 1000000u / wall : 0;
            mjtest_set_status("%d/%d %d fps", frames_done, frames, (int)fps);
            mjtest_screen_status("MJPEG %d/%d  %d fps  dec=%d.%03d ms",
                                 frames_done, frames, (int)fps,
                                 (int)(dec_us / 1000),
                                 (int)(dec_us % 1000));
        }
    }

    uint32_t loop_frames = frames_done > 1 ? frames_done - 1 : 0;
    uint32_t wall = run_start ? mjtest_us() - run_start : 0;
    uint32_t busy_fps = busy_st.sum
                      ? (uint32_t)frames_done * 1000000u / busy_st.sum : 0;
    uint32_t eff_fps = wall
                     ? (uint32_t)loop_frames * 1000000u / wall : 0;

    mjtest_logf("src=%dx%d decoded_scale=%d frames=%d loops=%d late=%d",
                src_w, src_h, used_scale, frames_done, loops, late);
    mjtest_logf("read us avg=%d min=%d max=%d",
                (int)mjtest_stat_avg(&read_st, frames_done),
                (int)read_st.min, (int)read_st.max);
    mjtest_logf("decode us avg=%d min=%d max=%d",
                (int)mjtest_stat_avg(&dec_st, frames_done),
                (int)dec_st.min, (int)dec_st.max);
    mjtest_logf("render us avg=%d min=%d max=%d",
                (int)mjtest_stat_avg(&render_st, frames_done),
                (int)render_st.min, (int)render_st.max);
    mjtest_logf("present us avg=%d min=%d max=%d",
                (int)mjtest_stat_avg(&pres_st, frames_done),
                (int)pres_st.min, (int)pres_st.max);
    mjtest_logf("busy us avg=%d min=%d max=%d wall_us=%d",
                (int)mjtest_stat_avg(&busy_st, frames_done),
                (int)busy_st.min, (int)busy_st.max, (int)wall);
    mjtest_logf("fps effective=%d busy=%d target=%d",
                (int)eff_fps, (int)busy_fps, target_fps);

    if (mjtest_decoder_stuck)
    {
        mjtest_set_status("reboot required");
        mjtest_screen_status("MJPEG: decoder stuck, reboot required");
    }
    else
    {
        mjtest_set_status("%d frames, %d fps", frames_done, (int)eff_fps);
        mjtest_screen_status("MJPEG done: %d frames  %d fps  busy=%d fps",
                             frames_done, (int)eff_fps, (int)busy_fps);
    }

    rc = 0;

done:
    mjtest_keys_active = 0;

    if (img_valid)
        jpeg_rom_decode_free(&img);
    if (in_play)
        mjtest_leave_play();
    if (avi.fd)
        mjtest_avi_close(&avi);
    if (canvas)
        free(canvas);
    if (raw)
        fio_free(raw);

    if (mjtest_cancel && rc != 0)
        mjtest_set_status("cancelled");

    return rc;
}

static void mjtest_do_run(void)
{
    mjtest_wait_menu_closed();

    if (mjtest_decoder_stuck)
    {
        mjtest_set_status("reboot required");
        return;
    }

    if (mjtest_cancel)
    {
        mjtest_set_status("cancelled");
        mjtest_cancel = 0;
        return;
    }

    if (mjtest_avi_count <= 0)
        mjtest_do_scan();

    if (mjtest_avi_count <= 0)
    {
        mjtest_set_status("no AVIs");
        return;
    }

    mjtest_run_avi();
}

static void mjtest_worker_task(void* unused)
{
    (void)unused;

    mjtest_worker_alive = 1;
    msleep(300);

    while (!mjtest_shutdown)
    {
        if (mjtest_req_scan)
        {
            mjtest_req_scan = 0;
            mjtest_do_scan();
            mjtest_busy = 0;
        }
        else if (mjtest_req_run)
        {
            mjtest_req_run = 0;
            mjtest_do_run();
            mjtest_busy = 0;
        }
        else
        {
            msleep(100);
        }
    }

    mjtest_worker_alive = 0;
}

static unsigned int mjtest_keypress_cbr(unsigned int ev)
{
    struct event* e = (struct event*)ev;

    if (!mjtest_keys_active || !e)
        return 1;

    if (e->param == BGMT_PLAY || e->param == BGMT_MENU ||
        e->param == MJTEST_WB_RAW)
        mjtest_cancel = 1;

    /* The test owns the screen while it runs. */
    return 0;
}

static void mjtest_start_worker(void)
{
    if (mjtest_worker_alive)
        return;

    struct task* t = task_create("MJ_Test", 0x1b, 0x4000,
                                 mjtest_worker_task, 0);
    if (!t)
        mjtest_logf("worker task_create failed");
}

static MENU_UPDATE_FUNC(mjtest_status_display)
{
    MENU_SET_VALUE("%s", mjtest_status);
    MENU_SET_RINFO("Debug -> MJPEG playback test");
}

static MENU_UPDATE_FUNC(mjtest_avi_display)
{
    int n = mjtest_avi_count;

    if (n < 0)
        n = 0;
    if (n > MJTEST_MAX_AVI)
        n = MJTEST_MAX_AVI;

    entry->min = 0;
    entry->choices = mjtest_avi_choices;
    entry->edit_mode = (n > 1) ? EM_MANY_VALUES : EM_FEW_VALUES;

    if (n <= 0)
    {
        mjtest_avi_index = 0;
        mjtest_avi_choices[0] = "no AVIs";
        entry->max = 0;
        MENU_SET_VALUE("no AVIs (rescan)");
        MENU_SET_HELP("Use Rescan AVIs, then reopen this menu.");
        return;
    }

    if (mjtest_avi_index < 0 || mjtest_avi_index >= n)
        mjtest_avi_index = 0;

    for (int i = 0; i < n; i++)
        mjtest_avi_choices[i] = mjtest_avi_files[i].name;

    entry->max = n - 1;
    MENU_SET_VALUE("%s", mjtest_avi_files[mjtest_avi_index].name);
    MENU_SET_HELP("%s (%d KB)", mjtest_avi_files[mjtest_avi_index].path,
                  (int)(mjtest_avi_files[mjtest_avi_index].size / 1024));
}

static MENU_UPDATE_FUNC(mjtest_scale_display)
{
    static const char* names[] = { "Auto", "1/1", "1/2", "1/4" };
    int i = mjtest_scale_index;

    if (i < 0 || i > 3)
        i = 1;
    MENU_SET_VALUE("%s", names[i]);
}

static MENU_UPDATE_FUNC(mjtest_width_display)
{
    static const char* names[] = { "720", "640", "480" };
    int i = mjtest_width_index;

    if (i < 0 || i > 2)
        i = 0;
    MENU_SET_VALUE("%s", names[i]);
}

static MENU_UPDATE_FUNC(mjtest_fps_display)
{
    static const char* names[] = { "Max", "24", "30" };
    int i = mjtest_fps_index;

    if (i < 0 || i > 2)
        i = 1;
    MENU_SET_VALUE("%s", names[i]);
}

static MENU_UPDATE_FUNC(mjtest_log_display)
{
    MENU_SET_VALUE(mjtest_log ? "ON" : "OFF");
}

static MENU_SELECT_FUNC(mjtest_run_select)
{
    if (mjtest_decoder_stuck)
    {
        mjtest_set_status("reboot required");
        return;
    }

    if (mjtest_busy)
    {
        mjtest_set_status("busy");
        return;
    }

    mjtest_busy = 1;
    mjtest_cancel = 0;
    mjtest_req_run = 1;
    mjtest_set_status("run queued: close menu");
    gui_stop_menu();
}

static MENU_SELECT_FUNC(mjtest_scan_select)
{
    if (mjtest_busy)
    {
        mjtest_set_status("busy");
        return;
    }

    mjtest_busy = 1;
    mjtest_req_scan = 1;
    mjtest_set_status("scan queued: close menu");
    gui_stop_menu();
}

static MENU_SELECT_FUNC(mjtest_cancel_select)
{
    mjtest_cancel = 1;
    mjtest_set_status("cancelling");
}

static struct menu_entry mjtest_menu[] = {
    {
        .name = "MJPEG playback test",
        .select = menu_open_submenu,
        .help = "Decode an MJPEG AVI with the ROM JPEG engine.",
        .help2 = "Diagnostic module; writes B:/ML/LOGS/MJTEST.LOG.",
        .children = (struct menu_entry[]) {
            {
                .name = "Status",
                .update = mjtest_status_display,
                .help = "Idle, scanning, running, done or error.",
            },
            {
                .name = "AVI file",
                .priv = &mjtest_avi_index,
                .min = 0,
                .max = 0,
                .choices = mjtest_avi_choices,
                .update = mjtest_avi_display,
                .help = "MJPEG AVI from B:/DCIM.",
                .help2 = "Use Rescan AVIs, then choose here.",
            },
            {
                .name = "Rescan AVIs",
                .select = mjtest_scan_select,
                .help = "Scan B:/DCIM for AVI files.",
                .help2 = "Close the menu to scan, then reopen it.",
            },
            {
                .name = "Scale",
                .priv = &mjtest_scale_index,
                .min = 0,
                .max = 3,
                .update = mjtest_scale_display,
                .help = "Decode scale: Auto, 1/1, 1/2 or 1/4.",
                .help2 = "1/1 is the source size; smaller is faster.",
            },
            {
                .name = "Output width",
                .priv = &mjtest_width_index,
                .min = 0,
                .max = 2,
                .update = mjtest_width_display,
                .help = "Maximum output width: 720, 640 or 480.",
                .help2 = "Narrower output renders and presents less.",
            },
            {
                .name = "Target FPS",
                .priv = &mjtest_fps_index,
                .min = 0,
                .max = 2,
                .update = mjtest_fps_display,
                .help = "Pace to 24 or 30 fps, or run as fast as possible.",
                .help2 = "Max measures the ceiling; 24/30 counts late frames.",
            },
            {
                .name = "Frames",
                .priv = &mjtest_frames,
                .min = 10,
                .max = 600,
                .unit = UNIT_DEC,
                .help = "Number of frames to run.",
            },
            {
                .name = "Loop",
                .priv = &mjtest_loop,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Restart the AVI when it ends.",
            },
            {
                .name = "Max KB",
                .priv = &mjtest_max_kb,
                .min = 1024,
                .max = 8192,
                .unit = UNIT_DEC,
                .help = "Output allocation cap for one ROM decode.",
                .help2 = "A smaller cap forces a coarser decode scale.",
            },
            {
                .name = "Run",
                .select = mjtest_run_select,
                .help = "Run the selected AVI.",
                .help2 = "Close the menu; PLAY/MENU/WB aborts.",
            },
            {
                .name = "Cancel",
                .select = mjtest_cancel_select,
                .help = "Stop the current run.",
            },
            {
                .name = "Log",
                .priv = &mjtest_log,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .update = mjtest_log_display,
                .help = "Write per-run results to B:/ML/LOGS/MJTEST.LOG.",
            },
            MENU_EOL,
        },
    },
};

static unsigned int mjtest_init(void)
{
    mjtest_shutdown = 0;
    mjtest_req_scan = 0;
    mjtest_req_run = 0;
    mjtest_busy = 0;
    mjtest_cancel = 0;
    mjtest_keys_active = 0;
    mjtest_worker_alive = 0;
    mjtest_decoder_stuck = 0;
    mjtest_avi_count = 0;
    mjtest_set_status("idle");

    menu_add("Debug", mjtest_menu, COUNT(mjtest_menu));
    mjtest_start_worker();

    if (!mjtest_worker_alive)
        return 0;

    mjtest_req_scan = 1;
    mjtest_busy = 1;
    mjtest_set_status("scan queued");
    return 0;
}

static unsigned int mjtest_deinit(void)
{
    mjtest_shutdown = 1;
    mjtest_cancel = 1;
    mjtest_req_scan = 0;
    mjtest_req_run = 0;
    mjtest_keys_active = 0;

    for (int i = 0; i < 120 && mjtest_worker_alive; i++)
        msleep(50);

    if (PLAY_OR_QR_MODE)
    {
        exit_play_qr_mode();
        msleep(300);
    }

    menu_redraw_blocked = 0;
    statusbar_clear();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(mjtest_init)
    MODULE_DEINIT(mjtest_deinit)
    MODULE_LONGNAME("MJPEG playback test")
MODULE_INFO_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_KEYPRESS_RAW, mjtest_keypress_cbr, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(mjtest_avi_index)
    MODULE_CONFIG(mjtest_scale_index)
    MODULE_CONFIG(mjtest_width_index)
    MODULE_CONFIG(mjtest_fps_index)
    MODULE_CONFIG(mjtest_frames)
    MODULE_CONFIG(mjtest_loop)
    MODULE_CONFIG(mjtest_max_kb)
    MODULE_CONFIG(mjtest_log)
MODULE_CONFIGS_END()
