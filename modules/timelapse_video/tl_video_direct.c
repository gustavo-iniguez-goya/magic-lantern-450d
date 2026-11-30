/* Direct (streaming) conversion. */

#include "tl_video.h"

void tl_run_direct(tl_job_t* job)
{
    if (!job)
        return;

    int queue[TL_MAX_QUEUE];
    int qh = 0, qt = 0, qn = 0;
    tl_proc_folder_t proc[TL_MAX_DCIM_FOLDERS];
    int proc_count = 0;
    int last_written_fn = -1;
    char last_written_dir[TL_MAX_PATH] = "";
    int stop_settled = 0;
    int aborted = 0;
    int error = 0;
    int limit = 0;
    tl_avi_t* avi = 0;

    tl_frames_total = 0;
    tl_progress_current = 0;
    tl_progress_total = 0;
    tl_dims_checked = 0;
    tl_last_frame_w = 0;
    tl_last_frame_h = 0;
    tl_state = TL_STATE_STREAMING;
    tl_set_status("direct: waiting for frames");

    tl_output_t out;
    memset(&out, 0, sizeof(out));

    tl_refresh_dirs(job);

    tl_folder_info_t folders[TL_MAX_DCIM_FOLDERS];
    int folder_count = 0;
    tl_resolve_still_folder(job, folders, &folder_count);

    for (int i = 0; i < folder_count; i++)
    {
        int initial_last = -1;
        tl_folder_baseline_t* start =
            tl_find_start_folder(job, folders[i].name);

        if (start)
            initial_last = start->max_fn;
        if (job->late_arm && strcmp(folders[i].path, job->start_dir) == 0)
            initial_last = -1;

        tl_proc_get(proc, &proc_count, folders[i].name, initial_last);
    }

    TL_EVENT("direct start prefix=%s folders=%d shots=%d late=%d",
             job->input_prefix, folder_count, tl_interval_count_max,
             job->late_arm);

    int last_scan_ms = get_ms_clock_value();
    int last_scan_count = -1;
    int force_scan = 0;

    while (1)
    {
        if (tl_shutdown || tl_cancel)
        {
            aborted = 1;
            break;
        }

        int running = is_intervalometer_running();
        int has_more = 0;

        int live_count = get_interval_count();
        if (live_count > tl_interval_count_max)
            tl_interval_count_max = live_count;

        int now = get_ms_clock_value();
        int want_scan = force_scan ||
                        (live_count != last_scan_count) ||
                        (now - last_scan_ms >= 1000) ||
                        !running;
        force_scan = 0;

        if (want_scan)
        {
            last_scan_count = live_count;
            last_scan_ms = now;

            tl_refresh_dirs(job);

            folder_count = 0;
            tl_resolve_still_folder(job, folders, &folder_count);

            if (folder_count <= 0)
                TL_TRACE("direct: no JPEG folder yet");

            for (int i = 0; i < folder_count; i++)
            {
                tl_folder_info_t* fi = &folders[i];

                int initial_last = -1;
                tl_folder_baseline_t* start =
                    tl_find_start_folder(job, fi->name);

                if (start)
                    initial_last = start->max_fn;
                if (job->late_arm &&
                    strcmp(fi->path, job->start_dir) == 0)
                    initial_last = -1;

                tl_proc_folder_t* p =
                    tl_proc_get(proc, &proc_count, fi->name, initial_last);
                if (!p)
                {
                    TL_TRACE("direct: too many folders, skipping %s",
                             fi->path);
                    continue;
                }

                int last_fn = p->last_fn;

                /* A backwards jump that is not a 9999->0000 wrap means the
                 * folder was renumbered/cleared.  Don't enqueue thousands of
                 * nonexistent files. */
                if (last_fn >= 0 && fi->max_fn < last_fn)
                {
                    int diff = MOD(fi->max_fn - last_fn, 10000);
                    if (diff > 1000)
                    {
                        TL_EVENT("direct number reset in %s (%d -> %d)",
                                 fi->path, last_fn, fi->max_fn);
                        last_fn = -1;
                        p->last_fn = -1;
                    }
                }

                int nums[512];
                int nn = tl_collect_jpegs(fi->path, fi->prefix,
                                          nums, COUNT(nums), NULL, 0);
                if (nn <= 0)
                    continue;

                if (fi->prefix[0])
                    snprintf(job->input_prefix, sizeof(job->input_prefix),
                             "%s", fi->prefix);

                snprintf(job->input_dir, sizeof(job->input_dir),
                         "%s", fi->path);
                if (job->output_same && !avi)
                    snprintf(job->output_dir, sizeof(job->output_dir),
                             "%s", fi->path);

                int enq = 0;
                int first_new = -1;
                int last_new = -1;

                int take_first = 0;
                int take_count = 0;

                if (last_fn >= 0)
                {
                    /* Normal case: every real file after the baseline. */
                    for (int k = 0; k < nn; k++)
                    {
                        int fn = nums[k];
                        int diff = MOD(fn - last_fn, 10000);

                        if (diff <= 0 || diff >= 5000)
                            continue;

                        if (qn >= TL_MAX_QUEUE)
                        {
                            has_more = 1;
                            break;
                        }

                        queue[qt] = fn;
                        qt = (qt + 1) % TL_MAX_QUEUE;
                        qn++;
                        enq++;
                        if (first_new < 0)
                            first_new = fn;
                        last_new = fn;
                    }
                }
                else
                {
                    /* No reliable baseline (late arm): use the last N real
                     * files, where N is the shot count seen so far. */
                    int observed = tl_interval_count_max;
                    int avail_start = 0;
                    int avail_count = nn;

                    if (job->late_arm &&
                        strcmp(fi->path, job->start_dir) == 0)
                    {
                        int take = observed;
                        if (take <= 0)
                        {
                            TL_TRACE("direct: late arm, waiting for shot count");
                            continue;
                        }
                        if (take > nn)
                            take = nn;
                        avail_start = nn - take;
                        avail_count = take;
                    }
                    else if (observed > 0 && nn > observed + 4)
                    {
                        avail_count = observed;
                        avail_start = nn - observed;
                    }

                    if (avail_count > TL_MAX_QUEUE)
                    {
                        avail_count = TL_MAX_QUEUE;
                        has_more = 1;
                    }

                    take_first = avail_start;
                    take_count = avail_count;
                }

                if (take_count > 0)
                {
                    for (int k = take_first; k < take_first + take_count; k++)
                    {
                        int fn = nums[k];
                        queue[qt] = fn;
                        qt = (qt + 1) % TL_MAX_QUEUE;
                        qn++;
                        enq++;
                        if (first_new < 0)
                            first_new = fn;
                        last_new = fn;
                    }
                }

                TL_EVENT("direct scan %s prefix=%s files=%d count=%d min=%04d max=%04d "
                         "last=%d new=%d first=%04d last_new=%04d shots=%d",
                         fi->path, fi->prefix, nn, fi->count, fi->min_fn,
                         fi->max_fn, last_fn, enq, first_new, last_new,
                         tl_interval_count_max);

                if (enq > 0)
                    p->last_fn = last_new;

                while (qn > 0)
                {
                    int qf = queue[qh];
                    qh = (qh + 1) % TL_MAX_QUEUE;
                    qn--;

                    char path[TL_MAX_PATH];
                    uint32_t size = 0;

                    if (!tl_wait_menu_closed())
                    {
                        error = 1;
                        goto finish_direct;
                    }

                    tl_make_input_path(job, path, sizeof(path), qf);
                    if (!path[0])
                    {
                        TL_TRACE("direct: path too long for %04d", qf);
                        continue;
                    }

                    int timeout = 10000;
                    if (!is_file(path))
                    {
                        char cr2[TL_MAX_PATH];
                        tl_make_input_path_ext(job, cr2, sizeof(cr2),
                                               qf, "CR2");
                        if (cr2[0] && is_file(cr2))
                            timeout = 1500;
                    }

                    if (!tl_wait_file(path, &size, timeout))
                    {
                        TL_TRACE("direct: skipping %s", path);
                        continue;
                    }

                    if (!avi)
                    {
                        if (!tl_wait_menu_closed())
                        {
                            error = 1;
                            goto finish_direct;
                        }

                        tl_output_init(&out, job, qf);
                        avi = tl_output_open(&out);
                        if (!avi)
                        {
                            tl_set_status("cannot create AVI");
                            error = 1;
                            goto finish_direct;
                        }
                    }

                    int r = tl_output_append(&out, &avi, path, size, 1);
                    if (r == TL_APPEND_LIMIT)
                    {
                        limit = 1;
                        goto finish_direct;
                    }
                    if (r != TL_APPEND_OK)
                    {
                        error = 1;
                        goto finish_direct;
                    }

                    last_written_fn = qf;
                    snprintf(last_written_dir, sizeof(last_written_dir),
                             "%s", job->input_dir);

                    tl_progress_current++;
                    tl_check_first_dims(job);

                    TL_TRACE("direct frame %04d (%d total) size=%d",
                             qf, tl_frames_total, size);
                    tl_set_status("direct: %d frames", tl_frames_total);
                }
            }
        }

        if (!running && !has_more)
        {
            if (!stop_settled)
            {
                /* Give Canon's write queue time to publish the last JPEG. */
                stop_settled = 1;
                TL_TRACE("direct: stop detected, waiting for last file");
                msleep(1500);
                force_scan = 1;
                continue;
            }
            break;
        }

        if (!has_more)
            msleep(100);
        else
            force_scan = 1;
    }

finish_direct:
    if (avi)
    {
        char last_path[TL_MAX_PATH];
        const char* apath = tl_avi_path(avi);
        snprintf(last_path, sizeof(last_path), "%s", apath ? apath : "");
        uint32_t frames = tl_avi_frames(avi);
        int ok = tl_avi_finish(avi);
        if (frames == 0)
        {
            TL_EVENT("removing empty AVI %s", last_path);
            FIO_RemoveFile(last_path);
        }
        if (!ok)
            error = 1;
        if (ok && !aborted && !error && !limit)
            tl_output_delete_frames(&out);
        avi = 0;
    }
    tl_output_free(&out);

    if (aborted)
    {
        tl_direct_completed = 1;
        tl_set_status("cancelled");
        tl_state = TL_STATE_DONE;
        return;
    }

    if (limit)
    {
        tl_direct_completed = 1;
        tl_state = TL_STATE_DONE;
        return;
    }

    if (error)
    {
        /* Stop direct streaming, wait for the sequence to end, then run a
         * post-pass for anything not yet in the AVI. */
        tl_set_status("direct error");
        TL_TRACE("write error, waiting for intervalometer stop");

        while (is_intervalometer_running())
        {
            if (tl_shutdown || tl_cancel)
            {
                aborted = 1;
                break;
            }
            msleep(100);
        }

        if (!aborted && !tl_shutdown && !tl_cancel)
        {
            tl_refresh_dirs(job);

            tl_folder_info_t folders[TL_MAX_DCIM_FOLDERS];
            int folder_count = 0;
            tl_folder_info_t* f = tl_resolve_still_folder(job, folders,
                                                          &folder_count);

            if (f && last_written_fn >= 0 &&
                strcmp(f->path, last_written_dir) == 0)
            {
                int nums[512];
                int nn = tl_collect_jpegs(f->path, f->prefix, nums,
                                          COUNT(nums), NULL, 0);
                int first = nn;

                for (int k = 0; k < nn; k++)
                {
                    int diff = MOD(nums[k] - last_written_fn, 10000);
                    if (diff > 0 && diff < 5000)
                    {
                        first = k;
                        break;
                    }
                }

                if (first < nn)
                {
                    tl_set_status("fallback: converting rest");
                    tl_run_after_files(job, nums + first, nn - first);
                }
                else
                {
                    tl_set_status("fallback: converting sequence");
                    tl_run_after_auto(job);
                }
            }
            else
            {
                tl_set_status("fallback: converting sequence");
                tl_run_after_auto(job);
            }
        }

        tl_direct_completed = 1;
        tl_direct_needs_post = 0;

        if (tl_state == TL_STATE_STREAMING)
            tl_state = TL_STATE_DONE;

        return;
    }

    tl_direct_completed = 1;
    tl_direct_needs_post = 0;

    if (tl_frames_total == 0)
    {
        /* No files were picked up while streaming (for example because the
         * folder changed late).  Try the normal post-pass once. */
        tl_set_status("direct: no frames, post-pass");
        TL_TRACE("direct produced no frames; running post-pass");
        tl_run_after_auto(job);
    }
    else
    {
        tl_progress_total = tl_frames_total;
        tl_progress_current = tl_frames_total;
        tl_set_status("done: %d frames", tl_frames_total);
        tl_state = TL_STATE_DONE;
    }

    TL_EVENT("direct finished frames=%d status=%s", tl_frames_total, tl_status);
}

/* ------------------------------------------------------------------------- */
/* worker task                                                               */
/* ------------------------------------------------------------------------- */

