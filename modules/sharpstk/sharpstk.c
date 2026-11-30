/**
 * sharpstk - lucky imaging / sharp stack for the Canon EOS 450D.
 *
 * Scores recent JPEGs, keeps the sharpest frames, auto-crops a bright/dark
 * target, aligns the crop with a sub-pixel centroid or correlation, stacks
 * in packed YUV12 and writes a weighted-average BMP/JPEG.  Originals are
 * never modified.
 */

#include <module.h>
#include "sharpstk.h"
#include <yuv12.h>
#ifdef FEATURE_ROM_JPEG_DECODER
#include <jpeg-rom-decode.h>
#endif

#define LOG_LINE_BUF 16384

CONFIG_INT("sharpstk.frames",  sharpstk_frames,  20);
CONFIG_INT("sharpstk.keep",    sharpstk_keep,     8);
CONFIG_INT("sharpstk.mode",    sharpstk_mode,     SHARPSTK_MODE_STACK);
CONFIG_INT("sharpstk.bestaction", sharpstk_best_action, SHARPSTK_BEST_BOTH);
CONFIG_INT("sharpstk.auto",    sharpstk_auto,     0);
CONFIG_INT("sharpstk.dir",     sharpstk_dir_index, 0);
CONFIG_INT("sharpstk.preset",  sharpstk_target_preset, SHARPSTK_PRESET_MOON);
CONFIG_INT("sharpstk.polarity", sharpstk_target_polarity, SHARPSTK_POL_BRIGHT);
CONFIG_INT("sharpstk.threshold", sharpstk_threshold, 67);
CONFIG_INT("sharpstk.minarea", sharpstk_min_area, 10);
CONFIG_INT("sharpstk.maxarea", sharpstk_max_area, 950);
CONFIG_INT("sharpstk.margin",  sharpstk_margin, 20);
CONFIG_INT("sharpstk.cropsize", sharpstk_crop_size, 2400);
CONFIG_INT("sharpstk.align",   sharpstk_align, SHARPSTK_ALIGN_AUTO);
CONFIG_INT("sharpstk.crop",    sharpstk_crop_mode, SHARPSTK_CROP_AUTO);
CONFIG_INT("sharpstk.stack",   sharpstk_stack_mode, SHARPSTK_STACK_WEIGHTED);
CONFIG_INT("sharpstk.sharpen", sharpstk_sharpen,  0);
CONFIG_INT("sharpstk.amount",  sharpstk_sharpen_amount, 50);
CONFIG_INT("sharpstk.log",     sharpstk_log,      0);
#ifdef FEATURE_ROM_JPEG_DECODER
#define SHARPSTK_HW_JPEG_DEFAULT 1
CONFIG_INT("sharpstk.output",  sharpstk_output, SHARPSTK_OUTPUT_JPEG);
CONFIG_INT("sharpstk.hw_jpeg", sharpstk_hw_jpeg, SHARPSTK_HW_JPEG_DEFAULT);
CONFIG_INT("sharpstk.hw_scale", sharpstk_hw_scale, 0);  /* 0 auto, 1, 2 */
CONFIG_INT("sharpstk.hw_max_kb", sharpstk_hw_max_kb, 6144);
CONFIG_INT("sharpstk.rom_defaults_v1", sharpstk_rom_defaults_v1, 0);
#else
CONFIG_INT("sharpstk.output",  sharpstk_output, SHARPSTK_OUTPUT_BMP);
#endif

volatile int sharpstk_request;
volatile int sharpstk_dir_scan_request;
volatile int sharpstk_auto_armed;
volatile int sharpstk_busy;
volatile int sharpstk_shutdown;
volatile int sharpstk_poll_alive;
volatile int sharpstk_worker_alive;
volatile int sharpstk_progress_current;
volatile int sharpstk_progress_total;
volatile int sharpstk_state = SHARPSTK_STATE_IDLE;
volatile int sharpstk_phase = SHARPSTK_PHASE_IDLE;

char sharpstk_status[64] = "idle";
char sharpstk_warning[64];
volatile int sharpstk_warn_level;

static volatile int sharpstk_log_busy;

static void sharpstk_ensure_extension(char* path, int size, const char* ext)
{
    if (!path || !path[0] || !ext || !ext[0])
        return;

    char* base = strrchr(path, '/');
    base = base ? base + 1 : path;

    char* dot = strrchr(base, '.');
    if (dot && dot[1])
        return;                 /* already has a non-empty extension */

    if (dot)
        *dot = 0;               /* drop a trailing dot */

    int n = strlen(path);
    if (n > 0 && n + 1 + strlen(ext) < (size_t)size)
    {
        path[n] = '.';
        strcpy(path + n + 1, ext);
    }
}

const char* sharpstk_drive_letter(void)
{
    struct card_info* card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

void sharpstk_set_status(const char* fmt, ...)
{
    if (!fmt)
        return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(sharpstk_status, sizeof(sharpstk_status), fmt, ap);
    va_end(ap);
}

void sharpstk_set_warning(int level, const char* fmt, ...)
{
    if (!fmt || level <= 0)
        return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(sharpstk_warning, sizeof(sharpstk_warning), fmt, ap);
    va_end(ap);
    sharpstk_warn_level = level;
}

void sharpstk_clear_warning(void)
{
    sharpstk_warning[0] = 0;
    sharpstk_warn_level = 0;
}

void sharpstk_logf(const char* fmt, ...)
{
    if (!fmt || !sharpstk_log || gui_menu_shown() || sharpstk_log_busy)
        return;

    sharpstk_log_busy = 1;

    char line[240];
    va_list ap;

    int n = snprintf(line, sizeof(line), "[SHARPSTK] ");
    if (n < 0 || n >= (int)sizeof(line))
    {
        sharpstk_log_busy = 0;
        return;
    }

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
    int p = snprintf(path, sizeof(path), "%s:/ML/LOGS/SHARPSTK.LOG",
                     sharpstk_drive_letter());
    if (p >= 0 && p < (int)sizeof(path))
    {
        uint8_t* bounce = fio_malloc(len);
        if (bounce)
        {
            memcpy(bounce, line, len);

            FILE* f = FIO_CreateFileOrAppend(path);
            if (f)
            {
                FIO_WriteFile(f, bounce, len);
                FIO_CloseFile(f);
            }

            fio_free(bounce);
        }
    }

    sharpstk_log_busy = 0;
}

int sharpstk_wait_menu_closed(void)
{
    if (!gui_menu_shown())
        return 1;

    SHARPSTK_TRACE("card I/O paused while ML menu is shown");

    while (gui_menu_shown())
    {
        if (sharpstk_shutdown)
            return 0;
        msleep(100);
    }

    SHARPSTK_TRACE("ML menu closed, resuming card I/O");
    return 1;
}

/* Safe copy: FIO_CopyFile() allocates its own buffer and can leave files
 * open on failure.  Use one bounded bounce buffer and verify the result. */
static int sharpstk_copy_file(const char* src, const char* dst)
{
    if (!src || !dst || !src[0] || !dst[0])
        return -1;

    if (!sharpstk_wait_menu_closed() || sharpstk_shutdown)
        return -1;

    uint32_t size = 0;
    if (FIO_GetFileSize(src, &size) != 0 || size == 0)
        return -2;

    FILE* in = FIO_OpenFile(src, O_RDONLY | O_SYNC);
    if (!in)
        return -3;

    FILE* out = FIO_CreateFile(dst);
    if (!out)
    {
        FIO_CloseFile(in);
        return -4;
    }

    uint8_t* buf = fio_malloc(SHARPSTK_COPY_BUF_SIZE);
    if (!buf)
    {
        FIO_CloseFile(in);
        FIO_CloseFile(out);
        FIO_RemoveFile(dst);
        return -5;
    }

    uint32_t left = size;
    int ok = 1;

    while (left > 0)
    {
        uint32_t want = left > SHARPSTK_COPY_BUF_SIZE
                      ? SHARPSTK_COPY_BUF_SIZE : left;
        int r = FIO_ReadFile(in, buf, want);
        if (r <= 0 || (uint32_t)r > want)
        {
            ok = 0;
            break;
        }

        clean_d_cache();
        int w = FIO_WriteFile(out, buf, r);
        if (w != r)
        {
            ok = 0;
            break;
        }

        left -= (uint32_t)r;

        if (sharpstk_shutdown || !sharpstk_wait_menu_closed())
        {
            ok = 0;
            break;
        }
    }

    FIO_CloseFile(in);
    FIO_CloseFile(out);
    fio_free(buf);

    if (ok)
    {
        uint32_t src_now = 0;
        uint32_t dst_now = 0;
        if (FIO_GetFileSize(src, &src_now) != 0 || src_now != size ||
            FIO_GetFileSize(dst, &dst_now) != 0 || dst_now != size)
            ok = 0;
    }

    if (!ok)
        FIO_RemoveFile(dst);

    return ok ? 0 : -6;
}

static int sharpstk_write_text_file(const char* path, const char* text)
{
    if (!path || !text || !path[0] || !text[0])
        return -1;

    if (!sharpstk_wait_menu_closed() || sharpstk_shutdown)
        return -1;

    int len = strlen(text);
    uint8_t* buf = fio_malloc(len);
    if (!buf)
        return -1;

    memcpy(buf, text, len);

    FILE* f = FIO_CreateFile(path);
    int wr = -1;
    int ok = 0;

    if (f)
    {
        clean_d_cache();
        wr = FIO_WriteFile(f, buf, len);
        FIO_CloseFile(f);

        if (wr != len)
        {
            /* Some cards/firmware report a different count even when the
             * data reached the file.  Trust the resulting file size. */
            uint32_t written = 0;
            if (FIO_GetFileSize(path, &written) == 0 &&
                written >= (uint32_t)len)
                wr = len;
        }

        ok = (wr == len);
    }

    fio_free(buf);

    if (!ok)
    {
        sharpstk_logf("txt failed: %s len=%d wr=%d", path, len, wr);
        FIO_RemoveFile(path);
        return -1;
    }

    return 0;
}

static void sharpstk_txt_path(const char* src, char* out, int size)
{
    if (!out || size <= 0)
        return;

    out[0] = 0;
    if (!src)
        return;

    snprintf(out, size, "%s", src);

    char* dot = strrchr(out, '.');
    char* slash = strrchr(out, '/');
    if (dot && (!slash || dot > slash))
    {
        strcpy(dot, ".TXT");
    }
    else
    {
        int n = strlen(out);
        if (n + 5 < size)
            strcpy(out + n, ".TXT");
    }
}

static int sharpstk_textf(char* buf, int size, int* pos,
                          const char* fmt, ...)
{
    if (!buf || !pos || *pos >= size)
        return 0;

    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *pos, size - *pos, fmt, ap);
    va_end(ap);

    if (n < 0 || *pos + n >= size)
        return 0;

    *pos += n;
    return 1;
}

static void sharpstk_date_str(char* out, int size)
{
    struct tm now;
    LoadCalendarFromRTC(&now);
    snprintf(out, size, "%04d-%02d-%02d %02d:%02d:%02d",
             now.tm_year + 1900, now.tm_mon + 1, now.tm_mday,
             now.tm_hour, now.tm_min, now.tm_sec);
}

static const char* sharpstk_align_name(int a)
{
    static const char* names[] = { "Auto", "Centroid", "Correlation", "Off" };
    if (a < 0 || a > SHARPSTK_ALIGN_OFF)
        a = 0;
    return names[a];
}

static const char* sharpstk_mode_name(int m)
{
    return m == SHARPSTK_MODE_BEST ? "Best" : "Stack";
}

static const char* sharpstk_stack_name(int s)
{
    return s == SHARPSTK_STACK_AVERAGE ? "Average" : "Weighted";
}

static const char* sharpstk_crop_name(int c)
{
    return c == SHARPSTK_CROP_CENTER ? "Center" : "Auto";
}

static const char* sharpstk_polarity_name(int p)
{
    return p == SHARPSTK_POL_DARK ? "Dark" : "Bright";
}

static const char* sharpstk_best_action_name(int a)
{
    static const char* names[] = { "Copy", "Report", "Copy+report" };
    if (a < 0 || a > SHARPSTK_BEST_BOTH)
        a = SHARPSTK_BEST_BOTH;
    return names[a];
}

static void sharpstk_format_shift(int q8, char* out, int size)
{
    int a = ABS(q8);
    snprintf(out, size, "%s%d.%02d",
             q8 < 0 ? "-" : "", a / 256, (a % 256) * 100 / 256);
}

static void sharpstk_format_permille(int v, char* out, int size)
{
    if (v < 0) v = 0;
    snprintf(out, size, "%d.%d%%", v / 10, v % 10);
}

typedef struct
{
    char path[SHARPSTK_MAX_PATH];
    int thumb_score;
    uint32_t full_score;
    int dx;
    int dy;
    int used_corr;
    int weight;
} sharpstk_used_frame_t;

static int sharpstk_write_stack_sidecar(
    const char* bmp_path, const char* dir_path,
    int want, int found, int keep, int processed, int skipped,
    int crop_w, int crop_h, int crop_x, int crop_y,
    int decode_scale, int full_w, int full_h,
    const sharpstk_used_frame_t* used)
{
    if (!bmp_path || !dir_path)
        return -1;

    char* buf = malloc(LOG_LINE_BUF);
    if (!buf)
        return -1;

    char txt_path[64];
    char date[32];
    char min_area[16];
    char max_area[16];
    char shift_x[24];
    char shift_y[24];
    int pos = 0;

    sharpstk_txt_path(bmp_path, txt_path, sizeof(txt_path));
    sharpstk_date_str(date, sizeof(date));
    sharpstk_format_permille(sharpstk_min_area, min_area, sizeof(min_area));
    sharpstk_format_permille(sharpstk_max_area, max_area, sizeof(max_area));

    sharpstk_textf(buf, LOG_LINE_BUF, &pos, "sharpstk stack\n");
    sharpstk_textf(buf, LOG_LINE_BUF, &pos, "date=%s\n", date);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos, "mode=%s\n", sharpstk_mode_name(sharpstk_mode));
    sharpstk_textf(buf, LOG_LINE_BUF, &pos, "dir=%s\n", dir_path);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos,
                   "frames_requested=%d found=%d keep=%d processed=%d skipped=%d\n",
                   want, found, keep, processed, skipped);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos,
                   "hw_scale=%d full=%dx%d\n", decode_scale, full_w, full_h);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos,
                   "crop=%s size=%d rect=%d,%d %dx%d\n",
                   sharpstk_crop_name(sharpstk_crop_mode),
                   sharpstk_crop_size / (decode_scale > 0 ? decode_scale : 1),
                   crop_x, crop_y, crop_w, crop_h);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos,
                   "preset=%s polarity=%s threshold=",
                   sharpstk_preset_name(sharpstk_target_preset),
                   sharpstk_polarity_name(sharpstk_target_polarity));
    if (sharpstk_threshold == 0)
        sharpstk_textf(buf, LOG_LINE_BUF, &pos, "Auto");
    else
        sharpstk_textf(buf, LOG_LINE_BUF, &pos, "%d%%", sharpstk_threshold);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos,
                   " min_area=%s max_area=%s margin=%d%%\n",
                   min_area, max_area, sharpstk_margin);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos,
                   "align=%s stack=%s sharpen=%d amount=%d\n",
                   sharpstk_align_name(sharpstk_align),
                   sharpstk_stack_name(sharpstk_stack_mode),
                   sharpstk_sharpen ? 1 : 0, sharpstk_sharpen_amount);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos,
                   "output=%s size=%dx%d\n", bmp_path, crop_w, crop_h);

    for (int i = 0; i < processed; i++)
    {
        if (!used || !used[i].path[0])
            break;

        sharpstk_format_shift(used[i].dx, shift_x, sizeof(shift_x));
        sharpstk_format_shift(used[i].dy, shift_y, sizeof(shift_y));

        sharpstk_textf(buf, LOG_LINE_BUF, &pos,
                       "frame %d path=%s thumb=%d full=%d shift=%s,%s align=%s weight=%d\n",
                       i + 1, used[i].path, used[i].thumb_score,
                       (int)used[i].full_score,
                       shift_x, shift_y,
                       used[i].used_corr ? "corr" : "cent",
                       used[i].weight);
    }

    int r = sharpstk_write_text_file(txt_path, buf);
    free(buf);
    return r;
}

static int sharpstk_write_best_report(
    const char* txt_path, const char* dir_path,
    int want, int found, int action,
    const sharpstk_frame_t* frames, int count,
    const char* best_path, int best_score,
    const char* output_path, int copy_ok, int full_report)
{
    if (!txt_path || !dir_path || !frames || count <= 0)
    {
        sharpstk_logf("report early: txt=%s dir=%s frames=%d count=%d",
                      txt_path ? txt_path : "(null)",
                      dir_path ? dir_path : "(null)",
                      frames ? 1 : 0, count);
        return 0;
    }

    char* buf = malloc(LOG_LINE_BUF);
    if (!buf)
    {
        sharpstk_logf("report: out of memory");
        return 0;
    }

    char date[32];
    int pos = 0;

    sharpstk_date_str(date, sizeof(date));

    sharpstk_textf(buf, LOG_LINE_BUF, &pos, "sharpstk best\n");
    sharpstk_textf(buf, LOG_LINE_BUF, &pos, "date=%s\n", date);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos, "mode=Best\n");
    sharpstk_textf(buf, LOG_LINE_BUF, &pos, "dir=%s\n", dir_path);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos,
                   "frames_requested=%d found=%d\n", want, found);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos, "action=%s\n",
                   sharpstk_best_action_name(action));
    sharpstk_textf(buf, LOG_LINE_BUF, &pos, "best=%s score=%d\n",
                   best_path, best_score);
    sharpstk_textf(buf, LOG_LINE_BUF, &pos, "output=%s copy=%s\n",
                   output_path ? output_path : "none",
                   copy_ok ? "ok" : (output_path ? "failed" : "none"));

    if (full_report)
    {
        for (int i = 0; i < count; i++)
        {
            sharpstk_textf(buf, LOG_LINE_BUF, &pos,
                           "candidate %d path=%s score=%d\n",
                           i + 1, frames[i].path, frames[i].score);
        }
    }

    sharpstk_logf("report write: %s len=%d", txt_path, pos);
    int r = sharpstk_write_text_file(txt_path, buf);
    sharpstk_logf("report write result=%d", r);
    free(buf);
    return (r == 0);
}

static void sharpstk_statusbar_progress(int cur, int total)
{
    char msg[64];
    snprintf(msg, sizeof(msg), "SharpStk: working %d/%d", cur, total);
    statusbar_message(msg, 0);
}

static int clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void sort_frames_by_score(sharpstk_frame_t* frames, int count)
{
    for (int i = 1; i < count; i++)
    {
        sharpstk_frame_t v = frames[i];
        int j = i - 1;

        while (j >= 0 && frames[j].score < v.score)
        {
            frames[j + 1] = frames[j];
            j--;
        }

        frames[j + 1] = v;
    }
}

/* The EXIF thumbnail may be 4:3 with black bars while the still is 3:2.
 * Fit the thumbnail content area to the image aspect before mapping. */
static void thumb_content_rect(int tw, int th, int iw, int ih,
                               int* x, int* y, int* w, int* h)
{
    *x = 0;
    *y = 0;
    *w = tw;
    *h = th;

    if (tw <= 0 || th <= 0 || iw <= 0 || ih <= 0)
        return;

    long lhs = (long)tw * ih;
    long rhs = (long)th * iw;

    if (lhs * 100 > rhs * 102)
    {
        int nw = (th * iw + ih / 2) / ih;
        if (nw >= 16 && nw < tw)
        {
            *x = (tw - nw) / 2;
            *w = nw;
        }
    }
    else if (lhs * 100 < rhs * 98)
    {
        int nh = (tw * ih + iw / 2) / iw;
        if (nh >= 16 && nh < th)
        {
            *y = (th - nh) / 2;
            *h = nh;
        }
    }
}

static uint32_t score_thumb_rect(const uint8_t* luma, int w, int h,
                                 int x0, int y0, int x1, int y1)
{
    if (!luma || x0 < 0 || y0 < 0 || x1 >= w || y1 >= h ||
        x0 + 2 > x1 || y0 + 2 > y1)
        return 0;

    uint64_t sum = 0;
    uint32_t count = 0;

    for (int y = y0 + 1; y < y1; y++)
    {
        const uint8_t* row = luma + (size_t)y * w;

        for (int x = x0 + 1; x < x1; x++)
        {
            int m = row[x];
            int lap = 4 * m - row[x - 1] - row[x + 1] -
                      luma[(size_t)(y - 1) * w + x] -
                      luma[(size_t)(y + 1) * w + x];
            if (lap < 0) lap = -lap;
            sum += (uint32_t)lap;
            count++;
        }
    }

    return count ? (uint32_t)(sum / count) : 0;
}

const char* sharpstk_preset_name(int preset)
{
    static const char* names[] = { "Moon", "Sun", "Planet", "Bright",
                                   "Product", "Manual" };
    if (preset < 0 || preset >= SHARPSTK_PRESET_COUNT)
        preset = 0;
    return names[preset];
}

void sharpstk_apply_target_preset(int preset)
{
    if (preset < 0 || preset >= SHARPSTK_PRESET_COUNT)
        preset = SHARPSTK_PRESET_MOON;

    sharpstk_target_preset = preset;
    sharpstk_target_polarity = SHARPSTK_POL_BRIGHT;
    sharpstk_threshold = 0;
    sharpstk_align = SHARPSTK_ALIGN_AUTO;

    switch (preset)
    {
        case SHARPSTK_PRESET_SUN:
        case SHARPSTK_PRESET_MOON:
            sharpstk_crop_mode = SHARPSTK_CROP_AUTO;
            sharpstk_threshold = 67;
            sharpstk_min_area = 10;
            sharpstk_max_area = 950;
            sharpstk_margin = 20;
            sharpstk_crop_size = 1600;
            break;

        case SHARPSTK_PRESET_PLANET:
            sharpstk_crop_mode = SHARPSTK_CROP_AUTO;
            sharpstk_threshold = 50;
            sharpstk_min_area = 1;
            sharpstk_max_area = 400;
            sharpstk_margin = 30;
            sharpstk_crop_size = 1600;
            break;

        case SHARPSTK_PRESET_BRIGHT:
            sharpstk_crop_mode = SHARPSTK_CROP_AUTO;
            sharpstk_threshold = 0;
            sharpstk_min_area = 5;
            sharpstk_max_area = 900;
            sharpstk_margin = 20;
            sharpstk_crop_size = 1600;
            break;

        case SHARPSTK_PRESET_PRODUCT:
            sharpstk_crop_mode = SHARPSTK_CROP_CENTER;
            sharpstk_min_area = 10;
            sharpstk_max_area = 950;
            sharpstk_margin = 0;
            sharpstk_crop_size = 2000;
            sharpstk_align = SHARPSTK_ALIGN_CORRELATE;
            break;

        case SHARPSTK_PRESET_MANUAL:
        default:
            sharpstk_crop_mode = SHARPSTK_CROP_CENTER;
            sharpstk_min_area = 10;
            sharpstk_max_area = 950;
            sharpstk_margin = 0;
            sharpstk_crop_size = 2400;
            sharpstk_align = SHARPSTK_ALIGN_CORRELATE;
            break;
    }

    sharpstk_crop_size = clamp_int(sharpstk_crop_size, 256, SHARPSTK_MAX_CROP);
}

static int analyze_thumbnail(sharpstk_frame_t* f, int img_w, int img_h)
{
    if (!f)
        return -1;

    uint8_t* luma = 0;
    int w = 0, h = 0;
    int r = sharpstk_decode_thumbnail_luma(f->path, &luma, &w, &h);

    f->score = 0;
    f->thumb_w = 0;
    f->thumb_h = 0;
    f->content_x = f->content_y = 0;
    f->content_w = f->content_h = 0;
    f->target_found = 0;
    f->target_x0 = f->target_y0 = f->target_x1 = f->target_y1 = 0;
    f->target_cx = f->target_cy = 0;

    if (r != 0 || !luma || w <= 0 || h <= 0)
    {
        if (luma)
            free(luma);
        return r ? r : -1;
    }

    f->thumb_w = w;
    f->thumb_h = h;
    thumb_content_rect(w, h, img_w, img_h,
                       &f->content_x, &f->content_y,
                       &f->content_w, &f->content_h);

    if (f->content_w <= 0 || f->content_h <= 0)
    {
        f->content_x = 0;
        f->content_y = 0;
        f->content_w = w;
        f->content_h = h;
    }

    f->score = (int)score_thumb_rect(luma, w, h,
                                     f->content_x, f->content_y,
                                     f->content_x + f->content_w - 1,
                                     f->content_y + f->content_h - 1);
    if (!f->score)
        f->score = (int)sharpstk_score_luma(luma, w, h);

    if (sharpstk_crop_mode == SHARPSTK_CROP_AUTO)
    {
        int x0, y0, x1, y1;
        if (sharpstk_find_target_bbox(luma, w, h,
                                      f->content_x, f->content_y,
                                      f->content_w, f->content_h,
                                      sharpstk_target_polarity == SHARPSTK_POL_DARK,
                                      sharpstk_threshold,
                                      sharpstk_min_area,
                                      sharpstk_max_area,
                                      &x0, &y0, &x1, &y1) == 0)
        {
            int ix0 = x0 < f->content_x ? f->content_x : x0;
            int iy0 = y0 < f->content_y ? f->content_y : y0;
            int ix1 = x1 >= f->content_x + f->content_w
                    ? f->content_x + f->content_w - 1 : x1;
            int iy1 = y1 >= f->content_y + f->content_h
                    ? f->content_y + f->content_h - 1 : y1;

            if (ix1 >= ix0 && iy1 >= iy0 &&
                (ix1 - ix0) >= 2 && (iy1 - iy0) >= 2)
            {
                f->target_found = 1;
                f->target_x0 = ix0;
                f->target_y0 = iy0;
                f->target_x1 = ix1;
                f->target_y1 = iy1;
                f->target_cx = (ix0 + ix1 + 1) / 2;
                f->target_cy = (iy0 + iy1 + 1) / 2;
            }
        }
    }

    free(luma);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* worker                                                                    */
/* ------------------------------------------------------------------------- */

#ifdef FEATURE_ROM_JPEG_DECODER
/* Pick the largest decode scale that fits the configured output cap.
 * Returns 1, 2, or 0 if neither fits.  Auto normally uses Full for S and
 * 1/2 for M/L with the default 6 MB cap. */
static int sharpstk_choose_scale(int full_w, int full_h)
{
    int maxkb = sharpstk_hw_max_kb;
    if (maxkb < 256)
        maxkb = 6144;
    if (maxkb > LOG_LINE_BUF)
        maxkb = LOG_LINE_BUF;   /* decoder hard cap */

    uint32_t max_alloc = (uint32_t)maxkb * 1024u;
    int forced = sharpstk_hw_scale;

    for (int scale = 1; scale <= 2; scale++)
    {
        if (forced == 1 || forced == 2)
            scale = forced;

        if ((full_w % scale) || (full_h % scale))
            break;

        int sw = full_w / scale;
        int sh = full_h / scale;

        if ((sw & 1) || (sh & 1))
            break;

        /* Keep the same headroom as jpeg-rom-decode.c: the engine writes
         * whole MCU rows past the nominal image, so it reserves 256 KB. */
        uint32_t bytes = ((uint32_t)sw * 3u / 2u) * (uint32_t)sh;
        if (bytes + (256u * 1024u) + 64u <= max_alloc)
            return scale;

        if (forced == 1 || forced == 2)
            break;
    }

    return 0;
}
#endif

static void sharpstk_worker_task(void* unused)
{
    (void)unused;

    sharpstk_worker_alive = 1;

    sharpstk_frame_t* frames = 0;
    sharpstk_used_frame_t* used = 0;
    uint8_t* accum = 0;
    uint8_t* weight = 0;
    uint8_t* crop = 0;
    uint8_t* crop_luma = 0;

    int crop_w = 0, crop_h = 0;
    int img_w = 0, img_h = 0;
    int decode_scale = 1;
    int full_w = 0, full_h = 0;
    int ref_crop_x = 0, ref_crop_y = 0;
    int ref_center_x = 0, ref_center_y = 0;
    int ref_cx_q8 = 0, ref_cy_q8 = 0;
    int have_ref = 0;
    int processed = 0;
    int crop_capped = 0;
    int target_missing = 0;

    uint8_t* ref_roi = 0;
    int ref_rw = 0, ref_rh = 0, ref_rx = 0, ref_ry = 0;
    int have_ref_roi = 0;

    msleep(300);

    if (!sharpstk_wait_menu_closed())
        goto done;

    /* Let Canon publish the last JPEG after an intervalometer or burst. */
    msleep(1000);

    if (sharpstk_shutdown)
        goto done;

    if (is_intervalometer_running())
    {
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status("intervalometer running");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "Stop the intervalometer before running.");
        goto done;
    }

    int want = clamp_int(sharpstk_frames, 2, SHARPSTK_MAX_FRAMES);
    int keep = clamp_int(sharpstk_keep, 1, SHARPSTK_MAX_KEEP);
    if (keep > want)
        keep = want;

    frames = malloc(sizeof(sharpstk_frame_t) * want);
    if (!frames)
    {
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status("out of memory");
        sharpstk_set_warning(MENU_WARN_ADVICE, "Cannot allocate the frame list.");
        goto done;
    }
    memset(frames, 0, sizeof(sharpstk_frame_t) * want);

    sharpstk_clear_warning();
    sharpstk_phase = SHARPSTK_PHASE_SCAN;
    int dirs = sharpstk_dir_count();
    int didx = sharpstk_dir_index;
    if (dirs <= 0 || didx < 0 || didx >= dirs)
        didx = 0;

    const char* dir_name = (didx == 0) ? "All DCIM" : sharpstk_dir_name(didx);
    const char* dir_path = (didx == 0) ? "B:/DCIM" : sharpstk_dir_path(didx);

    if (!sharpstk_wait_menu_closed())
        goto done;

    sharpstk_dir_save(dir_path);

    sharpstk_set_status("scanning %s...", dir_name);
    statusbar_message("SharpStk: scanning...", 0);
    sharpstk_progress_current = 0;
    sharpstk_progress_total = 0;

    int n;
    if (didx == 0)
        n = sharpstk_scan_latest(frames, want, want);
    else
        n = sharpstk_scan_folder(dir_path, frames, want, want);

    sharpstk_logf("scan: dir=%s requested=%d found=%d", dir_path, want, n);

    if (sharpstk_shutdown)
        goto done;

    if (n <= 0)
    {
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status(n < 0 ? "cannot read dir" : "no JPEGs found");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             n < 0 ? "Cannot read %s." : "No JPEGs in %s.",
                             dir_path);
        goto done;
    }

    if (keep > n)
        keep = n;

    int rr = -1;
    for (int i = 0; i < n; i++)
    {
        rr = sharpstk_get_jpeg_size(frames[i].path, &img_w, &img_h);
        if (rr == 0 && img_w > 0 && img_h > 0)
            break;
    }

    if (rr != 0 || img_w <= 0 || img_h <= 0)
    {
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status("cannot read JPEG size");
        sharpstk_set_warning(MENU_WARN_ADVICE, "Cannot read the JPEG header.");
        goto done;
    }

    full_w = img_w;
    full_h = img_h;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (sharpstk_hw_jpeg)
    {
        int br = jpeg_rom_backend_acquire(JPEG_BACKEND_ROM);
        if (br != JPEG_ROM_DECODE_OK)
        {
            sharpstk_state = SHARPSTK_STATE_ERROR;
            sharpstk_set_status("decoder busy; reboot");
            sharpstk_set_warning(MENU_WARN_ADVICE,
                                 "The ROM decoder was already used this boot.");
            goto done;
        }

        int sc = sharpstk_choose_scale(full_w, full_h);
        if (sc <= 0)
        {
            sharpstk_state = SHARPSTK_STATE_ERROR;
            sharpstk_set_status("HW scale does not fit");
            sharpstk_set_warning(MENU_WARN_ADVICE,
                                 "Raise sharpstk.hw_max_kb or use HW scale 1/2.");
            goto done;
        }

        decode_scale = sc;
        if (sc > 1)
        {
            img_w = full_w / sc;
            img_h = full_h / sc;
        }

        sharpstk_logf("decoder=hw full=%dx%d scale=%d work=%dx%d",
                      full_w, full_h, decode_scale, img_w, img_h);
    }
    else
    {
        int br = jpeg_rom_backend_acquire(JPEG_BACKEND_PICO);
        if (br != JPEG_ROM_DECODE_OK)
        {
            sharpstk_state = SHARPSTK_STATE_ERROR;
            sharpstk_set_status("decoder busy; reboot");
            sharpstk_set_warning(MENU_WARN_ADVICE,
                                 "The hardware decoder was used this boot.");
            goto done;
        }

        sharpstk_logf("decoder=picojpeg full=%dx%d", full_w, full_h);
    }
#else
    sharpstk_logf("decoder=picojpeg full=%dx%d", full_w, full_h);
#endif

    sharpstk_phase = SHARPSTK_PHASE_SCORE;
    sharpstk_progress_total = n;
    sharpstk_set_status("scoring 0/%d", n);
    sharpstk_statusbar_progress(0, n);

    for (int i = 0; i < n; i++)
    {
        if (sharpstk_shutdown)
            goto done;

        if (analyze_thumbnail(&frames[i], img_w, img_h) != 0)
        {
            frames[i].score = 0;
            frames[i].target_found = 0;
            sharpstk_logf("thumbnail failed: %s", frames[i].path);
        }

        sharpstk_progress_current = i + 1;
        sharpstk_set_status("scoring %d/%d", i + 1, n);
        sharpstk_statusbar_progress(i + 1, n);
        msleep(10);
    }

    sort_frames_by_score(frames, n);
    keep = clamp_int(keep, 1, n);

    if (sharpstk_mode == SHARPSTK_MODE_BEST)
    {
        if (!sharpstk_wait_menu_closed() || sharpstk_shutdown)
            goto done;

        if (is_intervalometer_running())
        {
            sharpstk_state = SHARPSTK_STATE_ERROR;
            sharpstk_set_status("intervalometer running");
            sharpstk_set_warning(MENU_WARN_ADVICE,
                                 "Stop the intervalometer before copying.");
            goto done;
        }

        int action = clamp_int(sharpstk_best_action,
                               SHARPSTK_BEST_COPY, SHARPSTK_BEST_BOTH);
        int do_copy = (action == SHARPSTK_BEST_COPY);
        int do_report = (action == SHARPSTK_BEST_REPORT);
        int full_report = (action != SHARPSTK_BEST_COPY);

        char jpg_path[64];
        char txt_path[64];
        int copy_ok = 0;

        jpg_path[0] = 0;
        txt_path[0] = 0;

        sharpstk_phase = SHARPSTK_PHASE_SAVE;

        if (do_copy)
        {
            char pattern[64];
            snprintf(pattern, sizeof(pattern), "%s:/DCIM/BEST%%04d.JPG",
                     sharpstk_drive_letter());

            int num = get_numbered_file_name(pattern, 9999,
                                             jpg_path, sizeof(jpg_path));
            if (num < 0)
                snprintf(jpg_path, sizeof(jpg_path), "%s:/DCIM/BEST.JPG",
                         sharpstk_drive_letter());

            sharpstk_set_status("copying best frame...");
            statusbar_message("SharpStk: copying best frame...", 0);

            int er = sharpstk_copy_file(frames[0].path, jpg_path);
            if (er != 0)
            {
                /* DCIM can be full or read-only; try the card root. */
                snprintf(jpg_path, sizeof(jpg_path), "%s:/BEST.JPG",
                         sharpstk_drive_letter());
                er = sharpstk_copy_file(frames[0].path, jpg_path);
            }

            copy_ok = (er == 0);
            sharpstk_txt_path(jpg_path, txt_path, sizeof(txt_path));
        }
        else
        {
            char pattern[64];
            snprintf(pattern, sizeof(pattern), "%s:/DCIM/BEST%%04d.TXT",
                     sharpstk_drive_letter());

            int num = get_numbered_file_name(pattern, 9999,
                                             txt_path, sizeof(txt_path));
            if (num < 0)
                snprintf(txt_path, sizeof(txt_path), "%s:/DCIM/BEST.TXT",
                         sharpstk_drive_letter());

            sharpstk_set_status("writing best report...");
            statusbar_message("SharpStk: writing best report...", 0);
        }

        int report_ok = sharpstk_write_best_report(
            txt_path, dir_path, want, n, action, frames, n,
            frames[0].path, frames[0].score,
            do_copy ? jpg_path : 0, copy_ok, full_report);

        sharpstk_logf("report call: path=%s action=%d full=%d result=%d",
                      txt_path, action, full_report, report_ok);

        const char* orig = strrchr(frames[0].path, '/');
        orig = orig ? orig + 1 : frames[0].path;

        // TODO: move to its own function
        if (do_copy)
        {
            const char* base = strrchr(jpg_path, '/');
            base = base ? base + 1 : jpg_path;

            sharpstk_state = SHARPSTK_STATE_DONE;
            sharpstk_set_status("best: %s -> %s", orig, base);
            {
                char msg[64];
                snprintf(msg, sizeof(msg), "SharpStk: best %s", base);
                statusbar_message(msg, 5000);
            }
            if (report_ok)
                sharpstk_set_warning(MENU_WARN_INFO, "Best %s -> %s +TXT",
                                     orig, base);
            else
                sharpstk_set_warning(MENU_WARN_ADVICE,
                                     "Best %s copied; TXT failed.", orig);

            sharpstk_logf("best: %s -> %s action=%s report=%s copy=ok",
                          frames[0].path, jpg_path,
                          sharpstk_best_action_name(action),
                          report_ok ? txt_path : "failed");

            if (!copy_ok){
                sharpstk_state = SHARPSTK_STATE_ERROR;
                sharpstk_set_status("image copy failed");
                sharpstk_set_warning(MENU_WARN_ADVICE,
                                 "Image copy failed: %s (%s)",
                                 orig, report_ok ? "report saved"
                                                 : "no report");
                sharpstk_logf("best copy failed %s -> %s action=%s report=%s",
                          frames[0].path, jpg_path,
                          sharpstk_best_action_name(action),
                          report_ok ? txt_path : "failed");
            	statusbar_message("SharpStk: Image copy failed", 0);
            }

        }
        else if (do_report)
        {
            const char* base = strrchr(txt_path, '/');
            base = base ? base + 1 : txt_path;

            sharpstk_state = report_ok ? SHARPSTK_STATE_DONE
                                       : SHARPSTK_STATE_ERROR;
            sharpstk_set_status(report_ok ? "best report: %s"
                                         : "best report failed", base);
            sharpstk_set_warning(report_ok ? MENU_WARN_INFO
                                           : MENU_WARN_ADVICE,
                                 report_ok ? "Best %s; report %s"
                                           : "Best %s; report failed.",
                                 orig, base);
            sharpstk_logf("best: %s report=%s action=%s",
                          frames[0].path, report_ok ? txt_path : "failed",
                          sharpstk_best_action_name(action));
	    if (report_ok){
                statusbar_message("SharpStk: Report saved.", 0);
	    }else{
                statusbar_message("SharpStk: writing report failed.", 0);
	    }
        }
        else
        {
            sharpstk_state = SHARPSTK_STATE_ERROR;
            sharpstk_set_status("best copy failed");
            sharpstk_set_warning(MENU_WARN_ADVICE,
                                 "Best copy failed: %s (%s)",
                                 orig, report_ok ? "report saved"
                                                 : "no report");
            sharpstk_logf("best copy failed %s -> %s action=%s report=%s",
                          frames[0].path, jpg_path,
                          sharpstk_best_action_name(action),
                          report_ok ? txt_path : "failed");
            statusbar_message("SharpStk: image copy failed (2?)", 0);
        }

        goto done;
    }

    used = malloc(sizeof(sharpstk_used_frame_t) * keep);
    if (used)
        memset(used, 0, sizeof(sharpstk_used_frame_t) * keep);
    else
        sharpstk_logf("sidecar: cannot allocate per-frame records");

    int ref_cw = frames[0].content_w > 0
               ? frames[0].content_w : frames[0].thumb_w;
    int ref_ch = frames[0].content_h > 0
               ? frames[0].content_h : frames[0].thumb_h;
    int ref_cx0 = frames[0].content_x;
    int ref_cy0 = frames[0].content_y;

    int max_crop = SHARPSTK_MAX_CROP / decode_scale;
    int min_crop = 256 / decode_scale;
    if (min_crop < 64) min_crop = 64;
    if (max_crop < 64) max_crop = 64;

    /* Choose the crop from the sharpest frame's target bbox. */
    if (sharpstk_crop_mode == SHARPSTK_CROP_AUTO &&
        frames[0].target_found && ref_cw > 0 && ref_ch > 0)
    {
        int bw = ((frames[0].target_x1 - frames[0].target_x0 + 1) * img_w) /
                 ref_cw;
        int bh = ((frames[0].target_y1 - frames[0].target_y0 + 1) * img_h) /
                 ref_ch;

        int margin = clamp_int(sharpstk_margin, 0, 100);
        crop_w = bw * (100 + margin) / 100;
        crop_h = bh * (100 + margin) / 100;

        if (crop_w < min_crop) crop_w = min_crop;
        if (crop_h < min_crop) crop_h = min_crop;

        if (crop_w > max_crop)
        {
            crop_w = max_crop;
            crop_capped = 1;
        }
        if (crop_h > max_crop)
        {
            crop_h = max_crop;
            crop_capped = 1;
        }
    }
    else
    {
        crop_w = clamp_int(sharpstk_crop_size / decode_scale,
                           min_crop, max_crop);
        crop_h = crop_w;
        if (sharpstk_crop_mode == SHARPSTK_CROP_AUTO)
            target_missing = 1;
    }

    crop_w = clamp_int(crop_w, 64, img_w);
    crop_h = clamp_int(crop_h, 64, img_h);

    /* The YUV12 crop and blend path works on 4-pixel chroma groups. */
    crop_w &= ~3;
    if (crop_w < 64)
        crop_w = 64;
    if (crop_w > img_w)
        crop_w = img_w & ~3;

    if (frames[0].target_found && ref_cw > 0 && ref_ch > 0)
    {
        ref_center_x = ((frames[0].target_cx - ref_cx0) * img_w) / ref_cw;
        ref_center_y = ((frames[0].target_cy - ref_cy0) * img_h) / ref_ch;
    }
    else
    {
        ref_center_x = img_w / 2;
        ref_center_y = img_h / 2;
    }

    ref_crop_x = clamp_int(ref_center_x - crop_w / 2, 0, img_w - crop_w);
    ref_crop_x &= ~3;
    ref_crop_y = clamp_int(ref_center_y - crop_h / 2, 0, img_h - crop_h);

    uint32_t accum_bytes = yuv12_bytes(crop_w, crop_h);
    accum = yuv12_alloc(accum_bytes);
    weight = malloc((size_t)crop_w * crop_h);
    if (!accum || !weight)
    {
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status("out of memory");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "Cannot allocate the %dx%d crop buffers.",
                             crop_w, crop_h);
        goto done;
    }
    memset(accum, 0, accum_bytes);
    memset(weight, 0, (size_t)crop_w * crop_h);

    int base_weight = 255 / keep;
    if (base_weight < 1)
        base_weight = 1;

    int min_score = frames[0].score;
    int max_score = frames[0].score;
    for (int i = 1; i < keep; i++)
    {
        if (frames[i].score < min_score) min_score = frames[i].score;
        if (frames[i].score > max_score) max_score = frames[i].score;
    }

    sharpstk_phase = SHARPSTK_PHASE_BLEND;
    sharpstk_progress_total = keep;
    sharpstk_set_status("blending 0/%d", keep);
    sharpstk_statusbar_progress(0, keep);

    for (int i = 0; i < keep; i++)
    {
        if (sharpstk_shutdown)
            goto done;

        sharpstk_frame_t* f = &frames[i];

        int fx = ref_crop_x;
        int fy = ref_crop_y;

        if (f->target_found && frames[0].target_found &&
            f->content_w > 0 && f->content_h > 0 &&
            ref_cw > 0 && ref_ch > 0)
        {
            int f_norm_x = ((f->target_cx - f->content_x) * 1024) /
                           f->content_w;
            int r_norm_x = ((frames[0].target_cx - ref_cx0) * 1024) / ref_cw;
            int f_norm_y = ((f->target_cy - f->content_y) * 1024) /
                           f->content_h;
            int r_norm_y = ((frames[0].target_cy - ref_cy0) * 1024) / ref_ch;

            int est_cx = ref_center_x +
                         ((f_norm_x - r_norm_x) * img_w) / 1024;
            int est_cy = ref_center_y +
                         ((f_norm_y - r_norm_y) * img_h) / 1024;

            fx = clamp_int(est_cx - crop_w / 2, 0, img_w - crop_w);
            fx &= ~3;
            fy = clamp_int(est_cy - crop_h / 2, 0, img_h - crop_h);
        }

        int cw = crop_w;
        int ch = crop_h;
        int fw = 0, fh = 0;
        int er = sharpstk_extract_crop(f->path, fx, fy, cw, ch,
                                       decode_scale,
                                       &crop, &cw, &ch, &fw, &fh);
        if (er != 0)
        {
            sharpstk_logf("crop failed %s: %d", f->path, er);
            if (crop) { yuv12_free(crop); crop = 0; }
            continue;
        }

        if (fw != img_w || fh != img_h || cw != crop_w || ch != crop_h)
        {
            sharpstk_logf("skip %s: %dx%d crop %dx%d", f->path, fw, fh, cw, ch);
            yuv12_free(crop);
            crop = 0;
            continue;
        }

        crop_luma = malloc((size_t)cw * ch);
        if (!crop_luma)
        {
            sharpstk_logf("skip %s: luma allocation failed", f->path);
            yuv12_free(crop);
            crop = 0;
            continue;
        }

        sharpstk_yuv_to_luma(crop, yuv12_stride(cw), cw, ch, crop_luma);

        uint32_t fscore = sharpstk_score_luma(crop_luma, cw, ch);
        int ccx = 0, ccy = 0;
        int ok_centroid = (sharpstk_centroid_luma(crop_luma, cw, ch,
                                                  &ccx, &ccy) == 0);

        int use_corr = (sharpstk_align == SHARPSTK_ALIGN_AUTO ||
                        sharpstk_align == SHARPSTK_ALIGN_CORRELATE);

        if (!have_ref)
        {
            if (ok_centroid)
            {
                ref_cx_q8 = ccx;
                ref_cy_q8 = ccy;
            }
            else
            {
                ref_cx_q8 = (cw / 2) << 8;
                ref_cy_q8 = (ch / 2) << 8;
            }
            have_ref = 1;

            if (use_corr)
            {
                have_ref_roi = (sharpstk_make_ref_roi(crop_luma, cw, ch,
                                                      SHARPSTK_SEARCH,
                                                      &ref_roi, &ref_rw,
                                                      &ref_rh, &ref_rx,
                                                      &ref_ry) == 0);
                if (!have_ref_roi)
                    sharpstk_logf("correlation ROI unavailable; centroid fallback");
            }
        }

        int dx = 0, dy = 0;
        int used_corr = 0;

        if (processed > 0 && use_corr && have_ref_roi)
        {
            if (sharpstk_align_correlation(crop_luma, cw, ch,
                                           ref_roi, ref_rw, ref_rh,
                                           ref_rx, ref_ry, SHARPSTK_SEARCH,
                                           &dx, &dy) == 0)
            {
                used_corr = 1;
            }
        }

        if (!used_corr && sharpstk_align != SHARPSTK_ALIGN_OFF && ok_centroid)
        {
            dx = ccx - ref_cx_q8;
            dy = ccy - ref_cy_q8;
        }

        /* A huge residual means the crop is not following the target. */
        if (ABS(dx) > ((cw / 4) << 8) || ABS(dy) > ((ch / 4) << 8))
        {
            sharpstk_logf("skip %s: shift %d.%02d,%d.%02d too large",
                          f->path, dx / 256, ABS(dx % 256),
                          dy / 256, ABS(dy % 256));
            free(crop_luma);
            crop_luma = 0;
            yuv12_free(crop);
            crop = 0;
            continue;
        }

        int frame_weight = base_weight;
        if (sharpstk_stack_mode == SHARPSTK_STACK_WEIGHTED &&
            max_score > min_score)
        {
            int norm = (f->score - min_score) * 255 / (max_score - min_score);
            norm = clamp_int(norm, 0, 255);
            frame_weight = 1 + (norm * (base_weight - 1)) / 255;
            frame_weight = clamp_int(frame_weight, 1, 255);
        }

        int force = (processed == 0);
        sharpstk_blend_crop(accum, weight, crop_w, crop_h,
                            crop, cw, ch, dx, dy, frame_weight, force);

        if (used && processed < keep)
        {
            sharpstk_used_frame_t* u = &used[processed];
            snprintf(u->path, sizeof(u->path), "%s", f->path);
            u->thumb_score = f->score;
            u->full_score = fscore;
            u->dx = dx;
            u->dy = dy;
            u->used_corr = used_corr;
            u->weight = frame_weight;
        }

        processed++;
        free(crop_luma);
        crop_luma = 0;
        yuv12_free(crop);
        crop = 0;

        sharpstk_logf("frame %d score=%u thumb=%d shift=%d.%02d,%d.%02d w=%d %s",
                      i, (unsigned)fscore, f->score,
                      dx / 256, ABS(dx % 256),
                      dy / 256, ABS(dy % 256), frame_weight,
                      used_corr ? "corr" : "cent");

        sharpstk_progress_current = i + 1;
        sharpstk_set_status("blending %d/%d", i + 1, keep);
        sharpstk_statusbar_progress(i + 1, keep);
        msleep(10);
    }

    if (processed <= 0)
    {
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status("no frames processed");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "No selected frame could be decoded.");
        goto done;
    }

    /* The weight map is not needed for the output. */
    free(weight);
    weight = 0;

    if (sharpstk_sharpen && sharpstk_sharpen_amount > 0)
    {
        if (!sharpstk_unsharp_yuv(accum, crop_w, crop_h,
                                  sharpstk_sharpen_amount))
        {
            sharpstk_set_warning(MENU_WARN_ADVICE,
                                 "Sharpening skipped (out of memory).");
        }
    }

    sharpstk_phase = SHARPSTK_PHASE_WAIT_SAVE;
    sharpstk_set_status("finished; close menu to save");
    statusbar_message("SharpStk: finished; close menu to save", 0);

    if (!sharpstk_wait_menu_closed() || sharpstk_shutdown)
        goto done;

    if (is_intervalometer_running())
    {
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status("intervalometer running");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "Stop the intervalometer before writing the output.");
        goto done;
    }

    sharpstk_phase = SHARPSTK_PHASE_SAVE;
    sharpstk_set_status("saving...");
    statusbar_message("SharpStk: saving...", 0);

#ifdef FEATURE_ROM_JPEG_ENCODER
    int use_bmp = (sharpstk_output != SHARPSTK_OUTPUT_JPEG);
    int use_jpg = (sharpstk_output != SHARPSTK_OUTPUT_BMP);
#else
    int use_bmp = 1;
    int use_jpg = 0;
#endif
    const char* out_label = (use_bmp && use_jpg) ? "BMP+JPEG"
                           : (use_jpg ? "JPEG" : "BMP");

    char path[64];
    char path2[64];
    path[0] = 0;
    path2[0] = 0;

    if (use_bmp && use_jpg)
    {
        char pat_bmp[64];
        char pat_jpg[64];
        snprintf(pat_bmp, sizeof(pat_bmp), "%s:/DCIM/SHP%%04d.BMP",
                 sharpstk_drive_letter());
        snprintf(pat_jpg, sizeof(pat_jpg), "%s:/DCIM/SHP%%04d.JPG",
                 sharpstk_drive_letter());

        int found = -1;
        for (int num = 0; num <= 9999; num++)
        {
            snprintf(path, sizeof(path), pat_bmp, num);
            snprintf(path2, sizeof(path2), pat_jpg, num);
            uint32_t s1 = 0, s2 = 0;
            if (FIO_GetFileSize(path, &s1) != 0 &&
                FIO_GetFileSize(path2, &s2) != 0)
            {
                found = num;
                break;
            }
        }

        if (found < 0)
        {
            snprintf(path, sizeof(path), "%s:/SHARPSTK.BMP",
                     sharpstk_drive_letter());
            snprintf(path2, sizeof(path2), "%s:/SHARPSTK.JPG",
                     sharpstk_drive_letter());
        }
    }
    else
    {
        char pattern[64];
        if (use_jpg)
        {
            snprintf(pattern, sizeof(pattern), "%s:/DCIM/SHP%%04d.JPG",
                     sharpstk_drive_letter());
        }
        else
        {
            snprintf(pattern, sizeof(pattern), "%s:/DCIM/SHP%%04d.BMP",
                     sharpstk_drive_letter());
        }

        int num = get_numbered_file_name(pattern, 9999, path, sizeof(path));
        if (num < 0)
        {
            if (use_jpg)
                snprintf(path, sizeof(path), "%s:/SHARPSTK.JPG",
                         sharpstk_drive_letter());
            else
                snprintf(path, sizeof(path), "%s:/SHARPSTK.BMP",
                         sharpstk_drive_letter());
        }
    }

    sharpstk_ensure_extension(path, sizeof(path), use_bmp ? "BMP" : "JPG");
    if (path2[0])
        sharpstk_ensure_extension(path2, sizeof(path2), "JPG");

    int bmp_ok = 1;
    int jpg_ok = 1;

    if (use_bmp)
        bmp_ok = sharpstk_write_bmp(path, accum, crop_w, crop_h);

#ifdef FEATURE_ROM_JPEG_ENCODER
    if (use_jpg)
    {
        const char* jpg_path = path2[0] ? path2 : path;
        jpg_ok = sharpstk_write_jpeg(jpg_path, accum, crop_w, crop_h);
    }
#endif

    int ok = (!use_bmp || bmp_ok) && (!use_jpg || jpg_ok);
    if (!ok && use_bmp && use_jpg && (bmp_ok || jpg_ok))
    {
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "Only %s was written.", bmp_ok ? "BMP" : "JPEG");
    }

    if (ok)
    {
        const char* base = strrchr(path, '/');
        base = base ? base + 1 : path;

        sharpstk_state = SHARPSTK_STATE_DONE;
        sharpstk_set_status("saved %s (%d/%d)", base, processed, n);
        {
            char msg[64];
            snprintf(msg, sizeof(msg), "SharpStk: saved %s (%d/%d)",
                     base, processed, n);
            statusbar_message(msg, 5000);
        }

        int sidecar_ok = (sharpstk_write_stack_sidecar(
                              path, dir_path, want, n, keep,
                              processed, keep - processed,
                              crop_w, crop_h, ref_crop_x, ref_crop_y,
                              decode_scale, full_w, full_h,
                              used) == 0);

        if (!sidecar_ok)
            sharpstk_set_warning(MENU_WARN_ADVICE,
                                 "Image saved; TXT sidecar failed.");
        else if (crop_capped)
            sharpstk_set_warning(MENU_WARN_INFO,
                                 "Target larger than %d px; center crop used.",
                                 max_crop);
        else if (target_missing)
            sharpstk_set_warning(MENU_WARN_INFO,
                                 "Target not detected; center crop used.");
        else if (processed < keep)
            sharpstk_set_warning(MENU_WARN_INFO,
                                 "Stacked %d/%d selected frames.",
                                 processed, keep);
        else if (decode_scale > 1)
            sharpstk_set_warning(MENU_WARN_INFO,
                                 "HW 1/2 decode; output is %dx%d.",
                                 crop_w, crop_h);
        else
            sharpstk_set_warning(MENU_WARN_INFO,
                                 "Stacked %d frames (%dx%d %s).",
                                 processed, crop_w, crop_h, out_label);

        sharpstk_logf("saved %s frames=%d/%d crop=%dx%d at %d,%d "
                      "scale=%d sidecar=%s",
                      path, processed, n, crop_w, crop_h,
                      ref_crop_x, ref_crop_y, decode_scale,
                      sidecar_ok ? "ok" : "failed");
    }
    else
    {
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status("write failed");
        sharpstk_set_warning(MENU_WARN_ADVICE, "Cannot write the image.");
        sharpstk_logf("write failed: %s", path);
    }

done:
    sharpstk_phase = SHARPSTK_PHASE_IDLE;

    if (sharpstk_state == SHARPSTK_STATE_ERROR)
    {
        char msg[64];
        snprintf(msg, sizeof(msg), "SharpStk: %s", sharpstk_status);
        statusbar_message(msg, 5000);
    }

    if (accum) yuv12_free(accum);
    if (weight) free(weight);
    if (crop_luma) free(crop_luma);
    if (crop) yuv12_free(crop);
    if (ref_roi) free(ref_roi);
    if (used) free(used);
    if (frames) free(frames);

    sharpstk_progress_current = 0;
    sharpstk_progress_total = 0;
    sharpstk_busy = 0;
    sharpstk_worker_alive = 0;
}

static void sharpstk_dir_worker_task(void* unused)
{
    (void)unused;

    sharpstk_worker_alive = 1;

    msleep(300);

    if (!sharpstk_wait_menu_closed())
        goto done;

    msleep(500);

    if (sharpstk_shutdown)
        goto done;

    if (is_intervalometer_running())
    {
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status("intervalometer running");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "Stop the intervalometer before scanning dirs.");
        goto done;
    }

    int n = sharpstk_scan_dirs();
    if (n > 0)
    {
        sharpstk_state = SHARPSTK_STATE_DONE;
        sharpstk_set_status("dirs: %d; open menu", n);
        sharpstk_set_warning(MENU_WARN_INFO,
                             "Directory list updated; open menu -> Dir.");
        statusbar_message("SharpStk: dirs updated", 5000);
        sharpstk_logf("dirs: found=%d", n);
    }
    else
    {
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status("no dirs");
        sharpstk_set_warning(MENU_WARN_ADVICE, "No directories found.");
    }

done:
    sharpstk_phase = SHARPSTK_PHASE_IDLE;
    sharpstk_progress_current = 0;
    sharpstk_progress_total = 0;
    sharpstk_busy = 0;
    sharpstk_worker_alive = 0;
}

static void sharpstk_start_dir_worker(void)
{
    if (sharpstk_busy || sharpstk_shutdown)
        return;

    sharpstk_busy = 1;
    sharpstk_worker_alive = 1;
    sharpstk_state = SHARPSTK_STATE_RUNNING;
    sharpstk_clear_warning();
    sharpstk_set_status("scanning dirs...");
    statusbar_message("SharpStk: scanning dirs...", 0);

    struct task* t = task_create("Sharp_Dirs", 0x1b, 0x2000,
                                 sharpstk_dir_worker_task, 0);
    if (!t)
    {
        sharpstk_busy = 0;
        sharpstk_worker_alive = 0;
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status("cannot start dir task");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "Cannot start the directory scan.");
        statusbar_message("SharpStk: dir scan failed", 5000);
        info_led_blink(4, 100, 100);
        SHARPSTK_TRACE("dir worker task_create failed");
    }
}

static void sharpstk_start_worker(void)
{
    if (sharpstk_busy || sharpstk_shutdown)
        return;

    sharpstk_busy = 1;
    sharpstk_worker_alive = 1;
    sharpstk_state = SHARPSTK_STATE_RUNNING;
    sharpstk_progress_current = 0;
    sharpstk_progress_total = 0;
    sharpstk_clear_warning();
    sharpstk_set_status("starting...");
    statusbar_message("SharpStk: starting...", 0);

    struct task* t = task_create("Sharp_Work", 0x1b, 0x4000,
                                 sharpstk_worker_task, 0);
    if (!t)
    {
        sharpstk_busy = 0;
        sharpstk_worker_alive = 0;
        sharpstk_state = SHARPSTK_STATE_ERROR;
        sharpstk_set_status("cannot start task");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "Cannot start the sharp stack worker.");
        statusbar_message("SharpStk: cannot start task", 5000);
        info_led_blink(4, 100, 100);
        SHARPSTK_TRACE("worker task_create failed");
    }
}

/* ------------------------------------------------------------------------- */
/* poll task                                                                 */
/* ------------------------------------------------------------------------- */

static void sharpstk_poll_task(void* unused)
{
    (void)unused;

    msleep(500);

    int prev_busy = 0;
    int prev_running = is_intervalometer_running();
    int prev_auto = sharpstk_auto;
    int led_on = 0;
    uint32_t led_next = 0;

    sharpstk_auto_armed = sharpstk_auto && prev_running;

    while (!sharpstk_shutdown)
    {
        uint32_t now = get_ms_clock_value();
        int running = is_intervalometer_running();
        int auto_mode = sharpstk_auto;

        if (sharpstk_busy)
        {
            if ((int32_t)(now - led_next) >= 0)
            {
                led_on = !led_on;
                if (led_on) info_led_on(); else info_led_off();
                led_next = now + 500;
            }
        }
        else if (led_on)
        {
            info_led_off();
            led_on = 0;
        }

        if (prev_busy && !sharpstk_busy)
        {
            info_led_off();
            led_on = 0;
            if (sharpstk_state == SHARPSTK_STATE_DONE)
                info_led_blink(2, 100, 100);
            else if (sharpstk_state == SHARPSTK_STATE_ERROR)
                info_led_blink(4, 100, 100);
        }
        prev_busy = sharpstk_busy;

        if (!auto_mode)
        {
            sharpstk_auto_armed = 0;
        }
        else if (running && (!prev_running || !prev_auto))
        {
            sharpstk_auto_armed = 1;
            sharpstk_set_status("auto: waiting for stop");
            sharpstk_logf("auto: armed");
        }

        if (auto_mode && !running && prev_running && sharpstk_auto_armed)
        {
            sharpstk_auto_armed = 0;

            if (sharpstk_busy)
            {
                sharpstk_set_status("auto: busy, skipped");
                sharpstk_set_warning(MENU_WARN_ADVICE,
                                     "Auto run skipped: worker was busy.");
                statusbar_message("SharpStk: auto skipped (busy)", 3000);
                sharpstk_logf("auto: sequence stopped while busy");
            }
            else
            {
                sharpstk_request = 1;
                sharpstk_set_status("auto: waiting for card");
                sharpstk_logf("auto: sequence stopped, queued");
            }
        }

        if (sharpstk_dir_scan_request && !sharpstk_busy)
        {
            if (gui_menu_shown())
            {
                sharpstk_set_status("dirs queued: close menu");
            }
            else if (is_intervalometer_running())
            {
                sharpstk_dir_scan_request = 0;
                sharpstk_set_status("intervalometer running");
                sharpstk_set_warning(MENU_WARN_ADVICE,
                                     "Stop the intervalometer before scanning dirs.");
                statusbar_clear();
            }
            else
            {
                sharpstk_dir_scan_request = 0;
                sharpstk_start_dir_worker();
            }
        }

        if (sharpstk_request && !sharpstk_busy)
        {
            if (gui_menu_shown())
            {
                sharpstk_set_status("queued: close menu");
            }
            else if (is_intervalometer_running())
            {
                sharpstk_request = 0;
                sharpstk_set_status("intervalometer running");
                sharpstk_set_warning(MENU_WARN_ADVICE,
                                     "Stop the intervalometer before running.");
                statusbar_clear();
            }
            else
            {
                sharpstk_request = 0;
                sharpstk_start_worker();
            }
        }

        prev_running = running;
        prev_auto = auto_mode;
        msleep(100);
    }

    sharpstk_auto_armed = 0;
    info_led_off();
    sharpstk_poll_alive = 0;
}

/* ------------------------------------------------------------------------- */
/* menu request                                                              */
/* ------------------------------------------------------------------------- */

void sharpstk_request_run(void)
{
    if (sharpstk_shutdown)
        return;

    if (sharpstk_busy)
    {
        sharpstk_set_status("busy");
        sharpstk_set_warning(MENU_WARN_ADVICE, "A stack is already running.");
        return;
    }

    if (is_intervalometer_running())
    {
        sharpstk_set_status("intervalometer running");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "Stop the intervalometer before running.");
        return;
    }

    sharpstk_clear_warning();
    sharpstk_state = SHARPSTK_STATE_IDLE;
    sharpstk_request = 1;
    sharpstk_set_status("queued: close menu");
    statusbar_message("SharpStk: queued; close menu", 0);
}

void sharpstk_request_dirs(void)
{
    if (sharpstk_shutdown)
        return;

    if (sharpstk_busy)
    {
        sharpstk_set_status("busy");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "A stack or dir scan is already running.");
        return;
    }

    if (is_intervalometer_running())
    {
        sharpstk_set_status("intervalometer running");
        sharpstk_set_warning(MENU_WARN_ADVICE,
                             "Stop the intervalometer before scanning dirs.");
        return;
    }

    sharpstk_clear_warning();
    sharpstk_state = SHARPSTK_STATE_IDLE;
    sharpstk_dir_scan_request = 1;
    sharpstk_set_status("dirs queued: close menu");
    statusbar_message("SharpStk: dirs queued; close menu", 0);
}

/* ------------------------------------------------------------------------- */
/* module init / deinit                                                      */
/* ------------------------------------------------------------------------- */

static unsigned int sharpstk_init(void)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    if (!sharpstk_rom_defaults_v1)
    {
        sharpstk_hw_jpeg = 1;
        sharpstk_rom_defaults_v1 = 1;
    }
#endif
    sharpstk_menu_add();

    /* Keep init light: no card I/O and no large allocations here. */
    sharpstk_shutdown = 0;
    sharpstk_request = 0;
    sharpstk_dir_scan_request = 0;
    sharpstk_auto_armed = 0;
    sharpstk_busy = 0;
    sharpstk_worker_alive = 0;
    sharpstk_progress_current = 0;
    sharpstk_progress_total = 0;
    sharpstk_state = SHARPSTK_STATE_IDLE;
    sharpstk_phase = SHARPSTK_PHASE_IDLE;
    sharpstk_set_status("ready");
    sharpstk_clear_warning();
    statusbar_clear();
    sharpstk_poll_alive = 1;

    struct task* t = task_create("Sharp_Poll", 0x1a, 0x2000,
                                 sharpstk_poll_task, 0);
    if (!t)
    {
        sharpstk_poll_alive = 0;
        SHARPSTK_TRACE("poll task_create failed");
    }

    return 0;
}

static unsigned int sharpstk_deinit(void)
{
    sharpstk_shutdown = 1;
    sharpstk_request = 0;
    sharpstk_dir_scan_request = 0;
    sharpstk_auto_armed = 0;

    for (int i = 0; i < 200 && (sharpstk_poll_alive || sharpstk_worker_alive); i++)
        msleep(50);

    if (sharpstk_poll_alive || sharpstk_worker_alive)
        SHARPSTK_TRACE("deinit: tasks still running (poll=%d worker=%d)",
                       sharpstk_poll_alive, sharpstk_worker_alive);

    statusbar_clear();
    info_led_off();

    if (!sharpstk_worker_alive)
        sharpstk_release_buffers();

    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(sharpstk_init)
    MODULE_DEINIT(sharpstk_deinit)
    MODULE_LONGNAME("Sharp Stack")
MODULE_INFO_END()

MODULE_CBRS_START()
    /* Polled from sharpstk_poll_task; CBR_SHOOT_TASK does not fire here. */
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(sharpstk_frames)
    MODULE_CONFIG(sharpstk_keep)
    MODULE_CONFIG(sharpstk_mode)
    MODULE_CONFIG(sharpstk_best_action)
    MODULE_CONFIG(sharpstk_auto)
    MODULE_CONFIG(sharpstk_dir_index)
    MODULE_CONFIG(sharpstk_target_preset)
    MODULE_CONFIG(sharpstk_target_polarity)
    MODULE_CONFIG(sharpstk_threshold)
    MODULE_CONFIG(sharpstk_min_area)
    MODULE_CONFIG(sharpstk_max_area)
    MODULE_CONFIG(sharpstk_margin)
    MODULE_CONFIG(sharpstk_crop_size)
    MODULE_CONFIG(sharpstk_align)
    MODULE_CONFIG(sharpstk_crop_mode)
    MODULE_CONFIG(sharpstk_output)
    MODULE_CONFIG(sharpstk_stack_mode)
    MODULE_CONFIG(sharpstk_sharpen)
    MODULE_CONFIG(sharpstk_sharpen_amount)
    MODULE_CONFIG(sharpstk_log)
#ifdef FEATURE_ROM_JPEG_DECODER
    MODULE_CONFIG(sharpstk_hw_jpeg)
    MODULE_CONFIG(sharpstk_hw_scale)
    MODULE_CONFIG(sharpstk_hw_max_kb)
#endif
MODULE_CONFIGS_END()
