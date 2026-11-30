/**
 * cine - path building and DCIM folder scanning.
 */

#include "cine.h"

cine_folder_t cine_folders[CINE_MAX_FOLDERS];
volatile int cine_folder_count;
cine_avi_file_t cine_avi_files[CINE_MAX_AVI_FILES];
volatile int cine_avi_file_count;

void cine_make_path(const char* dir, const char* prefix, int fn,
                    char* buf, int len)
{
    if (!buf || len <= 0)
        return;

    if (!dir || !dir[0] || !prefix || !prefix[0])
    {
        buf[0] = 0;
        return;
    }

    int n = snprintf(buf, len, "%s/%s%04d.JPG",
                     dir, prefix, MOD(fn, 10000));
    if (n < 0 || n >= len)
        buf[0] = 0;
}

void cine_output_path(const char* dir, int base_fn, char* buf, int len)
{
    if (!dir || !dir[0] || !buf || len <= 0)
    {
        if (buf && len > 0) buf[0] = 0;
        return;
    }

    for (int part = 1; part < 1000; part++)
    {
        int n;
        if (part <= 1)
            n = snprintf(buf, len, "%s/CINE_%04d.AVI", dir,
                         MOD(base_fn, 10000));
        else
            n = snprintf(buf, len, "%s/CINE_%04d_%d.AVI", dir,
                         MOD(base_fn, 10000), part);

        if (n < 0 || n >= len)
        {
            buf[0] = 0;
            return;
        }

        if (!is_file(buf))
            return;
    }

    buf[0] = 0;
}

/* Some directory listings pad names with spaces or include a trailing slash. */
static void cine_trim_name(char* name)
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
static int cine_looks_like_folder(const char* name)
{
    if (!name || strlen(name) < 4)
        return 0;

    return name[0] >= '0' && name[0] <= '9' &&
           name[1] >= '0' && name[1] <= '9' &&
           name[2] >= '0' && name[2] <= '9';
}

/* Some Canon/VxWorks builds accept a directory path only with a trailing
 * slash.  Try the canonical form first, then the other one. */
static struct fio_dirent* cine_find_first(const char* dir,
                                          struct fio_file* file)
{
    if (!dir || !dir[0] || !file)
        return 0;

    struct fio_dirent* d = FIO_FindFirstEx(dir, file);
    if (!IS_ERROR(d) && d)
        return d;

    int len = strlen(dir);
    if (len <= 0)
        return d;

    char alt[CINE_MAX_PATH];
    int n = snprintf(alt, sizeof(alt), "%s%s", dir,
                     dir[len - 1] == '/' ? "" : "/");
    if (n <= 0 || n >= (int)sizeof(alt))
        return d;

    return FIO_FindFirstEx(alt, file);
}

static int cine_parse_jpeg_name(const char* name, const char* prefix, int* fn)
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

/* get_file_prefix() can be stale or invalid on this port.  Accept any Canon
 * JPEG name ending in four digits + .JPG and report the real prefix. */
static int cine_parse_jpeg_name_generic(const char* name, int* fn,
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

static int cine_scan_jpegs(const char* dir, const char* prefix,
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

    if (!cine_wait_menu_closed())
        return -1;

    struct fio_file file;
    struct fio_dirent* dirent = cine_find_first(dir, &file);
    if (IS_ERROR(dirent) || !dirent)
    {
        CINE_TRACE("cannot open %s", dir);
        cine_logf("cannot open %s", dir);
        return -1;
    }

    int exact_count = 0, exact_min = 0, exact_max = 0;
    int generic_count = 0, generic_min = 0, generic_max = 0;
    int list_n = 0;
    char generic_prefix[CINE_MAX_PREFIX] = "";

    do
    {
        file.name[sizeof(file.name) - 1] = 0;
        cine_trim_name(file.name);

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (file.mode & ATTR_DIRECTORY)
            continue;

        int fn = 0;

        if (prefix && prefix[0] &&
            cine_parse_jpeg_name(file.name, prefix, &fn))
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

        char pfx[CINE_MAX_PREFIX];
        if (!cine_parse_jpeg_name_generic(file.name, &fn, pfx, sizeof(pfx)))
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
        CINE_TRACE("generic JPEG prefix in %s: %s", dir, generic_prefix);
    }

    if (list_count)
        *list_count = list_n;

    return *count;
}

int cine_collect_jpegs(const char* dir, const char* prefix,
                       int* out, int max_out,
                       char* found_prefix, int found_prefix_len)
{
    if (!out || max_out <= 0)
        return 0;

    int min_fn = 0, max_fn = 0, count = 0;
    int list_n = 0;
    char pfx[CINE_MAX_PREFIX];

    int n = cine_scan_jpegs(dir, prefix, &min_fn, &max_fn, &count,
                            pfx, sizeof(pfx), out, max_out, &list_n);
    if (n <= 0 || list_n <= 0)
        return 0;

    if (found_prefix && found_prefix_len > 0)
        snprintf(found_prefix, found_prefix_len, "%s", pfx);

    count = list_n;

    /* Sort ascending; the worker walks this list in order. */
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

int cine_scan_folders(cine_folder_t* out, int max_out)
{    if (!out || max_out <= 0 || !cine_wait_menu_closed())
        return -1;

    char root[32];
    if (snprintf(root, sizeof(root), "%s:/DCIM", cine_drive_letter()) >=
        (int)sizeof(root))
        return -1;

    cine_logf("scan root %s", root);

    struct fio_file file;
    struct fio_dirent* dirent = cine_find_first(root, &file);
    if (IS_ERROR(dirent) || !dirent)
    {
        CINE_TRACE("cannot open %s", root);
        cine_logf("cannot open %s", root);
        return -1;
    }

    /* Pass 1: collect the directory names and close the DCIM handle.  Some
     * 450D FIO builds share directory-iteration state, so opening a subfolder
     * while the parent listing is still open can skip entries. */
    int candidates = 0;
    int capped = 0;
    uint8_t from_root[CINE_MAX_FOLDERS];

    do
    {
        file.name[sizeof(file.name) - 1] = 0;
        cine_trim_name(file.name);

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;

        CINE_TRACE("root entry %s mode=0x%x", file.name, file.mode);
        cine_logf("root entry %s mode=0x%x", file.name, file.mode);

        int is_dir = (file.mode & ATTR_DIRECTORY) ||
                     ((file.mode & 0x22) == 0x22) ||
                     cine_looks_like_folder(file.name);
        if (!is_dir)
            continue;

        if (!(file.mode & ATTR_DIRECTORY))
            CINE_TRACE("root entry without dir bit %s mode=0x%x",
                       file.name, file.mode);

        if (candidates >= max_out)
        {
            capped = 1;
            continue;
        }

        int duplicate = 0;
        for (int j = 0; j < candidates; j++)
        {
            if (strcmp(out[j].name, file.name) == 0)
            {
                duplicate = 1;
                break;
            }
        }
        if (duplicate)
            continue;

        snprintf(out[candidates].name, sizeof(out[candidates].name),
                 "%s", file.name);
        if (snprintf(out[candidates].path, sizeof(out[candidates].path),
                     "%s/%s", root, file.name) >=
            (int)sizeof(out[candidates].path))
            continue;

        CINE_TRACE("candidate folder %s mode=0x%x",
                   out[candidates].path, file.mode);
        cine_logf("candidate %s mode=0x%x",
                  out[candidates].path, file.mode);
        from_root[candidates] = 1;
        candidates++;
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    if (capped)
    {
        CINE_TRACE("too many DCIM folders; using first %d", max_out);
        cine_logf("too many DCIM folders; using first %d", max_out);
    }

    /* The DCIM listing can omit the current shooting folder on this port.
     * Add get_dcim_dir() as a fallback candidate; it may be stale, but a stale
     * path simply has no JPEGs. */
    const char* current_dir = get_dcim_dir();
    if (current_dir && current_dir[0] && candidates < max_out)
    {
        char curpath[CINE_MAX_PATH];
        snprintf(curpath, sizeof(curpath), "%s", current_dir);
        cine_trim_name(curpath);

        int root_len = strlen(root);
        if (strncmp(curpath, root, root_len) == 0 &&
            (curpath[root_len] == '/' || curpath[root_len] == 0))
        {
            int duplicate = 0;
            for (int i = 0; i < candidates; i++)
            {
                if (strcmp(out[i].path, curpath) == 0)
                {
                    duplicate = 1;
                    break;
                }
            }

            if (!duplicate)
            {
                const char* slash = strrchr(curpath, '/');
                const char* name = slash ? slash + 1 : curpath;
                snprintf(out[candidates].name,
                         sizeof(out[candidates].name), "%s", name);
                snprintf(out[candidates].path,
                         sizeof(out[candidates].path), "%s", curpath);
                CINE_TRACE("current dir candidate %s", curpath);
                cine_logf("current dir candidate %s", curpath);
                from_root[candidates] = 0;
                candidates++;
            }
        }
    }

    /* Pass 2: scan each candidate now that the parent handle is closed.
     * Keep folders with no JPEGs too; the user may want to select them and
     * see the explicit "need 2+ JPEGs" error. */
    int n = 0;

    for (int i = 0; i < candidates; i++)
    {
        int min_fn = 0, max_fn = 0, count = 0;
        char found_prefix[CINE_MAX_PREFIX] = "";

        cine_folder_t info = out[i];
        info.prefix[0] = 0;
        info.count = 0;
        info.min_fn = 0;
        info.max_fn = 0;

        int sr = cine_scan_jpegs(info.path, "", &min_fn, &max_fn, &count,
                                 found_prefix, sizeof(found_prefix),
                                 NULL, 0, NULL);

        if (sr < 0)
        {
            CINE_TRACE("cannot open %s", info.path);
            if (!from_root[i])
                continue;

            /* A root candidate may be an empty directory; FIO_FindFirstEx
             * can report an error for those.  Keep it in the list. */
        }
        else if (sr <= 0 || count <= 0)
        {
            CINE_TRACE("no JPEGs in %s", info.path);
            cine_logf("no JPEGs in %s", info.path);
        }
        else
        {
            snprintf(info.prefix, sizeof(info.prefix), "%s", found_prefix);
            info.count = count;
            info.min_fn = min_fn;
            info.max_fn = max_fn;

            CINE_TRACE("folder %s count=%d min=%04d max=%04d prefix=%s",
                       info.path, count, min_fn, max_fn, found_prefix);
            cine_logf("folder %s count=%d min=%04d max=%04d prefix=%s",
                      info.path, count, min_fn, max_fn, found_prefix);
        }

        out[n++] = info;
    }

    /* Highest file number first. */
    for (int i = 1; i < n; i++)
    {
        cine_folder_t t = out[i];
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

static int cine_avi_ext(const char* name)
{
    int n = name ? (int)strlen(name) : 0;

    if (n < 5 || name[n - 4] != '.')
        return 0;

    char a = name[n - 3];
    char b = name[n - 2];
    char c = name[n - 1];

    return (a == 'A' || a == 'a') && (b == 'V' || b == 'v') &&
           (c == 'I' || c == 'i');
}

static void cine_scan_avi_dir(const char* dir, cine_avi_file_t* out,
                              int max_out, int depth, int* count)
{
    if (!dir || !dir[0] || !out || !count || depth > 2)
        return;

    struct fio_file file;
    struct fio_dirent* dirent = cine_find_first(dir, &file);
    if (IS_ERROR(dirent) || !dirent)
        return;

    do
    {
        file.name[sizeof(file.name) - 1] = 0;
        cine_trim_name(file.name);

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;

        char path[CINE_MAX_PATH];
        if (snprintf(path, sizeof(path), "%s/%s", dir, file.name) >=
            (int)sizeof(path))
            continue;

        if (file.mode & ATTR_DIRECTORY)
        {
            cine_scan_avi_dir(path, out, max_out, depth + 1, count);
            continue;
        }

        if (!cine_avi_ext(file.name))
            continue;

        if (*count < max_out)
        {
            cine_avi_file_t* info = &out[*count];
            snprintf(info->name, sizeof(info->name), "%s", file.name);
            snprintf(info->path, sizeof(info->path), "%s", path);
            info->size = file.size;
            (*count)++;
            CINE_TRACE("AVI %s", path);
            cine_logf("AVI %s", path);
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);
}

int cine_scan_avi_files(cine_avi_file_t* out, int max_out)
{
    if (!out || max_out <= 0 || !cine_wait_menu_closed())
        return -1;

    char root[32];
    if (snprintf(root, sizeof(root), "%s:/DCIM", cine_drive_letter()) >=
        (int)sizeof(root))
        return -1;

    int n = 0;
    cine_scan_avi_dir(root, out, max_out, 0, &n);

    /* Newest/highest name first. */
    for (int i = 1; i < n; i++)
    {
        cine_avi_file_t t = out[i];
        int j = i - 1;
        while (j >= 0 && strcmp(out[j].name, t.name) < 0)
        {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = t;
    }

    return n;
}

void cine_avi_output_path(const char* source_path, char* buf, int len)
{
    if (!source_path || !source_path[0] || !buf || len <= 0)
    {
        if (buf && len > 0) buf[0] = 0;
        return;
    }

    char dir[CINE_MAX_PATH];
    snprintf(dir, sizeof(dir), "%s", source_path);

    char* slash = strrchr(dir, '/');
    const char* base_name = dir;
    if (slash)
    {
        *slash = 0;
        base_name = slash + 1;
    }

    int base = 0;
    for (const char* p = base_name; *p; p++)
    {
        if (*p >= '0' && *p <= '9')
            base = base * 10 + (*p - '0');
        else if (base > 0)
            break;
    }

    cine_output_path(slash ? dir : "", base, buf, len);
}
