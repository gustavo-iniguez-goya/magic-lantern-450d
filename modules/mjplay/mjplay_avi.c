/* Minimal MJPEG AVI reader and DCIM scanner for mjplay. */

#include <dryos.h>
#include <shoot.h>
#include <fio-ml.h>
#include <mem.h>
#include <string.h>
#include <stdio.h>

#include "mjplay.h"

static const char* mjplay_drive(void)
{
    struct card_info* card = get_shooting_card();
    return (card && card->drive_letter && card->drive_letter[0])
           ? card->drive_letter : "B";
}

static uint32_t mjplay_le32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int mjplay_read_exact(FILE* fd, uint8_t* buf, uint32_t size)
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

static int mjplay_avi_ext(const char* name)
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

static void mjplay_avi_sort(mjplay_avi_file_t* out, int count)
{
    for (int i = 1; i < count; i++)
    {
        mjplay_avi_file_t v = out[i];
        int j = i - 1;

        while (j >= 0 && strcmp(v.name, out[j].name) < 0)
        {
            out[j + 1] = out[j];
            j--;
        }

        out[j + 1] = v;
    }
}

static int mjplay_scan_avi_dir(const char* dir, mjplay_avi_file_t* out,
                               int max_out, int depth, int* count)
{
    if (!dir || !dir[0] || !out || !count || depth > 2)
        return 0;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(dir, &file);
    if (IS_ERROR(dirent) || !dirent)
        return 0;

    do
    {
        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;

        char path[MJPLAY_MAX_PATH];
        int n = snprintf(path, sizeof(path), "%s/%s", dir, file.name);
        if (n < 0 || n >= (int)sizeof(path))
            continue;

        if (file.mode & ATTR_DIRECTORY)
        {
            mjplay_scan_avi_dir(path, out, max_out, depth + 1, count);
            continue;
        }

        if (!mjplay_avi_ext(file.name))
            continue;

        if (*count < max_out)
        {
            snprintf(out[*count].name, sizeof(out[*count].name), "%s",
                     file.name);
            snprintf(out[*count].path, sizeof(out[*count].path), "%s", path);
            out[*count].size = file.size;
            (*count)++;
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);
    return 0;
}

int mjplay_scan_avi_files(mjplay_avi_file_t* out, int max_out)
{
    if (!out || max_out <= 0)
        return -1;

    char root[32];
    snprintf(root, sizeof(root), "%s:/DCIM", mjplay_drive());

    int count = 0;
    mjplay_scan_avi_dir(root, out, max_out, 0, &count);

    if (count > 1)
        mjplay_avi_sort(out, count);

    return count;
}

static int mjplay_avi_is_video(const uint8_t* hdr)
{
    return hdr[0] >= '0' && hdr[0] <= '9' &&
           hdr[1] >= '0' && hdr[1] <= '9' &&
           hdr[2] == 'd' &&
           (hdr[3] == 'c' || hdr[3] == 'b');
}

static int mjplay_avi_build_index(mjplay_avi_t* avi)
{
    if (!avi)
        return 0;

    avi->frame_pos = 0;
    avi->index_count = 0;

    if (!avi->fd || avi->total_frames <= 0 ||
        avi->total_frames > 200000)
        return 0;

    uint32_t total = (uint32_t)avi->total_frames;
    uint32_t* pos = malloc((size_t)total * sizeof(uint32_t));
    if (!pos)
        return 0;

    int count = 0;

    /* Prefer idx1 at the end, as written by tl_video/cine/mj_rec. */
    uint32_t idx_bytes = 8u + total * 16u;
    if (avi->file_size >= idx_bytes)
    {
        uint32_t off = avi->file_size - idx_bytes;
        uint8_t hdr[8];

        if (FIO_SeekSkipFile(avi->fd, off, SEEK_SET) >= 0 &&
            mjplay_read_exact(avi->fd, hdr, 8) &&
            memcmp(hdr, "idx1", 4) == 0 &&
            mjplay_le32(hdr + 4) == total * 16u)
        {
            for (uint32_t i = 0; i < total; i++)
            {
                uint8_t e[16];

                if (!mjplay_read_exact(avi->fd, e, 16))
                    break;

                if (!mjplay_avi_is_video(e))
                    continue;

                uint32_t p = avi->movi_pos + mjplay_le32(e + 8);
                if (p + 8 <= avi->file_size)
                    pos[count++] = p;
            }
        }
    }

    /* Validate the index base and fall back to a chunk scan if needed. */
    int index_ok = 0;
    if (count > 0)
    {
        uint8_t hdr[8];
        if (FIO_SeekSkipFile(avi->fd, pos[0], SEEK_SET) >= 0 &&
            mjplay_read_exact(avi->fd, hdr, 8) &&
            mjplay_avi_is_video(hdr))
            index_ok = 1;
    }

    if (!index_ok)
    {
        count = 0;
        uint32_t p = avi->movi_pos + 4;

        while (p + 8 <= avi->file_size && count < (int)total)
        {
            uint8_t hdr[8];

            if (FIO_SeekSkipFile(avi->fd, p, SEEK_SET) < 0 ||
                !mjplay_read_exact(avi->fd, hdr, 8))
                break;

            uint32_t sz = mjplay_le32(hdr + 4);
            if (sz > avi->file_size)
                break;

            if (mjplay_avi_is_video(hdr))
                pos[count++] = p;

            if (memcmp(hdr, "idx1", 4) == 0 ||
                memcmp(hdr, "RIFF", 4) == 0)
                break;

            p += 8 + sz + (sz & 1);
        }
    }

    if (count <= 0)
    {
        free(pos);
        return 0;
    }

    avi->frame_pos = pos;
    avi->index_count = count;
    return 1;
}

int mjplay_avi_open(const char* path, mjplay_avi_t* avi)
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
    uint32_t usec = mjplay_le32(hdr + 32);
    if (usec >= 1000 && usec <= 1000000)
        avi->fps = (int)(1000000ul / usec);

    if (n >= 52)
    {
        uint32_t frames = mjplay_le32(hdr + 48);
        if (frames > 0 && frames < 1000000ul)
            avi->total_frames = (int)frames;
    }

    /* Largest AVI chunk, written by tl_video/cinemagraph/mj_rec. */
    avi->max_frame = MJPLAY_MAX_JPEG;
    if (n >= 64)
    {
        uint32_t m = mjplay_le32(hdr + 60);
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
    avi->movi_pos = (uint32_t)movi;
    mjplay_avi_build_index(avi);
    return 1;
}

void mjplay_avi_close(mjplay_avi_t* avi)
{
    if (!avi)
        return;

    if (avi->fd)
    {
        FIO_CloseFile(avi->fd);
        avi->fd = 0;
    }

    if (avi->frame_pos)
    {
        free(avi->frame_pos);
        avi->frame_pos = 0;
    }
    avi->index_count = 0;
}

/* Return 1 for a video frame, 0 at the end, -1 on error. */
int mjplay_avi_next(mjplay_avi_t* avi, uint8_t* buf, uint32_t cap,
                    uint32_t* out_size)
{
    if (!avi || !avi->fd || !buf || !out_size)
        return -1;

    while (avi->pos + 8 <= avi->file_size)
    {
        uint8_t hdr[8];

        if (FIO_SeekSkipFile(avi->fd, avi->pos, SEEK_SET) < 0)
            return -1;
        if (!mjplay_read_exact(avi->fd, hdr, 8))
            return -1;

        uint32_t sz = mjplay_le32(hdr + 4);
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
            if (!mjplay_read_exact(avi->fd, buf, sz))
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

/* Advance past one video frame without reading its JPEG data. */
int mjplay_avi_skip(mjplay_avi_t* avi)
{
    if (!avi || !avi->fd)
        return -1;

    while (avi->pos + 8 <= avi->file_size)
    {
        uint8_t hdr[8];

        if (FIO_SeekSkipFile(avi->fd, avi->pos, SEEK_SET) < 0)
            return -1;
        if (!mjplay_read_exact(avi->fd, hdr, 8))
            return -1;

        uint32_t sz = mjplay_le32(hdr + 4);
        if (sz > avi->file_size)
            return -1;

        int is_video = hdr[0] >= '0' && hdr[0] <= '9' &&
                       hdr[1] >= '0' && hdr[1] <= '9' &&
                       hdr[2] == 'd' &&
                       (hdr[3] == 'c' || hdr[3] == 'b');

        if (is_video)
        {
            if (sz == 0)
                return -1;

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

int mjplay_avi_seek(mjplay_avi_t* avi, int frame)
{
    if (!avi || !avi->fd || !avi->frame_pos ||
        frame < 0 || frame >= avi->index_count)
        return 0;

    avi->pos = avi->frame_pos[frame];
    return 1;
}
