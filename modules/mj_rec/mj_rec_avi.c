/**
 * mj_rec - AVI container, writer task and frame append.
 */

#include "mj_rec.h"
#include "edmac-memcpy.h"

/* Largest LV JPEG seen by lvfocus. */
#define MJ_MAX_JPEG (320 * 1024)

/* The AVI currently being recorded (0 when idle). */
RIFFFILE* mjpeg;

int FioTime, OldFioTime;
volatile int len = 0;
int mj_last_write_size;
uint32_t mj_rec_movi_pos;

static void mj_store_u32(void* p, uint32_t v)
{
    /* Some AVI size fields (ICMT at +266, ICRD at +338) are 2-byte aligned.
     * The 450D CPU is ARMv5: an unaligned 32-bit store is aligned down, which
     * moved those sizes two bytes early and made ffmpeg parse the comment text
     * as a chunk.  memcpy is byte-safe. */
    memcpy(p, &v, 4);
}

static void mj_index_add(RIFFFILE* rf, uint32_t offset, uint32_t size)
{
    if (!rf || !rf->index)
        return;

    if (rf->index_curpos + 16 > rf->index_size)
    {
        uint32_t new_size = rf->index_size ? rf->index_size * 2 : 0x1000;
        while (new_size < rf->index_curpos + 16)
            new_size *= 2;

        unsigned char* ni = (unsigned char*)malloc(new_size);
        if (!ni)
        {
            MJ_TRACE("index grow failed size=%d", (int)new_size);
            return;
        }
        memcpy(ni, rf->index, rf->index_curpos);
        free(rf->index);
        rf->index = ni;
        rf->pindex_real_size = (uint32_t*)(rf->index + 4);
        rf->index_size = new_size;
    }

    struct AVIIndexChunk* e =
        (struct AVIIndexChunk*)(rf->index + rf->index_curpos);
    e->ckID = 0x63643030;       /* "00dc" */
    e->flags = 0x10;            /* AVIIF_KEYFRAME */
    e->offset = offset;
    e->size = size;
    rf->index_curpos += 16;
    *rf->pindex_real_size = rf->index_curpos - 8;
}

void* mjpegCreateFile(const char* fname)
{
    FILE* fd = FIO_CreateFile(fname);
    if (!fd)
        return 0;

    RIFFFILE* riff = (RIFFFILE*)malloc(sizeof(RIFFFILE));
    if (!riff)
    {
        FIO_CloseFile(fd);
        return 0;
    }
    memset(riff, 0, sizeof(RIFFFILE));
    riff->fd = fd;
    riff->header = (unsigned char*)malloc(HEADERBYTES);
    if (!riff->header)
    {
        FIO_CloseFile(riff->fd);
        free(riff);
        return 0;
    }
    memset(riff->header, 0, HEADERBYTES);

    riff->index_size = 0x1000;  /* grows on demand; 4 KB fits the tight heap */
    riff->index = (unsigned char*)malloc(riff->index_size);
    if (!riff->index)
    {
        FIO_CloseFile(riff->fd);
        free(riff->header);
        free(riff);
        return 0;
    }

    riff->pFileSize = (uint32_t*)(riff->header + 4);
    *riff->pFileSize = HEADERBYTES - 8;
    uint32_t* pnum = 0;
    uint32_t offset = 0;

    char* ptr = (char*)riff->header;                    /* addr = 0 */
    strncpy(ptr, "RIFF", 4);
    offset += 8;
    ptr = (char*)(riff->header + offset);               /* addr = 8 */
    strncpy(ptr, "AVI LIST", 8);
    offset += 8;
    pnum = (uint32_t*)(riff->header + offset);          /* addr = 16 */
    mj_store_u32(pnum, 40 + sizeof(struct AVIHeader) + sizeof(struct AVIStreamHeader) + sizeof(struct AVIStreamFormat));
    offset += 4;
    ptr = (char*)(riff->header + offset);               /* addr = 20 */
    strncpy(ptr, "hdrlavih", 8);
    offset += 8;
    pnum = (uint32_t*)(riff->header + offset);          /* addr = 28 */
    mj_store_u32(pnum, sizeof(struct AVIHeader));
    offset += 4;
    riff->aviheader = (struct AVIHeader*)(riff->header + offset);    /* addr = 32 */
    riff->aviheader->dwStreams = 1;                     /* only video stream */
    riff->aviheader->dwFlags = 0x110;                   /* has index & interleaved */
    offset += sizeof(struct AVIHeader);
    ptr = (char*)(riff->header + offset);               /* addr = 88 */
    strncpy(ptr, "LIST", 4);
    offset += 4;
    pnum = (uint32_t*)(riff->header + offset);          /* addr = 92 */
    mj_store_u32(pnum, 20 + sizeof(struct AVIStreamHeader) + sizeof(struct AVIStreamFormat));
    offset += 4;
    ptr = (char*)(riff->header + offset);               /* addr = 96 */
    strncpy(ptr, "strlstrh", 8);
    offset += 8;
    pnum = (uint32_t*)(riff->header + offset);          /* addr = 104 */
    mj_store_u32(pnum, sizeof(struct AVIStreamHeader));
    offset += 4;
    riff->avistreamheader = (struct AVIStreamHeader*)(riff->header + offset);   /* addr = 108 */
    riff->avistreamheader->fccType = 0x73646976;        /* 'vids' */
    riff->avistreamheader->fccHandler = 0x67706a6d;     /* 'mjpg' */
    offset += sizeof(struct AVIStreamHeader);
    ptr = (char*)(riff->header + offset);               /* addr = 164 */
    strncpy(ptr, "strf", 4);
    offset += 4;
    pnum = (uint32_t*)(riff->header + offset);          /* addr = 168 */
    mj_store_u32(pnum, sizeof(struct AVIStreamFormat));
    offset += 4;
    riff->avistreamformat = (struct AVIStreamFormat*)(riff->header + offset);   /* addr = 172 */
    offset += sizeof(struct AVIStreamFormat);

    ptr = (char*)(riff->header + offset);               /* addr = 212 */
    strncpy(ptr, "LIST", 4);
    offset += 4;
    pnum = (uint32_t*)(riff->header + offset);          /* addr = 216 */
    mj_store_u32(pnum, 12 + MAXSOFTDESC_SZ + 8 + MAXCOMMENT_SZ + 8 + MAXDATE_SZ);   /* ISFT, ICMT & ICRD */
    offset += 4;
    ptr = (char*)(riff->header + offset);               /* addr = 220 */
    strncpy(ptr, "INFOISFT", 8);
    offset += 8;
    pnum = (uint32_t*)(riff->header + offset);          /* addr = 228 */
    mj_store_u32(pnum, MAXSOFTDESC_SZ);                 /* ISFT */
    offset += 4;
    riff->pSoftStr = (char*)(riff->header + offset);    /* addr = 232 */
    offset += MAXSOFTDESC_SZ;
    ptr = (char*)(riff->header + offset);               /* addr = 262 */
    strncpy(ptr, "ICMT", 4);
    offset += 4;
    pnum = (uint32_t*)(riff->header + offset);          /* addr = 266 */
    mj_store_u32(pnum, MAXCOMMENT_SZ);                  /* ICMT */
    offset += 4;
    riff->pCommentStr = (char*)(riff->header + offset); /* addr = 270 */
    offset += MAXCOMMENT_SZ;

    ptr = (char*)(riff->header + offset);               /* addr = 334 */
    strncpy(ptr, "ICRD", 4);
    offset += 4;
    pnum = (uint32_t*)(riff->header + offset);          /* addr = 338 */
    mj_store_u32(pnum, MAXDATE_SZ);                     /* ICRD */
    offset += 4;
    riff->pDateStr = (char*)(riff->header + offset);    /* addr = 342 */
    offset += MAXDATE_SZ;

    riff->realHeaderSize = offset;

    /* JUNK chunk */
    ptr = (char*)(riff->header + offset);               /* addr = 364 */
    strncpy(ptr, "JUNK", 4);
    offset += 4;
    uint32_t junk_size = HEADERBYTES - riff->realHeaderSize - 20;
    pnum = (uint32_t*)(riff->header + offset);          /* addr = 368 */
    mj_store_u32(pnum, junk_size);
    offset += 4;

    ptr = (char*)(riff->header + HEADERBYTES - 12);     /* addr = 4084 */
    strncpy(ptr, "LIST", 4);
    riff->pDataSize = (uint32_t*)(riff->header + HEADERBYTES - 8);  /* 4088 */
    *riff->pDataSize = 4;
    ptr += 8;                                           /* addr = 4092 */
    strncpy(ptr, "movi", 4);

    /* index chunk */
    riff->pindex_real_size = (uint32_t*)(riff->index + 4);
    ptr = (char*)riff->index;
    strncpy(ptr, "idx1", 4);
    *riff->pindex_real_size = 0;
    riff->index_curpos = 8;
    *riff->pFileSize += 8;

    if (!FIO_WriteFile(riff->fd, riff->header, HEADERBYTES))
    {
        FIO_CloseFile(riff->fd);
        free(riff->header);
        free(riff->index);
        free(riff);
        return 0;
    }

    return (void*)riff;
}

int mjpegSetup(void* p, int fwidth, int fheight, double fps, int quality)
{
    RIFFFILE* rf = (RIFFFILE*)p;
    if (!rf)
        return 0;
    rf->fps = fps;
    rf->aviheader->dwMicroSecPerFrame = (uint32_t)(1000000.0/fps);
    rf->aviheader->dwWidth = fwidth;
    rf->aviheader->dwHeight = fheight;
    rf->avistreamheader->dwScale = 1000;
    rf->avistreamheader->dwRate = (uint32_t)(1000.0*fps);
    rf->avistreamheader->dwQuality = quality;
    rf->avistreamformat->biSize = 40;
    rf->avistreamformat->biWidth = fwidth;
    rf->avistreamformat->biHeight = fheight;
    rf->avistreamformat->biPlanes = 1;
    rf->avistreamformat->biBitCount = 24;
    rf->avistreamformat->biCompression = 0x47504A4D;    /* 'MJPG' */
    rf->avistreamformat->biSizeImage = fwidth*fheight*3;
    return 1;
}

int mjpegSetInfo(void* p, const char* software, const char* comment,
                        const char* date)
{
    RIFFFILE* rf = (RIFFFILE*)p;
    if (!rf)
        return 0;
    if (software)
    {
        strncpy(rf->pSoftStr, software, MAXSOFTDESC_SZ - 1);
        rf->pSoftStr[MAXSOFTDESC_SZ - 1] = 0;
    }
    else
        rf->pSoftStr[0] = 0;
    if (comment)
    {
        strncpy(rf->pCommentStr, comment, MAXCOMMENT_SZ - 1);
        rf->pCommentStr[MAXCOMMENT_SZ - 1] = 0;
    }
    else
        rf->pCommentStr[0] = 0;
    if (date)
    {
        strncpy(rf->pDateStr, date, MAXDATE_SZ - 1);
        rf->pDateStr[MAXDATE_SZ - 1] = 0;
    }
    else
        rf->pDateStr[0] = 0;
    return 1;
}

int mjpegSetMaxChunkSize(void* p, unsigned int sz)
{
    RIFFFILE* rf = (RIFFFILE*)p;
    if (!rf)
        return 0;
    rf->aviheader->dwSuggestedBufferSize = sz;
    rf->aviheader->dwMaxBytesPerSec = (int)(sz*rf->fps) + 1;
    rf->avistreamheader->dwSuggestedBufferSize = sz;
    return 1;
}

int mjpegCloseFile(void* p)
{
    RIFFFILE* rf = (RIFFFILE*)p;
    if (!rf)
        return 0;

    int res = 1;
    /* write index */
    if (rf->index)
    {
        if (FIO_WriteFile(rf->fd, rf->index, *rf->pindex_real_size + 8) != *rf->pindex_real_size + 8)
            res = 0;
        else
            *rf->pFileSize += *rf->pindex_real_size;
    }
    else
        res = 0;

    /* write modified header */
    rf->aviheader->dwTotalFrames = rf->frames;
    rf->avistreamheader->dwLength = rf->frames;
    FIO_SeekSkipFile(rf->fd, 0, SEEK_SET);

    if (FIO_WriteFile(rf->fd, rf->header, HEADERBYTES) != HEADERBYTES)
        res = 0;
    else
        LEDBLUE = LEDOFF;
    FIO_CloseFile(rf->fd);
    free(rf->header);
    if (rf->index)
        free(rf->index);
    free(rf);
    return res;
}

/* Mark a buffer full and remember the oldest pending buffer in FioBufIndex.
 * The writer must write buffers in the order they were filled, otherwise the
 * AVI frame order (and now the idx1 offsets) would be wrong. */
void mj_mark_full(int idx)
{
    int other = idx ^ 1;
    if (FioBufFull[other])
        FioBufIndex = other;
    else
        FioBufIndex = idx;
    MJ_BARRIER();
    FioBufFull[idx] = 1;
}

void mj_rec_writer_task(void* unused)
{
    uint32_t last_trace_snapshot = 0;

    (void)unused;
    mj_rec_writer_running = 1;

    while (!mj_rec_quit)
    {
        /* Persist the ML trace while recording.  The core snapshot task is
         * gated by job_state_ready_to_take_pic(), which can be false in LV,
         * so without this the [MJREC] lines stay in RAM until the user toggles
         * DebugMsg Log.  The writer task already owns card I/O. */
        if (mj_rec_started && ml_trace_enabled())
        {
            uint32_t now = get_ms_clock_value();
            if (now - last_trace_snapshot >= 2000)
            {
                last_trace_snapshot = now;
                ml_trace_snapshot();
            }
        }

        /* Pick any full buffer, not only FioBufIndex: stop may have marked a
         * second buffer for flushing. */
        int idx = -1;
        if (FioBufFull[FioBufIndex]) idx = FioBufIndex;
        else if (FioBufFull[0]) idx = 0;
        else if (FioBufFull[1]) idx = 1;

        if (idx >= 0)
        {
            write_done = 0;
            OldFioTime = get_ms_clock_value();

            MJ_BARRIER();
            RIFFFILE* rf = (RIFFFILE*)mjpeg;
            int write_size = chunk_size[idx];
            int wrote = 0;
            if (rf && fiobuf[idx] && write_size > 0)
                wrote = FIO_WriteFile(rf->fd, fiobuf[idx], write_size);

            FioTime = get_ms_clock_value() - OldFioTime;
            mj_last_write_size = write_size;
            MJ_TRACE("write idx=%d size=%d wrote=%d dt=%dms free=%d/%d",
                     idx, write_size, wrote, FioTime,
                     GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
            if (rf && wrote == write_size)
            {
                len += write_size;
                *rf->pDataSize += write_size;
                *rf->pFileSize += write_size;
            }
            else
            {
                MJ_TRACE("write SHORT idx=%d wanted=%d wrote=%d",
                         idx, write_size, wrote);
            }

            chunk_size[idx] = 0;
            pFioBuf[idx] = fiobuf[idx];
            MJ_BARRIER();
            FioBufFull[idx] = 0;
            {
                int other = idx ^ 1;
                if (FioBufFull[other])
                    FioBufIndex = other;
            }
            write_done = 1;
        }
        else
        {
            write_done = 1;
            msleep(10);
        }
    }

    mj_rec_writer_running = 0;
}

/* Append one LV JPEG (src/size) to the current AVI buffer.
 *
 * use_dma=1 is used from the ROM hook at 0xFFAD586C: the LV task calls us when
 * the JPEG is complete, so an EDMAC copy is both safe and fast.
 * use_dma=0 is the polling fallback; it uses a CPU copy and is much slower.
 *
 * The caller owns the source buffer; we validate it and never copy more than
 * one 320 KB LV JPEG into a 512 KB buffer. */
void mj_rec_append_frame(char* src, uint32_t size, int use_dma)
{
    RIFFFILE* rf = (RIFFFILE*)mjpeg;
    if (!rf || !fiobuf[0] || !fiobuf[1])
        return;

    if (!src || size < 4 || size > MJ_MAX_JPEG)
    {
        DropCount++;
        if (DropCount < 8)
            MJ_TRACE("cap invalid size=%d src=%x", (int)size, (unsigned)src);
        return;
    }

    /* JPEG SOI.  Do this before touching the rest of the buffer. */
    if ((unsigned char)src[0] != 0xFF || (unsigned char)src[1] != 0xD8)
    {
        DropCount++;
        if (DropCount < 8)
            MJ_TRACE("cap no SOI size=%d src=%x", (int)size, (unsigned)src);
        return;
    }

    /* The polling fallback can see a stale or reused Canon buffer.  A stale
     * JPEG header plus raw YUVA data would pass the SOI test, so require an
     * EOI marker near the end of the polling copy.  The ROM-hook path copies
     * a completed JPEG and is trusted. */
    if (!use_dma)
    {
        int eoi = 0;
        int first = (int)size - 2;
        int last = (int)size - 16;
        if (last < 0) last = 0;
        for (int i = first; i >= last; i--)
        {
            if ((unsigned char)src[i] == 0xFF && (unsigned char)src[i + 1] == 0xD9)
            {
                eoi = 1;
                break;
            }
        }
        if (!eoi)
        {
            DropCount++;
            if (DropCount < 8)
                MJ_TRACE("cap no EOI poll size=%d src=%x", (int)size, (unsigned)src);
            return;
        }
    }

    uint32_t now = get_ms_clock_value();

    /* Do not leave a partial buffer sitting until Stop: flush at least twice
     * a second so a short clip is never just the AVI header. */
    if (chunk_size[CurrentBufIndex] > 0 &&
        now - mj_rec_last_flush >= 500)
    {
        mj_mark_full(CurrentBufIndex);
        CurrentBufIndex ^= 1;
        mj_rec_last_flush = now;
        MJ_TRACE("cap periodic flush -> cur=%d full=%d/%d",
                 CurrentBufIndex, FioBufFull[0], FioBufFull[1]);
    }

    /* EDMAC rounds the copy up to 0x800, so reserve that much room too. */
    uint32_t copy_len = use_dma ? ((size + 0x7FF) & ~0x7FFu) : size;
    uint32_t need = 8 + ((size + 1) & ~1u);
    uint32_t need_dma = 8 + copy_len;
    int bufsz = mj_rec_active_bufsz > 0 ? mj_rec_active_bufsz : mj_rec_buf_size();

    if (chunk_size[CurrentBufIndex] + (int)need_dma > bufsz)
    {
        if (chunk_size[CurrentBufIndex] > 0)
        {
            mj_mark_full(CurrentBufIndex);
            MJ_TRACE("cap flush idx=%d chunk=%d frame=%d",
                     FioBufIndex, chunk_size[FioBufIndex], FrameCount);
        }
        CurrentBufIndex ^= 1;
        mj_rec_last_flush = now;
        if (FioBufFull[CurrentBufIndex])
        {
            DropCount++;
            if (DropCount < 8)
                MJ_TRACE("cap drop busy cur=%d full=%d/%d",
                         CurrentBufIndex, FioBufFull[0], FioBufFull[1]);
            return;
        }
    }

    if (chunk_size[CurrentBufIndex] + (int)need_dma > bufsz)
    {
        DropCount++;
        if (DropCount < 8)
            MJ_TRACE("cap drop too big size=%d", (int)size);
        return;
    }

    char* dst = pFioBuf[CurrentBufIndex];
    uint32_t hdr_id = 0x63643030u;      /* "00dc" */
    uint32_t hdr_sz = size;
    memcpy(dst, &hdr_id, 4);
    memcpy(dst + 4, &hdr_sz, 4);
    if (use_dma)
        edmac_memcpy(dst + 8, src, copy_len);
    else
        memcpy(dst + 8, src, size);
    if (size & 1)
        dst[8 + size] = 0;

    /* The LV task may have replaced the buffer while we copied.  Do not
     * commit a torn frame.  In the hook path this should never trigger. */
    uint32_t size2 = MEM(0x8304);
    if (size2 != size ||
        (unsigned char)dst[8] != 0xFF || (unsigned char)dst[9] != 0xD8)
    {
        DropCount++;
        if (DropCount < 8)
            MJ_TRACE("cap torn frame=%d size=%d size2=%d dma=%d",
                     FrameCount, (int)size, (int)size2, use_dma);
        return;
    }

    pFioBuf[CurrentBufIndex] += need;
    chunk_size[CurrentBufIndex] += (int)need;
    if (max_frame_size < (int)size)
        max_frame_size = size;
    rf->frames++;
    FrameCount++;

    /* AVI 1.0 index entry: offset is relative to the 'movi' fourcc. */
    mj_index_add(rf, mj_rec_movi_pos, size);
    mj_rec_movi_pos += need;

    if (now - mj_rec_last_flush >= 500)
        mj_rec_last_flush = now;

    if (FrameCount < 8)
        MJ_TRACE("cap frame=%d size=%d dma=%d cur=%d chunk=%d/%d frames=%d",
                 FrameCount, (int)size, use_dma, CurrentBufIndex,
                 chunk_size[0], chunk_size[1], rf->frames);
}
