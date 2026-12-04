/* Shared helpers: status/logging, safe card strings, config-derived helpers. */

#include "tl_video.h"

static volatile int tl_log_busy;

int tl_video_get_fps(void)
{
    /* Append-only order: the first three entries must stay 24/25/30 so that
     * configs saved before the extra rates keep their meaning. */
    static const int rates[] = { 24, 25, 30, 15, 12, 10, 8, 60, 20 };
    int count = (int)(sizeof(rates) / sizeof(rates[0]));

    if (tl_video_fps_index < 0 || tl_video_fps_index >= count)
        return 24;

    return rates[tl_video_fps_index];
}

uint32_t tl_video_split_bytes(int split_mb)
{
    if (split_mb <= 0)
        return 0;

    /* FIO_SeekSkipFile() is int32_t-based on this port, but the AVI writer
     * never seeks past 2 GB (see tl_video_avi.c), so the split can use the
     * full 4 GB card limit.  The cap also keeps the 32-bit RIFF sizes valid. */
    if (split_mb > TL_MAX_SPLIT_MB)
        split_mb = TL_MAX_SPLIT_MB;

    return (uint32_t)split_mb * 1024ul * 1024ul;
}

int tl_files_per_interval(void)
{
    int extra = get_config_var("shoot.num");
    if (extra < 0)
        extra = 0;
    if (extra > 99)
        extra = 99;

    int n = extra + 1;

    if (get_config_var("hdr.enabled"))
    {
        int frames = get_config_var("hdr.frames");
        if (frames < 1)
            frames = 1;
        if (frames > 16)
            frames = 16;
        n *= frames;
        if (n > 256)
            n = 256;
    }

    return n;
}

void tl_set_status(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tl_status, sizeof(tl_status), fmt, ap);
    va_end(ap);
}

const char* tl_drive_letter(void)
{
    struct card_info* card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

const char* tl_safe_file_prefix(void)
{
    const char* prefix = get_file_prefix();
    return prefix ? prefix : "IMG_";
}

int tl_card_file_number(void)
{
    struct card_info* card = get_shooting_card();
    return card ? card->file_number : 0;
}

/* Compact per-run log on the card.  dm.log is capped at ~2 MB on this port
 * and can fill up before the intervalometer stops, which makes the critical
 * falling-edge/finalisation messages disappear. */
static int tl_log_path(char* path, int len)
{
    int n = snprintf(path, len, "%s:/ML/LOGS/TL_VIDEO.LOG",
                     tl_drive_letter());
    return n >= 0 && n < len;
}

void tl_logf(const char* fmt, ...)
{
    if (!tl_video_log_enabled || gui_menu_shown() || tl_log_busy)
        return;

    tl_log_busy = 1;

    char line[240];
    va_list ap;

    int n = snprintf(line, sizeof(line), "[TLVID] ");
    if (n < 0 || n >= (int)sizeof(line))
    {
        tl_log_busy = 0;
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
    if (tl_log_path(path, sizeof(path)))
    {
        FILE* f = FIO_CreateFileOrAppend(path);
        if (f)
        {
            FIO_WriteFile(f, line, len);
            FIO_CloseFile(f);
        }
    }

    tl_log_busy = 0;
}

void tl_log_reset(void)
{
    if (!tl_video_log_enabled || gui_menu_shown())
        return;

    char path[40];
    if (tl_log_path(path, sizeof(path)))
    {
        FIO_RemoveFile(path);
        tl_logf("===== timelapse video run =====");
    }
}


int tl_wait_menu_closed(void)
{
    if (!gui_menu_shown())
        return 1;

    TL_TRACE("card I/O paused while ML menu is shown");

    while (gui_menu_shown())
    {
        if (tl_shutdown)
            return 0;
        msleep(100);
    }

    TL_TRACE("ML menu closed, resuming card I/O");
    return 1;
}
