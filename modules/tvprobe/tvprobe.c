/**
 * tvprobe - read and carefully poke Canon exposure properties on the 450D.
 *
 * Investigation tool only.  It is intentionally small and does not touch
 * raw NVRAM or the ROM.
 *
 * The write path calls Canon's _prop_request_change() directly, because the
 * ML prop_request_change() wrapper is compiled out on this port.  The value
 * and length used for the write are taken from prop_get_value(), not
 * hardcoded.  PROP_SHUTTER, PROP_APERTURE and PROP_ISO are runtime AE
 * properties and are not in the persistent "SaveSlaveProperty" table, but
 * the original values are restored anyway.
 *
 * Tv is the verified path.  ISO and aperture use the same Canon request
 * handler in the live property table (0xFFC37734), so this module lets us
 * test them while keeping the writes limited to known values.
 *
 * The Prop probe tests the runtime picture-style and JPEG-quality properties
 * with the same direct write path.  The persistent 0x0206xxxx picture-style
 * settings are read only.
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <property.h>
#include <propvalues.h>
#include <lens.h>
#include <shoot.h>
#include <fio-ml.h>
#include <gui-common.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>

/* Canon property request entry point (not exported to modules). */
#define TV_PROP_REQUEST_CHANGE 0xFFC353ACu

#define TV_LOG_NAME "ML/LOGS/TVPROBE.LOG"

typedef void (*tv_prop_change_t)(unsigned property, const void *addr,
                                 unsigned len);

static volatile int tv_busy;

/* Last value captured by "Read current Tv" or "Toggle A/B". */
static uint32_t tv_a;
static uint32_t tv_b;
static size_t tv_len;
static int tv_have_a;

/* ISO and aperture baselines, captured independently. */
static uint32_t tv_iso_a;
static uint32_t tv_iso_b;
static size_t tv_iso_len;
static int tv_have_iso_a;

static uint32_t tv_av_a;
static uint32_t tv_av_b;
static size_t tv_av_len;
static int tv_have_av_a;

/* Remote bulb probe.  Set while the probe believes an exposure may be open;
 * tv_leave() and the watchdog use it to send a final "bulb end" command. */
static volatile int tv_bulb_active;
static volatile int tv_af_disabled;

/* Optional trace of Canon's bulb-time property (0x80030025), which drives
 * the on-screen timer.  Samples are kept in RAM and flushed after the end
 * command, so there is no card I/O while the shutter is open. */
#define TV_BULB_TRACE_MAX 128
static uint16_t tv_bulb_trace_t[TV_BULB_TRACE_MAX];
static uint32_t tv_bulb_trace_v[TV_BULB_TRACE_MAX];
static int tv_bulb_trace_n;

/* 450D ISO raw values for full stops.  The MPU may accept more, but the
 * probe deliberately sticks to the known set; ISO 50 (raw 64) and ISO 3200
 * (raw 112) have separate explicit test actions. */
static const uint32_t tv_iso_known[] = {
    72, 75, 77, 80, 83, 85, 88, 91, 93, 96, 99, 101, 104
};

/* Aperture raw values for full stops, f/2.8 ... f/32.  They are filtered
 * against lens_info.raw_aperture_min/max before being written. */
static const uint32_t tv_av_stops[] = { 32, 40, 48, 56, 64, 72, 80, 88 };

extern int prop_get_value(unsigned property, void **addr, size_t *len);

static const char *tv_drive(void)
{
    struct card_info *card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

/* Write every line immediately.  A property probe can hang, so a buffered
 * log would be lost with the battery.  Card I/O is skipped while the ML menu
 * is open, to avoid the menu->shooting transition race. */
static void tv_logf(const char *fmt, ...)
{
    char line[256];
    char path[48];

    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    if (n < 0)
        return;
    if (n > (int)sizeof(line) - 1)
        n = sizeof(line) - 1;

    printf("[TVPROBE] %s\n", line);

    if (gui_menu_shown())
        return;

    int p = snprintf(path, sizeof(path), "%s:/%s", tv_drive(), TV_LOG_NAME);
    if (p <= 0 || p >= (int)sizeof(path))
        return;

    FILE *f = FIO_CreateFileOrAppend(path);
    if (!f)
        return;

    FIO_WriteFile(f, line, n);
    FIO_WriteFile(f, "\n", 1);
    FIO_CloseFile(f);
}

/* run_in_separate_task() closes the menu and starts the task.  Give Canon
 * time to finish the menu close and any pending card I/O before the first
 * log write or property access. */
static int tv_enter(void)
{
    if (tv_busy)
    {
        tv_logf("busy; wait for the previous probe to finish");
        return 0;
    }
    tv_busy = 1;

    msleep(1200);
    for (int i = 0; i < 30; i++)
    {
        if (!gui_menu_shown() && !PLAY_MODE)
            return 1;
        msleep(100);
    }

    tv_logf("aborted: GUI did not become idle (menu=%d play=%d)",
            gui_menu_shown(), PLAY_MODE);
    tv_busy = 0;
    return 0;
}

static void tv_bulb_safety_end(void);

static void tv_leave(void)
{
    tv_bulb_safety_end();

    if (tv_af_disabled)
    {
        lens_cleanup_af();
        tv_af_disabled = 0;
    }

    tv_busy = 0;
}

static int tv_read_prop(unsigned prop, uint32_t *out, size_t *out_len)
{
    void *p = 0;
    size_t len = 0;
    int err = prop_get_value(prop, &p, &len);

    if (err || !p || len == 0 || len > 4)
        return -1;

    uint32_t v = 0;
    memcpy(&v, p, len);
    *out = v;
    *out_len = len;
    return 0;
}

static void tv_log_prop(const char *name, unsigned prop)
{
    void *p = 0;
    size_t len = 0;
    int err = prop_get_value(prop, &p, &len);

    if (err || !p)
    {
        tv_logf("%s: prop=%08x read err=%d", name, prop, err);
        return;
    }

    uint32_t v = 0;
    memcpy(&v, p, MIN(len, 4));

    char hex[24];
    int off = 0;
    hex[0] = 0;
    for (unsigned i = 0; i < len && i < 4; i++)
        off += snprintf(hex + off, sizeof(hex) - off, "%02x",
                        ((const uint8_t *)p)[i]);

    tv_logf("%s: prop=%08x len=%d raw=%d hex=%s",
            name, prop, (int)len, (int)v, hex);
}

static uint32_t tv_pick_alt(uint32_t cur)
{
    uint32_t alt;

    /* One EV (8 raw units) away, clamped to the 450D range. */
    if (cur + 8 <= FASTEST_SHUTTER_SPEED_RAW)
        alt = cur + 8;
    else if (cur >= SHUTTER_MIN + 8)
        alt = cur - 8;
    else
        alt = cur + 8;

    if (alt < SHUTTER_MIN)
        alt = SHUTTER_MIN;
    if (alt > FASTEST_SHUTTER_SPEED_RAW)
        alt = FASTEST_SHUTTER_SPEED_RAW;

    if (alt == cur)
        alt = (cur > SHUTTER_MIN) ? cur - 1 : cur + 1;

    return alt;
}

static int tv_raw_valid(uint32_t raw)
{
    return raw >= SHUTTER_MIN && raw <= FASTEST_SHUTTER_SPEED_RAW;
}

static void tv_format_av(char *buf, size_t size, uint32_t raw)
{
    /* Use ASCII "f/" in the text log.  lens_format_aperture() returns the
     * Canon font glyph 0x81 (SYM_F_SLASH), which is correct on screen but
     * looks like a stray byte in TVPROBE.LOG. */
    int f = RAW2VALUE(aperture, raw);

    if (f < 100)
        snprintf(buf, size, "f/%d.%d", f / 10, f % 10);
    else
        snprintf(buf, size, "f/%d", f / 10);
}

static void tv_log_all(void)
{
    char fav[16], fmin[16], fmax[16];
    tv_format_av(fav, sizeof(fav), lens_info.raw_aperture);
    tv_format_av(fmin, sizeof(fmin), lens_info.raw_aperture_min);
    tv_format_av(fmax, sizeof(fmax), lens_info.raw_aperture_max);

    tv_logf("mode=%d (%s) lens_raw_shutter=%d lens_ms=%d",
            shooting_mode,
            get_shootmode_name(shooting_mode),
            (int)lens_info.raw_shutter,
            raw2shutter_ms(lens_info.raw_shutter));

    tv_logf("lens: name=%s raw_iso=%d (%d) raw_av=%d (%s) av_min=%d (%s) av_max=%d (%s)",
            lens_info.name,
            (int)lens_info.raw_iso, raw2iso(lens_info.raw_iso),
            (int)lens_info.raw_aperture, fav,
            (int)lens_info.raw_aperture_min, fmin,
            (int)lens_info.raw_aperture_max, fmax);

    tv_log_prop("shutter", PROP_SHUTTER);
    tv_log_prop("shutter_auto", PROP_SHUTTER_AUTO);
    tv_log_prop("aperture", PROP_APERTURE);
    tv_log_prop("aperture_auto", PROP_APERTURE_AUTO);
    tv_log_prop("aperture3", PROP_APERTURE3);
    tv_log_prop("iso", PROP_ISO);
    tv_log_prop("iso_auto", PROP_ISO_AUTO);
#ifndef CONFIG_NO_AUTO_ISO_LIMITS
    tv_log_prop("auto_iso_range", PROP_AUTO_ISO_RANGE);
#endif
    tv_log_prop("shutter_range", PROP_SHUTTER_RANGE);
    tv_log_prop("drive", PROP_DRIVE);
}

static int tv_change_prop(unsigned prop, uint32_t raw, size_t len)
{
    if (len == 0 || len > 4)
    {
        tv_logf("write aborted: prop=%08x bad len=%d", prop, (int)len);
        return -1;
    }

    tv_prop_change_t change = (tv_prop_change_t)TV_PROP_REQUEST_CHANGE;
    uint32_t v = raw;

    change(prop, &v, len);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* remote bulb probe                                                         */
/* ------------------------------------------------------------------------- */

static void tv_readback(const char *tag);

static size_t tv_prop_len_or(unsigned prop, size_t fallback)
{
    void *p = 0;
    size_t len = 0;

    if (prop_get_value(prop, &p, &len) == 0 && len > 0 && len <= 4)
        return len;
    return fallback;
}

static int tv_bulb_write_prop(unsigned prop, uint32_t value, const char *what)
{
    size_t len = tv_prop_len_or(prop, 4);
    tv_logf("bulb: write %s prop=%08x value=%d len=%d",
            what, prop, (int)value, (int)len);
    return tv_change_prop(prop, value, len);
}

static void tv_bulb_safety_end(void)
{
    if (!tv_bulb_active)
        return;

    tv_logf("bulb: safety end");
    tv_bulb_write_prop(PROP_REMOTE_BULB_RELEASE_END, 1, "safety end");
    tv_bulb_active = 0;
}

static void tv_bulb_state(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== bulb state ===");
    tv_log_all();
    tv_logf("bulb: mode=%d (%s) is_bulb=%d",
            shooting_mode, get_shootmode_name(shooting_mode), is_bulb_mode());
    tv_log_prop("bulb_start", PROP_REMOTE_BULB_RELEASE_START);
    tv_log_prop("bulb_end", PROP_REMOTE_BULB_RELEASE_END);
    tv_log_prop("remote_release", PROP_REMOTE_RELEASE);
    tv_leave();
}

static void tv_bulb_tv12(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== bulb: Tv=12 write/restore ===");

    uint32_t orig = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_SHUTTER, &orig, &len) != 0)
    {
        tv_logf("read failed; no write");
        tv_leave();
        return;
    }
    if (len == 0 || len > 4)
        len = 4;

    tv_logf("before: raw=%d ms=%d", (int)orig, raw2shutter_ms(orig));
    tv_logf("write Tv=%d (SHUTTER_BULB)", SHUTTER_BULB);
    tv_change_prop(PROP_SHUTTER, SHUTTER_BULB, len);
    msleep(500);
    tv_readback("after Tv=12");
    tv_logf("bulb: is_bulb=%d mode=%s",
            is_bulb_mode(), get_shootmode_name(shooting_mode));

    if (orig)
    {
        tv_logf("restore Tv=%d", (int)orig);
        tv_change_prop(PROP_SHUTTER, orig, len);
        msleep(500);
        tv_readback("after restore");
    }
    else
    {
        tv_logf("original Tv was 0; not restoring");
    }

    tv_leave();
}

static void tv_bulb_end_only(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== bulb: end-only ===");
    tv_bulb_write_prop(PROP_REMOTE_BULB_RELEASE_END, 1, "end");
    tv_bulb_active = 0;
    msleep(300);
    tv_log_prop("bulb_end", PROP_REMOTE_BULB_RELEASE_END);
    tv_leave();
}

static void tv_bulb_watchdog(void *arg)
{
    int timeout = (int)(intptr_t)arg;

    msleep(timeout);
    if (tv_bulb_active)
    {
        tv_logf("bulb: watchdog end after %d ms", timeout);
        tv_bulb_write_prop(PROP_REMOTE_BULB_RELEASE_END, 1, "watchdog end");
        tv_bulb_active = 0;
    }
}

static int tv_bulb_read_time(uint32_t *out)
{
    void *p = 0;
    size_t len = 0;

    if (prop_get_value(0x80030025, &p, &len) != 0 || !p ||
        len == 0 || len > 4)
        return 0;

    uint32_t v = 0;
    memcpy(&v, p, len);
    *out = v;
    return 1;
}

/* Canon's bulb-time property goes to 0 when the start command is accepted
 * and to 1 when the shutter is actually open.  Wait for that 0 -> 1 edge. */
static int tv_bulb_wait_open(int timeout_ms)
{
    uint32_t t0 = get_ms_clock_value();
    int seen_zero = 0;

    while ((int)(get_ms_clock_value() - t0) < timeout_ms)
    {
        uint32_t v = 0;
        if (tv_bulb_read_time(&v))
        {
            if (v == 0)
                seen_zero = 1;
            if (seen_zero && v >= 1)
                return (int)(get_ms_clock_value() - t0);
        }
        msleep(20);
    }
    return -1;
}

/* Wait until the bulb-time counter reaches the requested whole second.
 * The counter starts at 0 when the shutter opens and increments once per
 * second, so waiting for N gives an exposure of about N seconds. */
static int tv_bulb_wait_count(int target, int timeout_ms)
{
    uint32_t t0 = get_ms_clock_value();
    int seen_zero = 0;

    while ((int)(get_ms_clock_value() - t0) < timeout_ms)
    {
        uint32_t v = 0;
        if (tv_bulb_read_time(&v))
        {
            if (v == 0)
                seen_zero = 1;
            if (seen_zero && (int)v >= target)
                return (int)(get_ms_clock_value() - t0);
        }
        msleep(20);
    }
    return -1;
}

static void tv_bulb_exposure(int preroll_ms, int duration_ms, int trace)
{
    if (!tv_enter())
        return;

    tv_logf("=== bulb exposure: pre=%d ms duration=%d ms ===",
            preroll_ms, duration_ms);
    tv_log_all();
    tv_logf("bulb: mode=%d (%s) is_bulb=%d",
            shooting_mode, get_shootmode_name(shooting_mode), is_bulb_mode());

    uint32_t orig = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_SHUTTER, &orig, &len) != 0)
    {
        tv_logf("read failed; no exposure");
        tv_leave();
        return;
    }
    if (len == 0 || len > 4)
        len = 4;

    int fn0 = get_shooting_card()->file_number;
    tv_logf("before: fn=%d raw_tv=%d ms=%d",
            fn0, (int)orig, raw2shutter_ms(orig));

    /* Make sure a previous unfinished start cannot keep the shutter open. */
    tv_bulb_write_prop(PROP_REMOTE_BULB_RELEASE_END, 1, "pre-end");
    msleep(100);

    tv_logf("write Tv=%d (SHUTTER_BULB)", SHUTTER_BULB);
    tv_change_prop(PROP_SHUTTER, SHUTTER_BULB, len);
    msleep(500);
    tv_readback("after Tv=12");

    if (!is_bulb_mode())
    {
        tv_logf("bulb: camera did not enter bulb mode; no start sent");
        if (orig)
        {
            tv_change_prop(PROP_SHUTTER, orig, len);
            msleep(500);
        }
        tv_leave();
        return;
    }

    tv_logf("bulb: disabling AF before the exposure");
    lens_setup_af(AF_DISABLE);
    tv_af_disabled = 1;
    msleep(100);

    tv_bulb_active = 1;
    int wd_ms;
    if (preroll_ms == -2)
        wd_ms = (duration_ms / 1000 + 4) * 1000;
    else if (preroll_ms < 0)
        wd_ms = duration_ms + 6000;
    else
        wd_ms = preroll_ms + duration_ms + 3000;

    struct task *wd = task_create("tv_bulb_wd", 0x1e, 0x1000,
                                  (void *)tv_bulb_watchdog,
                                  (void *)wd_ms);
    if (!wd)
        tv_logf("bulb: watchdog task_create failed");

    uint32_t t0 = get_ms_clock_value();
    tv_bulb_write_prop(PROP_REMOTE_BULB_RELEASE_START, 1, "start");

    uint32_t t1;
    int open_ok = 1;
    if (trace)
    {
        tv_bulb_trace_n = 0;
        uint32_t total = preroll_ms + duration_ms;
        uint32_t start = get_ms_clock_value();
        while ((int)(get_ms_clock_value() - start) < (int)total)
        {
            void *p = 0;
            size_t l = 0;
            uint32_t v = 0;
            if (prop_get_value(0x80030025, &p, &l) == 0 && p && l > 0 && l <= 4)
            {
                memcpy(&v, p, l);
                if (tv_bulb_trace_n < TV_BULB_TRACE_MAX)
                {
                    tv_bulb_trace_t[tv_bulb_trace_n] =
                        get_ms_clock_value() - start;
                    tv_bulb_trace_v[tv_bulb_trace_n] = v;
                    tv_bulb_trace_n++;
                }
            }
            msleep(50);
        }
        t1 = start + preroll_ms;
    }
    else if (preroll_ms == -2)
    {
        int target = duration_ms / 1000;
        int count_ms = tv_bulb_wait_count(target, (target + 3) * 1000);
        t1 = get_ms_clock_value();
        if (count_ms < 0)
        {
            tv_logf("bulb: counter target %d not reached; aborting", target);
            open_ok = 0;
        }
        else
        {
            tv_logf("bulb: counter reached %d after %d ms", target, count_ms);
            open_ok = 0; /* the count wait is the exposure */
        }
    }
    else if (preroll_ms < 0)
    {
        int open_ms = tv_bulb_wait_open(3000);
        t1 = get_ms_clock_value();
        if (open_ms < 0)
        {
            tv_logf("bulb: shutter-open not detected; aborting exposure");
            open_ok = 0;
        }
        else
        {
            tv_logf("bulb: shutter open detected after %d ms", open_ms);
        }
    }
    else
    {
        msleep(preroll_ms);
        t1 = get_ms_clock_value();
    }

    if (open_ok)
        msleep(duration_ms);

    tv_bulb_write_prop(PROP_REMOTE_BULB_RELEASE_END, 1, "end");
    uint32_t t2 = get_ms_clock_value();
    tv_bulb_active = 0;
    tv_logf("bulb: start->pre=%d ms, pre->end=%d ms, start->end=%d ms",
            (int)(t1 - t0), (int)(t2 - t1), (int)(t2 - t0));

    /* Wait for the camera to finish writing before touching the card. */
    for (int i = 0; i < 100; i++)
    {
        if (lens_info.job_state == 0)
            break;
        msleep(100);
    }
    msleep(500);

    int fn1 = get_shooting_card()->file_number;
    tv_logf("after: fn=%d delta=%d js=%d",
            fn1, (fn1 - fn0 + 10000) % 10000, lens_info.job_state);

    if (trace)
    {
        tv_logf("bulb: trace 0x80030025 samples=%d", tv_bulb_trace_n);
        for (int i = 0; i < tv_bulb_trace_n; i++)
        {
            tv_logf("bulb: trace t=%d ms v=%d",
                    (int)tv_bulb_trace_t[i], (int)tv_bulb_trace_v[i]);
        }
    }

    if (orig)
    {
        tv_logf("restore Tv=%d", (int)orig);
        tv_change_prop(PROP_SHUTTER, orig, len);
        msleep(500);
        tv_readback("after restore");
    }

    tv_leave();
}

static void tv_bulb_300ms(void) { tv_bulb_exposure(0, 300, 0); }
static void tv_bulb_1s(void)   { tv_bulb_exposure(0, 1000, 0); }
static void tv_bulb_2s(void)   { tv_bulb_exposure(0, 2000, 0); }
static void tv_bulb_5s(void)   { tv_bulb_exposure(0, 5000, 0); }

/* The 450D opens the shutter about 1 s after the remote start command.
 * These actions wait that second before counting the exposure. */
static void tv_bulb_1s_pre(void) { tv_bulb_exposure(1000, 1000, 0); }
static void tv_bulb_2s_pre(void) { tv_bulb_exposure(1000, 2000, 0); }
static void tv_bulb_5s_pre(void) { tv_bulb_exposure(1000, 5000, 0); }

/* Trace Canon's bulb-time property during a 3 s exposure. */
static void tv_bulb_trace(void) { tv_bulb_exposure(0, 3000, 1); }

/* Wait for 0x80030025 to report the shutter open, then count the exposure. */
static void tv_bulb_1s_open(void) { tv_bulb_exposure(-1, 1000, 0); }
static void tv_bulb_2s_open(void) { tv_bulb_exposure(-1, 2000, 0); }
static void tv_bulb_5s_open(void) { tv_bulb_exposure(-1, 5000, 0); }

/* Wait until the bulb-time counter reaches the requested whole second. */
static void tv_bulb_1s_count(void) { tv_bulb_exposure(-2, 1000, 0); }
static void tv_bulb_2s_count(void) { tv_bulb_exposure(-2, 2000, 0); }
static void tv_bulb_5s_count(void) { tv_bulb_exposure(-2, 5000, 0); }

/* ------------------------------------------------------------------------- */
/* meter probe                                                               */
/* ------------------------------------------------------------------------- */

static void tv_meter_state(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== meter state ===");
    tv_log_all();
    tv_logf("meter: mode=%d (%s) gui=%d js=%d hs=%d",
            shooting_mode, get_shootmode_name(shooting_mode),
            gui_state, lens_info.job_state, get_halfshutter_pressed());
    tv_log_prop("ae", PROP_AE);
    tv_log_prop("bv", PROP_BV);
    tv_log_prop("lv_bv", PROP_LV_BV);
    tv_log_prop("shutter_auto", PROP_SHUTTER_AUTO);
    tv_log_prop("iso_auto", PROP_ISO_AUTO);
    tv_log_prop("aperture_auto", PROP_APERTURE_AUTO);
    tv_logf("meter: lens ae=%d tv=%d iso=%d av=%d",
            lens_info.ae, lens_info.raw_shutter,
            lens_info.raw_iso, lens_info.raw_aperture);
    tv_leave();
}

static void tv_meter_sample(int use_fake)
{
    if (!tv_enter())
        return;

    tv_logf("=== meter sample 5 s (%s) ===",
            use_fake ? "fake half-shutter" : "hold half-shutter");

    if (use_fake)
    {
        fake_simple_button(BGMT_PRESS_HALFSHUTTER);
        msleep(300);
        tv_logf("meter: after fake half-shutter, hs=%d",
                get_halfshutter_pressed());
    }
    else
    {
        tv_logf("meter: hold the shutter halfway now");
        msleep(2000);
    }

    for (int i = 0; i < 25; i++)
    {
        uint32_t ae = 0, bv = 0, ta = 0, ia = 0, aa = 0;
        size_t len = 0;

        tv_read_prop(PROP_AE, &ae, &len);
        tv_read_prop(PROP_BV, &bv, &len);
        tv_read_prop(PROP_SHUTTER_AUTO, &ta, &len);
        tv_read_prop(PROP_ISO_AUTO, &ia, &len);
        tv_read_prop(PROP_APERTURE_AUTO, &aa, &len);

        tv_logf("meter: t=%d ae=%d bv=%d ta=%d ia=%d aa=%d lens_ae=%d tv=%d iso=%d av=%d hs=%d",
                i * 200, (int)(int8_t)ae, (int)bv, (int)ta, (int)ia, (int)aa,
                lens_info.ae, lens_info.raw_shutter,
                lens_info.raw_iso, lens_info.raw_aperture,
                get_halfshutter_pressed());
        msleep(200);
    }

    if (use_fake)
        fake_simple_button(BGMT_UNPRESS_HALFSHUTTER);

    tv_leave();
}

static void tv_meter_sample_fake(void)   { tv_meter_sample(1); }
static void tv_meter_sample_manual(void) { tv_meter_sample(0); }

/* ------------------------------------------------------------------------- */
/* shooting-mode probe                                                       */
/* ------------------------------------------------------------------------- */

static int tv_mode_saved = -1;

static int tv_mode_read(void)
{
    uint32_t v = 0;
    size_t len = 0;

    if (tv_read_prop(PROP_SHOOTING_MODE, &v, &len) != 0)
        return -1;
    return (int)v;
}

static int tv_mode_write(int mode)
{
    size_t len = tv_prop_len_or(PROP_SHOOTING_MODE, 4);

    tv_logf("mode: write %d (%s) prop=%08x len=%d",
            mode, get_shootmode_name(mode),
            PROP_SHOOTING_MODE, (int)len);
    tv_change_prop(PROP_SHOOTING_MODE, mode, len);

    for (int i = 0; i < 40; i++)
    {
        if (tv_mode_read() == mode)
            return 1;
        msleep(50);
    }
    return 0;
}

static void tv_mode_state(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== mode state ===");
    int cur = tv_mode_read();
    tv_mode_saved = cur;
    tv_logf("mode: prop=%d shooting_mode=%d (%s) lv=%d gui=%d",
            cur, shooting_mode, get_shootmode_name(shooting_mode),
            lv, gui_state);
    tv_leave();
}

static void tv_mode_toggle(void)
{
    if (!tv_enter())
        return;

    int cur = tv_mode_read();
    if (cur < 0)
    {
        tv_logf("mode: read failed; no write");
        tv_leave();
        return;
    }

    tv_mode_saved = cur;
    int target = (cur == SHOOTMODE_M) ? SHOOTMODE_AV : SHOOTMODE_M;

    tv_logf("=== mode toggle: %d -> %d ===", cur, target);
    int ok = tv_mode_write(target);
    msleep(1000);
    tv_logf("mode: after target ok=%d prop=%d shooting_mode=%d (%s)",
            ok, tv_mode_read(), shooting_mode,
            get_shootmode_name(shooting_mode));

    tv_logf("mode: restore %d", cur);
    ok = tv_mode_write(cur);
    msleep(1000);
    tv_logf("mode: after restore ok=%d prop=%d shooting_mode=%d (%s)",
            ok, tv_mode_read(), shooting_mode,
            get_shootmode_name(shooting_mode));

    tv_leave();
}

static void tv_mode_restore(void)
{
    if (!tv_enter())
        return;

    if (tv_mode_saved < 0)
    {
        tv_logf("mode: nothing saved");
        tv_leave();
        return;
    }

    tv_logf("=== mode restore: %d ===", tv_mode_saved);
    int ok = tv_mode_write(tv_mode_saved);
    msleep(1000);
    tv_logf("mode: after restore ok=%d prop=%d shooting_mode=%d (%s)",
            ok, tv_mode_read(), shooting_mode,
            get_shootmode_name(shooting_mode));
    tv_leave();
}

/* ------------------------------------------------------------------------- */
/* picture style / JPEG quality probe                                        */
/* ------------------------------------------------------------------------- */

static int tv_picstyle_saved_ok;
static uint32_t tv_picstyle_saved;
static size_t tv_picstyle_saved_len;

static int tv_quality_saved_ok;
static uint32_t tv_quality_saved;
static size_t tv_quality_saved_len;
static int tv_quality2_saved_ok;
static uint32_t tv_quality2_saved;
static size_t tv_quality2_saved_len;
static int tv_quality3_saved_ok;
static uint32_t tv_quality3_saved;
static size_t tv_quality3_saved_len;

static const struct
{
    const char *name;
    unsigned prop;
}
tv_picstyle_settings_props[] =
{
    { "standard",  PROP_PICSTYLE_SETTINGS_STANDARD  },
    { "portrait",  PROP_PICSTYLE_SETTINGS_PORTRAIT  },
    { "landscape", PROP_PICSTYLE_SETTINGS_LANDSCAPE },
    { "neutral",   PROP_PICSTYLE_SETTINGS_NEUTRAL   },
    { "faithful",  PROP_PICSTYLE_SETTINGS_FAITHFUL  },
    { "monochrome",PROP_PICSTYLE_SETTINGS_MONOCHROME},
    { "user1",     PROP_PICSTYLE_SETTINGS_USERDEF1  },
    { "user2",     PROP_PICSTYLE_SETTINGS_USERDEF2  },
    { "user3",     PROP_PICSTYLE_SETTINGS_USERDEF3  },
};

static const char *tv_picstyle_name(uint32_t raw)
{
    switch (raw)
    {
        case 0x81: return "Standard";
        case 0x82: return "Portrait";
        case 0x83: return "Landscape";
        case 0x84: return "Neutral";
        case 0x85: return "Faithful";
        case 0x86: return "Monochrome";
        case 0x87: return "Auto";
        case 0x21: return "User 1";
        case 0x22: return "User 2";
        case 0x23: return "User 3";
    }
    return "Unknown";
}

static const char *tv_quality_name(uint32_t raw)
{
    switch (raw)
    {
        case PICQ_LARGE_FINE:   return "L Fine";
        case PICQ_LARGE_COARSE: return "L Normal";
        case PICQ_MED_FINE:     return "M Fine";
        case PICQ_MED_COARSE:   return "M Normal";
        case PICQ_SMALL_FINE:   return "S Fine";
        case PICQ_SMALL_COARSE: return "S Normal";
    }
    return "other";
}

static void tv_hex_string(const uint8_t *p, size_t len,
                          char *out, size_t outlen)
{
    size_t off = 0;

    if (outlen == 0)
        return;
    out[0] = 0;

    for (size_t i = 0; i < len && off + 3 < outlen; i++)
        off += snprintf(out + off, outlen - off, "%02x", p[i]);
}

static int tv_read_blob(unsigned prop, const uint8_t **out, size_t *out_len)
{
    void *p = 0;
    size_t len = 0;

    if (prop_get_value(prop, &p, &len) != 0 || !p || len == 0)
        return -1;

    *out = (const uint8_t *)p;
    *out_len = len;
    return 0;
}

static int tv_read_style(uint32_t *raw, size_t *len)
{
    return tv_read_prop(PROP_PICTURE_STYLE, raw, len);
}

static int tv_read_quality(unsigned prop, uint32_t *raw, size_t *len)
{
    return tv_read_prop(prop, raw, len);
}

static int tv_write_u32(unsigned prop, uint32_t raw, size_t len,
                        const char *what)
{
    if (len == 0 || len > 4)
    {
        tv_logf("%s: bad len=%d; no write", what, (int)len);
        return 0;
    }

    if (lv || RECORDING)
    {
        tv_logf("%s: lv=%d rec=%d; no write", what, lv, RECORDING);
        return 0;
    }

    tv_logf("%s: write prop=%08x raw=0x%x len=%d",
            what, prop, (unsigned)raw, (int)len);
    return tv_change_prop(prop, raw, len) == 0;
}

static int tv_wait_style(uint32_t want)
{
    for (int i = 0; i < 20; i++)
    {
        uint32_t cur = 0;
        size_t len = 0;

        if (tv_read_style(&cur, &len) == 0 && cur == want)
            return 1;
        msleep(50);
    }
    return 0;
}

static int tv_wait_quality_prop(unsigned prop, uint32_t want)
{
    for (int i = 0; i < 20; i++)
    {
        uint32_t cur = 0;
        size_t len = 0;

        if (tv_read_quality(prop, &cur, &len) == 0 && cur == want)
            return 1;
        msleep(50);
    }
    return 0;
}

static int tv_wait_quality(uint32_t want)
{
    return tv_wait_quality_prop(PROP_PIC_QUALITY, want);
}

static void tv_log_style(const char *tag)
{
    uint32_t raw = 0;
    size_t len = 0;

    if (tv_read_style(&raw, &len) != 0)
    {
        tv_logf("%s: picture style read failed", tag);
        return;
    }

    tv_logf("%s: picture style prop=%08x raw=0x%x (%s) len=%d lens=0x%x (%s)",
            tag, PROP_PICTURE_STYLE, (unsigned)raw, tv_picstyle_name(raw),
            (int)len, (unsigned)lens_info.raw_picstyle,
            tv_picstyle_name(lens_info.raw_picstyle));
}

static void tv_log_quality(const char *tag, unsigned prop)
{
    uint32_t raw = 0;
    size_t len = 0;

    if (tv_read_quality(prop, &raw, &len) != 0)
    {
        tv_logf("%s: quality prop=%08x read failed", tag, prop);
        return;
    }

    tv_logf("%s: quality prop=%08x raw=0x%08x (%s) len=%d global=0x%08x",
            tag, prop, (unsigned)raw, tv_quality_name(raw), (int)len,
            (unsigned)pic_quality);
}

static void tv_log_style_settings(void)
{
    for (unsigned i = 0; i < COUNT(tv_picstyle_settings_props); i++)
    {
        unsigned prop = tv_picstyle_settings_props[i].prop;
        const uint8_t *p = 0;
        size_t len = 0;

        if (tv_read_blob(prop, &p, &len) != 0)
        {
            tv_logf("settings(%s): prop=%08x read failed",
                    tv_picstyle_settings_props[i].name, prop);
            continue;
        }

        char hex[96];
        tv_hex_string(p, len, hex, sizeof(hex));

        if (len >= 16)
        {
            int32_t contrast = 0, saturation = 0, color_tone = 0;
            uint32_t sharpness = 0, off10 = 0, off14 = 0;

            memcpy(&contrast,   p + 0,  4);
            memcpy(&sharpness,  p + 4,  4);
            memcpy(&saturation, p + 8,  4);
            memcpy(&color_tone, p + 12, 4);
            if (len >= 24)
            {
                memcpy(&off10, p + 16, 4);
                memcpy(&off14, p + 20, 4);
            }

            tv_logf("settings(%s): prop=%08x len=%d contrast=%d sharpness=%d saturation=%d tone=%d off10=%08x off14=%08x",
                    tv_picstyle_settings_props[i].name, prop, (int)len,
                    (int)contrast, (int)sharpness, (int)saturation,
                    (int)color_tone, (unsigned)off10, (unsigned)off14);
        }

        tv_logf("settings(%s): hex=%s",
                tv_picstyle_settings_props[i].name, hex);
    }
}

static void tv_picture_state(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== picture props state ===");

    uint32_t raw = 0;
    size_t len = 0;
    if (tv_read_style(&raw, &len) == 0)
    {
        tv_picstyle_saved = raw;
        tv_picstyle_saved_len = len;
        tv_picstyle_saved_ok = 1;
    }

    uint32_t q = 0;
    size_t qlen = 0;
    if (tv_read_quality(PROP_PIC_QUALITY, &q, &qlen) == 0)
    {
        tv_quality_saved = q;
        tv_quality_saved_len = qlen;
        tv_quality_saved_ok = 1;
    }
    if (tv_read_quality(PROP_PIC_QUALITY2, &q, &qlen) == 0)
    {
        tv_quality2_saved = q;
        tv_quality2_saved_len = qlen;
        tv_quality2_saved_ok = 1;
    }
    if (tv_read_quality(PROP_PIC_QUALITY3, &q, &qlen) == 0)
    {
        tv_quality3_saved = q;
        tv_quality3_saved_len = qlen;
        tv_quality3_saved_ok = 1;
    }

    tv_log_style("read");
    tv_log_style_settings();
    tv_log_quality("read", PROP_PIC_QUALITY);
    tv_log_quality("read", PROP_PIC_QUALITY2);
    tv_log_quality("read", PROP_PIC_QUALITY3);

    tv_leave();
}

static void tv_picture_style_toggle(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== picture style A/B ===");

    uint32_t cur = 0;
    size_t len = 0;
    if (tv_read_style(&cur, &len) != 0)
    {
        tv_logf("style: read failed; no write");
        tv_leave();
        return;
    }

    tv_picstyle_saved = cur;
    tv_picstyle_saved_len = len;
    tv_picstyle_saved_ok = 1;

    uint32_t target = (cur == 0x86) ? 0x81 : 0x86;

    tv_log_style("before");
    tv_write_u32(PROP_PICTURE_STYLE, target, len, "style");
    int ok = tv_wait_style(target);
    msleep(300);
    tv_log_style("after target");
    tv_logf("style: target 0x%x (%s) accepted=%d",
            (unsigned)target, tv_picstyle_name(target), ok);

    tv_write_u32(PROP_PICTURE_STYLE, cur, len, "style");
    ok = tv_wait_style(cur);
    msleep(300);
    tv_log_style("after restore");
    tv_logf("style: restore 0x%x (%s) accepted=%d",
            (unsigned)cur, tv_picstyle_name(cur), ok);

    tv_leave();
}

static void tv_picture_quality_toggle(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== picture quality A/B ===");

    uint32_t cur = 0;
    size_t len = 0;
    if (tv_read_quality(PROP_PIC_QUALITY, &cur, &len) != 0)
    {
        tv_logf("quality: read failed; no write");
        tv_leave();
        return;
    }

    tv_quality_saved = cur;
    tv_quality_saved_len = len;
    tv_quality_saved_ok = 1;

    /* Change only the JPEG size field (bits 8-11) so a RAW or RAW+JPEG
     * setting is preserved.  jpegtype 4 means RAW only, where there is no
     * JPEG size to toggle. */
    uint32_t jpegtype = (cur >> 24) & 0xF;
    uint32_t size = (cur >> 8) & 0xF;

    if (jpegtype != 2 && jpegtype != 3)
    {
        tv_logf("quality: raw=0x%08x jpegtype=%d; no JPEG size to toggle",
                (unsigned)cur, (int)jpegtype);
        tv_leave();
        return;
    }

    uint32_t newsize = (size == 0) ? 2 : 0;
    uint32_t target = (cur & ~0xF00u) | (newsize << 8);

    tv_log_quality("before", PROP_PIC_QUALITY);
    tv_logf("quality: jpegtype=%d size=%d -> %d; target raw=0x%08x",
            (int)jpegtype, (int)size, (int)newsize, (unsigned)target);
    tv_write_u32(PROP_PIC_QUALITY, target, len, "quality");
    int ok = tv_wait_quality(target);
    msleep(2500);   /* hold long enough to watch Canon's menu */
    tv_log_quality("after target", PROP_PIC_QUALITY);
    tv_logf("quality: target 0x%08x (%s) accepted=%d",
            (unsigned)target, tv_quality_name(target), ok);

    tv_write_u32(PROP_PIC_QUALITY, cur, len, "quality");
    ok = tv_wait_quality(cur);
    msleep(300);
    tv_log_quality("after restore", PROP_PIC_QUALITY);
    tv_logf("quality: restore 0x%08x (%s) accepted=%d",
            (unsigned)cur, tv_quality_name(cur), ok);

    tv_leave();
}

static void tv_quality_shot_test(const unsigned *props, int count,
                                 const char *title)
{
    if (!tv_enter())
        return;

    tv_logf("=== picture quality %s + test shot ===", title);

    uint32_t cur = 0;
    size_t len = 0;
    if (tv_read_quality(PROP_PIC_QUALITY, &cur, &len) != 0)
    {
        tv_logf("quality: read failed; no write");
        tv_leave();
        return;
    }

    uint32_t jpegtype = (cur >> 24) & 0xF;
    uint32_t size = (cur >> 8) & 0xF;

    if (jpegtype != 2 && jpegtype != 3)
    {
        tv_logf("quality: raw=0x%08x jpegtype=%d; no JPEG size to toggle",
                (unsigned)cur, (int)jpegtype);
        tv_leave();
        return;
    }

    uint32_t newsize = (size == 0) ? 2 : 0;
    uint32_t target = (cur & ~0xF00u) | (newsize << 8);

    uint32_t saved[3] = { 0, 0, 0 };
    size_t saved_len[3] = { 0, 0, 0 };
    int saved_ok[3] = { 0, 0, 0 };

    for (int i = 0; i < count; i++)
    {
        uint32_t v = 0;
        size_t l = 0;
        if (tv_read_quality(props[i], &v, &l) == 0)
        {
            saved[i] = v;
            saved_len[i] = l;
            saved_ok[i] = 1;
            tv_logf("quality[%d]: before prop=%08x raw=0x%08x (%s) len=%d",
                    i, props[i], (unsigned)v, tv_quality_name(v), (int)l);
        }
        else
        {
            tv_logf("quality[%d]: prop=%08x read failed", i, props[i]);
        }
    }

    tv_logf("quality: jpegtype=%d size=%d -> %d; target raw=0x%08x",
            (int)jpegtype, (int)size, (int)newsize, (unsigned)target);

    for (int i = 0; i < count; i++)
    {
        if (!saved_ok[i])
            continue;
        tv_write_u32(props[i], target, saved_len[i], "quality");
        int ok = tv_wait_quality_prop(props[i], target);
        tv_logf("quality[%d]: target accepted=%d", i, ok);
    }

    msleep(700);
    for (int i = 0; i < count; i++)
    {
        if (saved_ok[i])
            tv_log_quality("after target", props[i]);
    }

    tv_logf("quality: job_ready=%d; requesting one shot",
            job_state_ready_to_take_pic());
    schedule_remote_shot();

    /* Give the shoot task and Canon enough time for one normal exposure. */
    msleep(6000);
    tv_logf("quality: shot wait done; check the newest JPEG dimensions");

    for (int i = 0; i < count; i++)
    {
        if (!saved_ok[i])
            continue;
        tv_write_u32(props[i], saved[i], saved_len[i], "quality");
        int ok = tv_wait_quality_prop(props[i], saved[i]);
        tv_logf("quality[%d]: restore accepted=%d", i, ok);
    }

    for (int i = 0; i < count; i++)
    {
        if (saved_ok[i])
            tv_log_quality("after restore", props[i]);
    }

    tv_leave();
}

static void tv_picture_quality_2f_shot(void)
{
    static const unsigned props[1] = { PROP_PIC_QUALITY };
    tv_quality_shot_test(props, COUNT(props), "2f only");
}

static void tv_picture_quality_all_shot(void)
{
    static const unsigned props[3] =
    {
        PROP_PIC_QUALITY, PROP_PIC_QUALITY2, PROP_PIC_QUALITY3
    };
    tv_quality_shot_test(props, COUNT(props), "all 3");
}

static void tv_picture_restore(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== picture props restore ===");

    if (tv_picstyle_saved_ok)
    {
        tv_write_u32(PROP_PICTURE_STYLE, tv_picstyle_saved,
                     tv_picstyle_saved_len, "style");
        tv_logf("style: restore accepted=%d",
                tv_wait_style(tv_picstyle_saved));
    }
    else
    {
        tv_logf("style: nothing saved");
    }

    if (tv_quality_saved_ok)
    {
        tv_write_u32(PROP_PIC_QUALITY, tv_quality_saved,
                     tv_quality_saved_len, "quality");
        tv_logf("quality: restore accepted=%d",
                tv_wait_quality(tv_quality_saved));
    }
    else
    {
        tv_logf("quality: nothing saved");
    }

    if (tv_quality2_saved_ok)
    {
        tv_write_u32(PROP_PIC_QUALITY2, tv_quality2_saved,
                     tv_quality2_saved_len, "quality");
        tv_logf("quality2: restore accepted=%d",
                tv_wait_quality_prop(PROP_PIC_QUALITY2, tv_quality2_saved));
    }

    if (tv_quality3_saved_ok)
    {
        tv_write_u32(PROP_PIC_QUALITY3, tv_quality3_saved,
                     tv_quality3_saved_len, "quality");
        tv_logf("quality3: restore accepted=%d",
                tv_wait_quality_prop(PROP_PIC_QUALITY3, tv_quality3_saved));
    }

    tv_log_style("restored");
    tv_log_quality("restored", PROP_PIC_QUALITY);
    tv_log_quality("restored", PROP_PIC_QUALITY2);
    tv_log_quality("restored", PROP_PIC_QUALITY3);
    tv_leave();
}

static int tv_write_raw(uint32_t raw, size_t len)
{
    if (raw < SHUTTER_MIN || raw > FASTEST_SHUTTER_SPEED_RAW)
    {
        tv_logf("write aborted: raw=%d outside %d..%d",
                (int)raw, (int)SHUTTER_MIN, (int)FASTEST_SHUTTER_SPEED_RAW);
        return -1;
    }

    tv_logf("write: prop=%08x raw=%d len=%d ms=%d",
            PROP_SHUTTER, (int)raw, (int)len, raw2shutter_ms(raw));
    return tv_change_prop(PROP_SHUTTER, raw, len);
}

static void tv_readback(const char *tag)
{
    uint32_t raw = 0;
    size_t len = 0;

    if (tv_read_prop(PROP_SHUTTER, &raw, &len) != 0)
    {
        tv_logf("%s: readback failed", tag);
        return;
    }

    tv_logf("%s: prop=%d len=%d ms=%d lens_raw=%d lens_ms=%d",
            tag, (int)raw, (int)len, raw2shutter_ms(raw),
            (int)lens_info.raw_shutter,
            raw2shutter_ms(lens_info.raw_shutter));
}

static void tv_capture_ab(uint32_t cur, size_t len)
{
    if (!tv_raw_valid(cur))
    {
        tv_have_a = 0;
        tv_logf("current raw=%d outside %d..%d; A/B not set",
                (int)cur, (int)SHUTTER_MIN, (int)FASTEST_SHUTTER_SPEED_RAW);
        return;
    }

    tv_a = cur;
    tv_b = tv_pick_alt(cur);
    tv_len = len;
    tv_have_a = 1;

    tv_logf("captured A=%d (%d ms) B=%d (%d ms) len=%d",
            (int)tv_a, raw2shutter_ms(tv_a), (int)tv_b,
            raw2shutter_ms(tv_b), (int)tv_len);
}

/* ------------------------------------------------------------------------- */
/* ISO helpers                                                               */
/* ------------------------------------------------------------------------- */

static int tv_iso_is_known(uint32_t raw)
{
    for (unsigned i = 0; i < COUNT(tv_iso_known); i++)
        if (tv_iso_known[i] == raw)
            return 1;
    return 0;
}

/* Known full stops plus the two deliberate extreme probes: ISO 50 (raw 64)
 * and ISO 3200 (raw 112). */
static int tv_iso_allowed(uint32_t raw)
{
    return raw == 64 || raw == 112 || tv_iso_is_known(raw);
}

static uint32_t tv_pick_iso_alt(uint32_t cur)
{
    int idx = -1;

    for (unsigned i = 0; i < COUNT(tv_iso_known); i++)
    {
        if (tv_iso_known[i] == cur)
        {
            idx = (int)i;
            break;
        }
    }

    if (idx >= 0)
    {
        if (idx + 1 < (int)COUNT(tv_iso_known))
            return tv_iso_known[idx + 1];
        return tv_iso_known[idx - 1];
    }

    /* Current value is one of the extremes: move to the nearest known stop. */
    if (cur < tv_iso_known[0])
        return tv_iso_known[0];
    return tv_iso_known[COUNT(tv_iso_known) - 1];
}

static void tv_capture_iso_ab(uint32_t cur, size_t len)
{
    if (cur == 0)
    {
        tv_iso_a = 0;
        tv_iso_b = 0;
        tv_iso_len = len;
        tv_have_iso_a = 1;
        tv_logf("captured ISO A=auto; no ISO A/B toggle");
        return;
    }

    if (!tv_iso_allowed(cur))
    {
        tv_have_iso_a = 0;
        tv_logf("current ISO raw=%d (%d) is not a known probe value; A/B not set",
                (int)cur, raw2iso(cur));
        return;
    }

    tv_iso_a = cur;
    tv_iso_b = tv_pick_iso_alt(cur);
    tv_iso_len = len;
    tv_have_iso_a = 1;

    tv_logf("captured ISO A=%d (%d) B=%d (%d) len=%d",
            (int)tv_iso_a, raw2iso(tv_iso_a),
            (int)tv_iso_b, raw2iso(tv_iso_b), (int)tv_iso_len);
}

static void tv_write_iso_value(uint32_t raw, size_t len)
{
    tv_logf("write: prop=%08x raw=%d iso=%d len=%d",
            PROP_ISO, (int)raw, raw2iso(raw), (int)len);
    tv_change_prop(PROP_ISO, raw, len);
}

static void tv_readback_iso(const char *tag)
{
    uint32_t raw = 0;
    size_t len = 0;

    if (tv_read_prop(PROP_ISO, &raw, &len) != 0)
    {
        tv_logf("%s: ISO readback failed", tag);
        return;
    }

    tv_logf("%s: iso prop=%d (%d) len=%d lens_raw=%d (%d)",
            tag, (int)raw, raw2iso(raw), (int)len,
            (int)lens_info.raw_iso, raw2iso(lens_info.raw_iso));
}

/* ------------------------------------------------------------------------- */
/* aperture helpers                                                          */
/* ------------------------------------------------------------------------- */

static int tv_av_valid(uint32_t raw)
{
    if (!lens_info.raw_aperture_min || !lens_info.raw_aperture_max)
        return 0;

    if (raw < lens_info.raw_aperture_min || raw > lens_info.raw_aperture_max)
        return 0;

    /* round_aperture() also accepts the lens limit values. */
    return round_aperture((int)raw) == (int)raw;
}

static uint32_t tv_pick_av_alt(uint32_t cur)
{
    int lo = lens_info.raw_aperture_min;
    int hi = lens_info.raw_aperture_max;
    int cand;

    if (!lo || !hi)
        return 0;

    /* One EV is 8 raw units.  Prefer stopping down, then opening up, and
     * let round_aperture() find the canonical 1/3-stop value. */
    if ((int)cur + 8 <= hi)
    {
        cand = round_aperture((int)cur + 8);
        if (cand > 0 && cand != (int)cur)
            return (uint32_t)cand;
    }

    if ((int)cur - 8 >= lo)
    {
        cand = round_aperture((int)cur - 8);
        if (cand > 0 && cand != (int)cur)
            return (uint32_t)cand;
    }

    return 0;
}

static void tv_capture_av_ab(uint32_t cur, size_t len)
{
    char fa[16], fb[16];

    if (!tv_av_valid(cur))
    {
        tv_have_av_a = 0;
        tv_logf("current aperture raw=%d is not valid for this lens; A/B not set",
                (int)cur);
        return;
    }

    tv_av_a = cur;
    tv_av_b = tv_pick_av_alt(cur);
    tv_av_len = len;
    tv_have_av_a = 1;

    tv_format_av(fa, sizeof(fa), tv_av_a);
    if (tv_av_b)
    {
        tv_format_av(fb, sizeof(fb), tv_av_b);
        tv_logf("captured Av A=%d (%s) B=%d (%s) len=%d",
                (int)tv_av_a, fa, (int)tv_av_b, fb, (int)tv_av_len);
    }
    else
    {
        tv_logf("captured Av A=%d (%s); no other stop available for A/B",
                (int)tv_av_a, fa);
    }
}

static void tv_write_av_value(uint32_t raw, size_t len)
{
    char fa[16];
    tv_format_av(fa, sizeof(fa), raw);
    tv_logf("write: prop=%08x raw=%d av=%s len=%d",
            PROP_APERTURE, (int)raw, fa, (int)len);
    tv_change_prop(PROP_APERTURE, raw, len);
}

static int tv_write_av(uint32_t raw, size_t len)
{
    char fa[16];

    if (!tv_av_valid(raw))
    {
        tv_format_av(fa, sizeof(fa), raw);
        tv_logf("write aborted: aperture raw=%d (%s) is outside the lens range or not a Canon step",
                (int)raw, fa);
        return -1;
    }

    tv_write_av_value(raw, len);
    return 0;
}

static void tv_readback_av(const char *tag)
{
    uint32_t raw = 0;
    size_t len = 0;
    char fa[16], fl[16];

    if (tv_read_prop(PROP_APERTURE, &raw, &len) != 0)
    {
        tv_logf("%s: aperture readback failed", tag);
        return;
    }

    tv_format_av(fa, sizeof(fa), raw);
    tv_format_av(fl, sizeof(fl), lens_info.raw_aperture);
    tv_logf("%s: av prop=%d (%s) len=%d lens_raw=%d (%s)",
            tag, (int)raw, fa, (int)len,
            (int)lens_info.raw_aperture, fl);
}

/* ------------------------------------------------------------------------- */
/* menu actions                                                              */
/* ------------------------------------------------------------------------- */

static void tv_read_current(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== read current exposure ===");
    tv_log_all();

    uint32_t raw = 0;
    size_t len = 0;

    if (!tv_have_a)
    {
        if (tv_read_prop(PROP_SHUTTER, &raw, &len) == 0)
            tv_capture_ab(raw, len);
    }
    else
    {
        tv_logf("Tv A/B unchanged: A=%d (%d ms) B=%d (%d ms)",
                (int)tv_a, raw2shutter_ms(tv_a), (int)tv_b,
                raw2shutter_ms(tv_b));
    }

    if (!tv_have_iso_a)
    {
        if (tv_read_prop(PROP_ISO, &raw, &len) == 0)
            tv_capture_iso_ab(raw, len);
    }
    else
    {
        tv_logf("ISO A/B unchanged: A=%d (%d) B=%d (%d)",
                (int)tv_iso_a, raw2iso(tv_iso_a),
                (int)tv_iso_b, raw2iso(tv_iso_b));
    }

    if (!tv_have_av_a)
    {
        if (tv_read_prop(PROP_APERTURE, &raw, &len) == 0)
            tv_capture_av_ab(raw, len);
    }
    else
    {
        char fa[16], fb[16];
        tv_format_av(fa, sizeof(fa), tv_av_a);
        if (tv_av_b)
        {
            tv_format_av(fb, sizeof(fb), tv_av_b);
            tv_logf("Av A/B unchanged: A=%d (%s) B=%d (%s)",
                    (int)tv_av_a, fa, (int)tv_av_b, fb);
        }
        else
        {
            tv_logf("Av A unchanged: A=%d (%s); no B", (int)tv_av_a, fa);
        }
    }

    tv_leave();
}

static void tv_write_same(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== write same Tv ===");

    uint32_t raw = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_SHUTTER, &raw, &len) != 0)
    {
        tv_logf("read failed; no write");
        tv_leave();
        return;
    }

    if (!tv_have_a)
        tv_capture_ab(raw, len);
    if (!tv_have_a)
    {
        tv_leave();
        return;
    }
    tv_logf("before: raw=%d ms=%d", (int)raw, raw2shutter_ms(raw));
    tv_write_raw(raw, len);
    msleep(500);
    tv_readback("after write same");

    tv_leave();
}

static void tv_toggle(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== toggle A/B ===");

    uint32_t cur = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_SHUTTER, &cur, &len) != 0)
    {
        tv_logf("read failed; no write");
        tv_leave();
        return;
    }

    if (!tv_raw_valid(cur))
    {
        tv_logf("current raw=%d outside %d..%d; no write",
                (int)cur, (int)SHUTTER_MIN, (int)FASTEST_SHUTTER_SPEED_RAW);
        tv_leave();
        return;
    }

    if (!tv_have_a)
        tv_capture_ab(cur, len);

    uint32_t target = (cur == tv_a) ? tv_b : tv_a;

    tv_logf("current=%d A=%d B=%d target=%d",
            (int)cur, (int)tv_a, (int)tv_b, (int)target);
    tv_write_raw(target, len);
    msleep(500);
    tv_readback("after toggle");

    tv_leave();
}

static void tv_restore(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== restore A ===");

    if (!tv_have_a)
    {
        tv_logf("no A captured; run Read current Tv first");
        tv_leave();
        return;
    }

    tv_write_raw(tv_a, tv_len);
    msleep(500);
    tv_readback("after restore A");

    tv_leave();
}

static void tv_run_sequence(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== run read/write/toggle sequence ===");
    tv_log_all();

    uint32_t a = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_SHUTTER, &a, &len) != 0)
    {
        tv_logf("initial read failed; no writes");
        tv_leave();
        return;
    }

    tv_capture_ab(a, len);
    if (!tv_have_a)
    {
        tv_leave();
        return;
    }

    tv_logf("--- step 1: write same ---");
    tv_write_raw(tv_a, tv_len);
    msleep(500);
    tv_readback("after write same");

    tv_logf("--- step 2: write B ---");
    tv_write_raw(tv_b, tv_len);
    msleep(500);
    tv_readback("after write B");

    tv_logf("--- step 3: restore A ---");
    tv_write_raw(tv_a, tv_len);
    msleep(500);
    tv_readback("after restore A");

    tv_logf("=== sequence done ===");
    tv_leave();
}

static void tv_read_iso(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== read current ISO ===");
    tv_log_all();

    if (!tv_have_iso_a)
    {
        uint32_t raw = 0;
        size_t len = 0;
        if (tv_read_prop(PROP_ISO, &raw, &len) == 0)
            tv_capture_iso_ab(raw, len);
    }
    else
    {
        tv_logf("ISO A/B unchanged: A=%d (%d) B=%d (%d)",
                (int)tv_iso_a, raw2iso(tv_iso_a),
                (int)tv_iso_b, raw2iso(tv_iso_b));
    }

    tv_leave();
}

static void tv_write_same_iso(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== write same ISO ===");

    uint32_t raw = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_ISO, &raw, &len) != 0)
    {
        tv_logf("ISO read failed; no write");
        tv_leave();
        return;
    }

    if (!tv_have_iso_a)
        tv_capture_iso_ab(raw, len);

    tv_logf("before: raw=%d iso=%d", (int)raw, raw2iso(raw));
    tv_write_iso_value(raw, len);
    msleep(700);
    tv_readback_iso("after write same");

    tv_leave();
}

static void tv_toggle_iso(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== toggle ISO A/B ===");

    uint32_t cur = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_ISO, &cur, &len) != 0)
    {
        tv_logf("ISO read failed; no write");
        tv_leave();
        return;
    }

    if (cur != 0 && !tv_iso_allowed(cur))
    {
        tv_logf("current ISO raw=%d (%d) is not in the known set; no write",
                (int)cur, raw2iso(cur));
        tv_leave();
        return;
    }

    if (!tv_have_iso_a)
        tv_capture_iso_ab(cur, len);

    if (!tv_iso_b && cur == tv_iso_a)
    {
        tv_logf("no ISO B available (A=%d, %d); no write",
                (int)tv_iso_a, raw2iso(tv_iso_a));
        tv_leave();
        return;
    }

    uint32_t target = (cur == tv_iso_a) ? tv_iso_b : tv_iso_a;

    tv_logf("current=%d A=%d B=%d target=%d",
            (int)cur, (int)tv_iso_a, (int)tv_iso_b, (int)target);
    tv_write_iso_value(target, len);
    msleep(700);
    tv_readback_iso("after toggle");

    tv_leave();
}

static void tv_probe_iso_extreme(uint32_t raw)
{
    if (!tv_enter())
        return;

    tv_logf("=== probe ISO %d (raw=%d) ===", raw2iso(raw), (int)raw);

    uint32_t cur = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_ISO, &cur, &len) != 0)
    {
        tv_logf("ISO read failed; no write");
        tv_leave();
        return;
    }

    tv_logf("before: raw=%d iso=%d", (int)cur, raw2iso(cur));
    tv_write_iso_value(raw, len);
    msleep(700);
    tv_readback_iso("after probe");
    tv_log_prop("iso_auto", PROP_ISO_AUTO);

    if (cur != raw)
    {
        tv_logf("--- restore ISO raw=%d (%d) ---", (int)cur, raw2iso(cur));
        tv_write_iso_value(cur, len);
        msleep(700);
        tv_readback_iso("after restore");
    }

    tv_leave();
}

static void tv_probe_iso_50(void)
{
    tv_probe_iso_extreme(64);   /* ISO 50 */
}

static void tv_probe_iso_3200(void)
{
    tv_probe_iso_extreme(112);  /* ISO 3200 */
}

static void tv_iso_sequence(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== run ISO sequence ===");
    tv_log_all();

    uint32_t cur = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_ISO, &cur, &len) != 0)
    {
        tv_logf("ISO read failed; no writes");
        tv_leave();
        return;
    }

    tv_capture_iso_ab(cur, len);

    for (unsigned i = 0; i < COUNT(tv_iso_known); i++)
    {
        uint32_t raw = tv_iso_known[i];
        tv_logf("--- step %d/%d: ISO %d (raw %d) ---",
                (int)i + 1, (int)COUNT(tv_iso_known), raw2iso(raw), (int)raw);
        tv_write_iso_value(raw, len);
        msleep(700);
        tv_readback_iso("after step");
    }

    tv_logf("--- restore ISO %d (raw %d) ---", raw2iso(cur), (int)cur);
    tv_write_iso_value(cur, len);
    msleep(700);
    tv_readback_iso("after restore");

    tv_leave();
}

static void tv_restore_iso(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== restore ISO A ===");

    if (!tv_have_iso_a)
    {
        tv_logf("no ISO A captured; run Read ISO first");
        tv_leave();
        return;
    }

    tv_write_iso_value(tv_iso_a, tv_iso_len);
    msleep(700);
    tv_readback_iso("after restore A");

    tv_leave();
}

static void tv_read_av(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== read current aperture ===");
    tv_log_all();

    if (!tv_have_av_a)
    {
        uint32_t raw = 0;
        size_t len = 0;
        if (tv_read_prop(PROP_APERTURE, &raw, &len) == 0)
            tv_capture_av_ab(raw, len);
    }
    else
    {
        char fa[16], fb[16];
        tv_format_av(fa, sizeof(fa), tv_av_a);
        if (tv_av_b)
        {
            tv_format_av(fb, sizeof(fb), tv_av_b);
            tv_logf("Av A/B unchanged: A=%d (%s) B=%d (%s)",
                    (int)tv_av_a, fa, (int)tv_av_b, fb);
        }
        else
        {
            tv_logf("Av A unchanged: A=%d (%s); no B", (int)tv_av_a, fa);
        }
    }

    tv_leave();
}

static void tv_write_same_av(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== write same aperture ===");

    uint32_t raw = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_APERTURE, &raw, &len) != 0)
    {
        tv_logf("aperture read failed; no write");
        tv_leave();
        return;
    }

    if (!tv_have_av_a)
        tv_capture_av_ab(raw, len);

    char fa[16];
    tv_format_av(fa, sizeof(fa), raw);
    tv_logf("before: raw=%d av=%s", (int)raw, fa);
    if (tv_write_av(raw, len) != 0)
    {
        tv_leave();
        return;
    }
    msleep(1000);
    tv_readback_av("after write same");

    tv_leave();
}

static void tv_toggle_av(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== toggle aperture A/B ===");

    uint32_t cur = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_APERTURE, &cur, &len) != 0)
    {
        tv_logf("aperture read failed; no write");
        tv_leave();
        return;
    }

    if (!tv_have_av_a)
        tv_capture_av_ab(cur, len);

    if (!tv_have_av_a)
    {
        tv_leave();
        return;
    }

    if (!tv_av_b && cur == tv_av_a)
    {
        char fa[16];
        tv_format_av(fa, sizeof(fa), tv_av_a);
        tv_logf("no aperture B available (A=%d, %s); no write",
                (int)tv_av_a, fa);
        tv_leave();
        return;
    }

    uint32_t target = (cur == tv_av_a) ? tv_av_b : tv_av_a;
    char fc[16], fa[16], fb[16], ft[16];
    tv_format_av(fc, sizeof(fc), cur);
    tv_format_av(fa, sizeof(fa), tv_av_a);
    tv_format_av(fb, sizeof(fb), tv_av_b);
    tv_format_av(ft, sizeof(ft), target);

    tv_logf("current=%d (%s) A=%d (%s) B=%d (%s) target=%d (%s)",
            (int)cur, fc, (int)tv_av_a, fa, (int)tv_av_b, fb,
            (int)target, ft);
    tv_write_av_value(target, len);
    msleep(1000);
    tv_readback_av("after toggle");

    tv_leave();
}

static void tv_av_sequence(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== run aperture sequence ===");
    tv_log_all();

    uint32_t cur = 0;
    size_t len = 0;
    if (tv_read_prop(PROP_APERTURE, &cur, &len) != 0)
    {
        tv_logf("aperture read failed; no writes");
        tv_leave();
        return;
    }

    tv_capture_av_ab(cur, len);

    for (unsigned i = 0; i < COUNT(tv_av_stops); i++)
    {
        uint32_t raw = tv_av_stops[i];
        char fa[16];
        tv_format_av(fa, sizeof(fa), raw);

        if (!tv_av_valid(raw))
        {
            tv_logf("--- skip %s (raw %d): outside lens range or not a Canon step ---",
                    fa, (int)raw);
            continue;
        }

        tv_logf("--- step %d/%d: %s (raw %d) ---",
                (int)i + 1, (int)COUNT(tv_av_stops), fa, (int)raw);
        tv_write_av(raw, len);
        msleep(1000);
        tv_readback_av("after step");
    }

    if (tv_av_valid(cur))
    {
        char fc[16];
        tv_format_av(fc, sizeof(fc), cur);
        tv_logf("--- restore aperture %s (raw %d) ---", fc, (int)cur);
        tv_write_av_value(cur, len);
        msleep(1000);
        tv_readback_av("after restore");
    }
    else
    {
        tv_logf("original aperture raw=%d not valid; not restored", (int)cur);
    }

    tv_leave();
}

static void tv_restore_av(void)
{
    if (!tv_enter())
        return;

    tv_logf("=== restore aperture A ===");

    if (!tv_have_av_a)
    {
        tv_logf("no aperture A captured; run Read Av first");
        tv_leave();
        return;
    }

    tv_write_av_value(tv_av_a, tv_av_len);
    msleep(1000);
    tv_readback_av("after restore A");

    tv_leave();
}

/* ------------------------------------------------------------------------- */
/* menu / module                                                             */
/* ------------------------------------------------------------------------- */

static struct menu_entry tv_submenu[] =
{
    {
        .name = "Read current Tv",
        .select = run_in_separate_task,
        .priv = tv_read_current,
        .help = "Read TV/ISO/aperture state and capture Tv A/B.",
    },
    {
        .name = "Write same Tv",
        .select = run_in_separate_task,
        .priv = tv_write_same,
        .help = "Read Tv, write it back unchanged, then read it again.",
    },
    {
        .name = "Toggle Tv A/B",
        .select = run_in_separate_task,
        .priv = tv_toggle,
        .help = "Alternate Tv between the captured value and one EV away.",
    },
    {
        .name = "Restore Tv A",
        .select = run_in_separate_task,
        .priv = tv_restore,
        .help = "Write the Tv value captured by Read/Write/Toggle.",
    },
    {
        .name = "Run full Tv sequence",
        .select = run_in_separate_task,
        .priv = tv_run_sequence,
        .help = "Read, write same, write B, restore A.",
    },
    MENU_EOL,
};

static struct menu_entry tv_iso_submenu[] =
{
    {
        .name = "Read current ISO",
        .select = run_in_separate_task,
        .priv = tv_read_iso,
        .help = "Read PROP_ISO and capture ISO A/B.  Use M mode first.",
    },
    {
        .name = "Write same ISO",
        .select = run_in_separate_task,
        .priv = tv_write_same_iso,
        .help = "Read ISO, write it back unchanged, then read it again.",
    },
    {
        .name = "Toggle ISO A/B",
        .select = run_in_separate_task,
        .priv = tv_toggle_iso,
        .help = "Alternate captured ISO and one 1/3 stop away.",
    },
    {
        .name = "Probe ISO 50",
        .select = run_in_separate_task,
        .priv = tv_probe_iso_50,
        .help = "Write ISO 50 (raw 64); may fall back to Auto.",
    },
    {
        .name = "Probe ISO 3200",
        .select = run_in_separate_task,
        .priv = tv_probe_iso_3200,
        .help = "Write ISO 3200 (raw 112); restores the old value.",
    },
    {
        .name = "Run ISO sequence",
        .select = run_in_separate_task,
        .priv = tv_iso_sequence,
        .help = "Write Canon 1/3-stop ISO values, then restore.",
    },
    {
        .name = "Restore ISO A",
        .select = run_in_separate_task,
        .priv = tv_restore_iso,
        .help = "Write the ISO captured by Read/Write/Toggle.",
    },
    MENU_EOL,
};

static struct menu_entry tv_av_submenu[] =
{
    {
        .name = "Read current Av",
        .select = run_in_separate_task,
        .priv = tv_read_av,
        .help = "Read PROP_APERTURE, lens limits and capture Av A/B.",
    },
    {
        .name = "Write same Av",
        .select = run_in_separate_task,
        .priv = tv_write_same_av,
        .help = "Read Av, write it back unchanged, then read it again.",
    },
    {
        .name = "Toggle Av A/B",
        .select = run_in_separate_task,
        .priv = tv_toggle_av,
        .help = "Alternate captured Av and one stop away.",
    },
    {
        .name = "Run Av sequence",
        .select = run_in_separate_task,
        .priv = tv_av_sequence,
        .help = "Write f/2.8...f/32 where supported, then restore.",
    },
    {
        .name = "Restore Av A",
        .select = run_in_separate_task,
        .priv = tv_restore_av,
        .help = "Write the Av value captured by Read/Write/Toggle.",
    },
    MENU_EOL,
};

static struct menu_entry tv_bulb_submenu[] =
{
    {
        .name = "Read bulb state",
        .select = run_in_separate_task,
        .priv = tv_bulb_state,
        .help = "Read-only: mode, Tv, is_bulb and remote-bulb properties.",
    },
    {
        .name = "Write Tv=12 and restore",
        .select = run_in_separate_task,
        .priv = tv_bulb_tv12,
        .help = "Write SHUTTER_BULB but do not release the shutter.",
    },
    {
        .name = "Send bulb end only",
        .select = run_in_separate_task,
        .priv = tv_bulb_end_only,
        .help = "Write PROP_REMOTE_BULB_RELEASE_END; no start is sent.",
    },
    {
        .name = "Bulb 300 ms",
        .select = run_in_separate_task,
        .priv = tv_bulb_300ms,
        .help = "Tv=12, start, 300 ms, end.  Lens cap on.",
    },
    {
        .name = "Bulb 1 s",
        .select = run_in_separate_task,
        .priv = tv_bulb_1s,
        .help = "Tv=12, start, 1 s, end.  Only after the 300 ms test.",
    },
    {
        .name = "Bulb 2 s",
        .select = run_in_separate_task,
        .priv = tv_bulb_2s,
        .help = "Tv=12, start, 2 s, end.  Only after the 1 s test.",
    },
    {
        .name = "Bulb 5 s",
        .select = run_in_separate_task,
        .priv = tv_bulb_5s,
        .help = "Tv=12, start, 5 s, end.  Calibration/test.",
    },
    {
        .name = "Bulb 1 s +1 s pre",
        .select = run_in_separate_task,
        .priv = tv_bulb_1s_pre,
        .help = "Wait 1 s after start, then count 1 s.",
    },
    {
        .name = "Bulb 2 s +1 s pre",
        .select = run_in_separate_task,
        .priv = tv_bulb_2s_pre,
        .help = "Wait 1 s after start, then count 2 s.",
    },
    {
        .name = "Bulb 5 s +1 s pre",
        .select = run_in_separate_task,
        .priv = tv_bulb_5s_pre,
        .help = "Wait 1 s after start, then count 5 s.",
    },
    {
        .name = "Bulb 3 s + trace",
        .select = run_in_separate_task,
        .priv = tv_bulb_trace,
        .help = "3 s exposure; log 0x80030025 (bulb-time) samples.",
    },
    {
        .name = "Bulb 1 s open",
        .select = run_in_separate_task,
        .priv = tv_bulb_1s_open,
        .help = "Wait for 0x80030025 to report open, then count 1 s.",
    },
    {
        .name = "Bulb 2 s open",
        .select = run_in_separate_task,
        .priv = tv_bulb_2s_open,
        .help = "Wait for 0x80030025 to report open, then count 2 s.",
    },
    {
        .name = "Bulb 5 s open",
        .select = run_in_separate_task,
        .priv = tv_bulb_5s_open,
        .help = "Wait for 0x80030025 to report open, then count 5 s.",
    },
    {
        .name = "Bulb 1 s count",
        .select = run_in_separate_task,
        .priv = tv_bulb_1s_count,
        .help = "Wait for 0x80030025 to reach 1, then end.",
    },
    {
        .name = "Bulb 2 s count",
        .select = run_in_separate_task,
        .priv = tv_bulb_2s_count,
        .help = "Wait for 0x80030025 to reach 2, then end.",
    },
    {
        .name = "Bulb 5 s count",
        .select = run_in_separate_task,
        .priv = tv_bulb_5s_count,
        .help = "Wait for 0x80030025 to reach 5, then end.",
    },
    {
        .name = "Force bulb end",
        .select = run_in_separate_task,
        .priv = tv_bulb_end_only,
        .help = "Emergency end command; also restores via tv_leave().",
    },
    MENU_EOL,
};

static struct menu_entry tv_meter_submenu[] =
{
    {
        .name = "Read meter state",
        .select = run_in_separate_task,
        .priv = tv_meter_state,
        .help = "Read PROP_AE/BV/auto values and lens state.",
    },
    {
        .name = "Sample 5 s (fake half)",
        .select = run_in_separate_task,
        .priv = tv_meter_sample_fake,
        .help = "Simulate half-shutter and log the meter values.",
    },
    {
        .name = "Sample 5 s (hold shutter)",
        .select = run_in_separate_task,
        .priv = tv_meter_sample_manual,
        .help = "Wait 2 s, then log while you hold the shutter halfway.",
    },
    MENU_EOL,
};

static struct menu_entry tv_mode_submenu[] =
{
    {
        .name = "Read mode state",
        .select = run_in_separate_task,
        .priv = tv_mode_state,
        .help = "Read PROP_SHOOTING_MODE and the cached shooting_mode.",
    },
    {
        .name = "Toggle M/Av",
        .select = run_in_separate_task,
        .priv = tv_mode_toggle,
        .help = "Write the other mode, verify, then restore the original.",
    },
    {
        .name = "Restore saved mode",
        .select = run_in_separate_task,
        .priv = tv_mode_restore,
        .help = "Write the mode saved by Read/Toggle.",
    },
    MENU_EOL,
};

static struct menu_entry tv_picture_submenu[] =
{
    {
        .name = "Read picture props",
        .select = run_in_separate_task,
        .priv = tv_picture_state,
        .help = "Read picture style, 24-byte settings and JPEG quality.",
    },
    {
        .name = "A/B picture style",
        .select = run_in_separate_task,
        .priv = tv_picture_style_toggle,
        .help = "Write Monochrome/Standard directly, verify, restore.",
    },
    {
        .name = "A/B picture quality",
        .select = run_in_separate_task,
        .priv = tv_picture_quality_toggle,
        .help = "Write L Fine/S Fine directly, verify, restore.",
    },
    {
        .name = "Quality all 3 + shot",
        .select = run_in_separate_task,
        .priv = tv_picture_quality_all_shot,
        .help = "Write all three quality props, take one shot, restore.",
    },
    {
        .name = "Quality 2f + shot",
        .select = run_in_separate_task,
        .priv = tv_picture_quality_2f_shot,
        .help = "Write only PROP_PIC_QUALITY, take one shot, restore.",
    },
    {
        .name = "Restore picture props",
        .select = run_in_separate_task,
        .priv = tv_picture_restore,
        .help = "Re-write the style/quality saved by Read or A/B.",
    },
    MENU_EOL,
};

static struct menu_entry tv_menu[] =
{
    {
        .name = "Tv probe",
        .select = menu_open_submenu,
        .help = "Read/poke PROP_SHUTTER on the 450D (probe).",
        .children = tv_submenu,
    },
    {
        .name = "ISO probe",
        .select = menu_open_submenu,
        .help = "Read/poke PROP_ISO on the 450D (probe).",
        .children = tv_iso_submenu,
    },
    {
        .name = "Av probe",
        .select = menu_open_submenu,
        .help = "Read/poke PROP_APERTURE on the 450D (probe).",
        .children = tv_av_submenu,
    },
    {
        .name = "Bulb probe",
        .select = menu_open_submenu,
        .help = "Probe remote bulb start/end on the 450D (probe).",
        .children = tv_bulb_submenu,
    },
    {
        .name = "Meter probe",
        .select = menu_open_submenu,
        .help = "Read AE/BV metering values in M and Av modes.",
        .children = tv_meter_submenu,
    },
    {
        .name = "Mode probe",
        .select = menu_open_submenu,
        .help = "Test direct PROP_SHOOTING_MODE writes (M <-> Av).",
        .children = tv_mode_submenu,
    },
    {
        .name = "Prop probe",
        .select = menu_open_submenu,
        .help = "Test direct PROP_PICTURE_STYLE / PROP_PIC_QUALITY writes.",
        .children = tv_picture_submenu,
    },
};

static unsigned int tv_init(void)
{
    menu_add("Debug", tv_menu, COUNT(tv_menu));
    return 0;
}

static unsigned int tv_deinit(void)
{
    menu_remove("Debug", tv_menu, COUNT(tv_menu));
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(tv_init)
    MODULE_DEINIT(tv_deinit)
MODULE_INFO_END()
