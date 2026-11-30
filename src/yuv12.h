/**
 * Packed 12bpp YUV (4:2:2) buffers.
 *
 * Layout, one 6-byte group per 4 horizontal pixels:
 *
 *     U, Y0, V, Y1, Y2, Y3
 *
 * Row stride is yuv12_stride(w) = ((w + 3) & ~3) * 3 / 2.  U and V are
 * signed (0 = neutral), Y is unsigned.  This is the format consumed by the
 * hardware JPEG encoder (jpeg-rom.h) and it is what stacker accumulates.
 *
 * The allocator returns a 32-byte aligned block because the ROM encoder
 * requires it; free it with yuv12_free(), never with free().
 */

#ifndef _yuv12_h_
#define _yuv12_h_

#include <stdint.h>
#include <stddef.h>

uint32_t yuv12_stride(int w);
uint32_t yuv12_bytes(int w, int h);

/* BT.601 full-range conversion with +128 rounding.  Inline: these run per
 * pixel in the JPEG paths and must not become cross-object calls. */
static inline int yuv12_clamp8(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

static inline int yuv12_clamp_chroma(int v)
{
    return v < -128 ? -128 : (v > 127 ? 127 : v);
}

static inline int yuv12_luma(int r, int g, int b)
{
    return yuv12_clamp8((77 * r + 150 * g + 29 * b + 128) >> 8);
}

static inline int yuv12_chroma_u(int r, int g, int b)
{
    return yuv12_clamp_chroma((-43 * r - 85 * g + 128 * b + 128) >> 8);
}

static inline int yuv12_chroma_v(int r, int g, int b)
{
    return yuv12_clamp_chroma((128 * r - 107 * g - 21 * b + 128) >> 8);
}

void *yuv12_alloc(size_t bytes);
void yuv12_free(void *p);

/* Convert one row of packed YUV12 to RGB24.  `rgb` receives `w * 3` bytes in
 * R, G, B order. */
void yuv12_row_to_rgb(const uint8_t *yuv, uint8_t *rgb, int w);

#endif
