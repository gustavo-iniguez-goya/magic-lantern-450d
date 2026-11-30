/* After-sequence conversion. */

#include "tl_video.h"

#define TL_AFTER_MAX_LIST 2048
static int tl_after_nums[TL_AFTER_MAX_LIST];

void tl_run_after_files(tl_job_t* job, int* nums, int count)
{
    if (!job || !job->input_dir[0] || !nums || count <= 0)
    {
        tl_set_status("no stills folder");
        tl_state = TL_STATE_ERROR;
        return;
    }

    int aborted = 0;
    int error = 0;
    int limit = 0;
    tl_avi_t* avi = 0;

    tl_frames_total = 0;
    tl_progress_current = 0;
    tl_progress_total = count;
    tl_dims_checked = 0;
    tl_last_frame_w = 0;
    tl_last_frame_h = 0;
    tl_state = TL_STATE_CONVERTING;

    tl_refresh_dirs(job);
    if (job->output_same && !job->output_dir[0])
        snprintf(job->output_dir, sizeof(job->output_dir), "%s",
                 job->input_dir);
    tl_set_status("converting %d files", count);
    TL_EVENT("after files n=%d first=%04d last=%04d dir=%s",
             count, nums[0], nums[count - 1], job->input_dir);

    tl_output_t out;
    memset(&out, 0, sizeof(out));

    for (int i = 0; i < count; i++)
    {
        if (tl_shutdown || tl_cancel)
        {
            aborted = 1;
            break;
        }

        int fn = nums[i];
        char path[TL_MAX_PATH];
        uint32_t size = 0;

        tl_make_input_path(job, path, sizeof(path), fn);

        if (!is_file(path))
        {
            char cr2[TL_MAX_PATH];
            tl_make_input_path_ext(job, cr2, sizeof(cr2), fn, "CR2");
            if (is_file(cr2))
            {
                TL_TRACE("skipping RAW-only frame %04d", fn);
                tl_progress_current = i + 1;
                continue;
            }
        }

        if (!tl_wait_file(path, &size, 3000))
        {
            TL_TRACE("skipping %s", path);
            tl_progress_current = i + 1;
            continue;
        }

        if (!avi)
        {
            if (!tl_wait_menu_closed())
            {
                error = 1;
                break;
            }

            tl_output_init(&out, job, fn);
            avi = tl_output_open(&out);
            if (!avi)
            {
                tl_set_status("cannot create AVI");
                error = 1;
                break;
            }
        }

        int r = tl_output_append(&out, &avi, path, size, 0);
        if (r == TL_APPEND_LIMIT)
        {
            limit = 1;
            break;
        }
        if (r != TL_APPEND_OK)
        {
            error = 1;
            break;
        }

        tl_progress_current = i + 1;
        tl_check_first_dims(job);

        if ((tl_frames_total % 10) == 0)
            TL_TRACE("after frame %04d (%d total) size=%d",
                     fn, tl_frames_total, size);
    }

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
    }
    tl_output_free(&out);

    if (aborted)
    {
        tl_set_status("cancelled");
        tl_state = TL_STATE_DONE;
    }
    else if (limit)
    {
        /* status already set by tl_output_append */
        tl_state = TL_STATE_DONE;
    }
    else if (error)
    {
        tl_set_status("error after %d frames", tl_frames_total);
        tl_state = TL_STATE_ERROR;
    }
    else
    {
        tl_set_status("done: %d frames", tl_frames_total);
        tl_state = TL_STATE_DONE;
    }

    TL_EVENT("after pass finished frames=%d status=%s", tl_frames_total, tl_status);
}

/* Work out which JPEGs belong to the sequence that just stopped.  Canon may
 * create/replace the DCIM folder when the first shot is taken (this port went
 * from B:/DCIM/000CANON to B:/DCIM/100CANON), and get_dcim_dir() stays stale,
 * so the DCIM tree is scanned here. */
void tl_run_after_auto(tl_job_t* job)
{
    if (!job)
        return;

    if (job->shots <= 0)
        job->shots = tl_interval_count_max;

    /* The last JPEG may still be in Canon's write queue when the
     * intervalometer stops.  Give it time to appear before choosing the file
     * range, otherwise the newest frame (and the whole range) can be off. */
    TL_TRACE("after auto: waiting for last file to settle");
    msleep(2500);

    tl_refresh_dirs(job);

    tl_folder_info_t folders[TL_MAX_DCIM_FOLDERS];
    int folder_count = 0;
    tl_folder_info_t* f = tl_resolve_still_folder(job, folders, &folder_count);

    TL_EVENT("after scan folders=%d shots=%d prefix=%s",
             folder_count, job->shots, job->input_prefix);

    for (int i = 0; i < folder_count; i++)
    {
        TL_EVENT("after folder %s count=%d min=%04d max=%04d",
                 folders[i].path, folders[i].count,
                 folders[i].min_fn, folders[i].max_fn);
    }

    if (!f)
    {
        tl_set_status("no JPEGs found");
        tl_state = TL_STATE_ERROR;
        return;
    }

    int expected = job->shots > 0
                 ? job->shots * tl_files_per_interval()
                 : 0;

    int best_i = -1;
    int best_n = 0;
    int folders_with_new = 0;

    for (int i = 0; i < folder_count; i++)
    {
        tl_folder_baseline_t* start = tl_find_start_folder(job, folders[i].name);
        int late_start = (job->late_arm &&
                          strcmp(folders[i].path, job->start_dir) == 0);
        int n;

        if (late_start)
        {
            n = expected > 0 ? expected : folders[i].count;
            if (n > folders[i].count)
                n = folders[i].count;
        }
        else if (start)
        {
            /* Exact delta from the per-folder baseline; don't cap this by the
             * intervalometer count, or a missed count would drop frames. */
            n = MOD(folders[i].max_fn - start->max_fn, 10000);
        }
        else
        {
            n = folders[i].count;
            if (expected > 0 && n > expected + 4)
                n = expected;
        }

        TL_TRACE("after folder %s prefix=%s count=%d min=%04d max=%04d new=%d baseline=%d",
                 folders[i].path, folders[i].prefix, folders[i].count,
                 folders[i].min_fn, folders[i].max_fn, n,
                 start ? start->max_fn : -1);

        if (n > 0)
            folders_with_new++;

        int better = 0;
        if (best_i < 0)
            better = 1;
        else if (job->late_arm && n > 0 &&
                 strcmp(folders[i].path, job->start_dir) == 0 &&
                 strcmp(folders[best_i].path, job->start_dir) != 0)
            better = 1;
        else if (n > best_n &&
                 (!(job->late_arm &&
                    strcmp(folders[best_i].path, job->start_dir) == 0) ||
                  best_n <= 0))
            better = 1;

        if (better)
        {
            best_i = i;
            best_n = n;
        }
    }

    if (best_i < 0 || best_n <= 0)
    {
        tl_set_status("no new frames");
        tl_state = TL_STATE_DONE;
        return;
    }

    f = &folders[best_i];
    int n = best_n;

    tl_folder_baseline_t* chosen_start = tl_find_start_folder(job, f->name);
    int uncertain = (!chosen_start) ||
                    (job->late_arm &&
                     strcmp(f->path, job->start_dir) == 0);

    if (uncertain && expected <= 0 && n > 20)
    {
        tl_set_status("no shot count; refusing to guess");
        tl_state = TL_STATE_ERROR;
        TL_EVENT("after abort: no shot count for %s (%d files, baseline=%d)",
                 f->path, f->count, chosen_start ? chosen_start->max_fn : -1);
        return;
    }

    if (f->prefix[0])
        snprintf(job->input_prefix, sizeof(job->input_prefix), "%s",
                 f->prefix);

    snprintf(job->input_dir, sizeof(job->input_dir), "%s", f->path);
    if (job->output_same)
        snprintf(job->output_dir, sizeof(job->output_dir), "%s", f->path);

    /* Collect the real file numbers instead of assuming a contiguous range. */
    int nn = tl_collect_jpegs(f->path, f->prefix, tl_after_nums,
                              TL_AFTER_MAX_LIST, NULL, 0);
    if (nn <= 0)
    {
        tl_set_status("no JPEGs found");
        tl_state = TL_STATE_DONE;
        return;
    }

    int first = 0;
    if (uncertain)
    {
        int take = n;
        if (take > nn)
            take = nn;
        first = nn - take;
    }
    else
    {
        int base = chosen_start ? chosen_start->max_fn : -1;
        first = nn;
        for (int k = 0; k < nn; k++)
        {
            int diff = MOD(tl_after_nums[k] - base, 10000);
            if (diff > 0 && diff < 5000)
            {
                first = k;
                break;
            }
        }
        if (first >= nn)
        {
            tl_set_status("no new frames");
            tl_state = TL_STATE_DONE;
            return;
        }
    }

    int count = nn - first;

    if (folders_with_new > 1)
        TL_EVENT("after warning: new files in %d folders; using %s",
                 folders_with_new, f->path);

    TL_EVENT("after selected %s/%s files=%d count=%d first=%04d last=%04d shots=%d expected=%d late=%d",
             f->path, job->input_prefix, count, nn,
             tl_after_nums[first], tl_after_nums[nn - 1],
             job->shots, expected, job->late_arm);

    tl_run_after_files(job, tl_after_nums + first, count);
}

/* Manual source: convert every JPEG in the selected folder. */
void tl_run_after_manual(tl_job_t* job)
{
    if (!job || !job->input_dir[0])
    {
        tl_set_status("no stills folder");
        tl_state = TL_STATE_ERROR;
        return;
    }

    char prefix[TL_MAX_PREFIX];
    snprintf(prefix, sizeof(prefix), "%s", job->input_prefix);

    int nn = tl_collect_jpegs(job->input_dir, prefix, tl_after_nums,
                              TL_AFTER_MAX_LIST, prefix, sizeof(prefix));
    if (nn <= 0)
    {
        tl_set_status("no JPEGs in folder");
        tl_state = TL_STATE_ERROR;
        return;
    }

    snprintf(job->input_prefix, sizeof(job->input_prefix), "%s", prefix);

    TL_EVENT("manual folder %s prefix=%s files=%d",
             job->input_dir, job->input_prefix, nn);

    tl_run_after_files(job, tl_after_nums, nn);
}

/* ------------------------------------------------------------------------- */
/* Mode A: direct                                                            */
/* ------------------------------------------------------------------------- */

