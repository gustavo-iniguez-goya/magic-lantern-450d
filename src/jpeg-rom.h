/**
 * Portable interface to a platform ROM JPEG encoder.
 *
 * The 450D implementation drives Canon's ImagePlayer type-7 hardware encode
 * job.  Ports without this feature simply do not define
 * FEATURE_ROM_JPEG_ENCODER; modules must then keep a software fallback (for
 * stacker/sharpstk, BMP output).
 *
 * Input is packed 12bpp YUV:
 *
 *   one 6-byte group per 4 horizontal pixels in a row:
 *       U, Y0, V, Y1, Y2, Y3
 *   row stride = width * 3 / 2
 *   U/V are signed chroma (0 = neutral)
 *
 * The output is a complete baseline JPEG byte stream without EXIF/APP1.
 */

#ifndef _jpeg_rom_h_
#define _jpeg_rom_h_

#include <stdint.h>

#define JPEG_ROM_OK          0
#define JPEG_ROM_EINVAL     -1
#define JPEG_ROM_EBUSY      -2
#define JPEG_ROM_EUNSAFE    -3
#define JPEG_ROM_ENODRIVER  -4
#define JPEG_ROM_EPOST      -5
#define JPEG_ROM_ETIMEOUT   -6
#define JPEG_ROM_EFAIL      -7
#define JPEG_ROM_EALIGN     -8

#ifdef FEATURE_ROM_JPEG_ENCODER

/* Encode a packed 12bpp YUV image.
 *
 * yuv       input buffer, w*h*3/2 bytes, 32-byte aligned
 * w/h       image dimensions; w must be a multiple of 4
 * jpg       output buffer, 32-byte aligned, must not overlap yuv
 * max_bytes output buffer size
 * out_size  receives the encoded byte count
 *
 * Returns JPEG_ROM_OK or a negative error.  A timeout is not safe to retry
 * until reboot: the queued job may still be using the buffers.
 */
int jpeg_rom_encode_yuv(const uint8_t *yuv, int w, int h,
                        uint8_t *jpg, uint32_t max_bytes,
                        uint32_t *out_size);

/* Convert an RGB24 buffer to packed 12bpp YUV in place.  The input must be
 * at least w*h*3 bytes; the first w*h*3/2 bytes become YUV and the rest is
 * left untouched.  w must be a multiple of 4 and the pointer must be
 * 2-byte aligned. */
int jpeg_rom_rgb_to_yuv_inplace(uint8_t *rgb, int w, int h);

/* Convert RGB24 in place and encode into the free tail of the same
 * allocation.  The RGB width is padded to a multiple of 4 if needed; out_w
 * receives the encoded width.  The pointer must be 32-byte aligned.
 *
 * max_bytes may be 0 to use the whole tail.  On success the RGB image has
 * been destroyed.
 */
int jpeg_rom_encode_rgb_inplace(uint8_t *rgb, int w, int h,
                                uint32_t alloc_bytes, uint32_t max_bytes,
                                int *out_w, uint8_t **jpg_out,
                                uint32_t *out_size);

/* Optional diagnostics for jpeg_rom_write_rgb_file().  Either may be NULL;
 * modules pass their own log/warning functions to keep their menu prefixes. */
typedef void (*jpeg_rom_logf_t)(const char *fmt, ...);
typedef void (*jpeg_rom_warn_t)(const char *msg);

/* Encode an RGB24 image and write a complete JPEG file.
 *
 * Handles the EUNSAFE retry window (the encoder may still be flushing the
 * previous job) and the EALIGN scratch copy for buffers that are not
 * 32-byte aligned.  On success the RGB buffer has been consumed like
 * jpeg_rom_encode_rgb_inplace().  Returns 1 on success, 0 on failure.
 */
int jpeg_rom_write_rgb_file(const char *path, uint8_t *rgb, int w, int h,
                            uint32_t alloc_bytes,
                            jpeg_rom_logf_t logf, jpeg_rom_warn_t warn);

#endif /* FEATURE_ROM_JPEG_ENCODER */

#endif
