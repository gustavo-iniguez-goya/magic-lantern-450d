/* Shoot -> Lightning stills menu. */

#include "bolt_det.h"

static MENU_UPDATE_FUNC(bolt_scan_mode_display)
{
    MENU_SET_VALUE(bolt_det_scan_auto ? "Auto + manual" : "Manual only");
}

static MENU_UPDATE_FUNC(bolt_sensitivity_display)
{
    static const char* names[] = { "Low", "Medium", "High", "Faint" };

    if (bolt_det_sensitivity < 0 || bolt_det_sensitivity > 3)
        MENU_SET_VALUE("Medium");
    else
        MENU_SET_VALUE("%s", names[bolt_det_sensitivity]);
}

static MENU_UPDATE_FUNC(bolt_action_display)
{
    switch (bolt_det_action)
    {
        case BOLT_ACTION_MOVE:   MENU_SET_VALUE("Move"); break;
        case BOLT_ACTION_REPORT: MENU_SET_VALUE("Report"); break;
        default:                 MENU_SET_VALUE("Copy"); break;
    }
}

static MENU_UPDATE_FUNC(bolt_dest_display)
{
    const char* drive = bolt_drive_letter();

    switch (bolt_det_dest)
    {
        case 1:  MENU_SET_VALUE("%s:/DCIM/LIGHTNING", drive); break;
        case 2:  MENU_SET_VALUE("%s:/ML/LIGHTNING", drive); break;
        default: MENU_SET_VALUE("%s:/DCIM", drive); break;
    }
}

static const char* bolt_folder_choices[BOLT_MAX_FOLDERS] = { "no folders" };

static MENU_UPDATE_FUNC(bolt_folder_display)
{
    int n = bolt_dcim_dir_count();

    if (n < 0)
        n = 0;
    if (n > BOLT_MAX_FOLDERS)
        n = BOLT_MAX_FOLDERS;

    entry->min = 0;
    entry->choices = bolt_folder_choices;
    entry->edit_mode = (n > 1) ? EM_MANY_VALUES : EM_FEW_VALUES;

    if (n <= 0)
    {
        bolt_det_folder_index = 0;
        bolt_folder_choices[0] = "no folders";
        entry->max = 0;
        MENU_SET_VALUE("no folders");
        MENU_SET_HELP("Close the ML menu to refresh the DCIM folder list.");
        return;
    }

    if (bolt_det_folder_index < 0 || bolt_det_folder_index >= n)
        bolt_det_folder_index = 0;

    for (int i = 0; i < n; i++)
    {
        const char* name = bolt_dcim_dir_name(i);
        bolt_folder_choices[i] = name ? name : "?";
    }

    entry->max = n - 1;

    char path[BOLT_MAX_PATH];
    if (bolt_dcim_dir_path(bolt_det_folder_index, path, sizeof(path)))
        MENU_SET_HELP("%s", path);
    else
        MENU_SET_HELP("Folder used by Scan now.");

    MENU_SET_VALUE("%s", bolt_folder_choices[bolt_det_folder_index]);
}

static MENU_SELECT_FUNC(bolt_scan_now_select)
{
    bolt_request_scan();
}

static MENU_SELECT_FUNC(bolt_refresh_list_select)
{
    bolt_request_folder_refresh();
}

static MENU_UPDATE_FUNC(bolt_hw_display)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    if (bolt_det_source != BOLT_SOURCE_JPEG8)
        MENU_SET_VALUE("n/a (thumb)");
    else
        MENU_SET_VALUE(bolt_det_hw_jpeg ? "ON" : "OFF");
#else
    MENU_SET_ENABLED(0);
    MENU_SET_VALUE("Not built");
#endif
}

static MENU_UPDATE_FUNC(bolt_status_display)
{
    if (bolt_worker_active)
    {
        if (gui_menu_shown())
            MENU_SET_VALUE("paused (menu)");
        else if (bolt_progress_total > 0)
            MENU_SET_VALUE("scanning %d/%d",
                           bolt_progress_current, bolt_progress_total);
        else
            MENU_SET_VALUE("scanning...");
    }
    else
    {
        MENU_SET_VALUE("%s", bolt_status);
    }

    /* Warnings must only be set from this non-editable row.  Setting them on
     * an editable entry froze the 450D menu in the timelapse_video module. */
    if (bolt_warn_level > 0)
        MENU_SET_WARNING(bolt_warn_level, "%s", bolt_warning);
    else if (bolt_state == BOLT_STATE_ERROR)
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Last scan failed.");
    else if (bolt_state == BOLT_STATE_SCANNING && !bolt_worker_active)
        MENU_SET_WARNING(MENU_WARN_INFO, "Scan task stopped unexpectedly.");
    else if (bolt_det_scan_count > BOLT_MAX_QUEUE)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "Scan count is capped at %d frames.", BOLT_MAX_QUEUE);
    else if (bolt_det_confirm && bolt_det_source == BOLT_SOURCE_THUMB)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Confirm uses 1/4-scale luma with Thumbnail source.");
}

static struct menu_entry bolt_det_menu[] = {
    {
        .name = "Lightning stills",
        .select = menu_open_submenu,
        .help = "Find lightning frames in night/LE intervalometer stills.",
        .help2 ="Destination is selectable; default is B:/DCIM.",
        .children = (struct menu_entry[]) {
            {
                .name = "Enabled",
                .priv = &bolt_det_enabled,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "OFF by default.",
		.help2 = "When ON, a sequence is scanned after the intervalometer stops.",
            },
            {
                .name = "Status",
                .update = bolt_status_display,
                .help = "Idle / scanning N/M / found N. Warnings appear here.",
            },
            {
                .name = "Scan",
                .priv = &bolt_det_scan_auto,
                .max = 1,
                .choices = CHOICES("Auto + manual", "Manual only"),
                .update = bolt_scan_mode_display,
                .help = "Auto + manual scans at intervalometer stop.",
	        .help2= "Manual only leaves scanning to 'Scan now'.",
            },
            {
                .name = "DCIM folder",
                .priv = &bolt_det_folder_index,
                .min = 0,
                .max = 0,
                .choices = bolt_folder_choices,
                .update = bolt_folder_display,
                .help = "Folder used by Scan now.",
                .help2 = "List refreshes when the ML menu closes.",
            },
            {
                .name = "Scan now",
                .select = bolt_scan_now_select,
                .help = "Scan the last 'Scan count' stills in the selected folder.",
	       	.help2 = "Refused while the intervalometer runs.",
            },
            {
                .name = "Refresh list",
                .select = bolt_refresh_list_select,
                .help = "Rescan B:/DCIM for folders.",
                .help2 = "Close the ML menu to refresh, then reopen it.",
            },
            {
                .name = "Scan count",
                .priv = &bolt_det_scan_count,
                .min = 1,
                .max = BOLT_SCAN_COUNT_MAX,
                .unit = UNIT_DEC,
                .help = "Number of stills for 'Scan now'.",
		.help2 = "A long sequence is processed in windows of 32 frames.",
            },
            {
                .name = "Source",
                .priv = &bolt_det_source,
                .max = 1,
                .choices = CHOICES("Thumbnail", "JPEG 1/8"),
                .help = "Image used for detection.",
                .help2 = "JPEG 1/8 reads the full file without a full IDCT.",
            },
#ifdef FEATURE_ROM_JPEG_DECODER
            {
                .name = "HW JPEG",
                .priv = &bolt_det_hw_jpeg,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .update = bolt_hw_display,
                .help = "ROM decoder for JPEG 1/8 screening and confirm.",
                .help2 = "Native build only. Thumbnail stays picojpeg.\n"
                         "One decoder per boot; no fallback.",
            },
#endif
            {
                .name = "Confirm",
                .priv = &bolt_det_confirm,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "1/4-scale verify flagged frames.",
                .help2 = "Slower: decodes candidates at 1/4 scale.",
            },
            {
                .name = "Strong skip",
                .priv = &bolt_det_strong_skip,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Accept saturated clusters without confirmation.",
                .help2 = "Faster; may increase false positives.",
            },
            {
                .name = "Sensitivity",
                .priv = &bolt_det_sensitivity,
                .min = 0,
                .max = 3,
                .choices = CHOICES("Low", "Medium", "High", "Faint"),
                .update = bolt_sensitivity_display,
                .help = "Detection threshold: Low=strict, Faint=most sensitive.",
		.help2 = "Faint requires a compact residual cluster.",
            },
            {
                .name = "Action",
                .priv = &bolt_det_action,
                .max = 2,
                .choices = CHOICES("Copy", "Move", "Report"),
                .update = bolt_action_display,
                .help = "Copy keeps the original sequence.",
		.help2 = "Report only lists matches; Move deletes sources after verified copies.",
            },
            {
                .name = "Destination",
                .priv = &bolt_det_dest,
                .max = 2,
                .choices = CHOICES("B:/DCIM", "B:/DCIM/LIGHTNING",
                                   "B:/ML/LIGHTNING"),
                .update = bolt_dest_display,
                .help = "Where flagged stills are written. Default B:/DCIM",
                .help2 = "the other choices keep them in a subfolder.",
            },
            {
                .name = "Save RAW",
                .priv = &bolt_det_save_raw,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Also copy the matching .CR2 when it exists.",
	        .help2 = "RAW-only frames are copied as CR2 in Copy/Move modes.",
            },
            {
                .name = "Log",
                .priv = &bolt_det_log,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Append per-frame metrics and copy results to B:/BOLT_DET.LOG.",
	        .help2 = "OFF by default.",
            },
            MENU_EOL,
        },
    },
};

void bolt_det_menu_add(void)
{
    menu_add("Shoot", bolt_det_menu, COUNT(bolt_det_menu));
}
