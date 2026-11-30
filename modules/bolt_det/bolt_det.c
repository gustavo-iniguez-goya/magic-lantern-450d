/**
 * bolt_det - module lifecycle, config and intervalometer poll task.
 */

#include <module.h>
#include "bolt_det.h"

CONFIG_INT("bolt.det.enabled",     bolt_det_enabled,     0);
CONFIG_INT("bolt.det.scan_auto",   bolt_det_scan_auto,   1);  /* auto + manual */
CONFIG_INT("bolt.det.scan_count",  bolt_det_scan_count,  20);
CONFIG_INT("bolt.det.folder",      bolt_det_folder_index, 0);  /* DCIM folder pickbox */
CONFIG_INT("bolt.det.sensitivity", bolt_det_sensitivity, 1);  /* 0/1/2/3 */
CONFIG_INT("bolt.det.action",      bolt_det_action,      0);  /* 0 copy, 1 move, 2 report */
CONFIG_INT("bolt.det.dest",        bolt_det_dest,        0);  /* 0 DCIM, 1 DCIM/LIGHTNING, 2 ML/LIGHTNING */
CONFIG_INT("bolt.det.save_raw",    bolt_det_save_raw,    1);
CONFIG_INT("bolt.det.log",         bolt_det_log,         0);
#ifdef FEATURE_ROM_JPEG_DECODER
#define BOLT_DEFAULT_SOURCE  BOLT_SOURCE_JPEG8
#define BOLT_DEFAULT_HW_JPEG 1
#else
#define BOLT_DEFAULT_SOURCE  BOLT_SOURCE_THUMB
#define BOLT_DEFAULT_HW_JPEG 0
#endif
CONFIG_INT("bolt.det.source",      bolt_det_source,      BOLT_DEFAULT_SOURCE);
CONFIG_INT("bolt.det.confirm",     bolt_det_confirm,     0);  /* 1/4-scale confirm */
CONFIG_INT("bolt.det.strong_skip", bolt_det_strong_skip, 1);  /* skip confirm on strong screening */
#ifdef FEATURE_ROM_JPEG_DECODER
CONFIG_INT("bolt.det.hw_jpeg",     bolt_det_hw_jpeg,     BOLT_DEFAULT_HW_JPEG);
CONFIG_INT("bolt.det.hw_max_kb",   bolt_det_hw_max_kb,   4096);
CONFIG_INT("bolt.det.hw_window",   bolt_det_hw_window,   12);  /* 9..32 native median window */
CONFIG_INT("bolt.det.rom_defaults_v1", bolt_rom_defaults_v1, 0);
#endif

bolt_job_t bolt_job;

volatile int bolt_poll_alive;
volatile int bolt_worker_alive;
volatile int bolt_worker_active;
volatile int bolt_shutdown;
volatile int bolt_cancel;
volatile int bolt_state = BOLT_STATE_IDLE;
volatile int bolt_progress_current;
volatile int bolt_progress_total;
volatile int bolt_found;
volatile int bolt_save_errors;

char bolt_status[64] = "idle";
char bolt_warning[64];
volatile int bolt_warn_level;

static volatile int bolt_armed;
static volatile int bolt_pending_arm;
static volatile int bolt_scan_request;
static volatile int bolt_folder_refresh_request;

/* ------------------------------------------------------------------------- */
/* small helpers                                                             */
/* ------------------------------------------------------------------------- */

const char* bolt_drive_letter(void)
{
    struct card_info* card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

void bolt_set_status(const char* fmt, ...)
{
    if (!fmt)
        return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(bolt_status, sizeof(bolt_status), fmt, ap);
    va_end(ap);
}

/* The scan normally runs with the ML menu closed, so the Status row is not
 * visible.  Publish the same progress on the bottom strip through
 * statusbar_message() (see PITFALLS 3A.1); it only copies the text and lets the
 * shoot task draw it, so this is safe from the worker. */
void bolt_progress_update(int current, int total)
{
    if (current < 0)
        current = 0;
    if (total < 0)
        total = 0;
    if (total > 0 && current > total)
        current = total;

    bolt_progress_current = current;
    bolt_progress_total = total;

    char msg[64];
    if (total > 0)
        snprintf(msg, sizeof(msg), "BoltDet: scanning %d/%d", current, total);
    else
        snprintf(msg, sizeof(msg), "BoltDet: scanning...");

    statusbar_message(msg, 0);
}

static void bolt_statusbar_finish(const char* text)
{
    char msg[64];

    if (text && text[0])
        snprintf(msg, sizeof(msg), "BoltDet: %s", text);
    else
        snprintf(msg, sizeof(msg), "BoltDet: finished");

    statusbar_message(msg, 5000);
}

void bolt_set_warning(int level, const char* fmt, ...)
{
    if (!fmt || level <= 0)
        return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(bolt_warning, sizeof(bolt_warning), fmt, ap);
    va_end(ap);
    bolt_warn_level = level;
}

void bolt_clear_warning(void)
{
    bolt_warning[0] = 0;
    bolt_warn_level = 0;
}

/* Compact per-run log on the card.  The menu status row, the bottom-strip
 * progress and this file are the only user-visible output from the worker;
 * NotifyBox() is intentionally not used from the background tasks. */
static volatile int bolt_log_busy;

static void bolt_log_v(int force, const char* fmt, va_list ap)
{
    if (!fmt || (!force && !bolt_det_log) ||
        gui_menu_shown() || bolt_log_busy)
        return;

    bolt_log_busy = 1;

    char line[240];

    int n = snprintf(line, sizeof(line), "[BOLTDET] ");
    if (n < 0 || n >= (int)sizeof(line))
    {
        bolt_log_busy = 0;
        return;
    }

    vsnprintf(line + n, sizeof(line) - n, fmt, ap);

    int len = strlen(line);
    if (len < (int)sizeof(line) - 2)
    {
        line[len++] = '\n';
        line[len] = 0;
    }

    char path[40];
    int p = snprintf(path, sizeof(path), "%s:/ML/LOGS/BOLT_DET.LOG",
                     bolt_drive_letter());
    if (p >= 0 && p < (int)sizeof(path))
    {
        FILE* f = FIO_CreateFileOrAppend(path);
        if (f)
        {
            FIO_WriteFile(f, line, len);
            FIO_CloseFile(f);
        }
    }

    bolt_log_busy = 0;
}

void bolt_logf(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    bolt_log_v(0, fmt, ap);
    va_end(ap);
}

/* Report mode needs a match list even when the per-frame Log setting is OFF. */
void bolt_reportf(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    bolt_log_v(1, fmt, ap);
    va_end(ap);
}

/* Card I/O while ML's menu is drawn can block a freshly created task on this
 * port.  Every FIO path waits here first. */
int bolt_wait_menu_closed(void)
{
    if (!gui_menu_shown() && !PLAY_MODE)
        return 1;

    /* Playback also reads/decodes JPEGs and can own Canon's image buffers.
     * Treat it like an open menu: no card I/O or full decode while active. */
    if (PLAY_MODE)
        bolt_set_status("paused: playback");
    else
        BOLT_TRACE("card I/O paused while ML menu is shown");

    while (gui_menu_shown() || PLAY_MODE)
    {
        if (bolt_shutdown || bolt_cancel)
            return 0;
        msleep(100);
    }

    BOLT_TRACE("menu/playback closed, resuming card I/O");
    return 1;
}

static int bolt_sleep(int ms)
{
    while (ms > 0)
    {
        if (bolt_shutdown)
            return 0;
        int step = ms > 100 ? 100 : ms;
        msleep(step);
        ms -= step;
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* worker                                                                    */
/* ------------------------------------------------------------------------- */

static void bolt_worker_task(void* unused);

static void bolt_start_worker(void)
{
    if (bolt_worker_active)
        return;

    bolt_worker_active = 1;
    bolt_worker_alive = 1;
    bolt_cancel = 0;
    bolt_found = 0;
    bolt_save_errors = 0;
    bolt_progress_current = 0;
    bolt_progress_total = bolt_job.count;

    struct task* t = task_create("BoltDet_Work", 0x1b, 0x4000,
                                 bolt_worker_task, 0);
    if (!t)
    {
        bolt_worker_active = 0;
        bolt_worker_alive = 0;
        bolt_state = BOLT_STATE_ERROR;
        bolt_set_status("cannot start scan");
        bolt_set_warning(MENU_WARN_ADVICE, "Cannot start the scan task.");
        bolt_statusbar_finish(bolt_status);
        BOLT_TRACE("worker task_create failed");
    }
}

static void bolt_worker_task(void* unused)
{
    (void)unused;

    bolt_worker_alive = 1;
    bolt_worker_active = 1;

    /* Let the task settle before touching the card, like tl_video does. */
    msleep(200);

    if (bolt_shutdown || bolt_cancel)
    {
        if (!bolt_shutdown)
        {
            bolt_state = BOLT_STATE_DONE;
            bolt_set_status("cancelled");
            bolt_statusbar_finish(bolt_status);
        }
        else
        {
            statusbar_clear();
        }
        bolt_worker_alive = 0;
        bolt_worker_active = 0;
        return;
    }

    bolt_state = BOLT_STATE_SCANNING;
    bolt_clear_warning();
    bolt_set_status("scanning...");
    bolt_progress_update(0, bolt_job.count);
    bolt_logf("scan start frames=%d manual=%d late=%d source=%s confirm=%d",
              bolt_job.count, bolt_job.manual, bolt_job.late_arm,
              bolt_det_source == BOLT_SOURCE_JPEG8 ? "jpeg8" : "thumb",
              bolt_det_confirm);

    int found = 0;
    int report_only = (bolt_det_action == BOLT_ACTION_REPORT);

    if (report_only)
        bolt_report_begin();

    if (!report_only && !bolt_output_begin())
    {
        const char* dir = bolt_output_current_dir();

        bolt_state = BOLT_STATE_ERROR;
        if (dir && dir[0])
        {
            bolt_set_status("cannot create %s", dir);
            bolt_set_warning(MENU_WARN_ADVICE,
                             "Cannot create %s on the card.", dir);
        }
        else
        {
            bolt_set_status("cannot create output folder");
            bolt_set_warning(MENU_WARN_ADVICE,
                             "Cannot create the output folder on the card.");
        }
        BOLT_TRACE("output begin failed");
    }
    else
    {
        found = bolt_detect_run(&bolt_job);

        if (!report_only)
            bolt_output_end();
        else
            bolt_report_end(found > 0 ? found : 0);

        if (found < 0)
        {
            bolt_state = BOLT_STATE_ERROR;
            bolt_set_status("scan failed");
            bolt_set_warning(MENU_WARN_ADVICE,
                             "Scan failed; check BOLT_DET.LOG.");
        }
        else if (bolt_cancel || bolt_shutdown)
        {
            bolt_state = BOLT_STATE_DONE;
            bolt_set_status("cancelled, found %d, %d errors",
                            found, bolt_save_errors);
        }
        else if (report_only)
        {
            bolt_state = BOLT_STATE_DONE;
            bolt_set_status("found %d (report)", found);
        }
        else if (bolt_save_errors > 0)
        {
            bolt_state = BOLT_STATE_DONE;
            bolt_set_status("found %d, %d save errors",
                            found, bolt_save_errors);
            bolt_set_warning(MENU_WARN_ADVICE,
                             "%d detected frame(s) could not be saved; "
                             "check BOLT_DET.LOG.", bolt_save_errors);
        }
        else
        {
            bolt_state = BOLT_STATE_DONE;
            bolt_set_status("found %d", found);
        }
    }

    bolt_found = found > 0 ? found : 0;

    if (report_only)
        bolt_reportf("report done found=%d", bolt_found);

    bolt_logf("scan done found=%d errors=%d state=%d",
              bolt_found, bolt_save_errors, bolt_state);

    if (bolt_shutdown)
        statusbar_clear();
    else
        bolt_statusbar_finish(bolt_status);

    bolt_worker_alive = 0;
    bolt_worker_active = 0;
}

/* ------------------------------------------------------------------------- */
/* poll task / intervalometer state machine                                  */
/* ------------------------------------------------------------------------- */

static void bolt_arm_now(int enabled)
{
    bolt_job.count = 0;
    bolt_job.manual = 0;
    bolt_job.truncated = 0;
    bolt_job.late_arm = (get_interval_count() > 0);

    bolt_arm_baseline(&bolt_job);

    bolt_armed = 1;
    bolt_pending_arm = 0;
    bolt_cancel = 0;
    bolt_state = BOLT_STATE_ARMED;
    bolt_clear_warning();
    bolt_set_status("waiting for stop");

    BOLT_TRACE("armed enabled=%d late=%d folders=%d",
              enabled, bolt_job.late_arm, bolt_job.baseline_count);
}

/* Directory list refresh for the DCIM folder pickbox.  Card I/O only from the
 * poll task, and only while the card is idle. */
static int bolt_try_refresh_folders(void)
{
    if (bolt_shutdown || bolt_worker_active || RECORDING ||
        is_intervalometer_running() || gui_menu_shown() || PLAY_MODE)
        return 0;

    int n = bolt_refresh_dcim_dirs();
    if (n >= 0)
        BOLT_TRACE("folder list refreshed: %d", n);
    return 1;
}

static void bolt_poll_task(void* unused)
{
    (void)unused;

    /* Deliberately start with "not running" so a module loaded while the
     * intervalometer is already firing records a late baseline on the first
     * pass instead of skipping the whole sequence. */
    int prev_running = 0;
    int prev_enabled = bolt_det_enabled;
    int prev_ui = 0;
    int prev_worker = 0;
    int led_on = 0;
    uint32_t led_next = 0;

    msleep(3000);

    /* Populate the DCIM folder pickbox before the first menu visit. */
    bolt_try_refresh_folders();
    prev_ui = gui_menu_shown() || PLAY_MODE;
    prev_worker = bolt_worker_active;

    while (!bolt_shutdown)
    {
        int running = is_intervalometer_running();
        int enabled = bolt_det_enabled;
        int ui_active = gui_menu_shown() || PLAY_MODE;
        uint32_t now = get_ms_clock_value();

        /* Blink the blue LED while the worker is scanning.  The poll task
         * owns the LED so the worker never blocks on it. */
        if (bolt_worker_active)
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

        if (prev_enabled && !enabled)
        {
            bolt_cancel = 1;
            bolt_pending_arm = 0;
            bolt_armed = 0;
            bolt_clear_warning();
            bolt_set_status("disabled");
            if (bolt_state != BOLT_STATE_SCANNING)
                bolt_state = BOLT_STATE_IDLE;
            BOLT_TRACE("disabled: cancel requested");
        }
        prev_enabled = enabled;

        if (running && !prev_running)
        {
            if (!enabled)
            {
                bolt_armed = 0;
            }
            else if (!bolt_det_scan_auto)
            {
                bolt_armed = 0;
                bolt_set_status("manual scan mode");
                BOLT_TRACE("rising edge: auto scan disabled");
            }
            else if (bolt_worker_active)
            {
                bolt_armed = 0;
                bolt_set_status("busy: sequence skipped");
                BOLT_TRACE("busy with previous scan; sequence skipped");
            }
            else if (gui_menu_shown() || PLAY_MODE)
            {
                /* "Leave menu" starts the intervalometer while ML's menu is
                 * still drawn.  Capture the baseline after it closes. */
                bolt_pending_arm = 1;
                bolt_set_status("waiting for menu/playback close");
                bolt_state = BOLT_STATE_ARMED;
                BOLT_TRACE("deferring baseline until menu/playback closes");
            }
            else
            {
                bolt_arm_now(enabled);
            }
        }

        if (bolt_pending_arm && !gui_menu_shown() && !PLAY_MODE)
        {
            if (enabled && bolt_det_scan_auto)
                bolt_arm_now(enabled);
            else
                bolt_pending_arm = 0;
        }

        if (!running && prev_running)
        {
            bolt_pending_arm = 0;

            if (bolt_armed && enabled && bolt_det_scan_auto &&
                !bolt_worker_active)
            {
                bolt_armed = 0;

                /* Give Canon's write queue time to publish the last JPEG and
                 * wait until the folder stops changing.  The waits are
                 * interruptible so deinit does not hang. */
                if (!bolt_sleep(2500))
                    break;

                bolt_wait_sequence_settled();

                if (is_intervalometer_running() && bolt_det_enabled)
                {
                    bolt_set_status("restarted: waiting for stop");
                    BOLT_TRACE("restarted during settle; re-arming next pass");
                }

                if (bolt_det_enabled && !bolt_shutdown &&
                    !is_intervalometer_running())
                {
                    statusbar_message("BoltDet: scanning card...", 0);

                    int n = bolt_build_auto_queue(&bolt_job);
                    if (n > 0)
                    {
                        bolt_job.manual = 0;
                        bolt_set_status("scanning %d frames", n);
                        bolt_start_worker();
                    }
                    else if (n == 0)
                    {
                        bolt_state = BOLT_STATE_DONE;
                        bolt_set_status("no new stills");
                        bolt_set_warning(MENU_WARN_ADVICE,
                                         "No new JPG/CR2 stills found.");
                        bolt_statusbar_finish(bolt_status);
                        BOLT_TRACE("falling edge: no new stills");
                    }
                    else
                    {
                        bolt_state = BOLT_STATE_ERROR;
                        bolt_set_status("cannot read DCIM");
                        bolt_set_warning(MENU_WARN_ADVICE,
                                         "Cannot read B:/DCIM.");
                        bolt_statusbar_finish(bolt_status);
                    }
                }
            }

            bolt_armed = 0;
            BOLT_TRACE("intervalometer falling edge enabled=%d active=%d",
                       enabled, bolt_worker_active);
        }

        /* Refresh the pickbox before a queued manual scan resolves its
         * folder.  Card I/O happens only here, in the poll task, and only
         * while the card is idle. */
        int want_refresh = 0;
        int explicit_refresh = 0;

        if (bolt_folder_refresh_request)
        {
            if (RECORDING)
            {
                bolt_set_status("refresh queued: recording");
            }
            else if (!running && !ui_active && !bolt_worker_active)
            {
                bolt_folder_refresh_request = 0;
                want_refresh = 1;
                explicit_refresh = 1;
            }
            else if (running)
            {
                bolt_set_status("refresh queued: stop intervalometer");
            }
            else if (ui_active)
            {
                bolt_set_status("refresh queued: close menu");
            }
            else
            {
                bolt_set_status("refresh queued: busy");
            }
        }

        if (!want_refresh && !running && !ui_active && !bolt_worker_active &&
            !RECORDING &&
            ((prev_ui && !ui_active) || (prev_worker && !bolt_worker_active)))
            want_refresh = 1;

        if (want_refresh)
        {
            int n = bolt_refresh_dcim_dirs();
            if (explicit_refresh)
            {
                if (n >= 0)
                {
                    bolt_set_status("folders: %d", n);
                }
                else
                {
                    bolt_set_status("cannot read DCIM");
                    bolt_set_warning(MENU_WARN_ADVICE,
                                     "Cannot read B:/DCIM.");
                    bolt_statusbar_finish(bolt_status);
                }
            }
        }

        if (bolt_scan_request)
        {
            if (running)
            {
                bolt_scan_request = 0;
                bolt_set_status("intervalometer running");
                bolt_set_warning(MENU_WARN_ADVICE,
                                 "Stop the intervalometer before scanning.");
            }
            else if (gui_menu_shown() || PLAY_MODE)
            {
                /* Keep the request pending; do not touch the card while the
                 * menu or Canon playback is active. */
                bolt_set_status("scan queued: close menu/playback");
            }
            else if (bolt_worker_active)
            {
                bolt_scan_request = 0;
                bolt_set_status("busy: scan skipped");
                bolt_set_warning(MENU_WARN_ADVICE,
                                 "A scan is already running.");
            }
            else
            {
                bolt_scan_request = 0;

                int count = bolt_det_scan_count;
                if (count < 1)
                    count = 1;
                if (count > BOLT_SCAN_COUNT_MAX)
                    count = BOLT_SCAN_COUNT_MAX;

                statusbar_message("BoltDet: scanning card...", 0);

                int n = bolt_build_manual_queue(&bolt_job, count);
                if (n > 0)
                {
                    bolt_job.manual = 1;
                    bolt_clear_warning();
                    bolt_set_status("scanning %d frames", n);
                    bolt_start_worker();
                }
                else if (n == 0)
                {
                    bolt_state = BOLT_STATE_DONE;
                    bolt_set_status("no stills found");
                    bolt_set_warning(MENU_WARN_ADVICE,
                                     "No JPG/CR2 stills found in the selected "
                                     "DCIM folder.");
                    bolt_statusbar_finish(bolt_status);
                }
                else
                {
                    bolt_state = BOLT_STATE_ERROR;
                    bolt_set_status("cannot read DCIM");
                    bolt_set_warning(MENU_WARN_ADVICE,
                                     "Cannot read B:/DCIM.");
                    bolt_statusbar_finish(bolt_status);
                }
            }
        }

        prev_running = running;
        prev_ui = ui_active;
        prev_worker = bolt_worker_active;
        msleep(50);
    }

    info_led_off();
    bolt_poll_alive = 0;
}

/* ------------------------------------------------------------------------- */
/* module init / deinit                                                      */
/* ------------------------------------------------------------------------- */

static unsigned int bolt_det_init(void)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    if (!bolt_rom_defaults_v1)
    {
        bolt_det_hw_jpeg = 1;
        bolt_det_source = BOLT_SOURCE_JPEG8;
        bolt_rom_defaults_v1 = 1;
    }
#endif
    bolt_det_menu_add();

    /* Keep init light: no card I/O here.  The poll task sleeps for three
     * seconds before it looks at the intervalometer. */
    bolt_shutdown = 0;
    bolt_cancel = 0;
    bolt_poll_alive = 1;

    struct task* t = task_create("BoltDet_Poll", 0x1a, 0x4000,
                                 bolt_poll_task, 0);
    if (!t)
    {
        bolt_poll_alive = 0;
        BOLT_TRACE("poll task_create failed");
    }

    return 0;
}

static unsigned int bolt_det_deinit(void)
{
    bolt_shutdown = 1;
    bolt_cancel = 1;

    /* Workers check the flags between FIO chunks; give an in-flight copy a
     * chance to finish or fail cleanly before the module image is unloaded. */
    for (int i = 0; i < 200 && (bolt_poll_alive || bolt_worker_alive); i++)
        msleep(50);

    if (bolt_poll_alive || bolt_worker_alive)
        BOLT_TRACE("deinit: tasks still running (poll=%d worker=%d)",
                   bolt_poll_alive, bolt_worker_alive);

    statusbar_clear();
    info_led_off();
    return 0;
}

void bolt_request_scan(void)
{
    if (bolt_worker_active)
    {
        bolt_set_status("busy: scan skipped");
        bolt_set_warning(MENU_WARN_ADVICE, "A scan is already running.");
        return;
    }

    if (is_intervalometer_running())
    {
        bolt_set_status("intervalometer running");
        bolt_set_warning(MENU_WARN_ADVICE,
                         "Stop the intervalometer before scanning.");
        return;
    }

    bolt_clear_warning();
    bolt_scan_request = 1;
    bolt_set_status("scan queued");
}

void bolt_request_folder_refresh(void)
{
    if (is_intervalometer_running())
    {
        bolt_set_status("refresh queued: stop intervalometer");
        bolt_set_warning(MENU_WARN_ADVICE,
                         "Stop the intervalometer before refreshing the list.");
        return;
    }

    bolt_clear_warning();
    bolt_folder_refresh_request = 1;
    bolt_set_status("refresh queued: close menu");
}

MODULE_INFO_START()
    MODULE_INIT(bolt_det_init)
    MODULE_DEINIT(bolt_det_deinit)
    MODULE_LONGNAME("Lightning stills (bolt detector)")
MODULE_INFO_END()

MODULE_CBRS_START()
    /* Polled from bolt_poll_task; CBR_SHOOT_TASK does not fire on this port. */
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(bolt_det_enabled)
    MODULE_CONFIG(bolt_det_scan_auto)
    MODULE_CONFIG(bolt_det_scan_count)
    MODULE_CONFIG(bolt_det_folder_index)
    MODULE_CONFIG(bolt_det_sensitivity)
    MODULE_CONFIG(bolt_det_action)
    MODULE_CONFIG(bolt_det_dest)
    MODULE_CONFIG(bolt_det_save_raw)
    MODULE_CONFIG(bolt_det_log)
    MODULE_CONFIG(bolt_det_source)
    MODULE_CONFIG(bolt_det_confirm)
    MODULE_CONFIG(bolt_det_strong_skip)
#ifdef FEATURE_ROM_JPEG_DECODER
    MODULE_CONFIG(bolt_det_hw_jpeg)
    MODULE_CONFIG(bolt_det_hw_max_kb)
    MODULE_CONFIG(bolt_det_hw_window)
#endif
MODULE_CONFIGS_END()
