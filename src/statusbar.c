/**
 * Shared photo-mode status strip.
 *
 * Owns the transient-notice / persistent-error / suppression state and drives
 * the port renderer, so the strip logic is no longer spread through shoot.c.
 *
 * Layout:
 *   - this file: state, text precedence, public API, redraw scheduling;
 *   - interval.c: intervalometer state and statusbar_interval_text() (the
 *     countdown label);
 *   - platform/<model>/interval_bar.c: all framebuffer / font / palette work
 *     behind interval_bar_port_step() (450D).
 *
 * Ports without CONFIG_450D or without FEATURE_INTERVALOMETER get no-op
 * stubs, matching the previous behaviour.
 *
 * See PITFALLS 3A: transparent redraw, palette hold, background snapshot,
 * contrast colour and the red error line.
 */

#include "dryos.h"
#include "bmp.h"
#include "gui-common.h"
#include "statusbar.h"

#if defined(CONFIG_450D) && defined(FEATURE_INTERVALOMETER)

#include "interval_bar.h"

/* Notice (e.g. "Intervalometer stopped.") shown on the same bottom strip
 * instead of a Canon NotifyBox.  A zero deadline means "until replaced". */
static char     interval_bar_transient[64];
static uint32_t interval_bar_transient_until = 0;

/* Persistent error/warning line.  It has priority over the intervalometer
 * countdown and transient notices, and is drawn in red. */
static char     interval_bar_error[64];
static int      interval_bar_error_active = 0;

/* A fullscreen module page can ask the shared strip to stay out of the way.
 * The deadline makes the strip come back if the module stops refreshing. */
static int      interval_statusbar_suppressed = 0;
static uint32_t interval_statusbar_suppress_until = 0;

static int interval_bar_transient_active(void)
{
    if (!interval_bar_transient[0]) return 0;
    if (!interval_bar_transient_until) return 1; /* permanent */
    return (int32_t)(interval_bar_transient_until - (uint32_t)get_ms_clock_value()) > 0;
}

static int interval_bar_wanted(void)
{
    if (interval_bar_error_active) return 1;
    if (interval_bar_transient_active()) return 1;
    return statusbar_interval_text(0, 0);
}

/* Precedence: persistent error, then transient notice, then the intervalometer
 * label (built by shoot.c).  Only called when interval_bar_wanted() is true. */
static void interval_bar_build_text(char* buf, int size)
{
    if (interval_bar_error_active)
    {
        snprintf(buf, size, "%s", interval_bar_error);
        return;
    }

    if (interval_bar_transient_active())
    {
        snprintf(buf, size, "%s", interval_bar_transient);
        return;
    }

    statusbar_interval_text(buf, size);
}

static int interval_statusbar_suppression_active(void)
{
    if (!interval_statusbar_suppressed) return 0;
    if ((int32_t)(interval_statusbar_suppress_until -
                  (uint32_t)get_ms_clock_value()) < 0)
    {
        interval_statusbar_suppressed = 0;
        return 0;
    }
    return 1;
}

void interval_statusbar_suppress(int suppress)
{
    if (suppress)
    {
        interval_statusbar_suppressed = 1;
        interval_statusbar_suppress_until = get_ms_clock_value() + 2000;
    }
    else
    {
        interval_statusbar_suppressed = 0;
    }
}

void intervalometer_statusbar_step(int force)
{
    /* A fullscreen page may own the screen.  Keep erasing any leftover strip
     * text until it releases the suppression. */
    if (interval_statusbar_suppression_active())
    {
        if (!bmp_lock) return;
        BMP_LOCK( interval_bar_port_step("", 0, 0, 0); )
        return;
    }

    char msg[64] = "";
    int visible = interval_bar_wanted();
    if (visible)
        interval_bar_build_text(msg, sizeof(msg));

    /* the shoot task and the GUI task both call this; BMP_LOCK is recursive */
    if (!bmp_lock) return;
    BMP_LOCK( interval_bar_port_step(msg, visible, force,
                                     interval_bar_error_active); )
}

static void interval_bar_set_transient(const char* msg, int duration_ms)
{
    snprintf(interval_bar_transient, sizeof(interval_bar_transient), "%s", msg);
    interval_bar_transient_until = duration_ms > 0
        ? (uint32_t)get_ms_clock_value() + (uint32_t)duration_ms
        : 0;
}

static void interval_bar_clear_transient(void)
{
    interval_bar_transient[0] = 0;
    interval_bar_transient_until = 0;
}

static void interval_bar_set_error(const char* msg)
{
    if (!msg || !msg[0])
    {
        interval_bar_error[0] = 0;
        interval_bar_error_active = 0;
        return;
    }

    snprintf(interval_bar_error, sizeof(interval_bar_error), "%s", msg);
    interval_bar_error_active = 1;
}

/* Safe interface for modules: only updates the text and the deadline.  The
 * actual drawing is done by intervalometer_statusbar_step() from the shoot/GUI
 * tasks, so callers must not do any card or GUI work here. */
void statusbar_message(const char* msg, int duration_ms)
{
    if (!msg)
    {
        statusbar_clear();
        return;
    }

    /* The step task reads this buffer while drawing.  Serialize the update
     * so it can never copy a half-written message. */
    if (bmp_lock)
        BMP_LOCK( interval_bar_set_transient(msg, duration_ms); )
    else
        interval_bar_set_transient(msg, duration_ms);

    if (!interval_statusbar_suppression_active())
        redraw_after(1);
}

void statusbar_clear(void)
{
    if (bmp_lock)
        BMP_LOCK( interval_bar_clear_transient(); )
    else
        interval_bar_clear_transient();

    if (!interval_statusbar_suppression_active())
        redraw_after(1);
}

void statusbar_error_msg(const char* msg)
{
    if (bmp_lock)
        BMP_LOCK( interval_bar_set_error(msg); )
    else
        interval_bar_set_error(msg);

    if (!interval_statusbar_suppression_active())
        redraw_after(1);
}

void statusbar_error_clear(void)
{
    statusbar_error_msg(0);
}

#else   /* not CONFIG_450D or no FEATURE_INTERVALOMETER */

void statusbar_message(const char* msg, int duration_ms)
{
    (void)msg;
    (void)duration_ms;
}

void statusbar_clear(void)
{
}

void statusbar_error_msg(const char* msg)
{
    (void)msg;
}

void statusbar_error_clear(void)
{
}

void intervalometer_statusbar_step(int force)
{
    (void)force;
}

void interval_statusbar_suppress(int suppress)
{
    (void)suppress;
}

#endif
