/* DCIM scanning, sequence baselines and manual scan selection. */

#include "bolt_det.h"

/* Accept Canon stills ending in four digits + .JPG or .CR2.  get_file_prefix()
 * can return a stale or invalid value (". *s" was observed on this port), so
 * the real prefix is extracted from the filenames on the card. */
static int bolt_parse_image_name(const char* name, int* fn,
                                 char* prefix, int prefix_len, int* is_raw)
{
    if (!name || !fn)
        return 0;

    int n = strlen(name);
    if (n < 9)
        return 0;

    if (name[n - 4] != '.')
        return 0;

    char e0 = name[n - 3];
    char e1 = name[n - 2];
    char e2 = name[n - 1];
    int raw = 0;

    if ((e0 == 'J' || e0 == 'j') &&
        (e1 == 'P' || e1 == 'p') &&
        (e2 == 'G' || e2 == 'g'))
    {
        raw = 0;
    }
    else if ((e0 == 'C' || e0 == 'c') &&
             (e1 == 'R' || e1 == 'r') &&
             e2 == '2')
    {
        raw = 1;
    }
    else
    {
        return 0;
    }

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

    if (is_raw)
        *is_raw = raw;

    *fn = value;
    return 1;
}

/* Scan one folder for unique image numbers.  A number may have both a .JPG
 * and a .CR2; the count/min/max describe the union, while collection prefers
 * the JPEG. */
static int bolt_scan_images(const char* dir,
                            int* min_fn, int* max_fn, int* count,
                            char* found_prefix, int found_prefix_len)
{
    if (!dir || !min_fn || !max_fn || !count)
        return 0;

    *min_fn = 0;
    *max_fn = 0;
    *count = 0;
    if (found_prefix && found_prefix_len > 0)
        found_prefix[0] = 0;

    if (!bolt_wait_menu_closed())
        return 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(dir, &file);
    if (IS_ERROR(dirent) || !dirent)
        return 0;

    int jpg_count = 0, jpg_min = 0, jpg_max = 0;
    int raw_count = 0, raw_min = 0, raw_max = 0;
    int first = 0;
    char generic_prefix[BOLT_MAX_PREFIX] = "";

    do
    {
        if (bolt_shutdown)
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (file.mode & ATTR_DIRECTORY)
            continue;

        int fn = 0;
        int is_raw = 0;
        char pfx[BOLT_MAX_PREFIX];

        if (!bolt_parse_image_name(file.name, &fn, pfx, sizeof(pfx), &is_raw))
            continue;

        if (first > 0 && strcmp(pfx, generic_prefix) != 0)
            continue;               /* mixed prefixes; keep the first one */

        if (first == 0)
        {
            first = 1;
            snprintf(generic_prefix, sizeof(generic_prefix), "%s", pfx);
        }

        if (is_raw)
        {
            if (raw_count == 0 || fn < raw_min)
                raw_min = fn;
            if (raw_count == 0 || fn > raw_max)
                raw_max = fn;
            raw_count++;
        }
        else
        {
            if (jpg_count == 0 || fn < jpg_min)
                jpg_min = fn;
            if (jpg_count == 0 || fn > jpg_max)
                jpg_max = fn;
            jpg_count++;
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    int total = jpg_count > raw_count ? jpg_count : raw_count;

    if (total > 0)
    {
        *min_fn = 9999;
        *max_fn = 0;

        if (jpg_count > 0)
        {
            if (jpg_min < *min_fn) *min_fn = jpg_min;
            if (jpg_max > *max_fn) *max_fn = jpg_max;
        }
        if (raw_count > 0)
        {
            if (raw_min < *min_fn) *min_fn = raw_min;
            if (raw_max > *max_fn) *max_fn = raw_max;
        }

        *count = total;

        if (found_prefix && found_prefix_len > 0)
            snprintf(found_prefix, found_prefix_len, "%s", generic_prefix);

        BOLT_TRACE("image prefix in %s: %s jpg=%d raw=%d",
                   dir, generic_prefix, jpg_count, raw_count);
    }

    return *count;
}

static uint32_t bolt_folder_number(const char* name)
{
    uint32_t value = 0;
    int digits = 0;

    if (!name)
        return 0;

    while (name[digits] >= '0' && name[digits] <= '9' && digits < 9)
    {
        value = value * 10 + (uint32_t)(name[digits] - '0');
        digits++;
    }

    return digits ? value : 0;
}

/* Newest first.  The numeric folder prefix is the reliable order: Canon
 * restarts the file number at 0001 when it rolls from 100CANON to 101CANON,
 * so max_fn alone would make the old folder look newer. */
static int bolt_folder_is_newer(const bolt_folder_info_t* a,
                                const bolt_folder_info_t* b)
{
    if (!a || !b)
        return 0;

    uint32_t na = bolt_folder_number(a->name);
    uint32_t nb = bolt_folder_number(b->name);

    if (na != nb)
        return na > nb;
    if (a->max_fn != b->max_fn)
        return a->max_fn > b->max_fn;
    return strcmp(a->name, b->name) > 0;
}

/* ------------------------------------------------------------------------- */
/* directory picker cache                                                    */
/* ------------------------------------------------------------------------- */

static char bolt_dcim_dir_names[BOLT_MAX_FOLDERS][BOLT_MAX_DIR_NAME];
static volatile int bolt_dcim_dirs_count;

int bolt_dcim_dir_count(void)
{
    return bolt_dcim_dirs_count;
}

const char* bolt_dcim_dir_name(int index)
{
    if (index < 0 || index >= bolt_dcim_dirs_count ||
        index >= BOLT_MAX_FOLDERS)
        return 0;

    return bolt_dcim_dir_names[index];
}

int bolt_dcim_dir_path(int index, char* out, int len)
{
    if (!out || len <= 0)
        return 0;

    out[0] = 0;

    const char* name = bolt_dcim_dir_name(index);
    if (!name || !name[0])
        return 0;

    int n = snprintf(out, len, "%s:/DCIM/%s", bolt_drive_letter(), name);
    if (n < 0 || n >= len)
    {
        out[0] = 0;
        return 0;
    }

    return 1;
}

int bolt_selected_dcim_dir_path(char* out, int len)
{
    return bolt_dcim_dir_path(bolt_det_folder_index, out, len);
}

/* Some directory listings pad names with spaces or include a trailing slash. */
static void bolt_trim_dir_name(char* name)
{
    if (!name)
        return;

    int n = strlen(name);
    while (n > 0 && (name[n - 1] == ' ' || name[n - 1] == '/'))
        name[--n] = 0;
}

/* Some VxWorks FAT builds report directory entries with mode 0x22 instead of
 * ATTR_DIRECTORY.  Canon folder names always start with three digits, so use
 * that as a fallback when the directory bit is missing. */
static int bolt_looks_like_folder(const char* name)
{
    if (!name || strlen(name) < 4)
        return 0;

    if (strchr(name, '.'))
        return 0;

    return name[0] >= '0' && name[0] <= '9' &&
           name[1] >= '0' && name[1] <= '9' &&
           name[2] >= '0' && name[2] <= '9';
}

static int bolt_dir_is_newer(const char* a, const char* b)
{
    uint32_t na = bolt_folder_number(a);
    uint32_t nb = bolt_folder_number(b);

    if (na != nb)
        return na > nb;
    return strcmp(a, b) > 0;
}

/* Lightweight list of the directories under B:/DCIM for the folder pickbox.
 * Only directory entries are read here; the image scan stays in
 * bolt_scan_dcim().  The menu cannot call this (no card I/O from the menu
 * path); the poll task refreshes the cache when the menu is closed. */
int bolt_refresh_dcim_dirs(void)
{
    if (!bolt_wait_menu_closed())
        return BOLT_SCAN_ERR_DCIM;

    char keep[BOLT_MAX_DIR_NAME] = "";
    if (bolt_det_folder_index >= 0 &&
        bolt_det_folder_index < bolt_dcim_dirs_count &&
        bolt_det_folder_index < BOLT_MAX_FOLDERS)
    {
        snprintf(keep, sizeof(keep), "%s",
                 bolt_dcim_dir_names[bolt_det_folder_index]);
    }

    char root[32];
    int root_len = snprintf(root, sizeof(root), "%s:/DCIM",
                            bolt_drive_letter());
    if (root_len < 0 || root_len >= (int)sizeof(root))
        return BOLT_SCAN_ERR_DCIM;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(root, &file);
    if (IS_ERROR(dirent) || !dirent)
    {
        BOLT_TRACE("cannot open %s", root);
        bolt_dcim_dirs_count = 0;
        bolt_det_folder_index = 0;
        return BOLT_SCAN_ERR_DCIM;
    }

    char names[BOLT_MAX_FOLDERS][BOLT_MAX_DIR_NAME];
    int n = 0;

    do
    {
        if (bolt_shutdown)
            break;

        file.name[sizeof(file.name) - 1] = 0;
        bolt_trim_dir_name(file.name);

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;

        int is_dir = (file.mode & ATTR_DIRECTORY) ||
                     ((file.mode & 0x22) == 0x22) ||
                     bolt_looks_like_folder(file.name);
        if (!is_dir)
            continue;

        int duplicate = 0;
        for (int i = 0; i < n; i++)
        {
            if (strcmp(names[i], file.name) == 0)
            {
                duplicate = 1;
                break;
            }
        }
        if (duplicate)
            continue;

        char name[BOLT_MAX_DIR_NAME];
        if (strlen(file.name) >= sizeof(name))
        {
            BOLT_TRACE("folder name too long: %s", file.name);
            continue;
        }
        snprintf(name, sizeof(name), "%s", file.name);

        int slot = -1;
        if (n < BOLT_MAX_FOLDERS)
        {
            slot = n++;
        }
        else
        {
            /* Keep the newest folders; discard the oldest one. */
            int oldest = 0;
            for (int i = 1; i < n; i++)
                if (bolt_dir_is_newer(names[oldest], names[i]))
                    oldest = i;
            if (bolt_dir_is_newer(name, names[oldest]))
                slot = oldest;
        }

        if (slot >= 0)
        {
            memcpy(names[slot], name, sizeof(names[slot]));
            names[slot][BOLT_MAX_DIR_NAME - 1] = 0;
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    if (bolt_shutdown)
        return BOLT_SCAN_ERR_ABORTED;

    for (int i = 1; i < n; i++)
    {
        char t[BOLT_MAX_DIR_NAME];
        memcpy(t, names[i], sizeof(t));

        int j = i - 1;
        while (j >= 0 && !bolt_dir_is_newer(names[j], t))
        {
            memcpy(names[j + 1], names[j], sizeof(names[j + 1]));
            j--;
        }
        memcpy(names[j + 1], t, sizeof(t));
    }

    for (int i = 0; i < n; i++)
    {
        memcpy(bolt_dcim_dir_names[i], names[i], sizeof(names[i]));
        bolt_dcim_dir_names[i][BOLT_MAX_DIR_NAME - 1] = 0;
    }
    bolt_dcim_dirs_count = n;

    int index = bolt_det_folder_index;
    if (index < 0 || index >= n)
        index = 0;

    if (keep[0])
    {
        int found = 0;
        for (int i = 0; i < n; i++)
        {
            if (strcmp(bolt_dcim_dir_names[i], keep) == 0)
            {
                index = i;
                found = 1;
                break;
            }
        }
        if (!found)
            index = 0;
    }
    bolt_det_folder_index = index;

    BOLT_TRACE("DCIM dirs=%d selected=%d", n, bolt_det_folder_index);

    return n;
}

/* Scan all folders under B:/DCIM and return those with JPG/CR2 stills,
 * newest first. */
static int bolt_scan_dcim(bolt_folder_info_t* out, int max_out)
{
    int n = 0;

    if (!out || max_out <= 0 || !bolt_wait_menu_closed())
        return 0;

    char root[32];
    int root_len = snprintf(root, sizeof(root), "%s:/DCIM",
                            bolt_drive_letter());
    if (root_len < 0 || root_len >= (int)sizeof(root))
        return 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(root, &file);
    if (IS_ERROR(dirent) || !dirent)
    {
        BOLT_TRACE("cannot open %s", root);
        return 0;
    }

    do
    {
        if (bolt_shutdown)
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (!(file.mode & ATTR_DIRECTORY))
            continue;

        char path[BOLT_MAX_PATH];
        int path_len = snprintf(path, sizeof(path), "%s/%s",
                                root, file.name);
        if (path_len < 0 || path_len >= (int)sizeof(path))
            continue;

        int min_fn = 0, max_fn = 0, count = 0;
        char found_prefix[BOLT_MAX_PREFIX] = "";
        if (bolt_scan_images(path, &min_fn, &max_fn, &count,
                             found_prefix, sizeof(found_prefix)) && count > 0)
        {
            bolt_folder_info_t info;
            memset(&info, 0, sizeof(info));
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
                /* Keep the newest folders; discard the oldest one. */
                int oldest = 0;
                for (int i = 1; i < n; i++)
                    if (bolt_folder_is_newer(&out[oldest], &out[i]))
                        oldest = i;
                if (bolt_folder_is_newer(&info, &out[oldest]))
                    slot = oldest;
            }

            if (slot >= 0)
                out[slot] = info;
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    for (int i = 1; i < n; i++)
    {
        bolt_folder_info_t t = out[i];
        int j = i - 1;
        while (j >= 0 && !bolt_folder_is_newer(&out[j], &t))
        {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = t;
    }

    return n;
}

static bolt_folder_baseline_t* bolt_find_baseline(bolt_job_t* job,
                                                  const char* name)
{
    if (!job || !name)
        return 0;

    int count = job->baseline_count;
    if (count > BOLT_MAX_FOLDERS)
        count = BOLT_MAX_FOLDERS;

    for (int i = 0; i < count; i++)
    {
        if (strcmp(job->baseline[i].name, name) == 0)
            return &job->baseline[i];
    }
    return 0;
}

static bolt_frame_t* bolt_frame_find(bolt_job_t* job, const char* folder,
                                     int fn)
{
    if (!job || !folder)
        return 0;

    for (int i = 0; i < job->count; i++)
    {
        if (job->frames[i].fn == fn &&
            strcmp(job->frames[i].folder, folder) == 0)
            return &job->frames[i];
    }
    return 0;
}

static int bolt_frame_set(bolt_frame_t* f, const char* dir, const char* folder,
                          const char* prefix, int fn, int is_raw)
{
    if (!f || !dir || !folder || !prefix)
        return 0;

    memset(f, 0, sizeof(*f));
    int path_len = snprintf(f->path, sizeof(f->path), "%s/%s%04d.%s",
                            dir, prefix, MOD(fn, 10000),
                            is_raw ? "CR2" : "JPG");
    if (path_len < 0 || path_len >= (int)sizeof(f->path))
    {
        f->path[0] = 0;
        return 0;
    }

    snprintf(f->folder, sizeof(f->folder), "%s", folder);
    snprintf(f->prefix, sizeof(f->prefix), "%s", prefix);
    f->fn = MOD(fn, 10000);
    f->is_raw = is_raw;
    return 1;
}

/* Add one image number, preferring a JPEG over the matching CR2. */
static int bolt_frame_add(bolt_job_t* job, const char* dir, const char* folder,
                          const char* prefix, int fn, int is_raw)
{
    if (!job || !dir || !folder || !prefix)
        return 0;

    bolt_frame_t* f = bolt_frame_find(job, folder, MOD(fn, 10000));

    if (f)
    {
        if (f->is_raw && !is_raw)
            return bolt_frame_set(f, dir, folder, prefix, fn, 0);
        return 0;
    }

    if (job->count >= BOLT_MAX_QUEUE)
    {
        job->truncated = 1;
        return 0;
    }

    f = &job->frames[job->count];
    if (!bolt_frame_set(f, dir, folder, prefix, fn, is_raw))
        return 0;

    job->count++;
    return 1;
}

static void bolt_frame_add_last(bolt_job_t* job, const char* dir,
                                const char* folder, const char* prefix,
                                int fn, int is_raw, int limit)
{
    if (!job || !dir || !folder || !prefix || limit <= 0)
        return;

    fn = MOD(fn, 10000);

    bolt_frame_t* existing = bolt_frame_find(job, folder, fn);
    if (existing)
    {
        if (existing->is_raw && !is_raw)
            bolt_frame_set(existing, dir, folder, prefix, fn, 0);
        return;
    }

    if (job->count < limit)
    {
        bolt_frame_add(job, dir, folder, prefix, fn, is_raw);
        return;
    }

    int lowest = 0;
    for (int i = 1; i < job->count; i++)
        if (job->frames[i].fn < job->frames[lowest].fn)
            lowest = i;

    if (fn < job->frames[lowest].fn)
        return;

    if (fn == job->frames[lowest].fn)
    {
        if (job->frames[lowest].is_raw && !is_raw)
            bolt_frame_set(&job->frames[lowest], dir, folder, prefix, fn, 0);
        return;
    }

    bolt_frame_set(&job->frames[lowest], dir, folder, prefix, fn, is_raw);
}

static int bolt_collect_range(bolt_job_t* job, const bolt_folder_info_t* folder,
                              int from_fn, int to_fn)
{
    if (!job || !folder || !folder->path[0])
        return 0;

    if (!bolt_wait_menu_closed())
        return 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(folder->path, &file);
    if (IS_ERROR(dirent) || !dirent)
        return 0;

    int added = 0;

    do
    {
        if (bolt_shutdown)
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (file.mode & ATTR_DIRECTORY)
            continue;

        int fn = 0;
        int is_raw = 0;
        char pfx[BOLT_MAX_PREFIX];
        if (!bolt_parse_image_name(file.name, &fn, pfx, sizeof(pfx), &is_raw))
            continue;
        if (fn < from_fn || fn > to_fn)
            continue;

        if (bolt_frame_add(job, folder->path, folder->name, pfx, fn, is_raw))
            added++;
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    return added;
}

/* Manual scan: the newest folder only, and only its last 'limit' stills even
 * if the directory listing order is not sorted. */
static int bolt_collect_last(bolt_job_t* job, const bolt_folder_info_t* folder,
                             int limit)
{
    if (!job || !folder || !folder->path[0] || limit <= 0)
        return 0;

    if (!bolt_wait_menu_closed())
        return 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(folder->path, &file);
    if (IS_ERROR(dirent) || !dirent)
        return 0;

    job->count = 0;

    do
    {
        if (bolt_shutdown)
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (file.mode & ATTR_DIRECTORY)
            continue;

        int fn = 0;
        int is_raw = 0;
        char pfx[BOLT_MAX_PREFIX];
        if (!bolt_parse_image_name(file.name, &fn, pfx, sizeof(pfx), &is_raw))
            continue;

        bolt_frame_add_last(job, folder->path, folder->name, pfx,
                            fn, is_raw, limit);
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    return job->count;
}

static void bolt_sort_frames(bolt_job_t* job)
{
    if (!job)
        return;

    for (int i = 1; i < job->count; i++)
    {
        bolt_frame_t t = job->frames[i];
        int j = i - 1;

        while (j >= 0)
        {
            int cmp = strcmp(job->frames[j].folder, t.folder);
            if (cmp < 0 || (cmp == 0 && job->frames[j].fn <= t.fn))
                break;
            job->frames[j + 1] = job->frames[j];
            j--;
        }

        job->frames[j + 1] = t;
    }
}

/* ------------------------------------------------------------------------- */
/* public entry points                                                       */
/* ------------------------------------------------------------------------- */

void bolt_arm_baseline(bolt_job_t* job)
{
    if (!job)
        return;

    bolt_folder_info_t folders[BOLT_MAX_FOLDERS];

    job->baseline_count = 0;
    job->count = 0;
    job->truncated = 0;
    job->late_arm = (get_interval_count() > 0);

    int n = bolt_scan_dcim(folders, BOLT_MAX_FOLDERS);

    for (int i = 0; i < n && i < BOLT_MAX_FOLDERS; i++)
    {
        bolt_folder_baseline_t* b = &job->baseline[job->baseline_count++];
        snprintf(b->name, sizeof(b->name), "%s", folders[i].name);
        snprintf(b->prefix, sizeof(b->prefix), "%s", folders[i].prefix);
        b->min_fn = folders[i].min_fn;
        b->max_fn = folders[i].max_fn;
        b->count = folders[i].count;

        BOLT_TRACE("baseline %s/%s count=%d range=%04d..%04d",
                   folders[i].path, folders[i].prefix, b->count,
                   b->min_fn, b->max_fn);
    }

    bolt_logf("armed late=%d folders=%d", job->late_arm, job->baseline_count);
}

int bolt_build_auto_queue(bolt_job_t* job)
{
    if (!job)
        return BOLT_SCAN_ERR_ABORTED;

    job->count = 0;
    job->truncated = 0;

    if (!bolt_wait_menu_closed())
        return BOLT_SCAN_ERR_ABORTED;

    bolt_folder_info_t folders[BOLT_MAX_FOLDERS];
    int n = bolt_scan_dcim(folders, BOLT_MAX_FOLDERS);
    if (n <= 0)
    {
        BOLT_TRACE("auto scan: no DCIM folders with stills");
        return 0;
    }

    for (int i = 0; i < n; i++)
    {
        bolt_folder_info_t* f = &folders[i];
        bolt_folder_baseline_t* b = bolt_find_baseline(job, f->name);

        if (!b)
        {
            BOLT_TRACE("new folder %s, scanning all %d stills",
                       f->name, f->count);
            bolt_logf("new folder %s, scanning all %d stills",
                      f->name, f->count);
            bolt_collect_range(job, f, 0, 9999);
            continue;
        }

        if (f->max_fn < b->max_fn)
        {
            BOLT_TRACE("folder %s reset: now %04d, baseline %04d; skipped",
                       f->name, f->max_fn, b->max_fn);
            bolt_logf("folder %s reset: now %04d, baseline %04d; skipped",
                      f->name, f->max_fn, b->max_fn);
            continue;
        }

        int from = (b->count > 0) ? MOD(b->max_fn + 1, 10000) : 0;
        int to = f->max_fn;
        int delta = to - from + 1;

        if (delta <= 0)
            continue;

        if (delta > 1000)
        {
            BOLT_TRACE("folder %s delta %d too large (%04d..%04d); skipped",
                       f->name, delta, from, to);
            bolt_logf("folder %s delta %d too large (%04d..%04d); skipped",
                      f->name, delta, from, to);
            continue;
        }

        BOLT_TRACE("folder %s new range %04d..%04d (%d)",
                   f->name, from, to, delta);
        bolt_collect_range(job, f, from, to);
    }

    bolt_sort_frames(job);

    BOLT_TRACE("auto scan queue frames=%d truncated=%d",
               job->count, job->truncated);
    bolt_logf("auto range frames=%d late=%d truncated=%d",
              job->count, job->late_arm, job->truncated);

    return job->count;
}

int bolt_build_manual_queue(bolt_job_t* job, int count)
{
    if (!job)
        return BOLT_SCAN_ERR_ABORTED;

    job->count = 0;
    job->truncated = 0;

    if (!bolt_wait_menu_closed())
        return BOLT_SCAN_ERR_ABORTED;

    if (count > BOLT_MAX_QUEUE)
    {
        count = BOLT_MAX_QUEUE;
        job->truncated = 1;
    }
    if (count < 1)
        count = 1;

    char dir[BOLT_MAX_PATH];
    if (bolt_selected_dcim_dir_path(dir, sizeof(dir)))
    {
        int min_fn = 0, max_fn = 0, images = 0;
        char prefix[BOLT_MAX_PREFIX] = "";

        if (bolt_scan_images(dir, &min_fn, &max_fn, &images,
                             prefix, sizeof(prefix)) <= 0)
        {
            BOLT_TRACE("manual scan: selected folder %s has no stills", dir);
            bolt_logf("manual scan selected=%s frames=0", dir);
            return 0;
        }

        bolt_folder_info_t selected;
        memset(&selected, 0, sizeof(selected));
        const char* name = bolt_dcim_dir_name(bolt_det_folder_index);
        snprintf(selected.name, sizeof(selected.name), "%s",
                 name ? name : "");
        snprintf(selected.path, sizeof(selected.path), "%s", dir);
        snprintf(selected.prefix, sizeof(selected.prefix), "%s", prefix);
        selected.count = images;
        selected.min_fn = min_fn;
        selected.max_fn = max_fn;

        BOLT_TRACE("manual scan selected folder %s (%s) count=%d limit=%d",
                   selected.path, selected.prefix, selected.count, count);

        int added = bolt_collect_last(job, &selected, count);
        bolt_sort_frames(job);

        bolt_logf("manual scan selected=%s frames=%d limit=%d",
                  selected.name, added, count);

        return job->count;
    }

    /* No refreshed list (for example before the first poll refresh): keep the
     * old behaviour and use the newest folder that contains stills. */
    bolt_folder_info_t folders[BOLT_MAX_FOLDERS];
    int n = bolt_scan_dcim(folders, BOLT_MAX_FOLDERS);
    if (n <= 0)
    {
        BOLT_TRACE("manual scan: no DCIM folders with stills");
        return 0;
    }

    bolt_folder_info_t* newest = &folders[0];

    BOLT_TRACE("manual scan folder %s (%s) count=%d limit=%d",
               newest->path, newest->prefix, newest->count, count);

    int added = bolt_collect_last(job, newest, count);
    bolt_sort_frames(job);

    bolt_logf("manual scan folder=%s frames=%d limit=%d",
              newest->name, added, count);

    return job->count;
}

void bolt_wait_sequence_settled(void)
{
    int last_max = -1;
    int last_count = -1;
    int last_jpg_size = -1;
    int last_raw_size = -1;

    for (int attempt = 0; attempt < 8; attempt++)
    {
        if (!bolt_wait_menu_closed())
            return;

        bolt_folder_info_t folders[BOLT_MAX_FOLDERS];
        int n = bolt_scan_dcim(folders, BOLT_MAX_FOLDERS);

        int jpg_size = -1;
        int raw_size = -1;

        if (n > 0 && folders[0].prefix[0])
        {
            char path[BOLT_MAX_PATH];
            int p = snprintf(path, sizeof(path), "%s/%s%04d.JPG",
                             folders[0].path, folders[0].prefix,
                             MOD(folders[0].max_fn, 10000));
            if (p >= 0 && p < (int)sizeof(path))
            {
                uint32_t value = 0;
                if (FIO_GetFileSize(path, &value) == 0)
                    jpg_size = (int)value;

                /* Check the CR2 even when Save RAW is off: a RAW-only
                 * sequence still has to settle before it is scanned. */
                p = snprintf(path, sizeof(path), "%s/%s%04d.CR2",
                             folders[0].path, folders[0].prefix,
                             MOD(folders[0].max_fn, 10000));
                if (p >= 0 && p < (int)sizeof(path) &&
                    FIO_GetFileSize(path, &value) == 0)
                    raw_size = (int)value;
            }
        }

        int have_any = (jpg_size >= 0 || raw_size >= 0);
        int jpg_stable = (jpg_size < 0 || jpg_size == last_jpg_size);
        int raw_stable = (raw_size < 0 || raw_size == last_raw_size);

        if (n > 0 && have_any &&
            folders[0].max_fn == last_max &&
            folders[0].count == last_count &&
            jpg_stable && raw_stable)
        {
            BOLT_TRACE("sequence settled at %s max=%04d count=%d "
                       "jpg=%d raw=%d",
                       folders[0].name, folders[0].max_fn,
                       folders[0].count, jpg_size, raw_size);
            return;
        }

        if (n > 0)
        {
            last_max = folders[0].max_fn;
            last_count = folders[0].count;
            last_jpg_size = jpg_size;
            last_raw_size = raw_size;
        }

        if (!bolt_wait_menu_closed())
            return;

        int step = 100;
        while (step-- > 0 && !bolt_shutdown)
            msleep(3);
        if (bolt_shutdown)
            return;
    }

    BOLT_TRACE("sequence did not settle before timeout");
}
