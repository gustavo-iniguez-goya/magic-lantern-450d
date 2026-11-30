/* File Manager entry for mjplay. */

#include <bmp.h>

#include "mjplay.h"
#include "../file_man/file_man.h"

FILETYPE_HANDLER(mjplay_file_handler)
{
    switch (cmd)
    {
        case FILEMAN_CMD_VIEW_OUTSIDE_MENU:
            mjplay_start_path(filename);
            return 1;

        default:
            return 0;
    }
}

void mjplay_fileman_register(void)
{
    fileman_register_type("AVI", "MJPEG video", mjplay_file_handler);
}
