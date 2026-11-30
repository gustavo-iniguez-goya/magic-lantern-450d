/**
 * mjplay - MJPEG AVI player for the 450D.
 *
 * Video only.  The first frame is decoded in photo mode; the rest decode in
 * playback with JPEG_ROM_DECODE_ALLOW_PLAY while the previous frame stays on
 * the playback descriptors.  Late frames are skipped to keep wall-clock time.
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

#include "mjplay.h"

CONFIG_INT("mjplay.avi",    mjplay_avi_index,   0);
CONFIG_INT("mjplay.width",  mjplay_width_index, 0); /* 0=480, 1=640, 2=720 */
CONFIG_INT("mjplay.scale",  mjplay_scale_index, 0); /* 0=auto */
CONFIG_INT("mjplay.loop",   mjplay_loop,        0);
CONFIG_INT("mjplay.drop",   mjplay_drop,        1);
CONFIG_INT("mjplay.max_kb", mjplay_max_kb,      4096);
CONFIG_INT("mjplay.log",    mjplay_log,         0);

#define MJPLAY_STATUS_Y     456
#define MJPLAY_WB_RAW       0x0e
#define MJPLAY_KEY_EXIT     (-100)
#define MJPLAY_KEY_BACK     (-101)
#define MJPLAY_KEY_PAUSE    (-102)

static volatile int mjplay_shutdown;
static volatile int mjplay_req_scan;
static volatile int mjplay_req_play;
static volatile int mjplay_busy;
static volatile int mjplay_cancel;
static volatile int mjplay_keys_active;
static volatile int mjplay_worker_alive;
static volatile int mjplay_decoder_stuck;
static volatile int mjplay_key;
static volatile int mjplay_seek_sec;
static volatile int mjplay_zoom_dir;

static char mjplay_status[64] = "idle";
static char mjplay_req_path[MJPLAY_MAX_PATH];

static int mjplay_avi_count;
static mjplay_avi_file_t mjplay_avi_files[MJPLAY_MAX_AVI];
static const char* mjplay_avi_choices[MJPLAY_MAX_AVI] = { "no AVIs" };

extern int menu_redraw_blocked;

static void mjplay_set_status(const char* fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(mjplay_status, sizeof(mjplay_status), fmt, ap);
    va_end(ap);
}

/* PITFALLS 4.8: no %u/%lu/%zu/%llu on this port. */
static void mjplay_logf(const char* fmt, ...)
{
    char line[192];
    va_list ap;

    if (!mjplay_log)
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

    FILE* f = FIO_CreateFileOrAppend("B:/ML/LOGS/MJPLAY.LOG");
    if (!f)
        return;

    FIO_WriteFile(f, line, n);
    FIO_CloseFile(f);
}

static uint32_t mjplay_us(void)
{
    return (uint32_t)get_us_clock_value();
}

static const char* mjplay_basename(const char* path)
{
    const char* base = path;

    if (!path)
        return "";

    for (const char* p = path; *p; p++)
    {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }

    return base;
}

static int mjplay_width_value(void)
{
    if (mjplay_width_index == 1)
        return 640;
    if (mjplay_width_index == 2)
        return 720;
    return 480;
}

static int mjplay_scale_value(void)
{
    static const int scales[] = { 0, 1, 2, 4 };
    int i = mjplay_scale_index;

    if (i < 0 || i >= (int)(sizeof(scales) / sizeof(scales[0])))
        i = 0;
    return scales[i];
}

static void mjplay_wait_menu_closed(void)
{
    for (int i = 0; i < 30 && gui_menu_shown(); i++)
        msleep(100);
}

static void mjplay_leave_play(void)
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

static int mjplay_enter_play(void)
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

static void mjplay_screen_status(const char* fmt, ...)
{
    char buf[80];
    va_list ap;

    if (!DISPLAY_IS_ON)
        return;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    set_ml_palette();
    bmp_fill(COLOR_BG, 0, MJPLAY_STATUS_Y, BMP_SCREEN_WIDTH,
             font_med.height);
    bmp_printf(FONT(FONT_MED, COLOR_WHITE, COLOR_BG), 0, MJPLAY_STATUS_Y,
               "%s", buf);
}

/* The ROM JPEG marker parser does not handle a COM segment.  Remove it in
 * place and reject progressive/lossless SOF markers. */
static int mjplay_jpeg_prepare(uint8_t* buf, uint32_t* size)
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

        if ((m >= 0xC0 && m <= 0xCF) &&
            m != 0xC0 && m != 0xC1 && m != 0xC4 &&
            m != 0xC8 && m != 0xCC)
            return -1;

        i += 2 + len;
    }

    *size = n;
    return stripped ? 1 : 0;
}

static int mjplay_do_scan(void)
{
    mjplay_wait_menu_closed();

    mjplay_set_status("scanning");
    int n = mjplay_scan_avi_files(mjplay_avi_files, MJPLAY_MAX_AVI);

    if (n < 0)
    {
        mjplay_avi_count = 0;
        mjplay_set_status("cannot open DCIM");
        mjplay_logf("scan: cannot open DCIM");
        return -1;
    }

    mjplay_avi_count = n;
    if (mjplay_avi_index < 0 || mjplay_avi_index >= mjplay_avi_count)
        mjplay_avi_index = 0;

    mjplay_set_status("%d AVIs", n);
    mjplay_logf("scan: %d AVIs", n);
    return 0;
}

static int mjplay_reopen(mjplay_avi_t* avi, const char* path)
{
    mjplay_avi_close(avi);
    return mjplay_avi_open(path, avi);
}

static int mjplay_restart(mjplay_avi_t* avi, const char* path)
{
    if (avi->frame_pos && avi->index_count > 0)
        return mjplay_avi_seek(avi, 0);
    return mjplay_reopen(avi, path);
}

static int mjplay_play_file(const char* path, int from_fileman)
{
    uint8_t* raw = 0;
    uint8_t* src = 0;
    uint8_t* canvas = 0;
    mjplay_avi_t avi;
    memset(&avi, 0, sizeof(avi));
    jpeg_rom_image_t img;
    memset(&img, 0, sizeof(img));
    int img_valid = 0;
    int in_play = 0;
    int exit_to_menu = 0;
    int rc = -1;
    int error = 0;

    mjplay_cancel = 0;
    mjplay_key = 0;
    mjplay_seek_sec = 0;
    mjplay_zoom_dir = 0;
    mjplay_decoder_stuck = 0;

    if (!path || !path[0])
    {
        mjplay_set_status("no file");
        return -1;
    }

    if (lv || is_movie_mode())
    {
        mjplay_set_status("use photo mode");
        mjplay_logf("refused: lv=%d movie=%d", lv, is_movie_mode());
        return -1;
    }

    if (PLAY_MODE)
    {
        mjplay_leave_play();
        msleep(300);
    }

    if (!mjplay_avi_open(path, &avi))
    {
        mjplay_set_status("cannot open AVI");
        mjplay_logf("cannot open AVI %s", path);
        error = 1;
        goto done;
    }

    uint32_t frame_cap = avi.max_frame;
    if (frame_cap < MJPLAY_MAX_JPEG)
        frame_cap = MJPLAY_MAX_JPEG;
    if (frame_cap > 8u * 1024u * 1024u)
        frame_cap = 8u * 1024u * 1024u;

    raw = fio_malloc(frame_cap + MJPLAY_JPEG_SLACK + MJPLAY_JPEG_ALIGN);
    if (!raw)
    {
        mjplay_set_status("no JPEG memory");
        mjplay_logf("jpeg buffer alloc failed cap=%d", (int)frame_cap);
        error = 1;
        goto done;
    }
    src = (uint8_t*)(((uintptr_t)raw + MJPLAY_JPEG_ALIGN - 1) &
                     ~(uintptr_t)(MJPLAY_JPEG_ALIGN - 1));

    canvas = malloc(MJPLAY_CANVAS_BYTES);
    if (!canvas)
    {
        mjplay_set_status("no canvas memory");
        mjplay_logf("canvas alloc failed");
        error = 1;
        goto done;
    }
    mjplay_canvas_black(canvas);

    int width = mjplay_width_value();
    int scale = mjplay_scale_value();
    int max_kb = mjplay_max_kb;
    int fps = avi.fps > 0 ? avi.fps : 24;
    uint32_t interval = 1000000u / (uint32_t)fps;
    int total = avi.total_frames;

    mjplay_logf("play %s fps=%d total=%d width=%d scale=%d cap=%d loop=%d",
                path, fps, total, width, scale, (int)frame_cap, mjplay_loop);
    mjplay_set_status("loading");

    mjplay_keys_active = 1;

    uint32_t sz = 0;
    uint32_t t_read0 = mjplay_us();
    int ar = mjplay_avi_next(&avi, src, frame_cap, &sz);
    (void)t_read0;

    if (ar != 1)
    {
        if (ar == 0)
        {
            mjplay_set_status("no video frames");
            mjplay_logf("no video frame in AVI");
        }
        else
        {
            mjplay_set_status("AVI frame too large");
            mjplay_logf("first AVI frame read failed cap=%d", (int)frame_cap);
        }
        error = 1;
        goto done;
    }

    int jrc = mjplay_jpeg_prepare(src, &sz);
    if (jrc < 0)
    {
        mjplay_set_status("unsupported JPEG");
        mjplay_logf("unsupported JPEG markers");
        error = 1;
        goto done;
    }
    if (jrc > 0)
        mjplay_logf("JPEG COM marker stripped");

    int drc = jpeg_rom_decode_buffer_ex(src, (int)sz, scale, max_kb, 0, &img);
    if (drc != JPEG_ROM_DECODE_OK)
    {
        if (!jpeg_rom_decode_can_retry())
        {
            mjplay_decoder_stuck = 1;
            mjplay_set_status("reboot required");
            mjplay_logf("decoder stuck after first decode rc=%d", drc);
        }
        else
        {
            mjplay_set_status("decode failed");
            mjplay_logf("first decode failed rc=%d", drc);
        }
        error = 1;
        goto done;
    }
    img_valid = 1;

    mjplay_rect_t rect;
    memset(&rect, 0, sizeof(rect));
    if (mjplay_render(canvas, img.yuv, img.w, img.h, img.stride,
                      width, &rect) != 0)
    {
        mjplay_set_status("render failed");
        mjplay_logf("first render failed");
        error = 1;
        goto done;
    }
    jpeg_rom_decode_free(&img);
    img_valid = 0;

    if (!mjplay_enter_play())
    {
        mjplay_set_status("cannot enter playback");
        mjplay_logf("enter play failed");
        error = 1;
        goto done;
    }
    in_play = 1;

    int presented = 0;
    for (int i = 0; i < 40; i++)
    {
        if (mjplay_present(canvas, 0))
        {
            presented = 1;
            break;
        }
        msleep(50);
    }

    if (!presented)
    {
        mjplay_set_status("no playback descriptor");
        mjplay_logf("no playback descriptor");
        error = 1;
        goto done;
    }

    mjplay_rect_t last_rect = rect;
    int have_rect = 1;
    int frame_index = 1;
    int shown = 0;
    int dropped = 0;
    int loops = 0;
    int paused = 0;
    int com_stripped = 0;
    uint32_t start = mjplay_us();
    uint32_t deadline = start + interval;
    uint32_t last_status = start;
    uint32_t run_start = start;

    mjplay_screen_status("%s  %d/%d", mjplay_basename(path), frame_index,
                         total);

    while (!mjplay_shutdown)
    {
        int force_frame = 0;
        int key = mjplay_key;
        if (key)
        {
            mjplay_key = 0;

            if (key == MJPLAY_KEY_EXIT)
                break;
            if (key == MJPLAY_KEY_BACK)
            {
                exit_to_menu = 1;
                break;
            }
            if (key == MJPLAY_KEY_PAUSE)
            {
                paused = !paused;
                if (!paused)
                {
                    start = mjplay_us();
                    deadline = start + interval;
                }
                mjplay_screen_status("%s  %d/%d%s", mjplay_basename(path),
                                     frame_index, total,
                                     paused ? "  PAUSED" : "");
            }
        }

        int seek = mjplay_seek_sec;
        if (seek)
        {
            mjplay_seek_sec = 0;
            int total_known = total > 0 ? total : avi.index_count;

            if (total_known > 0 && avi.index_count > 0)
            {
                int target = (frame_index - 1) + seek * fps;
                if (target < 0)
                    target = 0;
                if (target >= total_known)
                    target = total_known - 1;
                if (target >= avi.index_count)
                    target = avi.index_count - 1;

                if (mjplay_avi_seek(&avi, target))
                {
                    frame_index = target;
                    deadline = mjplay_us();
                    force_frame = 1;
                    last_status = 0;
                    mjplay_set_status("seek %d/%d", target + 1,
                                      total_known);
                }
                else
                {
                    mjplay_set_status("cannot seek");
                }
            }
            else
            {
                mjplay_set_status("cannot seek");
            }
        }

        int zoom = mjplay_zoom_dir;
        if (zoom && !seek)
        {
            mjplay_zoom_dir = 0;
            if (zoom > 10)
                zoom = 10;
            if (zoom < -10)
                zoom = -10;

            int base = mjplay_width_index;
            if (base < 0 || base > 2)
                base = 0;
            int ni = (base + zoom) % 3;
            if (ni < 0)
                ni += 3;

            mjplay_width_index = ni;
            width = mjplay_width_value();

            jpeg_rom_image_t zi;
            memset(&zi, 0, sizeof(zi));
            int zrc = jpeg_rom_decode_buffer_ex(
                src, (int)sz, scale, max_kb,
                JPEG_ROM_DECODE_ALLOW_PLAY, &zi);

            if (zrc != JPEG_ROM_DECODE_OK)
            {
                mjplay_logf("zoom decode failed rc=%d", zrc);
                if (!jpeg_rom_decode_can_retry())
                {
                    mjplay_decoder_stuck = 1;
                    mjplay_set_status("reboot required");
                    error = 1;
                    break;
                }
                mjplay_set_status("zoom failed");
                continue;
            }

            int zr = mjplay_render(canvas, zi.yuv, zi.w, zi.h, zi.stride,
                                   width, &rect);
            jpeg_rom_decode_free(&zi);

            if (zr != 0)
            {
                mjplay_set_status("render failed");
                error = 1;
                break;
            }

            if (!mjplay_present(canvas, 0))
            {
                mjplay_set_status("no playback descriptor");
                error = 1;
                break;
            }

            last_rect = rect;
            have_rect = 1;
            deadline = mjplay_us();
            last_status = 0;
            mjplay_set_status("width %d", width);
            mjplay_screen_status("%s  %d/%d  width %d%s",
                                 mjplay_basename(path), frame_index, total,
                                 width, paused ? "  PAUSED" : "");
            continue;
        }

        if (paused && !force_frame)
        {
            msleep(50);
            continue;
        }

        uint32_t now = mjplay_us();

        while (mjplay_drop && now > deadline + interval)
        {
            int sk = mjplay_avi_skip(&avi);
            if (sk == 0)
            {
                if (mjplay_loop)
                {
                    if (!mjplay_restart(&avi, path))
                    {
                        mjplay_logf("reopen failed");
                        mjplay_cancel = 1;
                        error = 1;
                        break;
                    }
                    frame_index = 0;
                    loops++;
                    /* Keep the deadline: a slow loop must catch up rather
                     * than restarting the wall clock. */
                    continue;
                }
                break;
            }
            if (sk < 0)
            {
                mjplay_logf("AVI skip error");
                mjplay_cancel = 1;
                error = 1;
                break;
            }

            frame_index++;
            dropped++;
            deadline += interval;
            now = mjplay_us();
        }

        if (mjplay_cancel && !mjplay_shutdown)
            break;

        ar = mjplay_avi_next(&avi, src, frame_cap, &sz);
        if (ar == 0)
        {
            if (mjplay_loop)
            {
                if (!mjplay_restart(&avi, path))
                {
                    mjplay_logf("reopen failed");
                    error = 1;
                    break;
                }
                frame_index = 0;
                loops++;
                /* Keep the deadline across the loop boundary. */
                continue;
            }
            break;
        }
        if (ar < 0)
        {
            mjplay_logf("AVI read error");
            error = 1;
            break;
        }

        jrc = mjplay_jpeg_prepare(src, &sz);
        if (jrc < 0)
        {
            mjplay_logf("unsupported JPEG at frame %d", frame_index + 1);
            error = 1;
            break;
        }
        if (jrc > 0 && !com_stripped)
        {
            mjplay_logf("JPEG COM marker stripped");
            com_stripped = 1;
        }

        drc = jpeg_rom_decode_buffer_ex(src, (int)sz, scale, max_kb,
                                        JPEG_ROM_DECODE_ALLOW_PLAY, &img);
        if (drc != JPEG_ROM_DECODE_OK)
        {
            int retry = jpeg_rom_decode_can_retry();
            mjplay_logf("decode failed frame=%d rc=%d retry=%d",
                        frame_index + 1, drc, retry);
            if (!retry)
            {
                mjplay_decoder_stuck = 1;
                mjplay_set_status("reboot required");
            }
            error = 1;
            break;
        }
        img_valid = 1;

        if (mjplay_render(canvas, img.yuv, img.w, img.h, img.stride,
                          width, &rect) != 0)
        {
            mjplay_logf("render failed frame=%d", frame_index + 1);
            error = 1;
            break;
        }
        jpeg_rom_decode_free(&img);
        img_valid = 0;

        int full = !have_rect ||
                   rect.x_group != last_rect.x_group ||
                   rect.y != last_rect.y ||
                   rect.groups != last_rect.groups ||
                   rect.rows != last_rect.rows;

        if (!mjplay_present(canvas, full ? 0 : &rect))
        {
            mjplay_logf("no playback descriptor frame=%d", frame_index + 1);
            error = 1;
            break;
        }

        if (full)
        {
            last_rect = rect;
            have_rect = 1;
        }

        frame_index++;
        shown++;
        deadline += interval;

        now = mjplay_us();
        if (now < deadline)
        {
            uint32_t wait = deadline - now;
            if (wait >= 1000)
                msleep((int)(wait / 1000));
        }

        if (now - last_status >= 1000000)
        {
            uint32_t elapsed = now - run_start;
            int fps_now = elapsed ? (int)((uint32_t)shown * 1000000u / elapsed)
                                  : 0;
            mjplay_set_status("playing %d/%d", frame_index, total);
            mjplay_screen_status("%s  %d/%d  %d fps  w=%d drop=%d",
                                 mjplay_basename(path), frame_index, total,
                                 fps_now, width, dropped);
            last_status = now;
        }
    }

    uint32_t wall = mjplay_us() - run_start;
    mjplay_logf("stop frames=%d shown=%d dropped=%d loops=%d wall_ms=%d",
                frame_index, shown, dropped, loops, (int)(wall / 1000));
    rc = error ? -1 : 0;

done:
    mjplay_keys_active = 0;

    if (img_valid)
        jpeg_rom_decode_free(&img);
    if (in_play)
        mjplay_leave_play();
    if (avi.fd)
        mjplay_avi_close(&avi);
    if (canvas)
        free(canvas);
    if (raw)
        fio_free(raw);

    if (mjplay_decoder_stuck)
    {
        mjplay_set_status("reboot required");
        mjplay_screen_status("decoder stuck, reboot required");
    }
    else if (error)
    {
        mjplay_set_status("error");
        mjplay_screen_status("MJPEG player: error");
    }
    else if (mjplay_cancel)
    {
        mjplay_set_status("cancelled");
    }
    else
    {
        mjplay_set_status("done");
    }

    if (exit_to_menu && !mjplay_shutdown)
    {
        gui_open_menu();
        if (from_fileman)
        {
            for (int i = 0; i < 20 && !gui_menu_shown(); i++)
                msleep(50);
            msleep(300);
            menu_toggle_submenu();
            menu_set_dirty();
        }
    }

    return rc;
}

static void mjplay_do_play(void)
{
    mjplay_wait_menu_closed();

    if (mjplay_decoder_stuck)
    {
        mjplay_set_status("reboot required");
        return;
    }

    char path[MJPLAY_MAX_PATH];
    path[0] = 0;
    int from_fileman = 0;

    if (mjplay_req_path[0])
    {
        snprintf(path, sizeof(path), "%s", mjplay_req_path);
        from_fileman = 1;
    }
    else
    {
        if (mjplay_avi_count <= 0)
            mjplay_do_scan();
        if (mjplay_avi_count <= 0)
        {
            mjplay_set_status("no AVIs");
            return;
        }

        int ai = mjplay_avi_index;
        if (ai < 0 || ai >= mjplay_avi_count)
            ai = 0;
        snprintf(path, sizeof(path), "%s", mjplay_avi_files[ai].path);
    }

    mjplay_req_path[0] = 0;
    mjplay_play_file(path, from_fileman);
}

static void mjplay_worker_task(void* unused)
{
    (void)unused;

    mjplay_worker_alive = 1;
    msleep(300);

    while (!mjplay_shutdown)
    {
        if (mjplay_req_scan)
        {
            mjplay_req_scan = 0;
            mjplay_do_scan();
            mjplay_busy = 0;
        }
        else if (mjplay_req_play)
        {
            mjplay_req_play = 0;
            mjplay_do_play();
            mjplay_busy = 0;
        }
        else
        {
            msleep(100);
        }
    }

    mjplay_worker_alive = 0;
}

static unsigned int mjplay_keypress_cbr(unsigned int ev)
{
    struct event* e = (struct event*)ev;

    if (!mjplay_keys_active || !e)
        return 1;

    int wheel = (e->param == BGMT_WHEEL_LEFT ||
                 e->param == BGMT_WHEEL_RIGHT ||
                 e->param == BGMT_WHEEL_UP ||
                 e->param == BGMT_WHEEL_DOWN);
    int steps = (wheel && e->arg > 1) ? e->arg : 1;
    if (steps > 10)
        steps = 10;

    switch (e->param)
    {
        case BGMT_PLAY:
        case BGMT_MENU:
            mjplay_key = MJPLAY_KEY_EXIT;
            break;

        case MJPLAY_WB_RAW:
            mjplay_key = MJPLAY_KEY_BACK;
            break;

        case BGMT_PRESS_SET:
            mjplay_key = MJPLAY_KEY_PAUSE;
            break;

        case BGMT_PRESS_LEFT:
        case BGMT_WHEEL_LEFT:
            mjplay_seek_sec -= steps;
            break;

        case BGMT_PRESS_RIGHT:
        case BGMT_WHEEL_RIGHT:
            mjplay_seek_sec += steps;
            break;

        case BGMT_PRESS_UP:
        case BGMT_WHEEL_UP:
            mjplay_seek_sec += 5 * steps;
            break;

        case BGMT_PRESS_DOWN:
        case BGMT_WHEEL_DOWN:
            mjplay_seek_sec -= 5 * steps;
            break;

        case BGMT_PRESS_ZOOM_IN:
            mjplay_zoom_dir++;
            break;

        case BGMT_PRESS_ZOOM_OUT:
            mjplay_zoom_dir--;
            break;

        default:
            break;
    }

    return 0;
}

static void mjplay_start_worker(void)
{
    if (mjplay_worker_alive)
        return;

    struct task* t = task_create("MJ_Play", 0x1b, 0x4000,
                                 mjplay_worker_task, 0);
    if (!t)
        mjplay_logf("worker task_create failed");
}

void mjplay_start_path(const char* path)
{
    if (!path || !path[0])
        return;

    if (mjplay_busy || mjplay_decoder_stuck)
    {
        beep();
        return;
    }

    snprintf(mjplay_req_path, sizeof(mjplay_req_path), "%s", path);
    mjplay_busy = 1;
    mjplay_req_play = 1;
    mjplay_set_status("queued");
    gui_stop_menu();
}

static void mjplay_request_selected(void)
{
    if (mjplay_busy || mjplay_decoder_stuck)
    {
        beep();
        return;
    }

    mjplay_req_path[0] = 0;
    mjplay_busy = 1;
    mjplay_req_play = 1;
    mjplay_set_status("queued: close menu");
    gui_stop_menu();
}

static void mjplay_request_scan(void)
{
    if (mjplay_busy)
    {
        mjplay_set_status("busy");
        return;
    }

    mjplay_busy = 1;
    mjplay_req_scan = 1;
    mjplay_set_status("scan queued: close menu");
    gui_stop_menu();
}

static MENU_UPDATE_FUNC(mjplay_status_display)
{
    MENU_SET_VALUE("%s", mjplay_status);
    MENU_SET_RINFO("SET plays; Q opens options");
}

static MENU_UPDATE_FUNC(mjplay_avi_display)
{
    int n = mjplay_avi_count;

    if (n < 0)
        n = 0;
    if (n > MJPLAY_MAX_AVI)
        n = MJPLAY_MAX_AVI;

    entry->min = 0;
    entry->choices = mjplay_avi_choices;
    entry->edit_mode = (n > 1) ? EM_MANY_VALUES : EM_FEW_VALUES;

    if (n <= 0)
    {
        mjplay_avi_index = 0;
        mjplay_avi_choices[0] = "no AVIs";
        entry->max = 0;
        MENU_SET_VALUE("no AVIs (rescan)");
        MENU_SET_HELP("Use Rescan AVIs, then reopen this menu.");
        return;
    }

    if (mjplay_avi_index < 0 || mjplay_avi_index >= n)
        mjplay_avi_index = 0;

    for (int i = 0; i < n; i++)
        mjplay_avi_choices[i] = mjplay_avi_files[i].name;

    entry->max = n - 1;
    MENU_SET_VALUE("%s", mjplay_avi_files[mjplay_avi_index].name);
    MENU_SET_HELP("%s (%d KB)", mjplay_avi_files[mjplay_avi_index].path,
                  (int)(mjplay_avi_files[mjplay_avi_index].size / 1024));
}

static MENU_UPDATE_FUNC(mjplay_width_display)
{
    static const char* names[] = { "480", "640", "720" };
    int i = mjplay_width_index;

    if (i < 0 || i > 2)
        i = 0;
    MENU_SET_VALUE("%s", names[i]);
}

static MENU_UPDATE_FUNC(mjplay_scale_display)
{
    static const char* names[] = { "Auto", "1/1", "1/2", "1/4" };
    int i = mjplay_scale_index;

    if (i < 0 || i > 3)
        i = 0;
    MENU_SET_VALUE("%s", names[i]);
}

static MENU_UPDATE_FUNC(mjplay_log_display)
{
    MENU_SET_VALUE(mjplay_log ? "ON" : "OFF");
}

static MENU_SELECT_FUNC(mjplay_options_select)
{
    menu_open_submenu();
}

static MENU_SELECT_FUNC(mjplay_play_select)
{
    mjplay_request_selected();
}

static MENU_SELECT_FUNC(mjplay_scan_select)
{
    mjplay_request_scan();
}

static struct menu_entry mjplay_menu[] = {
    {
        .name = "MJPEG player",
        .select = mjplay_play_select,
        .select_Q = mjplay_options_select,
        .help = "Play an MJPEG AVI from B:/DCIM.",
        .help2 = "SET plays the selected file; Q/WB opens options.",
        .children = (struct menu_entry[]) {
            {
                .name = "Status",
                .update = mjplay_status_display,
                .help = "Idle, scanning, playing, paused or error.",
            },
            {
                .name = "AVI file",
                .priv = &mjplay_avi_index,
                .min = 0,
                .max = 0,
                .choices = mjplay_avi_choices,
                .update = mjplay_avi_display,
                .help = "MJPEG AVI from B:/DCIM.",
                .help2 = "Use Rescan AVIs, then choose here.",
            },
            {
                .name = "Rescan AVIs",
                .select = mjplay_scan_select,
                .help = "Scan B:/DCIM for AVI files.",
            },
            {
                .name = "Output width",
                .priv = &mjplay_width_index,
                .min = 0,
                .max = 2,
                .update = mjplay_width_display,
                .help = "480, 640 or 720 pixels wide.",
                .help2 = "480 is real-time; zoom +/- cycles this while playing.",
            },
            {
                .name = "Scale",
                .priv = &mjplay_scale_index,
                .min = 0,
                .max = 3,
                .update = mjplay_scale_display,
                .help = "Decode scale: Auto, 1/1, 1/2 or 1/4.",
                .help2 = "Smaller scales decode faster; Auto fits Max KB.",
            },
            {
                .name = "Loop",
                .priv = &mjplay_loop,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Restart the AVI at the end.",
            },
            {
                .name = "Drop frames",
                .priv = &mjplay_drop,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Skip late frames to keep wall-clock time.",
                .help2 = "OFF shows every frame and plays slower than real time.",
            },
            {
                .name = "Max KB",
                .priv = &mjplay_max_kb,
                .min = 1024,
                .max = 8192,
                .unit = UNIT_DEC,
                .help = "Output allocation cap for one ROM decode.",
                .help2 = "A smaller cap forces a coarser decode scale.",
            },
            {
                .name = "Log",
                .priv = &mjplay_log,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .update = mjplay_log_display,
                .help = "Write play start/stop details to B:/ML/LOGS/MJPLAY.LOG.",
            },
            MENU_EOL,
        },
    },
};

static unsigned int mjplay_init(void)
{
    mjplay_shutdown = 0;
    mjplay_req_scan = 0;
    mjplay_req_play = 0;
    mjplay_busy = 0;
    mjplay_cancel = 0;
    mjplay_keys_active = 0;
    mjplay_worker_alive = 0;
    mjplay_decoder_stuck = 0;
    mjplay_key = 0;
    mjplay_avi_count = 0;
    mjplay_req_path[0] = 0;
    mjplay_set_status("idle");

    menu_add("Movie", mjplay_menu, COUNT(mjplay_menu));
    mjplay_fileman_register();
    mjplay_start_worker();

    if (!mjplay_worker_alive)
        return 0;

    mjplay_req_scan = 1;
    mjplay_busy = 1;
    mjplay_set_status("scan queued");
    return 0;
}

static unsigned int mjplay_deinit(void)
{
    mjplay_shutdown = 1;
    mjplay_cancel = 1;
    mjplay_req_scan = 0;
    mjplay_req_play = 0;
    mjplay_keys_active = 0;

    for (int i = 0; i < 120 && mjplay_worker_alive; i++)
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
    MODULE_INIT(mjplay_init)
    MODULE_DEINIT(mjplay_deinit)
    MODULE_LONGNAME("MJPEG player")
MODULE_INFO_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_KEYPRESS_RAW, mjplay_keypress_cbr, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(mjplay_avi_index)
    MODULE_CONFIG(mjplay_width_index)
    MODULE_CONFIG(mjplay_scale_index)
    MODULE_CONFIG(mjplay_loop)
    MODULE_CONFIG(mjplay_drop)
    MODULE_CONFIG(mjplay_max_kb)
    MODULE_CONFIG(mjplay_log)
MODULE_CONFIGS_END()
