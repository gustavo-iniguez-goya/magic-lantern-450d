/* Conversion worker and shared file helpers. */

#include "tl_video.h"

int tl_wait_file(const char* path, uint32_t* out_size, int timeout_ms)
{
    if (!path || !path[0] || !out_size || timeout_ms < 0)
        return 0;

    uint32_t prev = 0;
    uint32_t size = 0;
    int stable = 0;
    int t0 = get_ms_clock_value();

    while (1)
    {
        if (tl_shutdown || tl_cancel)
            return 0;

        if (!tl_wait_menu_closed())
            return 0;

        if (FIO_GetFileSize(path, &size) == 0 && size > 0)
        {
            if (size == prev)
                stable++;
            else
            {
                prev = size;
                stable = 0;
            }

            if (stable >= 1 &&
                (job_state_ready_to_take_pic() || stable >= 2))
            {
                *out_size = size;
                return 1;
            }
        }
        else
        {
            prev = 0;
            stable = 0;
        }

        if (get_ms_clock_value() - t0 > timeout_ms)
        {
            TL_TRACE("timeout waiting for %s", path);
            return 0;
        }

        msleep(100);
    }
}

void tl_check_first_dims(const tl_job_t* job)
{
    (void)job;

    if (tl_dims_checked || tl_frames_total < 1)
        return;

    tl_dims_checked = 1;

    if (!tl_last_frame_w || !tl_last_frame_h)
    {
        tl_dims_mismatch = 1;
        TL_TRACE("cannot parse first JPEG dimensions");
        return;
    }

    TL_TRACE("frame size check ok: %ux%u", tl_last_frame_w, tl_last_frame_h);
}

/* ------------------------------------------------------------------------- */
/* Mode B: after sequence                                                    */
/* ------------------------------------------------------------------------- */

void tl_worker_task(void* unused)
{
    tl_job_t job = tl_job;      /* private copy; poll may start no other job */

    TL_EVENT("worker start mode=%s base=%04d last=%04d shots=%d input=%s/%s",
             job.mode == TL_MODE_DIRECT ? "direct" : "after",
             job.baseline, job.last, job.shots,
             job.input_dir, job.input_prefix);

    /* Let the task settle before touching the card (the same precaution
     * mj_rec takes with its first FIO call from a new task). */
    msleep(200);

    if (tl_shutdown)
    {
        tl_worker_alive = 0;
        tl_worker_active = 0;
        return;
    }

    tl_copy_buf = fio_malloc(TL_COPY_BUF_SIZE);
    if (!tl_copy_buf)
    {
        tl_set_status("out of memory");
        tl_state = TL_STATE_ERROR;
        if (job.mode == TL_MODE_DIRECT)
            tl_direct_needs_post = 1;
    }
    else
    {
        if (job.mode == TL_MODE_DIRECT)
            tl_run_direct(&job);
        else if (job.mode == TL_MODE_MANUAL)
            tl_run_after_manual(&job);
        else
            tl_run_after_auto(&job);

        fio_free(tl_copy_buf);
        tl_copy_buf = 0;
    }

    tl_worker_alive = 0;
    tl_worker_active = 0;

    TL_EVENT("worker done state=%d frames=%d status=%s",
             tl_state, tl_frames_total, tl_status);
}

