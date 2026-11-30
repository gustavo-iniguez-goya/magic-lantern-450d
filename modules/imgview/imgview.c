/**
 * imgview - fullscreen JPEG/CR2 viewer for the Canon EOS 450D.
 *
 * The viewer is entered from file_man (View on a JPG/CR2) or from the
 * Shoot -> Image Viewer menu.  Decoding normally happens while the camera is
 * in photo mode.  The finished frames are copied to the playback Vram
 * descriptors only after enter_play_mode().  imgview.decode_in_play is an
 * experimental path that decodes in playback while the previous descriptor
 * contents stay on screen.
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

#include "imgview.h"

CONFIG_INT("imgview.scale",   imgview_scale,    0);
CONFIG_INT("imgview.fallback", imgview_fallback, 1);
CONFIG_INT("imgview.max_kb",  imgview_max_kb,   4096);
CONFIG_INT("imgview.log",     imgview_log,      0);
CONFIG_INT("imgview.decode_in_play", imgview_decode_in_play, 1);
/* 450D WB raw key: press 0x0e, release 0x0f.  The ROM labels the same code
 * BGMT_PRESS_DIRECT_PRINT/BGMT_Q on this port; the raw trace is authoritative.
 * The matching helper also accepts the 0x10000000 OLC form. */
CONFIG_INT("imgview.wb_key",  imgview_wb_key,   0x0e);

volatile int imgview_shutdown;
volatile int imgview_phase = IMGVIEW_PHASE_IDLE;
char imgview_status[64] = "idle";

static volatile int imgview_req;
static volatile int imgview_req_last;
static char imgview_req_path[IMGVIEW_MAX_PATH];
static volatile int imgview_busy_flag;
static volatile int imgview_worker_alive;
static volatile int imgview_keys_active;
static volatile int imgview_key;
static volatile int imgview_last_key;
static volatile int imgview_running;

/* Raw key trace.  The keypress CBR runs in the GUI task and must not do FIO;
 * it only records events here.  The worker drains them into IMGVIEW.LOG. */
#define IMGVIEW_KEY_TRACE_SIZE 8
static volatile int imgview_key_trace_head;
static volatile int imgview_key_trace_tail;
static volatile int imgview_key_trace_type[IMGVIEW_KEY_TRACE_SIZE];
static volatile int imgview_key_trace_param[IMGVIEW_KEY_TRACE_SIZE];
static volatile int imgview_key_trace_arg[IMGVIEW_KEY_TRACE_SIZE];

/* Why the viewer was opened, so the back key can restore it. */
#define IMGVIEW_FROM_NONE     0
#define IMGVIEW_FROM_ML       1
#define IMGVIEW_FROM_FILEMAN  2
static volatile int imgview_req_from;

/* Sentinel stored in imgview_key by the WB/back button. */
#define IMGVIEW_KEY_BACK      (-100)

extern int menu_redraw_blocked;

int imgview_busy(void)
{
    return imgview_busy_flag || imgview_req || imgview_running;
}

void imgview_set_status(const char* fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(imgview_status, sizeof(imgview_status), fmt, ap);
    va_end(ap);
}

void imgview_logf(const char* fmt, ...)
{
    if (!imgview_log)
        return;

    char line[192];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    if (n < 0)
        return;
    if (n > (int)sizeof(line) - 2)
        n = (int)sizeof(line) - 2;

    line[n++] = '\n';
    line[n] = 0;

    FILE* f = FIO_CreateFileOrAppend("B:/ML/LOGS/IMGVIEW.LOG");
    if (!f)
        return;

    FIO_WriteFile(f, line, n);
    FIO_CloseFile(f);
}

/* ------------------------------------------------------------------------- */
/* mode helpers                                                              */
/* ------------------------------------------------------------------------- */

static void imgview_wait_menu_closed(void)
{
    for (int i = 0; i < 30 && gui_menu_shown(); i++)
        msleep(100);
}

static void imgview_leave_play(void)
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

static int imgview_enter_play(void)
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

/* ------------------------------------------------------------------------- */
/* status line and decode helpers                                            */
/* ------------------------------------------------------------------------- */

static const char* imgview_basename(const char* path)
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

static const char* imgview_rc_text(int rc)
{
    switch (rc)
    {
        case JPEG_ROM_DECODE_EINVAL:      return "invalid request";
        case JPEG_ROM_DECODE_EBUSY:       return "decoder busy";
        case JPEG_ROM_DECODE_EUNSAFE:     return "playback busy";
        case JPEG_ROM_DECODE_ENODRIVER:   return "no decoder";
        case JPEG_ROM_DECODE_EPOST:       return "queue error";
        case JPEG_ROM_DECODE_ETIMEOUT:    return "decode timeout";
        case JPEG_ROM_DECODE_EFAIL:       return "decode failed";
        case JPEG_ROM_DECODE_EMEM:        return "no memory";
        case JPEG_ROM_DECODE_ESIZE:       return "bad size";
        case JPEG_ROM_DECODE_ESCALE:      return "bad scale";
        case JPEG_ROM_DECODE_ERELEASE:    return "release failed";
        case JPEG_ROM_DECODE_ESWITCH:     return "decoder switched";
        case JPEG_ROM_DECODE_EUNSUPPORTED: return "unsupported";
        default:                          return "decode failed";
    }
}

static void imgview_show_error(int rc)
{
    imgview_status_line_show("Error: %s", imgview_rc_text(rc));
}

static void imgview_show_error_text(const char* text)
{
    imgview_status_line_show("Error: %s", text ? text : "unknown");
}

static int imgview_rc_fatal(int rc)
{
    return rc == JPEG_ROM_DECODE_ETIMEOUT ||
           rc == JPEG_ROM_DECODE_EFAIL ||
           rc == JPEG_ROM_DECODE_ERELEASE;
}

static void imgview_key_trace_push(const struct event* e)
{
    int head = imgview_key_trace_head;
    int next = (head + 1) & (IMGVIEW_KEY_TRACE_SIZE - 1);

    imgview_key_trace_type[head] = e->type;
    imgview_key_trace_param[head] = e->param;
    imgview_key_trace_arg[head] = e->arg;

    if (next == imgview_key_trace_tail)
        imgview_key_trace_tail = (imgview_key_trace_tail + 1) &
                                 (IMGVIEW_KEY_TRACE_SIZE - 1);

    imgview_key_trace_head = next;
}

static void imgview_key_trace_drain(void)
{
    int tail = imgview_key_trace_tail;

    while (tail != imgview_key_trace_head)
    {
        imgview_logf("raw key type=%d param=%d arg=0x%x",
                     imgview_key_trace_type[tail],
                     imgview_key_trace_param[tail],
                     (unsigned)imgview_key_trace_arg[tail]);
        tail = (tail + 1) & (IMGVIEW_KEY_TRACE_SIZE - 1);
        imgview_key_trace_tail = tail;
    }
}

/* Decode one file into the canvas.  The old frame stays on the playback
 * descriptors until the caller presents the new one. */
static int imgview_decode_path(const char* path, uint8_t* dst,
                               unsigned flags, int allow_fallback)
{
    imgview_image_t img;

    imgview_set_status("loading %s", imgview_basename(path));
    imgview_status_line_show("Loading %s", imgview_basename(path));

    int rc = imgview_decode(path, imgview_scale, imgview_max_kb,
                            allow_fallback, flags, &img);
    if (rc == 0)
    {
        int rrc = imgview_render(dst, &img);
        imgview_logf("frame %s %dx%d scale=%d fallback=%d render=%d",
                     path, img.w, img.h, img.scale, img.fallback, rrc);
        imgview_image_free(&img);

        if (rrc != 0)
        {
            imgview_canvas_black(dst);
            imgview_status_line_show("Error: render failed");
            return JPEG_ROM_DECODE_EFAIL;
        }

        return 0;
    }

    imgview_canvas_black(dst);
    imgview_logf("frame %s failed rc=%d", path, rc);
    imgview_show_error(rc);
    return rc;
}

/* Default entry: the Canon folder the camera is currently shooting into. */
static int imgview_default_dir(char* dir, int size)
{
    const char* d = get_dcim_dir();

    if (!d || !d[0] || !dir || size <= 0)
        return -1;

    snprintf(dir, size, "%s", d);
    return 0;
}

/* Stale folder property: look for the newest image in any DCIM/NNNNCANON
 * folder. */
static int imgview_fallback_newest(char* out, int size)
{
    struct card_info* card = get_shooting_card();
    const char* drive = (card && card->drive_letter && card->drive_letter[0])
                        ? card->drive_letter : "B";
    char root[32];

    snprintf(root, sizeof(root), "%s:/DCIM", drive);
    return imgview_scan_newest_canon(root, out, size);
}

/* ------------------------------------------------------------------------- */
/* session                                                                   */
/* ------------------------------------------------------------------------- */

static void imgview_show_current(const uint8_t* canvas, const char* path)
{
    /* Canon fills the descriptor table shortly after the mode switch. */
    for (int i = 0; i < 20; i++)
    {
        if (imgview_display_show(canvas))
            break;
        msleep(100);
    }

    imgview_set_status("%s", imgview_basename(path));
    imgview_status_line_repaint();
}

static void imgview_run_session(const char* path, int last_mode)
{
    uint8_t* canvas = 0;
    char dir[IMGVIEW_MAX_PATH];
    char current[IMGVIEW_MAX_PATH];
    int in_play = 0;
    int exit_session = 0;
    int exit_to_menu = 0;
    int from_menu = imgview_req_from;
    int play_decode = imgview_decode_in_play;
    int display_on = 0;

    imgview_busy_flag = 1;
    imgview_key_trace_head = 0;
    imgview_key_trace_tail = 0;
    imgview_phase = IMGVIEW_PHASE_QUEUED;
    imgview_set_status("preparing");
    imgview_logf("session start path=%s default=%d from=%d in_play=%d",
                 path ? path : "", last_mode, from_menu, play_decode);

    imgview_wait_menu_closed();

    if (imgview_shutdown)
        goto done;

    if (lv || is_movie_mode())
    {
        imgview_set_status("use photo mode");
        imgview_show_error_text("use photo mode");
        imgview_logf("refused: lv=%d movie=%d", lv, is_movie_mode());
        goto done;
    }

    if (PLAY_MODE)
    {
        imgview_leave_play();
        msleep(300);
    }

    if (last_mode)
    {
        int rc = (imgview_default_dir(dir, sizeof(dir)) == 0)
                 ? imgview_scan_newest(dir, current, sizeof(current))
                 : -1;

        if (rc < 0)
        {
            /* The folder property can be stale after a folder rollover. */
            rc = imgview_fallback_newest(current, sizeof(current));
            if (rc > 0)
            {
                imgview_dir_of(current, dir, sizeof(dir));
                imgview_logf("default folder missing; fallback %s", current);
            }
        }
        else if (rc == 0)
        {
            imgview_logf("default folder empty: %s", dir);
        }

        if (rc <= 0)
        {
            imgview_set_status("no images");
            imgview_show_error_text("no images");
            goto done;
        }
    }
    else
    {
        if (!path || !path[0])
        {
            imgview_set_status("no file");
            imgview_show_error_text("no file");
            goto done;
        }

        imgview_dir_of(path, dir, sizeof(dir));
        snprintf(current, sizeof(current), "%s", path);
    }

    imgview_logf("dir=%s current=%s", dir, current);

    canvas = malloc(IMGVIEW_CANVAS_BYTES);
    if (!canvas)
    {
        imgview_set_status("no frame memory");
        imgview_show_error_text("no frame memory");
        imgview_logf("canvas alloc failed");
        goto done;
    }

    imgview_logf("canvas bytes=%d", (int)IMGVIEW_CANVAS_BYTES);

    imgview_running = 1;
    imgview_keys_active = 1;
    imgview_key = 0;
    menu_redraw_blocked = 1;

    imgview_phase = IMGVIEW_PHASE_DECODING;
    int rc = imgview_decode_path(current, canvas, 0, imgview_fallback);
    if (imgview_rc_fatal(rc))
    {
        imgview_show_error(rc);
        goto done;
    }

    if (!imgview_enter_play())
    {
        imgview_set_status("cannot enter playback");
        imgview_show_error_text("cannot enter playback");
        imgview_logf("enter play failed");
        goto done;
    }

    in_play = 1;
    imgview_phase = IMGVIEW_PHASE_VIEWING;
    imgview_show_current(canvas, current);
    if (rc == 0)
        imgview_status_line_clear();
    imgview_logf("start current=%s rc=%d", current, rc);

    display_on = DISPLAY_IS_ON;

    while (!exit_session && !imgview_shutdown)
    {
        imgview_key_trace_drain();

        int key = imgview_key;

        if (!key)
        {
            if (!display_on && DISPLAY_IS_ON)
                imgview_show_current(canvas, current);
            display_on = DISPLAY_IS_ON;
            msleep(20);
            continue;
        }

        imgview_key = 0;
        imgview_logf("key param=%d action=%d", imgview_last_key, key);

        if (key == IMGVIEW_KEY_BACK)
        {
            exit_to_menu = 1;
            break;
        }

        if (key == BGMT_PLAY)
            break;

        int delta = 0;
        if (key == BGMT_PRESS_RIGHT)
            delta = 1;
        else if (key == BGMT_PRESS_LEFT)
            delta = -1;
        else
        {
            imgview_show_current(canvas, current);
            continue;
        }

        char next[IMGVIEW_MAX_PATH];
        int nrc = imgview_scan_adjacent(dir, current, delta, next,
                                        sizeof(next));
        if (nrc <= 0)
        {
            imgview_logf("no adjacent file dir=%s delta=%d rc=%d",
                         dir, delta, nrc);
            imgview_show_current(canvas, current);
            continue;
        }

        imgview_phase = IMGVIEW_PHASE_DECODING;

        int drc = -1;
        if (play_decode)
        {
            drc = imgview_decode_path(next, canvas,
                                      JPEG_ROM_DECODE_ALLOW_PLAY, 0);
            if (drc == 0)
            {
                snprintf(current, sizeof(current), "%s", next);
                imgview_phase = IMGVIEW_PHASE_VIEWING;
                imgview_show_current(canvas, current);
                imgview_status_line_clear();
                imgview_logf("in-play file %s", current);
                continue;
            }

            if (imgview_rc_fatal(drc))
            {
                imgview_show_error(drc);
                exit_session = 1;
                break;
            }

            imgview_logf("in-play decode refused rc=%d; using photo mode",
                         drc);
            if (drc == JPEG_ROM_DECODE_EUNSAFE ||
                drc == JPEG_ROM_DECODE_EBUSY ||
                drc == JPEG_ROM_DECODE_ENODRIVER ||
                drc == JPEG_ROM_DECODE_EMEM)
                play_decode = 0;
        }

        if (in_play)
        {
            imgview_leave_play();
            in_play = 0;
        }

        imgview_phase = IMGVIEW_PHASE_DECODING;
        imgview_set_status("decoding");
        drc = imgview_decode_path(next, canvas, 0, imgview_fallback);
        if (imgview_rc_fatal(drc))
        {
            imgview_show_error(drc);
            exit_session = 1;
            break;
        }

        if (!imgview_enter_play())
        {
            imgview_set_status("cannot enter playback");
            imgview_show_error_text("cannot enter playback");
            imgview_logf("enter play failed");
            exit_session = 1;
            break;
        }

        in_play = 1;
        snprintf(current, sizeof(current), "%s", next);
        imgview_phase = IMGVIEW_PHASE_VIEWING;
        imgview_show_current(canvas, current);
        if (drc == 0)
            imgview_status_line_clear();
        imgview_logf("photo file %s rc=%d", current, drc);
    }

done:
    imgview_keys_active = 0;
    if (in_play)
        imgview_leave_play();
    imgview_running = 0;
    imgview_phase = IMGVIEW_PHASE_IDLE;
    menu_redraw_blocked = 0;
    imgview_set_status("idle");
    statusbar_clear();
    if (!imgview_status_line_is_error())
        imgview_status_line_clear();

    if (canvas)
        free(canvas);

    imgview_logf("session end");
    imgview_busy_flag = 0;

    if (exit_to_menu && !imgview_shutdown)
    {
        imgview_logf("back to menu from=%d", from_menu);
        gui_open_menu();

        if (from_menu == IMGVIEW_FROM_FILEMAN)
        {
            for (int i = 0; i < 20 && !gui_menu_shown(); i++)
                msleep(50);
            /* Let menu_open() finish its Canon piggyback and first redraw. */
            msleep(300);
            menu_toggle_submenu();
            menu_set_dirty();
        }
    }

    imgview_req_from = IMGVIEW_FROM_NONE;
}

/* ------------------------------------------------------------------------- */
/* worker                                                                    */
/* ------------------------------------------------------------------------- */

static void imgview_worker_task(void* unused)
{
    (void)unused;

    imgview_worker_alive = 1;
    msleep(300);

    while (!imgview_shutdown)
    {
        if (!imgview_req)
        {
            msleep(100);
            continue;
        }

        imgview_req = 0;
        imgview_run_session(imgview_req_path, imgview_req_last);
    }

    imgview_worker_alive = 0;
}

void imgview_worker_start(void)
{
    if (imgview_worker_alive)
        return;

    struct task* t = task_create("ImgView", 0x1b, 0x4000,
                                 imgview_worker_task, 0);
    if (!t)
        imgview_logf("worker task_create failed");
}

void imgview_worker_stop(void)
{
    imgview_shutdown = 1;
    imgview_req = 0;
    imgview_keys_active = 0;

    for (int i = 0; i < 120 && imgview_worker_alive; i++)
        msleep(50);
}

/* ------------------------------------------------------------------------- */
/* requests                                                                  */
/* ------------------------------------------------------------------------- */

void imgview_start_path(const char* path)
{
    if (!path || !path[0])
        return;

    if (imgview_busy())
    {
        beep();
        return;
    }

    snprintf(imgview_req_path, sizeof(imgview_req_path), "%s", path);
    imgview_req_last = 0;
    imgview_req_from = IMGVIEW_FROM_FILEMAN;
    imgview_phase = IMGVIEW_PHASE_QUEUED;
    imgview_set_status("queued");
    imgview_req = 1;

    /* The handler runs in the menu task.  Close the menu now so decoding
     * starts with no menu open; the worker waits for the close to finish. */
    gui_stop_menu();
}

void imgview_request_last(void)
{
    if (imgview_busy())
    {
        beep();
        return;
    }

    imgview_req_path[0] = 0;
    imgview_req_last = 1;
    imgview_req_from = IMGVIEW_FROM_ML;
    imgview_phase = IMGVIEW_PHASE_QUEUED;
    imgview_set_status("queued");
    imgview_req = 1;

    gui_stop_menu();
}

/* ------------------------------------------------------------------------- */
/* key handler                                                               */
/* ------------------------------------------------------------------------- */

static int imgview_is_wb_key(int param)
{
    if (imgview_wb_key <= 0 || param < 0)
        return 0;

    /* Always accept the 450D WB raw code, including a config saved with an
     * earlier default. */
    if (param == 0x0e || param == 0x1000000e)
        return 1;

    if (imgview_wb_key == param)
        return 1;

    /* Accept the OLC form with and without the 0x10000000 flag. */
    if ((imgview_wb_key & 0x10000000) && param == (imgview_wb_key & 0xFFFF))
        return 1;
    if ((param & 0x10000000) && param == (imgview_wb_key | 0x10000000))
        return 1;

    return 0;
}

static unsigned int imgview_keypress_cbr(unsigned int ev)
{
    struct event* e = (struct event*)ev;

    if (!imgview_keys_active || !e)
        return 1;

    imgview_last_key = e->param;
    imgview_key_trace_push(e);

    /* WB leaves the viewer and restores the menu it was started from. */
    if (imgview_is_wb_key(e->param))
    {
        imgview_key = IMGVIEW_KEY_BACK;
        return 0;
    }

    switch (e->param)
    {
        case BGMT_PLAY:
        case BGMT_MENU:
            imgview_key = BGMT_PLAY;
            break;

        case BGMT_PRESS_LEFT:
        case BGMT_WHEEL_LEFT:
            imgview_key = BGMT_PRESS_LEFT;
            break;

        case BGMT_PRESS_RIGHT:
        case BGMT_WHEEL_RIGHT:
        case BGMT_PRESS_SET:
            imgview_key = BGMT_PRESS_RIGHT;
            break;

        default:
            break;
    }

    /* Consume every key while the viewer owns the screen. */
    return 0;
}

/* ------------------------------------------------------------------------- */
/* menu / module                                                             */
/* ------------------------------------------------------------------------- */

static unsigned int imgview_init(void)
{
    imgview_shutdown = 0;
    imgview_req = 0;
    imgview_busy_flag = 0;
    imgview_worker_alive = 0;
    imgview_keys_active = 0;
    imgview_running = 0;
    imgview_key = 0;
    imgview_last_key = 0;
    imgview_key_trace_head = 0;
    imgview_key_trace_tail = 0;
    imgview_req_from = IMGVIEW_FROM_NONE;
    imgview_phase = IMGVIEW_PHASE_IDLE;
    imgview_set_status("idle");

    imgview_menu_add();

#ifdef FEATURE_ROM_JPEG_DECODER
    imgview_fileman_register();
#endif

    imgview_worker_start();
    return 0;
}

static unsigned int imgview_deinit(void)
{
    imgview_worker_stop();

    if (PLAY_OR_QR_MODE)
    {
        exit_play_qr_mode();
        msleep(300);
    }

    menu_redraw_blocked = 0;
    statusbar_clear();
    imgview_status_line_clear();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(imgview_init)
    MODULE_DEINIT(imgview_deinit)
    MODULE_LONGNAME("Image Viewer")
MODULE_INFO_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_KEYPRESS_RAW, imgview_keypress_cbr, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(imgview_scale)
    MODULE_CONFIG(imgview_fallback)
    MODULE_CONFIG(imgview_max_kb)
    MODULE_CONFIG(imgview_log)
    MODULE_CONFIG(imgview_decode_in_play)
    MODULE_CONFIG(imgview_wb_key)
MODULE_CONFIGS_END()
