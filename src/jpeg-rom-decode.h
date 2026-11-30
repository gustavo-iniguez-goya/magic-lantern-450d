/**
 * 450D ROM JPEG decoder (IMPD type-1 queue).
 *
 * This is the lean, module-safe extraction of the validated one-shot probe.
 * It has no probe UI, logging or benchmark code.  The caller owns the source
 * buffer for _buffer decodes, and must free the returned image with
 * jpeg_rom_decode_free().  One job at a time; a timeout makes the decoder
 * permanently busy until reboot because the queued job may still use memory.
 *
 * Output is packed 12bpp YUV in the same layout as yuv12.h:
 *
 *     U, Y0, V, Y1, Y2, Y3       (one group per 4 horizontal pixels)
 *     row stride = width * 3 / 2
 *
 * This is the layout consumed by jpeg-rom.h and by stacker's YUV12
 * accumulator.  For RGB, use jpeg_rom_image_to_rgb() (yuv12_row_to_rgb).
 */

#ifndef _jpeg_rom_decode_h_
#define _jpeg_rom_decode_h_

#include <stdint.h>

#define JPEG_ROM_DECODE_OK          0
#define JPEG_ROM_DECODE_EINVAL     -1
#define JPEG_ROM_DECODE_EBUSY      -2
#define JPEG_ROM_DECODE_EUNSAFE    -3
#define JPEG_ROM_DECODE_ENODRIVER  -4
#define JPEG_ROM_DECODE_EPOST      -5
#define JPEG_ROM_DECODE_ETIMEOUT   -6
#define JPEG_ROM_DECODE_EFAIL      -7
#define JPEG_ROM_DECODE_EMEM       -8
#define JPEG_ROM_DECODE_ESIZE      -9
#define JPEG_ROM_DECODE_ESCALE    -10
#define JPEG_ROM_DECODE_ERELEASE  -11
#define JPEG_ROM_DECODE_ESWITCH   -12
#define JPEG_ROM_DECODE_EUNSUPPORTED -13

/* Allow decoding while the ML menu overlay is shown.  No production user
 * currently calls this: pic_view runs in playback mode, where the core still
 * refuses.  Card I/O while a menu is open can block on this port; only use
 * this flag from a worker task that already does FIO with the menu open. */
#define JPEG_ROM_DECODE_ALLOW_MENU  0x0001u

/* Allow decoding while Canon playback is displaying the playback descriptors.
 * The caller must own the screen and leave the descriptors alone until the
 * job returns, so the old frame stays visible.  The engine and Canon playback
 * share the ImagePlayer: a busy driver still returns JPEG_ROM_DECODE_EBUSY.
 * Experimental; imgview uses it behind imgview.decode_in_play. */
#define JPEG_ROM_DECODE_ALLOW_PLAY  0x0002u

/* Backend guard: one decoder backend per boot. */
#define JPEG_BACKEND_NONE 0
#define JPEG_BACKEND_PICO 1
#define JPEG_BACKEND_ROM  2

typedef struct
{
    uint8_t *yuv;       /* packed 12bpp output, 32-byte aligned */
    void    *raw;       /* allocation base for jpeg_rom_decode_free() */
    uint32_t bytes;     /* frame bytes: stride * height */
    int      w;
    int      h;
    int      stride;
    int      scale;
    int      canon;     /* 1 if raw came from Canon AllocateMemory */
} jpeg_rom_image_t;

#ifdef FEATURE_ROM_JPEG_DECODER

/* Decode a JPEG file.  scale: 0 = auto, otherwise 1/2/4/8.
 * max_kb caps the output allocation (0 = default 4096). */
int jpeg_rom_decode_file(const char *path, int scale, int max_kb,
                         jpeg_rom_image_t *out);

/* Extended variants; flags is JPEG_ROM_DECODE_ALLOW_MENU or 0. */
int jpeg_rom_decode_file_ex(const char *path, int scale, int max_kb,
                            unsigned flags, jpeg_rom_image_t *out);

/* Decode a memory buffer.  The caller must keep `data` alive until the
 * function returns; the decoder does not free it. */
int jpeg_rom_decode_buffer(const uint8_t *data, int size, int scale,
                           int max_kb, jpeg_rom_image_t *out);
int jpeg_rom_decode_buffer_ex(const uint8_t *data, int size, int scale,
                              int max_kb, unsigned flags,
                              jpeg_rom_image_t *out);

void jpeg_rom_decode_free(jpeg_rom_image_t *img);

/* Copy the packed image into a yuv12-compatible destination.  The layouts
 * are identical; this is a checked memcpy. */
int jpeg_rom_image_to_yuv12(const jpeg_rom_image_t *img, uint8_t *dst,
                            uint32_t cap);

/* Extract the Y plane into dst (row stride = img->w). */
int jpeg_rom_image_extract_y(const jpeg_rom_image_t *img, uint8_t *dst,
                             uint32_t cap);

/* Convert to RGB24 (row stride = img->w * 3). */
int jpeg_rom_image_to_rgb(const jpeg_rom_image_t *img, uint8_t *dst,
                          uint32_t cap);

/* One decoder backend per boot.  Native decode calls with ROM; picojpeg
 * module paths should call with PICO before decoding.  Returns 0 if this
 * backend is allowed, JPEG_ROM_DECODE_ESWITCH if the other one was used. */
int jpeg_rom_backend_acquire(int backend);
int jpeg_rom_backend_current(void);

/* 1 when no job is active and the last ROM failure did not poison the
 * engine.  A caller may then try a smaller scale, an embedded thumbnail or
 * the software decoder. */
int jpeg_rom_decode_can_retry(void);

/* One-way fallback after a clean ROM failure.  Switches the boot backend to
 * PICO, so every later ROM acquire returns ESWITCH until reboot.  Refused
 * (EBUSY) while a job is active or after an engine timeout/release failure. */
int jpeg_rom_backend_fallback_pico(void);

#endif /* FEATURE_ROM_JPEG_DECODER */

#endif
