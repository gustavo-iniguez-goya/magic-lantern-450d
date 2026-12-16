/* Shoot -> Stacker menu. */

#include "stacker.h"

static MENU_SELECT_FUNC(stacker_create_select)
{
    stacker_request_run();
}

static MENU_SELECT_FUNC(stacker_live_select)
{
    stacker_live_toggle();
}

static MENU_SELECT_FUNC(stacker_live_finalize_select)
{
    stacker_live_request_finalize();
}

static MENU_UPDATE_FUNC(stacker_live_action_display)
{
    if (stacker_live_worker_alive)
        MENU_SET_VALUE("Stop & save");
    else if (stacker_live_start_request)
        MENU_SET_VALUE("Cancel");
    else if (stacker_live_checkpoint_found)
        MENU_SET_VALUE("Resume");
    else
        MENU_SET_VALUE("Start");
}

static MENU_UPDATE_FUNC(stacker_live_finalize_display)
{
    int can_finalize = stacker_live_checkpoint_found &&
                       !stacker_live_worker_alive &&
                       !stacker_live_start_request;
    MENU_SET_ENABLED(can_finalize);
    MENU_SET_VALUE("Load & save");
}

static MENU_UPDATE_FUNC(stacker_live_status_display)
{
    if (stacker_live_state == STACKER_LIVE_STATE_IDLE &&
        stacker_live_checkpoint_found)
        MENU_SET_VALUE("checkpoint: %d frames",
                       stacker_live_checkpoint_count);
    else
        MENU_SET_VALUE("%s", stacker_live_status);

    /* Warnings are only set from this non-editable row. */
    if (stacker_live_warn_level > 0)
        MENU_SET_WARNING(stacker_live_warn_level, "%s",
                         stacker_live_warning);
    else if (!stacker_live_worker_alive &&
             !stacker_live_start_request &&
             stacker_live_checkpoint_found)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Unfinished checkpoint; Resume or Finalize.");
    else if (!stacker_live_worker_alive &&
             !stacker_live_start_request &&
             !stacker_live_blend_supported(stacker_blend))
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Live: Max/Min/Average/Sum/Screen/Trails.");
    else if (!stacker_live_worker_alive &&
             !stacker_live_start_request &&
             stacker_source != STACKER_SOURCE_FULL)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Live needs Source = Full JPEG.");
    else if (!stacker_live_worker_alive &&
             !stacker_live_start_request &&
             (stacker_blend == STACKER_BLEND_SUM ||
              stacker_blend == STACKER_BLEND_SCREEN))
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Live Sum/Screen saturate; Trails for long runs.");
}

static MENU_UPDATE_FUNC(stacker_source_display)
{
    MENU_SET_VALUE(stacker_source == STACKER_SOURCE_FULL
                   ? "Full JPEG" : "Thumbnail");
}

static MENU_UPDATE_FUNC(stacker_hw_jpeg_display)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    MENU_SET_VALUE(stacker_hw_jpeg ? "ON" : "OFF");
#else
    MENU_SET_ENABLED(0);
    MENU_SET_VALUE("Not built");
#endif
}

static MENU_UPDATE_FUNC(stacker_hw_quality_display)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    static const char* names[] = {
        "Fast (L 1068x712)", "Good (L 2136x1424)",
        "Better (S 2256x1504)", "Custom"
    };

    MENU_SET_ENABLED(stacker_hw_jpeg);
    if (stacker_hw_quality < STACKER_HW_FAST ||
        stacker_hw_quality > STACKER_HW_CUSTOM)
        MENU_SET_VALUE("Fast (L 1068x712)");
    else
        MENU_SET_VALUE("%s", names[stacker_hw_quality]);
#else
    MENU_SET_ENABLED(0);
    MENU_SET_VALUE("Not built");
#endif
}

static MENU_UPDATE_FUNC(stacker_output_display)
{
#ifdef FEATURE_ROM_JPEG_ENCODER
    if (stacker_output == STACKER_OUTPUT_JPEG)
        MENU_SET_VALUE("JPEG");
    else if (stacker_output == STACKER_OUTPUT_BOTH)
        MENU_SET_VALUE("BMP+JPEG");
    else
        MENU_SET_VALUE("BMP");
#else
    MENU_SET_VALUE("BMP");
#endif
}

static MENU_UPDATE_FUNC(stacker_blend_display)
{
    static const char* names[] = { "Max", "Average", "Median", "Focus",
                                   "Zones", "HDR Fuse", "Min", "Sum",
                                   "Screen", "Trails", "Sharpest", "Robust" };

    if (stacker_blend < STACKER_BLEND_MAX || stacker_blend > STACKER_BLEND_LAST)
        MENU_SET_VALUE("Max");
    else
        MENU_SET_VALUE("%s", names[stacker_blend]);
}

static const char* stacker_blend_label(int blend)
{
    switch (blend)
    {
        case STACKER_BLEND_AVERAGE:  return "Average";
        case STACKER_BLEND_MEDIAN:   return "Median";
        case STACKER_BLEND_FOCUS:    return "Focus";
        case STACKER_BLEND_ZONES:    return "Zones";
        case STACKER_BLEND_FUSE:     return "HDR Fuse";
        case STACKER_BLEND_MIN:      return "Min";
        case STACKER_BLEND_SUM:      return "Sum";
        case STACKER_BLEND_SCREEN:   return "Screen";
        case STACKER_BLEND_TRAILS:   return "Trails";
        case STACKER_BLEND_SHARPEST: return "Sharpest";
        case STACKER_BLEND_ROBUST:   return "Robust";
        default:                     return "Max";
    }
}

static const char* stacker_source_label(int source)
{
    return source == STACKER_SOURCE_FULL ? "Full" : "Thumb";
}

static MENU_UPDATE_FUNC(stacker_focus_crop_display)
{
    static const char* names[] = { "Auto", "100%", "75%", "50%" };

    MENU_SET_ENABLED(stacker_blend == STACKER_BLEND_FOCUS);

    if (stacker_focus_crop < STACKER_FOCUS_CROP_AUTO ||
        stacker_focus_crop > STACKER_FOCUS_CROP_50)
        MENU_SET_VALUE("Auto");
    else
        MENU_SET_VALUE("%s", names[stacker_focus_crop]);
}

static MENU_UPDATE_FUNC(stacker_focus_margin_display)
{
    MENU_SET_ENABLED(stacker_blend == STACKER_BLEND_FOCUS);
}

static MENU_UPDATE_FUNC(stacker_trail_decay_display)
{
    MENU_SET_ENABLED(stacker_blend == STACKER_BLEND_TRAILS);
}

static MENU_UPDATE_FUNC(stacker_status_display)
{
    if (stacker_busy)
    {
        if (stacker_phase == STACKER_PHASE_WAIT_SAVE)
            MENU_SET_VALUE("finished; close menu to save");
        else if (stacker_phase == STACKER_PHASE_SAVE)
            MENU_SET_VALUE("saving...");
        else if (stacker_phase == STACKER_PHASE_SCAN)
            MENU_SET_VALUE("scanning...");
        else if (stacker_phase == STACKER_PHASE_ALIGN &&
                 stacker_progress_total > 0)
            MENU_SET_VALUE("aligning %d/%d",
                           stacker_progress_current, stacker_progress_total);
        else if (stacker_progress_total > 0)
            MENU_SET_VALUE("working %d/%d",
                           stacker_progress_current, stacker_progress_total);
        else
            MENU_SET_VALUE("working...");
    }
    else if (stacker_request)
    {
        MENU_SET_VALUE("queued: close menu");
    }
    else if (stacker_auto_armed)
    {
        MENU_SET_VALUE("auto: waiting for stop");
    }
    else if (stacker_state == STACKER_STATE_IDLE)
    {
        int shown_frames = (stacker_blend == STACKER_BLEND_ZONES)
                         ? STACKER_ZONES : stacker_frames;
        if (stacker_blend == STACKER_BLEND_FUSE &&
            shown_frames > STACKER_FUSE_MAX)
            shown_frames = STACKER_FUSE_MAX;
        if (stacker_blend == STACKER_BLEND_MEDIAN &&
            shown_frames > STACKER_MEDIAN_MAX)
            shown_frames = STACKER_MEDIAN_MAX;

        MENU_SET_VALUE(stacker_auto ? "auto ready: %s, %s, %d"
                                    : "ready: %s, %s, %d",
                       stacker_blend_label(stacker_blend),
                       stacker_source_label(stacker_source),
                       shown_frames);
    }
    else
    {
        MENU_SET_VALUE("%s", stacker_status);
    }

    /* Warnings must only be set from this non-editable row.  Setting them on
     * an editable entry froze the 450D menu in the timelapse_video module. */
    if (stacker_warn_level > 0)
        MENU_SET_WARNING(stacker_warn_level, "%s", stacker_warning);
    else if (stacker_state == STACKER_STATE_ERROR)
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Last blend failed.");
    else if (stacker_state == STACKER_STATE_RUNNING && !stacker_busy)
        MENU_SET_WARNING(MENU_WARN_INFO, "Worker stopped unexpectedly.");
    else if (stacker_frames > STACKER_MAX_FRAMES)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "Frames is capped at %d.", STACKER_MAX_FRAMES);
    else if ((stacker_blend == STACKER_BLEND_MEDIAN ||
              stacker_blend == STACKER_BLEND_ROBUST) &&
             stacker_source == STACKER_SOURCE_FULL && !stacker_hw_jpeg)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "%s uses thumbnails; full JPEG is ignored.",
                         stacker_blend_label(stacker_blend));
    else if (stacker_blend == STACKER_BLEND_MEDIAN &&
             stacker_frames > STACKER_MEDIAN_MAX)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Median uses the first %d frames.",
                         STACKER_MEDIAN_MAX);
    else if (stacker_blend == STACKER_BLEND_MEDIAN && stacker_hw_jpeg)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Median: HW frames; memory caps the count.");
    else if (stacker_blend == STACKER_BLEND_ROBUST &&
             stacker_source == STACKER_SOURCE_FULL && stacker_hw_jpeg)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Robust: HW streaming sum/min/max; tripod.");
    else if (stacker_blend == STACKER_BLEND_ROBUST)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Robust: thumbnail streaming sum/min/max.");
    else if (stacker_blend == STACKER_BLEND_MIN)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Min: keeps the darkest sample; tripod.");
    else if (stacker_blend == STACKER_BLEND_SUM &&
             stacker_source == STACKER_SOURCE_THUMB)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Sum: thumbnail preview; saturates.");
    else if (stacker_blend == STACKER_BLEND_SUM && stacker_hw_jpeg)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Sum: HW output; saturates; tripod.");
    else if (stacker_blend == STACKER_BLEND_SUM)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Sum: adds light; saturates; tripod; ~18 MB.");
    else if (stacker_blend == STACKER_BLEND_SCREEN &&
             stacker_source == STACKER_SOURCE_THUMB)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Screen: thumbnail preview; soft lighten.");
    else if (stacker_blend == STACKER_BLEND_SCREEN && stacker_hw_jpeg)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Screen: HW output; soft lighten; tripod.");
    else if (stacker_blend == STACKER_BLEND_SCREEN)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Screen: soft lighten; tripod; ~18 MB.");
    else if (stacker_blend == STACKER_BLEND_TRAILS &&
             stacker_source == STACKER_SOURCE_THUMB)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Trails: thumbnail preview; decay %d%%.",
                         stacker_trail_decay);
    else if (stacker_blend == STACKER_BLEND_TRAILS && stacker_hw_jpeg)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Trails: HW output; decay %d%%; tripod.",
                         stacker_trail_decay);
    else if (stacker_blend == STACKER_BLEND_TRAILS)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Trails: decay %d%%; static background; tripod.",
                         stacker_trail_decay);
    else if (stacker_blend == STACKER_BLEND_SHARPEST)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Sharpest: keeps one frame; no averaging.");
    else if (stacker_blend == STACKER_BLEND_FUSE &&
             stacker_frames > STACKER_FUSE_MAX)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "HDR uses the first %d frames.", STACKER_FUSE_MAX);
    else if (stacker_blend == STACKER_BLEND_FUSE &&
             stacker_source == STACKER_SOURCE_THUMB)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "HDR: thumbnail preview; use Full JPEG for output.");
    else if (stacker_blend == STACKER_BLEND_FUSE && stacker_hw_jpeg)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "HDR: HW output; tripod; reduced resolution.");
    else if (stacker_blend == STACKER_BLEND_FUSE)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "HDR: exposure-weighted; tripod; ~48 MB. SLOW");
    else if (stacker_blend == STACKER_BLEND_FOCUS &&
             stacker_source == STACKER_SOURCE_FULL && stacker_hw_jpeg)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Focus: HW aligned; tripod; reduced resolution.");
    else if (stacker_blend == STACKER_BLEND_FOCUS &&
             stacker_source == STACKER_SOURCE_FULL &&
             stacker_focus_crop == STACKER_FOCUS_CROP_AUTO)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Focus: aligned; Auto crop for large L images.");
    else if (stacker_blend == STACKER_BLEND_FOCUS &&
             stacker_source == STACKER_SOURCE_FULL)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Focus: aligned; tripod; ~50 MB. SLOW");
    else if (stacker_blend == STACKER_BLEND_FOCUS)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Focus: thumbnail preview; no alignment.");
    else if (stacker_blend == STACKER_BLEND_ZONES &&
             stacker_source == STACKER_SOURCE_THUMB)
        MENU_SET_WARNING(MENU_WARN_ADVICE,
                         "Zones is low-res with Thumbnail; use Full JPEG.");
    else if (stacker_blend == STACKER_BLEND_ZONES &&
             stacker_frames != STACKER_ZONES)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Zones uses the 3 newest frames.");
    else if (stacker_blend == STACKER_BLEND_ZONES && stacker_hw_jpeg)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Zones: HW output, lower resolution; 3 frames.");
    else if (stacker_blend == STACKER_BLEND_ZONES)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Zones: oldest=left, middle=center, newest=right.");
    else if (stacker_source == STACKER_SOURCE_FULL && stacker_hw_jpeg)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Full JPEG: HW decoder; lower resolution, faster.");
    else if (stacker_source == STACKER_SOURCE_FULL)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         "Full JPEG: pointwise ~18 MB; "
                         "Focus/HDR ~50/48 MB. SLOW.");
}

static struct menu_entry stacker_menu[] = {
    {
        .name = "Stacker",
        .select = menu_open_submenu,
        .help = "Stack recent JPEGs into one image.",
        .help2 = "Max/min/sum/trails/focus/HDR; originals are kept.",
        .children = (struct menu_entry[]) {
            {
                .name = "Status",
                .update = stacker_status_display,
                .help = "Ready, queued, auto, working, saving, saved.",
                .help2 = "Close menu after blending to save; warnings here.",
            },
            {
                .name = "Live stack",
                .select = menu_open_submenu,
                .help = "Live accumulation while shooting, with checkpoints.",
                .help2 = "Resume interrupted sessions; optional viewable snapshots.",
                .children = (struct menu_entry[]) {
                    {
                        .name = "Live stack",
                        .select = stacker_live_select,
                        .update = stacker_live_action_display,
                        .help = "Start, Resume or Stop & save a live stack.",
                        .help2 = "Start before shooting. Stops/saves at interval end\n"
                                 "or with Stop & save. Needs Full JPEG.\n"
                                 "Max/Min/Average/Sum/Screen/Trails.",
                    },
                    {
                        .name = "Live status",
                        .update = stacker_live_status_display,
                        .help = "Live state, checkpoint info, counts and warnings.",
                        .help2 = "Only new JPEGs after Start are included.",
                    },
                    {
                        .name = "Finalize checkpoint",
                        .select = stacker_live_finalize_select,
                        .update = stacker_live_finalize_display,
                        .help = "Load the newest checkpoint and save STK output.",
                        .help2 = "Use after battery loss or to end without new shots.",
                    },
                    {
                        .name = "Live auto save",
                        .priv = &stacker_live_auto,
                        .max = 1,
                        .choices = CHOICES("OFF", "ON"),
                        .help = "Finish and save live stack when the intervalometer stops.",
                        .help2 = "OFF: wait for more shots until Stop&save is selected.",
                    },
                    {
                        .name = "Checkpoint every",
                        .priv = &stacker_live_checkpoint_frames,
                        .min = 0,
                        .max = STACKER_LIVE_CHECKPOINT_MAX,
                        .unit = UNIT_DEC,
                        .help = "Save a resumable raw accumulator every N frames.",
                        .help2 = "Default 10; loss is at most the last interval.",
                    },
                    {
                        .name = "Viewable snapshot",
                        .priv = &stacker_live_snapshot,
                        .max = 1,
                        .choices = CHOICES("OFF", "ON"),
                        .help = "Write BMP/JPEG STKLIVE0/1 after each successful checkpoint.",
                        .help2 = "Uses Output format: JPEG when selected.",
                    },
                    MENU_EOL,
                },
            },
            {
                .name = "Stack last N",
                .select = stacker_create_select,
                .help = "Take shots first. Processes existing JPEGs.",
                .help2 = "Close menu to start; stop the intervalometer.",
            },
            {
                .name = "Auto stack",
                .priv = &stacker_auto,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Stack automatically when the intervalometer stops.",
                .help2 = "Arm before shooting; uses the last N frames.",
            },
            {
                .name = "Blend",
                .priv = &stacker_blend,
                .max = STACKER_BLEND_LAST,
                .choices = CHOICES("Max", "Average", "Median", "Focus",
                                   "Zones", "HDR Fuse", "Min", "Sum",
                                   "Screen", "Trails", "Sharpest", "Robust"),
                .update = stacker_blend_display,
                /* One line per blend, in enum order: the menu picks the
                 * line that matches the selected value. */
                .help = "Max keeps the brightest sample at each position.\n"
                        "Average blends every frame into a mean image.\n"
                        "Median keeps the middle value at each position.\n"
                        "Focus aligns and keeps the sharpest pixel.\n"
                        "Zones copies the 3 newest frames by vertical thirds.\n"
                        "HDR Fuse weights each pixel by exposure and contrast.\n"
                        "Min keeps the darkest sample at each position.\n"
                        "Sum adds luma across frames for trails and lightning.\n"
                        "Screen lightens softly: a+b-a*b/255 on luma.\n"
                        "Trails fades old light by the Trail decay percent.\n"
                        "Sharpest keeps the single sharpest frame of the burst.\n"
                        "Robust takes a trimmed mean, dropping the extremes.",
                .help2 = "Bright transients: meteors, lightning.\n"
                         "Reduces noise; moving people become ghosts.\n"
                         "Thumbnail, or HW at reduced resolution.\n"
                         "Aligned; full-res ~50 MB or HW.\n"
                         "Oldest=left, middle=center, newest=right; tripod.\n"
                         "Bracketed JPEGs; full-res ~48 MB or HW.\n"
                         "Removes bright transients; tripod.\n"
                         "Saturates quickly; tripod; 18 MB full.\n"
                         "Soft lighten; tripod; 18 MB full.\n"
                         "Static background; tripod; 18 MB full.\n"
                         "Picks one frame; no averaging; tripod.\n"
                         "Streaming trimmed mean; sum/min/max; tripod.",
            },
            {
                .name = "Frames",
                .priv = &stacker_frames,
                .min = 2,
                .max = STACKER_MAX_FRAMES,
                .unit = UNIT_DEC,
                .help = "Number of recent JPEGs to blend (2-1000).",
                .help2 = "Median capped at 32; Zones uses 3. HDR Fuse capped at 16.",
            },
            {
                .name = "Source",
                .priv = &stacker_source,
                .max = 1,
                .choices = CHOICES("Thumbnail", "Full JPEG"),
                .update = stacker_source_display,
                .help = "Fast preview; ~160x120/256x192.",
                .help2 = "Pico full: 18 MB pointwise; Focus/HDR ~50/48 MB.",
            },
            {
                .name = "Hardware JPEG",
                .priv = &stacker_hw_jpeg,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .update = stacker_hw_jpeg_display,
                .help = "Native ROM builds only. L -> 1068x712 at scale 4; lower resolution.",
                .help2 = "Do not switch to picojpeg modes without rebooting.",
            },
            {
                .name = "HW quality",
                .priv = &stacker_hw_quality,
                .max = STACKER_HW_CUSTOM,
                .choices = CHOICES("Fast (L 1068x712)",
                                   "Good (L 2136x1424)",
                                   "Better (S 2256x1504)",
                                   "Custom"),
                .update = stacker_hw_quality_display,
                .help = "Hardware JPEG output quality/size.\n"
                        "Fast/Good/High use fixed scale and memory caps.",
                .help2 = "Fast: scale 4, 4 MB. Good: scale 2, 8 MB.\n"
                         "Better: full S-size only; L/M will abort (too large).\n"
                         "Custom uses stacker.hw_scale / hw_max_kb.",
            },
            {
                .name = "Output",
                .priv = &stacker_output,
#ifdef FEATURE_ROM_JPEG_ENCODER
                .max = STACKER_OUTPUT_BOTH,
                .choices = CHOICES("BMP", "JPEG", "BMP+JPEG"),
#else
                .max = STACKER_OUTPUT_BMP,
                .choices = CHOICES("BMP"),
#endif
                .update = stacker_output_display,
                .help = "BMP is lossless; JPEG uses the ROM encoder.",
#ifdef FEATURE_ROM_JPEG_ENCODER
                .help2 = "JPEG is smaller and camera-viewable.\n"
                         "BMP+JPEG writes both with the same number.\n"
                         "JPEG has no EXIF; enable Log for settings.",
#else
                .help2 = "JPEG output is not available on this port.",
#endif
            },
            {
                .name = "Focus crop",
                .priv = &stacker_focus_crop,
                .max = STACKER_FOCUS_CROP_50,
                .choices = CHOICES("Auto", "100%", "75%", "50%"),
                .update = stacker_focus_crop_display,
                .help = "Centered crop for full-res Focus stacks.\n"
                        "Auto retries smaller if L runs out of memory.",
                .help2 = "100% = full frame. 75%/50% save memory.\n"
                         "Crops the HW output too when Hardware JPEG is ON.",
            },
            {
                .name = "Focus margin",
                .priv = &stacker_focus_margin,
                .max = 16,
                .update = stacker_focus_margin_display,
                .help = "Hysteresis for the Focus blend. Only used with Blend = Focus.",
                .help2 = "Higher reduces speckles; 2-4 is a good start.",
            },
            {
                .name = "Trail decay",
                .priv = &stacker_trail_decay,
                .min = 0,
                .max = 100,
                .unit = UNIT_PERCENT,
                .update = stacker_trail_decay_display,
                .help = "Fade older frames in Trails. 100% keeps full trails; 50-90% fades them.",
                .help2 = "Only used with Blend = Trails. Lower values shorten the visible tails.",
            },
            {
                .name = "Log",
                .priv = &stacker_log,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Append progress and errors to a log file.",
                .help2 = "B:/STACKER.LOG",
            },
            MENU_EOL,
        },
    },
};

void stacker_menu_add(void)
{
    menu_add("Shoot", stacker_menu, COUNT(stacker_menu));
}
