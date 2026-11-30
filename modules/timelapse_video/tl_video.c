/**
 * Timelapse video - module lifecycle, config and intervalometer poll task.
 */

#include <module.h>
#include "tl_video.h"

CONFIG_INT("tl.video.enabled", tl_video_enabled, 0);
CONFIG_INT("tl.video.mode", tl_video_mode, TL_MODE_AFTER);
CONFIG_INT("tl.video.output_dir", tl_video_output_dir, 0);   /* same as stills */
CONFIG_INT("tl.video.split_mb", tl_video_split_mb, TL_SAFE_LIMIT_MB);
CONFIG_INT("tl.video.fps", tl_video_fps_index, 0);           /* index, see tl_video_get_fps */
CONFIG_INT("tl.video.delete_stills", tl_video_delete_stills, TL_DELETE_OFF);
CONFIG_INT("tl.video.log", tl_video_log_enabled, 0);
CONFIG_INT("tl.video.jpeg_size", tl_video_jpeg_size, 0);   /* 0 native, 1 L, 2 M, 3 S */
CONFIG_INT("tl.video.source", tl_video_source, 0);         /* 0 interval, 1 folder */
CONFIG_INT("tl.video.folder", tl_video_folder_index, 0);

tl_folder_info_t tl_folders[TL_MAX_DCIM_FOLDERS];
volatile int tl_folder_count;
volatile int tl_folder_scan_request;
volatile int tl_manual_request;

/* shared state */
tl_job_t tl_job;

volatile int tl_poll_alive;
volatile int tl_worker_alive;
volatile int tl_worker_active;
volatile int tl_shutdown;
volatile int tl_cancel;

static volatile int tl_armed;
static tl_job_t tl_armed_job;
static volatile int tl_pending_arm;
static int tl_pending_baseline;
volatile int tl_interval_count_max;

/* JPEG size control: save the user's quality, apply the chosen size while
 * idle, and restore the saved values when the sequence stops. */
static int tl_quality_saved;
static int tl_quality_saved_ok[3];
static uint32_t tl_quality_val[3];
static size_t tl_quality_len[3];
static int tl_quality_applied;       /* camera currently has the chosen size */
static int tl_quality_hold = 1;      /* restored; wait for a start intent */
static int tl_quality_restore_pending;
static const char *tl_quality_restore_why;
static uint32_t tl_apply_last_try;

volatile int tl_state = TL_STATE_IDLE;
volatile int tl_progress_current;
volatile int tl_progress_total;
volatile int tl_frames_total;

volatile int tl_dims_mismatch;
volatile int tl_output_fallback;

char tl_status[64] = "idle";

volatile int tl_direct_completed;
volatile int tl_direct_needs_post;

unsigned char* tl_copy_buf;
uint32_t tl_last_frame_w;
uint32_t tl_last_frame_h;
int tl_dims_checked;

/* ------------------------------------------------------------------------- */
/* JPEG size save / apply / restore                                          */
/* ------------------------------------------------------------------------- */

static void tl_quality_log(const char *tag)
{
    for (int i = 0; i < 3; i++)
    {
        uint32_t v = 0;
        size_t len = 0;

        if (lens_get_quality_prop_450d(i, &v, &len))
            TL_EVENT("%s quality[%d] raw=0x%08x len=%d", tag, i, (unsigned)v, (int)len);
        else
            TL_EVENT("%s quality[%d] read failed", tag, i);
    }
}

static void tl_quality_save(void)
{
    if (tl_quality_saved)
        return;

    for (int i = 0; i < 3; i++)
    {
        tl_quality_saved_ok[i] = lens_get_quality_prop_450d(
            i, &tl_quality_val[i], &tl_quality_len[i]);
    }

    tl_quality_saved = 1;
    tl_quality_log("saved");
}

static int tl_quality_apply(int choice)
{
    if (choice <= 0)
        return 1;

    tl_quality_save();

    int ok = lens_set_jpeg_size_450d(choice - 1);
    tl_quality_applied = ok;
    TL_EVENT("jpeg size choice=%d apply ok=%d", choice, ok);
    tl_quality_log(ok ? "applied" : "apply failed");

    return ok;
}

static void tl_quality_restore(const char *why)
{
    if (!tl_quality_saved)
        return;

    /* Do not fight Canon while it is still finishing a frame. */
    if (lens_info.job_state != 0)
    {
        tl_quality_restore_pending = 1;
        tl_quality_restore_why = why;
        return;
    }

    for (int i = 0; i < 3; i++)
    {
        if (!tl_quality_saved_ok[i])
            continue;

        int ok = lens_set_quality_prop_450d(i, tl_quality_val[i]);
        TL_EVENT("quality[%d] restore raw=0x%08x ok=%d",
                 i, (unsigned)tl_quality_val[i], ok);
    }

    tl_quality_saved = 0;
    tl_quality_applied = 0;
    tl_quality_hold = 1;
    tl_quality_restore_pending = 0;
    TL_EVENT("jpeg size restored (%s)", why);
    tl_quality_log("restored");
}

static void tl_quality_poll(void)
{
    if (tl_quality_restore_pending && tl_quality_saved &&
        lens_info.job_state == 0)
    {
        tl_quality_restore(tl_quality_restore_why ? tl_quality_restore_why
                                                   : "deferred");
    }

    if (!tl_video_enabled || tl_video_jpeg_size <= 0)
    {
        tl_quality_hold = 1;
        return;
    }

    /* Never touch the camera quality while the intervalometer is disabled:
     * the user may still be choosing the Canon setting that we must restore. */
    if (!is_intervalometer_enabled())
    {
        tl_quality_hold = 1;
        return;
    }

    /* After a restore, wait for a start intent that happens before the
     * intervalometer trigger: half-shutter, or opening the menu while the
     * intervalometer is enabled.  This gives Canon time to commit. */
    if (tl_quality_hold &&
        (get_halfshutter_pressed() || gui_menu_shown()))
    {
        tl_quality_hold = 0;
    }

    if (tl_quality_hold || tl_quality_applied)
        return;

    if (is_intervalometer_running() || tl_worker_active || RECORDING)
        return;

    if (lens_info.job_state != 0)
        return;

    uint32_t now = get_ms_clock_value();
    if ((int32_t)(now - tl_apply_last_try) < 1000)
        return;
    tl_apply_last_try = now;

    tl_quality_apply(tl_video_jpeg_size);
}

static void tl_start_worker(const tl_job_t* job)
{
    if (!job || tl_worker_active)
        return;

    tl_job = *job;
    tl_worker_active = 1;
    tl_worker_alive = 1;
    tl_cancel = 0;

    struct task* t = task_create("TL_Video_Work", 0x1b, 0x4000,
                                 tl_worker_task, 0);
    if (!t)
    {
        tl_worker_active = 0;
        tl_worker_alive = 0;
        tl_set_status("cannot start converter");
        tl_state = TL_STATE_ERROR;
        TL_TRACE("task_create failed");
    }
}

/* ------------------------------------------------------------------------- */
/* poll task / intervalometer state machine                                  */
/* ------------------------------------------------------------------------- */

static void tl_arm_now(int baseline)
{
    tl_interval_count_max = get_interval_count();
    tl_log_reset();

    if (tl_quality_applied)
    {
        TL_EVENT("jpeg size pre-applied before run (choice=%d)",
                 tl_video_jpeg_size);
        tl_quality_log("pre-run");
    }
    else if (tl_video_jpeg_size > 0 && tl_video_enabled)
    {
        TL_EVENT("jpeg size NOT pre-applied before run (choice=%d)",
                 tl_video_jpeg_size);
    }

    if (tl_quality_saved)
    {
        for (int i = 0; i < 3; i++)
            TL_EVENT("restore target quality[%d] raw=0x%08x",
                     i, (unsigned)tl_quality_val[i]);
    }

    tl_snapshot_job(&tl_armed_job, tl_video_mode, baseline, baseline);
    tl_armed_job.late_arm |= (get_interval_count() > 0);
    tl_interval_count_max = get_interval_count();
    tl_armed = 1;
    tl_pending_arm = 0;
    tl_cancel = 0;
    tl_direct_completed = 0;
    tl_direct_needs_post = 0;

    if (tl_armed_job.mode == TL_MODE_DIRECT && !tl_armed_job.short_interval)
    {
        tl_set_status("direct: starting");
        tl_start_worker(&tl_armed_job);
    }
    else
    {
        if (tl_armed_job.mode == TL_MODE_DIRECT)
            tl_set_status("waiting (interval < 2 s)");
        else
            tl_set_status("waiting for stop");
        tl_state = TL_STATE_ARMED;
    }
}

/* ------------------------------------------------------------------------- */
/* manual folder source                                                      */
/* ------------------------------------------------------------------------- */

static void tl_folder_scan_task(void* unused)
{
    (void)unused;

    msleep(300);

    if (!tl_wait_menu_closed())
    {
        tl_folder_scan_request = 0;
        return;
    }

    int n = tl_scan_folders(tl_folders, TL_MAX_DCIM_FOLDERS);
    if (n > TL_MAX_DCIM_FOLDERS)
        n = TL_MAX_DCIM_FOLDERS;
    tl_folder_count = n;

    if (n > 0)
    {
        if (tl_video_folder_index < 0 || tl_video_folder_index >= n)
            tl_video_folder_index = 0;
        tl_set_status("folders: %d", n);
        TL_EVENT("folder scan found=%d first=%s", n, tl_folders[0].path);
    }
    else
    {
        tl_set_status("no JPEG folders");
        TL_EVENT("folder scan found=0");
    }

    tl_folder_scan_request = 0;
}

static void tl_start_folder_scan(void)
{
    tl_folder_scan_request = 0;

    struct task* t = task_create("TL_ScanDirs", 0x1b, 0x2000,
                                 tl_folder_scan_task, 0);
    if (!t)
    {
        tl_set_status("cannot start dir scan");
        TL_EVENT("folder scan task_create failed");
    }
}

static void tl_start_manual(void)
{
    int idx = tl_video_folder_index;
    if (idx < 0 || idx >= tl_folder_count)
        idx = 0;

    if (tl_folder_count <= 0)
    {
        tl_set_status("no folder selected");
        return;
    }

    tl_job_t job;
    memset(&job, 0, sizeof(job));
    job.mode = TL_MODE_MANUAL;
    job.fps = tl_video_get_fps();
    job.split_mb = tl_video_split_mb;
    job.output_same = (tl_video_output_dir == 0);
    snprintf(job.input_dir, sizeof(job.input_dir), "%s",
             tl_folders[idx].path);
    snprintf(job.input_prefix, sizeof(job.input_prefix), "%s",
             tl_folders[idx].prefix);
    tl_resolve_output_dir(job.output_dir, sizeof(job.output_dir),
                          job.input_dir);

    tl_set_status("converting folder...");
    tl_start_worker(&job);
}

void tl_request_folder_scan(void)
{
    tl_folder_scan_request = 1;
    tl_set_status("folders queued: close menu");
    TL_TRACE("folder scan requested");
}

void tl_request_folder_convert(void)
{
    if (tl_video_source != TL_SOURCE_FOLDER)
    {
        tl_set_status("source is not Folder");
        return;
    }

    if (tl_worker_active)
    {
        tl_set_status("busy");
        return;
    }

    tl_manual_request = 1;
    tl_set_status("folder convert queued: close menu");
    TL_TRACE("folder convert requested");
}

static void tl_poll_task(void* unused)
{
    int prev_running = is_intervalometer_running();
    int prev_enabled = tl_video_enabled;

    msleep(3000);

    while (!tl_shutdown)
    {
        int running = is_intervalometer_running();
        int enabled = tl_video_enabled;
        int interval_count = get_interval_count();

        if (interval_count > tl_interval_count_max)
        {
            tl_interval_count_max = interval_count;
            TL_TRACE("intervalometer shot count=%d", interval_count);
        }

        if (prev_enabled && !enabled)
        {
            tl_cancel = 1;
            tl_pending_arm = 0;
            TL_TRACE("disabled: cancel requested");
            if (!is_intervalometer_running())
                tl_quality_restore("disabled");
        }
        prev_enabled = enabled;

        if (tl_video_source == TL_SOURCE_INTERVAL)
        {
            tl_quality_poll();

            if (running && !prev_running)
            {
                TL_EVENT("intervalometer rising edge base=%04d menu=%d",
                         tl_card_file_number(), gui_menu_shown());

                if (!enabled)
                {
                    tl_armed = 0;
                }
                else if (tl_worker_active)
                {
                    tl_armed = 0;
                    tl_set_status("busy: sequence skipped");
                    TL_TRACE("busy with previous conversion; sequence skipped");
                }
                else if (gui_menu_shown())
                {
                    /* "Leave menu" starts the intervalometer while ML's menu is
                     * still drawn.  Capture the baseline now, but do not touch
                     * the card or properties until the menu is gone. */
                    tl_pending_arm = 1;
                    tl_pending_baseline = tl_card_file_number();
                    tl_interval_count_max = get_interval_count();
                    tl_set_status("waiting for menu close");
                    tl_state = TL_STATE_ARMED;
                    TL_TRACE("deferring arm until menu closes");
                }
                else
                {
                    tl_arm_now(tl_card_file_number());
                }
            }

            if (tl_pending_arm && !gui_menu_shown())
            {
                TL_TRACE("menu closed, arming at base=%04d", tl_pending_baseline);
                tl_arm_now(tl_pending_baseline);
            }

            if (!running && prev_running)
            {
                TL_TRACE("intervalometer falling edge last=%04d armed=%d active=%d",
                         tl_card_file_number(),
                         tl_armed, tl_worker_active);

                tl_pending_arm = 0;

                /* The sequence is over; put the user's original JPEG quality
                 * back before doing anything else. */
                tl_quality_restore("intervalometer stopped");

                if (tl_armed && enabled && tl_cancel)
                {
                    tl_set_status("cancelled");
                    tl_state = TL_STATE_DONE;
                    tl_cancel = 0;
                }
                else if (tl_armed && enabled && !tl_worker_active)
                {
                    tl_armed_job.shots = tl_interval_count_max;
                    tl_armed_job.last = tl_card_file_number();

                    TL_TRACE("falling: shots=%d last=%04d",
                             tl_armed_job.shots, tl_armed_job.last);

                    int need_post =
                        tl_armed_job.mode == TL_MODE_AFTER ||
                        tl_armed_job.short_interval ||
                        tl_direct_needs_post ||
                        !tl_direct_completed;

                    if (need_post)
                    {
                        tl_job_t job = tl_armed_job;
                        tl_set_status("converting...");
                        tl_start_worker(&job);
                    }
                }

                tl_armed = 0;

                TL_EVENT("intervalometer falling edge shots=%d active=%d",
                         tl_interval_count_max, tl_worker_active);
            }
        }
        else
        {
            tl_pending_arm = 0;
            tl_armed = 0;
        }

        if (tl_folder_scan_request && !gui_menu_shown() &&
            !tl_worker_active && !is_intervalometer_running())
        {
            tl_start_folder_scan();
        }

        if (tl_manual_request && !gui_menu_shown() &&
            !tl_worker_active && !is_intervalometer_running())
        {
            tl_manual_request = 0;
            if (tl_video_source == TL_SOURCE_FOLDER)
                tl_start_manual();
        }

        prev_running = running;
        msleep(50);
    }

    tl_poll_alive = 0;
}


/* ------------------------------------------------------------------------- */
/* module init / deinit                                                      */
/* ------------------------------------------------------------------------- */

static unsigned int tl_video_init(void)
{
    tl_video_menu_add();

    /* Keep init light: no card I/O and no property changes here.  The poll
     * task sleeps for three seconds before it looks at the camera. */
    tl_poll_alive = 1;
    struct task* t = task_create("TL_Video_Poll", 0x1a, 0x4000,
                                 tl_poll_task, 0);
    if (!t)
    {
        tl_poll_alive = 0;
        TL_TRACE("poll task_create failed");
    }

    return 0;
}

static unsigned int tl_video_deinit(void)
{
    tl_shutdown = 1;
    tl_cancel = 1;

    /* Tasks check tl_shutdown every 50-100 ms.  Give a running FIO write a
     * moment to unwind before the module image is unloaded. */
    for (int i = 0; i < 200 && (tl_poll_alive || tl_worker_alive); i++)
        msleep(50);

    if (tl_poll_alive || tl_worker_alive)
        TL_TRACE("deinit: tasks still running (poll=%d worker=%d)",
                 tl_poll_alive, tl_worker_alive);

    if (!tl_worker_alive && tl_copy_buf)
    {
        fio_free(tl_copy_buf);
        tl_copy_buf = 0;
    }

    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(tl_video_init)
    MODULE_DEINIT(tl_video_deinit)
    MODULE_LONGNAME("Timelapse video")
MODULE_INFO_END()

static unsigned int tl_pre_shoot_cbr(unsigned int ctx)
{
    (void)ctx;

    if (tl_video_source != TL_SOURCE_INTERVAL)
        return 0;

    if (!tl_video_enabled || tl_video_jpeg_size <= 0 || tl_quality_applied)
        return 0;

    /* Called by the shoot task immediately before the intervalometer
     * releases the first frame of an iteration.  Canon needs a short settle
     * time after the quality write; without it the first frame still used
     * the old size in the hardware test. */
    if (tl_quality_apply(tl_video_jpeg_size))
        msleep(700);

    return 0;
}

MODULE_CBRS_START()
    /* Apply the JPEG size before the first intervalometer frame. */
    MODULE_CBR(CBR_PRE_SHOOT, tl_pre_shoot_cbr, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(tl_video_enabled)
    MODULE_CONFIG(tl_video_mode)
    MODULE_CONFIG(tl_video_output_dir)
    MODULE_CONFIG(tl_video_split_mb)
    MODULE_CONFIG(tl_video_fps_index)
    MODULE_CONFIG(tl_video_delete_stills)
    MODULE_CONFIG(tl_video_log_enabled)
    MODULE_CONFIG(tl_video_jpeg_size)
    MODULE_CONFIG(tl_video_source)
    MODULE_CONFIG(tl_video_folder_index)
MODULE_CONFIGS_END()
