/**
 * pano_align - multiscale translation/angle search.
 */

#ifndef _pano_align_h_
#define _pano_align_h_

#include "pano.h"

typedef struct
{
    int dx;
    int dy;
    float theta;
    int match;
} pano_pair_t;

int pano_align_plan(const pano_image_t* frames, int count,
                    int model, int overlap_percent, int refine,
                    int focal_mm, int sensor_um, int plane, int vertical,
                    pano_pair_t* pair, int* min_match);

#endif
