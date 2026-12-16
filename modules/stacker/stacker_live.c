/* Live stacking: consume newly published JPEGs while the intervalometer is
 * running and keep one in-RAM accumulator for the whole sequence.
 *
 * Only streaming pointwise blends are supported.  The worker is event-driven
 * from CBR_INTERVALOMETER for interval sequences and falls back to a slow
 * directory poll for manually triggered shots.  It never decodes in the
 * shooting callback itself. */

#include <stdarg.h>
#include <yuv12.h>
#include "stacker.h"
#include "stacker_checkpoint.h"

#define STACKER_LIVE_NOTIFY_DELAY_MS  700
#define STACKER_LIVE_DRAIN_MS         2000
#define STACKER_LIVE_POLL_MANUAL_MS   1000
#define STACKER_LIVE_POLL_RUN_MS      4000
#define STACKER_LIVE_POLL_DRAIN_MS    300
#define STACKER_LIVE_FILE_STABLE_MS   250
#define STACKER_LIVE_FILE_TRIES       24

static void stacker_live_set_status(const char* fmt, ...)
{
    if (!fmt)
        return;

    va_list args;
    va_start(args, fmt);
    vsnprintf(stacker_live_status, sizeof(stacker_live_status), fmt, args);
    va_end(args);
}

static void stacker_live_clear_warning(void)
{
    stacker_live_warn_level = 0;
    stacker_live_warning[0] = 0;
}

static void stacker_live_set_error(const char* status, const char* warning)
{
    stacker_live_state = STACKER_LIVE_STATE_ERROR;
    stacker_live_set_status("%s", status ? status : "live: error");
    stacker_live_warn_level = MENU_WARN_ADVICE;
    snprintf(stacker_live_warning, sizeof(stacker_live_warning), "%s",
             warning ? warning : "Live stacking failed.");
    stacker_logf("live: error %s (%s)",
                 status ? status : "unknown",
                 warning ? warning : "unknown");
    {
        char msg[64];
        snprintf(msg, sizeof(msg), "Stacker %s", stacker_live_status);
        statusbar_message(msg, 5000);
    }
}

int stacker_live_blend_supported(int blend)
{
    switch (blend)
    {
        case STACKER_BLEND_MAX:
        case STACKER_BLEND_MIN:
        case STACKER_BLEND_AVERAGE:
        case STACKER_BLEND_SUM:
        case STACKER_BLEND_SCREEN:
        case STACKER_BLEND_TRAILS:
            return 1;
        default:
            return 0;
    }
}

void stacker_live_request_stop(void)
{
    if (stacker_live_worker_alive)
        stacker_live_stop_request = 1;
}

void stacker_live_toggle(void)
{
    if (stacker_live_worker_alive)
    {
        stacker_live_request_stop();
        return;
    }

    if (stacker_live_start_request)
    {
        stacker_live_start_request = 0;
        stacker_live_state = STACKER_LIVE_STATE_IDLE;
        stacker_live_clear_warning();
        stacker_live_set_status("live: start cancelled");
        return;
    }

    if (stacker_shutdown)
        return;

    stacker_live_stop_request = 0;
    stacker_live_start_mode = STACKER_LIVE_MODE_START;
    stacker_live_clear_warning();
    stacker_live_processed = 0;
    stacker_live_skipped = 0;
    stacker_live_state = STACKER_LIVE_STATE_STARTING;
    stacker_live_start_request = 1;
    stacker_live_set_status("live: queued, close menu");
}

void stacker_live_request_finalize(void)
{
    if (stacker_shutdown)
        return;

    if (stacker_live_worker_alive)
    {
        stacker_live_warn_level = MENU_WARN_ADVICE;
        snprintf(stacker_live_warning, sizeof(stacker_live_warning),
                 "Stop the current live session first.");
        return;
    }

    if (!stacker_live_checkpoint_found)
    {
        stacker_live_state = STACKER_LIVE_STATE_ERROR;
        stacker_live_set_status("live: no checkpoint");
        stacker_live_warn_level = MENU_WARN_INFO;
        snprintf(stacker_live_warning, sizeof(stacker_live_warning),
                 "No unfinished checkpoint to finalize.");
        return;
    }

    stacker_live_stop_request = 0;
    stacker_live_start_mode = STACKER_LIVE_MODE_FINALIZE;
    stacker_live_clear_warning();
    stacker_live_state = STACKER_LIVE_STATE_STARTING;
    stacker_live_start_request = 1;
    stacker_live_set_status("live: finalize queued");
}

void stacker_live_notify_shot(void)
{
    /* Runs in the shooting path: only increment a flag.  The worker waits
     * briefly for Canon to finish writing the JPEG before it scans. */
    if (stacker_live_worker_alive)
        stacker_live_shot_seq++;
}

/* Wait until the file size stops changing.  Directory entries can appear
 * before Canon has finished flushing the JPEG to the card. */
static int stacker_live_wait_ready(const char* path)
{
    uint32_t prev = 0;

    for (int i = 0; i < STACKER_LIVE_FILE_TRIES; i++)
    {
        if (stacker_shutdown)
            return 0;

        uint32_t now = 0;
        if (FIO_GetFileSize(path, &now) == 0 && now >= 4)
        {
            if (prev > 0 && now == prev)
                return 1;
            prev = now;
        }
        else
        {
            prev = 0;
        }

        msleep(STACKER_LIVE_FILE_STABLE_MS);
    }

    return 0;
}

static int stacker_live_process_frame(const char* path, uint8_t** accum,
                                      int* aw, int* ah, int blend,
                                      int blended, int hw_jpeg,
                                      int hw_scale, int hw_max_kb)
{
    int r;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (hw_jpeg)
    {
        r = stacker_process_full_jpeg_hw(path, accum, aw, ah, blend,
                                         blended, 0, hw_scale, hw_max_kb);
    }
    else
#endif
    {
        r = stacker_process_full_jpeg(path, accum, aw, ah, blend,
                                      blended, 0);
    }

    return r;
}

static int stacker_live_frame_error_is_skippable(int r)
{
    return r == STACKER_ESIZE || r == STACKER_EREAD ||
           r == STACKER_ETHUMB || r == STACKER_ELAYOUT ||
           r == STACKER_EIMAGE;
}

static void stacker_live_finalize(uint8_t** accum, int aw, int ah,
                                  int blended, int skipped)
{
    (void)aw;
    (void)ah;

    for (;;)
    {
        if (stacker_shutdown)
            return;

        if (is_intervalometer_running())
        {
            stacker_live_state = STACKER_LIVE_STATE_FINALIZING;
            stacker_live_set_status("live: stop interval to save");
            statusbar_message("Stacker live: stop interval to save", 0);
            msleep(200);
            continue;
        }

        if (gui_menu_shown())
        {
            stacker_live_state = STACKER_LIVE_STATE_FINALIZING;
            stacker_live_set_status("live: close menu to save");
            msleep(200);
            continue;
        }

        break;
    }

    stacker_live_state = STACKER_LIVE_STATE_SAVING;
    stacker_live_set_status("live: saving...");
    statusbar_message("Stacker live: saving...", 0);

    stacker_save_result_t saved;
    int ok = stacker_save_composite("STK", "STACKER", *accum, aw, ah, 1,
                                    &saved);

    if (ok)
    {
        const char* base = strrchr(saved.path, '/');
        base = base ? base + 1 : saved.path;

        stacker_live_state = STACKER_LIVE_STATE_DONE;
        stacker_live_set_status("live: saved %s (%d)", base, blended);
        stacker_live_warn_level = (skipped > 0)
                                ? MENU_WARN_ADVICE : MENU_WARN_INFO;
        snprintf(stacker_live_warning, sizeof(stacker_live_warning),
                 "Live: %d frames stacked, %d skipped.", blended, skipped);
        stacker_logf("live: saved %s frames=%d skipped=%d size=%dx%d",
                     saved.path, blended, skipped, aw, ah);
        stacker_live_checkpoint_clear();
        {
            char msg[64];
            snprintf(msg, sizeof(msg), "Stacker live: saved %s (%d)",
                     base, blended);
            statusbar_message(msg, 5000);
        }
    }
    else
    {
        stacker_live_state = STACKER_LIVE_STATE_ERROR;
        stacker_live_set_status("live: write failed");
        stacker_live_warn_level = MENU_WARN_ADVICE;
        snprintf(stacker_live_warning, sizeof(stacker_live_warning),
                 "Cannot write the live stack output.");
        stacker_logf("live: write failed %s", saved.path);
        statusbar_message("Stacker live: write failed", 5000);
    }
}

static void stacker_live_worker_task(void* unused)
{
    (void)unused;

    stacker_frame_t* frames = 0;
    uint8_t* accum = 0;
    int aw = 0, ah = 0;
    int blended = 0;
    int skipped = 0;

    stacker_live_worker_alive = 1;

    msleep(300);

    if (!stacker_wait_menu_closed() || stacker_shutdown)
        goto done;

    int mode = stacker_live_start_mode;

    if (mode == STACKER_LIVE_MODE_FINALIZE)
    {
        stacker_checkpoint_meta_t cp;
        uint32_t cp_seq = 0;
        int lr = stacker_live_checkpoint_load(&accum, &cp, &cp_seq);

        if (lr == 1)
        {
            aw = cp.w;
            ah = cp.h;
            blended = cp.frames;
            skipped = cp.skipped;
            stacker_live_processed = blended;
            stacker_live_skipped = skipped;
            stacker_live_set_status("live: checkpoint %d frames", blended);
            stacker_logf("live: finalize checkpoint seq=%u frames=%d",
                         (unsigned)cp_seq, blended);
            stacker_live_finalize(&accum, aw, ah, blended, skipped);
        }
        else if (lr < 0)
        {
            stacker_live_set_error("live: checkpoint load failed",
                                   "Cannot read the live checkpoint from the card.");
        }
        else
        {
            stacker_live_checkpoint_clear();
            stacker_live_set_error("live: no valid checkpoint",
                                   "Checkpoint missing or damaged; start a new stack.");
        }
        goto done;
    }

    int blend = stacker_blend;
    if (!stacker_live_blend_supported(blend))
    {
        stacker_live_set_error("live: blend unsupported",
                               "Live uses Max, Min, Average, Sum, Screen or Trails.");
        goto done;
    }

    if (stacker_source != STACKER_SOURCE_FULL)
    {
        stacker_live_set_error("live: needs Full JPEG",
                               "Set Source = Full JPEG for live stacking.");
        goto done;
    }

    int hw_jpeg = stacker_hw_jpeg;
#ifndef FEATURE_ROM_JPEG_DECODER
    if (hw_jpeg)
    {
        stacker_live_set_error("live: HW needs native",
                               "Hardware JPEG is not built in this module.");
        goto done;
    }
    hw_jpeg = 0;
#endif

    int hw_scale = stacker_hw_scale;
    int hw_max_kb = stacker_hw_max_kb;
#ifdef FEATURE_ROM_JPEG_DECODER
    if (hw_jpeg)
    {
        switch (stacker_hw_quality)
        {
            case STACKER_HW_FAST:
                hw_scale = 4;
                hw_max_kb = 4096;
                break;
            case STACKER_HW_GOOD:
                hw_scale = 2;
                hw_max_kb = 8192;
                break;
            case STACKER_HW_BETTER:
                hw_scale = 1;
                hw_max_kb = 16384;
                break;
            default:
                break;
        }
    }
#endif

    stacker_checkpoint_meta_t loaded_cp;
    uint32_t loaded_seq = 0;
    int resumed = 0;

    {
        int lr = stacker_live_checkpoint_load(&accum, &loaded_cp, &loaded_seq);
        if (lr < 0)
        {
            stacker_live_set_error("live: checkpoint load failed",
                                   "Cannot read the live checkpoint from the card.");
            goto done;
        }
        if (lr == 1)
        {
            int decay = stacker_trail_decay;
            if (decay < 0) decay = 0;
            if (decay > 100) decay = 100;

            if (loaded_cp.blend != blend ||
                loaded_cp.hw_jpeg != hw_jpeg ||
                loaded_cp.hw_scale != hw_scale ||
                loaded_cp.hw_max_kb != hw_max_kb ||
                (blend == STACKER_BLEND_TRAILS &&
                 loaded_cp.trail_decay != decay))
            {
                stacker_live_set_error("live: checkpoint settings differ",
                                       "Match blend/JPEG settings or Finalize checkpoint.");
                goto done;
            }

            aw = loaded_cp.w;
            ah = loaded_cp.h;
            blended = loaded_cp.frames;
            skipped = loaded_cp.skipped;
            stacker_live_processed = blended;
            stacker_live_skipped = skipped;
            resumed = 1;
            stacker_logf("live: resumed checkpoint seq=%u frames=%d",
                         (unsigned)loaded_seq, blended);
        }
        else
        {
            stacker_live_checkpoint_clear();
        }
    }

    frames = malloc(sizeof(stacker_frame_t) * STACKER_LIVE_BATCH);
    if (!frames)
    {
        stacker_live_set_error("live: out of memory",
                               "Cannot allocate the live frame list.");
        goto done;
    }

    stacker_live_clear_warning();

    int last_folder = 0;
    int last_fn = 0;

    if (resumed)
    {
        last_folder = loaded_cp.last_folder;
        last_fn = loaded_cp.last_fn;
    }
    else
    {
        stacker_live_processed = 0;
        stacker_live_skipped = 0;

        /* Everything already on the card belongs to an older session.  The
         * first frame processed is the first JPEG newer than this baseline. */
        stacker_frame_t base;
        memset(&base, 0, sizeof(base));
        int baseline = stacker_scan_latest(&base, 1, 1);
        if (baseline < 0)
        {
            stacker_live_set_error("live: cannot read DCIM",
                                   "Cannot scan B:/DCIM for the live baseline.");
            goto done;
        }

        if (baseline > 0)
        {
            last_folder = base.folder;
            last_fn = base.fn;
            stacker_logf("live: baseline folder=%d fn=%d path=%s",
                         last_folder, last_fn, base.path);
        }
        else
        {
            stacker_logf("live: baseline empty");
        }
    }

    stacker_logf("live: started blend=%d source=%s hw=%d resumed=%d",
                 blend, "full", hw_jpeg, resumed);

    stacker_live_state = STACKER_LIVE_STATE_WAITING;
    if (resumed)
    {
        stacker_live_set_status("live: resumed %d frames", blended);
        {
            char msg[64];
            snprintf(msg, sizeof(msg), "Stacker live: resumed %d frames",
                     blended);
            statusbar_message(msg, 0);
        }
    }
    else
    {
        stacker_live_set_status("live: waiting for shots");
        statusbar_message("Stacker live: waiting for shots", 0);
    }

    int checkpoint_seq = (int)loaded_seq;
    int last_checkpoint_at = blended;

    uint32_t now = get_ms_clock_value();
    uint32_t last_scan = now;
    uint32_t scan_due = now + 500;
    uint32_t drain_until = 0;
    int last_seq = stacker_live_shot_seq;
    int interval_prev = is_intervalometer_running();
    int stopping = 0;

    for (;;)
    {
        if (stacker_shutdown)
            goto done;

        now = get_ms_clock_value();
        int running = is_intervalometer_running();

        if (interval_prev && !running && stacker_live_auto && !stopping)
        {
            stopping = 1;
            drain_until = now + STACKER_LIVE_DRAIN_MS;
            stacker_live_state = STACKER_LIVE_STATE_FINALIZING;
            stacker_live_set_status("live: finishing sequence");
            stacker_logf("live: intervalometer stopped, draining");
        }
        interval_prev = running;

        if (stacker_live_stop_request)
        {
            stacker_live_stop_request = 0;
            if (!stopping)
            {
                stopping = 1;
                drain_until = now + STACKER_LIVE_DRAIN_MS;
                stacker_live_state = STACKER_LIVE_STATE_FINALIZING;
                stacker_live_set_status("live: stopping");
                stacker_logf("live: stop requested");
            }
        }

        if (stopping && running)
        {
            stacker_live_state = STACKER_LIVE_STATE_FINALIZING;
            stacker_live_set_status("live: stop interval to save");
            statusbar_message("Stacker live: stop interval to save", 0);
            msleep(100);
            continue;
        }

        int seq = stacker_live_shot_seq;
        if (seq != last_seq)
        {
            last_seq = seq;
            scan_due = now + STACKER_LIVE_NOTIFY_DELAY_MS;
        }

        uint32_t poll_ms = stopping ? STACKER_LIVE_POLL_DRAIN_MS
                                  : (running ? STACKER_LIVE_POLL_RUN_MS
                                             : STACKER_LIVE_POLL_MANUAL_MS);
        if (!scan_due && (uint32_t)(now - last_scan) >= poll_ms)
            scan_due = now;

        if (scan_due && (int32_t)(now - scan_due) >= 0)
        {
            scan_due = 0;
            int found_any = 0;

            for (;;)
            {
                if (stacker_shutdown)
                    goto done;

                if (stopping && is_intervalometer_running())
                    break;

                int n = stacker_scan_after(frames, STACKER_LIVE_BATCH,
                                           last_folder, last_fn);
                if (n < 0)
                {
                    stacker_live_set_error("live: cannot read DCIM",
                                           "Cannot scan B:/DCIM for new JPEGs.");
                    goto done;
                }
                if (n == 0)
                    break;

                found_any = 1;

                for (int i = 0; i < n; i++)
                {
                    if (stacker_shutdown)
                        goto done;

                    last_folder = frames[i].folder;
                    last_fn = frames[i].fn;

                    if (!stacker_live_wait_ready(frames[i].path))
                    {
                        skipped++;
                        stacker_live_skipped = skipped;
                        stacker_logf("live: file not ready, skip %s",
                                     frames[i].path);
                        continue;
                    }

                    stacker_live_state = STACKER_LIVE_STATE_PROCESSING;
                    stacker_live_set_status("live: frame %d", blended + 1);
                    {
                        char msg[64];
                        snprintf(msg, sizeof(msg),
                                 "Stacker live: %d frames, %d skipped",
                                 blended, skipped);
                        statusbar_message(msg, 0);
                    }

                    int r = stacker_live_process_frame(
                        frames[i].path, &accum, &aw, &ah,
                        blend, blended, hw_jpeg, hw_scale, hw_max_kb);

                    if (r == 0)
                    {
                        blended++;
                        stacker_live_processed = blended;
                        stacker_logf("live: %d %s", blended, frames[i].path);

                        int cp_every = stacker_live_checkpoint_frames;
                        if (cp_every < 0)
                            cp_every = 0;
                        if (cp_every > STACKER_LIVE_CHECKPOINT_MAX)
                            cp_every = STACKER_LIVE_CHECKPOINT_MAX;

                        if (!stopping && cp_every > 0 &&
                            (blended - last_checkpoint_at) >= cp_every)
                        {
                            stacker_checkpoint_meta_t meta;
                            memset(&meta, 0, sizeof(meta));
                            meta.blend = blend;
                            meta.w = aw;
                            meta.h = ah;
                            meta.frames = blended;
                            meta.skipped = skipped;
                            meta.hw_jpeg = hw_jpeg;
                            meta.hw_scale = hw_scale;
                            meta.hw_max_kb = hw_max_kb;
                            meta.trail_decay = stacker_trail_decay;
                            meta.last_folder = last_folder;
                            meta.last_fn = last_fn;

                            stacker_live_set_status("live: checkpoint %d",
                                                    blended);
                            statusbar_message("Stacker live: checkpoint...", 0);

                            int next_seq = checkpoint_seq + 1;
                            if (stacker_live_checkpoint_save(accum, &meta,
                                                             (uint32_t)next_seq))
                            {
                                checkpoint_seq = next_seq;
                                last_checkpoint_at = blended;
                                stacker_live_clear_warning();
                                stacker_logf("live: checkpoint seq=%d frames=%d",
                                             checkpoint_seq, blended);
                                if (stacker_live_snapshot)
                                {
                                    if (!stacker_live_snapshot_write(
                                            accum, aw, ah,
                                            checkpoint_seq & 1))
                                    {
                                        stacker_logf("live: snapshot failed");
                                        stacker_live_warn_level = MENU_WARN_INFO;
                                        snprintf(stacker_live_warning,
                                                 sizeof(stacker_live_warning),
                                                 "Viewable snapshot write failed.");
                                    }
                                    else
                                    {
                                        stacker_logf("live: snapshot slot=%d",
                                                     checkpoint_seq & 1);
                                    }
                                }
                            }
                            else
                            {
                                last_checkpoint_at = blended;
                                stacker_logf("live: checkpoint failed");
                                stacker_live_warn_level = MENU_WARN_ADVICE;
                                snprintf(stacker_live_warning,
                                         sizeof(stacker_live_warning),
                                         "Checkpoint write failed; card full?");
                            }
                        }
                    }
                    else if (r == STACKER_ECANCEL)
                    {
                        goto done;
                    }
                    else if (r == STACKER_ENOMEM)
                    {
                        stacker_live_set_error("live: out of memory",
                                               "Live accumulator allocation failed.");
                        goto done;
                    }
                    else if (stacker_live_frame_error_is_skippable(r))
                    {
                        skipped++;
                        stacker_live_skipped = skipped;
                        stacker_logf("live: decode skip %s: %d",
                                     frames[i].path, r);
                    }
                    else
                    {
                        stacker_live_set_error(hw_jpeg
                                               ? "live: hardware decode failed"
                                               : "live: decode failed",
                                               hw_jpeg
                                               ? "Reboot before retrying live HW decode."
                                               : "A JPEG failed mid-decode; live stack aborted.");
                        goto done;
                    }

                    msleep(10);
                }

                if (n < STACKER_LIVE_BATCH)
                    break;
            }

            last_scan = get_ms_clock_value();
            if (found_any)
            {
                if (stopping)
                    drain_until = last_scan + STACKER_LIVE_DRAIN_MS;
                if (!stopping)
                {
                    stacker_live_state = STACKER_LIVE_STATE_WAITING;
                    stacker_live_set_status("live: %d frames, waiting",
                                            blended);
                    {
                        char msg[64];
                        snprintf(msg, sizeof(msg),
                                 "Stacker live: %d frames, %d skipped",
                                 blended, skipped);
                        statusbar_message(msg, 0);
                    }
                }
            }
        }

        if (stopping && !is_intervalometer_running() &&
            (int32_t)(get_ms_clock_value() - drain_until) >= 0)
            break;

        msleep(100);
    }

    if (blended <= 0 || !accum)
    {
        stacker_live_set_error("live: no frames",
                               "No new JPEGs were captured during live stacking.");
        goto done;
    }

    stacker_live_finalize(&accum, aw, ah, blended, skipped);

done:
    if (accum)
        yuv12_free(accum);
    if (frames)
        free(frames);

    if (stacker_shutdown && stacker_live_state != STACKER_LIVE_STATE_ERROR)
    {
        stacker_live_state = STACKER_LIVE_STATE_IDLE;
        stacker_live_set_status("live: stopped");
    }

    stacker_live_start_request = 0;
    stacker_live_stop_request = 0;
    stacker_live_processed = blended;
    stacker_live_skipped = skipped;
    stacker_live_worker_alive = 0;
}

void stacker_live_start_worker(void)
{
    if (stacker_live_worker_alive || stacker_busy || stacker_shutdown)
        return;

    stacker_live_start_request = 0;
    stacker_live_stop_request = 0;
    stacker_live_worker_alive = 1; /* reserve before task_create */
    stacker_live_state = STACKER_LIVE_STATE_STARTING;
    stacker_live_set_status("live: starting...");
    stacker_logf("live: starting worker");

    struct task* t = task_create("Stacker_Live", 0x1b, 0x4000,
                                 stacker_live_worker_task, 0);
    if (!t)
    {
        stacker_live_worker_alive = 0;
        stacker_live_set_error("live: cannot start task",
                               "Cannot start the live stacker worker.");
        statusbar_message("Stacker live: cannot start task", 5000);
        STACKER_TRACE("live worker task_create failed");
    }
}
