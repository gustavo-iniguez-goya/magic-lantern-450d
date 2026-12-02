/* Path building, DCIM folder scanning and job setup. */

#include "tl_video.h"

void tl_make_input_path_ext(const tl_job_t* job, char* buf, int len,
                                   int fn, const char* ext)
{
    if (!job || !buf || len <= 0 || !ext)
    {
        if (buf && len > 0) buf[0] = 0;
        return;
    }

    int n = snprintf(buf, len, "%s/%s%04d.%s",
                     job->input_dir, job->input_prefix,
                     MOD(fn, 10000), ext);
    if (n < 0 || n >= len)
        buf[0] = 0;
}

void tl_make_input_path(const tl_job_t* job, char* buf, int len, int fn)
{
    tl_make_input_path_ext(job, buf, len, fn, "JPG");
}

static int tl_parse_jpeg_name(const char* name, const char* prefix, int* fn)
{
    if (!name || !prefix || !fn)
        return 0;

    int plen = strlen(prefix);
    int n = strlen(name);

    if (plen <= 0 || n != plen + 8)
        return 0;
    if (strncmp(name, prefix, plen) != 0)
        return 0;

    int value = 0;
    for (int i = 0; i < 4; i++)
    {
        char c = name[plen + i];
        if (c < '0' || c > '9')
            return 0;
        value = value * 10 + (c - '0');
    }

    if (name[plen + 4] != '.')
        return 0;

    const char* ext = name + plen + 5;
    if ((ext[0] != 'J' && ext[0] != 'j') ||
        (ext[1] != 'P' && ext[1] != 'p') ||
        (ext[2] != 'G' && ext[2] != 'g'))
        return 0;

    *fn = value;
    return 1;
}

/* Accept any Canon JPEG name ending in four digits + .JPG.  This is used when
 * get_file_prefix() returns a stale/invalid value (observed ". *s" on this
 * port).  Returns the actual prefix as well. */
static int tl_parse_jpeg_name_generic(const char* name, int* fn,
                                      char* prefix, int prefix_len)
{
    if (!name || !fn)
        return 0;

    int n = strlen(name);
    if (n < 9)                  /* at least one prefix char + NNNN.JPG */
        return 0;

    if (name[n - 4] != '.')
        return 0;

    char e0 = name[n - 3];
    char e1 = name[n - 2];
    char e2 = name[n - 1];
    if ((e0 != 'J' && e0 != 'j') ||
        (e1 != 'P' && e1 != 'p') ||
        (e2 != 'G' && e2 != 'g'))
        return 0;

    int digit_pos = n - 8;
    if (digit_pos < 1)
        return 0;

    int value = 0;
    for (int i = 0; i < 4; i++)
    {
        char c = name[digit_pos + i];
        if (c < '0' || c > '9')
            return 0;
        value = value * 10 + (c - '0');
    }

    if (prefix && prefix_len > 0)
    {
        if (digit_pos >= prefix_len)
            return 0;
        memcpy(prefix, name, digit_pos);
        prefix[digit_pos] = 0;
    }

    *fn = value;
    return 1;
}

/* Scan dir for NNNN.JPG files.  The preferred prefix is tried first; if it
 * yields nothing, the scanner falls back to a generic name parser and reports
 * the prefix actually found on the card. */
static int tl_scan_jpegs(const char* dir, const char* prefix,
                         int* min_fn, int* max_fn, int* count,
                         char* found_prefix, int found_prefix_len,
                         int* list, int list_max, int* list_count)
{
    if (!dir || !min_fn || !max_fn || !count)
        return 0;

    *min_fn = 0;
    *max_fn = 0;
    *count = 0;
    if (list_count)
        *list_count = 0;
    if (found_prefix && found_prefix_len > 0)
        found_prefix[0] = 0;

    if (!tl_wait_menu_closed())
        return 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(dir, &file);
    if (IS_ERROR(dirent) || !dirent)
        return 0;

    int exact_count = 0, exact_min = 0, exact_max = 0;
    int generic_count = 0, generic_min = 0, generic_max = 0;
    int list_n = 0;
    char generic_prefix[TL_MAX_PREFIX] = "";

    do
    {
        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (file.mode & ATTR_DIRECTORY)
            continue;

        int fn = 0;

        if (prefix && prefix[0] &&
            tl_parse_jpeg_name(file.name, prefix, &fn))
        {
            if (exact_count == 0 || fn < exact_min)
                exact_min = fn;
            if (exact_count == 0 || fn > exact_max)
                exact_max = fn;
            exact_count++;
            if (list && list_n < list_max)
                list[list_n++] = fn;
            continue;
        }

        char pfx[TL_MAX_PREFIX];
        if (!tl_parse_jpeg_name_generic(file.name, &fn, pfx, sizeof(pfx)))
            continue;

        if (generic_count > 0 && strcmp(pfx, generic_prefix) != 0)
            continue;           /* mixed prefixes; keep the first one */

        if (generic_count == 0)
            snprintf(generic_prefix, sizeof(generic_prefix), "%s", pfx);

        if (generic_count == 0 || fn < generic_min)
            generic_min = fn;
        if (generic_count == 0 || fn > generic_max)
            generic_max = fn;
        generic_count++;
        if ((!prefix || !prefix[0]) && list && list_n < list_max)
            list[list_n++] = fn;
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    if (exact_count > 0)
    {
        *min_fn = exact_min;
        *max_fn = exact_max;
        *count = exact_count;
        if (found_prefix && found_prefix_len > 0)
            snprintf(found_prefix, found_prefix_len, "%s", prefix);
    }
    else if (generic_count > 0)
    {
        *min_fn = generic_min;
        *max_fn = generic_max;
        *count = generic_count;
        if (found_prefix && found_prefix_len > 0)
            snprintf(found_prefix, found_prefix_len, "%s", generic_prefix);
        TL_TRACE("generic JPEG prefix in %s: %s", dir, generic_prefix);
    }

    if (list_count)
        *list_count = list_n;

    return *count;
}

/* Collect the actual JPEG numbers in one folder.  Unlike a numeric range,
 * this copes with gaps in Canon's file numbering (observed 9089 -> 9285). */
int tl_collect_jpegs(const char* dir, const char* prefix,
                     int* out, int max_out,
                     char* found_prefix, int found_prefix_len)
{
    if (!out || max_out <= 0)
        return 0;

    int min_fn = 0, max_fn = 0, count = 0;
    int list_n = 0;
    char pfx[TL_MAX_PREFIX];

    int n = tl_scan_jpegs(dir, prefix, &min_fn, &max_fn, &count,
                          pfx, sizeof(pfx), out, max_out, &list_n);
    if (n <= 0 || list_n <= 0)
        return 0;

    if (found_prefix && found_prefix_len > 0)
        snprintf(found_prefix, found_prefix_len, "%s", pfx);

    count = list_n;

    /* Sort ascending; the direct/after workers walk this list in order. */
    for (int i = 1; i < count; i++)
    {
        int v = out[i];
        int j = i - 1;
        while (j >= 0 && out[j] > v)
        {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = v;
    }

    return count;
}

/* List DCIM folders that contain JPEGs, newest first.  Used by the manual
 * "Folder" source. */
static int tl_scan_dcim(const char* prefix, tl_folder_info_t* out, int max_out);

int tl_scan_folders(tl_folder_info_t* out, int max_out)
{
    return tl_scan_dcim("", out, max_out);
}

static int tl_scan_dcim(const char* prefix, tl_folder_info_t* out, int max_out)
{
    int n = 0;

    if (!prefix || !out || max_out <= 0 || !tl_wait_menu_closed())
        return 0;

    char root[32];
    if (snprintf(root, sizeof(root), "%s:/%s", tl_drive_letter(), TL_OUT_DIR_DCIM) >=
        (int)sizeof(root))
        return 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(root, &file);
    if (IS_ERROR(dirent) || !dirent)
    {
        TL_TRACE("cannot open %s", root);
        return 0;
    }

    do
    {
        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (!(file.mode & ATTR_DIRECTORY))
            continue;

        char path[TL_MAX_PATH];
        if (snprintf(path, sizeof(path), "%s/%s", root, file.name) >=
            (int)sizeof(path))
            continue;

        int min_fn = 0, max_fn = 0, count = 0;
        char found_prefix[TL_MAX_PREFIX] = "";
        if (tl_scan_jpegs(path, prefix, &min_fn, &max_fn, &count,
                          found_prefix, sizeof(found_prefix), NULL, 0, NULL) && count > 0)
        {
            tl_folder_info_t info;
            snprintf(info.name, sizeof(info.name), "%s", file.name);
            snprintf(info.path, sizeof(info.path), "%s", path);
            snprintf(info.prefix, sizeof(info.prefix), "%s", found_prefix);
            info.count = count;
            info.min_fn = min_fn;
            info.max_fn = max_fn;

            int slot = -1;
            if (n < max_out)
            {
                slot = n++;
            }
            else
            {
                int lowest = 0;
                for (int i = 1; i < n; i++)
                    if (out[i].max_fn < out[lowest].max_fn)
                        lowest = i;
                if (info.max_fn > out[lowest].max_fn)
                    slot = lowest;
            }

            if (slot >= 0)
                out[slot] = info;
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    /* Highest file number first. */
    for (int i = 1; i < n; i++)
    {
        tl_folder_info_t t = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].max_fn < t.max_fn)
        {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = t;
    }

    return n;
}

tl_folder_baseline_t* tl_find_start_folder(tl_job_t* job, const char* name)
{
    if (!job || !name)
        return 0;

    int count = job->start_folder_count;
    if (count > TL_MAX_DCIM_FOLDERS)
        count = TL_MAX_DCIM_FOLDERS;

    for (int i = 0; i < count; i++)
    {
        if (strcmp(job->start_folders[i].name, name) == 0)
            return &job->start_folders[i];
    }
    return 0;
}

tl_proc_folder_t* tl_proc_get(tl_proc_folder_t* proc, int* count,
                                     const char* name, int initial_last)
{
    if (!proc || !count || !name)
        return 0;

    for (int i = 0; i < *count; i++)
    {
        if (strcmp(proc[i].name, name) == 0)
            return &proc[i];
    }

    if (*count >= TL_MAX_DCIM_FOLDERS)
        return 0;

    tl_proc_folder_t* p = &proc[(*count)++];
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->last_fn = initial_last;
    return p;
}

/* get_dcim_dir() stays at 000CANON on this port even after Canon switches to
 * 100CANON.  Resolve the folder from the actual JPEG files instead.  This
 * function only scans; callers choose and set the input/output directory. */
tl_folder_info_t* tl_resolve_still_folder(tl_job_t* job,
                                                 tl_folder_info_t* folders,
                                                 int* folder_count)
{
    if (!job || !folders || !folder_count)
        return 0;

    int n = tl_scan_dcim(job->input_prefix, folders, TL_MAX_DCIM_FOLDERS);
    *folder_count = n;

    if (n <= 0)
        return 0;

    if (folders[0].prefix[0] &&
        strcmp(job->input_prefix, folders[0].prefix) != 0)
    {
        TL_EVENT("file prefix resolved: %s -> %s",
                 job->input_prefix, folders[0].prefix);
        snprintf(job->input_prefix, sizeof(job->input_prefix), "%s",
                 folders[0].prefix);
    }

    return &folders[0];
}

void tl_refresh_dirs(tl_job_t* job)
{
    /* Do not refresh the prefix from get_file_prefix(): it can be stale or
     * even invalid on this port.  The real prefix is discovered from the
     * JPEG filenames by tl_scan_dcim(). */
    (void)job;
}

/* is_dir() calls FIO_FindFirstEx() on the directory itself, which fails for
 * an empty directory on this port.  Check the parent's listing instead, so a
 * freshly created empty B:/DCIM/TIMELAPSES is recognised. */
static int tl_dir_exists(const char* path)
{
    if (!path || !path[0])
        return 0;

    char buf[TL_MAX_PATH];
    int n = snprintf(buf, sizeof(buf), "%s", path);
    if (n <= 0 || n >= (int)sizeof(buf))
        return 0;

    int len = n;
    while (len > 1 && buf[len - 1] == '/')
        buf[--len] = 0;

    /* Drive root ("B:" or "B:/") always exists. */
    if (len == 2 && buf[1] == ':')
        return 1;

    char* slash = strrchr(buf, '/');
    if (!slash)
        return 0;

    char* name = slash + 1;
    if (!name[0])
        return 1;

    int plen = (int)(slash - buf);
    char parent[TL_MAX_PATH];
    if (plen <= 0 || plen >= (int)sizeof(parent))
        return 0;

    memcpy(parent, buf, plen);
    parent[plen] = 0;

    if (plen == 2 && parent[1] == ':')
    {
        parent[2] = '/';
        parent[3] = 0;
    }

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(parent, &file);
    if (IS_ERROR(dirent) || !dirent)
        return 0;

    int found = 0;
    do
    {
        file.name[sizeof(file.name) - 1] = 0;
        if ((file.mode & ATTR_DIRECTORY) &&
            strcasecmp(file.name, name) == 0)
        {
            found = 1;
            break;
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);
    return found;
}

/* Directory creation on this port:
 *  - FIO_CreateDirectory() is single-level and its result is unreliable for
 *    empty targets;
 *  - is_dir()/tl_dir_exists() can miss a newly created empty directory.
 *
 * Create a short probe file instead.  FIO_CreateFile() creates missing
 * parents recursively, and a successful create proves the directory exists
 * and is writable.  The probe is removed afterwards. */
static int tl_make_dir(const char* path)
{
    if (!path || !path[0])
        return 0;

    if (!tl_wait_menu_closed())
        return 0;

    char probe[TL_MAX_PATH];
    if (snprintf(probe, sizeof(probe), "%s/TLPROBE.TMP", path) >=
        (int)sizeof(probe))
        return 0;

    FILE* f = FIO_CreateFile(probe);
    if (!f)
    {
        TL_TRACE("cannot create dir %s", path);
        return 0;
    }

    FIO_CloseFile(f);
    FIO_RemoveFile(probe);
    TL_TRACE("dir ready: %s", path);
    return 1;
}

void tl_resolve_output_dir(char* out, int len, const char* input_dir)
{
    if (!out || len <= 0)
        return;

    const char* drive = tl_drive_letter();

    tl_output_fallback = 0;

    int n = -1;
    switch (tl_video_output_dir)
    {
        case TL_OUT_IDX_DCIM:
            n = snprintf(out, len, "%s:/%s", drive, TL_OUT_DIR_DCIM);
            break;
        case TL_OUT_IDX_VIDEO:
            n = snprintf(out, len, "%s:/%s", drive, TL_OUT_DIR_VIDEO);
            break;
        case TL_OUT_IDX_MLVIDEO:
            n = snprintf(out, len, "%s:/%s", drive, TL_OUT_DIR_MLVIDEO);
            break;
        case TL_OUT_IDX_TIMELAPSES:
        {
            /* DCIM/TIMELAPSES.  Use a root-level TIMELAPSES only when the
             * card has no DCIM folder (for example, a card formatted on a
             * PC); if DCIM exists but the child cannot be created, fall back
             * to the stills folder instead of creating a second dir. */
            char dcim[TL_MAX_PATH];
            char target[TL_MAX_PATH];
            int have_dcim = 0;

            target[0] = 0;

            if (snprintf(dcim, sizeof(dcim), "%s:/%s", drive, TL_OUT_DIR_DCIM) <
                (int)sizeof(dcim))
                have_dcim = tl_dir_exists(dcim);

            if (have_dcim)
            {
                if (snprintf(target, sizeof(target), "%s:/%s", drive, TL_OUT_DIR_TIMELAPSES) < (int)sizeof(target) &&
                    tl_make_dir(target))
                {
                    TL_EVENT("output dir %s", target);
                    snprintf(out, len, "%s", target);
                    return;
                }

                tl_output_fallback = 1;
                TL_EVENT("cannot create %s, falling back to %s",
                         target, input_dir ? input_dir : "");
                snprintf(out, len, "%s", input_dir ? input_dir : "");
                return;
            }

            if (snprintf(target, sizeof(target), "%s:/TIMELAPSES", drive) <
                    (int)sizeof(target) &&
                tl_make_dir(target))
            {
                TL_EVENT("DCIM missing, using %s", target);
                snprintf(out, len, "%s", target);
                return;
            }

            tl_output_fallback = 1;
            TL_EVENT("cannot create TIMELAPSES dir, falling back to %s",
                     input_dir ? input_dir : "");
            snprintf(out, len, "%s", input_dir ? input_dir : "");
            return;
        }
        default:
            snprintf(out, len, "%s", input_dir ? input_dir : "");
            return;
    }

    if (n < 0 || n >= len)
    {
        tl_output_fallback = 1;
        snprintf(out, len, "%s", input_dir ? input_dir : "");
        return;
    }

    if (!tl_make_dir(out))
    {
        tl_output_fallback = 1;
        TL_EVENT("cannot create output dir %s, falling back to %s",
                 out, input_dir ? input_dir : "");
        snprintf(out, len, "%s", input_dir ? input_dir : "");
    }
}

void tl_snapshot_job(tl_job_t* job, int mode, int baseline, int last)
{
    if (!job)
        return;

    memset(job, 0, sizeof(*job));

    job->mode = mode;
    job->baseline = MOD(baseline, 10000);
    job->last = MOD(last, 10000);
    job->fps = tl_video_get_fps();
    job->split_mb = tl_video_split_mb;
    job->short_interval = (mode == TL_MODE_DIRECT && get_interval_time() < 2);
    job->output_same = (tl_video_output_dir == 0);
    job->late_arm = (get_interval_count() > 0);

    const char* dcim = get_dcim_dir();
    snprintf(job->input_dir, sizeof(job->input_dir), "%s", dcim ? dcim : "");

    /* NOTE: "%.*s" is not supported by Canon's vsnprintf on this port;
     * copy the prefix with a bounded memcpy instead. */
    const char* pfx = tl_safe_file_prefix();
    int pfx_len = (int)strlen(pfx);
    if (pfx_len > TL_MAX_PREFIX - 1)
        pfx_len = TL_MAX_PREFIX - 1;
    memcpy(job->input_prefix, pfx, pfx_len);
    job->input_prefix[pfx_len] = 0;

    snprintf(job->start_dir, sizeof(job->start_dir), "%s", job->input_dir);

    tl_folder_info_t folders[TL_MAX_DCIM_FOLDERS];
    job->start_folder_count = tl_scan_dcim(job->input_prefix, folders,
                                           TL_MAX_DCIM_FOLDERS);

    for (int i = 0; i < job->start_folder_count &&
                    i < TL_MAX_DCIM_FOLDERS; i++)
    {
        tl_folder_baseline_t* b = &job->start_folders[i];
        snprintf(b->name, sizeof(b->name), "%s", folders[i].name);
        b->count = folders[i].count;
        b->max_fn = folders[i].max_fn;
        TL_TRACE("dcim start folder %s count=%d max=%04d",
                 folders[i].path, folders[i].count, folders[i].max_fn);
    }

    if (job->start_folder_count > 0)
    {
        snprintf(job->start_dir, sizeof(job->start_dir), "%s",
                 folders[0].path);
        job->start_max_fn = folders[0].max_fn;
        job->start_count = folders[0].count;

        if (folders[0].prefix[0])
            snprintf(job->input_prefix, sizeof(job->input_prefix), "%s",
                     folders[0].prefix);
    }
    else
    {
        job->start_max_fn = 0;
        job->start_count = 0;
    }

    tl_resolve_output_dir(job->output_dir, sizeof(job->output_dir),
                          job->start_dir);

    TL_EVENT("job mode=%s base=%04d last=%04d fps=%d split=%d short=%d late=%d",
             mode == TL_MODE_DIRECT ? "direct" : "after",
             job->baseline, job->last, job->fps,
             job->split_mb, job->short_interval, job->late_arm);
    TL_EVENT("in=%s/%s out=%s start_folders=%d start=%s count=%d max=%04d same=%d",
             job->input_dir, job->input_prefix, job->output_dir,
             job->start_folder_count, job->start_dir,
             job->start_count, job->start_max_fn, job->output_same);
}
