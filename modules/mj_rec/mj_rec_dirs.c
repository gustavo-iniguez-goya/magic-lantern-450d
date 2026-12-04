/**
 * mj_rec - card folder and 8.3 file name handling.
 */

#include "mj_rec.h"

#define MJ_REC_VIDEO_DIR     "B:/DCIM/VIDEOS"
#define MJ_REC_FALLBACK_DIR  "B:/DCIM"

static char mjpeg_file_name[100];
static int mj_rec_current_number;

/* Make sure the recording folder exists.  is_dir() misses a newly created
 * empty directory on this port and FIO_CreateDirectory() is not recursive
 * (PITFALLS 8A.7), so create a short probe file instead: FIO_CreateFile()
 * creates missing parents and proves the folder is writable. */
static int mj_rec_ensure_dir(const char* path)
{
    if (!path || !path[0])
        return 0;

    if (is_dir(path))
        return 1;

    FIO_CreateDirectory(path);      /* result checked through the probe */

    char probe[64];
    if (snprintf(probe, sizeof(probe), "%s/MJPROBE.TMP", path) >=
        (int)sizeof(probe))
        return 0;

    FILE* f = FIO_CreateFile(probe);
    if (!f)
        return 0;

    FIO_CloseFile(f);
    FIO_RemoveFile(probe);
    return 1;
}

static char* mj_rec_get_name_from(int start_num)
{
    /* The 450D CFS/FSU layer only accepts 8.3 names (name+extension <= 11
     * characters, no long-file-name entries).  A descriptive name such as
     * "video_25_native_000001.avi" makes catFsCreate/catFsOpen fail with
     * 0x1000000c, so keep the basename short: MJ000001.AVI. */
    const char* dir = MJ_REC_VIDEO_DIR;
    int num = 0;
    int found = 0;

    if (!mj_rec_ensure_dir(dir))
    {
        MJ_TRACE("cannot create %s, using %s", dir, MJ_REC_FALLBACK_DIR);
        mj_logf("cannot create %s, using %s", dir, MJ_REC_FALLBACK_DIR);
        dir = MJ_REC_FALLBACK_DIR;
    }

    if (start_num < 1 || start_num > 999999)
        start_num = 1;

    /* Start at the requested number so a split never reuses the file that
     * was just closed, even if a size probe fails. */
    for (int i = 0; i < 999999; i++)
    {
        int candidate = start_num + i;
        if (candidate > 999999)
            candidate -= 999999;

        uint32_t fsize = 0;
        snprintf(mjpeg_file_name, sizeof(mjpeg_file_name),
                 "%s/MJ%06d.AVI", dir, candidate);
        if (FIO_GetFileSize(mjpeg_file_name, &fsize) != 0 || fsize == 0)
        {
            num = candidate;
            found = 1;
            break;
        }
    }

    if (!found)
    {
        num = start_num;
        snprintf(mjpeg_file_name, sizeof(mjpeg_file_name),
                 "%s/MJ%06d.AVI", dir, num);
    }

    mj_rec_current_number = num;
    if (!gui_menu_shown())
        bmp_printf(FONT_MED, 0, 50, "%s    ", mjpeg_file_name);
    return mjpeg_file_name;
}

char* mj_rec_get_name(void)
{
    return mj_rec_get_name_from(1);
}

char* mj_rec_get_next_name(void)
{
    return mj_rec_get_name_from(mj_rec_current_number + 1);
}
