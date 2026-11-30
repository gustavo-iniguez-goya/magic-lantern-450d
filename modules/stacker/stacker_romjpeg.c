/* Optional JPEG output for stacker, using the 450D ROM hardware encoder. */

#include "stacker.h"
#include <jpeg-rom.h>

#ifdef FEATURE_ROM_JPEG_ENCODER

static void stacker_jpeg_warn(const char* msg)
{
    stacker_set_warning(MENU_WARN_ADVICE, "%s", msg);
}

int stacker_write_jpeg(const char* path, uint8_t* rgb, int w, int h,
                       uint32_t alloc_bytes)
{
    return jpeg_rom_write_rgb_file(path, rgb, w, h, alloc_bytes,
                                   stacker_logf, stacker_jpeg_warn);
}

#endif /* FEATURE_ROM_JPEG_ENCODER */
