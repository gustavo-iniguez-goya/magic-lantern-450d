/**
 * cine - Shoot -> Cinemagraph menu.
 */

#include "cine.h"

static const char* cine_folder_choices[CINE_MAX_FOLDERS] = { "no folders" };
static const char* cine_avi_choices[CINE_MAX_AVI_FILES] = { "no AVIs" };

static MENU_UPDATE_FUNC(cine_source_display)
{
    MENU_SET_VALUE(cine_source == CINE_SOURCE_AVI ? "AVI" : "Folder");
}

static MENU_UPDATE_FUNC(cine_source_summary_display)
{
    if (cine_source == CINE_SOURCE_AVI)
    {
        int n = cine_avi_file_count;
        int i = cine_avi_index;

        if (n > 0 && i >= 0 && i < n)
            MENU_SET_VALUE("AVI: %s", cine_avi_files[i].name);
        else
            MENU_SET_VALUE("AVI: none");
    }
    else
    {
        int n = cine_folder_count;
        int i = cine_folder_index;

        if (n > 0 && i >= 0 && i < n)
            MENU_SET_VALUE("Folder: %s (%d)",
                           cine_folders[i].name, cine_folders[i].count);
        else
            MENU_SET_VALUE("Folder: none");
    }
}

static MENU_UPDATE_FUNC(cine_effects_summary_display)
{
    const char* tween = (cine_tween_count <= 0) ? "OFF" : "ON";
    MENU_SET_VALUE("F%d, Tween %s", cine_feather_pixels(cine_feather_index),
                   tween);
}

static MENU_UPDATE_FUNC(cine_avi_display)
{
    int n = cine_avi_file_count;

    if (n < 0)
        n = 0;
    if (n > CINE_MAX_AVI_FILES)
        n = CINE_MAX_AVI_FILES;

    entry->min = 0;
    entry->choices = cine_avi_choices;
    entry->edit_mode = (n > 1) ? EM_MANY_VALUES : EM_FEW_VALUES;

    if (n <= 0)
    {
        cine_avi_index = 0;
        cine_avi_choices[0] = "no AVIs";
        entry->max = 0;
        MENU_SET_VALUE("no AVIs (rescan)");
        MENU_SET_HELP("Use Source > Rescan, then reopen this menu.");
        return;
    }

    if (cine_avi_index < 0 || cine_avi_index >= n)
        cine_avi_index = 0;

    for (int i = 0; i < n; i++)
        cine_avi_choices[i] = cine_avi_files[i].name;

    entry->max = n - 1;
    MENU_SET_VALUE("%s", cine_avi_files[cine_avi_index].name);
    MENU_SET_HELP("%s (%d KB)", cine_avi_files[cine_avi_index].path,
                  (int)(cine_avi_files[cine_avi_index].size / 1024));
}

static MENU_UPDATE_FUNC(cine_pos_display)
{
    static const char* names[] = { "Top", "Bottom", "Left", "Right",
                                   "Centre" };

    if (cine_pos < CINE_POS_TOP || cine_pos > CINE_POS_CENTRE)
        MENU_SET_VALUE("Bottom");
    else
        MENU_SET_VALUE("%s", names[cine_pos]);
}

static MENU_UPDATE_FUNC(cine_size_display)
{
    static const char* names[] = { CINE_MENU_SIZE_12, CINE_MENU_SIZE_14, CINE_MENU_SIZE_18, CINE_MENU_SIZE_34, CINE_MENU_SIZE_56 };

    if (cine_size < CINE_SIZE_HALF || cine_size > CINE_SIZE_56)
        MENU_SET_VALUE(CINE_MENU_SIZE_12);
    else
        MENU_SET_VALUE("%s", names[cine_size]);
}

static MENU_UPDATE_FUNC(cine_feather_display)
{
    MENU_SET_VALUE("%d px", cine_feather_pixels(cine_feather_index));
}

static MENU_UPDATE_FUNC(cine_frames_display)
{
    int n = cine_frames_value(cine_frames_index);

    if (n <= 0)
        MENU_SET_VALUE("All");
    else
        MENU_SET_VALUE("%d", n);
}

static MENU_UPDATE_FUNC(cine_fps_display)
{
    MENU_SET_VALUE("%d fps", cine_fps_value(cine_fps_index));
}

static MENU_UPDATE_FUNC(cine_tween_display)
{
    if (cine_tween_count <= 0)
        MENU_SET_VALUE("OFF");
    else if (cine_tween_count > 3)
        MENU_SET_VALUE("3");
    else
        MENU_SET_VALUE("%d", cine_tween_count);
}

static MENU_UPDATE_FUNC(cine_start_display)
{
    if (cine_start_frame <= 0)
        MENU_SET_VALUE("auto");
    else
        MENU_SET_VALUE("%d", cine_start_frame);
}

static MENU_UPDATE_FUNC(cine_background_display)
{
    if (cine_background_frame <= 0)
        MENU_SET_VALUE("same as start");
    else
        MENU_SET_VALUE("%d", cine_background_frame);
}

static MENU_UPDATE_FUNC(cine_length_display)
{
    static const char* names[] = { "1 s", "2 s", "3 s", "5 s", "Custom" };
    int n = (int)(sizeof(names) / sizeof(names[0]));

    if (cine_length_index < 0 || cine_length_index >= n)
        MENU_SET_VALUE("1 s");
    else
        MENU_SET_VALUE("%s", names[cine_length_index]);
}

static MENU_UPDATE_FUNC(cine_folder_display)
{
    int n = cine_folder_count;

    if (n < 0)
        n = 0;
    if (n > CINE_MAX_FOLDERS)
        n = CINE_MAX_FOLDERS;

    entry->min = 0;
    entry->choices = cine_folder_choices;
    entry->edit_mode = (n > 1) ? EM_MANY_VALUES : EM_FEW_VALUES;

    if (n <= 0)
    {
        cine_folder_index = 0;
        cine_folder_choices[0] = "no folders";
        entry->max = 0;
        MENU_SET_VALUE("no folders (rescan)");
        MENU_SET_HELP("Use Source > Rescan, then reopen this menu.");
        return;
    }

    if (cine_folder_index < 0 || cine_folder_index >= n)
        cine_folder_index = 0;

    for (int i = 0; i < n; i++)
        cine_folder_choices[i] = cine_folders[i].name;

    entry->max = n - 1;

    MENU_SET_VALUE("%s (%d)", cine_folders[cine_folder_index].name,
                   cine_folders[cine_folder_index].count);
    MENU_SET_HELP("%s", cine_folders[cine_folder_index].path);
}

static MENU_UPDATE_FUNC(cine_status_display)
{
    if (cine_busy)
    {
        if (cine_progress_total > 0)
            MENU_SET_VALUE("%d/%d", cine_progress_current,
                           cine_progress_total);
        else
            MENU_SET_VALUE("busy");
    }
    else if (cine_state == CINE_STATE_DONE)
    {
        MENU_SET_VALUE("done");
    }
    else if (cine_state == CINE_STATE_ERROR)
    {
        MENU_SET_VALUE("error");
    }
    else
    {
        MENU_SET_VALUE("idle");
    }

    /* The full status string is too long for the value column.  The entry
     * already has a static .help, so MENU_SET_HELP lands on the second
     * help line (the .help2 area). */
    MENU_SET_HELP("%s", cine_status);

    /* Warnings only on this non-editable row. */
    if (cine_encoder_stuck)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "Encoder timeout; reboot before retrying.");
    else if (cine_state == CINE_STATE_ERROR)
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Last run failed.");
    else if (cine_source == CINE_SOURCE_AVI && cine_avi_file_count <= 0)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "No AVIs; use Source > Rescan.");
    else if (cine_source == CINE_SOURCE_FOLDER && cine_folder_count <= 0)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "No folders; use Source > Rescan.");
    else if (!cine_busy && cine_state == CINE_STATE_IDLE &&
             cine_frames_value(cine_frames_index) == 0)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "All is capped at 256 frames.");
}

static MENU_UPDATE_FUNC(cine_hw_display)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    MENU_SET_VALUE(cine_hw_jpeg ? "ON" : "OFF");
#else
    MENU_SET_ENABLED(0);
    MENU_SET_VALUE("Not built");
#endif
}

static MENU_UPDATE_FUNC(cine_hw_scale_display)
{
    static const char* names[] = { "Auto", "1", "2", "4", "8" };

#ifdef FEATURE_ROM_JPEG_DECODER
    int s = cine_hw_scale;
    if (s < 0 || s > 4)
        s = 0;
    MENU_SET_VALUE("%s", names[s]);
#else
    MENU_SET_VALUE("Not built");
#endif
}

static MENU_SELECT_FUNC(cine_rescan_select)
{
    cine_start_scan();
}

static MENU_SELECT_FUNC(cine_build_select)
{
    cine_start_work();
}

static MENU_SELECT_FUNC(cine_cancel_select)
{
    cine_cancel = 1;
    cine_set_status("cancelling...");
}

static struct menu_entry cine_menu[] = {
    {
        .name = "Cinemagraph",
        .select = menu_open_submenu,
        .help = "Freeze a still background and loop a moving band.",
        .help2 = "Folder stills or an mj_rec MJPEG AVI.",
        .children = (struct menu_entry[]) {
            {
                .name = "Build video",
                .select = cine_build_select,
                .help = "Build CINE_xxxx.AVI from the selected source.",
                .help2 = "Close the menu to start.",
            },{
                .name = "Status",
                .update = cine_status_display,
                .help = "Idle, queued, frame progress, done or error.",
                .help2 = "Full status text.",
            },
            {
                .name = "Options",
                .select = menu_open_submenu,
                .update = cine_source_summary_display,
                .submenu_width = 700,
                .help = "Choose Folder or AVI and build the video.",
                .help2 = "Folder: S stills. AVI: mj_rec 848x560.",
                .children = (struct menu_entry[]) {
                    {
                        .name = "Type",
                        .priv = &cine_source,
                        .max = 1,
                        .choices = CHOICES("Folder", "AVI"),
                        .update = cine_source_display,
                        .help = "Folder: JPEG stills. AVI: MJPEG movie.",
                        .help2 = "AVI is the smooth 848x560 mj_rec source.",
                    },
                    {
                        .name = "Folder",
                        .priv = &cine_folder_index,
                        .min = 0,
                        .max = 0,
                        .choices = cine_folder_choices,
                        .update = cine_folder_display,
                        .help = "DCIM folder containing the JPEG sequence.",
                        .help2 = "Empty folders show (0).",
                    },
                    {
                        .name = "AVI file",
                        .priv = &cine_avi_index,
                        .min = 0,
                        .max = 0,
                        .choices = cine_avi_choices,
                        .update = cine_avi_display,
                        .help = "MJPEG AVI to use when Type = AVI.",
                        .help2 = "Recursive scan under B:/DCIM.",
                    },
                    {
                        .name = "Start",
                        .priv = &cine_start_frame,
                        .min = 0,
                        .max = 9999,
                        .unit = UNIT_DEC,
                        .update = cine_start_display,
                        .help = "0 = auto; start the output at this frame.",
                        .help2 = "Folder: JPEG file number. AVI: 1-based frame index.",
                    },
                    {
                        .name = "Background",
                        .priv = &cine_background_frame,
                        .min = 0,
                        .max = 9999,
                        .unit = UNIT_DEC,
                        .update = cine_background_display,
                        .help = "0 = same as Start; otherwise freeze this frame.",
                        .help2 = "Folder: JPEG file number. AVI: 1-based frame index.",
                    },
                    {
                        .name = "Rescan",
                        .select = cine_rescan_select,
                        .help = "Scan DCIM folders and AVI files.",
                        .help2 = "Close the menu to scan, then reopen it.",
                    },
                    {
                        .name = "Position",
                        .priv = &cine_pos,
                        .max = CINE_POS_CENTRE,
                        .choices = CHOICES("Top", "Bottom", "Left", "Right",
                                           "Centre"),
                        .update = cine_pos_display,
                        .help = "Which part of the frame moves.",
                        .help2 = "Top/bottom/left/right are full-width or full-height bands.",
                    },
                    {
                        .name = "Size",
                        .priv = &cine_size,
                        .max = CINE_SIZE_56,
                        .choices = CHOICES(CINE_MENU_SIZE_12, CINE_MENU_SIZE_14, CINE_MENU_SIZE_18, CINE_MENU_SIZE_34, CINE_MENU_SIZE_56),
                        .update = cine_size_display,
                        .help = "Size of the moving band.",
                        .help2 = "Centre is a centred rectangle; edges are bands.",
                    },
                    {
                        .name = "Length",
                        .priv = &cine_length_index,
                        .max = 4,
                        .choices = CHOICES("1 s", "2 s", "3 s", "5 s", "Custom"),
                        .update = cine_length_display,
                        .help = "Target loop length.",
                        .help2 = "Custom uses Frames; AVI uses the movie's fps.",
                    },
                    {
                        .name = "Frames",
                        .priv = &cine_frames_index,
                        .max = 5,
                        .choices = CHOICES("16", "24", "32", "48", "64", "All"),
                        .update = cine_frames_display,
                        .help = "Source frames for Length = Custom.",
                        .help2 = "Folder: newest S run. AVI: first N frames.",
                    },
                    {
                        .name = "FPS",
                        .priv = &cine_fps_index,
                        .max = 6,
                        .choices = CHOICES("8", "10", "12", "15", "24", "25", "30"),
                        .update = cine_fps_display,
                        .help = "Playback rate for Folder mode.",
                        .help2 = "AVI mode uses the movie's own frame rate.",
                    },
                    MENU_EOL,
                },
            },
            {
                .name = "Effects",
                .select = menu_open_submenu,
                .update = cine_effects_summary_display,
                .submenu_width = 600,
                .help = "Feather and Tween settings.",
                .help2 = "Tween is a Folder-only experiment.",
                .children = (struct menu_entry[]) {
                    {
                        .name = "Feather",
                        .priv = &cine_feather_index,
                        .max = 3,
                        .choices = CHOICES("0 px", "8 px", "16 px", "32 px"),
                        .update = cine_feather_display,
                        .help = "Blend width at the moving-band edge.",
                        .help2 = "0 is a hard edge; 16 px is a good start.",
                    },
                    {
                        .name = "Tween",
                        .priv = &cine_tween_count,
                        .max = 3,
                        .choices = CHOICES("OFF", "1", "2", "3"),
                        .update = cine_tween_display,
                        .help = "Blend intermediate frames in Folder mode.",
                        .help2 = "Experiment: 1-3 dissolves between stills. AVI ignores it.",
                    },
                    MENU_EOL,
                },
            },
            {
                .name = "Advanced",
                .select = menu_open_submenu,
                .submenu_width = 700,
                .help = "Log and hardware JPEG options.",
                .help2 = "HW JPEG requires a native ROM decoder build.",
                .children = (struct menu_entry[]) {
                    {
                        .name = "Log",
                        .priv = &cine_log_enabled,
                        .max = 1,
                        .choices = CHOICES("OFF", "ON"),
                        .help = "Write progress and errors to CINE.LOG.",
                        .help2 = "OFF by default; ML/LOGS/CINE.LOG.",
                    },
#ifdef FEATURE_ROM_JPEG_DECODER
                    {
                        .name = "HW JPEG",
                        .priv = &cine_hw_jpeg,
                        .max = 1,
                        .choices = CHOICES("OFF", "ON"),
                        .update = cine_hw_display,
                        .help = "Use the 450D ROM JPEG decoder.",
                        .help2 = "One decoder per boot; no picojpeg fallback.",
                    },
                    {
                        .name = "HW scale",
                        .priv = &cine_hw_scale,
                        .min = 0,
                        .max = 4,
                        .choices = CHOICES("Auto", "1", "2", "4", "8"),
                        .update = cine_hw_scale_display,
                        .help = "ROM decoder scale.",
                        .help2 = "Auto usually picks 2 for S stills.",
                    },
#endif
                    MENU_EOL,
                },
            },
            {
                .name = "Cancel",
                .select = cine_cancel_select,
                .help = "Stop the current conversion.",
                .help2 = "The AVI is finalized with the frames written so far.",
            },
            MENU_EOL,
        },
    },
};

void cine_menu_add(void)
{
    menu_add("Shoot", cine_menu, COUNT(cine_menu));
}
