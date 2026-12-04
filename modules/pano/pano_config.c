/*
 * pano_config - config variables, card scanning, paths and logging.
 */

#include "pano.h"
#include <exif-thumb.h>

/* Keep module_strings.h (and the module info table) in pano.o only. */
#undef MODULE
#include <module.h>
#define MODULE

static volatile int pano_log_busy;
static char pano_log_buf[8192];
static int pano_log_len;

const int pano_overlap_values[] = { 20, 25, 33, 50, 60, 70, 80 };

CONFIG_INT("pano.overlap", pano_overlap, 2);   /* see pano_overlap_values */
CONFIG_INT("pano.direction", pano_direction, P2_DIR_LR);
CONFIG_INT("pano.model",   pano_model,   P2_MODEL_TRANSLATION);
CONFIG_INT("pano.seam",    pano_seam,    P2_SEAM_AUTO);
CONFIG_INT("pano.crop",    pano_crop,    P2_CROP_AUTO);
CONFIG_INT("pano.frames",  pano_frames,  0);  /* index: 0 = 2 frames */
CONFIG_INT("pano.focal",   pano_focal_mm, 0);  /* 0 = Auto */
CONFIG_INT("pano.quality", pano_quality, P2_QUALITY_QUARTER);
CONFIG_INT("pano.output",  pano_output,  P2_OUTPUT_JPEG);

/* A ROM build makes the native decoder the default.  Auto is still available:
 * it claims ROM when the backend is free and only falls back to picojpeg when
 * another module already selected Pico for this boot. */
#ifdef FEATURE_ROM_JPEG_DECODER
#define P2_DEFAULT_DECODER P2_DECODER_ROM
#else
#define P2_DEFAULT_DECODER P2_DECODER_AUTO
#endif
CONFIG_INT("pano.decoder", pano_decoder, P2_DEFAULT_DECODER);
CONFIG_INT("pano.align",   pano_align,   1);
CONFIG_INT("pano.plane",   pano_plane,   P2_PLANE_BACKGROUND);
CONFIG_INT("pano.log",     pano_log,     0);

int pano_overlap_percent(void)
{
    int idx = pano_overlap;
    if (idx < 0 || idx >= P2_OVERLAP_COUNT)
        idx = 2;
    return pano_overlap_values[idx];
}

int pano_frame_count(void)
{
    int idx = pano_frames;
    if (idx < 0) idx = 0;
    if (idx > P2_MAX_FRAMES - P2_MIN_FRAMES)
        idx = P2_MAX_FRAMES - P2_MIN_FRAMES;
    return P2_MIN_FRAMES + idx;
}

/* A vertical pan stacks frames along Y: Up to Down and Down to Up. */
int pano_direction_vertical(void)
{
    return pano_direction == P2_DIR_UP_DOWN ||
           pano_direction == P2_DIR_DOWN_UP;
}

/* Down to Up is the only vertical direction whose capture order is the
 * reverse of the top-to-bottom composite order. */
int pano_direction_reversed(void)
{
    return pano_direction == P2_DIR_RL ||
           pano_direction == P2_DIR_DOWN_UP;
}

int pano_exif_focal_mm;
int pano_exif_sensor_um;
int pano_exif_orientation;
int pano_exif_pixel_w;
int pano_exif_pixel_h;

/* Read one frame's metadata.  exif_scan_t starts with an ABI magic so a
 * core built from a different exif-thumb.h is detected instead of feeding
 * shifted fields into the stitch. */
static int pano_read_meta_one(const char* path, pano_meta_t* meta)
{
    memset(meta, 0, sizeof(*meta));

    if (!path || !path[0])
        return P2_ERR_ARG;

    if (!pano_wait_menu_closed())
        return P2_ERR_CANCELLED;

    exif_scan_t scan;
    memset(&scan, 0xAA, sizeof(scan));

    int r = exif_scan_file(path, 0, &scan);
    if (r != 0)
        return r;

    /* An autoexec.bin built from a different exif-thumb.h does not write
     * this magic; never trust the shifted fields in that case. */
    if (scan.abi_magic != EXIF_SCAN_ABI_MAGIC)
        return P2_ERR_EXIF_ABI;

    if (scan.pixel_w <= 0 || scan.pixel_h <= 0)
        return 0;   /* no EXIF in this file */

    /* Ignore a thumbnail-sized record: IFD0 should describe the main image. */
    if (scan.pixel_w < 320 || scan.pixel_h < 240)
        return 0;

    meta->ok = 1;
    meta->pixel_w = scan.pixel_w;
    meta->pixel_h = scan.pixel_h;

    int focal = (scan.focal_mm_x100 + 50) / 100;
    if (focal > 0 && focal <= P2_FOCAL_MAX_MM)
        meta->focal_mm = focal;

    int sensor = scan.sensor_width_um;
    if (sensor >= P2_SENSOR_ACCEPT_MIN_UM &&
        sensor <= P2_SENSOR_ACCEPT_MAX_UM)
    {
        /* The 450D is APS-C (~22.3 mm wide).  A value far outside that is a
         * sign of a partial or wrong EXIF record; keep the default instead. */
        if (sensor >= P2_SENSOR_PLAUSIBLE_MIN_UM &&
            sensor <= P2_SENSOR_PLAUSIBLE_MAX_UM)
            meta->sensor_um = sensor;
        else if (sensor > 0)
            pano_logf("sensor %dum implausible; ignoring", sensor);
    }

    if (scan.orientation >= 1 && scan.orientation <= 8)
        meta->orientation = scan.orientation;

    return 0;
}

/* Collect metadata for every selected frame.  The caller passes the scan
 * order (newest first), so the newest usable record is the reference. */
int pano_collect_exif_meta(char paths[P2_MAX_FRAMES][P2_MAX_PATH],
                            char names[P2_MAX_FRAMES][P2_MAX_NAME],
                            int count, pano_meta_t* metas)
{
    if (!paths || !names || !metas || count < 1 || count > P2_MAX_FRAMES)
        return P2_ERR_ARG;

    pano_exif_focal_mm = 0;
    pano_exif_sensor_um = 0;
    pano_exif_orientation = 0;
    pano_exif_pixel_w = 0;
    pano_exif_pixel_h = 0;

    memset(metas, 0, sizeof(*metas) * (size_t)count);

    int ref = -1;

    for (int i = 0; i < count; i++)
    {
        pano_meta_t* m = &metas[i];

        int r = pano_read_meta_one(paths[i], m);
        if (r == P2_ERR_EXIF_ABI)
        {
            pano_logf("meta %d/%d=%s: EXIF ABI mismatch", i + 1, count,
                       names[i]);
            return r;
        }

        if (!m->ok)
        {
            pano_logf("meta %d/%d=%s: no EXIF (r=%d)", i + 1, count,
                       names[i], r);
            continue;
        }

        pano_logf("meta %d/%d=%s %dx%d orient=%d focal=%d sensor=%d",
                   i + 1, count, names[i], m->pixel_w, m->pixel_h,
                   m->orientation, m->focal_mm, m->sensor_um);

        if (ref < 0)
            ref = i;
    }

    if (ref < 0)
    {
        pano_logf("no usable EXIF; size from decoder, Focal from menu/lens");
        pano_exif_focal_mm = 0;
        pano_exif_sensor_um = 0;
        pano_exif_orientation = 0;
        pano_exif_pixel_w = 0;
        pano_exif_pixel_h = 0;
        return 0;
    }

    int orientation = metas[ref].orientation;
    int focal = metas[ref].focal_mm;
    int sensor = metas[ref].sensor_um;

    /* Older frames may still carry the fields the newest one is missing. */
    for (int i = ref + 1; i < count; i++)
    {
        if (!metas[i].ok)
            continue;
        if (orientation <= 0)
            orientation = metas[i].orientation;
        if (focal <= 0)
            focal = metas[i].focal_mm;
        if (sensor <= 0)
            sensor = metas[i].sensor_um;
    }

    /* All selected frames must have the same stored size. */
    for (int i = ref + 1; i < count; i++)
    {
        if (!metas[i].ok)
            continue;

        int dw = metas[i].pixel_w - metas[ref].pixel_w;
        int dh = metas[i].pixel_h - metas[ref].pixel_h;
        if (dw < 0) dw = -dw;
        if (dh < 0) dh = -dh;

        if (dw > metas[ref].pixel_w / P2_META_SIZE_TOL_DIV ||
            dh > metas[ref].pixel_h / P2_META_SIZE_TOL_DIV)
        {
            pano_logf("size mismatch: %s=%dx%d %s=%dx%d",
                       names[ref], metas[ref].pixel_w, metas[ref].pixel_h,
                       names[i], metas[i].pixel_w, metas[i].pixel_h);
            return P2_ERR_SIZE_MISMATCH;
        }
    }

    /* A wrong or missing tag on one frame is more likely than a genuinely
     * mixed sequence; use the newest value and warn. */
    for (int i = 0; i < count; i++)
    {
        if (!metas[i].ok || metas[i].orientation < 1 ||
            metas[i].orientation > 8)
            continue;
        if (orientation >= 1 && orientation <= 8 &&
            metas[i].orientation != orientation)
            pano_logf("orientation mismatch: %s=%d using %d",
                       names[i], metas[i].orientation, orientation);
    }

    pano_exif_focal_mm = focal;
    pano_exif_sensor_um = sensor;
    pano_exif_orientation = orientation;
    pano_exif_pixel_w = metas[ref].pixel_w;
    pano_exif_pixel_h = metas[ref].pixel_h;

    pano_logf("exif ref %d/%d=%s %dx%d orient=%d focal=%d sensor=%d",
               ref + 1, count, names[ref], metas[ref].pixel_w,
               metas[ref].pixel_h, orientation, focal, sensor);
    return 0;
}

int pano_effective_focal_mm(void)
{
    if (pano_focal_mm > 0 && pano_focal_mm <= P2_FOCAL_MAX_MM)
        return pano_focal_mm;

    if (pano_exif_focal_mm > 0)
        return pano_exif_focal_mm;

    if (lens_info.focal_len > 0 && lens_info.focal_len <= P2_FOCAL_MAX_MM)
        return (int)lens_info.focal_len;

    return 0;
}

int pano_effective_sensor_um(void)
{
    if (pano_exif_sensor_um > 0)
        return pano_exif_sensor_um;

    return 22300;
}

const char* pano_drive_letter(void)
{
    struct card_info* card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

void pano_log_flush(void)
{
    if (pano_log_len <= 0)
        return;

    if (!pano_log)
    {
        pano_log_len = 0;
        return;
    }

    if (pano_log_busy)
        return;

    pano_log_busy = 1;

    char path[40];
    if (snprintf(path, sizeof(path), "%s:/ML/LOGS/PANO.LOG",
                 pano_drive_letter()) < (int)sizeof(path))
    {
        FILE* f = FIO_CreateFileOrAppend(path);
        if (f)
        {
            FIO_WriteFile(f, pano_log_buf, pano_log_len);
            FIO_CloseFile(f);
        }
    }

    pano_log_len = 0;
    pano_log_busy = 0;
}

void pano_logf(const char* fmt, ...)
{
    if (!pano_log || !fmt || gui_menu_shown() || pano_log_busy)
        return;

    char line[256];
    int n = snprintf(line, sizeof(line), "[PANO] ");
    if (n < 0 || n >= (int)sizeof(line))
        return;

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

    /* Buffer the whole run.  Writing each line to the card while the frames
     * and canvas are live was taking seconds per line; flush once after the
     * image buffers are freed. */
    if (len > (int)sizeof(pano_log_buf) - pano_log_len)
        pano_log_flush();

    if (len > (int)sizeof(pano_log_buf) - pano_log_len)
        return;

    memcpy(pano_log_buf + pano_log_len, line, len);
    pano_log_len += len;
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

/* ------------------------------------------------------------------------- */
/* DCIM scan                                                                 */
/* ------------------------------------------------------------------------- */

static int pano_parse_jpeg_name(const char* name, int* fn,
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

static int pano_is_our_output(const char* prefix)
{
    return prefix && strcmp(prefix, "PAN_") == 0;
}

static int pano_parse_folder(const char* name)
{
    int value = 0;
    int digits = 0;

    if (!name)
        return 0;

    while (digits < 9 && name[digits] >= '0' && name[digits] <= '9')
    {
        value = value * 10 + (name[digits] - '0');
        digits++;
    }

    return digits ? value : 0;
}

static int pano_folder_from_path(const char* path)
{
    if (!path)
        return 0;

    const char* slash = strrchr(path, '/');
    return pano_parse_folder(slash ? slash + 1 : path);
}

typedef struct
{
    int folder;
    int fn;
    char dir[P2_MAX_PATH];
    char name[P2_MAX_NAME];
} pano_candidate_t;

static void pano_candidate_clear(pano_candidate_t* c)
{
    if (!c)
        return;

    memset(c, 0, sizeof(*c));
    c->folder = -1;
    c->fn = -1;
}

static int pano_candidate_is_newer(const pano_candidate_t* a,
                                    const pano_candidate_t* b)
{
    if (a->folder != b->folder)
        return a->folder > b->folder;
    return a->fn > b->fn;
}

static void pano_candidate_add(pano_candidate_t* list, int* count,
                                int max_count, int folder, int fn,
                                const char* dir, const char* name)
{
    if (!list || !count || !dir || !name || max_count <= 0)
        return;

    for (int i = 0; i < *count; i++)
    {
        if (list[i].folder == folder && list[i].fn == fn &&
            strcmp(list[i].dir, dir) == 0 &&
            strcmp(list[i].name, name) == 0)
            return;
    }

    pano_candidate_t item;
    pano_candidate_clear(&item);
    item.folder = folder;
    item.fn = fn;
    snprintf(item.dir, sizeof(item.dir), "%s", dir);
    snprintf(item.name, sizeof(item.name), "%s", name);

    int slot = *count;

    if (*count >= max_count)
    {
        /* Keep the newest max_count items while walking the card. */
        int oldest = 0;
        for (int i = 1; i < *count; i++)
        {
            if (pano_candidate_is_newer(&list[oldest], &list[i]))
                oldest = i;
        }

        if (!pano_candidate_is_newer(&item, &list[oldest]))
            return;

        slot = oldest;
    }
    else
    {
        (*count)++;
    }

    list[slot] = item;
}

static void pano_candidate_sort(pano_candidate_t* list, int count)
{
    for (int i = 1; i < count; i++)
    {
        pano_candidate_t v = list[i];
        int j = i - 1;

        while (j >= 0 && pano_candidate_is_newer(&v, &list[j]))
        {
            list[j + 1] = list[j];
            j--;
        }

        list[j + 1] = v;
    }
}

/* Some VxWorks/Canon FS states accept a directory path only with or without
 * the trailing slash.  Try both, like pano's scanner does. */
static struct fio_dirent* pano_open_dir(const char* dir,
                                         struct fio_file* file)
{
    if (!dir || !dir[0] || !file)
        return 0;

    char scan[P2_MAX_PATH];
    int len = strlen(dir);
    int n = snprintf(scan, sizeof(scan), "%s%s", dir,
                     (len > 0 && dir[len - 1] == '/') ? "" : "/");
    if (n < 0 || n >= (int)sizeof(scan))
        return 0;

    struct fio_dirent* dirent = FIO_FindFirstEx(scan, file);
    if (!IS_ERROR(dirent) && dirent)
        return dirent;

    dirent = FIO_FindFirstEx(dir, file);
    if (!IS_ERROR(dirent) && dirent)
    {
        pano_logf("dir opened without slash %s", dir);
        return dirent;
    }

    pano_logf("dir open failed %s", dir);
    return 0;
}

static int pano_scan_one_dir(const char* dir, int folder,
                              pano_candidate_t* list, int* count,
                              int max_count)
{
    if (!dir || !dir[0] || !list || !count)
        return 0;

    struct fio_file file;
    struct fio_dirent* dirent = pano_open_dir(dir, &file);
    if (!dirent)
        return 0;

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
        char prefix[16];
        if (!pano_parse_jpeg_name(file.name, &fn, prefix, sizeof(prefix)))
            continue;
        if (pano_is_our_output(prefix))
            continue;

        pano_candidate_add(list, count, max_count, folder, fn,
                            dir, file.name);
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);
    return 1;
}

/* Returns 1 when B:/DCIM could be opened (even if it had too few JPEGs),
 * 0 when it could not. */
static int pano_scan_tree(pano_candidate_t* list, int* count,
                           int max_count)
{
    char root[32];
    if (snprintf(root, sizeof(root), "%s:/DCIM",
                 pano_drive_letter()) >= (int)sizeof(root))
        return 0;

    struct fio_file file;
    struct fio_dirent* dirent = pano_open_dir(root, &file);
    if (!dirent)
        return 0;

    do
    {
        if (pano_shutdown)
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;

        /* Do not trust the directory bit here: some VxWorks FAT builds
         * report directory entries without ATTR_DIRECTORY.  A numeric name
         * is the real test; the open below fails harmlessly otherwise. */
        int folder = pano_parse_folder(file.name);
        if (folder <= 0)
            continue;

        char dir[P2_MAX_PATH];
        if (snprintf(dir, sizeof(dir), "%s/%s", root, file.name)
            >= (int)sizeof(dir))
            continue;

        pano_scan_one_dir(dir, folder, list, count, max_count);
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);
    return 1;
}

int pano_scan_last(int want,
                    char paths[P2_MAX_FRAMES][P2_MAX_PATH],
                    char names[P2_MAX_FRAMES][P2_MAX_NAME])
{
    if (!paths || !names || want < P2_MIN_FRAMES ||
        want > P2_MAX_FRAMES)
        return P2_ERR_ARG;

    if (!pano_wait_menu_closed())
        return P2_ERR_CANCELLED;

    pano_candidate_t list[P2_MAX_SCAN];
    int count = 0;
    memset(list, 0, sizeof(list));

    int tree_opened = pano_scan_tree(list, &count, P2_MAX_SCAN);
    int current_opened = 0;

    if (count < want)
    {
        const char* current = get_dcim_dir();
        if (current && current[0])
            current_opened = pano_scan_one_dir(
                current, pano_folder_from_path(current),
                list, &count, P2_MAX_SCAN);
    }

    pano_candidate_sort(list, count);

    if (count < want)
    {
        pano_logf("scan tree=%d current=%d found=%d want=%d",
                   tree_opened, current_opened, count, want);
        return (tree_opened || current_opened) ? count : P2_ERR_SCAN_OPEN;
    }

    /* list[0] is the newest.  The output arrays are oldest first so a
     * left-to-right or top-to-bottom pan is composited in capture order;
     * pano_run() reverses the arrays for the other two directions. */
    for (int i = 0; i < want; i++)
    {
        const pano_candidate_t* c = &list[i];
        int out = want - 1 - i;

        snprintf(names[out], P2_MAX_NAME, "%s", c->name);
        if (snprintf(paths[out], P2_MAX_PATH, "%s/%s",
                     c->dir, c->name) >= P2_MAX_PATH)
            return P2_ERR_SCAN_PATH;
    }

    pano_logf("scan selected %d frames: %s ... %s",
               want, paths[0], paths[want - 1]);
    return want;
}

int pano_output_path(const char* source_path, const char* ext,
                      char* out, int out_len)
{
    (void)source_path;

    if (!ext || !out || out_len <= 0)
        return P2_ERR_ARG;

    char dir[P2_MAX_PATH];
    if (snprintf(dir, sizeof(dir), "%s:/DCIM/PANORAMAS",
                 pano_drive_letter()) >= (int)sizeof(dir))
        return P2_ERR_OUTPUT_PATH;

    /* FIO_CreateFile() creates missing parents, and on this port
     * FIO_CreateDirectory() returns 1 for an existing folder.  Do not treat
     * that as an error and do not spend a card write logging it. */

    for (int i = 1; i <= 9999; i++)
    {
        char path[P2_MAX_PATH];
        if (snprintf(path, sizeof(path), "%s/PAN_%04d.%s",
                     dir, i, ext) >= (int)sizeof(path))
            return P2_ERR_OUTPUT_PATH;

        uint32_t size = 0;
        if (FIO_GetFileSize(path, &size) != 0)
        {
            if (snprintf(out, out_len, "%s", path) >= out_len)
                return P2_ERR_OUTPUT_PATH;
            return 1;
        }
    }

    return 0;
}


MODULE_CONFIGS_START()
    MODULE_CONFIG(pano_overlap)
    MODULE_CONFIG(pano_direction)
    MODULE_CONFIG(pano_model)
    MODULE_CONFIG(pano_seam)
    MODULE_CONFIG(pano_crop)
    MODULE_CONFIG(pano_frames)
    MODULE_CONFIG(pano_focal_mm)
    MODULE_CONFIG(pano_quality)
    MODULE_CONFIG(pano_output)
    MODULE_CONFIG(pano_decoder)
    MODULE_CONFIG(pano_align)
    MODULE_CONFIG(pano_plane)
    MODULE_CONFIG(pano_log)
MODULE_CONFIGS_END()
