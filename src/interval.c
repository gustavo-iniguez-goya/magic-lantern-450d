/*
 * Intervalometer state, progress, control and trigger state machine.
 *
 * Phase 2: the state machine, public progress/cancel API, status-line text,
 * sequence-script helper and the wait/trigger transitions live here.  shoot.c
 * keeps the menu tree and the actual capture (take_fast_pictures/hdr_shot).
 */

#include "dryos.h"
#include "bmp.h"
#include "beep.h"
#include "config.h"
#include "debug.h"
#include "fio-ml.h"
#include "fileprefix.h"
#include "gui-common.h"
#include "lens.h"
#include "module.h"
#include "notify_box.h"
#include "propvalues.h"
#include "shoot.h"
#include "statusbar.h"
#include "zebra.h"
#include "interval.h"

#include <stdio.h>
#include <string.h>

CONFIG_INT("interval.enabled", interval_enabled, 0);
CONFIG_INT("interval.trigger", interval_trigger, 0);
CONFIG_INT("interval.time", interval_time, 10);
CONFIG_INT("interval.adaptive", interval_adaptive, 0);
CONFIG_INT("interval.margin", interval_margin, 2);
CONFIG_INT("interval.start.time", interval_start_time, 3);
CONFIG_INT("interval.stop.after", interval_stop_after, 0);
CONFIG_INT("interval.scripts", interval_scripts, 0); /* 1 bash, 2 ms-dos, 3 text */

int intervalometer_running = 0;
int intervalometer_pictures_taken = 0;
int intervalometer_next_shot_time = 0;

int is_intervalometer_enabled(void)
{
    return interval_enabled;
}

int is_intervalometer_running(void)
{
    return intervalometer_running;
}

int get_interval_count(void)
{
    return intervalometer_pictures_taken;
}

int get_interval_time(void)
{
    return interval_time;
}

void set_interval_time(int seconds)
{
    interval_time = seconds;
}

/* Status strip: the intervalometer label and whether it wants the strip.
 * The strip state, precedence, drawing and public API live in
 * src/statusbar.c; the intervalometer text lives here.  buf may be NULL to
 * only query visibility. */
int statusbar_interval_text(char *buf, int size)
{
    int want = intervalometer_running ||
               (interval_enabled && interval_trigger != INTERVAL_TRIGGER_LEAVE_MENU);

    if (!want)
        return 0;

    if (!buf || size <= 0)
        return 1;

    if (intervalometer_running)
    {
        int left = intervalometer_next_shot_time - get_seconds_clock();
        if (left < 0) left = 0;

        if (interval_stop_after)
            snprintf(buf, size, "Intervalometer  %s   %d/%d",
                format_time_hours_minutes_seconds(left),
                intervalometer_pictures_taken, interval_stop_after);
        else
            snprintf(buf, size, "Intervalometer  %s   %d",
                format_time_hours_minutes_seconds(left),
                intervalometer_pictures_taken);
    }
    else if (interval_trigger == INTERVAL_TRIGGER_HALF_SHUTTER)
    {
        snprintf(buf, size, "Intervalometer: waiting for half-shutter...");
    }
    else
    {
        snprintf(buf, size, "Intervalometer: waiting for first picture...");
    }

    return 1;
}

/* Show a notice through the status-line mechanism.  On the 450D it is drawn
 * on the same transparent bottom strip as the countdown and lasts until
 * replaced (duration_ms <= 0); other cameras keep Canon's NotifyBox. */
void interval_bar_message(const char *msg, int duration_ms)
{
#if defined(CONFIG_450D) && defined(FEATURE_INTERVALOMETER)
    statusbar_message(msg, duration_ms);
#else
    NotifyBox(duration_ms > 0 ? duration_ms : 2000, "%s", msg);
#endif
}

void interval_bar_clear_message(void)
{
    statusbar_clear();
}

int get_interval_progress(struct interval_progress *out)
{
    if (!out)
        return 0;

    out->enabled = interval_enabled;
    out->running = intervalometer_running;
    out->trigger = interval_trigger;
    out->shots = intervalometer_pictures_taken;
    out->shots_total = interval_stop_after;

    if (interval_stop_after)
    {
        int remaining = interval_stop_after - intervalometer_pictures_taken;
        out->shots_remaining = remaining > 0 ? remaining : 0;
    }
    else
    {
        out->shots_remaining = -1;
    }

    int next = intervalometer_next_shot_time - get_seconds_clock();
    if (!intervalometer_running || next < 0)
        next = 0;
    out->next_shot_in = next;

    /*
     * Approximate: the next shot plus the rest of the configured interval.
     * Adaptive intervals, long exposures and bursts can push it later.
     */
    if (intervalometer_running && interval_stop_after)
    {
        if (out->shots_remaining == 0)
        {
            out->eta_seconds = 0;
        }
        else if (interval_time > 0 && out->shots_remaining > 0)
        {
            out->eta_seconds = out->next_shot_in +
                               (out->shots_remaining - 1) * interval_time;
        }
        else
        {
            out->eta_seconds = -1;
        }
    }
    else
    {
        out->eta_seconds = -1;
    }

    return 1;
}

/* Create a post script for sorting intervalometer sequences, starting from
 * file number f0 up to the current file_number. */
void interval_create_script(int f0)
{
    if (!interval_scripts) return;

    int steps = MOD(get_shooting_card()->file_number - f0 + 1, 10000);
    if (steps <= 1) return;

    char name[100];
    if (interval_scripts == 1)
    {
        snprintf(name, sizeof(name), "%s/INTERVAL.sh", get_dcim_dir());
    }
    else if (interval_scripts == 2)
    {
        snprintf(name, sizeof(name), "%s/INTERVAL.bat", get_dcim_dir());
    }
    else if (interval_scripts == 3)
    {
        snprintf(name, sizeof(name), "%s/INTERVAL.txt", get_dcim_dir());
    }
    else
    {
        return;
    }

    int append_header = !is_file(name);
    FILE *f = FIO_CreateFileOrAppend(name);

    if (!f)
    {
        bmp_printf(FONT_LARGE, 30, 30, "FIO_CreateFileOrAppend: error for %s", name);
        return;
    }

    if (interval_scripts == 1)
    {
        if (append_header)
        {
            my_fprintf(f, "#!/bin/bash \n");
        }
        my_fprintf(f, "\nmkdir INT_%04d\n", f0);
        for (int i = 0; i < steps; i++)
        {
            my_fprintf(f, "mv %s%04d.* INT_%04d\n", get_file_prefix(), MOD(f0 + i, 10000), f0);
        }
    }
    else if (interval_scripts == 2)
    {
        my_fprintf(f, "\nMD INT_%04d\n", f0);
        for (int i = 0; i < steps; i++)
        {
            my_fprintf(f, "MOVE %s%04d.* INT_%04d\n", get_file_prefix(), MOD(f0 + i, 10000), f0);
        }
    }
    else if (interval_scripts == 3)
    {
        my_fprintf(f, "\n*** New Sequence ***\n");
        for (int i = 0; i < steps; i++)
        {
            my_fprintf(f, "%s%04d.*\n", get_file_prefix(), MOD(f0 + i, 10000));
        }
    }

    FIO_CloseFile(f);
    NotifyBox(5000, "Saved %s", name);
}

void intervalometer_stop(void)
{
    if (intervalometer_running)
    {
        intervalometer_running = 0;

        /*
         * A finished/cancelled intervalometer must not re-arm itself after a
         * reboot.  Turn the configuration entry off and persist it.
         */
        if (interval_enabled)
        {
            interval_enabled = 0;
            config_save();
            ML_TRACE(2, "[ML] intervalometer finished: interval.enabled -> OFF");
        }

        ML_TRACE(2, "[ML] intervalometer_stop: pictures=%d", intervalometer_pictures_taken);
        interval_bar_message("Intervalometer stopped.", 0);
        interval_create_script(MOD(get_shooting_card()->file_number - intervalometer_pictures_taken + 1, 10000));
        //~ display_on();
    }
}

void intervalometer_cancel(void)
{
    if (intervalometer_running)
    {
        intervalometer_stop();
        return;
    }

    if (interval_enabled)
    {
        interval_enabled = 0;
        config_save();
        ML_TRACE(2, "[ML] intervalometer_cancel: waiting run disabled");
        interval_bar_message("Intervalometer cancelled.", 0);
        redraw_after(1);
    }
}

void interval_tick(void)
{
    static int prev_enabled = 0;
    int was_running = intervalometer_running;

    /* A new sequence has been armed from the menu.  Clear the permanent
     * "Intervalometer stopped." notice so the waiting message can appear
     * before the first trigger (half-shutter / take-a-pic). */
    if (interval_enabled && !prev_enabled)
        interval_bar_clear_message();
    prev_enabled = interval_enabled;

    if (interval_enabled)
    {
        if (gui_menu_shown()) /* in ML menu */
        {
            /* Leave-menu trigger: start as soon as the menu is gone.  Any
             * other trigger needs a fresh trigger after a setting change. */
            intervalometer_running = (interval_trigger == INTERVAL_TRIGGER_LEAVE_MENU);
        }
        else if (!intervalometer_running)
        {
            if (interval_trigger == INTERVAL_TRIGGER_HALF_SHUTTER)
            {
                if (get_halfshutter_pressed())
                {
                    /* Require a somewhat long press to avoid triggering on
                     * menu close. */
                    msleep(500);
                    if (get_halfshutter_pressed())
                    {
                        beep();
                        redraw();
                        intervalometer_running = 1;
                        interval_bar_clear_message();
                        while (get_halfshutter_pressed()) msleep(100);
                    }
                }
            }

            /* INTERVAL_TRIGGER_TAKE_PIC is handled by
             * interval_note_picture_taken(). */
        }
    }
    else
    {
        /* Disabled from the menu: make sure it is not running. */
        intervalometer_running = 0;
    }

    /*
     * With Canon C.Fn-9 (mirror lockup) enabled, the first release only locks
     * the mirror up and the next one can crash the camera.  LiveView is
     * unaffected, so only block photo mode.  Check after the menu is closed.
     */
    int wanted_running = intervalometer_running;
    if (wanted_running && !lv && !gui_menu_shown() && mlu_is_enabled())
    {
        intervalometer_running = 0;
        ML_TRACE(1, "[ML] intervalometer blocked: Canon C.Fn-9 mirror lockup is ON (trigger=%d)",
                 interval_trigger);
        beep();
        interval_bar_message("Mirror lockup is ON: set C.Fn-9 to 0", 0);
    }

    if (was_running != intervalometer_running)
    {
        if (intervalometer_running)
            interval_bar_clear_message();
        ML_TRACE(2, "[ML] intervalometer %s trigger=%d menu=%d hv=%d",
                 intervalometer_running ? "started" : "stopped",
                 interval_trigger, gui_menu_shown(), get_halfshutter_pressed());
    }
}

void interval_auto_start(void)
{
    /* Leave-menu trigger: arm automatically, but wait at least 15 seconds to
     * give the user a chance to turn it off. */
    if (interval_enabled && interval_trigger == INTERVAL_TRIGGER_LEAVE_MENU)
    {
        intervalometer_running = 1;
        interval_bar_clear_message();
        intervalometer_next_shot_time = get_seconds_clock() + MAX(interval_start_time, 15);
    }
}

void interval_note_picture_taken(void)
{
    /* Take-pic trigger: a normal shutter press starts the sequence. */
    if (interval_enabled && interval_trigger == INTERVAL_TRIGGER_TAKE_PIC &&
        !intervalometer_running)
    {
        intervalometer_running = 1;
        interval_bar_clear_message();
        intervalometer_pictures_taken = 1;
        int dt = get_interval_time();
        int now = get_seconds_clock();
        intervalometer_next_shot_time = COERCE(intervalometer_next_shot_time + dt, now, now + dt);
#ifdef CONFIG_MODULES
        module_exec_cbr(CBR_INTERVALOMETER);
#endif
    }
}

/* Called immediately before the capture; returns the interval in seconds. */
int interval_prepare_shot(void)
{
    int dt = get_interval_time();
    int now = get_seconds_clock();
    intervalometer_next_shot_time = COERCE(intervalometer_next_shot_time + dt, now, now + dt);
    return dt;
}

/* Called after the capture.  shots is the number of frames just taken (the
 * dt==0 fast mode takes several). */
void interval_shot_finished(int canceled, int shots, int dt)
{
    if (canceled)
    {
        ML_TRACE(2, "[ML] interval shot canceled");
        intervalometer_stop();
    }

    int now = get_seconds_clock();
    intervalometer_next_shot_time = MAX(intervalometer_next_shot_time, now);
    if (interval_adaptive && dt > 0)
        intervalometer_next_shot_time = MAX(intervalometer_next_shot_time,
                                             now + interval_margin);

    intervalometer_pictures_taken += shots;
}

/* Block until the next shot is due.  Returns 1 when the capture should run,
 * 0 when the sequence stopped or the user took over. */
int interval_wait_for_shot(void)
{
    if (!intervalometer_running)
        return 0;

    int start_clock = get_seconds_clock();
    int display_turned_off = 0;

    msleep(20);
    while (intervalometer_next_shot_time - get_seconds_clock() > 0 &&
           !ml_shutdown_requested)
    {
        int dt = get_interval_time();
        msleep(dt < 5 ? 20 : 300);

        interval_tick();
        if (!intervalometer_running) break;

        if (gui_menu_shown() || get_halfshutter_pressed())
        {
            wait_till_next_second();

            if (intervalometer_pictures_taken == 0)
            {
                intervalometer_next_shot_time =
                    get_seconds_clock() + MAX(interval_start_time, 1);
            }
            else
            {
                intervalometer_next_shot_time++;
                if (!gui_menu_shown()) beep();
            }
            continue;
        }

        intervalometer_statusbar_step(0);

        if (interval_stop_after &&
            intervalometer_pictures_taken >= interval_stop_after)
            intervalometer_stop();

        if (PLAY_MODE && (get_seconds_clock() - start_clock) >= image_review_time)
            exit_play_qr_mode();

        if (lens_info.job_state == 0 && liveview_display_idle() &&
            intervalometer_running && !display_turned_off)
        {
            idle_force_powersave_now();
            display_turned_off = 1; /* only once per picture */
        }
    }

    if (interval_stop_after &&
        intervalometer_pictures_taken >= interval_stop_after)
        intervalometer_stop();

    if (PLAY_MODE) exit_play_qr_mode();

    if (!intervalometer_running) return 0;
    if (gui_menu_shown() || get_halfshutter_pressed()) return 0;
    return 1;
}

void interval_idle_reset(void)
{
    if (intervalometer_pictures_taken)
    {
        interval_create_script(MOD(get_shooting_card()->file_number -
                                   intervalometer_pictures_taken + 1, 10000));
    }
    intervalometer_pictures_taken = 0;
    intervalometer_next_shot_time = get_seconds_clock() + MAX(interval_start_time, 1);
}
