/* Shared EXIF / CR2 embedded-JPEG scanner.
 *
 * The parser only reads metadata and reports every embedded JPEG it can
 * find.  Each module keeps its own selection policy and size limits, so the
 * existing behavior (first thumbnail, smallest thumbnail, largest preview)
 * is preserved.
 *
 * This is built once into the core (ML_SRC_OBJS).  Modules only include this
 * header; do not compile exif-thumb.c into a module, or the duplicated code
 * grows the TCC relocate block and can push it into shoot_malloc.
 */

#ifndef _exif_thumb_h_
#define _exif_thumb_h_

#include <stdint.h>

#define EXIF_SCAN_HEADER_SIZE   (96 * 1024)
#define EXIF_MAX_CANDIDATES     12
#define EXIF_MAX_SEGMENT        (32 * 1024 * 1024)

#define EXIF_FORMAT_UNKNOWN     0
#define EXIF_FORMAT_JPEG        1
#define EXIF_FORMAT_TIFF        2

/* Written first by every exif_scan_t producer.  Modules check it so an
 * autoexec.bin and .mo built from different header revisions fail loudly
 * instead of reading shifted fields as metadata. */
#define EXIF_SCAN_ABI_MAGIC     0x4D4C4558u  /* "XELM" */

/* Candidate tags.  EXIF_TAG_NONE marks the SOI/EOI fallback. */
#define EXIF_TAG_NONE           0x0000
#define EXIF_TAG_JPEG_IF        0x0201  /* JpegIFOffset / JpegIFByteCount */
#define EXIF_TAG_STRIP          0x0111  /* StripOffsets / StripByteCounts */

typedef struct
{
    uint32_t offset;    /* absolute file offset of the JPEG */
    uint32_t length;    /* JPEG byte count */
    uint32_t count;     /* TIFF tag count (preview code requires 1) */
    uint16_t ifd;       /* 0..3, or 0xFF for the SOI fallback */
    uint16_t tag;       /* EXIF_TAG_* */
    int width;          /* dimensions from this IFD, 0 if unknown */
    int height;
} exif_jpeg_t;

typedef struct
{
    uint32_t abi_magic;         /* EXIF_SCAN_ABI_MAGIC, checked by modules */
    int format;                 /* EXIF_FORMAT_* */
    uint32_t tiff_offset;       /* file offset of the TIFF header */
    int pixel_w;                /* main-image dimensions for aspect crops */
    int pixel_h;
    int focal_mm_x100;          /* EXIF FocalLength, hundredths of mm, 0 if absent */
    int sensor_width_um;        /* from FocalPlaneXResolution/unit and pixel_w, 0 if absent */
    int orientation;            /* EXIF Orientation (0x0112), 0 if absent */
    int count;
    exif_jpeg_t jpeg[EXIF_MAX_CANDIDATES];
} exif_scan_t;

/* Scan a header window.  `buf` is the first `size` bytes of the file;
 * `file_size` is the total file size and is used to validate candidates
 * whose data lies outside the window.  Candidate offsets are absolute file
 * offsets.  If `with_fallback` is set, a second-SOI JPEG found in the window
 * is reported as a tag-NONE candidate.  Returns 0 even when nothing was
 * found; check out->count. */
int exif_scan_buffer(const uint8_t* buf, int size, uint32_t file_size,
                     int with_fallback, exif_scan_t* out);

/* Read the first EXIF_SCAN_HEADER_SIZE bytes and scan them. */
int exif_scan_file(const char* path, int with_fallback, exif_scan_t* out);

/* Read one candidate into a fio_malloc()'ed buffer.  The caller frees it
 * with fio_free().  The JPEG SOI is verified. */
int exif_read_segment(const char* path, uint32_t offset, uint32_t length,
                      uint8_t** out);

#endif
