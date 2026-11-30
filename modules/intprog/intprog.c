/**
 * intprog - fullscreen intervalometer progress page.
 *
 * The page is drawn over a frozen Canon shooting screen: the module holds
 * Canon's front-buffer draw gate (WINSYS_BMP_DIRTY_BIT_NEG, 0x4D9C), renders
 * an opaque menu-style page into an 86 KB cache, and copies it back while the
 * intervalometer runs.  This is the same mechanism the ML menu uses in photo
 * mode, but without opening Canon's menu, so the camera stays in shooting
 * mode and the intervalometer keeps taking pictures.
 *
 * Display-only: Tv/Av/ISO are read from lens_info and polled, so turning the
 * camera dials updates the page.  No module property handlers are registered.
 */

#include <module.h>
#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <property.h>
#include <lens.h>
#include <shoot.h>
#include <powersave.h>
#include <gui-common.h>
#include <debug.h>
#include <mem.h>
#include <propvalues.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "intprog.h"

#define IP_TASK_PRIORITY 0x1b
#define IP_TASK_STACK    0x4000
#define IP_SETTLE_MS     50
#define IP_TRASH_REPEAT_MS 700

static CONFIG_INT("intprog.show", ip_show, 1);
static CONFIG_INT("intprog.key", ip_cancel_key, 0);
CONFIG_INT("intprog.log", ip_log, 0);

/* Palette indices; see the IP_COL_* enum in intprog.h. */
CONFIG_INT("intprog.color.bg",     ip_color_bg,     IP_COL_BLACK);
CONFIG_INT("intprog.color.values", ip_color_values, IP_COL_WHITE);
CONFIG_INT("intprog.color.labels", ip_color_labels, IP_COL_BLUE);
CONFIG_INT("intprog.color.bars",   ip_color_bars,   IP_COL_BLUE);
CONFIG_INT("intprog.color.text",   ip_color_text,   IP_COL_WHITE);
CONFIG_INT("intprog.battery",      ip_battery,      1);

static volatile int ip_quit;
static volatile int ip_task_started;
static volatile int ip_task_alive;
static uint32_t ip_clean_since;
static int ip_last_menu_shown;
static uint32_t ip_last_trash_ms;
static uint32_t ip_last_display_wake_ms;

/* The config-save deferral/state API is a fork feature.  Keep the module
 * linkable on ports that provide only the standard config API. */
void ip_config_save_defer(int defer)
{
#ifdef FEATURE_CONFIG_SAVE_DEFER
    config_save_defer(defer);
#else
    (void)defer;
#endif
}

int ip_config_save_in_progress(void)
{
#ifdef FEATURE_CONFIG_SAVE_STATE
    return config_save_in_progress;
#else
    return 0;
#endif
}

unsigned int ip_config_save_done_ms(void)
{
#ifdef FEATURE_CONFIG_SAVE_STATE
    return config_save_done_ms;
#else
    return 0;
#endif
}

/* Conditions for taking the screen for the first time.  The settle timer in
 * the task loop runs after this becomes true.  We deliberately do not require
 * gui_state/CURRENT_GUI_MODE to be stable: on this port they can flicker while
 * Canon repaints its normal screen, and the page is meant to cover that. */
static int ip_should_activate(const struct interval_progress *p)
{
    if (!ip_show) return 0;
    if (!p) return 0;
    if (!p->enabled && !p->running) return 0;

    if (!DISPLAY_IS_ON) return 0;
    if (lv) return 0;                       /* photo-mode page only */
    if (ml_shutdown_requested) return 0;
    if (sensor_cleaning) return 0;

    if (gui_menu_shown()) return 0;
    if (ip_config_save_in_progress()) return 0;

    if (ip_config_save_done_ms() &&
        (int32_t)((unsigned int)get_ms_clock_value() - ip_config_save_done_ms())
            < IP_SETTLE_MS)
        return 0;

    if (!p->running)
    {
        /* Waiting for a trigger: do not cover a user-opened Canon screen. */
        if (PLAY_MODE || MENU_MODE || QR_MODE) return 0;
    }

    if (bmp_is_drawing_to_idle()) return 0;
    if (!bmp_vram_real()) return 0;

    return 1;
}

/* Once active, keep the page on screen until a real screen change.  Automatic
 * image review and transient Canon GUI states are ignored while running; while
 * waiting for a trigger, a user-opened playback/menu/Q screen still wins. */
static int ip_should_retain(const struct interval_progress *p)
{
    if (!ip_show) return 0;
    if (!p) return 0;
    if (!p->enabled && !p->running) return 0;

    if (lv) return 0;
    if (ml_shutdown_requested) return 0;
    if (sensor_cleaning) return 0;

    if (gui_menu_shown()) return 0;

    if (!p->running)
    {
        if (PLAY_MODE || MENU_MODE || QR_MODE) return 0;
    }

    return 1;
}

/* Log only when one of these observable states changes, not every 10 ms. */
struct ip_log_state
{
    int active;
    int activate_ok;
    int retain;
    int enabled;
    int running;
    int trigger;
    int ml_menu;
    int play;
    int menu_mode;
    int qr;
    int gui_state;
    int gui_mode;
    int lv;
    int display;
    int sensor;
    int save;
    int save_done_recent;
    int idle_flag;
    int front_buffer;
    int cache;
    int alloc_failed;
};

static struct ip_log_state ip_last_log_state;
static int ip_last_log_state_valid;

static void ip_log_state(const struct interval_progress *p,
                         int activate_ok, int retain, int active)
{
    struct ip_log_state s;
    s.active = active;
    s.activate_ok = activate_ok;
    s.retain = retain;
    s.enabled = p ? p->enabled : 0;
    s.running = p ? p->running : 0;
    s.trigger = p ? p->trigger : -1;
    s.ml_menu = gui_menu_shown();
    s.play = PLAY_MODE;
    s.menu_mode = MENU_MODE;
    s.qr = QR_MODE;
    s.gui_state = gui_state;
    s.gui_mode = CURRENT_GUI_MODE;
    s.lv = lv;
    s.display = DISPLAY_IS_ON;
    s.sensor = sensor_cleaning;
    s.save = ip_config_save_in_progress();
    s.save_done_recent =
        ip_config_save_done_ms() &&
        (int32_t)((unsigned int)get_ms_clock_value() - ip_config_save_done_ms())
            < IP_SETTLE_MS;
    s.idle_flag = bmp_is_drawing_to_idle();
    s.front_buffer = canon_gui_front_buffer_disabled();
    s.cache = ip_draw_cache_valid();
    s.alloc_failed = ip_draw_alloc_failed();

    if (ip_last_log_state_valid &&
        memcmp(&s, &ip_last_log_state, sizeof(s)) == 0)
        return;

    ip_last_log_state = s;
    ip_last_log_state_valid = 1;

    ip_logf("state active=%d act_ok=%d ret=%d run=%d en=%d trig=%d "
            "mlmenu=%d play=%d menumode=%d qr=%d gui=%d mode=%d "
            "lv=%d disp=%d sens=%d save=%d done_recent=%d idle=%d fb=%d "
            "cache=%d allocfail=%d since=%d now=%d",
            s.active, s.activate_ok, s.retain, s.running, s.enabled, s.trigger,
            s.ml_menu, s.play, s.menu_mode, s.qr, s.gui_state, s.gui_mode,
            s.lv, s.display, s.sensor, s.save, s.save_done_recent,
            s.idle_flag, s.front_buffer, s.cache, s.alloc_failed,
            (int)ip_clean_since, (int)get_ms_clock_value());
}

static void ip_task(void *unused)
{
    (void)unused;
    ip_task_alive = 1;
    ip_logf("task start");

    while (!ip_quit)
    {
        struct interval_progress p;
        uint32_t now = get_ms_clock_value();

        int menu_shown = gui_menu_shown();
        if (menu_shown != ip_last_menu_shown)
        {
            ip_last_menu_shown = menu_shown;
            if (!menu_shown)
                ip_clean_since = now;   /* settle after leaving the ML menu */
        }

        if (!get_interval_progress(&p))
        {
            ip_clean_since = now;
            ip_config_save_defer(0);
            ip_draw_update(0, 0);
            msleep(10);
            continue;
        }

        /*
         * While the photo-mode page is wanted, defer the menu autosave.  The
         * page can then appear immediately after the menu closes; the config
         * stays dirty and is written when the intervalometer stops or the
         * page is disabled.
         */
        ip_config_save_defer(ip_show && !lv && (p.enabled || p.running));

        /*
         * The 450D LCD proximity sensor can leave the display off after the
         * menu closes.  The page cannot be seen until it is on, so ask Canon
         * to wake it.  Retry at most once per second; if the sensor insists on
         * keeping it off, the page is still kept ready and is copied back as
         * soon as the display returns.
         */
        if (ip_show && !lv && (p.enabled || p.running) &&
            !DISPLAY_IS_ON && !gui_menu_shown() && !PLAY_MODE &&
            !ml_shutdown_requested && !sensor_cleaning)
        {
            if ((uint32_t)(now - ip_last_display_wake_ms) >= 1000)
            {
                ip_last_display_wake_ms = now;
                ip_logf("display wake request disp=0");
                display_on();
            }
        }

        int activate_ok = ip_should_activate(&p);
        int active = ip_draw_active();
        int retain = active ? ip_should_retain(&p) : 0;

        ip_log_state(&p, activate_ok, retain, active);

        if (!activate_ok)
            ip_clean_since = now;

        if (active)
        {
            if (retain)
                ip_draw_update(&p, 1);
            else
            {
                ip_clean_since = now;
                ip_draw_update(&p, 0);
            }
        }
        else if (activate_ok &&
                 (uint32_t)(now - ip_clean_since) >= IP_SETTLE_MS)
        {
            ip_draw_update(&p, 1);
        }

        msleep(10);
    }

    ip_draw_update(0, 0);
    ip_logf("task exit");
    ip_task_alive = 0;
}

static unsigned int ip_seconds_cbr(unsigned int ctx)
{
    (void)ctx;

    int enabled = is_intervalometer_enabled();
    int running = is_intervalometer_running();

    /* Keep the menu autosave deferred while the photo page is wanted. */
    ip_config_save_defer(ip_show && !lv && (enabled || running));

    if (ip_quit) return CBR_RET_CONTINUE;
    if (!ip_show) return CBR_RET_CONTINUE;
    if (!enabled && !running)
        return CBR_RET_CONTINUE;

    if (!ip_task_started)
    {
        ip_task_started = 1;
        ML_TRACE(2, "[INTPROG] starting worker task");
        struct task *t = task_create("intprog", IP_TASK_PRIORITY,
                                     IP_TASK_STACK, ip_task, 0);
        if (!t)
        {
            ip_task_started = 0;
            ML_TRACE(1, "[INTPROG] task_create failed");
        }
    }

    return CBR_RET_CONTINUE;
}

static unsigned int ip_keypress(unsigned int key)
{
    if (!ip_show) return 1;

    /*
     * TRASH is both the ML-menu key and the default cancel key.  While the
     * user holds it to leave the menu, Canon starts repeating it after about
     * half a second; those repeats would otherwise cancel the intervalometer
     * (or reopen the menu) as soon as the page appears.  Swallow TRASH
     * repeats globally, but keep a separated press as a real cancel.
     */
    if (key == MODULE_KEY_TRASH)
    {
        /*
         * The menu is normally left with TRASH.  If the page is wanted, defer
         * the autosave from this point so the page can appear before the card
         * write starts.
         */
        if (ip_show && !lv &&
            (is_intervalometer_enabled() || is_intervalometer_running()))
            ip_config_save_defer(1);

        uint32_t now = get_ms_clock_value();
        uint32_t prev = ip_last_trash_ms;
        ip_last_trash_ms = now;

        if (prev && (uint32_t)(now - prev) < IP_TRASH_REPEAT_MS)
        {
            ip_logf("trash repeat ignored dt=%d", (int)(now - prev));
            ML_TRACE(2, "[INTPROG] trash repeat ignored (%d ms)",
                     (int)(now - prev));
            return 0;                       /* consume the repeat */
        }
    }

    if (!ip_draw_active()) return 1;
    if (gui_menu_shown()) return 1;
    if (!is_intervalometer_enabled() && !is_intervalometer_running()) return 1;

    int wanted = -1;
    switch (ip_cancel_key)
    {
        case 0: wanted = MODULE_KEY_TRASH;      break; /* Erase */
        case 1: wanted = MODULE_KEY_PRESS_SET;  break;
        case 2: wanted = MODULE_KEY_INFO;       break;
        default: break;                         /* MENU/PLAY only */
    }

    if (wanted >= 0 && (int)key == wanted)
    {
        ip_logf("cancel key=%d active_ms=%d", (int)key, ip_draw_active_ms());
        ML_TRACE(2, "[INTPROG] cancel key %d", (int)key);
        intervalometer_cancel();
        return 0;                              /* consume the key */
    }

    return 1;
}

const char *ip_cancel_key_name(void)
{
    switch (ip_cancel_key)
    {
        case 0:  return "TRASH";
        case 1:  return "SET";
        case 2:  return "INFO/DISP";
        default: return "MENU/PLAY";
    }
}

static MENU_UPDATE_FUNC(ip_status_display)
{
    if (!ip_show)
    {
        MENU_SET_VALUE("Off");
        MENU_SET_ENABLED(1);
        return;
    }

    char buf[40];
    ip_draw_status_text(buf, sizeof(buf));
    MENU_SET_VALUE("%s", buf);
    MENU_SET_ENABLED(1);

    if (ip_draw_alloc_failed())
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
            "Not enough memory for the fullscreen page.");
}

static const char *ip_color_names[IP_COLOR_COUNT] =
{
    "Black", "White", "Red", "Green", "Blue", "Cyan",
    "Magenta", "Yellow", "Orange", "Dark gray", "Gray", "Light gray"
};

static struct menu_entry ip_color_menu[] =
{
    {
        .name = "Background",
        .priv = &ip_color_bg,
        .max = IP_COLOR_COUNT - 1,
        .choices = ip_color_names,
        .help = "Progress page background color.",
    },
    {
        .name = "Values",
        .priv = &ip_color_values,
        .max = IP_COLOR_COUNT - 1,
        .choices = ip_color_names,
        .help = "Big value color.",
        .help2 = "Shots, remaining shots, next-shot time, time left and Tv/Av/ISO.",
    },
    {
        .name = "Labels",
        .priv = &ip_color_labels,
        .max = IP_COLOR_COUNT - 1,
        .choices = ip_color_names,
        .help = "Label color.",
        .help2 = "SHOTS, REMAINING, TIME LEFT, TV, AV, ISO, NEXT and the page border.",
    },
    {
        .name = "Bars",
        .priv = &ip_color_bars,
        .max = IP_COLOR_COUNT - 1,
        .choices = ip_color_names,
        .help = "Top and bottom bar background color.",
    },
    {
        .name = "Text",
        .priv = &ip_color_text,
        .max = IP_COLOR_COUNT - 1,
        .choices = ip_color_names,
        .help = "Text color for the top and bottom bars.",
        .help2 = "Title, intervalometer state, cancel key and hint.",
    },
    MENU_EOL,
};

static struct menu_entry ip_submenu[] =
{
    {
        .name = "Enable",
        .priv = &ip_show,
        .max = 1,
        .help = "Show a fullscreen intervalometer progress page.",
        .help2 = "Photo mode only; LiveView uses the normal ML overlays.",
    },
    {
        .name = "Cancel key",
        .priv = &ip_cancel_key,
        .max = 3,
        .choices = CHOICES("Trash", "SET", "INFO/DISP", "MENU/PLAY only"),
        .help = "Key to cancel the intervalometer while the page is visible.",
        .help2 = "MENU and PLAY always stop the intervalometer.",
    },
    {
        .name = "Colors",
        .select = menu_open_submenu,
        .children = ip_color_menu,
        .help = "Customize the progress page colors.",
        .help2 = "Background, values, labels, bars and bar text.",
    },
#ifdef CONFIG_BATTERY_INFO
    {
        .name = "Battery level",
        .priv = &ip_battery,
        .max = 1,
        .help = "Show the battery charge in the bottom bar.",
        .help2 = "Three segments, matching the 450D battery icon.",
    },
#endif
    {
        .name = "Log",
        .priv = &ip_log,
        .max = 1,
        .help = "Write diagnostics to B:/ML/LOGS/INTPROG.LOG.",
        .help2 = "Log task skips card writes while the ML menu/config save is active.",
    },
    {
        .name = "Status",
        .update = ip_status_display,
        .help = "Progress page state.",
    },
    MENU_EOL,
};

static struct menu_entry ip_menu[] =
{
    {
        .name = "Progress Screen",
        .select = menu_open_submenu,
        .children = ip_submenu,
        .help = "Fullscreen intervalometer progress page.",
        .help2 = "Enable the page, choose the cancel key, and inspect its status.",
    },
};

static unsigned int ip_init(void)
{
    ip_quit = 0;
    ip_task_started = 0;
    ip_task_alive = 0;
    ip_last_menu_shown = 0;
    ip_last_trash_ms = 0;
    ip_last_log_state_valid = 0;
    interval_statusbar_suppress(0);
    ip_config_save_defer(ip_show && !lv &&
                      (is_intervalometer_enabled() || is_intervalometer_running()));
    ip_log_init();
    ip_logf("init log=%d", ip_log);
    menu_add("Intervalometer", ip_menu, COUNT(ip_menu));
    ML_TRACE(2, "[INTPROG] init");
    return 0;
}

static unsigned int ip_deinit(void)
{
    ip_quit = 1;
    ip_config_save_defer(0);
    ip_logf("deinit start");

    for (int i = 0; i < 300 && ip_task_alive; i++)
        msleep(10);

    ip_draw_deactivate();

    if (!ip_task_alive)
        ip_draw_free();
    else
        ML_TRACE(1, "[INTPROG] deinit: worker task still alive");

    menu_remove("Intervalometer", ip_menu, COUNT(ip_menu));
    ip_logf("deinit done");
    ip_log_shutdown();
    ML_TRACE(2, "[INTPROG] deinit");
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(ip_init)
    MODULE_DEINIT(ip_deinit)
    MODULE_LONGNAME("Intervalometer fullscreen")
MODULE_INFO_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_KEYPRESS, ip_keypress, 0)
    MODULE_CBR(CBR_SECONDS_CLOCK, ip_seconds_cbr, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(ip_log)
    MODULE_CONFIG(ip_show)
    MODULE_CONFIG(ip_cancel_key)
    MODULE_CONFIG(ip_color_bg)
    MODULE_CONFIG(ip_color_values)
    MODULE_CONFIG(ip_color_labels)
    MODULE_CONFIG(ip_color_bars)
    MODULE_CONFIG(ip_color_text)
    MODULE_CONFIG(ip_battery)
MODULE_CONFIGS_END()
