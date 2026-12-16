/* Shared composite output path selection and writing for the offline and
 * live stacker workers. */

#include "stacker.h"

static void stacker_save_extension(char* path, int size, const char* ext)
{
    if (!path || !path[0] || !ext || !ext[0])
        return;

    char* base = strrchr(path, '/');
    base = base ? base + 1 : path;

    char* dot = strrchr(base, '.');
    if (dot && dot[1])
        return;

    if (dot)
        *dot = 0;

    int n = strlen(path);
    if (n > 0 && n + 1 + strlen(ext) < (size_t)size)
    {
        path[n] = '.';
        strcpy(path + n + 1, ext);
    }
}

#ifdef FEATURE_ROM_JPEG_ENCODER
static uint8_t stacker_save_verify_buf[16 + 512]
    __attribute__((aligned(32)));

/* Check that the finished JPEG starts with SOI and ends with EOI. */
static int stacker_save_verify_jpeg(const char* path)
{
    uint32_t size = 0;
    if (!path || FIO_GetFileSize(path, &size) != 0 || size < 4)
        return 0;

    FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
        return 0;

    int ok = 0;
    if (FIO_ReadFile(f, stacker_save_verify_buf, 2) == 2 &&
        stacker_save_verify_buf[0] == 0xFF &&
        stacker_save_verify_buf[1] == 0xD8 &&
        FIO_SeekSkipFile(f, (int64_t)size - 2, SEEK_SET) >= 0 &&
        FIO_ReadFile(f, stacker_save_verify_buf, 2) == 2 &&
        stacker_save_verify_buf[0] == 0xFF &&
        stacker_save_verify_buf[1] == 0xD9)
    {
        ok = 1;
    }

    FIO_CloseFile(f);
    return ok;
}
#endif

int stacker_save_composite(const char* prefix, const char* fallback,
                           uint8_t* accum, int w, int h, int acc_yuv,
                           stacker_save_result_t* result)
{
    if (!prefix || !fallback || !accum || !result || w <= 0 || h <= 0)
        return 0;

    memset(result, 0, sizeof(*result));

#ifdef FEATURE_ROM_JPEG_ENCODER
    int use_bmp = (stacker_output != STACKER_OUTPUT_JPEG);
    int use_jpg = (stacker_output != STACKER_OUTPUT_BMP);
#else
    int use_bmp = 1;
    int use_jpg = 0;
#endif

    result->use_bmp = use_bmp;
    result->use_jpg = use_jpg;

    char* path = result->path;
    char* path2 = result->path2;
    int path_size = (int)sizeof(result->path);
    int path2_size = (int)sizeof(result->path2);

    if (use_bmp && use_jpg)
    {
        char pat_bmp[64];
        char pat_jpg[64];
        snprintf(pat_bmp, sizeof(pat_bmp), "%s:/DCIM/%s%%04d.BMP",
                 stacker_drive_letter(), prefix);
        snprintf(pat_jpg, sizeof(pat_jpg), "%s:/DCIM/%s%%04d.JPG",
                 stacker_drive_letter(), prefix);

        int found = -1;
        for (int num = 0; num <= 9999; num++)
        {
            snprintf(path, path_size, pat_bmp, num);
            snprintf(path2, path2_size, pat_jpg, num);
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
            snprintf(path, path_size, "%s:/%s.BMP",
                     stacker_drive_letter(), fallback);
            snprintf(path2, path2_size, "%s:/%s.JPG",
                     stacker_drive_letter(), fallback);
        }
    }
    else
    {
        char pattern[64];
        if (use_jpg)
        {
            snprintf(pattern, sizeof(pattern), "%s:/DCIM/%s%%04d.JPG",
                     stacker_drive_letter(), prefix);
        }
        else
        {
            snprintf(pattern, sizeof(pattern), "%s:/DCIM/%s%%04d.BMP",
                     stacker_drive_letter(), prefix);
        }

        int num = get_numbered_file_name(pattern, 9999, path, path_size);
        if (num < 0)
        {
            if (use_jpg)
                snprintf(path, path_size, "%s:/%s.JPG",
                         stacker_drive_letter(), fallback);
            else
                snprintf(path, path_size, "%s:/%s.BMP",
                         stacker_drive_letter(), fallback);
        }
    }

    stacker_save_extension(path, path_size, use_bmp ? "BMP" : "JPG");
    if (path2[0])
        stacker_save_extension(path2, path2_size, "JPG");

    int bmp_ok = 1;
    int jpg_ok = 1;

    /* Write directly under the final name.  On this port FIO_RenameFile() is
     * a copy+delete fallback (not an atomic rename), so writing a .TMP and
     * renaming would only double the card writes and add a full-file copy
     * pass.  The live checkpoint stays valid until this save succeeds. */
    if (use_bmp)
    {
        if (acc_yuv)
            bmp_ok = stacker_write_bmp_yuv(path, accum, w, h);
        else
            bmp_ok = stacker_write_bmp(path, accum, w, h);
    }

#ifdef FEATURE_ROM_JPEG_ENCODER
    if (use_jpg)
    {
        const char* jpg_path = path2[0] ? path2 : path;
        if (acc_yuv)
            jpg_ok = stacker_write_jpeg_yuv(jpg_path, accum, w, h);
        else
            jpg_ok = stacker_write_jpeg(jpg_path, accum, w, h,
                                        (uint32_t)w * (uint32_t)h * 3);

        if (jpg_ok && !stacker_save_verify_jpeg(jpg_path))
        {
            stacker_logf("save: JPEG verification failed %s", jpg_path);
            FIO_RemoveFile((char*)jpg_path);
            jpg_ok = 0;
        }
    }
#endif

    result->bmp_ok = bmp_ok;
    result->jpg_ok = jpg_ok;

    return (!use_bmp || bmp_ok) && (!use_jpg || jpg_ok);
}
