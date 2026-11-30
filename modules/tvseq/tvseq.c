/**
 * tvseq - fixed four-step Tv sequence for the built-in intervalometer.
 *
 * This is the cautious follow-up to tvprobe.  It uses the direct Canon
 * _prop_request_change(PROP_SHUTTER) path that was verified on the 450D:
 * raw 112 (1/125) -> 120 (1/250) -> 128 (1/500) -> 136 (1/1000), with the
 * captured EXIF following the property.
 *
 * The sequence is armed from the menu, then the normal ML intervalometer
 * drives the shots.  CBR_INTERVALOMETER runs after each shot and sets the Tv
 * for the next one.  After the fourth shot the module restores the original
 * Tv and stops the intervalometer.
 *
 * No card I/O is done from the intervalometer callback; records are kept in
 * RAM and written by "Dump sequence log".
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <property.h>
#include <propvalues.h>
#include <lens.h>
#include <shoot.h>
#include <fio-ml.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>

#define TVSEQ_PROP_REQUEST_CHANGE 0xFFC353ACu
#define TVSEQ_LOG_NAME "ML/LOGS/TVSEQ.LOG"
#define TVSEQ_LOG_MAX 32

static const int tvseq_steps[] = { 112, 120, 128, 136 };
#define TVSEQ_STEPS ((int)COUNT(tvseq_steps))

typedef void (*tvseq_prop_change_t)(unsigned property, const void *addr,
                                    unsigned len);

static volatile int tvseq_busy;
static volatile int tvseq_armed;
static int tvseq_restore_raw;
static size_t tvseq_len;
static int tvseq_shots;
static int tvseq_was_running;

struct tvseq_log_entry
{
    int shot;
    int requested;
    int settled;
    int readback;
    int lens;
};

static struct tvseq_log_entry tvseq_log[TVSEQ_LOG_MAX];
static volatile int tvseq_log_count;

extern int prop_get_value(unsigned property, void **addr, size_t *len);

static const char *tvseq_drive(void)
{
    struct card_info *card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

static int tvseq_enter(void)
{
    if (tvseq_busy)
    {
        printf("[TVSEQ] busy\n");
        return 0;
    }
    tvseq_busy = 1;

    msleep(400);
    for (int i = 0; i < 20; i++)
    {
        if (!gui_menu_shown() && !PLAY_MODE)
            return 1;
        msleep(100);
    }

    printf("[TVSEQ] GUI did not become idle\n");
    tvseq_busy = 0;
    return 0;
}

static void tvseq_leave(void)
{
    tvseq_busy = 0;
}

static int tvseq_read_shutter(int *raw, size_t *len)
{
    void *p = 0;
    size_t l = 0;
    int err = prop_get_value(PROP_SHUTTER, &p, &l);

    if (err || !p || l == 0 || l > 4)
        return -1;

    uint32_t v = 0;
    memcpy(&v, p, l);
    *raw = (int)v;
    *len = l;
    return 0;
}

static int tvseq_write_raw(int raw, size_t len)
{
    if (len == 0 || len > 4)
        return -1;
    if (raw < SHUTTER_MIN || raw > FASTEST_SHUTTER_SPEED_RAW)
        return -1;

    tvseq_prop_change_t change = (tvseq_prop_change_t)TVSEQ_PROP_REQUEST_CHANGE;
    uint32_t v = (uint32_t)raw;
    change(PROP_SHUTTER, &v, len);
    return 0;
}

static int tvseq_poll(int raw, int timeout_ms)
{
    for (int i = 0; i < timeout_ms / 10; i++)
    {
        if ((int)lens_info.raw_shutter == raw)
            return 1;
        msleep(10);
    }
    return (int)lens_info.raw_shutter == raw;
}

static void tvseq_log_add(int shot, int requested, int settled)
{
    int i = tvseq_log_count;
    if (i >= TVSEQ_LOG_MAX)
        i = TVSEQ_LOG_MAX - 1;

    tvseq_log[i].shot = shot;
    tvseq_log[i].requested = requested;
    tvseq_log[i].settled = settled;
    tvseq_log[i].readback = (int)lens_info.raw_shutter;
    tvseq_log[i].lens = (int)lens_info.raw_shutter;

    if (tvseq_log_count < TVSEQ_LOG_MAX)
        tvseq_log_count++;
}

static void tvseq_restore(const char *why)
{
    if (!tvseq_armed)
        return;

    int ok = tvseq_write_raw(tvseq_restore_raw, tvseq_len);
    int settled = ok == 0 ? tvseq_poll(tvseq_restore_raw, 300) : 0;

    tvseq_log_add(tvseq_shots, tvseq_restore_raw, settled);
    printf("[TVSEQ] restore (%s) raw=%d settled=%d lens=%d\n",
           why, tvseq_restore_raw, settled, (int)lens_info.raw_shutter);

    tvseq_armed = 0;
    tvseq_was_running = 0;
}

static void tvseq_arm(void)
{
    if (!tvseq_enter())
        return;

    if (tvseq_armed)
    {
        printf("[TVSEQ] already armed; disarm first\n");
        tvseq_leave();
        return;
    }

    if (is_intervalometer_running())
    {
        printf("[TVSEQ] stop the intervalometer before arming\n");
        tvseq_leave();
        return;
    }

    if (lv)
    {
        printf("[TVSEQ] exit LiveView before arming\n");
        tvseq_leave();
        return;
    }

    if (shooting_mode != SHOOTMODE_M && shooting_mode != SHOOTMODE_TV)
    {
        printf("[TVSEQ] use M or Tv mode (current %d)\n", shooting_mode);
        tvseq_leave();
        return;
    }

    if (get_interval_time() < 2)
    {
        printf("[TVSEQ] set interval to at least 2 s (current %d)\n",
               get_interval_time());
        tvseq_leave();
        return;
    }

    int raw = 0;
    size_t len = 0;
    if (tvseq_read_shutter(&raw, &len) != 0 || len != 4)
    {
        printf("[TVSEQ] PROP_SHUTTER read failed or len != 4\n");
        tvseq_leave();
        return;
    }

    if (raw < SHUTTER_MIN || raw > FASTEST_SHUTTER_SPEED_RAW)
    {
        printf("[TVSEQ] current Tv raw=%d is invalid\n", raw);
        tvseq_leave();
        return;
    }

    tvseq_restore_raw = raw;
    tvseq_len = len;
    tvseq_shots = 0;
    tvseq_log_count = 0;

    int ok = tvseq_write_raw(tvseq_steps[0], len);
    int settled = ok == 0 ? tvseq_poll(tvseq_steps[0], 500) : 0;

    printf("[TVSEQ] arm restore=%d step0=%d len=%d settled=%d lens=%d\n",
           tvseq_restore_raw, tvseq_steps[0], (int)len, settled,
           (int)lens_info.raw_shutter);

    if (!settled)
    {
        tvseq_write_raw(tvseq_restore_raw, len);
        tvseq_poll(tvseq_restore_raw, 300);
        printf("[TVSEQ] arm failed; restored raw=%d\n", tvseq_restore_raw);
        tvseq_leave();
        return;
    }

    tvseq_armed = 1;
    tvseq_was_running = 0;
    tvseq_leave();
}

static void tvseq_disarm(void)
{
    if (!tvseq_enter())
        return;

    if (!tvseq_armed)
    {
        printf("[TVSEQ] not armed\n");
        tvseq_leave();
        return;
    }

    if (is_intervalometer_running())
    {
        printf("[TVSEQ] stop the intervalometer first\n");
        tvseq_leave();
        return;
    }

    tvseq_restore("manual disarm");
    tvseq_leave();
}

static void tvseq_dump(void)
{
    if (!tvseq_enter())
        return;

    if (is_intervalometer_running())
    {
        printf("[TVSEQ] stop the intervalometer before dumping\n");
        tvseq_leave();
        return;
    }

    char path[48];
    snprintf(path, sizeof(path), "%s:/%s", tvseq_drive(), TVSEQ_LOG_NAME);

    FILE *f = FIO_CreateFile(path);
    if (!f)
    {
        printf("[TVSEQ] cannot create %s\n", path);
        tvseq_leave();
        return;
    }

    char line[192];
    int n = snprintf(line, sizeof(line),
                     "TVSEQ armed=%d restore=%d len=%d step0=%d steps=%d drive=%d\n",
                     tvseq_armed, tvseq_restore_raw, (int)tvseq_len,
                     tvseq_steps[0], TVSEQ_STEPS, drive_mode);
    FIO_WriteFile(f, line, n);

    int count = tvseq_log_count;
    for (int i = 0; i < count; i++)
    {
        n = snprintf(line, sizeof(line),
                     "interval=%d requested=%d settled=%d readback=%d lens=%d\n",
                     tvseq_log[i].shot,
                     tvseq_log[i].requested,
                     tvseq_log[i].settled,
                     tvseq_log[i].readback,
                     tvseq_log[i].lens);
        FIO_WriteFile(f, line, n);
    }

    FIO_CloseFile(f);
    printf("[TVSEQ] dumped %d entries to %s\n", count, path);
    tvseq_leave();
}

static MENU_UPDATE_FUNC(tvseq_display)
{
    if (!tvseq_armed)
    {
        if (lv)
            MENU_SET_VALUE("LiveView on");
        else if (get_interval_time() < 2)
            MENU_SET_VALUE("interval < 2 s");
        else if (shooting_mode != SHOOTMODE_M && shooting_mode != SHOOTMODE_TV)
            MENU_SET_VALUE("use M or Tv");
        else
            MENU_SET_VALUE("ready");
        return;
    }

    if (tvseq_shots >= TVSEQ_STEPS)
    {
        MENU_SET_VALUE("done (%d/%d)", tvseq_shots, TVSEQ_STEPS);
        return;
    }

    MENU_SET_VALUE("ARMED %d/%d next=%d",
                   tvseq_shots, TVSEQ_STEPS, tvseq_steps[tvseq_shots]);
}

static unsigned int tvseq_interval_cbr(unsigned int ctx)
{
    if (!tvseq_armed)
        return 0;

    if (shooting_mode != SHOOTMODE_M && shooting_mode != SHOOTMODE_TV)
    {
        printf("[TVSEQ] mode changed; restore and stop\n");
        tvseq_restore("mode changed");
        intervalometer_stop();
        return 0;
    }

    tvseq_shots++;

    if (tvseq_shots >= TVSEQ_STEPS)
    {
        printf("[TVSEQ] interval %d is the last; restore and stop\n", tvseq_shots);
        tvseq_restore("sequence complete");
        intervalometer_stop();
        return 0;
    }

    int raw = tvseq_steps[tvseq_shots];
    int ok = tvseq_write_raw(raw, tvseq_len);
    int settled = ok == 0 ? tvseq_poll(raw, 300) : 0;

    tvseq_log_add(tvseq_shots, raw, settled);
    printf("[TVSEQ] interval %d next=%d settled=%d lens=%d\n",
           tvseq_shots, raw, settled, (int)lens_info.raw_shutter);

    return 0;
}

static unsigned int tvseq_clock_cbr(unsigned int ctx)
{
    if (!tvseq_armed)
    {
        tvseq_was_running = 0;
        return 0;
    }

    if (is_intervalometer_running())
    {
        tvseq_was_running = 1;
        return 0;
    }

    if (tvseq_was_running)
    {
        printf("[TVSEQ] intervalometer stopped; restoring\n");
        tvseq_restore("intervalometer stopped");
    }

    return 0;
}

static struct menu_entry tvseq_menu[] =
{
    {
        .name = "Tv sequence",
        .select = menu_open_submenu,
        .help = "Four-step Tv sequence for the built-in intervalometer.",
        .children = (struct menu_entry[])
        {
            {
                .name = "Arm 4-step sequence",
                .select = run_in_separate_task,
                .priv = tvseq_arm,
                .help = "Requires M/Tv, LV off, interval >=2 s. Sets 1/125 first.",
            },
            {
                .name = "Disarm + restore",
                .select = run_in_separate_task,
                .priv = tvseq_disarm,
                .help = "Restore the Tv captured at arm time.",
            },
            {
                .name = "Dump sequence log",
                .select = run_in_separate_task,
                .priv = tvseq_dump,
                .help = "Write the RAM log to TVSEQ.LOG.",
            },
            {
                .name = "State",
                .update = tvseq_display,
                .help = "Armed state and next sequence value.",
            },
            MENU_EOL
        },
    },
};

static unsigned int tvseq_init(void)
{
    menu_add("Shoot", tvseq_menu, COUNT(tvseq_menu));
    return 0;
}

static unsigned int tvseq_deinit(void)
{
    if (tvseq_armed)
        tvseq_restore("module deinit");

    menu_remove("Tv sequence", tvseq_menu, COUNT(tvseq_menu));
    return 0;
}

MODULE_CBRS_START()
    MODULE_CBR(CBR_INTERVALOMETER, tvseq_interval_cbr, 0)
    MODULE_CBR(CBR_SECONDS_CLOCK, tvseq_clock_cbr, 0)
MODULE_CBRS_END()

MODULE_INFO_START()
    MODULE_INIT(tvseq_init)
    MODULE_DEINIT(tvseq_deinit)
MODULE_INFO_END()
