/* Shared EXIF / CR2 embedded-JPEG scanner.
 *
 * See exif-thumb.h.  The parser is derived from the pano_frame_load() EXIF
 * implementation and keeps the candidate list unsorted so each caller can
 * apply its own policy (first, smallest, largest, tag filter).
 */

#include <dryos.h>
#include <fio-ml.h>
#include <mem.h>
#include <string.h>

#include "exif-thumb.h"

static int et_read16(const uint8_t* p, int little)
{
    if (little)
        return (int)p[0] | ((int)p[1] << 8);
    return ((int)p[0] << 8) | (int)p[1];
}

static uint32_t et_read32(const uint8_t* p, int little)
{
    if (little)
        return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
               ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int et_be16(const uint8_t* p)
{
    return ((int)p[0] << 8) | p[1];
}

/* Read a SHORT or LONG tag value stored inline in a directory entry. */
static int et_tag_value(const uint8_t* e, int little,
                        uint32_t* value, uint32_t* count)
{
    int type = et_read16(e + 2, little);
    uint32_t c = et_read32(e + 4, little);

    if (count)
        *count = c;
    if (!value || c < 1)
        return 0;

    if (type == 3)              /* SHORT */
    {
        *value = et_read16(e + 8, little);
        return 1;
    }
    if (type == 4)              /* LONG */
    {
        *value = et_read32(e + 8, little);
        return 1;
    }

    return 0;
}

/* Read a RATIONAL tag value.  The value is always stored out of line
 * (8 bytes per value), so it cannot use et_tag_value(). */
static int et_tag_rational(const uint8_t* e, int little,
                           const uint8_t* tiff, int len,
                           uint32_t* num, uint32_t* den)
{
    if (!e || !tiff || !num || !den)
        return 0;

    int type = et_read16(e + 2, little);
    uint32_t count = et_read32(e + 4, little);

    if (type != 5 || count < 1)
        return 0;

    uint32_t off = et_read32(e + 8, little);
    if (off > (uint32_t)len || (uint32_t)len - off < 8)
        return 0;

    uint32_t n = et_read32(tiff + off, little);
    uint32_t d = et_read32(tiff + off + 4, little);
    if (d == 0)
        return 0;

    *num = n;
    *den = d;
    return 1;
}

static int et_soi_ok(const uint8_t* file_buf, int file_buf_size,
                     uint32_t offset)
{
    if (!file_buf || offset > (uint32_t)file_buf_size ||
        (uint32_t)file_buf_size - offset < 3)
        return -1;              /* outside the window: unknown */

    const uint8_t* p = file_buf + offset;
    return (p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) ? 1 : 0;
}

static void et_add(exif_scan_t* out, uint32_t file_size,
                   uint32_t offset, uint32_t length, uint32_t count,
                   int ifd, int tag, int width, int height)
{
    if (!out || out->count >= EXIF_MAX_CANDIDATES)
        return;
    if (length < 4 || length > EXIF_MAX_SEGMENT)
        return;
    if (offset > 0x7FFFFFFFu || length > 0x7FFFFFFFu - offset)
        return;
    if (offset > file_size || length > file_size - offset)
        return;

    for (int i = 0; i < out->count; i++)
    {
        if (out->jpeg[i].offset == offset &&
            out->jpeg[i].length == length)
            return;             /* fallback duplicate */
    }

    exif_jpeg_t* j = &out->jpeg[out->count++];
    j->offset = offset;
    j->length = length;
    j->count = count;
    j->ifd = (uint16_t)ifd;
    j->tag = (uint16_t)tag;
    j->width = width;
    j->height = height;
}

/* Parse an Exif IFD for the main-image dimensions, focal length and sensor
 * width.  FocalPlaneResolutionUnit: 2 = inch, 3 = cm, 4 = mm, 5 = um. */
static void et_parse_exif_dims(const uint8_t* tiff, int len, int little,
                               uint32_t off, int* pixel_w, int* pixel_h,
                               int* focal_mm_x100, int* sensor_width_um)
{
    if (!tiff || !pixel_w || !pixel_h || !focal_mm_x100 ||
        !sensor_width_um ||
        off < 8 || off > (uint32_t)len || (uint32_t)len - off < 2)
        return;

    int entries = et_read16(tiff + off, little);
    if (entries <= 0 || entries > 512)
        return;

    uint32_t end = off + 2 + (uint32_t)entries * 12;
    if (end > (uint32_t)len || (uint32_t)len - end < 4)
        return;

    uint32_t xres_num = 0;
    uint32_t xres_den = 0;
    int xres_unit = 0;

    for (int i = 0; i < entries; i++)
    {
        const uint8_t* e = tiff + off + 2 + i * 12;
        int tag = et_read16(e, little);
        uint32_t value;

        if ((tag == 0xA002 || tag == 0xA003) &&
            et_tag_value(e, little, &value, 0))
        {
            if (tag == 0xA002 && value > 0)
                *pixel_w = (int)value;
            else if (tag == 0xA003 && value > 0)
                *pixel_h = (int)value;
        }
        else if (tag == 0x920A)     /* FocalLength */
        {
            uint32_t n = 0, d = 0;
            if (et_tag_rational(e, little, tiff, len, &n, &d))
            {
                long long v = ((long long)n * 100 + d / 2) / d;
                if (v > 0 && v < 100000)
                    *focal_mm_x100 = (int)v;
            }
        }
        else if (tag == 0xA20E)     /* FocalPlaneXResolution */
        {
            et_tag_rational(e, little, tiff, len, &xres_num, &xres_den);
        }
        else if (tag == 0xA210)     /* FocalPlaneResolutionUnit */
        {
            et_tag_value(e, little, &value, 0);
            xres_unit = (int)value;
        }
    }

    if (*pixel_w > 0 && xres_num > 0 && xres_den > 0 &&
        xres_unit >= 2 && xres_unit <= 5)
    {
        long long unit_um = 0;

        switch (xres_unit)
        {
            case 2: unit_um = 25400; break;  /* inch */
            case 3: unit_um = 10000; break;  /* cm */
            case 4: unit_um = 1000; break;   /* mm */
            case 5: unit_um = 1; break;      /* um */
        }

        if (unit_um > 0)
        {
            long long um = (long long)*pixel_w * unit_um * xres_den / xres_num;
            if (um > 0 && um < 1000000)
                *sensor_width_um = (int)um;
        }
    }
}

static void et_candidate(int avail,
                         const uint8_t* file_buf, int file_buf_size,
                         uint32_t file_size, uint32_t tiff_abs,
                         int strict_avail,
                         uint32_t off, uint32_t len, uint32_t count,
                         int ifd, int tag, int width, int height,
                         exif_scan_t* out)
{
    if (!off || len < 4)
        return;

    if (strict_avail)
    {
        /* The EXIF thumbnail is stored inside the APP1 segment. */
        if (off > (uint32_t)avail || len > (uint32_t)avail - off)
            return;
    }

    if (off > 0xFFFFFFFFu - tiff_abs)
        return;

    uint32_t abs = tiff_abs + off;
    if (abs > file_size || len > file_size - abs)
        return;

    if (et_soi_ok(file_buf, file_buf_size, abs) == 0)
        return;

    et_add(out, file_size, abs, len, count, ifd, tag, width, height);
}

/* Parse the TIFF IFD chain.  IFD0/IFD1 carry the embedded JPEGs; IFD2/IFD3
 * hold the CR2 RAW payload and must not be selected.  Candidate data may lie
 * outside `avail` (CR2), in which case the caller reads it by offset. */
static void et_parse_tiff(const uint8_t* tiff, int avail,
                          const uint8_t* file_buf, int file_buf_size,
                          uint32_t file_size, uint32_t tiff_abs,
                          int strict_avail, exif_scan_t* out)
{
    if (!tiff || avail < 8 || !out)
        return;

    int little;
    if (tiff[0] == 'I' && tiff[1] == 'I')
        little = 1;
    else if (tiff[0] == 'M' && tiff[1] == 'M')
        little = 0;
    else
        return;

    if (et_read16(tiff + 2, little) != 42)
        return;

    uint32_t off = et_read32(tiff + 4, little);

    for (int ifd = 0; ifd < 4; ifd++)
    {
        if (off < 8 || off > (uint32_t)avail ||
            (uint32_t)avail - off < 2)
            break;

        int entries = et_read16(tiff + off, little);
        if (entries <= 0 || entries > 512)
            break;

        uint32_t end = off + 2 + (uint32_t)entries * 12;
        if (end > (uint32_t)avail || (uint32_t)avail - end < 4)
            break;

        uint32_t t_off = 0, t_len = 0, t_count = 0;
        uint32_t s_off = 0, s_len = 0, s_count = 0;
        uint32_t iw = 0, ih = 0;
        uint32_t exif_off = 0;

        for (int i = 0; i < entries; i++)
        {
            const uint8_t* e = tiff + off + 2 + i * 12;
            int tag = et_read16(e, little);
            uint32_t value;
            uint32_t count;

            if (tag == 0x0201)          /* JpegIFOffset */
            {
                if (et_tag_value(e, little, &value, &count))
                {
                    t_off = value;
                    t_count = count;
                }
            }
            else if (tag == 0x0202)     /* JpegIFByteCount */
            {
                if (et_tag_value(e, little, &value, &count))
                {
                    t_len = value;
                    t_count = count;
                }
            }
            else if (tag == 0x0111)     /* StripOffsets */
            {
                if (et_tag_value(e, little, &value, &count))
                {
                    s_off = value;
                    s_count = count;
                }
            }
            else if (tag == 0x0117)     /* StripByteCounts */
            {
                if (et_tag_value(e, little, &value, &count))
                {
                    s_len = value;
                    s_count = count;
                }
            }
            else if (tag == 0x0100)     /* ImageWidth */
            {
                if (et_tag_value(e, little, &value, 0) && value > 0)
                    iw = value;
            }
            else if (tag == 0x0101)     /* ImageLength */
            {
                if (et_tag_value(e, little, &value, 0) && value > 0)
                    ih = value;
            }
            else if (tag == 0x0112 && ifd == 0)  /* Orientation */
            {
                if (et_tag_value(e, little, &value, 0) &&
                    value >= 1 && value <= 8)
                    out->orientation = (int)value;
            }
            else if (tag == 0x8769)     /* ExifIFD */
            {
                et_tag_value(e, little, &exif_off, 0);
            }
        }

        if (iw > 0 && ih > 0 && out->pixel_w <= 0)
        {
            out->pixel_w = (int)iw;
            out->pixel_h = (int)ih;
        }

        if (exif_off)
            et_parse_exif_dims(tiff, avail, little, exif_off,
                               &out->pixel_w, &out->pixel_h,
                               &out->focal_mm_x100,
                               &out->sensor_width_um);

        et_candidate(avail, file_buf, file_buf_size,
                     file_size, tiff_abs, strict_avail,
                     t_off, t_len, t_count, ifd,
                     EXIF_TAG_JPEG_IF, (int)iw, (int)ih, out);

        et_candidate(avail, file_buf, file_buf_size,
                     file_size, tiff_abs, strict_avail,
                     s_off, s_len, s_count, ifd,
                     EXIF_TAG_STRIP, (int)iw, (int)ih, out);

        uint32_t next = et_read32(tiff + end, little);
        if (next == 0)
            break;
        off = next;
    }
}

/* Last resort: a second SOI before the main scan is almost always Canon's
 * embedded thumbnail.  Only the first complete JPEG is reported, matching
 * the old fallback. */
static void et_fallback(const uint8_t* buf, int size, uint32_t file_size,
                        exif_scan_t* out)
{
    if (!buf || size < 4)
        return;

    int candidates = 0;

    for (int i = 2; i + 3 < size; i++)
    {
        if (buf[i] != 0xFF || buf[i + 1] != 0xD8 || buf[i + 2] != 0xFF)
            continue;

        if (++candidates > 8)
            break;

        int limit = i + 64 * 1024;
        if (limit > size)
            limit = size;

        for (int j = i + 2; j + 1 < limit; j++)
        {
            if (buf[j] == 0xFF && buf[j + 1] == 0xD9)
            {
                et_add(out, file_size, (uint32_t)i, (uint32_t)(j + 2 - i),
                       1, 0xFF, EXIF_TAG_NONE, 0, 0);
                return;
            }
        }
    }
}

int exif_scan_buffer(const uint8_t* buf, int size, uint32_t file_size,
                     int with_fallback, exif_scan_t* out)
{
    if (!buf || size < 4 || !out)
        return -1;

    memset(out, 0, sizeof(*out));
    out->abi_magic = EXIF_SCAN_ABI_MAGIC;
    out->format = EXIF_FORMAT_UNKNOWN;

    if (file_size < (uint32_t)size)
        file_size = (uint32_t)size;

    if (buf[0] == 0xFF && buf[1] == 0xD8)
    {
        out->format = EXIF_FORMAT_JPEG;

        int pos = 2;
        while (pos + 4 <= size)
        {
            if (buf[pos] != 0xFF)
            {
                pos++;
                continue;
            }

            int marker = buf[pos + 1];
            if (marker == 0xFF)
            {
                pos++;
                continue;
            }

            pos += 2;

            if (marker == 0xD8 || marker == 0xD9 || marker == 0x01 ||
                (marker >= 0xD0 && marker <= 0xD7))
                continue;

            if (marker == 0xDA)     /* start of scan */
                break;

            if (pos + 2 > size)
                break;

            int seg_len = et_be16(buf + pos);
            if (seg_len < 2 || pos + seg_len > size)
                break;

            if (marker == 0xE1 && seg_len >= 8 &&
                memcmp(buf + pos + 2, "Exif\0\0", 6) == 0)
            {
                const uint8_t* tiff = buf + pos + 8;
                int tiff_len = seg_len - 8;
                uint32_t tiff_abs = (uint32_t)(pos + 8);
                int before = out->count;

                out->tiff_offset = tiff_abs;
                et_parse_tiff(tiff, tiff_len, buf, size, file_size,
                              tiff_abs, 1, out);

                if (out->count > before)
                    break;
            }

            pos += seg_len;
        }

        if (with_fallback)
            et_fallback(buf, size, file_size, out);
        return 0;
    }

    if ((buf[0] == 'I' && buf[1] == 'I') ||
        (buf[0] == 'M' && buf[1] == 'M'))
    {
        out->format = EXIF_FORMAT_TIFF;
        out->tiff_offset = 0;

        et_parse_tiff(buf, size, buf, size, file_size, 0, 0, out);
        if (with_fallback)
            et_fallback(buf, size, file_size, out);
        return 0;
    }

    return 0;
}

int exif_scan_file(const char* path, int with_fallback, exif_scan_t* out)
{
    if (!path || !out)
        return -1;

    memset(out, 0, sizeof(*out));
    out->abi_magic = EXIF_SCAN_ABI_MAGIC;
    out->format = EXIF_FORMAT_UNKNOWN;

    uint32_t fsize = 0;
    if (FIO_GetFileSize(path, &fsize) != 0)
        return -2;
    if (fsize < 4)
        return -3;

    int want = EXIF_SCAN_HEADER_SIZE;
    if ((uint32_t)want > fsize)
        want = (int)fsize;

    /* Fixed size, not the file size: see PITFALLS 15.2b.  The extra sector is
     * the FIO/DMA overrun slack, not part of the scanned data. */
    uint8_t* buf = fio_malloc(EXIF_SCAN_HEADER_SIZE + 512);
    if (!buf)
        return -4;

    FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
    {
        fio_free(buf);
        return -5;
    }

    int total = 0;
    while (total < want)
    {
        int remaining = want - total;
        int r = FIO_ReadFile(f, buf + total, remaining);
        if (r <= 0 || r > remaining)
            break;
        total += r;
    }

    FIO_CloseFile(f);

    if (total < 4)
    {
        fio_free(buf);
        return -6;
    }

    const uint8_t* snap = (const uint8_t*)ml_dma_snapshot(buf);
    int r = exif_scan_buffer(snap, total, fsize, with_fallback, out);
    fio_free(buf);
    return r;
}

int exif_read_segment(const char* path, uint32_t offset, uint32_t length,
                      uint8_t** out)
{
    if (!path || !out || length < 4 || length > EXIF_MAX_SEGMENT)
        return -1;
    if (offset > 0x7FFFFFFFu || length > 0x7FFFFFFFu - offset)
        return -2;

    *out = 0;

    /* FIO/DMA reads into small allocations are unsafe on this port, and the
     * transfer can also write up to a sector past `length` (PITFALLS 15.2b). */
    uint32_t alloc = length;
    if (alloc < 64 * 1024)
        alloc = 64 * 1024;
    alloc += 512;

    uint8_t* buf = fio_malloc(alloc);
    if (!buf)
        return -3;

    FILE* f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
    {
        fio_free(buf);
        return -4;
    }

    int total = 0;
    if (FIO_SeekSkipFile(f, (int64_t)offset, SEEK_SET) >= 0)
    {
        while (total < (int)length)
        {
            int remaining = (int)length - total;
            int r = FIO_ReadFile(f, buf + total, remaining);
            if (r <= 0 || r > remaining)
                break;
            total += r;
        }
    }

    FIO_CloseFile(f);

    if (total != (int)length || buf[0] != 0xFF || buf[1] != 0xD8)
    {
        fio_free(buf);
        return -5;
    }

    *out = buf;
    return 0;
}
