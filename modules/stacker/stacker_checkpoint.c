/* Live-stack checkpoints: alternating raw accumulator slots and optional
 * viewable snapshots.  Files live in the card root so the DCIM scanner never
 * mistakes them for captured JPEGs. */

#include <yuv12.h>
#include "stacker.h"
#include "stacker_checkpoint.h"

#define STACKER_CHECKPOINT_CHUNK   (32 * 1024)

static uint8_t stacker_cp_probe_buf[STACKER_CHECKPOINT_HEADER + 512]
    __attribute__((aligned(32)));

static void stacker_cp_put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t stacker_cp_get32(const uint8_t* p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint32_t stacker_cp_adler(uint32_t adler, const uint8_t* data, int len)
{
    uint32_t s1 = adler & 0xFFFFu;
    uint32_t s2 = (adler >> 16) & 0xFFFFu;

    for (int i = 0; i < len; i++)
    {
        s1 += data[i];
        if (s1 >= 65521u)
            s1 -= 65521u;
        s2 += s1;
        if (s2 >= 65521u)
            s2 -= 65521u;
    }

    return (s2 << 16) | s1;
}

static void stacker_cp_path_dat(int slot, char* path, int size)
{
    snprintf(path, size, "%s:/STKLIVE%d.DAT", stacker_drive_letter(),
             slot & 1);
}

static void stacker_cp_path_snapshot(int slot, int jpg, char* path, int size)
{
    snprintf(path, size, "%s:/DCIM/STKLIVE%d.%s", stacker_drive_letter(),
             slot & 1, jpg ? "JPG" : "BMP");
}

static void stacker_cp_pack_header(uint8_t* h,
                                   const stacker_checkpoint_meta_t* meta,
                                   uint32_t seq)
{
    memset(h, 0, STACKER_CHECKPOINT_HEADER);
    stacker_cp_put32(h + 0, STACKER_CHECKPOINT_MAGIC);
    stacker_cp_put32(h + 4, STACKER_CHECKPOINT_VERSION);
    stacker_cp_put32(h + 8, seq);
    stacker_cp_put32(h + 12, (uint32_t)meta->blend);
    stacker_cp_put32(h + 16, (uint32_t)meta->w);
    stacker_cp_put32(h + 20, (uint32_t)meta->h);
    stacker_cp_put32(h + 24, (uint32_t)meta->frames);
    stacker_cp_put32(h + 28, (uint32_t)meta->skipped);
    stacker_cp_put32(h + 32, (uint32_t)meta->hw_jpeg);
    stacker_cp_put32(h + 36, (uint32_t)meta->hw_scale);
    stacker_cp_put32(h + 40, (uint32_t)meta->hw_max_kb);
    stacker_cp_put32(h + 44, (uint32_t)meta->trail_decay);
    stacker_cp_put32(h + 48, (uint32_t)meta->last_folder);
    stacker_cp_put32(h + 52, (uint32_t)meta->last_fn);
    stacker_cp_put32(h + 56, yuv12_bytes(meta->w, meta->h));
    stacker_cp_put32(h + 60, 0);
}

static int stacker_cp_parse_header(const uint8_t* h,
                                   stacker_checkpoint_meta_t* meta,
                                   uint32_t* seq)
{
    if (stacker_cp_get32(h + 0) != STACKER_CHECKPOINT_MAGIC ||
        stacker_cp_get32(h + 4) != STACKER_CHECKPOINT_VERSION)
        return 0;

    int w = (int)stacker_cp_get32(h + 16);
    int hgt = (int)stacker_cp_get32(h + 20);
    int frames = (int)stacker_cp_get32(h + 24);
    if (w < 16 || hgt < 16 ||
        w > STACKER_MAX_IMAGE_W || hgt > STACKER_MAX_IMAGE_H ||
        frames <= 0)
        return 0;

    uint32_t payload = yuv12_bytes(w, hgt);
    if (stacker_cp_get32(h + 56) != payload)
        return 0;

    meta->blend = (int)stacker_cp_get32(h + 12);
    meta->w = w;
    meta->h = hgt;
    meta->frames = frames;
    meta->skipped = (int)stacker_cp_get32(h + 28);
    meta->hw_jpeg = (int)stacker_cp_get32(h + 32);
    meta->hw_scale = (int)stacker_cp_get32(h + 36);
    meta->hw_max_kb = (int)stacker_cp_get32(h + 40);
    meta->trail_decay = (int)stacker_cp_get32(h + 44);
    meta->last_folder = (int)stacker_cp_get32(h + 48);
    meta->last_fn = (int)stacker_cp_get32(h + 52);
    *seq = stacker_cp_get32(h + 8);
    return 1;
}

static int stacker_cp_read_header(const char* path, uint8_t* hdr)
{
    uint32_t size = 0;
    if (FIO_GetFileSize(path, &size) != 0 ||
        size < STACKER_CHECKPOINT_HEADER)
        return 0;

    FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
        return 0;

    int n = FIO_ReadFile(f, hdr, STACKER_CHECKPOINT_HEADER);
    FIO_CloseFile(f);
    return n == STACKER_CHECKPOINT_HEADER;
}

static uint32_t stacker_cp_payload_check(const uint8_t* hdr,
                                         const uint8_t* data, int len)
{
    uint32_t adler = stacker_cp_adler(1, hdr, 60);
    return stacker_cp_adler(adler, data, len);
}

void stacker_live_checkpoint_probe(void)
{
    int best_seq = 0;
    int best_frames = 0;

    if (stacker_shutdown || gui_menu_shown())
        return;

    for (int slot = 0; slot < 2; slot++)
    {
        char path[48];
        stacker_cp_path_dat(slot, path, sizeof(path));

        uint32_t size = 0;
        if (FIO_GetFileSize(path, &size) != 0 ||
            size < STACKER_CHECKPOINT_HEADER)
            continue;

        if (!stacker_cp_read_header(path, stacker_cp_probe_buf))
            continue;

        stacker_checkpoint_meta_t meta;
        uint32_t seq = 0;
        if (!stacker_cp_parse_header(stacker_cp_probe_buf, &meta, &seq))
            continue;
        if (size != STACKER_CHECKPOINT_HEADER +
                    yuv12_bytes(meta.w, meta.h))
            continue;

        if ((int)seq >= best_seq)
        {
            best_seq = (int)seq;
            best_frames = meta.frames;
        }
    }

    stacker_live_checkpoint_found = best_seq > 0;
    stacker_live_checkpoint_count = best_frames;
}

static int stacker_cp_write_slot(const uint8_t* accum,
                                 const stacker_checkpoint_meta_t* meta,
                                 uint32_t seq, int slot)
{
    uint32_t payload = yuv12_bytes(meta->w, meta->h);
    uint8_t hdr[STACKER_CHECKPOINT_HEADER];
    stacker_cp_pack_header(hdr, meta, seq);

    /* Checksum the metadata first, then the payload; the header is written
     * with the final checksum after both passes. */
    uint32_t adler = stacker_cp_adler(1, hdr, 60);
    adler = stacker_cp_adler(adler, accum, (int)payload);
    stacker_cp_put32(hdr + 60, adler);

    uint8_t* chunk = fio_malloc(STACKER_CHECKPOINT_CHUNK + 512);
    if (!chunk)
        return 0;

    char path[48];
    stacker_cp_path_dat(slot, path, sizeof(path));

    FILE* f = FIO_CreateFile(path);
    if (!f)
    {
        fio_free(chunk);
        return 0;
    }

    memcpy(chunk, hdr, STACKER_CHECKPOINT_HEADER);
    int ok = (FIO_WriteFile(f, chunk, STACKER_CHECKPOINT_HEADER) ==
              STACKER_CHECKPOINT_HEADER);

    for (uint32_t off = 0; ok && off < payload; )
    {
        if (stacker_shutdown)
        {
            ok = 0;
            break;
        }

        uint32_t n = payload - off;
        if (n > STACKER_CHECKPOINT_CHUNK)
            n = STACKER_CHECKPOINT_CHUNK;

        memcpy(chunk, accum + off, n);
        ok = (FIO_WriteFile(f, chunk, (int)n) == (int)n);
        off += n;
    }

    FIO_CloseFile(f);
    fio_free(chunk);

    if (!ok)
    {
        FIO_RemoveFile(path);
        return 0;
    }

    uint32_t check = 0;
    if (FIO_GetFileSize(path, &check) != 0 ||
        check != STACKER_CHECKPOINT_HEADER + payload)
    {
        FIO_RemoveFile(path);
        return 0;
    }

    return 1;
}

int stacker_live_checkpoint_save(const uint8_t* accum,
                                 const stacker_checkpoint_meta_t* meta,
                                 uint32_t seq)
{
    if (!accum || !meta || seq == 0)
        return 0;
    if (meta->w <= 0 || meta->h <= 0 ||
        meta->w > STACKER_MAX_IMAGE_W || meta->h > STACKER_MAX_IMAGE_H)
        return 0;

    if (!stacker_wait_menu_closed() || stacker_shutdown)
        return 0;

    int slot = (int)(seq & 1u);
    if (!stacker_cp_write_slot(accum, meta, seq, slot))
        return 0;

    stacker_live_checkpoint_found = 1;
    stacker_live_checkpoint_count = meta->frames;
    return 1;
}

int stacker_live_checkpoint_load(uint8_t** accum,
                                 stacker_checkpoint_meta_t* meta,
                                 uint32_t* seq_out)
{
    if (!accum || !meta || !seq_out)
        return -1;

    *accum = 0;
    memset(meta, 0, sizeof(*meta));
    *seq_out = 0;

    uint8_t* chunk = fio_malloc(STACKER_CHECKPOINT_CHUNK + 512);
    if (!chunk)
        return -1;

    struct
    {
        uint8_t hdr[STACKER_CHECKPOINT_HEADER];
        stacker_checkpoint_meta_t meta;
        uint32_t seq;
        uint32_t payload;
        int valid;
    } candidates[2];
    memset(candidates, 0, sizeof(candidates));

    for (int slot = 0; slot < 2; slot++)
    {
        char path[48];
        stacker_cp_path_dat(slot, path, sizeof(path));

        uint32_t size = 0;
        if (FIO_GetFileSize(path, &size) != 0 ||
            size < STACKER_CHECKPOINT_HEADER)
            continue;

        if (!stacker_cp_read_header(path, chunk))
            continue;

        memcpy(candidates[slot].hdr, chunk, STACKER_CHECKPOINT_HEADER);

        if (!stacker_cp_parse_header(candidates[slot].hdr,
                                     &candidates[slot].meta,
                                     &candidates[slot].seq))
            continue;

        uint32_t payload = yuv12_bytes(candidates[slot].meta.w,
                                       candidates[slot].meta.h);
        if (size != STACKER_CHECKPOINT_HEADER + payload)
            continue;

        candidates[slot].payload = payload;
        candidates[slot].valid = 1;
    }

    int order[2] = { -1, -1 };
    int n = 0;
    for (int slot = 0; slot < 2; slot++)
        if (candidates[slot].valid)
            order[n++] = slot;

    if (n == 2 &&
        candidates[order[1]].seq > candidates[order[0]].seq)
    {
        int t = order[0];
        order[0] = order[1];
        order[1] = t;
    }

    int io_failed = 0;

    /* Try newest slot first and allocate only one accumulator at a time;
     * a full-resolution frame plus the accumulator is already tight on
     * this port.  If its checksum is bad, fall back to the older slot. */
    for (int k = 0; k < n; k++)
    {
        int slot = order[k];
        char path[48];
        stacker_cp_path_dat(slot, path, sizeof(path));

        uint8_t* acc = yuv12_alloc(candidates[slot].payload);
        if (!acc)
        {
            fio_free(chunk);
            return -1;
        }

        FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
        if (!f)
        {
            yuv12_free(acc);
            io_failed = 1;
            continue;
        }

        int got_hdr = FIO_ReadFile(f, chunk, STACKER_CHECKPOINT_HEADER);
        int ok = (got_hdr == STACKER_CHECKPOINT_HEADER);

        uint32_t adler = stacker_cp_adler(1, candidates[slot].hdr, 60);
        uint32_t payload = candidates[slot].payload;

        for (uint32_t off = 0; ok && off < payload; )
        {
            if (stacker_shutdown)
            {
                ok = 0;
                break;
            }

            uint32_t want = payload - off;
            if (want > STACKER_CHECKPOINT_CHUNK)
                want = STACKER_CHECKPOINT_CHUNK;

            int got = FIO_ReadFile(f, chunk, (int)want);
            if (got != (int)want)
            {
                io_failed = 1;
                ok = 0;
                break;
            }

            adler = stacker_cp_adler(adler, chunk, got);
            memcpy(acc + off, chunk, (size_t)got);
            off += (uint32_t)got;
        }

        FIO_CloseFile(f);

        if (ok && stacker_cp_get32(candidates[slot].hdr + 60) != adler)
            ok = 0;

        if (ok)
        {
            fio_free(chunk);
            *accum = acc;
            *meta = candidates[slot].meta;
            *seq_out = candidates[slot].seq;
            stacker_live_checkpoint_found = 1;
            stacker_live_checkpoint_count = candidates[slot].meta.frames;
            return 1;
        }

        yuv12_free(acc);
    }

    fio_free(chunk);

    return io_failed ? -1 : 0;
}

int stacker_live_snapshot_write(const uint8_t* accum, int w, int h, int slot)
{
    if (!accum || w <= 0 || h <= 0)
        return 0;

    int jpg = 0;
#ifdef FEATURE_ROM_JPEG_ENCODER
    jpg = (stacker_output != STACKER_OUTPUT_BMP);
#endif

    char path[64];
    stacker_cp_path_snapshot(slot, jpg, path, sizeof(path));

#ifdef FEATURE_ROM_JPEG_ENCODER
    if (jpg)
        return stacker_write_jpeg_yuv(path, accum, w, h);
#endif
    return stacker_write_bmp_yuv(path, accum, w, h);
}

void stacker_live_checkpoint_clear(void)
{
    for (int slot = 0; slot < 2; slot++)
    {
        char path[48];
        stacker_cp_path_dat(slot, path, sizeof(path));
        FIO_RemoveFile(path);

        stacker_cp_path_snapshot(slot, 0, path, sizeof(path));
        FIO_RemoveFile(path);
        stacker_cp_path_snapshot(slot, 1, path, sizeof(path));
        FIO_RemoveFile(path);
    }

    stacker_live_checkpoint_found = 0;
    stacker_live_checkpoint_count = 0;
}
