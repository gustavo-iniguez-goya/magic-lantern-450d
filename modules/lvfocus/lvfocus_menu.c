/*
 * lvfocus_menu - configuration and menu for the lvfocus module.
 */

#undef MODULE
#include "lvfocus.h"
#define MODULE

CONFIG_INT("lvfocus.enabled", lvfocus_enabled, 0);
CONFIG_INT("lvfocus.thr",     lvfocus_thr,     5);
CONFIG_INT("lvfocus.sharp",   lvfocus_sharp,   30);
CONFIG_INT("lvfocus.color",   lvfocus_color,   0);
CONFIG_INT("lvfocus.rate",    lvfocus_rate,    1);
CONFIG_INT("lvfocus.decode",  lvfocus_mode,    0);
CONFIG_INT("lvfocus.roi",     lvfocus_roi,     0);
CONFIG_INT("lvfocus.status",  lvfocus_show_status, 1);
CONFIG_INT("lvfocus.beep",    lvfocus_beep,    0);

char lvfocus_status[64] = "idle";

static MENU_UPDATE_FUNC(lvfocus_status_display)
{
    MENU_SET_VALUE("%s", lvfocus_status);
}

static struct menu_entry lvfocus_menu[] = {
    {
        .name = "LV Focus Peaking",
        .select = menu_open_submenu,
        .help = "Focus peaking from the LiveView JPEG.",
        .submenu_width = 650,
        .children = (struct menu_entry[]) {
            {
                .name = "Enable",
                .priv = &lvfocus_enabled,
                .max = 1,
                .help = "Draw focus peaking in LiveView.",
            },
            {
                .name = "Status",
                .update = lvfocus_status_display,
                .help = "Decoded size, edges, focus score or last error.",
            },
            {
                .name = "Sensitivity",
                .priv = &lvfocus_thr,
                .min = 1,
                .max = 60,
                .help = "Percent of pixels highlighted (higher = more).",
            },
            {
                .name = "Sharpness",
                .priv = &lvfocus_sharp,
                .min = 0,
                .max = 100,
                .help = "Reject blurred edges: higher shows only sharper edges.",
            },
            {
                .name = "Color",
                .priv = &lvfocus_color,
                .max = 5,
                .choices = (const char *[]) {
                    "Red", "Green", "Blue", "Cyan", "Magenta", "Yellow"
                },
                .help = "Peaking colour.",
            },
            {
                .name = "Rate",
                .priv = &lvfocus_rate,
                .max = 2,
                .choices = (const char *[]) {
                    "100 ms", "200 ms", "500 ms"
                },
                .help = "JPEG decode interval; the overlay itself repaints every 20 ms.",
            },
            {
                .name = "Decode",
                .priv = &lvfocus_mode,
                .max = 1,
                .choices = (const char *[]) {
                    "Fast (1/8)", "Detail (1/4, slow)"
                },
                .help = "Fast is the production decoder. Detail is a 7-11 s/frame diagnostic and falls back to Fast.",
            },
            {
                .name = "ROI",
                .priv = &lvfocus_roi,
                .max = 1,
                .choices = (const char *[]) {
                    "Full frame", "Centre 50%"
                },
                .help = "Limit peaking to the centre of the frame.",
            },
            {
                .name = "Show status",
                .priv = &lvfocus_show_status,
                .max = 1,
                .help = "Draw the decode status on screen.",
            },
            {
                .name = "Beep on focus",
                .priv = &lvfocus_beep,
                .max = 1,
                .help = "Beep when the focus score reaches its peak.",
            },
            MENU_EOL
        }
    }
};

void lvfocus_menu_init(void)
{
    if (lvfocus_mode < 0 || lvfocus_mode > LVFOCUS_MODE_PICO14)
        lvfocus_mode = LVFOCUS_MODE_PICO18;
    menu_add("Focus", lvfocus_menu, COUNT(lvfocus_menu));
}

MODULE_CONFIGS_START()
    MODULE_CONFIG(lvfocus_enabled)
    MODULE_CONFIG(lvfocus_thr)
    MODULE_CONFIG(lvfocus_sharp)
    MODULE_CONFIG(lvfocus_color)
    MODULE_CONFIG(lvfocus_rate)
    MODULE_CONFIG(lvfocus_mode)
    MODULE_CONFIG(lvfocus_roi)
    MODULE_CONFIG(lvfocus_show_status)
    MODULE_CONFIG(lvfocus_beep)
MODULE_CONFIGS_END()
