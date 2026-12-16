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
#define IP_WAKE_BURST_MS 3000
#define IP_WAKE_RETRY_MS 1000
#define IP_WAKE_IGNORE_MS 500
#define IP_RESLEEP_MS    300

#define SCREEN_ON  0
#define SCREEN_DIM 1
#define SCREEN_OFF 2

#define MENU_LCD_ON      0
#define MENU_LCD_DIM_10s 1
#define MENU_LCD_DIM_30s 2
#define MENU_LCD_DIM_60s 3
#define MENU_LCD_OFF_10s 4
#define MENU_LCD_OFF_30s 5
#define MENU_LCD_OFF_60s 6

#define CANCEL_KEY_IDX_TRASH 0
#define CANCEL_KEY_IDX_SET   1
#define CANCEL_KEY_IDX_DISP  2
#define CANCEL_KEY_IDX_PLAY  3

static CONFIG_INT("intprog.show", ip_show, 1);
static CONFIG_INT("intprog.key", ip_cancel_key, CANCEL_KEY_IDX_TRASH);
CONFIG_INT("intprog.log", ip_log, 0);

/* Power saving while the page is shown:
 * 0      keep the display on
 * 1..3   dim after 10/30/60 s without input
 * 4..6   turn the display off after 10/30/60 s without input */
static CONFIG_INT("intprog.display", ip_display_mode, SCREEN_ON);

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
static uint32_t ip_last_input_ms;
static uint32_t ip_wake_burst_until;
static uint32_t ip_last_wake_try_ms;
static uint32_t ip_sleep_request_ms;
static uint32_t ip_wake_ignore_until;
static unsigned int ip_wake_key;
static int ip_backlight_before;
static int ip_display_dimmed;
static int ip_display_slept;
static int ip_dim_skipped;
static volatile int ip_shot_blink;
static uint32_t ip_last_blink_ms;
static uint32_t ip_last_run_log_ms;
static uint32_t ip_last_shutter_log_ms;
static int ip_resleep_logged;
static int ip_prev_wanted;
static int ip_prev_running;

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

/* ------------------------------------------------------------------ */
/* display power saving                                               */
/* ------------------------------------------------------------------ */

/* 0 = keep on, 1 = dim, 2 = turn off. */
static int ip_sleep_kind(void)
{
    //if (ip_display_mode >= 4) return SCREEN_OFF;
    //if (ip_display_mode >= 1) return SCREEN_DIM;
    if (ip_display_mode >= MENU_LCD_OFF_10s) return SCREEN_OFF;
    if (ip_display_mode >= MENU_LCD_DIM_10s) return SCREEN_DIM;
    return SCREEN_ON;
}

static uint32_t ip_sleep_after_ms(void)
{
    switch (ip_display_mode)
    {
        case MENU_LCD_DIM_10s: case MENU_LCD_OFF_10s: return 10000;
        case MENU_LCD_DIM_30s: case MENU_LCD_OFF_30s: return 30000;
        case MENU_LCD_DIM_60s: case MENU_LCD_OFF_60s: return 60000;
        default:        return 0;
    }
}

/* The 450D eye sensor blanks the panel at the viewfinder.  Do not fight it. */
static int ip_sensor_blocks_wake(void)
{
    return display_sensor != 0;
}

static void ip_display_undim(void)
{
    if (!ip_display_dimmed) return;

    if (ip_backlight_before > 0)
        set_backlight_level(ip_backlight_before);

    ip_logf("display undim (was %d)", ip_backlight_before);
    ip_display_dimmed = 0;
    ip_backlight_before = 0;
}

static void ip_display_dim(void)
{
    if (ip_display_dimmed) return;

    int level = backlight_level;
    if (level <= 1)
    {
        /* Unknown or already dim; do not guess the level to restore.  Log
         * once instead of on every tick. */
        if (!ip_dim_skipped)
        {
            ip_dim_skipped = 1;
            ip_logf("display dim skipped level=%d", level);
        }
        return;
    }

    ip_dim_skipped = 0;
    ip_backlight_before = level;
    set_backlight_level(1);
    ip_display_dimmed = 1;
    ip_logf("display dim (was %d)", level);
}

static void ip_display_wake(void)
{
    ip_last_input_ms = get_ms_clock_value();
    ip_last_trash_ms = 0;               /* the next TRASH is a real press */
    ip_dim_skipped = 0;

    ip_display_undim();

    if (ip_display_slept)
    {
        ip_display_slept = 0;
        ip_resleep_logged = 0;
        if (!DISPLAY_IS_ON)
            display_on();
        ip_draw_refresh();      /* do not show the values from before the sleep */
        ip_logf("display wake");
    }
}

static void ip_display_sleep(void)
{
    if (ip_display_slept) return;
    if (!DISPLAY_IS_ON) return;

    ip_display_undim();

    /* Keep the page active and cached; ip_draw_update() skips the copies
     * while the panel is off, so the first tick after waking copies it. */
    display_off();
    ip_display_slept = 1;
    ip_sleep_request_ms = get_ms_clock_value();
    ip_resleep_logged = 0;
    ip_logf("display sleep");
}

/* Restore the panel whenever the page is no longer the only thing on screen
 * (menu, playback, page disabled) or when the module is unloaded. */
static void ip_display_restore(void)
{
    ip_display_undim();

    if (ip_display_slept)
    {
        ip_display_slept = 0;
        ip_resleep_logged = 0;
        if (!DISPLAY_IS_ON)
            display_on();
        ip_draw_refresh();
        ip_logf("display restore");
    }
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
    int cache;
    int alloc_failed;
    int disp_mode;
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
    s.cache = ip_draw_cache_valid();
    s.alloc_failed = ip_draw_alloc_failed();
    s.disp_mode = ip_display_mode;

    if (ip_last_log_state_valid &&
        memcmp(&s, &ip_last_log_state, sizeof(s)) == 0)
        return;

    ip_last_log_state = s;
    ip_last_log_state_valid = 1;

    ip_logf("state active=%d act_ok=%d ret=%d run=%d en=%d trig=%d "
            "mlmenu=%d play=%d menumode=%d qr=%d gui=%d mode=%d "
            "lv=%d disp=%d sens=%d save=%d done_recent=%d "
            "cache=%d allocfail=%d dmode=%d since=%d now=%d",
            s.active, s.activate_ok, s.retain, s.running, s.enabled, s.trigger,
            s.ml_menu, s.play, s.menu_mode, s.qr, s.gui_state, s.gui_mode,
            s.lv, s.display, s.sensor, s.save, s.save_done_recent,
            s.cache, s.alloc_failed, s.disp_mode,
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
            {
                ip_clean_since = now;   /* settle after leaving the ML menu */
                ip_last_input_ms = now;
                ip_wake_burst_until = now + IP_WAKE_BURST_MS;
            }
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

        /* Diagnostic: while a run is in progress, show whether the display
         * idle timer is advancing and what its effective timeout is. */
        if (p.running && (uint32_t)(now - ip_last_run_log_ms) >= 5000)
        {
            ip_last_run_log_ms = now;
            ip_logf("run idle=%d timeout=%d dmode=%d disp=%d slept=%d",
                    (int)(now - ip_last_input_ms),
                    (int)ip_sleep_after_ms(), ip_display_mode,
                    DISPLAY_IS_ON, ip_display_slept);
        }

        /*
         * Display power saving.  Only real keys count as input: the
         * intervalometer asserts SW1/SW2 for every shot, and on this port
         * get_halfshutter_pressed() follows those pulses.  Treating them as
         * user input reset the idle timer (and would wake the page) once per
         * picture, so the panel never slept during a run.
         */

        /* One short info-LED blink per intervalometer shot while the panel is
         * off, so a dark camera is still visibly alive. */
        if (ip_shot_blink)
        {
            ip_shot_blink = 0;
            if (ip_display_slept &&
                (uint32_t)(now - ip_last_blink_ms) >= 1000)
            {
                ip_last_blink_ms = now;
                info_led_blink(1, 10, 10);
            }
        }

        int wanted = ip_show && !lv && (p.enabled || p.running);

        if (wanted && !ip_prev_wanted)
        {
            ip_last_input_ms = now;
            ip_wake_burst_until = now + IP_WAKE_BURST_MS;
        }
        ip_prev_wanted = wanted;

        if (p.running && !ip_prev_running)
            ip_last_input_ms = now;

        /* Off/Dim is a run-time feature: the armed page stays visible.  When
         * the run ends, show it again. */
        if (ip_prev_running && !p.running)
            ip_display_restore();

        ip_prev_running = p.running;

        /* Menu, playback and the like need the panel; automatic review while
         * running is ignored, because the page covers it. */
        int panel_needed = !wanted || gui_menu_shown() || MENU_MODE ||
                           (!p.running && (PLAY_MODE || QR_MODE));

        if (ml_shutdown_requested || sensor_cleaning)
        {
            /* Shutting down or cleaning the sensor: do not wake the panel,
             * only make sure it is not left dimmed. */
            ip_display_undim();
        }
        else if (panel_needed)
        {
            ip_display_restore();
        }
        else if (!DISPLAY_IS_ON)
        {
            /*
             * The 450D LCD proximity sensor can leave the display off after
             * the menu closes.  Ask Canon to wake it, but only for a short
             * window after the page becomes wanted: never fight the eye
             * sensor and never undo a sleep this module requested.
             */
            if (!ip_display_slept && !ip_sensor_blocks_wake() &&
                now < ip_wake_burst_until &&
                (uint32_t)(now - ip_last_wake_try_ms) >= IP_WAKE_RETRY_MS)
            {
                ip_last_wake_try_ms = now;
                ip_logf("display wake request disp=0");
                display_on();
            }
        }
        else if (ip_display_slept)
        {
            /* The module owns the off state, but the panel is on again:
             * Canon can restore it after its own shot blanking.  Put it back
             * without treating that as user input or restarting the timer. */
            if (p.running &&
                (uint32_t)(now - ip_sleep_request_ms) >= IP_RESLEEP_MS)
            {
                ip_sleep_request_ms = now;
                if (ip_resleep_logged < 3)
                {
                    ip_resleep_logged++;
                    ip_logf("display re-sleep %d", ip_resleep_logged);
                }
                display_off();
            }
        }
        else if (ip_draw_active() && p.running)
        {
            uint32_t timeout = ip_sleep_after_ms();
            if (timeout && (uint32_t)(now - ip_last_input_ms) >= timeout)
            {
                if (ip_sleep_kind() == SCREEN_DIM)
                    ip_display_dim();
                else
                    ip_display_sleep();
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

/* Called by the core after every intervalometer picture.  While the page has
 * the panel turned off, ask the worker task to blink the info LED; the core
 * calls this from the shooting task, so do not block here. */
static unsigned int ip_interval_cbr(unsigned int ctx)
{
    (void)ctx;

    if (ip_show && !lv && ip_display_slept)
        ip_shot_blink = 1;

    return CBR_RET_CONTINUE;
}

static int ip_shutter_key(unsigned int key)
{
    return key == MODULE_KEY_PRESS_HALFSHUTTER ||
           key == MODULE_KEY_UNPRESS_HALFSHUTTER ||
           key == MODULE_KEY_PRESS_FULLSHUTTER ||
           key == MODULE_KEY_UNPRESS_FULLSHUTTER;
}

static unsigned int ip_keypress(unsigned int key)
{
    if (!ip_show) return 1;

    /* Unmapped/internal events translate to key 0.  They are not user input;
     * letting them through here made display_off() wake the page again. */
    if (!key) return 1;

    uint32_t now = get_ms_clock_value();

    /*
     * Canon's remote release can surface as half/full-shutter key events.
     * During a run those are the intervalometer, not the user: do not reset
     * the idle timer and do not wake a sleeping page.
     */
    if (is_intervalometer_running() && ip_shutter_key(key))
    {
        if ((uint32_t)(now - ip_last_shutter_log_ms) >= 1000)
        {
            ip_last_shutter_log_ms = now;
            ip_logf("ignore shutter key=%d", (int)key);
        }
        return 1;
    }

    /*
     * Any key counts as user input for the display idle timer.  If the page
     * turned the panel off, the first press only wakes it: a stray press must
     * not cancel the intervalometer or open a menu on a dark screen.
     */
    ip_last_input_ms = now;
    ip_dim_skipped = 0;

    if (is_intervalometer_running())
        ip_logf("idle reset key=%d", (int)key);

    if (ip_display_slept)
    {
        ip_logf("wake key=%d", (int)key);
        ip_display_wake();
        ip_wake_key = key;
        ip_wake_ignore_until = now + IP_WAKE_IGNORE_MS;
        return 0;
    }

    /* Swallow the auto-repeat of the key that woke the page.  Holding a key
     * to wake it must not cancel the intervalometer or stop the run; a
     * different key still acts normally. */
    if (key == ip_wake_key && (int32_t)(now - ip_wake_ignore_until) < 0)
    {
        ip_wake_ignore_until = now + IP_WAKE_IGNORE_MS;
        return 0;
    }

    ip_display_undim();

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
        case CANCEL_KEY_IDX_TRASH: wanted = MODULE_KEY_TRASH;      break; /* Erase */
        case CANCEL_KEY_IDX_SET: wanted = MODULE_KEY_PRESS_SET;  break;
        case CANCEL_KEY_IDX_DISP: wanted = MODULE_KEY_INFO;       break;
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

/*
 * CBR_KEYPRESS_RAW runs before the key is translated, so ML/Canon internal
 * events can be filtered out.  display_on() and display_off() are fake
 * buttons: their events translate to key 0 and used to look like "any key"
 * input, which woke the page immediately after it blanked the panel.
 */
static unsigned int ip_keypress_raw(unsigned int ev)
{
    struct event *e = (struct event *)ev;
    if (!e || IS_FAKE(e)) return 1;

    unsigned int key = module_translate_key(e->param, MODULE_KEY_PORTABLE);
    if (!key) return 1;

    return ip_keypress(key);
}

const char *ip_cancel_key_name(void)
{
    switch (ip_cancel_key)
    {
        case CANCEL_KEY_IDX_TRASH:  return "TRASH";
        case CANCEL_KEY_IDX_SET:  return "SET";
        case CANCEL_KEY_IDX_DISP:  return "INFO/DISP";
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
        .name = "Display",
        .priv = &ip_display_mode,
        .max = 6,
        .choices = CHOICES("Keep on", "Dim 10s", "Dim 30s", "Dim 60s",
                           "Off 10s", "Off 30s", "Off 60s"),
        .help = "Dim or turn off the panel while the intervalometer runs.",
        .help2 = "Idle time counts from the last key. Any key wakes it.",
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
    ip_last_input_ms = get_ms_clock_value();
    ip_wake_burst_until = 0;
    ip_last_wake_try_ms = 0;
    ip_sleep_request_ms = 0;
    ip_wake_ignore_until = 0;
    ip_wake_key = 0;
    ip_last_blink_ms = 0;
    ip_last_run_log_ms = 0;
    ip_last_shutter_log_ms = 0;
    ip_resleep_logged = 0;
    ip_backlight_before = 0;
    ip_display_dimmed = 0;
    ip_display_slept = 0;
    ip_dim_skipped = 0;
    ip_prev_wanted = 0;
    ip_prev_running = 0;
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

    /* Undim / wake the panel before handing it back to Canon. */
    ip_display_restore();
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
    MODULE_CBR(CBR_KEYPRESS_RAW, ip_keypress_raw, 0)
    MODULE_CBR(CBR_SECONDS_CLOCK, ip_seconds_cbr, 0)
    MODULE_CBR(CBR_INTERVALOMETER, ip_interval_cbr, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(ip_log)
    MODULE_CONFIG(ip_show)
    MODULE_CONFIG(ip_cancel_key)
    MODULE_CONFIG(ip_display_mode)
    MODULE_CONFIG(ip_color_bg)
    MODULE_CONFIG(ip_color_values)
    MODULE_CONFIG(ip_color_labels)
    MODULE_CONFIG(ip_color_bars)
    MODULE_CONFIG(ip_color_text)
    MODULE_CONFIG(ip_battery)
MODULE_CONFIGS_END()
