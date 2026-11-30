/**
 * cine - MJPEG AVI writer for generated frames.
 */

#include "cine.h"

#define AVI_HEADER_IDX1 0x31786469
#define AVI_HEADER_VIDS 0x73646976
#define AVI_HEADER_MJPEG 0x67706a6d
#define AVI_HEADER_COMPRESSION_MJPEG 0x47504A4D
#define AVI_HEADER_00DC 0x63643030

#define CINE_HEADER_BYTES   0x1000
#define CINE_INDEX_INITIAL  512
#define CINE_INDEX_MAX      65536
#define CINE_WRITE_CHUNK    (1024 * 1024)

#define MAXSOFTDESC_SZ      30
#define MAXCOMMENT_SZ       64
#define MAXDATE_SZ          22

#pragma pack(push, 2)

struct cine_avi_header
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

struct cine_avi_stream_header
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

struct cine_avi_stream_format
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

struct cine_avi_index_entry
{
    uint32_t ckID;
    uint32_t flags;
    uint32_t offset;        /* relative to the 'movi' fourcc */
    uint32_t size;          /* JPEG payload size */
};

#pragma pack(pop)

struct cine_avi
{
    FILE* fd;
    char path[CINE_MAX_PATH];

    unsigned char* header;
    uint32_t* p_file_size;
    uint32_t* p_data_size;

    struct cine_avi_header* aviheader;
    struct cine_avi_stream_header* avistreamheader;
    struct cine_avi_stream_format* avistreamformat;
    char* p_soft_str;
    char* p_comment_str;
    char* p_date_str;

    struct cine_avi_index_entry* index;
    uint32_t index_cap;

    uint32_t file_size;
    uint32_t movi_data_size;
    uint32_t frames;
    uint32_t max_frame_size;
    uint32_t width;
    uint32_t height;
    int fps;
};

static void cine_put_u32(unsigned char* p, uint32_t v)
{
    p[0] = v & 0xFF;
    p[1] = (v >> 8) & 0xFF;
    p[2] = (v >> 16) & 0xFF;
    p[3] = (v >> 24) & 0xFF;
}

static int cine_avi_set_info(cine_avi_t* avi,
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

static int cine_avi_write_header(cine_avi_t* avi, int with_index)
{
    if (!avi || !avi->fd || !avi->header || !avi->p_file_size ||
        !avi->p_data_size || !avi->aviheader || !avi->avistreamheader ||
        !avi->avistreamformat)
        return 0;

    uint64_t total = (uint64_t)avi->file_size;
    if (with_index)
        total += 8 + (uint64_t)avi->frames *
                     sizeof(struct cine_avi_index_entry);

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

    avi->aviheader->dwMicroSecPerFrame = 1000000 / (avi->fps ? avi->fps : 12);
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

    *avi->p_file_size = (uint32_t)total - 8;
    *avi->p_data_size = 4 + avi->movi_data_size;

    if (FIO_SeekSkipFile(avi->fd, 0, SEEK_SET) < 0)
        return 0;

    int ok = FIO_WriteFile(avi->fd, avi->header,
                           CINE_HEADER_BYTES) == CINE_HEADER_BYTES;

    if (ok && FIO_SeekSkipFile(avi->fd, avi->file_size, SEEK_SET) < 0)
        ok = 0;

    return ok;
}

cine_avi_t* cine_avi_create(const char* path, int fps,
                            uint32_t width, uint32_t height)
{
    if (!path || !path[0] || !width || !height || !cine_wait_menu_closed())
        return 0;

    cine_avi_t* avi = malloc(sizeof(cine_avi_t));
    if (!avi)
        return 0;

    memset(avi, 0, sizeof(*avi));
    avi->fps = fps ? fps : 12;
    avi->width = width;
    avi->height = height;

    if (snprintf(avi->path, sizeof(avi->path), "%s", path) >=
        (int)sizeof(avi->path))
    {
        free(avi);
        return 0;
    }

    avi->fd = FIO_CreateFile(path);
    if (!avi->fd)
    {
        CINE_TRACE("cannot create %s", path);
        free(avi);
        return 0;
    }

    avi->header = malloc(CINE_HEADER_BYTES);
    if (!avi->header)
    {
        FIO_CloseFile(avi->fd);
        free(avi);
        return 0;
    }
    memset(avi->header, 0, CINE_HEADER_BYTES);

    avi->file_size = CINE_HEADER_BYTES;
    avi->p_file_size = (uint32_t*)(avi->header + 4);
    avi->p_data_size = (uint32_t*)(avi->header + CINE_HEADER_BYTES - 8);

    uint32_t* pnum = 0;
    uint32_t offset = 0;
    char* ptr = (char*)avi->header;

    memcpy(ptr, "RIFF", 4);
    offset += 8;
    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "AVI LIST", 8);
    offset += 8;
    pnum = (uint32_t*)(avi->header + offset);
    *pnum = 40 + sizeof(struct cine_avi_header) +
            sizeof(struct cine_avi_stream_header) +
            sizeof(struct cine_avi_stream_format);
    offset += 4;
    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "hdrlavih", 8);
    offset += 8;
    pnum = (uint32_t*)(avi->header + offset);
    *pnum = sizeof(struct cine_avi_header);
    offset += 4;
    avi->aviheader = (struct cine_avi_header*)(avi->header + offset);
    avi->aviheader->dwStreams = 1;
    avi->aviheader->dwFlags = 0x110;
    offset += sizeof(struct cine_avi_header);

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "LIST", 4);
    offset += 4;
    pnum = (uint32_t*)(avi->header + offset);
    *pnum = 20 + sizeof(struct cine_avi_stream_header) +
            sizeof(struct cine_avi_stream_format);
    offset += 4;
    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "strlstrh", 8);
    offset += 8;
    pnum = (uint32_t*)(avi->header + offset);
    *pnum = sizeof(struct cine_avi_stream_header);
    offset += 4;
    avi->avistreamheader = (struct cine_avi_stream_header*)(avi->header + offset);
    avi->avistreamheader->fccType = AVI_HEADER_VIDS;      /* 'vids' */
    avi->avistreamheader->fccHandler = AVI_HEADER_MJPEG;   /* 'mjpg' */
    avi->avistreamheader->dwQuality = 10000;
    offset += sizeof(struct cine_avi_stream_header);

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "strf", 4);
    offset += 4;
    pnum = (uint32_t*)(avi->header + offset);
    *pnum = sizeof(struct cine_avi_stream_format);
    offset += 4;
    avi->avistreamformat = (struct cine_avi_stream_format*)(avi->header + offset);
    avi->avistreamformat->biSize = 40;
    avi->avistreamformat->biPlanes = 1;
    avi->avistreamformat->biBitCount = 24;
    avi->avistreamformat->biCompression = AVI_HEADER_COMPRESSION_MJPEG; /* 'MJPG' */
    offset += sizeof(struct cine_avi_stream_format);

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "LIST", 4);
    offset += 4;
    pnum = (uint32_t*)(avi->header + offset);
    *pnum = 12 + MAXSOFTDESC_SZ + 8 + MAXCOMMENT_SZ + 8 + MAXDATE_SZ;
    offset += 4;
    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "INFOISFT", 8);
    offset += 8;
    pnum = (uint32_t*)(avi->header + offset);
    *pnum = MAXSOFTDESC_SZ;
    offset += 4;
    avi->p_soft_str = (char*)(avi->header + offset);
    offset += MAXSOFTDESC_SZ;

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "ICMT", 4);
    offset += 4;
    pnum = (uint32_t*)(avi->header + offset);
    *pnum = MAXCOMMENT_SZ;
    offset += 4;
    avi->p_comment_str = (char*)(avi->header + offset);
    offset += MAXCOMMENT_SZ;

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "ICRD", 4);
    offset += 4;
    pnum = (uint32_t*)(avi->header + offset);
    *pnum = MAXDATE_SZ;
    offset += 4;
    avi->p_date_str = (char*)(avi->header + offset);
    offset += MAXDATE_SZ;

    uint32_t real_header_size = offset;

    ptr = (char*)(avi->header + offset);
    memcpy(ptr, "JUNK", 4);
    offset += 4;
    uint32_t junk_size = CINE_HEADER_BYTES - real_header_size - 20;
    pnum = (uint32_t*)(avi->header + offset);
    *pnum = junk_size;
    offset += 4;

    ptr = (char*)(avi->header + CINE_HEADER_BYTES - 12);
    memcpy(ptr, "LIST", 4);
    *avi->p_data_size = 4;
    ptr += 8;
    memcpy(ptr, "movi", 4);

    cine_avi_set_info(avi, "MagicLantern cinemagraph mod",
                      "Cinemagraph from tripod stills", "");

    if (!cine_avi_write_header(avi, 0))
    {
        CINE_TRACE("cannot write initial header");
        FIO_CloseFile(avi->fd);
        free(avi->header);
        free(avi);
        return 0;
    }

    CINE_TRACE("created %s fps=%d %dx%d", path, avi->fps, (int)width, (int)height);
    return avi;
}

static int cine_avi_reserve_index(cine_avi_t* avi, uint32_t need)
{
    if (!avi)
        return 0;

    if (need <= avi->index_cap)
        return 1;

    uint32_t cap = avi->index_cap ? avi->index_cap : CINE_INDEX_INITIAL;
    while (cap < need && cap < CINE_INDEX_MAX)
        cap *= 2;

    if (cap > CINE_INDEX_MAX)
        cap = CINE_INDEX_MAX;
    if (cap < need)
        return 0;

    struct cine_avi_index_entry* index =
        malloc(cap * sizeof(struct cine_avi_index_entry));
    if (!index)
        return 0;

    if (avi->index)
    {
        memcpy(index, avi->index,
               avi->frames * sizeof(struct cine_avi_index_entry));
        free(avi->index);
    }

    avi->index = index;
    avi->index_cap = cap;
    return 1;
}

int cine_avi_append_mem(cine_avi_t* avi, const uint8_t* jpg, uint32_t size)
{
    if (!avi || !avi->fd || !jpg || size == 0 ||
        size > CINE_MAX_JPEG_BYTES)
        return -1;

    if (!cine_wait_menu_closed())
        return -1;

    if (!cine_avi_reserve_index(avi, avi->frames + 1))
    {
        CINE_TRACE("index allocation failed at frame %d", avi->frames);
        return -1;
    }

    unsigned char chunk[8];
    cine_put_u32(chunk, AVI_HEADER_00DC);  /* '00dc' */
    cine_put_u32(chunk + 4, size);

    if (FIO_WriteFile(avi->fd, chunk, 8) != 8)
        return -1;

    uint32_t offset = avi->file_size - (CINE_HEADER_BYTES - 4);
    uint32_t left = size;
    const uint8_t* p = jpg;

    while (left > 0)
    {
        uint32_t n = MIN(left, (uint32_t)CINE_WRITE_CHUNK);
        if (FIO_WriteFile(avi->fd, p, (int)n) != (int)n)
            return -1;
        p += n;
        left -= n;
    }

    if (size & 1)
    {
        unsigned char zero = 0;
        if (FIO_WriteFile(avi->fd, &zero, 1) != 1)
            return -1;
    }

    uint32_t chunk_bytes = 8 + size + (size & 1);
    avi->file_size += chunk_bytes;
    avi->movi_data_size += chunk_bytes;

    struct cine_avi_index_entry* e = &avi->index[avi->frames];
    e->ckID = AVI_HEADER_00DC;
    e->flags = 0x10;            /* AVIIF_KEYFRAME */
    e->offset = offset;
    e->size = size;
    avi->frames++;

    if (size > avi->max_frame_size)
        avi->max_frame_size = size;

    return 0;
}

int cine_avi_finish(cine_avi_t* avi)
{
    if (!avi || !avi->fd)
        return 0;

    if (gui_menu_shown() && !cine_shutdown)
        cine_wait_menu_closed();

    int ok = 1;

    if (avi->frames > 0 && !avi->index)
        ok = 0;

    if (FIO_SeekSkipFile(avi->fd, avi->file_size, SEEK_SET) < 0)
        ok = 0;

    if (ok)
    {
        unsigned char hdr[8];
        cine_put_u32(hdr, AVI_HEADER_IDX1);        /* 'idx1' */
        cine_put_u32(hdr + 4,
                     avi->frames * sizeof(struct cine_avi_index_entry));

        if (FIO_WriteFile(avi->fd, hdr, 8) != 8)
            ok = 0;

        if (ok && avi->frames)
        {
            uint32_t n = avi->frames * sizeof(struct cine_avi_index_entry);
            if (FIO_WriteFile(avi->fd, avi->index, (int)n) != (int)n)
                ok = 0;
        }
    }

    if (ok && !cine_avi_write_header(avi, 1))
        ok = 0;

    if (!ok)
    {
        CINE_TRACE("finalize failed for %s (frames=%d)",
                   avi->path, avi->frames);
        cine_avi_write_header(avi, 0);
    }

    FIO_CloseFile(avi->fd);
    free(avi->index);
    free(avi->header);
    free(avi);
    return ok;
}

uint32_t cine_avi_frames(const cine_avi_t* avi)
{
    return avi ? avi->frames : 0;
}

const char* cine_avi_path(const cine_avi_t* avi)
{
    return avi ? avi->path : "";
}
