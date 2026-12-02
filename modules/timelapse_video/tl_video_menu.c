/* Shoot -> Intervalometer -> Timelapse video menu. */

#include "tl_video.h"

/* Dynamic pickbox for the scanned DCIM folders.  tl_folder_display() fills
 * the pointers and updates entry->max; the menu code only reads them. */
static const char* tl_folder_choices[TL_MAX_DCIM_FOLDERS] = { "no folders" };

static MENU_UPDATE_FUNC(tl_fps_display)
{
    MENU_SET_VALUE("%d fps", tl_video_get_fps());
}

static MENU_UPDATE_FUNC(tl_output_display)
{
    char path[TL_MAX_PATH];
    const char* drive = tl_drive_letter();

    switch (tl_video_output_dir)
    {
        case TL_OUT_IDX_DCIM:
            snprintf(path, sizeof(path), "%s:/%s", drive, TL_OUT_DIR_DCIM);
            MENU_SET_VALUE("%s", path);
            break;
        case TL_OUT_IDX_VIDEO:
            snprintf(path, sizeof(path), "%s:/%s", drive, TL_OUT_DIR_VIDEO);
            MENU_SET_VALUE("%s", path);
            break;
        case TL_OUT_IDX_MLVIDEO:
            snprintf(path, sizeof(path), "%s:/%s", drive, TL_OUT_DIR_MLVIDEO);
            MENU_SET_VALUE("%s", path);
            break;
        case TL_OUT_IDX_TIMELAPSES:
            snprintf(path, sizeof(path), "%s:/%s", drive, TL_OUT_DIR_TIMELAPSES);
            MENU_SET_VALUE("%s", path);
            break;
        default:
            MENU_SET_VALUE("same as stills");
            break;
    }
}

static MENU_UPDATE_FUNC(tl_split_display)
{
    if (tl_video_split_mb <= 0)
        MENU_SET_VALUE("no split");
    else if (tl_video_split_mb > TL_SAFE_LIMIT_MB)
        MENU_SET_VALUE("%d MB (capped)", TL_SAFE_LIMIT_MB);
    else
        MENU_SET_VALUE("%d MB", tl_video_split_mb);
}

static MENU_UPDATE_FUNC(tl_delete_display)
{
    /* Warnings on editable choice entries freeze this 450D menu port.
     * The delete-mode warning lives on the non-editable Status row. */
    switch (tl_video_delete_stills)
    {
        case TL_DELETE_AFTER_PART:  MENU_SET_VALUE("After part"); break;
        case TL_DELETE_CHUNK:       MENU_SET_VALUE("Every 100 MB"); break;
        case TL_DELETE_IMMEDIATE:   MENU_SET_VALUE("Immediately"); break;
        default:                    MENU_SET_VALUE("OFF"); break;
    }
}

static MENU_UPDATE_FUNC(tl_mode_display)
{
    static int last_mode = -1;

    if (tl_video_mode != last_mode)
    {
        last_mode = tl_video_mode;
        TL_TRACE("menu mode=%d", tl_video_mode);
    }

    MENU_SET_VALUE(tl_video_mode == TL_MODE_DIRECT ? "Direct" : "After sequence");
}

static MENU_UPDATE_FUNC(tl_status_display)
{
    if (tl_worker_active)
    {
        if (gui_menu_shown())
            MENU_SET_VALUE("paused (menu)");
        else if (tl_progress_total > 0)
            MENU_SET_VALUE("%d/%d", tl_progress_current, tl_progress_total);
        else
            MENU_SET_VALUE("%d frames", tl_progress_current);
    }
    else
    {
        MENU_SET_VALUE("%s", tl_status);
    }

    /* Keep warnings on this non-editable row.  Editable choice entries only
     * display their value, which avoids surprising menu redraws on this
     * port.  Use ADVICE rather than NOT_WORKING: graying entries out was
     * implicated in the 450D menu freeze after a sequence. */
    if (tl_state == TL_STATE_ERROR)
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Last conversion failed.");
    else if (tl_output_fallback)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "Output folder unavailable; using stills folder.");
    else if (tl_dims_mismatch)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "JPEG size changed during the sequence; "
                         "the AVI may be inconsistent.");
    else if (tl_video_split_mb <= 0)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "No split - output stops at ~1.9 GB.");
    else if (tl_video_split_mb > TL_SAFE_LIMIT_MB)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "Capped at 1900 MB for AVI 1.0.");
    else if (tl_video_delete_stills == TL_DELETE_IMMEDIATE)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "Delete immediately: JPEGs are removed before the AVI is finalized.");
    else if (tl_video_delete_stills != TL_DELETE_OFF)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "Delete stills ON: JPEGs are removed after the AVI data is safely written.");
    else if (tl_cancel && tl_worker_active)
        MENU_SET_WARNING(MENU_WARN_INFO, "Cancelling...");
}

static MENU_SELECT_FUNC(tl_cancel_select)
{
    tl_cancel = 1;
    tl_set_status("cancelling...");
}

static MENU_UPDATE_FUNC(tl_source_display)
{
    MENU_SET_VALUE(tl_video_source == TL_SOURCE_FOLDER
                   ? "Folder" : "Intervalometer");
}

static MENU_UPDATE_FUNC(tl_folders_display)
{
    int enabled = (tl_video_source == TL_SOURCE_FOLDER);
    MENU_SET_ENABLED(enabled);

    if (!enabled)
    {
        MENU_SET_VALUE("Source = Intervalometer");
        MENU_SET_HELP("Set Source = Folder to choose a folder.");
        return;
    }

    int n = tl_folder_count;
    if (n <= 0)
    {
        MENU_SET_VALUE("no folders");
        MENU_SET_HELP("Use Rescan folders, then reopen this submenu.");
        return;
    }

    int i = tl_video_folder_index;
    if (i < 0 || i >= n)
    {
        i = 0;
        tl_video_folder_index = 0;
    }

    MENU_SET_VALUE("%s", tl_folders[i].name);
    MENU_SET_HELP("Folder, Rescan folders and Build video.");
}

static MENU_SELECT_FUNC(tl_folders_select)
{
    if (tl_video_source != TL_SOURCE_FOLDER)
    {
        tl_set_status("Source must be Folder");
        return;
    }

    menu_open_submenu();
}

static MENU_UPDATE_FUNC(tl_folder_display)
{
    int n = tl_folder_count;

    if (n < 0)
        n = 0;
    if (n > TL_MAX_DCIM_FOLDERS)
        n = TL_MAX_DCIM_FOLDERS;

    entry->min = 0;
    entry->choices = tl_folder_choices;
    /* With exactly two folders max - min == 1, which the menu would treat as
     * a boolean and toggle on SET instead of opening the pickbox.  Force the
     * normal edit-mode/pickbox path whenever there is more than one folder. */
    entry->edit_mode = (n > 1) ? EM_MANY_VALUES : EM_FEW_VALUES;

    if (n <= 0)
    {
        tl_video_folder_index = 0;
        tl_folder_choices[0] = "no folders";
        entry->max = 0;
        MENU_SET_VALUE("no folders (rescan)");
        MENU_SET_HELP("Use Rescan folders, then reopen this submenu.");
        return;
    }

    if (tl_video_folder_index < 0 || tl_video_folder_index >= n)
        tl_video_folder_index = 0;

    for (int i = 0; i < n; i++)
        tl_folder_choices[i] = tl_folders[i].name;

    entry->max = n - 1;

    MENU_SET_VALUE("%s", tl_folders[tl_video_folder_index].name);
    MENU_SET_HELP("%s", tl_folders[tl_video_folder_index].path);
}

static MENU_SELECT_FUNC(tl_rescan_folders_select)
{
    tl_request_folder_scan();
}

static MENU_SELECT_FUNC(tl_build_video_select)
{
    if (tl_video_source != TL_SOURCE_FOLDER)
    {
        tl_set_status("Source must be Folder");
        return;
    }

    if (tl_folder_count <= 0)
    {
        tl_set_status("no folders (rescan)");
        return;
    }

    tl_request_folder_convert();
}

static struct menu_entry tl_video_menu[] = {
    {
        .name = "Timelapse video",
        .select = menu_open_submenu,
        .help = "Build an MJPEG AVI from the intervalometer JPEG stills.",
        .children = (struct menu_entry[]) {
            {
                .name = "Auto build",
                .priv = &tl_video_enabled,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "ON: build the AVI when the Intervalometer runs.",
                .help2 = "OFF: no automatic video. Manual Build video still works.",
            },
            {
                .name = "Source",
                .priv = &tl_video_source,
                .max = 1,
                .choices = CHOICES("Intervalometer", "Folder"),
                .update = tl_source_display,
                .help = "Intervalometer: build from the running sequence.",
                .help2 = "Folder: build an existing DCIM folder manually.",
            },
            {
                .name = "Folders",
                .select = tl_folders_select,
                .update = tl_folders_display,
                .submenu_width = 700,
                .help = "Choose a folder, rescan, or build its video.",
                .help2 = "Enabled only when Source = Folder.",
                .children = (struct menu_entry[]) {
                    {
                        .name = "Folder",
                        .priv = &tl_video_folder_index,
                        .min = 0,
                        .max = 0,
                        .choices = tl_folder_choices,
                        .update = tl_folder_display,
                        .help = "DCIM folder containing the JPEGs.",
                        .help2 = "Left/right or SET; Rescan folders refreshes.",
                    },
                    {
                        .name = "Rescan folders",
                        .select = tl_rescan_folders_select,
                        .help = "Scan B:/DCIM for folders with JPEGs.",
                        .help2 = "Close menu to scan, then choose Folder.",
                    },
                    {
                        .name = "Build video",
                        .select = tl_build_video_select,
                        .help = "Build an AVI from every JPEG in the folder.",
                        .help2 = "Starts after the menu closes.",
                    },
                    MENU_EOL,
                },
            },
            {
                .name = "FPS",
                .priv = &tl_video_fps_index,
                .max = 8,
                .choices = CHOICES("24", "25", "30", "15", "12",
                                   "10", "8", "60", "20"),
                .update = tl_fps_display,
                .help = "Playback frame rate written into the AVI header.",
                .help2 = "< 24 give stop-motion looks; 24-30 are standard; 60/20 alternatives.",
            },
            {
                .name = "Mode",
                .priv = &tl_video_mode,
                .max = 1,
                .choices = CHOICES("After sequence", "Direct"),
                .update = tl_mode_display,
                .help = "After sequence waits for the intervalometer to stop. ",
                .help2 = "Direct appends frames while shooting.",
            },
            {
                .name = "Frame size",
                .priv = &tl_video_jpeg_size,
                .max = 3,
                .choices = CHOICES("Native", "L Fine", "M Fine", "S Fine"),
                .help = "JPEG size written before the sequence starts.",
                .help2 = "Native keeps Canon's current size. Applied when the intervalometer starts.",
            },
            {
                .name = "Output dir",
                .priv = &tl_video_output_dir,
                .max = 4,
                .choices = CHOICES("Same as stills", "B:/DCIM",
                                   "B:/DCIM/VIDEO", "B:/ML/VIDEO",
                                   "B:/DCIM/TIMELAPSES"),
                .update = tl_output_display,
                .help = "Where TL_xxxx.AVI is written.",
                .help2 = "TIMELAPSES falls back to B:/TIMELAPSES.",
            },
            {
                .name = "Split size",
                .priv = &tl_video_split_mb,
                .min = 0,
                .max = 4000,
                .unit = UNIT_DEC,
                .update = tl_split_display,
                .help = "Split into TL_xxxx_2.AVI, _3 ... at this size.",
                .help2 = "0 = no split. Values above 1900 MB are capped.",
            },
            {
                .name = "Delete stills",
                .priv = &tl_video_delete_stills,
                .max = 3,
                .choices = CHOICES("OFF", "After part", "Every 100 MB", "Immediately"),
                .update = tl_delete_display,
                .help = "OFF keeps stills. After part deletes when an AVI part is finalized.",
	        .help2 = "The other options save more space but remove recovery sources sooner.",
            },
            {
                .name = "Log",
                .priv = &tl_video_log_enabled,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Write TL_VIDEO.LOG on the card. OFF by default.",
            },
            {
                .name = "Status",
                .update = tl_status_display,
                .help = "Current conversion state and frame count.",
            },
            {
                .name = "Cancel",
                .select = tl_cancel_select,
                .help = "Stop the current conversion.",
	        .help2 = "The AVI is finalized with the frames written so far.",
            },
            MENU_EOL,
        },
    },
};


void tl_video_menu_add(void)
{
    menu_add("Intervalometer", tl_video_menu, COUNT(tl_video_menu));
}
