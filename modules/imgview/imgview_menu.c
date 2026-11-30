/* Shoot -> Image Viewer menu. */

#include "imgview.h"

static int imgview_scale_index(void)
{
    if (imgview_scale == 2)
        return 1;
    if (imgview_scale == 4)
        return 2;
    if (imgview_scale == 8)
        return 3;
    return 0;
}

static MENU_SELECT_FUNC(imgview_scale_select)
{
    int idx = imgview_scale_index();

    if (delta < 0)
        idx = (idx == 0) ? 3 : idx - 1;
    else
        idx = (idx + 1) & 3;

    imgview_scale = (idx == 0) ? 0 : (1 << idx);
}

static MENU_UPDATE_FUNC(imgview_scale_display)
{
    int idx = imgview_scale_index();
    static const char* names[] = { "Auto", "1/2", "1/4", "1/8" };
    MENU_SET_VALUE("%s", names[idx]);
}

static MENU_SELECT_FUNC(imgview_enter_select)
{
    imgview_request_last();
}

static MENU_SELECT_FUNC(imgview_options_select)
{
    menu_open_submenu();
}

static MENU_UPDATE_FUNC(imgview_status_display)
{
#ifndef FEATURE_ROM_JPEG_DECODER
    MENU_SET_ENABLED(0);
    MENU_SET_VALUE("Not built");
    MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
                     "Build with ML_JPEG_DECODER=rom.");
    return;
#else
    if (imgview_phase == IMGVIEW_PHASE_QUEUED)
        MENU_SET_VALUE("queued");
    else if (imgview_phase == IMGVIEW_PHASE_DECODING)
        MENU_SET_VALUE("%s", imgview_status);
    else if (imgview_phase == IMGVIEW_PHASE_VIEWING)
        MENU_SET_VALUE("%s", imgview_status);
    else
        MENU_SET_VALUE("ready");

    MENU_SET_RINFO("SET enters; Q/WB opens options");

    if (jpeg_rom_backend_current() == JPEG_BACKEND_PICO)
    {
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "picojpeg fallback used; reboot before native decode.");
    }
    else if (imgview_phase == IMGVIEW_PHASE_VIEWING)
    {
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Left/right browse; PLAY exits, WB returns.");
    }
    else if (imgview_decode_in_play)
    {
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Keeps the old image while decoding the next.");
    }
    else
    {
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Decodes in photo mode; presents in playback.");
    }
#endif
}

static MENU_UPDATE_FUNC(imgview_fallback_display)
{
#ifndef FEATURE_ROM_JPEG_DECODER
    MENU_SET_ENABLED(0);
    MENU_SET_VALUE("Not built");
#else
    if (jpeg_rom_backend_current() == JPEG_BACKEND_PICO)
        MENU_SET_VALUE("ON (locked)");
    else
        MENU_SET_VALUE(imgview_fallback ? "ON" : "OFF");
#endif
}

static MENU_UPDATE_FUNC(imgview_log_display)
{
    MENU_SET_VALUE(imgview_log ? "ON" : "OFF");
}

static struct menu_entry imgview_menu[] = {
    {
        .name = "Image Viewer",
        .select = imgview_enter_select,
        .select_Q = imgview_options_select,
        .help = "Fullscreen JPEG/CR2 viewer using the ROM decoder.",
        .help2 = "SET enters the viewer; Q/WB opens options.",
        .children = (struct menu_entry[]) {
            {
                .name = "Status",
                .update = imgview_status_display,
                .help = "Ready, scanning, decoding, viewing.",
                .help2 = "Warnings appear here.",
            },
            {
                .name = "Decode in play",
                .priv = &imgview_decode_in_play,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Keep the old image while the next one decodes.",
                .help2 = "ON by default; falls back to photo-mode decode.",
            },
            {
                .name = "Scale",
                .select = imgview_scale_select,
                .update = imgview_scale_display,
                .help = "Decode scale for the 720x240 output.",
                .help2 = "Auto uses the largest scale that fits Max KB.",
            },
            {
                .name = "Fallback",
                .priv = &imgview_fallback,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .update = imgview_fallback_display,
                .help = "Use picojpeg if the ROM decode cannot start.",
                .help2 = "One-way for this boot; reboot for native modules.",
            },
            {
                .name = "Max KB",
                .priv = &imgview_max_kb,
                .min = IMGVIEW_MIN_KB,
                .max = IMGVIEW_MAX_KB,
                .unit = UNIT_DEC,
                .help = "Output allocation cap for one ROM decode.",
                .help2 = "4096 is enough for S/M/L at Auto scale.",
            },
            {
                .name = "Log",
                .priv = &imgview_log,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .update = imgview_log_display,
                .help = "Write decode and mode-switch details.",
                .help2 = "B:/ML/LOGS/IMGVIEW.LOG",
            },
            MENU_EOL,
        },
    },
};

void imgview_menu_add(void)
{
    menu_add("Shoot", imgview_menu, COUNT(imgview_menu));
}
