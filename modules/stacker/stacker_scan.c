/* DCIM scanning for the stacker. */

#include "stacker.h"

static int stacker_parse_jpeg_name(const char* name, int* fn,
                                   char* prefix, int prefix_len)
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

static uint32_t stacker_folder_number(const char* name)
{
    uint32_t value = 0;
    int digits = 0;

    if (!name)
        return 0;

    while (digits < 9 && name[digits] >= '0' && name[digits] <= '9')
    {
        value = value * 10 + (uint32_t)(name[digits] - '0');
        digits++;
    }

    return digits ? value : 0;
}

static int stacker_frame_is_newer(const stacker_frame_t* a,
                                  const stacker_frame_t* b)
{
    if (a->folder != b->folder)
        return a->folder > b->folder;
    return a->fn > b->fn;
}

static void stacker_add_frame(stacker_frame_t* out, int max_out, int* count,
                              const char* path, int folder, int fn)
{
    if (!out || !count || max_out <= 0 || !path)
        return;

    stacker_frame_t item;
    memset(&item, 0, sizeof(item));

    int n = snprintf(item.path, sizeof(item.path), "%s", path);
    if (n < 0 || n >= (int)sizeof(item.path))
        return;

    item.folder = folder;
    item.fn = fn;

    if (*count < max_out)
    {
        out[*count] = item;
        (*count)++;
        return;
    }

    /* Keep the newest max_out frames only.  Sequences can cross folders, so
     * compare the numeric folder prefix before the file number. */
    int oldest = 0;
    for (int i = 1; i < *count; i++)
    {
        if (stacker_frame_is_newer(&out[oldest], &out[i]))
            oldest = i;
    }

    if (stacker_frame_is_newer(&item, &out[oldest]))
        out[oldest] = item;
}

static void stacker_sort_frames(stacker_frame_t* frames, int count)
{
    for (int i = 1; i < count; i++)
    {
        stacker_frame_t v = frames[i];
        int j = i - 1;

        while (j >= 0 && stacker_frame_is_newer(&v, &frames[j]))
        {
            frames[j + 1] = frames[j];
            j--;
        }

        frames[j + 1] = v;
    }
}

int stacker_scan_latest(stacker_frame_t* out, int max_out, int want)
{
    if (!out || max_out <= 0 || want <= 0)
        return -1;

    if (want > max_out)
        want = max_out;

    if (!stacker_wait_menu_closed())
        return 0;

    char root[32];
    int root_len = snprintf(root, sizeof(root), "%s:/DCIM",
                            stacker_drive_letter());
    if (root_len < 0 || root_len >= (int)sizeof(root))
        return -1;

    int count = 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(root, &file);
    if (IS_ERROR(dirent) || !dirent)
        return -1;

    do
    {
        if (stacker_shutdown || !stacker_wait_menu_closed())
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (!(file.mode & ATTR_DIRECTORY))
            continue;

        int folder = stacker_folder_number(file.name);

        char dir[STACKER_MAX_PATH];
        int dl = snprintf(dir, sizeof(dir), "%s/%s", root, file.name);
        if (dl < 0 || dl >= (int)sizeof(dir))
            continue;

        struct fio_file sub;
        struct fio_dirent* subdir = FIO_FindFirstEx(dir, &sub);
        if (IS_ERROR(subdir) || !subdir)
            continue;

        do
        {
            if (stacker_shutdown || !stacker_wait_menu_closed())
                break;

            sub.name[sizeof(sub.name) - 1] = 0;

            if (sub.name[0] == 0 || sub.name[0] == '.')
                continue;
            if (sub.mode & ATTR_DIRECTORY)
                continue;

            int fn = 0;
            char prefix[16];
            if (!stacker_parse_jpeg_name(sub.name, &fn, prefix, sizeof(prefix)))
                continue;

            char path[STACKER_MAX_PATH];
            int pl = snprintf(path, sizeof(path), "%s/%s", dir, sub.name);
            if (pl < 0 || pl >= (int)sizeof(path))
                continue;

            stacker_add_frame(out, max_out, &count, path, folder, fn);
        }
        while (FIO_FindNextEx(subdir, &sub) == 0);

        FIO_FindClose(subdir);

        if (stacker_shutdown)
            break;
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    if (count <= 0)
        return 0;

    stacker_sort_frames(out, count);

    /* stacker_sort_frames() leaves the newest frame first, so the first
     * `want` entries are the recent selection. */
    if (count <= want)
        return count;

    return want;
}

/* Scan for files newer than an already processed (folder, file number).
 * Keeps the oldest max_out entries so a long sequence can be consumed in
 * small batches without allocating a descriptor array proportional to the
 * number of photos on the card. */
int stacker_scan_after(stacker_frame_t* out, int max_out,
                       int after_folder, int after_fn)
{
    if (!out || max_out <= 0)
        return -1;

    if (!stacker_wait_menu_closed())
        return 0;

    char root[32];
    int root_len = snprintf(root, sizeof(root), "%s:/DCIM",
                            stacker_drive_letter());
    if (root_len < 0 || root_len >= (int)sizeof(root))
        return -1;

    int count = 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(root, &file);
    if (IS_ERROR(dirent) || !dirent)
        return -1;

    do
    {
        if (stacker_shutdown || !stacker_wait_menu_closed())
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (!(file.mode & ATTR_DIRECTORY))
            continue;

        int folder = stacker_folder_number(file.name);

        char dir[STACKER_MAX_PATH];
        int dl = snprintf(dir, sizeof(dir), "%s/%s", root, file.name);
        if (dl < 0 || dl >= (int)sizeof(dir))
            continue;

        struct fio_file sub;
        struct fio_dirent* subdir = FIO_FindFirstEx(dir, &sub);
        if (IS_ERROR(subdir) || !subdir)
            continue;

        do
        {
            if (stacker_shutdown || !stacker_wait_menu_closed())
                break;

            sub.name[sizeof(sub.name) - 1] = 0;

            if (sub.name[0] == 0 || sub.name[0] == '.')
                continue;
            if (sub.mode & ATTR_DIRECTORY)
                continue;

            int fn = 0;
            char prefix[16];
            if (!stacker_parse_jpeg_name(sub.name, &fn, prefix,
                                         sizeof(prefix)))
                continue;

            if (folder < after_folder ||
                (folder == after_folder && fn <= after_fn))
                continue;

            char path[STACKER_MAX_PATH];
            int pl = snprintf(path, sizeof(path), "%s/%s", dir, sub.name);
            if (pl < 0 || pl >= (int)sizeof(path))
                continue;

            stacker_frame_t item;
            memset(&item, 0, sizeof(item));
            snprintf(item.path, sizeof(item.path), "%s", path);
            item.folder = folder;
            item.fn = fn;

            if (count < max_out)
            {
                out[count++] = item;
            }
            else
            {
                /* Replace the newest kept entry when this candidate is
                 * older, so the batch is always the next frames in order. */
                int newest = 0;
                for (int i = 1; i < count; i++)
                {
                    if (stacker_frame_is_newer(&out[i], &out[newest]))
                        newest = i;
                }
                if (stacker_frame_is_newer(&out[newest], &item))
                    out[newest] = item;
            }
        }
        while (FIO_FindNextEx(subdir, &sub) == 0);

        FIO_FindClose(subdir);

        if (stacker_shutdown)
            break;
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    if (count <= 0)
        return 0;

    /* Sort oldest first. */
    for (int i = 1; i < count; i++)
    {
        stacker_frame_t v = out[i];
        int j = i - 1;

        while (j >= 0 && stacker_frame_is_newer(&out[j], &v))
        {
            out[j + 1] = out[j];
            j--;
        }

        out[j + 1] = v;
    }

    return count;
}
