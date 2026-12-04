/*
 * pano_menus - Shoot -> Pano.
 */

#include "pano.h"

static MENU_UPDATE_FUNC(pano_overlap_display)
{
    MENU_SET_VALUE("%d%%", pano_overlap_percent());
}

static MENU_UPDATE_FUNC(pano_direction_display)
{
    static const char* names[P2_DIR_COUNT] = {
        "L to R", "R to L", "Up to Down", "Down to Up"
    };

    int v = pano_direction;
    if (v < 0 || v >= P2_DIR_COUNT)
        v = P2_DIR_LR;

    MENU_SET_VALUE("%s", names[v]);
}

static MENU_UPDATE_FUNC(pano_model_display)
{
    MENU_SET_VALUE("%s", pano_model == P2_MODEL_CYLINDRICAL
                        ? "Cylindrical" : "Translation");
}

static MENU_UPDATE_FUNC(pano_seam_display)
{
    MENU_SET_VALUE("%s", pano_seam == P2_SEAM_AUTO ? "Auto" : "Full");
}

static MENU_UPDATE_FUNC(pano_crop_display)
{
    MENU_SET_VALUE("%s", pano_crop == P2_CROP_AUTO ? "Auto" : "OFF");
}

static MENU_UPDATE_FUNC(pano_frames_display)
{
    MENU_SET_VALUE("%d frames", pano_frame_count());
}

static MENU_UPDATE_FUNC(pano_focal_display)
{
    if (pano_focal_mm > 0)
    {
        MENU_SET_VALUE("%d mm (manual)", pano_focal_mm);
        return;
    }

    if (pano_exif_focal_mm > 0)
    {
        MENU_SET_VALUE("Auto (EXIF %d mm)", pano_exif_focal_mm);
        return;
    }

    int lens = (int)lens_info.focal_len;
    if (lens > 0 && lens <= P2_FOCAL_MAX_MM)
        MENU_SET_VALUE("Auto (lens %d mm)", lens);
    else
        MENU_SET_VALUE("Auto (set manually)");
}

static MENU_UPDATE_FUNC(pano_quality_display)
{
    if (pano_quality == P2_QUALITY_HALF)
        MENU_SET_VALUE("1/2 (~3 MP)");
    else if (pano_quality == P2_QUALITY_EIGHTH)
        MENU_SET_VALUE("1/8 (~0.2 MP)");
    else
        MENU_SET_VALUE("1/4 (~0.8 MP)");
}

static MENU_UPDATE_FUNC(pano_output_display)
{
    static const char* names[P2_OUTPUT_COUNT] = { "JPEG", "BMP", "Both" };

    int v = pano_output;
    if (v < 0 || v >= P2_OUTPUT_COUNT)
        v = P2_OUTPUT_JPEG;

    MENU_SET_VALUE("%s", names[v]);
}

static MENU_UPDATE_FUNC(pano_decoder_display)
{
    MENU_SET_VALUE("%s", pano_decoder_name());

    if (!pano_decoder_available() && pano_decoder == P2_DECODER_ROM)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "This build has no ROM decoder; use Pico/Auto.");
}

static MENU_UPDATE_FUNC(pano_align_display)
{
    MENU_SET_VALUE("%s", pano_align ? "Search" : "Overlap only");
}

static MENU_UPDATE_FUNC(pano_plane_display)
{
    MENU_SET_VALUE("%s", pano_plane == P2_PLANE_FOREGROUND
                        ? "Foreground" : "Background");
}

static MENU_UPDATE_FUNC(pano_status_display)
{
    MENU_SET_VALUE("%s", pano_status);

    if (pano_warn_level > 0)
        MENU_SET_WARNING(pano_warn_level, "%s", pano_warning);
    else if (pano_busy)
        MENU_SET_WARNING(MENU_WARN_INFO, "Working; do not open the menu.");
    else if (lv)
        MENU_SET_WARNING(MENU_WARN_INFO, "Exit LiveView before stitching.");
    else if (pano_direction_vertical() &&
             pano_model == P2_MODEL_CYLINDRICAL)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Vertical pan uses the Translation model.");
    else if (pano_model == P2_MODEL_CYLINDRICAL &&
             pano_effective_focal_mm() <= 0)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "Set Focal (mm): no EXIF or lens focal length.");
}

static MENU_SELECT_FUNC(pano_stitch_select)
{
    pano_request_stitch();
}

static struct menu_entry pano_menu[] = {
    {
        .name = "Panorama",
        .select = menu_open_submenu,
        .help = "Quick panorama merge.",
        .help2 = "2-6 newest JPEGs, reduced size; level tripod.",
        .children = (struct menu_entry[]) {
            {
                .name = "Status",
                .update = pano_status_display,
                .help = "Idle / queued / decoding / aligning / saved / error.",
            },
            {
                .name = "Stitch last N",
                .select = pano_stitch_select,
                .help = "Merge the newest JPEGs under B:/DCIM.",
                .help2 = "Close the menu, leave LiveView; runs in photo mode.",
            },
            {
                .name = "Frames",
                .priv = &pano_frames,
                .max = P2_MAX_FRAMES - P2_MIN_FRAMES,
                .choices = CHOICES("2", "3", "4", "5", "6"),
                .update = pano_frames_display,
                .help = "Number of newest JPEGs to merge.",
                .help2 = "2-6 frames; 1/2 for 2-4, 5-6 use 1/4.",
            },
            {
                .name = "Overlap",
                .priv = &pano_overlap,
                .max = P2_OVERLAP_COUNT - 1,
                .update = pano_overlap_display,
                .help = "Expected overlap between consecutive frames.",
                .help2 = "Estimate hint; 4 frames probe when 1/2 is tight.",
            },
            {
                .name = "Direction",
                .priv = &pano_direction,
                .max = P2_DIR_COUNT - 1,
                .choices = CHOICES("L to R", "R to L",
                                   "Up to Down", "Down to Up"),
                .update = pano_direction_display,
                .help = "Pan direction between the shots.",
                .help2 = "Older frame left/right/top/bottom of the pan.",
            },
            {
                .name = "Model",
                .priv = &pano_model,
                .max = P2_MODEL_COUNT - 1,
                .choices = CHOICES("Translation", "Cylindrical"),
                .update = pano_model_display,
                .help = "Translation is the original shift-and-feather merge.",
                .help2 = "Horizontal only; needs focal and a level tripod.",
            },
            {
                .name = "Seam",
                .priv = &pano_seam,
                .max = P2_SEAM_COUNT - 1,
                .choices = CHOICES("Full", "Auto"),
                .update = pano_seam_display,
                .help = "Feather the whole overlap or choose a narrow seam.",
                .help2 = "Auto finds the lowest-mismatch column/row; Full blends.",
            },
            {
                .name = "Crop",
                .priv = &pano_crop,
                .max = P2_CROP_COUNT - 1,
                .choices = CHOICES("OFF", "Auto"),
                .update = pano_crop_display,
                .help = "Crop uncovered edges.",
                .help2 = "Auto trims uncovered edges; Off keeps them.",
            },
            {
                .name = "Focal",
                .priv = &pano_focal_mm,
                .max = P2_FOCAL_MAX_MM,
                .update = pano_focal_display,
                .help = "Focal length used by the cylindrical projection.",
                .help2 = "0 = Auto (EXIF, then lens). Set to override.",
            },
            {
                .name = "Quality",
                .priv = &pano_quality,
                .max = P2_QUALITY_COUNT - 1,
                .update = pano_quality_display,
                .help = "Output scale: 1/4, 1/8 or 1/2.",
                .help2 = "1/2 for 2-4 frames; 5-6 use 1/4.",
            },
            {
                .name = "Align",
                .priv = &pano_align,
                .max = 1,
                .choices = CHOICES("Overlap only", "Search"),
                .update = pano_align_display,
                .help = "Search the image for the real shift/angle.",
                .help2 = "Overlap uses this value; Search measures the image.",
            },
            {
                .name = "Align plane",
                .priv = &pano_plane,
                .max = P2_PLANE_COUNT - 1,
                .choices = CHOICES("Background", "Foreground"),
                .update = pano_plane_display,
                .help = "Depth kept sharp when the camera moved, not rotated.",
                .help2 = "Translation only: far scene behind near objects.",
            },
            {
                .name = "Decoder",
                .priv = &pano_decoder,
                .max = P2_DECODER_COUNT - 1,
                .choices = CHOICES("Auto", "Pico", "ROM"),
                .update = pano_decoder_display,
                .help = "JPEG decoder for the source frames.",
                .help2 = "Auto: ROM if free; Pico if already claimed.",
            },
            {
                .name = "Output",
                .priv = &pano_output,
                .max = P2_OUTPUT_COUNT - 1,
                .update = pano_output_display,
                .help = "Output format for the merged image.",
                .help2 = "JPEG uses the ROM encoder; BMP is a fallback.",
            },
            {
                .name = "Log",
                .priv = &pano_log,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Append diagnostics to B:/ML/LOGS/PANO.LOG.",
            },
            MENU_EOL,
        },
    },
};

void pano_menu_add(void)
{
    menu_add("Shoot", pano_menu, COUNT(pano_menu));
}
