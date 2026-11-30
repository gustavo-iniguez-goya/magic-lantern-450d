/* Minimal MJPEG AVI reader and DCIM scanner for mjtest. */

#include <dryos.h>
#include <shoot.h>
#include <fio-ml.h>
#include <string.h>
#include <stdio.h>

#include "mjtest.h"

static const char* mjtest_drive(void)
{
    struct card_info* card = get_shooting_card();
    return (card && card->drive_letter && card->drive_letter[0])
           ? card->drive_letter : "B";
}

static uint32_t mjtest_le32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int mjtest_read_exact(FILE* fd, uint8_t* buf, uint32_t size)
{
    uint32_t got = 0;

    while (got < size)
    {
        int n = FIO_ReadFile(fd, buf + got, (int)(size - got));
        if (n <= 0)
            return 0;
        got += (uint32_t)n;
    }

    return 1;
}

static int mjtest_avi_ext(const char* name)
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

static void mjtest_avi_sort(mjtest_avi_file_t* out, int count)
{
    for (int i = 1; i < count; i++)
    {
        mjtest_avi_file_t v = out[i];
        int j = i - 1;

        while (j >= 0 && strcmp(v.name, out[j].name) < 0)
        {
            out[j + 1] = out[j];
            j--;
        }

        out[j + 1] = v;
    }
}

int mjtest_scan_avi_files(mjtest_avi_file_t* out, int max_out)
{
    if (!out || max_out <= 0)
        return -1;

    char root[32];
    snprintf(root, sizeof(root), "%s:/DCIM/VIDEOS", mjtest_drive());

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(root, &file);
    if (IS_ERROR(dirent) || !dirent)
        return -1;

    int count = 0;

    do
    {
        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (file.mode & ATTR_DIRECTORY)
            continue;
        if (!mjtest_avi_ext(file.name))
            continue;

        if (count < max_out)
        {
            snprintf(out[count].name, sizeof(out[count].name), "%s",
                     file.name);
            snprintf(out[count].path, sizeof(out[count].path), "%s/%s",
                     root, file.name);
            out[count].size = file.size;
            count++;
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    if (count > 1)
        mjtest_avi_sort(out, count);

    return count;
}

int mjtest_avi_open(const char* path, mjtest_avi_t* avi)
{
    if (!path || !path[0] || !avi)
        return 0;

    memset(avi, 0, sizeof(*avi));

    uint32_t fsize = 0;
    if (FIO_GetFileSize(path, &fsize) != 0 || fsize < 32 ||
        fsize > 0x7FFFFFFFul)
        return 0;

    FILE* fd = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!fd)
        return 0;

    uint8_t* hdr = fio_malloc(65536);
    if (!hdr)
    {
        FIO_CloseFile(fd);
        return 0;
    }

    int n = FIO_ReadFile(fd, hdr, 65536);
    if (n < 32)
    {
        fio_free(hdr);
        FIO_CloseFile(fd);
        return 0;
    }

    int movi = -1;
    for (int i = 0; i + 4 <= n; i++)
    {
        if (memcmp(hdr + i, "movi", 4) == 0)
        {
            movi = i;
            break;
        }
    }

    avi->fps = 24;
    uint32_t usec = mjtest_le32(hdr + 32);
    if (usec >= 1000 && usec <= 1000000)
        avi->fps = (int)(1000000ul / usec);

    avi->max_frame = MJTEST_MAX_JPEG;
    if (n >= 64)
    {
        uint32_t m = mjtest_le32(hdr + 60);
        if (m >= 1024ul && m <= 8ul * 1024ul * 1024ul)
            avi->max_frame = m;
    }

    fio_free(hdr);

    if (movi < 0)
    {
        FIO_CloseFile(fd);
        return 0;
    }

    avi->fd = fd;
    avi->pos = (uint32_t)movi + 4;
    avi->file_size = fsize;
    return 1;
}

void mjtest_avi_close(mjtest_avi_t* avi)
{
    if (avi && avi->fd)
    {
        FIO_CloseFile(avi->fd);
        avi->fd = 0;
    }
}

/* Return 1 for a video frame, 0 at the end, -1 on error. */
int mjtest_avi_next(mjtest_avi_t* avi, uint8_t* buf, uint32_t cap,
                    uint32_t* out_size)
{
    if (!avi || !avi->fd || !buf || !out_size)
        return -1;

    while (avi->pos + 8 <= avi->file_size)
    {
        uint8_t hdr[8];

        if (FIO_SeekSkipFile(avi->fd, avi->pos, SEEK_SET) < 0)
            return -1;
        if (!mjtest_read_exact(avi->fd, hdr, 8))
            return -1;

        uint32_t sz = mjtest_le32(hdr + 4);
        if (sz > avi->file_size)
            return -1;

        int is_video = hdr[0] >= '0' && hdr[0] <= '9' &&
                       hdr[1] >= '0' && hdr[1] <= '9' &&
                       hdr[2] == 'd' &&
                       (hdr[3] == 'c' || hdr[3] == 'b');

        if (is_video)
        {
            if (sz == 0 || sz > cap)
                return -1;

            if (FIO_SeekSkipFile(avi->fd, avi->pos + 8, SEEK_SET) < 0)
                return -1;
            if (!mjtest_read_exact(avi->fd, buf, sz))
                return -1;

            *out_size = sz;
            avi->pos += 8 + sz + (sz & 1);
            return 1;
        }

        if (memcmp(hdr, "idx1", 4) == 0 ||
            memcmp(hdr, "RIFF", 4) == 0)
            return 0;

        avi->pos += 8 + sz + (sz & 1);
    }

    return 0;
}
