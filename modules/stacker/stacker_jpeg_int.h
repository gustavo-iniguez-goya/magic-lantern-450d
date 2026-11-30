/**
 * stacker JPEG internals shared by the picojpeg and hardware decoders.
 *
 * These row helpers live in stacker_jpeg.c because both the picojpeg and the
 * ROM-decoder paths use them; stacker_jpeg_hw.c includes this header instead
 * of duplicating them.  They are not part of the module's public API.
 */

#ifndef _stacker_jpeg_int_h_
#define _stacker_jpeg_int_h_

#include <stdint.h>

/* Compare one decoded luma/RGB row against the sharpness map and keep the
 * winning pixels.  `dx`/`dy` are output-scale shifts; the crop rectangle is
 * applied relative to the output origin. */
void stacker_focus_update_row(int y, int w,
                              const uint8_t* above,
                              const uint8_t* mid,
                              const uint8_t* below,
                              const uint8_t* rgb,
                              uint8_t* best_rgb,
                              uint8_t* best_sharp,
                              int force,
                              int dx, int dy,
                              int crop_x0, int crop_y0,
                              int cw, int ch);

/* Add one decoded luma/RGB row to the exposure-fusion accumulator and its
 * 8-bit weight map. */
void stacker_fuse_update_row(int y, int w,
                             const uint8_t* above,
                             const uint8_t* mid,
                             const uint8_t* below,
                             const uint8_t* rgb,
                             uint8_t* acc, uint8_t* weight,
                             int total, int force);

#endif
