/*
 * pano_config - config variables, card scanning, paths, sidecar and log.
 */

#include "pano.h"

/* Keep module_strings.h (and the module info table) in pano.o only. */
#undef MODULE
#include <module.h>
#define MODULE

static volatile int pano_log_busy;

static volatile int pano_sidecar_active;
static char pano_sidecar_path[PANO_MAX_PATH];
static char pano_sidecar_dir[PANO_MAX_PATH];

/* ------------------------------------------------------------------------- */
/* config                                                                    */
/* ------------------------------------------------------------------------- */

const int pano_overlap_values[] = { 20, 25, 33, 50 };

CONFIG_INT("pano.enabled",   pano_enabled,   0);
CONFIG_INT("pano.overlap",   pano_overlap,   2);   /* 20/25/33/50 */
CONFIG_INT("pano.direction", pano_direction, PANO_DIR_LR);
CONFIG_INT("pano.ghost",     pano_ghost,     1);
CONFIG_INT("pano.detail",    pano_detail,    PANO_DETAIL_NORMAL);
CONFIG_INT("pano.style",     pano_style,     PANO_STYLE_THIN);
CONFIG_INT("pano.fill",      pano_fill,      PANO_FILL_OFF);
CONFIG_INT("pano.log",       pano_log,       0);
#ifdef FEATURE_ROM_JPEG_DECODER
CONFIG_INT("pano.hw_jpeg",   pano_hw_jpeg,   0);
CONFIG_INT("pano.hw_max_kb", pano_hw_max_kb, 1024);
#else
int pano_hw_jpeg;
int pano_hw_max_kb;
#endif

/* ------------------------------------------------------------------------- */
/* small card helpers                                                        */
/* ------------------------------------------------------------------------- */

const char* pano_drive_letter(void)
{
    struct card_info* card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

/* Optional diagnostic log on the shooting card root.  It is deliberately
 * independent of the DCIM folder so it still helps when folder/path
 * detection is the problem being debugged. */
void pano_logf(const char* fmt, ...)
{
    if (!pano_log || !fmt || gui_menu_shown() || pano_log_busy)
        return;

    pano_log_busy = 1;

    char line[256];
    int n = snprintf(line, sizeof(line), "[PANO] ");
    if (n < 0 || n >= (int)sizeof(line))
    {
        pano_log_busy = 0;
        return;
    }

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);

    int len = strlen(line);
    if (len < (int)sizeof(line) - 2)
    {
        line[len++] = '\n';
        line[len] = 0;
    }

    char path[40];
    if (snprintf(path, sizeof(path), "%s:/PANO.LOG",
                 pano_drive_letter()) < (int)sizeof(path))
    {
        FILE* f = FIO_CreateFileOrAppend(path);
        if (f)
        {
            FIO_WriteFile(f, line, len);
            FIO_CloseFile(f);
        }
    }

    pano_log_busy = 0;
}

int pano_wait_menu_closed(void)
{
    if (!gui_menu_shown())
        return 1;

    while (gui_menu_shown())
    {
        if (pano_shutdown)
            return 0;
        msleep(100);
    }

    return 1;
}

int pano_overlap_percent(void)
{
    int idx = pano_overlap;
    if (idx < 0 || idx >= COUNT(pano_overlap_values))
        idx = 2;
    return pano_overlap_values[idx];
}

/* ------------------------------------------------------------------------- */
/* sidecar                                                                   */
/* ------------------------------------------------------------------------- */

static void pano_sidecar_write(FILE* f, const char* line, int n, int cap)
{
    if (!f || !line || n <= 0)
        return;
    if (n > cap)
        n = cap;
    FIO_WriteFile(f, line, n);
}

static int pano_sidecar_start(const char* frame_path)
{
    if (pano_sidecar_active)
        return 1;

    if (!pano_wait_menu_closed())
        return 0;

    char dir[PANO_MAX_PATH];
    pano_copy_dirname(frame_path, dir, sizeof(dir));

    if (!dir[0])
    {
        const char* dcim = get_dcim_dir();
        if (dcim && dcim[0])
            snprintf(dir, sizeof(dir), "%s", dcim);
    }

    if (!dir[0])
        snprintf(dir, sizeof(dir), "%s:", pano_drive_letter());

    char path[PANO_MAX_PATH];
    path[0] = 0;
    int found = 0;

    /* PANO_0001.TXT is the first sequence in the current stills folder.
     * 13 chars is within the 450D CFS limit of 20 chars per component. */
    for (int num = 1; num <= 9999; num++)
    {
        if (pano_shutdown)
            return 0;
        snprintf(path, sizeof(path), "%s/PANO_%04d.TXT", dir, num);
        uint32_t size = 0;
        if (FIO_GetFileSize(path, &size) != 0)
        {
            found = 1;
            break;
        }
    }

    if (!found)
        return 0;

    FILE* f = FIO_CreateFile(path);
    if (!f)
    {
        pano_set_warning(MENU_WARN_ADVICE, "Cannot create the pano sidecar.");
        pano_logf("sidecar create failed path=%s", path);
        return 0;
    }

    char line[240];
    int n;

    n = snprintf(line, sizeof(line), "# ML pano sequence\n");
    if (n > 0)
        pano_sidecar_write(f, line, n, sizeof(line));

    n = snprintf(line, sizeof(line), "# camera=%s\n",
                 camera_model[0] ? camera_model : "Canon EOS 450D");
    if (n > 0)
        pano_sidecar_write(f, line, n, sizeof(line));

    n = snprintf(line, sizeof(line), "# lens=%s\n",
                 lens_info.name[0] ? lens_info.name : "unknown");
    if (n > 0)
        pano_sidecar_write(f, line, n, sizeof(line));

    n = snprintf(line, sizeof(line), "# focal=%d\n",
                 (int)lens_info.focal_len);
    if (n > 0)
        pano_sidecar_write(f, line, n, sizeof(line));

    char shutter[32];
    char aperture[32];
    snprintf(shutter, sizeof(shutter), "%s", lens_format_shutter(lens_info.raw_shutter));
    snprintf(aperture, sizeof(aperture), "%s", lens_format_aperture(lens_info.raw_aperture));

    int iso = lens_info.iso ? (int)lens_info.iso : raw2iso(lens_info.raw_iso);
    n = snprintf(line, sizeof(line), "# exposure=%s %s ISO%d\n",
                 shutter, aperture, iso);
    if (n > 0)
        pano_sidecar_write(f, line, n, sizeof(line));

    n = snprintf(line, sizeof(line), "# overlap=%d\n", pano_overlap_percent());
    if (n > 0)
        pano_sidecar_write(f, line, n, sizeof(line));

    n = snprintf(line, sizeof(line), "# direction=%s\n",
                 pano_direction == PANO_DIR_RL ? "RL" : "LR");
    if (n > 0)
        pano_sidecar_write(f, line, n, sizeof(line));

    FIO_CloseFile(f);

    snprintf(pano_sidecar_path, sizeof(pano_sidecar_path), "%s", path);
    snprintf(pano_sidecar_dir, sizeof(pano_sidecar_dir), "%s", dir);
    pano_sidecar_active = 1;
    pano_logf("sidecar opened %s", path);
    return 1;
}

void pano_sidecar_append(const char* frame_path, const char* name,
                         int index)
{
    if (!name || !name[0])
        return;

    char dir[PANO_MAX_PATH];
    pano_copy_dirname(frame_path, dir, sizeof(dir));

    if (pano_sidecar_active && dir[0] && pano_sidecar_dir[0] &&
        strcmp(dir, pano_sidecar_dir) != 0)
    {
        pano_logf("sidecar folder changed: %s -> %s",
                  pano_sidecar_dir, dir);
        pano_sidecar_finish();
    }

    if (!pano_sidecar_active && !pano_sidecar_start(frame_path))
        return;

    if (!pano_sidecar_active || !pano_wait_menu_closed())
        return;

    FILE* f = FIO_CreateFileOrAppend(pano_sidecar_path);
    if (!f)
    {
        pano_set_warning(MENU_WARN_ADVICE, "Cannot append to the pano sidecar.");
        pano_logf("sidecar append failed path=%s", pano_sidecar_path);
        return;
    }

    char line[160];
    int n = snprintf(line, sizeof(line), "%s %d\n", name, index);
    pano_sidecar_write(f, line, n, sizeof(line));

    FIO_CloseFile(f);
    pano_logf("sidecar frame %s %d", name, index);
}

void pano_sidecar_finish(void)
{
    if (!pano_sidecar_active)
        return;

    /* No card writes outside LiveView; a missing final frame count is
     * harmless, while idle card activity is not. */
    if (!lv || PLAY_MODE || gui_menu_shown())
    {
        pano_sidecar_active = 0;
        return;
    }

    FILE* f = FIO_CreateFileOrAppend(pano_sidecar_path);
    if (f)
    {
        char line[80];
        int n = snprintf(line, sizeof(line), "# frames=%d\n",
                         (int)pano_frame_count);
        pano_sidecar_write(f, line, n, sizeof(line));
        FIO_CloseFile(f);
    }

    pano_logf("sidecar closed %s frames=%d", pano_sidecar_path,
              (int)pano_frame_count);
    pano_sidecar_active = 0;
}



typedef struct
{
    int fn;
    int is_jpeg;
    char name[PANO_MAX_NAME];
} pano_dir_best_t;

static int pano_parse_file_name(const char* name, int* fn, int* is_jpeg,
                                char* prefix, int prefix_len)
{
    if (!name || !fn || !is_jpeg || prefix_len <= 0)
        return 0;

    int n = strlen(name);
    if (n < 9)
        return 0;

    if (name[n - 4] != '.')
        return 0;

    char e0 = name[n - 3];
    char e1 = name[n - 2];
    char e2 = name[n - 1];

    int jpeg = (e0 == 'J' || e0 == 'j') &&
               (e1 == 'P' || e1 == 'p') &&
               (e2 == 'G' || e2 == 'g');
    int raw = (e0 == 'C' || e0 == 'c') &&
              (e1 == 'R' || e1 == 'r') &&
              (e2 == '2');
    if (!jpeg && !raw)
        return 0;

    int digit_pos = n - 8;
    if (digit_pos < 1 || digit_pos >= prefix_len)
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
        memcpy(prefix, name, digit_pos);
        prefix[digit_pos] = 0;
    }

    *fn = value;
    *is_jpeg = jpeg;
    return 1;
}

static int pano_scan_dir(const char* dir, pano_dir_best_t* best)
{
    if (!dir || !dir[0] || !best)
        return 0;

    if (!lv || PLAY_MODE)
        return 0;

    if (!pano_wait_menu_closed())
        return 0;

    char scan_dir[PANO_MAX_PATH];
    int dir_len = strlen(dir);
    if (snprintf(scan_dir, sizeof(scan_dir), "%s%s", dir,
                 dir[dir_len - 1] == '/' ? "" : "/") >= (int)sizeof(scan_dir))
        return 0;

    int found = 0;
    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(scan_dir, &file);

    /* Some Canon/VxWorks builds accept a directory only in one of the two
     * forms.  Try the other form as a fallback, but keep the canonical path
     * in the log. */
    if ((IS_ERROR(dirent) || !dirent) && strcmp(scan_dir, dir) != 0)
    {
        dirent = FIO_FindFirstEx(dir, &file);
        if (!IS_ERROR(dirent) && dirent)
            pano_logf("scan_dir opened without slash %s", dir);
    }

    if (IS_ERROR(dirent) || !dirent)
    {
        pano_logf("scan_dir open failed %s", scan_dir);
        return 0;
    }

    do
    {
        if (pano_shutdown)
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (file.mode & ATTR_DIRECTORY)
            continue;

        int fn = 0;
        int is_jpeg = 0;
        char prefix[PANO_MAX_NAME];

        if (!pano_parse_file_name(file.name, &fn, &is_jpeg,
                                  prefix, sizeof(prefix)))
            continue;

        if (!found || fn > best->fn ||
            (fn == best->fn && is_jpeg && !best->is_jpeg))
        {
            best->fn = fn;
            best->is_jpeg = is_jpeg;
            snprintf(best->name, sizeof(best->name), "%s", file.name);
            found = 1;
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    if (!found)
        pano_logf("scan_dir no candidates %s", scan_dir);
    else
        pano_logf("scan_dir %s best=%s fn=%d",
                  scan_dir, best->name, best->fn);

    return found;
}

static int pano_folder_priority(const char* name)
{
    int value = 0;
    int digits = 0;

    while (name && *name >= '0' && *name <= '9')
    {
        value = value * 10 + (*name - '0');
        name++;
        digits++;
        if (digits >= 6)
            break;
    }

    return digits ? value : -1;
}

static int pano_join_path(const char* dir, const char* name,
                          char* path, int path_len)
{
    if (!dir || !dir[0] || !name || !name[0] || !path || path_len <= 0)
        return 0;

    int n = strlen(dir);
    int r = snprintf(path, path_len, "%s%s%s", dir,
                     dir[n - 1] == '/' ? "" : "/", name);
    return r > 0 && r < path_len;
}

int pano_scan_newest(char* path, int path_len,
                     char* name, int name_len, int* fn)
{
    if (!path || path_len <= 0 || !name || name_len <= 0 || !fn)
        return 0;

    path[0] = 0;
    name[0] = 0;
    *fn = 0;

    if (!lv || PLAY_MODE)
        return 0;

    if (!pano_wait_menu_closed())
        return 0;

    char root[32];
    snprintf(root, sizeof(root), "%s:/DCIM/", pano_drive_letter());

    int best_priority = -1000000;
    char best_folder[PANO_MAX_PATH];
    best_folder[0] = 0;
    pano_dir_best_t best;
    memset(&best, 0, sizeof(best));
    int have_best = 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(root, &file);
    if (IS_ERROR(dirent) || !dirent)
    {
        char root_no_slash[32];
        snprintf(root_no_slash, sizeof(root_no_slash), "%s:/DCIM",
                 pano_drive_letter());
        dirent = FIO_FindFirstEx(root_no_slash, &file);
        if (!IS_ERROR(dirent) && dirent)
            pano_logf("tree root opened without slash %s", root_no_slash);
    }

    if (!IS_ERROR(dirent) && dirent)
    {
        do
        {
            if (pano_shutdown)
                break;

            file.name[sizeof(file.name) - 1] = 0;

            if (file.name[0] == 0 || file.name[0] == '.')
                continue;
            if (!(file.mode & ATTR_DIRECTORY))
            {
                /* Some VxWorks FAT builds report 0x22 for directory entries;
                 * try the numeric-name candidate anyway. */
                pano_logf("tree root entry without dir bit %s mode=0x%x",
                          file.name, file.mode);
            }

            int priority = pano_folder_priority(file.name);
            if (priority < 0)
            {
                pano_logf("tree root skip nonnumeric %s", file.name);
                continue;
            }

            char folder[PANO_MAX_PATH];
            if (snprintf(folder, sizeof(folder), "%s%s/",
                         root, file.name) >= (int)sizeof(folder))
                continue;

            pano_logf("tree folder %s", folder);

            pano_dir_best_t candidate;
            memset(&candidate, 0, sizeof(candidate));

            if (!pano_scan_dir(folder, &candidate))
                continue;

            if (!have_best || priority > best_priority ||
                (priority == best_priority &&
                 strcmp(folder, best_folder) > 0))
            {
                best = candidate;
                snprintf(best_folder, sizeof(best_folder), "%s", folder);
                best_priority = priority;
                have_best = 1;
            }
        }
        while (FIO_FindNextEx(dirent, &file) == 0);

        FIO_FindClose(dirent);
    }
    else
    {
        pano_logf("tree root open failed %s", root);
    }

    if (!have_best)
    {
        /* get_dcim_dir() is not always reliable, but it is still the best
         * fallback when the DCIM scan found nothing. */
        const char* dir = get_dcim_dir();
        if (dir && dir[0])
        {
            pano_dir_best_t candidate;
            memset(&candidate, 0, sizeof(candidate));

            if (pano_scan_dir(dir, &candidate))
            {
                best = candidate;
                snprintf(best_folder, sizeof(best_folder), "%s", dir);
                have_best = 1;
            }
        }
    }

    if (!have_best)
        return 0;

    if (!pano_join_path(best_folder, best.name, path, path_len))
    {
        path[0] = 0;
        return 0;
    }

    snprintf(name, name_len, "%s", best.name);
    *fn = best.fn;
    return 1;
}

static int pano_prefix_ok(const char* prefix)
{
    if (!prefix || !prefix[0])
        return 0;

    int n = strlen(prefix);
    if (n > 7)
        return 0;

    for (int i = 0; i < n; i++)
    {
        char c = prefix[i];
        int ok = (c >= 'A' && c <= 'Z') ||
                 (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') ||
                 c == '_';
        if (!ok)
            return 0;
    }

    return 1;
}

const char* pano_safe_prefix(void)
{
    const char* prefix = get_file_prefix();
    return pano_prefix_ok(prefix) ? prefix : "IMG_";
}

void pano_build_path(const char* dir, const char* prefix, int fn,
                     const char* ext, char* path, int len)
{
    if (!path || len <= 0)
        return;

    if (!ext || !ext[0])
        return;

    if (!dir || !dir[0])
        dir = get_dcim_dir();
    if (!dir || !dir[0])
        return;

    if (!prefix || !prefix[0])
        prefix = "IMG_";

    snprintf(path, len, "%s/%s%04d.%s", dir, prefix,
             MOD(fn, 10000), ext);
}

int pano_wait_stable(const char* path)
{
    if (!path || !path[0])
        return 0;

    uint32_t last_size = 0;
    uint32_t stable_since = 0;
    int seen = 0;

    for (int i = 0; i < 80; i++)
    {
        if (pano_shutdown || !pano_enabled)
            return 0;

        if (gui_menu_shown())
        {
            msleep(100);
            continue;
        }

        uint32_t size = 0;
        if (FIO_GetFileSize(path, &size) == 0 && size > 0)
        {
            uint32_t now = get_ms_clock_value();
            if (!seen || size != last_size)
            {
                seen = 1;
                last_size = size;
                stable_since = now;
            }
            else if (now - stable_since >= 500)
            {
                return 1;
            }
        }

        msleep(100);
    }

    return 0;
}

int pano_wait_candidate(const char* jpg, const char* cr2,
                        char* chosen, int chosen_len)
{
    if (!jpg || !jpg[0] || !cr2 || !cr2[0] || !chosen || chosen_len <= 0)
        return 0;

    uint32_t last_jpg = 0, last_cr2 = 0;
    uint32_t stable_jpg = 0, stable_cr2 = 0;
    int seen_jpg = 0, seen_cr2 = 0;

    for (int i = 0; i < 80; i++)
    {
        if (pano_shutdown || !pano_enabled)
            return 0;

        if (gui_menu_shown())
        {
            msleep(100);
            continue;
        }

        uint32_t now = get_ms_clock_value();
        uint32_t size = 0;

        if (FIO_GetFileSize(jpg, &size) == 0 && size > 0)
        {
            if (!seen_jpg || size != last_jpg)
            {
                seen_jpg = 1;
                last_jpg = size;
                stable_jpg = now;
            }
            else if (now - stable_jpg >= 500)
            {
                snprintf(chosen, chosen_len, "%s", jpg);
                return 1;
            }
        }

        if (FIO_GetFileSize(cr2, &size) == 0 && size > 0)
        {
            if (!seen_cr2 || size != last_cr2)
            {
                seen_cr2 = 1;
                last_cr2 = size;
                stable_cr2 = now;
            }
            else if (now - stable_cr2 >= 500)
            {
                snprintf(chosen, chosen_len, "%s", cr2);
                return 1;
            }
        }

        msleep(100);
    }

    return 0;
}

void pano_copy_dirname(const char* path, char* out, int out_len)
{
    if (!out || out_len <= 0)
        return;

    out[0] = 0;
    if (!path)
        return;

    const char* slash = strrchr(path, '/');
    if (!slash)
        return;

    int n = slash - path;
    if (n >= out_len)
        n = out_len - 1;

    memcpy(out, path, n);
    out[n] = 0;
}

/* Scan the camera's current stills folder. */
int pano_scan_current(char* path, int path_len,
                      char* name, int name_len, int* fn)
{
    if (!path || path_len <= 0 || !name || name_len <= 0 || !fn)
        return 0;

    path[0] = 0;
    name[0] = 0;
    *fn = 0;

    if (!lv || PLAY_MODE)
        return 0;

    const char* dir = get_dcim_dir();
    if (!dir || !dir[0])
    {
        pano_logf("current scan no dcim dir");
        return 0;
    }

    pano_dir_best_t best;
    memset(&best, 0, sizeof(best));

    if (!pano_scan_dir(dir, &best))
    {
        pano_logf("current scan none dir=%s", dir);
        return 0;
    }

    if (!pano_join_path(dir, best.name, path, path_len))
    {
        path[0] = 0;
        return 0;
    }

    snprintf(name, name_len, "%s", best.name);
    *fn = best.fn;
    pano_logf("current candidate=%s fn=%d", path, best.fn);
    return 1;
}

MODULE_CONFIGS_START()
    MODULE_CONFIG(pano_enabled)
    MODULE_CONFIG(pano_overlap)
    MODULE_CONFIG(pano_direction)
    MODULE_CONFIG(pano_ghost)
    MODULE_CONFIG(pano_detail)
    MODULE_CONFIG(pano_style)
    MODULE_CONFIG(pano_fill)
    MODULE_CONFIG(pano_log)
#ifdef FEATURE_ROM_JPEG_DECODER
    MODULE_CONFIG(pano_hw_jpeg)
    MODULE_CONFIG(pano_hw_max_kb)
#endif
MODULE_CONFIGS_END()
