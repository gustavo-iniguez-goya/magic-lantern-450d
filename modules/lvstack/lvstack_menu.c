/**
 * Movie -> Live stack menu.
 */

#include "lvstack.h"

/* zebra.c: 0 = Off, 1 = LiveView, 2 = QuickReview, 3 = all modes. */
extern int get_global_draw_setting(void);

static MENU_SELECT_FUNC(lvstack_start_select)
{
    if (lvstack_running)
        return;

    /* A previous Stop may still be freeing buffers. */
    if (lvstack_stop_request)
    {
        lvstack_set_status("stopping...");
        return;
    }

    lvstack_start_request = 1;
    lvstack_set_status("close menu to start");
}

static MENU_SELECT_FUNC(lvstack_stop_select)
{
    /* Cancel a queued start even if the stack is not running yet. */
    lvstack_start_request = 0;

    if (!lvstack_running)
    {
        if (!lvstack_stop_request)
            lvstack_set_status("idle");
        return;
    }

    /* Let the task free the buffers after the current decode. */
    lvstack_running = 0;
    lvstack_stop_request = 1;
    lvstack_set_status("stopping...");
}

static MENU_UPDATE_FUNC(lvstack_start_display)
{
    MENU_SET_VALUE(lvstack_running ? "running..." :
                   (lvstack_start_request ? "close menu" : "ready"));

    if (!(get_global_draw_setting() & 1))
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
                         "Global Draw is off: Overlay -> Global Draw -> LiveView.");
}

static MENU_UPDATE_FUNC(lvstack_stop_display)
{
    MENU_SET_VALUE(lvstack_running ? "stop" : "not running");
}

static MENU_UPDATE_FUNC(lvstack_status_display)
{
    if (lvstack_running)
        MENU_SET_VALUE("running: %d fr, %d fps",
                       (int)lvstack_frames, (int)lvstack_fps);
    else if (lvstack_start_request)
        MENU_SET_VALUE("queued: close menu");
    else if (lvstack_stop_request)
        MENU_SET_VALUE("stopping...");
    else
        MENU_SET_VALUE("%s", lvstack_status);

    if (lvstack_decode_errors > 0)
        MENU_SET_WARNING(MENU_WARN_INFO, "Decode errors: %d",
                         (int)lvstack_decode_errors);
    else if (!(get_global_draw_setting() & 1))
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
                         "Global Draw is off: Overlay -> Global Draw -> LiveView.");
    else if (lvstack_start_request)
        MENU_SET_WARNING(MENU_WARN_INFO, "Close the ML menu to start.");
}

static MENU_UPDATE_FUNC(lvstack_frames_display)
{
    static const char* names[] = { "8", "16", "32", "64", "128" };
    int i = lvstack_frames_index;
    if (i < 0 || i > 4) i = 2;
    MENU_SET_VALUE("%s frames", names[i]);
}

static MENU_UPDATE_FUNC(lvstack_mode_display)
{
    MENU_SET_VALUE(lvstack_mode == LVSTACK_MODE_HEAT ? "Heat" : "Gray");
}

static MENU_UPDATE_FUNC(lvstack_boost_display)
{
    static const char* names[] = { "1x", "2x", "4x" };
    int i = lvstack_boost;
    if (i < 0 || i > 2) i = 0;
    MENU_SET_VALUE("%s", names[i]);
}

static MENU_UPDATE_FUNC(lvstack_log_display)
{
    MENU_SET_VALUE(lvstack_log_enabled ? "On" : "Off");
}

static struct menu_entry lvstack_menu[] =
{
    {
        .name = "Live stack",
        .select = menu_open_submenu,
        .help = "Average LiveView frames to reveal faint objects while framing.",
        .children = (struct menu_entry[]) {
            {
                .name = "Status",
                .update = lvstack_status_display,
                .help = "Live stack state, frame count and decode rate.",
            },
            {
                .name = "Start",
                .select = lvstack_start_select,
                .update = lvstack_start_display,
                .help = "Start the running average. Close the menu to begin.",
            },
            {
                .name = "Stop",
                .select = lvstack_stop_select,
                .update = lvstack_stop_display,
                .help = "Stop and restore the normal LiveView.",
            },
            {
                .name = "Frames",
                .priv = &lvstack_frames_index,
                .max = 4,
                .choices = CHOICES("8", "16", "32", "64", "128"),
                .update = lvstack_frames_display,
                .help = "Averaging window. Larger is cleaner but adapts more slowly.",
            },
            {
                .name = "Display",
                .priv = &lvstack_mode,
                .max = 1,
                .choices = CHOICES("Gray", "Heat"),
                .update = lvstack_mode_display,
                .help = "Gray uses ML's 7-level gray ramp; Heat is a false-colour map.",
            },
            {
                .name = "Boost",
                .priv = &lvstack_boost,
                .max = 2,
                .choices = CHOICES("1x", "2x", "4x"),
                .update = lvstack_boost_display,
                .help = "Brightness boost for faint nebulae. 4x clips stars.",
            },
            {
                .name = "Log",
                .priv = &lvstack_log_enabled,
                .max = 1,
                .choices = CHOICES("Off", "On"),
                .update = lvstack_log_display,
                .help = "Write B:/ML/LOGS/LVSTACK.LOG",
		.help2 = "start/stop, first frames, 1 Hz status and errors. Default Off.",
            },
            MENU_EOL,
        },
    },
};

void lvstack_menu_add(void)
{
    menu_add("Movie", lvstack_menu, COUNT(lvstack_menu));
}
