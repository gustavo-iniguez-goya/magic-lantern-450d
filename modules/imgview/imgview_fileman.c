/* file_man entry for imgview. */

#include <bmp.h>

#include "imgview.h"
#include "../file_man/file_man.h"

#ifdef FEATURE_ROM_JPEG_DECODER

FILETYPE_HANDLER(imgview_file_handler)
{
    switch (cmd)
    {
        case FILEMAN_CMD_VIEW_OUTSIDE_MENU:
            imgview_start_path(filename);
            return 1;

        default:
            return 0;
    }
}

void imgview_fileman_register(void)
{
    fileman_register_type("JPG", "JPEG image", imgview_file_handler);
    fileman_register_type("JPEG", "JPEG image", imgview_file_handler);
    fileman_register_type("CR2", "RAW image", imgview_file_handler);
}

#endif
