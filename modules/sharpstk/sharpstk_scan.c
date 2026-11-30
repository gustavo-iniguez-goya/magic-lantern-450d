/* DCIM scanning for sharpstk. */

#include "sharpstk.h"

static int sharpstk_parse_jpeg_name(const char* name, int* fn,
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

    /* Do not feed our own best-of-burst copies back into the scorer. */
    if (prefix && strcmp(prefix, "BEST") == 0)
        return 0;

    *fn = value;
    return 1;
}

static uint32_t sharpstk_folder_number(const char* name)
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

static int sharpstk_frame_is_newer(const sharpstk_frame_t* a,
                                  const sharpstk_frame_t* b)
{
    if (a->folder != b->folder)
        return a->folder > b->folder;
    return a->fn > b->fn;
}

static void sharpstk_add_frame(sharpstk_frame_t* out, int max_out, int* count,
                              const char* path, int folder, int fn)
{
    if (!out || !count || max_out <= 0 || !path)
        return;

    sharpstk_frame_t item;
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
        if (sharpstk_frame_is_newer(&out[oldest], &out[i]))
            oldest = i;
    }

    if (sharpstk_frame_is_newer(&item, &out[oldest]))
        out[oldest] = item;
}

static void sharpstk_sort_frames(sharpstk_frame_t* frames, int count)
{
    for (int i = 1; i < count; i++)
    {
        sharpstk_frame_t v = frames[i];
        int j = i - 1;

        while (j >= 0 && sharpstk_frame_is_newer(&v, &frames[j]))
        {
            frames[j + 1] = frames[j];
            j--;
        }

        frames[j + 1] = v;
    }
}

int sharpstk_scan_latest(sharpstk_frame_t* out, int max_out, int want)
{
    if (!out || max_out <= 0 || want <= 0)
        return -1;

    if (want > max_out)
        want = max_out;

    if (!sharpstk_wait_menu_closed())
        return 0;

    char root[32];
    int root_len = snprintf(root, sizeof(root), "%s:/DCIM",
                            sharpstk_drive_letter());
    if (root_len < 0 || root_len >= (int)sizeof(root))
        return -1;

    int count = 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(root, &file);
    if (IS_ERROR(dirent) || !dirent)
        return -1;

    do
    {
        if (sharpstk_shutdown || !sharpstk_wait_menu_closed())
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;

        if (!(file.mode & ATTR_DIRECTORY))
        {
            int fn = 0;
            char prefix[16];
            if (!sharpstk_parse_jpeg_name(file.name, &fn, prefix, sizeof(prefix)))
                continue;

            char path[SHARPSTK_MAX_PATH];
            int pl = snprintf(path, sizeof(path), "%s/%s", root, file.name);
            if (pl < 0 || pl >= (int)sizeof(path))
                continue;

            sharpstk_add_frame(out, max_out, &count, path, 0, fn);
            continue;
        }

        int folder = sharpstk_folder_number(file.name);

        char dir[SHARPSTK_MAX_PATH];
        int dl = snprintf(dir, sizeof(dir), "%s/%s", root, file.name);
        if (dl < 0 || dl >= (int)sizeof(dir))
            continue;

        struct fio_file sub;
        struct fio_dirent* subdir = FIO_FindFirstEx(dir, &sub);
        if (IS_ERROR(subdir) || !subdir)
            continue;

        do
        {
            if (sharpstk_shutdown || !sharpstk_wait_menu_closed())
                break;

            sub.name[sizeof(sub.name) - 1] = 0;

            if (sub.name[0] == 0 || sub.name[0] == '.')
                continue;
            if (sub.mode & ATTR_DIRECTORY)
                continue;

            int fn = 0;
            char prefix[16];
            if (!sharpstk_parse_jpeg_name(sub.name, &fn, prefix, sizeof(prefix)))
                continue;

            char path[SHARPSTK_MAX_PATH];
            int pl = snprintf(path, sizeof(path), "%s/%s", dir, sub.name);
            if (pl < 0 || pl >= (int)sizeof(path))
                continue;

            sharpstk_add_frame(out, max_out, &count, path, folder, fn);
        }
        while (FIO_FindNextEx(subdir, &sub) == 0);

        FIO_FindClose(subdir);

        if (sharpstk_shutdown)
            break;
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    if (count <= 0)
        return 0;

    sharpstk_sort_frames(out, count);

    /* sharpstk_sort_frames() leaves the newest frame first, so the first
     * `want` entries are the recent selection. */
    if (count <= want)
        return count;

    return want;
}

int sharpstk_scan_folder(const char* dir, sharpstk_frame_t* out,
                         int max_out, int want)
{
    if (!dir || !dir[0] || !out || max_out <= 0 || want <= 0)
        return -1;

    if (want > max_out)
        want = max_out;

    if (!sharpstk_wait_menu_closed())
        return 0;

    int count = 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(dir, &file);
    if (IS_ERROR(dirent) || !dirent)
        return -1;

    do
    {
        if (sharpstk_shutdown || !sharpstk_wait_menu_closed())
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (file.mode & ATTR_DIRECTORY)
            continue;

        int fn = 0;
        char prefix[16];
        if (!sharpstk_parse_jpeg_name(file.name, &fn, prefix, sizeof(prefix)))
            continue;

        char path[SHARPSTK_MAX_PATH];
        int pl = snprintf(path, sizeof(path), "%s/%s", dir, file.name);
        if (pl < 0 || pl >= (int)sizeof(path))
            continue;

        sharpstk_add_frame(out, max_out, &count, path, 0, fn);
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    if (count <= 0)
        return 0;

    sharpstk_sort_frames(out, count);
    return count <= want ? count : want;
}

/* ------------------------------------------------------------------------- */
/* directory list                                                            */
/* ------------------------------------------------------------------------- */

static char sharpstk_dir_paths[SHARPSTK_MAX_DIRS][SHARPSTK_MAX_PATH];
static char sharpstk_dir_names[SHARPSTK_MAX_DIRS][48];
static int sharpstk_dir_n;

static void sharpstk_dir_reset(void)
{
    sharpstk_dir_n = 1;
    strcpy(sharpstk_dir_paths[0], "B:/DCIM");
    {
        char dcim[32];
        snprintf(dcim, sizeof(dcim), "%s:/DCIM", sharpstk_drive_letter());
        strncpy(sharpstk_dir_paths[0], dcim, SHARPSTK_MAX_PATH - 1);
        sharpstk_dir_paths[0][SHARPSTK_MAX_PATH - 1] = 0;
    }
    strcpy(sharpstk_dir_names[0], "All DCIM");
}

static int sharpstk_dir_add(const char* path, const char* name)
{
    if (!path || !name || !path[0] || !name[0])
        return 0;
    if (sharpstk_dir_n >= SHARPSTK_MAX_DIRS)
        return 0;

    for (int i = 0; i < sharpstk_dir_n; i++)
    {
        if (strcmp(sharpstk_dir_paths[i], path) == 0)
            return 0;
    }

    strncpy(sharpstk_dir_paths[sharpstk_dir_n], path, SHARPSTK_MAX_PATH - 1);
    sharpstk_dir_paths[sharpstk_dir_n][SHARPSTK_MAX_PATH - 1] = 0;
    strncpy(sharpstk_dir_names[sharpstk_dir_n], name, 47);
    sharpstk_dir_names[sharpstk_dir_n][47] = 0;
    sharpstk_dir_n++;
    return 1;
}

static void sharpstk_dir_sort(void)
{
    for (int i = 2; i < sharpstk_dir_n; i++)
    {
        char p[SHARPSTK_MAX_PATH];
        char n[48];
        strcpy(p, sharpstk_dir_paths[i]);
        strcpy(n, sharpstk_dir_names[i]);
        int j = i - 1;

        while (j >= 1 && strcmp(sharpstk_dir_names[j], n) > 0)
        {
            strcpy(sharpstk_dir_paths[j + 1], sharpstk_dir_paths[j]);
            strcpy(sharpstk_dir_names[j + 1], sharpstk_dir_names[j]);
            j--;
        }

        strcpy(sharpstk_dir_paths[j + 1], p);
        strcpy(sharpstk_dir_names[j + 1], n);
    }
}

int sharpstk_dir_count(void)
{
    return sharpstk_dir_n;
}

const char* sharpstk_dir_path(int index)
{
    if (index < 0 || index >= sharpstk_dir_n)
        index = 0;
    return sharpstk_dir_paths[index];
}

const char* sharpstk_dir_name(int index)
{
    if (index < 0 || index >= sharpstk_dir_n)
        index = 0;
    return sharpstk_dir_names[index];
}

void sharpstk_dir_save(const char* path)
{
    if (!path || !path[0])
        return;

    char filepath[64];
    snprintf(filepath, sizeof(filepath), "%ssharpstk.dir", get_config_dir());

    int len = strlen(path);
    if (len <= 0 || len > SHARPSTK_MAX_PATH - 1)
        return;

    uint8_t* bounce = fio_malloc(len);
    if (!bounce)
        return;

    memcpy(bounce, path, len);

    FILE* f = FIO_CreateFile(filepath);
    if (f)
    {
        FIO_WriteFile(f, bounce, len);
        FIO_CloseFile(f);
    }

    fio_free(bounce);
}

int sharpstk_dir_load(char* out, int size)
{
    if (!out || size <= 1)
        return 0;

    out[0] = 0;

    char filepath[64];
    snprintf(filepath, sizeof(filepath), "%ssharpstk.dir", get_config_dir());

    uint32_t fsize = 0;
    if (FIO_GetFileSize(filepath, &fsize) != 0)
        return 0;
    if (fsize == 0 || fsize > (uint32_t)SHARPSTK_MAX_PATH - 1)
        return 0;

    uint8_t* buf = fio_malloc(fsize + 1);
    if (!buf)
        return 0;

    FILE* f = FIO_OpenFile(filepath, O_RDONLY | O_SYNC);
    if (!f)
    {
        fio_free(buf);
        return 0;
    }

    int total = 0;
    while (total < (int)fsize)
    {
        int remaining = (int)fsize - total;
        int r = FIO_ReadFile(f, buf + total, remaining);
        if (r <= 0 || r > remaining)
            break;
        total += r;
    }

    FIO_CloseFile(f);

    if (total <= 0)
    {
        fio_free(buf);
        return 0;
    }

    buf[total] = 0;
    while (total > 0 && (buf[total - 1] == '\r' || buf[total - 1] == '\n' ||
                         buf[total - 1] == ' '))
        buf[--total] = 0;

    if (total <= 0)
    {
        fio_free(buf);
        return 0;
    }

    strncpy(out, (char*)buf, size - 1);
    out[size - 1] = 0;
    fio_free(buf);
    return 1;
}

int sharpstk_scan_dirs(void)
{
    if (!sharpstk_wait_menu_closed())
        return 0;

    char old_path[SHARPSTK_MAX_PATH];
    snprintf(old_path, sizeof(old_path), "%s",
             sharpstk_dir_path(sharpstk_dir_index));

    sharpstk_dir_reset();

    char dcim[32];
    snprintf(dcim, sizeof(dcim), "%s:/DCIM", sharpstk_drive_letter());

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(dcim, &file);
    if (!IS_ERROR(dirent) && dirent)
    {
        do
        {
            if (sharpstk_shutdown || !sharpstk_wait_menu_closed())
                break;

            file.name[sizeof(file.name) - 1] = 0;

            if (file.name[0] == 0 || file.name[0] == '.')
                continue;
            if (!(file.mode & ATTR_DIRECTORY))
                continue;

            char path[SHARPSTK_MAX_PATH];
            int pl = snprintf(path, sizeof(path), "%s/%s", dcim, file.name);
            if (pl < 0 || pl >= (int)sizeof(path))
                continue;

            sharpstk_dir_add(path, file.name);
        }
        while (FIO_FindNextEx(dirent, &file) == 0);

        FIO_FindClose(dirent);
    }

    char root[8];
    snprintf(root, sizeof(root), "%s:/", sharpstk_drive_letter());

    dirent = FIO_FindFirstEx(root, &file);
    if (!IS_ERROR(dirent) && dirent)
    {
        do
        {
            if (sharpstk_shutdown || !sharpstk_wait_menu_closed())
                break;

            file.name[sizeof(file.name) - 1] = 0;

            if (file.name[0] == 0 || file.name[0] == '.')
                continue;
            if (!(file.mode & ATTR_DIRECTORY))
                continue;
            if (strcmp(file.name, "DCIM") == 0 || strcmp(file.name, "ML") == 0)
                continue;

            char path[SHARPSTK_MAX_PATH];
            int pl = snprintf(path, sizeof(path), "%s%s", root, file.name);
            if (pl < 0 || pl >= (int)sizeof(path))
                continue;

            sharpstk_dir_add(path, file.name);
        }
        while (FIO_FindNextEx(dirent, &file) == 0);

        FIO_FindClose(dirent);
    }

    sharpstk_dir_sort();

    if (!sharpstk_wait_menu_closed())
        return sharpstk_dir_n;

    if (old_path[0] == 0)
    {
        char saved[SHARPSTK_MAX_PATH];
        if (sharpstk_dir_load(saved, sizeof(saved)))
            snprintf(old_path, sizeof(old_path), "%s", saved);
    }

    sharpstk_dir_index = 0;
    for (int i = 1; i < sharpstk_dir_n; i++)
    {
        if (strcmp(sharpstk_dir_paths[i], old_path) == 0)
        {
            sharpstk_dir_index = i;
            break;
        }
    }

    return sharpstk_dir_n;
}
