/**
 * cine - module lifecycle, configs and worker task.
 */

#include <module.h>
#include "cine.h"

CONFIG_INT("cine.pos", cine_pos, CINE_POS_BOTTOM);
CONFIG_INT("cine.size", cine_size, CINE_SIZE_HALF);
CONFIG_INT("cine.feather", cine_feather_index, 2);   /* 16 px */
CONFIG_INT("cine.frames", cine_frames_index, 2);     /* 32 */
CONFIG_INT("cine.fps", cine_fps_index, 2);           /* 12 */
CONFIG_INT("cine.folder", cine_folder_index, 0);
CONFIG_INT("cine.avi", cine_avi_index, 0);
CONFIG_INT("cine.source", cine_source, CINE_SOURCE_FOLDER);
CONFIG_INT("cine.tween", cine_tween_count, 0);
CONFIG_INT("cine.start", cine_start_frame, 0);
CONFIG_INT("cine.background", cine_background_frame, 0);
CONFIG_INT("cine.length", cine_length_index, 0);
CONFIG_INT("cine.log", cine_log_enabled, 0);
#ifdef FEATURE_ROM_JPEG_DECODER
#define CINE_HW_JPEG_DEFAULT 1
CONFIG_INT("cine.hw_jpeg", cine_hw_jpeg, CINE_HW_JPEG_DEFAULT);
CONFIG_INT("cine.hw_scale", cine_hw_scale, 0);
CONFIG_INT("cine.hw_max_kb", cine_hw_max_kb, 4096);
CONFIG_INT("cine.rom_defaults_v1", cine_rom_defaults_v1, 0);
#endif

volatile int cine_busy;
volatile int cine_task_alive;
volatile int cine_shutdown;
volatile int cine_cancel;
volatile int cine_state = CINE_STATE_IDLE;
volatile int cine_progress_current;
volatile int cine_progress_total;
volatile int cine_encoder_stuck;

char cine_status[64] = "idle";

static volatile int cine_log_busy;
static volatile int cine_poll_alive;
static volatile int cine_hold_status;

int cine_fps_value(int index)
{
    static const int rates[] = { 8, 10, 12, 15, 24, 25, 30 };
    int n = (int)(sizeof(rates) / sizeof(rates[0]));

    if (index < 0 || index >= n)
        return 12;

    return rates[index];
}

int cine_frames_value(int index)
{
    static const int counts[] = { 16, 24, 32, 48, 64, 0 };
    int n = (int)(sizeof(counts) / sizeof(counts[0]));

    if (index < 0 || index >= n)
        return 32;

    return counts[index];
}

int cine_feather_pixels(int index)
{
    static const int px[] = { 0, 8, 16, 32 };
    int n = (int)(sizeof(px) / sizeof(px[0]));

    if (index < 0 || index >= n)
        return 16;

    return px[index];
}

int cine_length_seconds(int index)
{
    static const int sec[] = { 1, 2, 3, 5, 0 };
    int n = (int)(sizeof(sec) / sizeof(sec[0]));

    if (index < 0 || index >= n)
        return 1;

    return sec[index];
}

void cine_status_hold(int hold)
{
    cine_hold_status = hold ? 1 : 0;
}

const char* cine_drive_letter(void)
{
    struct card_info* card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

void cine_set_status(const char* fmt, ...)
{
    char body[56];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    snprintf(cine_status, sizeof(cine_status), "Cinemagraph: %s", body);

    /* The menu is normally closed while the worker runs.  Publish the same
     * text on the 450D bottom strip so progress and errors stay visible. */
    if (cine_status[0])
        statusbar_message(cine_status, 10000);
}

/* Compact card log.  Do not touch the card while the ML menu is open. */
void cine_logf(const char* fmt, ...)
{
    if (!cine_log_enabled || gui_menu_shown() || cine_log_busy)
        return;

    cine_log_busy = 1;

    char line[240];
    va_list ap;

    int n = snprintf(line, sizeof(line), "[CINE] ");
    if (n < 0 || n >= (int)sizeof(line))
    {
        cine_log_busy = 0;
        return;
    }

    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);

    int len = strlen(line);
    if (len < (int)sizeof(line) - 2)
    {
        line[len++] = '\n';
        line[len] = 0;
    }

    char path[40];
    if (snprintf(path, sizeof(path), "%s:/ML/LOGS/CINE.LOG",
                 cine_drive_letter()) < (int)sizeof(path))
    {
        FILE* f = FIO_CreateFileOrAppend(path);
        if (f)
        {
            FIO_WriteFile(f, line, len);
            FIO_CloseFile(f);
        }
    }

    cine_log_busy = 0;
}

void cine_log_reset(void)
{
    if (!cine_log_enabled || gui_menu_shown())
        return;

    /* Append, do not delete: scan diagnostics before a build are useful. */
    cine_logf("===== cinemagraph run =====");
}

int cine_wait_menu_closed(void)
{
    if (!gui_menu_shown())
        return 1;

    CINE_TRACE("card I/O paused while ML menu is shown");

    while (gui_menu_shown())
    {
        if (cine_shutdown)
            return 0;
        msleep(100);
    }

    CINE_TRACE("ML menu closed, resuming");
    return 1;
}

static void cine_poll_task(void* unused)
{
    (void)unused;

    int led_on = 0;
    uint32_t led_next = 0;
    uint32_t status_next = 0;

    msleep(1000);

    while (!cine_shutdown)
    {
        uint32_t now = get_ms_clock_value();

        /* Blink the blue info LED while scanning or building.  The poll task
         * owns the LED so the worker never blocks on it. */
        if (cine_busy || cine_hold_status)
        {
            if ((int32_t)(now - led_next) >= 0)
            {
                led_on = !led_on;
                if (led_on)
                    info_led_on();
                else
                    info_led_off();
                led_next = now + 500;
            }
        }
        else if (led_on)
        {
            info_led_off();
            led_on = 0;
        }

        /* Republish the current status while a task is active.  The bottom
         * strip is redrawn continuously; keeping the transient buffer fresh
         * prevents it from being erased between phase messages. */
        if (cine_hold_status)
        {
            if ((int32_t)(now - status_next) >= 0)
            {
                statusbar_message(cine_status, 0);
                status_next = now + 250;
            }
        }

        msleep(100);
    }

    info_led_off();
    cine_poll_alive = 0;
}

static void cine_scan_task(void* unused)
{
    (void)unused;

    msleep(300);

    if (!cine_shutdown)
    {
        if (!cine_wait_menu_closed())
        {
            /* shutdown */
        }
        else
        {
            cine_log_reset();
            cine_set_status("scanning...");
            cine_logf("scan start");

            int n = cine_scan_folders(cine_folders, CINE_MAX_FOLDERS);
            cine_status_hold(0);
            if (n < 0)
            {
                cine_folder_count = 0;
                cine_set_status("cannot open DCIM");
                CINE_TRACE("folder scan: cannot open DCIM");
                cine_logf("scan: cannot open DCIM");
            }
            else
            {
                if (n > CINE_MAX_FOLDERS)
                    n = CINE_MAX_FOLDERS;
                cine_folder_count = n;

                if (n > 0)
                {
                    if (cine_folder_index < 0 || cine_folder_index >= n)
                        cine_folder_index = 0;
                    cine_set_status("folders: %d", n);
                    CINE_TRACE("folder scan found=%d first=%s",
                               n, cine_folders[0].path);
                    cine_logf("scan found=%d first=%s",
                              n, cine_folders[0].path);
                }
                else
                {
                    cine_set_status("no JPEG folders");
                    CINE_TRACE("folder scan found=0");
                    cine_logf("scan found=0");
                }
            }

            int na = cine_scan_avi_files(cine_avi_files,
                                         CINE_MAX_AVI_FILES);
            if (na < 0)
                na = 0;
            if (na > CINE_MAX_AVI_FILES)
                na = CINE_MAX_AVI_FILES;
            cine_avi_file_count = na;
            if (na > 0)
            {
                if (cine_avi_index < 0 || cine_avi_index >= na)
                    cine_avi_index = 0;
            }
            else
            {
                cine_avi_index = 0;
            }
            CINE_TRACE("AVI scan found=%d", na);
            cine_logf("AVI scan found=%d", na);

            if (cine_folder_count > 0 || na > 0)
                cine_set_status("folders %d, avi %d",
                                cine_folder_count, na);
        }
    }

    cine_busy = 0;
    cine_task_alive = 0;
    cine_hold_status = 0;
}

static void cine_work_task(void* unused)
{
    (void)unused;

    /* Let the task settle before touching the card. */
    msleep(200);

    if (!cine_shutdown && cine_wait_menu_closed())
        cine_run_job();

    cine_hold_status = 0;
    cine_busy = 0;
    cine_task_alive = 0;
}

void cine_start_scan(void)
{
    if (cine_busy)
    {
        cine_set_status("busy");
        return;
    }

    cine_busy = 1;
    cine_task_alive = 1;
    cine_state = CINE_STATE_IDLE;
    cine_progress_current = 0;
    cine_progress_total = 0;
    cine_hold_status = 1;
    cine_set_status("scan queued: close menu");

    struct task* t = task_create("Cine_Scan", 0x1b, 0x2000,
                                 cine_scan_task, 0);
    if (!t)
    {
        cine_busy = 0;
        cine_task_alive = 0;
        cine_hold_status = 0;
        cine_set_status("cannot start scan");
        CINE_TRACE("scan task_create failed");
    }
}

void cine_start_work(void)
{
    if (cine_busy)
    {
        cine_set_status("busy");
        return;
    }

    if (cine_encoder_stuck)
    {
        cine_set_status("encoder timeout: reboot");
        return;
    }

    if (cine_source == CINE_SOURCE_AVI)
    {
        int ai = cine_avi_index;
        if (ai < 0 || ai >= cine_avi_file_count)
        {
            cine_set_status("no AVI selected");
            return;
        }
    }
    else
    {
        int idx = cine_folder_index;
        if (idx < 0 || idx >= cine_folder_count)
        {
            cine_set_status("no folder selected");
            return;
        }
    }

    cine_busy = 1;
    cine_task_alive = 1;
    cine_cancel = 0;
    cine_progress_current = 0;
    cine_progress_total = 0;
    cine_state = CINE_STATE_RUNNING;
    cine_hold_status = 1;
    cine_set_status("queued: close menu");

    struct task* t = task_create("Cine_Work", 0x1b, 0x4000,
                                 cine_work_task, 0);
    if (!t)
    {
        cine_busy = 0;
        cine_task_alive = 0;
        cine_hold_status = 0;
        cine_state = CINE_STATE_ERROR;
        cine_set_status("cannot start converter");
        CINE_TRACE("work task_create failed");
    }
}

static unsigned int cine_init(void)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    if (!cine_rom_defaults_v1)
    {
        cine_hw_jpeg = 1;
        cine_rom_defaults_v1 = 1;
    }
#endif
    cine_menu_add();

    /* Keep init light: no card I/O and no allocations.  The poll task only
     * blinks the LED and republishes the status string. */
    cine_shutdown = 0;
    cine_cancel = 0;
    cine_poll_alive = 1;

    struct task* t = task_create("Cine_Poll", 0x1a, 0x4000,
                                 cine_poll_task, 0);
    if (!t)
    {
        cine_poll_alive = 0;
        CINE_TRACE("poll task_create failed");
    }

    return 0;
}

static unsigned int cine_deinit(void)
{
    cine_shutdown = 1;
    cine_cancel = 1;
    cine_hold_status = 0;

    for (int i = 0; i < 400 && (cine_task_alive || cine_poll_alive); i++)
        msleep(50);

    if (cine_task_alive || cine_poll_alive)
        CINE_TRACE("deinit: tasks still running");

    info_led_off();
    statusbar_clear();

    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(cine_init)
    MODULE_DEINIT(cine_deinit)
    MODULE_LONGNAME("Cinemagraph")
MODULE_INFO_END()

MODULE_CBRS_START()
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(cine_pos)
    MODULE_CONFIG(cine_size)
    MODULE_CONFIG(cine_feather_index)
    MODULE_CONFIG(cine_frames_index)
    MODULE_CONFIG(cine_fps_index)
    MODULE_CONFIG(cine_folder_index)
    MODULE_CONFIG(cine_avi_index)
    MODULE_CONFIG(cine_source)
    MODULE_CONFIG(cine_tween_count)
    MODULE_CONFIG(cine_start_frame)
    MODULE_CONFIG(cine_background_frame)
    MODULE_CONFIG(cine_length_index)
    MODULE_CONFIG(cine_log_enabled)
#ifdef FEATURE_ROM_JPEG_DECODER
    MODULE_CONFIG(cine_hw_jpeg)
    MODULE_CONFIG(cine_hw_scale)
    MODULE_CONFIG(cine_hw_max_kb)
#endif
MODULE_CONFIGS_END()
