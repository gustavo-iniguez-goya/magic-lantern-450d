/* Shoot -> Sharp Stack menu. */

#include "sharpstk.h"

static MENU_UPDATE_FUNC(sharpstk_hw_display)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    MENU_SET_VALUE(sharpstk_hw_jpeg ? "ON" : "OFF");
#else
    MENU_SET_ENABLED(0);
    MENU_SET_VALUE("Not built");
#endif
}

static MENU_UPDATE_FUNC(sharpstk_hw_scale_display)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    if (sharpstk_hw_scale == 1)
        MENU_SET_VALUE("Full");
    else if (sharpstk_hw_scale == 2)
        MENU_SET_VALUE("1/2");
    else
        MENU_SET_VALUE("Auto");
#else
    MENU_SET_ENABLED(0);
    MENU_SET_VALUE("Not built");
#endif
}

static MENU_SELECT_FUNC(sharpstk_run_select)
{
    sharpstk_request_run();
}

static MENU_UPDATE_FUNC(sharpstk_mode_display)
{
    MENU_SET_VALUE(sharpstk_mode == SHARPSTK_MODE_BEST
                   ? "Best frame" : "Stack");
}

static MENU_UPDATE_FUNC(sharpstk_best_action_display)
{
    static const char* names[] = { "Copy", "Report", "Copy+report" };
    int a = sharpstk_best_action;
    if (a < 0 || a > SHARPSTK_BEST_BOTH)
        a = SHARPSTK_BEST_BOTH;
    MENU_SET_VALUE("%s", names[a]);
    if (sharpstk_mode != SHARPSTK_MODE_BEST)
        MENU_SET_ENABLED(0);
}

static MENU_SELECT_FUNC(sharpstk_dir_select)
{
    int n = sharpstk_dir_count();
    if (n <= 0)
        return;

    int idx = sharpstk_dir_index;
    if (idx < 0 || idx >= n)
        idx = 0;

    if (delta < 0)
        idx = (idx == 0) ? n - 1 : idx - 1;
    else
    {
        idx++;
        if (idx >= n)
            idx = 0;
    }

    sharpstk_dir_index = idx;
}

static MENU_UPDATE_FUNC(sharpstk_dir_display)
{
    int n = sharpstk_dir_count();
    if (n <= 0)
    {
        MENU_SET_VALUE("All DCIM (rescan)");
        MENU_SET_HELP("B:/DCIM");
        return;
    }

    int idx = sharpstk_dir_index;
    if (idx < 0 || idx >= n)
        idx = 0;

    MENU_SET_VALUE("%s", sharpstk_dir_name(idx));
    MENU_SET_HELP("%s", sharpstk_dir_path(idx));
}

static MENU_SELECT_FUNC(sharpstk_rescan_dirs_select)
{
    sharpstk_request_dirs();
}

static MENU_UPDATE_FUNC(sharpstk_sharpen_amount_display)
{
    if (!sharpstk_sharpen)
        MENU_SET_ENABLED(0);
}

static MENU_SELECT_FUNC(sharpstk_preset_select)
{
    int p = sharpstk_target_preset;
    if (p < 0 || p >= SHARPSTK_PRESET_COUNT)
        p = SHARPSTK_PRESET_MOON;

    if (delta < 0)
        p = (p == 0) ? SHARPSTK_PRESET_COUNT - 1 : p - 1;
    else
    {
        p++;
        if (p >= SHARPSTK_PRESET_COUNT)
            p = 0;
    }

    sharpstk_apply_target_preset(p);
}

static MENU_UPDATE_FUNC(sharpstk_preset_display)
{
    MENU_SET_VALUE("%s", sharpstk_preset_name(sharpstk_target_preset));
}

static MENU_UPDATE_FUNC(sharpstk_polarity_display)
{
    MENU_SET_VALUE(sharpstk_target_polarity == SHARPSTK_POL_DARK
                   ? "Dark" : "Bright");
}

static MENU_UPDATE_FUNC(sharpstk_threshold_display)
{
    if (sharpstk_threshold <= 0)
        MENU_SET_VALUE("Auto");
    else
        MENU_SET_VALUE("%d%%", sharpstk_threshold);
}

static MENU_UPDATE_FUNC(sharpstk_align_display)
{
    static const char* names[] = { "Auto", "Centroid", "Correlation", "Off" };
    int a = sharpstk_align;
    if (a < 0 || a > SHARPSTK_ALIGN_OFF)
        a = 0;
    MENU_SET_VALUE("%s", names[a]);
}

static MENU_UPDATE_FUNC(sharpstk_crop_display)
{
    MENU_SET_VALUE(sharpstk_crop_mode == SHARPSTK_CROP_CENTER
                   ? "Center" : "Auto");
}

static MENU_UPDATE_FUNC(sharpstk_stack_display)
{
    MENU_SET_VALUE(sharpstk_stack_mode == SHARPSTK_STACK_AVERAGE
                   ? "Average" : "Weighted");
}

static MENU_UPDATE_FUNC(sharpstk_sharpen_display)
{
    MENU_SET_VALUE(sharpstk_sharpen ? "ON" : "OFF");
}

static MENU_UPDATE_FUNC(sharpstk_status_display)
{
    if (sharpstk_busy)
    {
        if (sharpstk_phase == SHARPSTK_PHASE_WAIT_SAVE)
            MENU_SET_VALUE("finished; close menu to save");
        else if (sharpstk_phase == SHARPSTK_PHASE_SAVE)
            MENU_SET_VALUE("saving...");
        else if (sharpstk_phase == SHARPSTK_PHASE_SCAN)
            MENU_SET_VALUE("scanning...");
        else if (sharpstk_phase == SHARPSTK_PHASE_SCORE)
            MENU_SET_VALUE("scoring %d/%d",
                           sharpstk_progress_current,
                           sharpstk_progress_total);
        else if (sharpstk_progress_total > 0)
            MENU_SET_VALUE("blending %d/%d",
                           sharpstk_progress_current,
                           sharpstk_progress_total);
        else
            MENU_SET_VALUE("%s", sharpstk_status);
    }
    else if (sharpstk_dir_scan_request)
    {
        MENU_SET_VALUE("dirs queued: close menu");
    }
    else if (sharpstk_request)
    {
        MENU_SET_VALUE("queued: close menu");
    }
    else if (sharpstk_auto_armed)
    {
        MENU_SET_VALUE("auto: waiting for stop");
    }
    else if (sharpstk_state == SHARPSTK_STATE_IDLE)
    {
        if (sharpstk_mode == SHARPSTK_MODE_BEST)
        {
            MENU_SET_VALUE(sharpstk_auto ? "auto ready: best, %d frames"
                                         : "ready: best, %d frames",
                           sharpstk_frames);
        }
        else
        {
            int keep = sharpstk_keep;
            if (keep > sharpstk_frames)
                keep = sharpstk_frames;

            MENU_SET_VALUE(sharpstk_auto ? "auto ready: %s, %d/%d, %s"
                                         : "ready: %s, %d/%d, %s",
                           sharpstk_crop_mode == SHARPSTK_CROP_CENTER
                           ? "center" : "auto",
                           keep, sharpstk_frames,
                           sharpstk_stack_mode == SHARPSTK_STACK_AVERAGE
                           ? "avg" : "weighted");
        }
    }
    else
    {
        MENU_SET_VALUE("%s", sharpstk_status);
    }

    /* Warnings must only be set from this non-editable row. */
    if (sharpstk_target_preset == SHARPSTK_PRESET_SUN)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
                         "SUN preset: use a solar filter!");
    else if (sharpstk_warn_level > 0)
        MENU_SET_WARNING(sharpstk_warn_level, "%s", sharpstk_warning);
    else if (sharpstk_state == SHARPSTK_STATE_ERROR)
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Last run failed.");
    else if (sharpstk_state == SHARPSTK_STATE_RUNNING && !sharpstk_busy)
        MENU_SET_WARNING(MENU_WARN_INFO, "Worker stopped unexpectedly.");
    else if (sharpstk_dir_count() <= 0)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Dir list empty; using All DCIM. Rescan dirs.");
    else if (sharpstk_dir_index < 0 ||
             sharpstk_dir_index >= sharpstk_dir_count())
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Dir index out of range; Rescan dirs.");
    else if (sharpstk_mode == SHARPSTK_MODE_BEST)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Best: copies sharpest JPEG; crop/stack ignored.");
    else if (sharpstk_keep > sharpstk_frames)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Keep is capped at Frames.");
    else if (sharpstk_sharpen && sharpstk_sharpen_amount <= 0)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Sharpen amount is 0.");
    else if (sharpstk_crop_mode == SHARPSTK_CROP_CENTER)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Center crop: target detection ignored.");
    else if (sharpstk_stack_mode == SHARPSTK_STACK_WEIGHTED)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Weighted by thumbnail sharpness.");
    else
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Auto: target bbox + margin; cap %d px.",
                         SHARPSTK_MAX_CROP);
}

static MENU_UPDATE_FUNC(sharpstk_output_display)
{
#ifdef FEATURE_ROM_JPEG_ENCODER
    if (sharpstk_output == SHARPSTK_OUTPUT_BMP)
        MENU_SET_VALUE("BMP");
    else if (sharpstk_output == SHARPSTK_OUTPUT_BOTH)
        MENU_SET_VALUE("BMP+JPEG");
    else
        MENU_SET_VALUE("JPEG");
#else
    MENU_SET_VALUE("BMP");
#endif
}

static struct menu_entry sharpstk_menu[] = {
    {
        .name = "Sharp Stack",
        .select = menu_open_submenu,
        .help = "Lucky imaging / sharp stack of recent JPEGs.",
        .help2 = "Target auto-crop, sharpness pick, align, stack; BMP/JPEG.",
        .children = (struct menu_entry[]) {
            {
                .name = "Status",
                .update = sharpstk_status_display,
                .help = "Ready, queued, scoring, blending, saving.",
                .help2 = "Warnings appear here; close menu to save.",
            },
            {
                .name = "Run last N",
                .select = sharpstk_run_select,
                .help = "Take the shots first. Processes existing JPEGs.",
                .help2 = "Close menu to start; stop the intervalometer.",
            },
	    {
                .name = "Frames",
                .priv = &sharpstk_frames,
                .min = 2,
                .max = SHARPSTK_MAX_FRAMES,
                .unit = UNIT_DEC,
                .help = "Number of recent JPEGs to score (2-50).",
                .help2 = "Only the sharpest Keep frames are decoded.",
            },
            {
                .name = "Mode",
                .priv = &sharpstk_mode,
                .max = 1,
                .choices = CHOICES("Stack", "Best frame"),
                .update = sharpstk_mode_display,
                .help = "Stack all kept frames, or copy the sharpest JPEG.",
                .help2 = "Best keeps the full original; Keep/crop/stack ignored.",
            },
            {
                .name = "Output",
                .priv = &sharpstk_output,
#ifdef FEATURE_ROM_JPEG_ENCODER
                .max = SHARPSTK_OUTPUT_BOTH,
                .choices = CHOICES("BMP", "JPEG", "BMP+JPEG"),
#else
                .max = SHARPSTK_OUTPUT_BMP,
                .choices = CHOICES("BMP"),
#endif
                .update = sharpstk_output_display,
                .help = "BMP is lossless; JPEG uses the ROM encoder.",
#ifdef FEATURE_ROM_JPEG_ENCODER
                .help2 = "JPEG is smaller and camera-viewable.\n"
                         "BMP+JPEG writes both with the same number.\n"
                         "JPEG has no EXIF; settings stay in the TXT sidecar.",
#else
                .help2 = "JPEG output is not available on this port.",
#endif
            },
#ifdef FEATURE_ROM_JPEG_DECODER
            {
                .name = "HW JPEG",
                .priv = &sharpstk_hw_jpeg,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .update = sharpstk_hw_display,
                .help = "Use the ROM decoder for thumbnails and crops.",
                .help2 = "Native build only; whole run uses ROM, no fallback.\n"
                         "Auto scale picks Full when it fits, else 1/2.",
            },
            {
                .name = "HW scale",
                .priv = &sharpstk_hw_scale,
                .max = 2,
                .choices = CHOICES("Auto", "Full", "1/2"),
                .update = sharpstk_hw_scale_display,
                .help = "Decoded size for HW JPEG crops.",
                .help2 = "Auto: Full for S, 1/2 for M/L with the 6 MB cap.\n"
                         "Output is at the decoded size, not upscaled.",
            },
#endif
            {
                .name = "Best action",
                .priv = &sharpstk_best_action,
                .max = 2,
                .choices = CHOICES("Copy", "Report", "Copy+report"),
                .update = sharpstk_best_action_display,
                .help = "Best mode: copy the JPEG, write a report, or both.",
                .help2 = "Copy/report write a BESTxxxx.TXT sidecar.",
            },
            {
                .name = "Dir",
                .select = sharpstk_dir_select,
                .update = sharpstk_dir_display,
                .help = "Directory for the last N stills.",
                .help2 = "Left/right or SET cycles; Rescan dirs updates.",
            },
            {
                .name = "Rescan dirs",
                .select = sharpstk_rescan_dirs_select,
                .help = "Scan B:/DCIM and B:/ for subfolders.",
                .help2 = "Close menu to scan; then choose Dir.",
            },
            {
                .name = "Keep sharpest",
                .priv = &sharpstk_keep,
                .min = 1,
                .max = SHARPSTK_MAX_KEEP,
                .unit = UNIT_DEC,
                .help = "How many top-scoring frames to stack.",
                .help2 = "Start with 5-8 for the Moon; fewer for products.",
            },
            {
                .name = "Target",
                .select = menu_open_submenu,
                .help = "Detection and alignment for the subject.",
                .help2 = "Presets, polarity, threshold, area, margin, align.",
                .children = (struct menu_entry[]) {
                    {
                        .name = "Preset",
                        .select = sharpstk_preset_select,
                        .update = sharpstk_preset_display,
                        .help = "Moon/Sun/Planet/Bright/Product/Manual defaults.",
                        .help2 = "Sun needs a solar filter. Left/right or SET cycles.",
                    },
                    {
                        .name = "Polarity",
                        .priv = &sharpstk_target_polarity,
                        .max = 1,
                        .choices = CHOICES("Bright", "Dark"),
                        .update = sharpstk_polarity_display,
                        .help = "Bright object on dark, or dark on bright.",
                        .help2 = "Used by Auto crop detection.",
                    },
                    {
                        .name = "Threshold",
                        .priv = &sharpstk_threshold,
                        .min = 0,
                        .max = 100,
                        .unit = UNIT_PERCENT,
                        .update = sharpstk_threshold_display,
                        .help = "0 = auto (Otsu); 1-100 = max-relative.",
                        .help2 = "Lower values include dimmer pixels.",
                    },
                    {
                        .name = "Min area",
                        .priv = &sharpstk_min_area,
                        .min = 0,
                        .max = 1000,
                        .unit = UNIT_PERCENT_x10,
                        .help = "Smallest accepted target area.",
                        .help2 = "10 = 1.0%; planets can use 1 = 0.1%.",
                    },
                    {
                        .name = "Max area",
                        .priv = &sharpstk_max_area,
                        .min = 0,
                        .max = 1000,
                        .unit = UNIT_PERCENT_x10,
                        .help = "Largest accepted target area.",
                        .help2 = "Reject a bright sky or huge region.",
                    },
                    {
                        .name = "Margin",
                        .priv = &sharpstk_margin,
                        .min = 0,
                        .max = 100,
                        .unit = UNIT_PERCENT,
                        .help = "Crop expansion around the target bbox.",
                        .help2 = "20% is a good Moon default.",
                    },
                    {
                        .name = "Crop size",
                        .priv = &sharpstk_crop_size,
                        .min = 256,
                        .max = SHARPSTK_MAX_CROP,
                        .unit = UNIT_DEC,
                        .help = "Center-crop size in pixels.",
                        .help2 = "Used when Crop = Center.",
                    },
                    {
                        .name = "Align",
                        .priv = &sharpstk_align,
                        .max = SHARPSTK_ALIGN_OFF,
                        .choices = CHOICES("Auto", "Centroid",
                                           "Correlation", "Off"),
                        .update = sharpstk_align_display,
                        .help = "Auto = correlation, centroid fallback.",
                        .help2 = "Centroid for bright targets; correlation for texture.",
                    },
                    MENU_EOL,
                },
            },
            {
                .name = "Crop area",
                .priv = &sharpstk_crop_mode,
                .max = 1,
                .choices = CHOICES("Auto", "Center"),
                .update = sharpstk_crop_display,
                .help = "Auto detects the target and crops around it.",
                .help2 = "Center uses Crop size around the frame center.",
            },
            {
                .name = "Stack",
                .priv = &sharpstk_stack_mode,
                .max = 1,
                .choices = CHOICES("Weighted", "Average"),
                .update = sharpstk_stack_display,
                .help = "Weighted favors sharper thumbnail scores.",
                .help2 = "Average gives every selected frame equal weight.",
            },
            {
                .name = "Sharpen",
                .priv = &sharpstk_sharpen,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .update = sharpstk_sharpen_display,
                .help = "Apply a 3x3 unsharp mask after stacking.",
                .help2 = "Start OFF; sharpen on the PC if unsure.",
            },
            {
                .name = "Sharpen amount",
                .priv = &sharpstk_sharpen_amount,
                .min = 0,
                .max = 100,
                .unit = UNIT_PERCENT,
                .update = sharpstk_sharpen_amount_display,
                .help = "Unsharp mask strength (0-100).",
                .help2 = "Enabled only when Sharpen is ON.",
            },
            {
                .name = "Auto run",
                .priv = &sharpstk_auto,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Run automatically when the intervalometer stops.",
                .help2 = "Arm before the sequence; uses the current mode.",
            },
            {
                .name = "Log",
                .priv = &sharpstk_log,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Append progress and scores to a log file.",
                .help2 = "B:/SHARPSTK.LOG",
            },
            MENU_EOL,
        },
    },
};

void sharpstk_menu_add(void)
{
    menu_add("Shoot", sharpstk_menu, COUNT(sharpstk_menu));
}
