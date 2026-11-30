/**
 * pano_yuv - packed YUV12 accessors shared by alignment and stitching.
 *
 * Row layout: U, Y0, V, Y1, Y2, Y3 for each 4 horizontal pixels.
 */

#ifndef _pano_yuv_h_
#define _pano_yuv_h_

#include "pano.h"

static inline const uint8_t* pano_yuv_row(const pano_image_t* img, int y)
{
    return img->rgb + (size_t)y * img->stride;
}

static inline int pano_yuv_y_index(int x)
{
    static const uint8_t yi[4] = { 1, 3, 4, 5 };
    return yi[x & 3];
}

static inline int pano_yuv_y_at(const uint8_t* row, int x)
{
    return row[(size_t)(x >> 2) * 6 + pano_yuv_y_index(x)];
}

#endif
