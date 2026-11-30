/*
 * pano_menus - Shoot -> Panorama menu.
 */

#include "pano.h"

/* ------------------------------------------------------------------------- */

static MENU_UPDATE_FUNC(pano_overlap_display)
{
    MENU_SET_VALUE("%d%%", pano_overlap_percent());
}

static MENU_UPDATE_FUNC(pano_direction_display)
{
    MENU_SET_VALUE("%s", pano_direction == PANO_DIR_RL ? "R to L" : "L to R");
}

static MENU_UPDATE_FUNC(pano_ghost_display)
{
    MENU_SET_VALUE("%s", pano_ghost ? "Edges" : "Off");
}

static MENU_UPDATE_FUNC(pano_fill_display)
{
    static const char* names[PANO_FILL_COUNT] = { "OFF", "Faint", "Normal" };

    int fill = pano_fill;
    if (fill < 0 || fill >= PANO_FILL_COUNT)
        fill = PANO_FILL_OFF;

    MENU_SET_VALUE("%s", names[fill]);
}

static MENU_UPDATE_FUNC(pano_hw_display)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    MENU_SET_VALUE(pano_hw_jpeg ? "ON" : "OFF");
#else
    MENU_SET_ENABLED(0);
    MENU_SET_VALUE("Not built");
#endif
}

static MENU_SELECT_FUNC(pano_reset_select)
{
    pano_request_reset();
}

static MENU_UPDATE_FUNC(pano_status_display)
{
    MENU_SET_VALUE("%s", pano_status);

    if (pano_warn_level > 0)
        MENU_SET_WARNING(pano_warn_level, "%s", pano_warning);
    else if (pano_enabled && (pano_ghost || pano_fill) && !lv)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "LiveView is required for the ghost.");
    else if (pano_enabled && (pano_ghost || pano_fill) &&
             is_intervalometer_running())
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Intervalometer is running; ghost hidden.");
    else if (pano_enabled && shooting_mode != SHOOTMODE_M)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "Use M mode and fixed WB for a panorama.");
}

//        " The ghost is the previous "
//        "frame's edges; stitching is done on a PC with Hugin/ICE.",
static struct menu_entry pano_menu[] = {
    {
        .name = "Panorama",
        .select = menu_open_submenu,
        .help = "Guided panorama capture.",
	.help2 = "Use M mode, manual focus, fixed WB, tripod and the same focal length.",
        .children = (struct menu_entry[]) {
            {
                .name = "Enable",
                .priv = &pano_enabled,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "OFF by default.",
		.help2 = "If ON,new stills advance the ghost and is added to the sidecar."
            },
            {
                .name = "Status",
                .update = pano_status_display,
                .help = "Idle / armed / waiting / shot N. Warnings appear here.",
            },
            {
                .name = "HW JPEG",
                .priv = &pano_hw_jpeg,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .update = pano_hw_display,
                .help = "Use the ROM decoder for a higher-resolution JPEG ghost.",
                .help2 = "Native build only; JPEG stills only, not CR2.\n"
                         "May conflict with LiveView; test before relying on it.",
            },
            {
                .name = "Reset",
                .select = pano_reset_select,
                .help = "Clear the current ghost and frame counter, then "
                        "re-baseline against the newest file on the card.",
            },
            {
                .name = "Overlap",
                .priv = &pano_overlap,
                .max = PANO_OVERLAP_COUNT - 1,
                .update = pano_overlap_display,
                .help = "Horizontal overlap kept between consecutive frames. ",
		.help2 = "33% is a safe default for external stitching.",
            },
            {
                .name = "Direction",
                .priv = &pano_direction,
                .max = 1,
                .choices = CHOICES("L to R", "R to L"),
                .update = pano_direction_display,
                .help = "Pan direction.",
		.help2 = "L->R places the ghost on the left side;R->L on the right.",
            },
            {
                .name = "Detail",
                .priv = &pano_detail,
                .max = PANO_DETAIL_COUNT - 1,
                .choices = CHOICES("Sparse", "Normal", "Dense"),
                .help = "Edge density for the next accepted still.",
		.help2 = "Sparse is cleaner in outdoor scenes;Dense keeps low-contrast edges.",
            },
            {
                .name = "Style",
                .priv = &pano_style,
                .max = PANO_STYLE_COUNT - 1,
                .choices = CHOICES("Thin", "Blocks"),
                .help = "Thin draws a narrow 2x2 traced edge.",
		.help2 = "Blocks draws the full scaled thumbnail pixel.",
            },
            {
                .name = "Fill",
                .priv = &pano_fill,
                .max = PANO_FILL_COUNT - 1,
                .choices = CHOICES("OFF", "Faint", "Normal"),
                .update = pano_fill_display,
                .help = "Stipple the previous frame under the edges.",
                .help2 = "No alpha in the BMP: this is a luma dither. Faint is "
                         "subtle; turn OFF if LiveView flickers.",
            },
            {
                .name = "Ghost",
                .priv = &pano_ghost,
                .max = 1,
                .choices = CHOICES("OFF", "Edges"),
                .update = pano_ghost_display,
                .help = "Draw the previous frame's edge mask in LiveView.",
                .help2 = "Edges are sparse and do not blink like filled boxes.",
            },
            {
                .name = "Log",
                .priv = &pano_log,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Append diagnostics to PANO.LOG in card root.",
            },
            MENU_EOL,
        },
    },
};

void pano_menu_add(void)
{
    menu_add("Shoot", pano_menu, COUNT(pano_menu));
}
