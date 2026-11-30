/**
 * nightcap - cap the shutter time of an Av + Auto ISO timelapse.
 *
 * The 450D has no usable AE meter property in M mode, but Av + Auto ISO
 * meters normally.  This module uses the last Av exposure (or a fresh
 * half-shutter metering in Av) to decide when the shutter would become too
 * long.  It then switches to M, sets the capped shutter and computes the ISO
 * needed to keep the same exposure, optionally opening the aperture first.
 *
 * It runs from CBR_INTERVALOMETER, i.e. after each interval shot, and prepares
 * the next shot.
 *
 * Investigation module: it writes only runtime exposure properties and the
 * runtime shooting mode.
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <config.h>
#include <property.h>
#include <lens.h>
#include <shoot.h>
#include <gui-common.h>
#include <fio-ml.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>

#define NC_LOG_NAME "ML/LOGS/NIGHTCAP.LOG"

#ifdef CONFIG_450D
#define NC_MAX_ISO_RAW 104   /* ISO 1600 */
#else
#define NC_MAX_ISO_RAW MAX_ISO
#endif
#define NC_MIN_ISO_RAW 72    /* ISO 100 */

static CONFIG_INT("nightcap.enabled", nc_enabled, 0);
static CONFIG_INT("nightcap.cap", nc_cap, 5);
static CONFIG_INT("nightcap.auto_av", nc_auto_av, 0);
static CONFIG_INT("nightcap.remeter", nc_remeter, 5);

static int nc_base_av;
static int nc_shots_in_m;

extern int prop_get_value(unsigned property, void **addr, size_t *len);
extern int display_idle();
extern int round_450d_iso(int raw);

static const char *nc_drive(void)
{
    struct card_info *card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

static void nc_logf(const char *fmt, ...)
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

    printf("[NIGHTCAP] %s\n", line);

    if (gui_menu_shown())
        return;

    int p = snprintf(path, sizeof(path), "%s:/%s", nc_drive(), NC_LOG_NAME);
    if (p <= 0 || p >= (int)sizeof(path))
        return;

    FILE *f = FIO_CreateFileOrAppend(path);
    if (!f)
        return;

    FIO_WriteFile(f, line, n);
    FIO_WriteFile(f, "\n", 1);
    FIO_CloseFile(f);
}

static int nc_read_prop(unsigned prop, uint32_t *out)
{
    void *p = 0;
    size_t len = 0;

    if (prop_get_value(prop, &p, &len) != 0 || !p || len == 0 || len > 4)
        return 0;

    uint32_t v = 0;
    memcpy(&v, p, len);
    *out = v;
    return 1;
}

static int nc_cap_raw(void)
{
    int ms = MAX(nc_cap, 1) * 1000;
    int raw = shutter_ms_to_raw(ms);
    return raw;
}

static int nc_iso_for(int tv, int av, int ev)
{
    int sv = APEX10_RAW2TV(tv) + APEX10_RAW2AV(av) - ev;
    return APEX10_SV2RAW(sv);
}

static void nc_set_m(int tv_src, int av_src, int iso_src)
{
    if (!nc_base_av)
        nc_base_av = av_src;
    if (nc_base_av)
        av_src = nc_base_av;

    int tv_cap = nc_cap_raw();
    if (!tv_cap || !tv_src || !av_src || !iso_src)
    {
        nc_logf("set M: bad input tv=%d av=%d iso=%d", tv_src, av_src, iso_src);
        return;
    }

    int ev = APEX10_RAW2TV(tv_src)
           + APEX10_RAW2AV(av_src)
           - APEX10_RAW2SV(iso_src);

    int av_target = av_src;
    int iso_target = nc_iso_for(tv_cap, av_target, ev);

    if (nc_auto_av)
    {
        int av_min = lens_info.raw_aperture_min;
        int cand = av_src;

        while (iso_target > NC_MAX_ISO_RAW && cand > av_min)
        {
            cand = MAX(av_min, cand - 8); /* one stop */
            int iso2 = nc_iso_for(tv_cap, cand, ev);
            if (iso2 < iso_target)
            {
                iso_target = iso2;
                av_target = cand;
            }
            if (cand == av_min)
                break;
        }
    }

    if (iso_target < NC_MIN_ISO_RAW)
        iso_target = NC_MIN_ISO_RAW;
    if (iso_target > NC_MAX_ISO_RAW)
        iso_target = NC_MAX_ISO_RAW;
    iso_target = round_450d_iso(iso_target);

    nc_logf("set M: source tv=%d (%d ms) av=%d (%s) iso=%d (%d)",
            tv_src, raw2shutter_ms(tv_src),
            av_src, lens_format_aperture(av_src),
            iso_src, raw2iso(iso_src));
    nc_logf("set M: target tv=%d (%s) av=%d (%s) iso=%d (%d) ev=%d",
            tv_cap, lens_format_shutter(tv_cap),
            av_target, lens_format_aperture(av_target),
            iso_target, raw2iso(iso_target), ev);

    set_shooting_mode(SHOOTMODE_M);

    int ok_tv = lens_set_rawshutter(tv_cap);
    int ok_av = lens_set_rawaperture(av_target);
    int ok_iso = lens_set_rawiso(iso_target);

    nc_logf("set M: applied tv=%d av=%d iso=%d (ok %d/%d/%d)",
            tv_cap, av_target, iso_target, ok_tv, ok_av, ok_iso);

    nc_shots_in_m = 0;
}

static int nc_meter_av(int *ta, int *ia)
{
    int base_av = nc_base_av ? nc_base_av : lens_info.raw_aperture;

    nc_logf("meter: switching to Av (base av=%d)", base_av);
    set_shooting_mode(SHOOTMODE_AV);

    if (base_av)
        lens_set_rawaperture(base_av);
    lens_set_rawiso(0); /* Auto ISO */

    for (int i = 0; i < 40 && !display_idle(); i++)
        msleep(50);

    fake_simple_button(BGMT_PRESS_HALFSHUTTER);
    msleep(800);

    nc_logf("meter: half-shutter hs=%d", get_halfshutter_pressed());

    uint32_t tv = 0;
    uint32_t iso = 0;
    int ok_tv = nc_read_prop(PROP_SHUTTER_AUTO, &tv);
    int ok_iso = nc_read_prop(PROP_ISO_AUTO, &iso);

    fake_simple_button(BGMT_UNPRESS_HALFSHUTTER);

    *ta = ok_tv ? (int)tv : 0;
    *ia = ok_iso ? (int)iso : 0;

    nc_logf("meter: ta=%d (%d ms) ia=%d (%d) ok=%d/%d",
            *ta, raw2shutter_ms(*ta), *ia, raw2iso(*ia), ok_tv, ok_iso);

    return ok_tv && ok_iso && *ta > 0 && *ia > 0;
}

static void nc_decide_av(int tv, int av, int iso)
{
    int cap_ms = MAX(nc_cap, 1) * 1000;

    if (!tv || !iso)
    {
        nc_logf("decide: invalid meter values; keeping current mode");
        return;
    }

    if (raw2shutter_ms(tv) <= cap_ms)
    {
        if (shooting_mode == SHOOTMODE_M)
        {
            nc_logf("decide: below cap (%d <= %d ms); back to Av",
                    raw2shutter_ms(tv), cap_ms);
            set_shooting_mode(SHOOTMODE_AV);
            if (nc_base_av)
                lens_set_rawaperture(nc_base_av);
            lens_set_rawiso(0);
        }
        else
        {
            nc_logf("decide: Av shot %d ms <= cap %d ms",
                    raw2shutter_ms(tv), cap_ms);
        }
        return;
    }

    nc_logf("decide: over cap (%d > %d ms); switching to M",
            raw2shutter_ms(tv), cap_ms);
    nc_set_m(tv, av, iso);
}

static unsigned int nc_cbr(unsigned int ctx)
{
    (void)ctx;

    if (!nc_enabled || !is_intervalometer_running())
        return 0;
    if (lv || gui_menu_shown())
        return 0;

    if (shooting_mode == SHOOTMODE_AV)
    {
        int tv = lens_info.raw_shutter;
        int iso = lens_info.raw_iso ? lens_info.raw_iso : lens_info.raw_iso_auto;

        if (!nc_base_av)
            nc_base_av = lens_info.raw_aperture;

        nc_logf("Av shot: tv=%d (%d ms) av=%d iso=%d (%d) cap=%ds",
                tv, raw2shutter_ms(tv),
                lens_info.raw_aperture,
                iso, raw2iso(iso), nc_cap);

        nc_decide_av(tv, nc_base_av ? nc_base_av : lens_info.raw_aperture, iso);
    }
    else if (shooting_mode == SHOOTMODE_M)
    {
        nc_shots_in_m++;

        if (nc_remeter > 0 && (nc_shots_in_m % nc_remeter) == 0)
        {
            int ta = 0;
            int ia = 0;
            if (nc_meter_av(&ta, &ia))
            {
                nc_decide_av(ta, nc_base_av ? nc_base_av : lens_info.raw_aperture, ia);
            }
            else
            {
                nc_logf("meter failed; staying in M");
                set_shooting_mode(SHOOTMODE_M);
            }
        }
        else
        {
            nc_logf("M shot: keeping settings (remeter in %d)",
                    nc_remeter - (nc_shots_in_m % nc_remeter));
        }
    }

    return 0;
}

static MENU_UPDATE_FUNC(nc_display)
{
    if (nc_enabled)
    {
        MENU_SET_VALUE("ON, max %ds%s", nc_cap,
                       nc_auto_av ? ", auto Av" : "");
        if (nc_remeter > 0)
            MENU_SET_RINFO("remeter %d", nc_remeter);
    }
    else
    {
        MENU_SET_VALUE("OFF");
    }
}

static struct menu_entry nc_menu[] =
{
    {
        .name = "Night cap",
        .priv = &nc_enabled,
        .max = 1,
        .update = nc_display,
        .help = "Cap the shutter in an Av + Auto ISO timelapse.",
        .help2 = "After each shot, checks the Av exposure. If it exceeds the "
                 "cap, switches to M at the cap and raises ISO.",
        .children = (struct menu_entry[])
        {
            {
                .name = "Max shutter",
                .priv = &nc_cap,
                .max = 30,
                .unit = UNIT_TIME,
                .help = "Longest shutter allowed before switching to M.",
            },
            {
                .name = "Auto aperture",
                .priv = &nc_auto_av,
                .max = 1,
                .help = "Open the aperture at night before raising ISO.",
            },
            {
                .name = "Remeter every",
                .priv = &nc_remeter,
                .max = 100,
                .unit = UNIT_DEC,
                .help = "In M mode, check Av metering every N shots (0 = off).",
            },
            MENU_EOL
        }
    },
};

static unsigned int nc_init(void)
{
    menu_add("Intervalometer", nc_menu, COUNT(nc_menu));
    return 0;
}

static unsigned int nc_deinit(void)
{
    menu_remove("Intervalometer", nc_menu, COUNT(nc_menu));
    return 0;
}

MODULE_CBRS_START()
    MODULE_CBR(CBR_INTERVALOMETER, nc_cbr, 0)
MODULE_CBRS_END()

MODULE_INFO_START()
    MODULE_INIT(nc_init)
    MODULE_DEINIT(nc_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(nc_enabled)
    MODULE_CONFIG(nc_cap)
    MODULE_CONFIG(nc_auto_av)
    MODULE_CONFIG(nc_remeter)
MODULE_CONFIGS_END()
