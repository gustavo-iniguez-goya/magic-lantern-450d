/* Split output sequence: opens TL_xxxx.AVI parts and appends frames. */

#include "tl_video.h"

#define TL_MAX_PARTS                1000
#define TL_OUTPUT_FRAME_INITIAL     256
#define TL_OUTPUT_FRAME_MAX         8192

static void tl_output_path(const char* dir, int base_fn, int part,
                           char* buf, int len)
{
    if (!dir || !buf || len <= 0)
    {
        if (buf && len > 0) buf[0] = 0;
        return;
    }

    int n;
    if (part <= 1)
        n = snprintf(buf, len, "%s/TL_%04d.AVI", dir, base_fn);
    else
        n = snprintf(buf, len, "%s/TL_%04d_%d.AVI", dir, base_fn, part);

    if (n < 0 || n >= len)
        buf[0] = 0;
}

static char* tl_output_frame_slot(tl_output_t* out, uint32_t index)
{
    if (!out || !out->frame_paths || index >= out->frame_cap)
        return 0;
    return out->frame_paths + index * TL_MAX_PATH;
}

static void tl_output_frame_add(tl_output_t* out, const char* path,
                                uint32_t jpeg_size)
{
    if (!out || !out->track_frames || !path || !path[0])
        return;

    if (out->frame_count >= out->frame_cap)
    {
        if (out->frame_cap >= TL_OUTPUT_FRAME_MAX)
        {
            TL_EVENT("delete stills: frame list full");
            out->track_frames = 0;
            return;
        }

        uint32_t new_cap = out->frame_cap
                         ? out->frame_cap * 2
                         : TL_OUTPUT_FRAME_INITIAL;
        if (new_cap > TL_OUTPUT_FRAME_MAX)
            new_cap = TL_OUTPUT_FRAME_MAX;

        char* p = malloc((size_t)new_cap * TL_MAX_PATH);
        if (!p)
        {
            TL_EVENT("delete stills: frame list allocation failed");
            out->track_frames = 0;
            return;
        }

        if (out->frame_paths)
        {
            memcpy(p, out->frame_paths,
                   (size_t)out->frame_count * TL_MAX_PATH);
            free(out->frame_paths);
        }

        out->frame_paths = p;
        out->frame_cap = new_cap;
    }

    char* slot = tl_output_frame_slot(out, out->frame_count);
    if (!slot)
        return;

    snprintf(slot, TL_MAX_PATH, "%s", path);
    out->frame_count++;
    out->frame_bytes += jpeg_size;
}

static void tl_output_frame_delete(tl_output_t* out)
{
    if (!out || !out->delete_frames || !out->frame_paths ||
        out->frame_count == 0)
    {
        if (out)
            out->frame_count = 0;
        return;
    }

    if (!tl_wait_menu_closed())
        return;

    int deleted = 0;
    int failed = 0;

    for (uint32_t i = 0; i < out->frame_count; i++)
    {
        char* path = tl_output_frame_slot(out, i);
        if (!path || !path[0])
            continue;

        if (FIO_RemoveFile(path) == 0)
            deleted++;
        else
            failed++;
    }

    TL_EVENT("delete stills: %d deleted, %d failed", deleted, failed);
    out->frame_count = 0;
    out->frame_bytes = 0;
}

void tl_output_delete_frames(tl_output_t* out)
{
    tl_output_frame_delete(out);
}

void tl_output_free(tl_output_t* out)
{
    if (!out)
        return;

    free(out->frame_paths);
    out->frame_paths = 0;
    out->frame_cap = 0;
    out->frame_count = 0;
    out->frame_bytes = 0;
    out->track_frames = 0;
    out->delete_frames = 0;
    out->delete_mode = TL_DELETE_OFF;
}

static int tl_output_first_free_part(const char* dir, int base_fn)
{
    if (!dir || !dir[0])
        return TL_MAX_PARTS;

    char path[TL_MAX_PATH];

    for (int part = 1; part < TL_MAX_PARTS; part++)
    {
        tl_output_path(dir, base_fn, part, path, sizeof(path));
        if (!path[0])
            continue;
        if (!is_file(path))
            return part;
    }

    return TL_MAX_PARTS;
}

void tl_output_init(tl_output_t* out, const tl_job_t* job, int first_fn)
{
    if (!out)
        return;

    memset(out, 0, sizeof(*out));
    if (!job)
        return;

    if (!tl_wait_menu_closed())
        return;

    out->job = job;
    if (snprintf(out->dir, sizeof(out->dir), "%s", job->output_dir) >=
        (int)sizeof(out->dir))
        out->dir[0] = 0;

    out->base_fn = MOD(first_fn, 10000);
    out->part = tl_output_first_free_part(out->dir, out->base_fn);

    out->delete_mode = tl_video_delete_stills;
    out->delete_frames = (out->delete_mode != TL_DELETE_OFF);

    if (out->delete_frames && out->delete_mode != TL_DELETE_IMMEDIATE)
    {
        out->frame_paths = malloc((size_t)TL_OUTPUT_FRAME_INITIAL *
                                  TL_MAX_PATH);
        if (out->frame_paths)
        {
            out->frame_cap = TL_OUTPUT_FRAME_INITIAL;
            out->track_frames = 1;
        }
        else
        {
            TL_EVENT("delete stills: cannot allocate frame list");
            out->delete_frames = 0;
        }
    }

    TL_TRACE("output base=TL_%04d first_part=%d dir=%s delete=%d",
             out->base_fn, out->part, out->dir, out->delete_frames);
}

tl_avi_t* tl_output_open(tl_output_t* out)
{
    if (!out || !out->job || !out->dir[0])
        return 0;

    char path[TL_MAX_PATH];
    tl_output_path(out->dir, out->base_fn, out->part, path, sizeof(path));
    if (!path[0])
        return 0;

    snprintf(out->current_path, sizeof(out->current_path), "%s", path);

    tl_avi_t* avi = tl_avi_create(path, out->job->fps);
    if (!avi)
        return 0;

    return avi;
}

static tl_avi_t* tl_output_next_part(tl_output_t* out)
{
    if (!out || !out->job || !out->dir[0])
        return 0;

    if (!tl_wait_menu_closed())
        return 0;

    for (int tries = 0; tries < TL_MAX_PARTS; tries++)
    {
        out->part++;
        if (out->part >= TL_MAX_PARTS)
            return 0;

        char path[TL_MAX_PATH];
        tl_output_path(out->dir, out->base_fn, out->part, path, sizeof(path));
        if (!path[0])
            continue;
        if (is_file(path))
            continue;

        snprintf(out->current_path, sizeof(out->current_path), "%s", path);
        return tl_avi_create(path, out->job->fps);
    }

    return 0;
}

int tl_output_append(tl_output_t* out, tl_avi_t** pavi,
                            const char* path, uint32_t jpeg_size, int direct)
{
    if (!out || !out->job || !pavi || !path || !path[0])
        return TL_APPEND_ERROR;

    tl_avi_t* avi = *pavi;
    if (!avi)
        return TL_APPEND_ERROR;

    uint32_t split = tl_video_split_bytes(out->job->split_mb);
    uint32_t limit = split ? split : TL_SAFE_LIMIT_BYTES;

    if (tl_avi_frames(avi) > 0)
    {
        unsigned long long index_need =
            8 + (unsigned long long)(tl_avi_frames(avi) + 1) * 16;
        unsigned long long need = (unsigned long long)tl_avi_file_size(avi) +
                                  8 + jpeg_size + (jpeg_size & 1) +
                                  index_need;
        if (need > limit)
        {
            char last_path[TL_MAX_PATH];
            if (snprintf(last_path, sizeof(last_path), "%s", tl_avi_path(avi)) >=
                (int)sizeof(last_path))
                last_path[0] = 0;

            uint32_t frames = tl_avi_frames(avi);
            int finish_ok = tl_avi_finish(avi);

            *pavi = 0;

            if (frames == 0 && last_path[0])
                FIO_RemoveFile(last_path);

            if (!finish_ok)
            {
                tl_set_status("cannot finalize AVI");
                return TL_APPEND_ERROR;
            }

            /* The part is closed with its index/header.  Only now is it safe
             * to remove the source JPEGs that were appended to it. */
            tl_output_frame_delete(out);

            if (!split)
            {
                tl_set_status("stopped at 1.9 GB (no split)");
                return TL_APPEND_LIMIT;
            }

            avi = tl_output_next_part(out);
            if (!avi)
            {
                tl_set_status("cannot open split part");
                return TL_APPEND_ERROR;
            }
            *pavi = avi;
        }
    }

    int r = tl_avi_append_jpeg(avi, path, jpeg_size, direct);
    if (r == TL_APPEND_OK)
    {
        tl_frames_total++;

        if (out->delete_frames)
        {
            if (out->delete_mode == TL_DELETE_IMMEDIATE)
            {
                /* Keep a partially playable header when deleting before
                 * finalization (every frame is too expensive). */
                if ((tl_frames_total % 10) == 0)
                    tl_avi_flush_header(avi);

                if (tl_wait_menu_closed() && FIO_RemoveFile(path) != 0)
                    TL_EVENT("delete stills failed: %s", path);
            }
            else
            {
                tl_output_frame_add(out, path, jpeg_size);
                if (out->delete_mode == TL_DELETE_CHUNK &&
                    out->frame_bytes >= TL_DELETE_CHUNK_BYTES)
                {
                    tl_avi_flush_header(avi);
                    tl_output_frame_delete(out);
                }
            }
        }
    }

    return r;
}



