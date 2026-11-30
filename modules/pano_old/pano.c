/**
 * pano - panorama capture assistant.
 *
 * State machine, file detection and frame processing.  The module is
 * shutter-driven: the user takes normal stills and pano watches the card for
 * the next file, then advances the LiveView ghost.
 */

#include "pano.h"
#include <module.h>

/* ------------------------------------------------------------------------- */
/* shared state                                                              */
/* ------------------------------------------------------------------------- */

volatile int pano_state = PANO_STATE_OFF;
volatile int pano_frame_count = 0;
volatile int pano_shutdown;
char pano_status[64] = "idle";
char pano_warning[64];
volatile int pano_warn_level;

static pano_frame_t pano_ghost_frame;

static volatile int pano_poll_alive;
static volatile int pano_reset_request;
static volatile int pano_pending_arm;
static int pano_draw_force;

/* last file / folder we have already accepted */
static char pano_last_path[PANO_MAX_PATH];
static char pano_last_name[PANO_MAX_NAME];
static char pano_last_folder[PANO_MAX_PATH];
static int pano_last_fn;
static int pano_last_folder_num;
static uint32_t pano_last_scan_ms;
static uint32_t pano_last_tree_scan_ms;

/* ------------------------------------------------------------------------- */
/* status / warnings                                                         */
/* ------------------------------------------------------------------------- */

static void pano_set_status(const char* fmt, ...)
{
    if (!fmt)
        return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(pano_status, sizeof(pano_status), fmt, ap);
    va_end(ap);
}

void pano_set_warning(int level, const char* fmt, ...)
{
    if (!fmt || level <= 0)
        return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(pano_warning, sizeof(pano_warning), fmt, ap);
    va_end(ap);
    pano_warn_level = level;
}

static void pano_clear_warning(void)
{
    pano_warning[0] = 0;
    pano_warn_level = 0;
}

static const char* pano_basename(const char* path)
{
    if (!path)
        return "";

    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* True when two paths name the same frame with a different extension
 * (IMG_0001.JPG versus IMG_0001.CR2). */
static int pano_same_stem(const char* a, const char* b)
{
    if (!a || !b || !a[0] || !b[0])
        return 0;

    const char* ea = strrchr(a, '.');
    const char* eb = strrchr(b, '.');
    int la = ea ? (int)(ea - a) : (int)strlen(a);
    int lb = eb ? (int)(eb - b) : (int)strlen(b);

    if (la != lb)
        return 0;

    return strncmp(a, b, la) == 0;
}


/* ------------------------------------------------------------------------- */
/* DCIM scanning / file detection                                            */
/* ------------------------------------------------------------------------- */

static void pano_baseline_path(const char* path, const char* name, int fn)
{
    snprintf(pano_last_path, sizeof(pano_last_path), "%s", path ? path : "");
    snprintf(pano_last_name, sizeof(pano_last_name), "%s", name ? name : "");
    pano_last_fn = fn;
    pano_copy_dirname(path, pano_last_folder, sizeof(pano_last_folder));
}

/* A RAW+JPEG pair can publish .CR2 before .JPG.  Do not accept the second
 * extension as a second frame.  The folder/file-number slot also covers a
 * baseline path with a stale prefix. */
static int pano_candidate_is_duplicate(const char* path, int fn)
{
    if (!path || !path[0])
        return 1;

    if (pano_last_path[0] && fn == pano_last_fn &&
        pano_same_stem(path, pano_last_path))
        return 1;

    if (pano_last_fn > 0 && pano_last_folder[0] && fn == pano_last_fn)
    {
        char scan_folder[PANO_MAX_PATH];
        pano_copy_dirname(path, scan_folder, sizeof(scan_folder));
        if (strcmp(scan_folder, pano_last_folder) == 0)
            return 1;
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* frame processing                                                          */
/* ------------------------------------------------------------------------- */

static const char* pano_error_text(int r)
{
    switch (r)
    {
        case -2: return "out of memory";
        case -3: return "cannot read file";
        case -4: return "no usable thumbnail";
        case -6: return "bad thumbnail size";
        case -7: return "out of memory";
        default: return "thumbnail decode failed";
    }
}

static void pano_process_ready(const char* path, const char* name)
{
    if (!path || !path[0] || !name || !name[0])
        return;

    pano_state = PANO_STATE_DECODE;
    pano_set_status("reading %s", name);

    pano_frame_t frame;
    int r = pano_frame_load(path, &frame);
    if (r != 0)
    {
        pano_frame_free(&frame);
        pano_state = PANO_STATE_ERROR;
        pano_set_status("error: %s", pano_error_text(r));
        pano_set_warning(MENU_WARN_ADVICE,
                         "Cannot decode the thumbnail of %s.", name);
        pano_logf("decode failed r=%d file=%s", r, path);
        return;
    }

    pano_frame_free(&pano_ghost_frame);
    pano_ghost_frame = frame;
    pano_frame_count++;
    pano_draw_force = 1;
    pano_state = PANO_STATE_GHOST_READY;
    pano_set_status("shot %d: ghost ready", (int)pano_frame_count);
    pano_clear_warning();
    pano_logf("accepted #%d file=%s thumb=%dx%d fill=%dx%d",
              (int)pano_frame_count, path, frame.w, frame.h,
              frame.lw, frame.lh);

    pano_sidecar_append(path, name, (int)pano_frame_count - 1);
}

static void pano_process_path(const char* path, const char* name)
{
    if (!path || !path[0] || !name || !name[0])
        return;

    pano_state = PANO_STATE_WAIT_FILE;
    pano_set_status("waiting for %s", name);
    pano_logf("waiting for %s", path);

    if (!pano_wait_stable(path))
    {
        pano_state = PANO_STATE_ERROR;
        pano_set_status("error: file not ready");
        pano_set_warning(MENU_WARN_ADVICE, "The still did not become ready.");
        pano_logf("file not ready: %s", path);
        return;
    }

    pano_process_ready(path, name);
}

static void pano_process_expected(int fn)
{
    char jpg[PANO_MAX_PATH];
    char cr2[PANO_MAX_PATH];
    char chosen[PANO_MAX_PATH];

    jpg[0] = 0;
    cr2[0] = 0;
    chosen[0] = 0;

    const char* dir = get_dcim_dir();
    const char* prefix = pano_safe_prefix();

    pano_build_path(dir, prefix, fn, "JPG", jpg, sizeof(jpg));
    pano_build_path(dir, prefix, fn, "CR2", cr2, sizeof(cr2));

    pano_logf("expected fn=%d dir=%s jpg=%s cr2=%s",
              fn, dir ? dir : "", jpg, cr2);

    if (!jpg[0] || !cr2[0])
    {
        pano_state = PANO_STATE_ERROR;
        pano_set_status("error: bad path");
        pano_set_warning(MENU_WARN_ADVICE, "Cannot build the still path.");
        return;
    }

    pano_state = PANO_STATE_WAIT_FILE;
    pano_set_status("waiting for %s%04d", prefix, MOD(fn, 10000));

    if (!pano_wait_candidate(jpg, cr2, chosen, sizeof(chosen)))
    {
        pano_state = PANO_STATE_ERROR;
        pano_set_status("error: file not ready");
        pano_set_warning(MENU_WARN_ADVICE,
                         "The still did not appear on the card.");
        return;
    }

    const char* name = pano_basename(chosen);
    snprintf(pano_last_path, sizeof(pano_last_path), "%s", chosen);
    snprintf(pano_last_name, sizeof(pano_last_name), "%s", name);
    if (dir && dir[0])
        snprintf(pano_last_folder, sizeof(pano_last_folder), "%s", dir);

    pano_process_ready(chosen, name);
}

/* ------------------------------------------------------------------------- */
/* arming / polling                                                          */
/* ------------------------------------------------------------------------- */

static void pano_arm_now(void)
{
    pano_pending_arm = 0;
    pano_state = PANO_STATE_ARMED;
    pano_frame_count = 0;
    pano_draw_force = 1;

    pano_sidecar_finish();

    pano_frame_free(&pano_ghost_frame);
    pano_draw_discard();
    pano_clear_warning();
    pano_set_status("armed: take a shot");

    struct card_info* card = get_shooting_card();
    pano_last_fn = card ? card->file_number : 0;
    pano_last_folder_num = card ? card->folder_number : 0;

    const char* dir = get_dcim_dir();
    snprintf(pano_last_folder, sizeof(pano_last_folder), "%s",
             dir ? dir : "");

    pano_last_path[0] = 0;
    pano_last_name[0] = 0;
    pano_last_scan_ms = get_ms_clock_value();

    pano_logf("arm drive=%s dir=%s fn=%d folder=%d",
              pano_drive_letter(), dir ? dir : "",
              pano_last_fn, pano_last_folder_num);

    /* Baseline against the newest existing file.  This catches the case where
     * the module is armed while the card file_number is already stale/zero. */
    char path[PANO_MAX_PATH];
    char name[PANO_MAX_NAME];
    int fn = 0;

    if (pano_scan_newest(path, sizeof(path), name, sizeof(name), &fn))
    {
        pano_baseline_path(path, name, fn);
        pano_last_scan_ms = get_ms_clock_value();
        pano_logf("arm baseline=%s fn=%d", path, fn);
    }
    else
    {
        pano_logf("arm baseline scan failed");
        if (pano_last_fn > 0)
        {
            /* Keep a plausible baseline even if the card scan failed. */
            pano_build_path(pano_last_folder, pano_safe_prefix(),
                            pano_last_fn, "JPG", pano_last_path,
                            sizeof(pano_last_path));
            pano_logf("arm fallback baseline=%s", pano_last_path);
        }
    }

    pano_last_tree_scan_ms = get_ms_clock_value();
}

static void pano_stop(void)
{
    pano_sidecar_finish();

    pano_frame_free(&pano_ghost_frame);
    pano_frame_count = 0;
    pano_draw_force = 0;

    if (lv && !gui_menu_shown() && !PLAY_MODE)
    {
        pano_draw_restore();
        redraw();
    }
    else
    {
        pano_draw_discard();
    }

    pano_jpeg_release_buffers();

    pano_pending_arm = 0;
    pano_state = PANO_STATE_OFF;
    pano_set_status("off");
    pano_clear_warning();
}

static void pano_do_reset(void)
{
    pano_sidecar_finish();

    pano_frame_free(&pano_ghost_frame);
    pano_frame_count = 0;
    pano_draw_force = 1;

    if (lv && !gui_menu_shown() && !PLAY_MODE)
    {
        pano_draw_restore();
        redraw();
    }
    else
    {
        pano_draw_discard();
    }

    pano_clear_warning();

    if (!pano_enabled)
    {
        pano_state = PANO_STATE_OFF;
        pano_set_status("reset");
        return;
    }

    pano_state = PANO_STATE_ARMED;
    pano_set_status("sequence reset");

    if (!lv || PLAY_MODE)
    {
        pano_pending_arm = 1;
        pano_set_status("waiting for LiveView");
        return;
    }

    pano_last_path[0] = 0;
    pano_last_name[0] = 0;

    char path[PANO_MAX_PATH];
    char name[PANO_MAX_NAME];
    int fn = 0;

    if (pano_scan_newest(path, sizeof(path), name, sizeof(name), &fn))
        pano_baseline_path(path, name, fn);
    else
    {
        struct card_info* card = get_shooting_card();
        pano_last_fn = card ? card->file_number : 0;
        pano_last_folder_num = card ? card->folder_number : 0;
        const char* dir = get_dcim_dir();
        snprintf(pano_last_folder, sizeof(pano_last_folder), "%s",
                 dir ? dir : "");

        if (pano_last_fn > 0)
            pano_build_path(pano_last_folder, pano_safe_prefix(), pano_last_fn,
                            "JPG", pano_last_path, sizeof(pano_last_path));
    }

    pano_last_scan_ms = get_ms_clock_value();
    pano_last_tree_scan_ms = pano_last_scan_ms;
}

static void pano_check_new_file(void)
{
    if (!pano_enabled || pano_pending_arm)
        return;

    /* The assistant only has a purpose in LiveView.  Do not touch the card
     * in photo mode, playback or other display modes. */
    if (!lv || PLAY_MODE)
        return;

    if (gui_menu_shown())
        return;

    if (pano_state == PANO_STATE_WAIT_FILE ||
        pano_state == PANO_STATE_DECODE)
        return;

    struct card_info* card = get_shooting_card();
    int fn = card ? card->file_number : 0;
    int folder_num = card ? card->folder_number : 0;

    const char* dir = get_dcim_dir();
    int folder_changed = dir && strcmp(dir, pano_last_folder) != 0;
    int fn_changed = fn != pano_last_fn;

    uint32_t now = get_ms_clock_value();

    /* Periodic directory scan.  It is the primary detector when Canon's
     * file_number does not advance, and the safety net for folder rollover. */
    if (fn_changed || folder_changed || now - pano_last_scan_ms >= 1000)
    {
        pano_last_scan_ms = now;

        pano_logf("check fn=%d fld=%d dir=%s last=%s",
                  fn, folder_num, dir ? dir : "", pano_last_path);

        /* Fast path: the camera's current stills folder.  This avoids the
         * "highest numbered folder" assumption when a card contains older
         * folders with higher numbers. */
        int current_had_files = 0;
        char cur_path[PANO_MAX_PATH];
        char cur_name[PANO_MAX_NAME];
        int cur_fn = 0;

        if (pano_scan_current(cur_path, sizeof(cur_path),
                              cur_name, sizeof(cur_name), &cur_fn))
        {
            current_had_files = 1;

            if (strcmp(cur_path, pano_last_path) != 0 &&
                !pano_candidate_is_duplicate(cur_path, cur_fn))
            {
                pano_baseline_path(cur_path, cur_name, cur_fn);
                pano_logf("accept current %s", cur_path);
                pano_process_path(cur_path, cur_name);
                return;
            }
        }

        /* Full-tree fallback for a stale get_dcim_dir() or folder rollover.
         * Do not repeat it every second when the current folder is healthy. */
        if (!current_had_files || fn_changed || folder_changed ||
            now - pano_last_tree_scan_ms >= 5000)
        {
            pano_last_tree_scan_ms = now;

            char path[PANO_MAX_PATH];
            char name[PANO_MAX_NAME];
            int scan_fn = 0;

            if (pano_scan_newest(path, sizeof(path), name,
                                 sizeof(name), &scan_fn))
            {
                pano_logf("tree newest=%s fn=%d", path, scan_fn);

                if (strcmp(path, pano_last_path) != 0 &&
                    !pano_candidate_is_duplicate(path, scan_fn))
                {
                    pano_baseline_path(path, name, scan_fn);
                    pano_logf("accept tree %s", path);
                    pano_process_path(path, name);
                    return;
                }
            }
            else
            {
                pano_logf("tree scan none");
            }
        }
    }

    if (fn_changed || folder_changed)
    {
        pano_last_fn = fn;
        pano_last_folder_num = folder_num;

        if (dir && dir[0])
            snprintf(pano_last_folder, sizeof(pano_last_folder), "%s", dir);

        if (fn > 0)
        {
            pano_process_expected(fn);
        }
    }
}

static void pano_update_display(void)
{
    int screen_ok = lv && !PLAY_MODE && !gui_menu_shown();

    if (!screen_ok)
    {
        pano_draw_discard();
        return;
    }

    /* The intervalometer draws its own label; do not fight it.  Discard the
     * strip backup and repaint once so an old ghost does not linger. */
    static int prev_interval_running;
    if (is_intervalometer_running())
    {
        pano_draw_discard();
        if (!prev_interval_running)
            redraw();
        prev_interval_running = 1;
        return;
    }
    prev_interval_running = 0;

    int want_edges = pano_ghost && pano_ghost_frame.edge;
    int want_fill = pano_fill && pano_ghost_frame.luma;

    if ((!want_edges && !want_fill) || !get_global_draw())
    {
        pano_draw_restore();
        return;
    }

    int force = pano_draw_force;
    pano_draw_force = 0;

    pano_draw_ghost(&pano_ghost_frame, pano_overlap_percent(),
                    pano_direction, force);
    pano_draw_status(pano_status);
}

static void pano_poll_task(void* unused)
{
    (void)unused;

    int prev_enabled = 0;

    /* Let the freshly created task settle before touching the card, like
     * tl_video / bolt_det. */
    msleep(3000);

    while (!pano_shutdown)
    {
        int enabled = pano_enabled;

        if (prev_enabled && !enabled)
            pano_stop();

        if (enabled && !prev_enabled)
        {
            pano_pending_arm = 1;
            pano_state = PANO_STATE_ARMED;
            pano_set_status("arming...");
            pano_clear_warning();
        }
        prev_enabled = enabled;

        if (pano_reset_request && !gui_menu_shown())
        {
            pano_reset_request = 0;
            pano_do_reset();
        }

        if (pano_pending_arm && !gui_menu_shown())
        {
            if (lv && !PLAY_MODE)
            {
                pano_arm_now();
            }
            else if (strcmp(pano_status, "waiting for LiveView") != 0)
            {
                pano_set_status("waiting for LiveView");
            }
        }

        if (pano_enabled && !pano_pending_arm)
        {
            pano_check_new_file();
            pano_update_display();
        }

        msleep(50);
    }

    pano_poll_alive = 0;
}

/* ------------------------------------------------------------------------- */
/* public state request                                                      */
/* ------------------------------------------------------------------------- */

void pano_request_reset(void)
{
    pano_reset_request = 1;
    pano_set_status("reset queued");
}

/* ------------------------------------------------------------------------- */
/* module init / deinit                                                      */
/* ------------------------------------------------------------------------- */

static unsigned int pano_init(void)
{
    pano_menu_add();

    pano_shutdown = 0;
    pano_poll_alive = 1;
    pano_reset_request = 0;
    pano_pending_arm = 0;
    pano_state = PANO_STATE_OFF;
    pano_set_status("idle");

    /* Keep init light: no card I/O here. */
    struct task* t = task_create("Pano_Poll", 0x1b, 0x4000,
                                 pano_poll_task, 0);
    if (!t)
    {
        pano_poll_alive = 0;
        pano_set_status("task start failed");
    }

    return 0;
}

static unsigned int pano_deinit(void)
{
    pano_shutdown = 1;

    for (int i = 0; i < 200 && pano_poll_alive; i++)
        msleep(50);

    pano_sidecar_finish();

    pano_frame_free(&pano_ghost_frame);

    if (lv && !gui_menu_shown() && !PLAY_MODE)
    {
        pano_draw_restore();
        redraw();
    }
    else
    {
        pano_draw_discard();
    }

    pano_jpeg_release_buffers();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(pano_init)
    MODULE_DEINIT(pano_deinit)
    MODULE_LONGNAME("Panorama assist")
MODULE_INFO_END()

MODULE_CBRS_START()
    /* Polled from pano_poll_task; CBR_VSYNC and CBR_SHOOT_TASK do not fire on
     * this 450D port. */
MODULE_CBRS_END()

