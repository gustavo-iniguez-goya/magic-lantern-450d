/* MJPEG AVI writer. */

#include "tl_video.h"

#define TL_HEADER_BYTES         0x1000
#define TL_INDEX_INITIAL        512
#define TL_INDEX_MAX            65536
#define TL_MAX_JPEG_SIZE        (32 * 1024 * 1024)

/* ------------------------------------------------------------------------- */
/* small AVI/RIFF writer                                                     */
/* ------------------------------------------------------------------------- */


/* Sizes are multiples of 4 so every INFO size field stays word aligned.
 * The 450D is ARMv5: an unaligned 32-bit store is aligned down, which used
 * to corrupt the ICMT/ICRD chunk IDs (see tl_put_u32 below). */
#define MAXSOFTDESC_SZ  32
#define MAXCOMMENT_SZ   64
#define MAXDATE_SZ      24

#pragma pack(push, 2)

struct tl_avi_header
{
    uint32_t dwMicroSecPerFrame;
    uint32_t dwMaxBytesPerSec;
    uint32_t dwReserved1;
    uint32_t dwFlags;
    uint32_t dwTotalFrames;
    uint32_t dwInitialFrames;
    uint32_t dwStreams;
    uint32_t dwSuggestedBufferSize;
    uint32_t dwWidth;
    uint32_t dwHeight;
    uint32_t dwReserved[4];
};

struct tl_avi_stream_header
{
    uint32_t fccType;
    uint32_t fccHandler;
    uint32_t dwFlags;
    uint16_t wPriority;
    uint16_t wLanguage;
    uint32_t dwInitialFrames;
    uint32_t dwScale;
    uint32_t dwRate;
    uint32_t dwStart;
    uint32_t dwLength;
    uint32_t dwSuggestedBufferSize;
    uint32_t dwQuality;
    uint32_t dwSampleSize;
    struct
    {
        uint16_t left;
        uint16_t top;
        uint16_t right;
        uint16_t bottom;
    } rcFrame;
};

struct tl_avi_stream_format
{
    uint32_t biSize;
    int32_t  biWidth;
    int32_t  biHeight;
    uint16_t biPlanes;
    uint16_t biBitCount;
    uint32_t biCompression;
    uint32_t biSizeImage;
    int32_t  biXPelsPerMeter;
    int32_t  biYPelsPerMeter;
    uint32_t biClrUsed;
    uint32_t biClrImportant;
};

struct tl_avi_index_entry
{
    uint32_t ckID;
    uint32_t flags;
    uint32_t offset;        /* relative to the 'movi' fourcc */
    uint32_t size;          /* JPEG payload size */
};

#pragma pack(pop)

struct tl_avi
{
    FILE* fd;
    char path[TL_MAX_PATH];

    unsigned char* header;

    struct tl_avi_header* aviheader;
    struct tl_avi_stream_header* avistreamheader;
    struct tl_avi_stream_format* avistreamformat;
    char* p_soft_str;
    char* p_comment_str;
    char* p_date_str;

    struct tl_avi_index_entry* index;
    uint32_t index_cap;

    uint32_t file_size;         /* bytes physically written */
    uint32_t movi_data_size;    /* bytes after the 'movi' fourcc */
    uint32_t frames;
    uint32_t max_frame_size;
    uint32_t width;
    uint32_t height;
    int fps;
    /* Set when a frame write failed midway; the file position is then past
     * file_size and idx1 must not be written. */
    int partial;
};

/* Byte-safe little-endian store.  Never use a 32-bit pointer store for AVI
 * header fields: the 450D is ARMv5 and an unaligned store is aligned down by
 * two bytes.  ICMT/ICRD used to land at +266/+338 (2-byte aligned); the
 * aligned-down write clobbered the chunk ID and left the size at zero, so
 * ffmpeg parsed the comment text as chunks ("tag se s has size ..."). */
static void tl_put_u32(unsigned char* p, uint32_t v)
{
    p[0] = v & 0xFF;
    p[1] = (v >> 8) & 0xFF;
    p[2] = (v >> 16) & 0xFF;
    p[3] = (v >> 24) & 0xFF;
}

static int tl_avi_set_info(tl_avi_t* avi,
                           const char* software,
                           const char* comment,
                           const char* date)
{
    if (!avi)
        return 0;

    if (software)
    {
        strncpy(avi->p_soft_str, software, MAXSOFTDESC_SZ - 1);
        avi->p_soft_str[MAXSOFTDESC_SZ - 1] = 0;
    }
    else
        avi->p_soft_str[0] = 0;

    if (comment)
    {
        strncpy(avi->p_comment_str, comment, MAXCOMMENT_SZ - 1);
        avi->p_comment_str[MAXCOMMENT_SZ - 1] = 0;
    }
    else
        avi->p_comment_str[0] = 0;

    if (date)
    {
        strncpy(avi->p_date_str, date, MAXDATE_SZ - 1);
        avi->p_date_str[MAXDATE_SZ - 1] = 0;
    }
    else
        avi->p_date_str[0] = 0;

    return 1;
}

/* Patch the 4 KB AVI header at offset 0.  return_to_end asks to resume
 * appending at file_size: that seek is 32-bit, so it is only possible below
 * 2 GiB.  The final patch (return_to_end = 0) needs no seek back, which is
 * what makes parts above 2 GiB work on this port (PITFALLS 7.4). */
static int tl_avi_write_header(tl_avi_t* avi, int with_index, int return_to_end)
{
    if (!avi || !avi->fd || !avi->header || !avi->aviheader ||
        !avi->avistreamheader || !avi->avistreamformat)
        return 0;

    uint64_t total = (uint64_t)avi->file_size;
    if (with_index)
        total += 8 + (uint64_t)avi->frames *
                     sizeof(struct tl_avi_index_entry);

    if (total > 0xFFFFFFFFull)
        total = 0xFFFFFFFFull;

    uint64_t max_bytes = (uint64_t)avi->max_frame_size *
                         (uint64_t)avi->fps + 1;
    if (max_bytes > 0xFFFFFFFFull)
        max_bytes = 0xFFFFFFFFull;

    uint64_t image_bytes = (uint64_t)avi->width *
                           (uint64_t)avi->height * 3;
    if (image_bytes > 0xFFFFFFFFull)
        image_bytes = 0xFFFFFFFFull;

    avi->aviheader->dwMicroSecPerFrame = 1000000 / (avi->fps ? avi->fps : 24);
    avi->aviheader->dwMaxBytesPerSec = (uint32_t)max_bytes;
    avi->aviheader->dwFlags = with_index ? 0x110 : 0x100;
    avi->aviheader->dwTotalFrames = avi->frames;
    avi->aviheader->dwSuggestedBufferSize = avi->max_frame_size;
    avi->aviheader->dwWidth = avi->width;
    avi->aviheader->dwHeight = avi->height;

    avi->avistreamheader->dwScale = 1000;
    avi->avistreamheader->dwRate = 1000 * avi->fps;
    avi->avistreamheader->dwLength = avi->frames;
    avi->avistreamheader->dwSuggestedBufferSize = avi->max_frame_size;

    avi->avistreamformat->biWidth = avi->width;
    avi->avistreamformat->biHeight = avi->height;
    avi->avistreamformat->biSizeImage = (uint32_t)image_bytes;

    tl_put_u32(avi->header + 4, (uint32_t)total - 8);
    tl_put_u32(avi->header + TL_HEADER_BYTES - 8, 4 + avi->movi_data_size);

    if (FIO_SeekSkipFile(avi->fd, 0, SEEK_SET) < 0)
        return 0;

    int ok = FIO_WriteFile(avi->fd, avi->header, TL_HEADER_BYTES) == TL_HEADER_BYTES;

    if (ok && return_to_end)
    {
        /* FIO_SeekFile() takes int32_t; file_size above 2 GiB cannot be
         * passed.  Callers only ask for this below that limit. */
        if (avi->file_size > 0x7FFFFFFFu)
            ok = 0;
        else if (FIO_SeekSkipFile(avi->fd, avi->file_size, SEEK_SET) < 0)
            ok = 0;
    }

    return ok;
}

tl_avi_t* tl_avi_create(const char* path, int fps)
{
    if (!path || !path[0] || !tl_wait_menu_closed())
        return 0;

    tl_avi_t* avi = malloc(sizeof(tl_avi_t));
    if (!avi)
        return 0;

    memset(avi, 0, sizeof(*avi));
    avi->fps = fps ? fps : 24;
    if (snprintf(avi->path, sizeof(avi->path), "%s", path) >=
        (int)sizeof(avi->path))
    {
        free(avi);
        return 0;
    }

    avi->fd = FIO_CreateFile(path);
    if (!avi->fd)
    {
        TL_TRACE("cannot create %s", path);
        free(avi);
        return 0;
    }

    avi->header = malloc(TL_HEADER_BYTES);
    if (!avi->header)
    {
        FIO_CloseFile(avi->fd);
        free(avi);
        return 0;
    }
    memset(avi->header, 0, TL_HEADER_BYTES);

    avi->file_size = TL_HEADER_BYTES;

    uint32_t offset = 0;
    char* ptr = (char*)avi->header;

    memcpy(ptr, "RIFF", 4);
    offset += 8;
    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "AVI LIST", 8);
    offset += 8;
    tl_put_u32(avi->header + offset,
               40 + sizeof(struct tl_avi_header) +
               sizeof(struct tl_avi_stream_header) +
               sizeof(struct tl_avi_stream_format));
    offset += 4;
    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "hdrlavih", 8);
    offset += 8;
    tl_put_u32(avi->header + offset, sizeof(struct tl_avi_header));
    offset += 4;
    avi->aviheader = (struct tl_avi_header*)(avi->header + offset);
    avi->aviheader->dwStreams = 1;
    avi->aviheader->dwFlags = 0x110;          /* has index + interleaved */
    offset += sizeof(struct tl_avi_header);

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "LIST", 4);
    offset += 4;
    tl_put_u32(avi->header + offset,
               20 + sizeof(struct tl_avi_stream_header) +
               sizeof(struct tl_avi_stream_format));
    offset += 4;
    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "strlstrh", 8);
    offset += 8;
    tl_put_u32(avi->header + offset, sizeof(struct tl_avi_stream_header));
    offset += 4;
    avi->avistreamheader = (struct tl_avi_stream_header*)(avi->header + offset);
    avi->avistreamheader->fccType = 0x73646976;      /* 'vids' */
    avi->avistreamheader->fccHandler = 0x67706a6d;   /* 'mjpg' */
    avi->avistreamheader->dwQuality = 10000;
    offset += sizeof(struct tl_avi_stream_header);

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "strf", 4);
    offset += 4;
    tl_put_u32(avi->header + offset, sizeof(struct tl_avi_stream_format));
    offset += 4;
    avi->avistreamformat = (struct tl_avi_stream_format*)(avi->header + offset);
    avi->avistreamformat->biSize = 40;
    avi->avistreamformat->biPlanes = 1;
    avi->avistreamformat->biBitCount = 24;
    avi->avistreamformat->biCompression = 0x47504A4D; /* 'MJPG' */
    offset += sizeof(struct tl_avi_stream_format);

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "LIST", 4);
    offset += 4;
    tl_put_u32(avi->header + offset,
               12 + MAXSOFTDESC_SZ + 8 + MAXCOMMENT_SZ + 8 + MAXDATE_SZ);
    offset += 4;
    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "INFOISFT", 8);
    offset += 8;
    tl_put_u32(avi->header + offset, MAXSOFTDESC_SZ);
    offset += 4;
    avi->p_soft_str = (char*)(avi->header + offset);
    offset += MAXSOFTDESC_SZ;

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "ICMT", 4);
    offset += 4;
    tl_put_u32(avi->header + offset, MAXCOMMENT_SZ);
    offset += 4;
    avi->p_comment_str = (char*)(avi->header + offset);
    offset += MAXCOMMENT_SZ;

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "ICRD", 4);
    offset += 4;
    tl_put_u32(avi->header + offset, MAXDATE_SZ);
    offset += 4;
    avi->p_date_str = (char*)(avi->header + offset);
    offset += MAXDATE_SZ;

    uint32_t real_header_size = offset;

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "JUNK", 4);
    offset += 4;
    uint32_t junk_size = TL_HEADER_BYTES - real_header_size - 20;
    tl_put_u32(avi->header + offset, junk_size);
    offset += 4;

    ptr = (char*)(avi->header + TL_HEADER_BYTES - 12);
    memcpy(ptr, "LIST", 4);
    tl_put_u32(avi->header + TL_HEADER_BYTES - 8, 4);
    ptr += 8;
    memcpy(ptr, "movi", 4);

    tl_avi_set_info(avi, "Magic Lantern tl_video",
                    "Timelapse stills to MJPEG AVI", "");

    if (!tl_avi_write_header(avi, 0, 1))
    {
        TL_TRACE("cannot write initial header");
        FIO_CloseFile(avi->fd);
        free(avi->header);
        free(avi);
        return 0;
    }

    TL_EVENT("created %s fps=%d", path, avi->fps);
    return avi;
}

static int tl_avi_reserve_index(tl_avi_t* avi, uint32_t need)
{
    if (!avi)
        return 0;

    if (need <= avi->index_cap)
        return 1;

    uint32_t cap = avi->index_cap ? avi->index_cap : TL_INDEX_INITIAL;
    while (cap < need && cap < TL_INDEX_MAX)
        cap *= 2;

    if (cap > TL_INDEX_MAX)
        cap = TL_INDEX_MAX;
    if (cap < need)
        return 0;

    struct tl_avi_index_entry* index =
        malloc(cap * sizeof(struct tl_avi_index_entry));
    if (!index)
        return 0;

    if (avi->index)
    {
        memcpy(index, avi->index,
               avi->frames * sizeof(struct tl_avi_index_entry));
        free(avi->index);
    }

    avi->index = index;
    avi->index_cap = cap;
    return 1;
}

/* Return 0 on failure.  The caller only updates file_size after a complete
 * frame was written, so a failed append can safely be overwritten by the
 * final index write. */
static int tl_parse_jpeg_dims(const unsigned char* b, uint32_t n,
                              uint32_t* w, uint32_t* h)
{
    if (n < 4 || b[0] != 0xFF || b[1] != 0xD8)
        return 0;

    uint32_t i = 2;
    while (i + 1 < n)
    {
        if (b[i] != 0xFF)
        {
            i++;
            continue;
        }

        while (i < n && b[i] == 0xFF)
            i++;
        if (i >= n)
            break;

        unsigned int marker = b[i++];

        /* Standalone markers */
        if (marker == 0xD8 || marker == 0xD9 || marker == 0x01 ||
            (marker >= 0xD0 && marker <= 0xD7))
            continue;

        if (i + 2 > n)
            break;

        uint32_t seglen = ((uint32_t)b[i] << 8) | b[i + 1];
        if (seglen < 2)
            break;

        if (marker == 0xC0 || marker == 0xC1 || marker == 0xC2)
        {
            if (i + 7 > n)
                return 0;
            *h = ((uint32_t)b[i + 3] << 8) | b[i + 4];
            *w = ((uint32_t)b[i + 5] << 8) | b[i + 6];
            return *w > 0 && *h > 0 && *w <= 20000 && *h <= 20000;
        }

        if (marker == 0xDA)     /* start of scan */
            break;

        i += seglen;
    }

    return 0;
}

int tl_avi_append_jpeg(tl_avi_t* avi, const char* path,
                              uint32_t jpeg_size, int direct)
{
    if (!avi || !avi->fd || !path || !path[0] || !tl_copy_buf ||
        jpeg_size == 0 || jpeg_size > TL_MAX_JPEG_SIZE)
        return TL_APPEND_ERROR;

    if (avi->file_size < TL_HEADER_BYTES - 4)
        return TL_APPEND_ERROR;

    if (!tl_wait_menu_closed())
        return TL_APPEND_ERROR;

    if (!tl_avi_reserve_index(avi, avi->frames + 1))
    {
        TL_TRACE("index allocation failed at frame %d", avi->frames);
        return TL_APPEND_ERROR;
    }

    FILE* in = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!in)
    {
        TL_TRACE("cannot open %s", path);
        return TL_APPEND_ERROR;
    }

    unsigned char chunk[8];
    tl_put_u32(chunk, 0x63643030);  /* '00dc' */
    tl_put_u32(chunk + 4, jpeg_size);

    if (FIO_WriteFile(avi->fd, chunk, 8) != 8)
    {
        avi->partial = 1;
        FIO_CloseFile(in);
        return TL_APPEND_ERROR;
    }

    uint32_t offset = avi->file_size - (TL_HEADER_BYTES - 4);
    uint32_t left = jpeg_size;
    int first_read = 1;
    int read_failed = 0;

    while (left > 0)
    {
        uint32_t want = MIN(left, (uint32_t)TL_COPY_BUF_SIZE);
        int n = FIO_ReadFile(in, tl_copy_buf, want);

        if (n <= 0)
        {
            read_failed = 1;
            n = 0;
        }
        else if (n > (int)want)
        {
            n = (int)want;
        }

        if (first_read)
        {
            first_read = 0;
            uint32_t w = 0, h = 0;
            if (tl_parse_jpeg_dims(tl_copy_buf, n, &w, &h))
            {
                tl_last_frame_w = w;
                tl_last_frame_h = h;

                if (avi->width == 0 && avi->height == 0)
                {
                    avi->width = w;
                    avi->height = h;
                    TL_TRACE("first JPEG is %ux%u", w, h);
                }
                else if (avi->width != w || avi->height != h)
                {
                    tl_dims_mismatch = 1;
                    TL_TRACE("frame size changed: %dx%d -> %dx%d",
                             avi->width, avi->height, w, h);
                }
            }
        }

        if (n > 0)
        {
            if (FIO_WriteFile(avi->fd, tl_copy_buf, n) != n)
            {
                avi->partial = 1;
                FIO_CloseFile(in);
                return TL_APPEND_ERROR;
            }
            left -= n;
        }
        else
        {
            /* Keep the chunk self-consistent if a read fails.  The frame is
             * still indexed, so players can skip over it. */
            uint32_t pad = MIN(left, (uint32_t)TL_COPY_BUF_SIZE);
            memset(tl_copy_buf, 0, pad);
            if (FIO_WriteFile(avi->fd, tl_copy_buf, pad) != (int)pad)
            {
                avi->partial = 1;
                FIO_CloseFile(in);
                return TL_APPEND_ERROR;
            }
            left -= pad;
        }
    }

    FIO_CloseFile(in);

    if (jpeg_size & 1)
    {
        unsigned char zero = 0;
        if (FIO_WriteFile(avi->fd, &zero, 1) != 1)
        {
            avi->partial = 1;
            return TL_APPEND_ERROR;
        }
    }

    uint32_t chunk_bytes = 8 + jpeg_size + (jpeg_size & 1);
    avi->file_size += chunk_bytes;
    avi->movi_data_size += chunk_bytes;

    struct tl_avi_index_entry* e = &avi->index[avi->frames];
    e->ckID = 0x63643030;
    e->flags = 0x10;            /* AVIIF_KEYFRAME */
    e->offset = offset;
    e->size = jpeg_size;
    avi->frames++;

    if (jpeg_size > avi->max_frame_size)
        avi->max_frame_size = jpeg_size;

    if (read_failed)
        TL_TRACE("short read in %s (padded to %d)", path, jpeg_size);

    /* Rewrite the header periodically in Direct mode so a power loss leaves
     * a partially playable AVI instead of a 4 KB placeholder.  The seek back
     * to file_size is 32-bit, so stop doing this once the part passes 2 GiB;
     * the final patch in tl_avi_finish() needs no seek back. */
    if (direct && (avi->frames % 10) == 0 && tl_wait_menu_closed() &&
        avi->file_size <= 0x7FFFFFFFu)
        tl_avi_write_header(avi, 0, 1);

    return TL_APPEND_OK;
}

int tl_avi_finish(tl_avi_t* avi)
{
    if (!avi || !avi->fd)
        return 0;

    /* Best effort: don't skip finalization when the user cancelled or the
     * module is being unloaded, but do wait while the menu is just open. */
    if (gui_menu_shown() && !tl_shutdown)
        tl_wait_menu_closed();

    int ok = 1;

    if (avi->frames > 0 && !avi->index)
        ok = 0;

    /* A failed write leaves the position past file_size; do not append an
     * index that claims data which is not there (mj_rec does the same). */
    if (avi->partial)
        ok = 0;

    /* Write idx1 at the current position.  Do not seek to file_size: the
     * 32-bit FIO seek cannot reach it above 2 GiB, and the last append left
     * the position exactly there. */
    if (ok)
    {
        unsigned char hdr[8];
        tl_put_u32(hdr, 0x31786469);        /* 'idx1' */
        tl_put_u32(hdr + 4, avi->frames * sizeof(struct tl_avi_index_entry));

        if (FIO_WriteFile(avi->fd, hdr, 8) != 8)
            ok = 0;

        if (ok && avi->frames)
        {
            uint32_t n = avi->frames * sizeof(struct tl_avi_index_entry);
            if (FIO_WriteFile(avi->fd, avi->index, n) != (int)n)
                ok = 0;
        }
    }

    if (ok && !tl_avi_write_header(avi, 1, 0))
        ok = 0;

    if (!ok)
    {
        TL_TRACE("finalize failed for %s (frames=%d)", avi->path, avi->frames);
        /* Try to leave a header without index claims.  No seek back: the
         * file is closed next and may be above 2 GiB. */
        tl_avi_write_header(avi, 0, 0);
    }

    FIO_CloseFile(avi->fd);
    free(avi->index);
    free(avi->header);
    free(avi);
    return ok;
}


uint32_t tl_avi_frames(const tl_avi_t* avi)
{
    return avi ? avi->frames : 0;
}

void tl_avi_flush_header(tl_avi_t* avi)
{
    if (avi && avi->file_size <= 0x7FFFFFFFu)
        tl_avi_write_header(avi, 0, 1);
}

const char* tl_avi_path(const tl_avi_t* avi)
{
    return avi ? avi->path : "";
}

uint32_t tl_avi_file_size(const tl_avi_t* avi)
{
    return avi ? avi->file_size : 0;
}
