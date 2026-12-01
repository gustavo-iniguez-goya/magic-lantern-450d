/**
 * nightcap - cap the shutter time of an Av + Auto ISO timelapse.
 *
 * The 450D has no usable AE meter property in M mode, but Av + Auto ISO
 * meters normally.  This module uses the Av exposure (or a fresh
 * half-shutter metering in Av) to decide when the shutter would become too
 * long.  It then switches to M, sets the capped shutter and computes the ISO
 * needed to keep the same exposure, optionally opening the aperture first.
 *
 * It runs from CBR_INTERVALOMETER, i.e. after each interval shot, and prepares
 * the next shot.
 *
 * The Auto ISO value is not always cached at CBR time: PROP_ISO_AUTO is only
 * published reliably after a half-shutter press on this body.  When the
 * cached ISO is 0 the module performs a fresh Av meter; if that also fails it
 * still caps the shutter and assumes ISO 1600 rather than leaving the camera
 * in Av taking over-cap shots.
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

/* The Canon 450D Tv list has 52 entries (1/4000 ... 30").  Keep a little
 * headroom in case the port gains a body with a longer list. */
#define NC_SHUTTER_MAX 64
#define NC_LABEL_LEN   16

/* Index of "Max shutter" in nc_menu[0].children.  Keep in sync with the
 * menu declaration below. */
#define NC_CHILD_MAX_SHUTTER 1

static CONFIG_INT("nightcap.enabled", nc_enabled, 0);
static CONFIG_INT("nightcap.cap", nc_cap_legacy, 5);      /* old seconds value */
static CONFIG_INT("nightcap.cap_idx", nc_cap_index, -1);  /* index into Tv list */
static CONFIG_INT("nightcap.auto_av", nc_auto_av, 0);
static CONFIG_INT("nightcap.remeter", nc_remeter, 5);
static CONFIG_INT("nightcap.log", nc_log, 1);

static int nc_base_av;
static int nc_shots_in_m;

static int nc_shutter_raw[NC_SHUTTER_MAX];
static char nc_shutter_labels[NC_SHUTTER_MAX][NC_LABEL_LEN];
static const char *nc_shutter_choices[NC_SHUTTER_MAX];
static int nc_shutter_count;

extern int prop_get_value(unsigned property, void **addr, size_t *len);
extern int display_idle();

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

    if (!nc_log)
        return;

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

/* Canon's shutter/aperture formatters use the Canon font glyphs for "f/"
 * and "1/".  Expand them to ASCII so the menu and the card log are readable
 * without the Canon font. */
static void nc_ascii_copy(char *dst, size_t size, const char *src)
{
    size_t o = 0;

    if (!dst || size == 0)
        return;
    if (!src)
        src = "";

    for (size_t i = 0; src[i] && o + 1 < size; i++)
    {
        unsigned char c = (unsigned char)src[i];

        if (c == 0x82)          /* SYM_1_SLASH */
        {
            if (o + 2 >= size)
                break;
            dst[o++] = '1';
            dst[o++] = '/';
        }
        else if (c == 0x81)     /* SYM_F_SLASH */
        {
            if (o + 2 >= size)
                break;
            dst[o++] = 'f';
            dst[o++] = '/';
        }
        else
        {
            dst[o++] = (char)c;
        }
    }
    dst[o] = 0;
}

static void nc_format_tv(int raw, char *buf, size_t size)
{
    nc_ascii_copy(buf, size, lens_format_shutter(raw));
}

static void nc_format_av(int raw, char *buf, size_t size)
{
    nc_ascii_copy(buf, size, lens_format_aperture(raw));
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

/* Canon's 1/3-stop Tv sequence, longest to fastest.  The core
 * values_shutter table repeats/offsets several entries (for example raw 16
 * and 18 both show 32", raw 48 and 50 both show 2"), so the picker uses the
 * labels Canon actually displays.  The raw values still come from the core
 * round_450d_shutter() table; this is only the display text. */
static const char *nc_tv_labels[] =
{
    "30\"", "25\"", "20\"", "15\"", "13\"", "10\"", "8\"", "6\"",
    "5\"", "4\"", "3.2\"", "2.5\"", "2\"", "1.6\"", "1.3\"", "1\"",
    "0.8\"", "0.6\"", "0.5\"", "0.4\"", "0.3\"",
    "1/4", "1/5", "1/6", "1/8", "1/10", "1/13", "1/15", "1/20", "1/25",
    "1/30", "1/40", "1/50", "1/60", "1/80", "1/100", "1/125", "1/160",
    "1/200", "1/250", "1/320", "1/400", "1/500", "1/640", "1/800",
    "1/1000", "1/1250", "1/1600", "1/2000", "1/2500", "1/3200", "1/4000",
};

/* Build the allowed Tv list from the core 450D table.  round_450d_shutter()
 * maps any raw value to the nearest allowed one, so an allowed value is the
 * fixed point of that function.  The enumeration is ascending, matching the
 * display table above. */
static void nc_build_shutter_choices(void)
{
    nc_shutter_count = 0;

    for (int r = SHUTTER_MIN;
         r <= FASTEST_SHUTTER_SPEED_RAW && nc_shutter_count < NC_SHUTTER_MAX;
         r++)
    {
        if (round_450d_shutter(r) != r)
            continue;

        nc_shutter_raw[nc_shutter_count] = r;

        if (nc_shutter_count < (int)COUNT(nc_tv_labels))
            snprintf(nc_shutter_labels[nc_shutter_count],
                     sizeof(nc_shutter_labels[nc_shutter_count]), "%s",
                     nc_tv_labels[nc_shutter_count]);
        else
            nc_format_tv(r, nc_shutter_labels[nc_shutter_count],
                         sizeof(nc_shutter_labels[nc_shutter_count]));

        nc_shutter_choices[nc_shutter_count] = nc_shutter_labels[nc_shutter_count];
        nc_shutter_count++;
    }
}

static int nc_cap_index_for_raw(int raw)
{
    int best = 0;
    int bestd = 0x7fffffff;

    if (nc_shutter_count <= 0)
        return -1;

    raw = round_450d_shutter(raw);

    for (int i = 0; i < nc_shutter_count; i++)
    {
        int d = nc_shutter_raw[i] - raw;
        if (d < 0)
            d = -d;
        if (d < bestd)
        {
            bestd = d;
            best = i;
        }
    }
    return best;
}

static int nc_cap_raw(void)
{
    int i;

    if (nc_shutter_count <= 0)
        return 0;

    i = nc_cap_index;
    if (i < 0)
        i = 0;
    if (i >= nc_shutter_count)
        i = nc_shutter_count - 1;

    return nc_shutter_raw[i];
}

/* Use the Canon label when the value is in the allowed list, otherwise fall
 * back to the core formatter (for example a Tv Canon reported directly). */
static void nc_tv_label(int raw, char *buf, size_t size)
{
    for (int i = 0; i < nc_shutter_count; i++)
    {
        if (nc_shutter_raw[i] == raw)
        {
            snprintf(buf, size, "%s", nc_shutter_labels[i]);
            return;
        }
    }
    nc_format_tv(raw, buf, size);
}

static int nc_iso_for(int tv, int av, int ev)
{
    int sv = APEX10_RAW2TV(tv) + APEX10_RAW2AV(av) - ev;
    return APEX10_SV2RAW(sv);
}

/* Read the exposure Canon used.  Prefer fresh properties over the lens cache;
 * in Av + Auto ISO lens_info.raw_iso_auto may not be populated at CBR time. */
static void nc_read_meter(int *tv, int *iso)
{
    uint32_t p_tv = 0;
    uint32_t p_iso = 0;
    uint32_t p_auto = 0;

    int ok_tv = nc_read_prop(PROP_SHUTTER_AUTO, &p_tv);
    int ok_iso = nc_read_prop(PROP_ISO, &p_iso);
    int ok_auto = nc_read_prop(PROP_ISO_AUTO, &p_auto);

    *tv = (ok_tv && p_tv) ? (int)p_tv : (int)lens_info.raw_shutter;
    *iso = (ok_iso && p_iso) ? (int)p_iso
         : (ok_auto && p_auto) ? (int)p_auto
         : (int)lens_info.raw_iso_auto;

    nc_logf("meter: props tv=%d iso=%d iso_auto=%d lens tv=%d iso=%d auto=%d",
            ok_tv ? (int)p_tv : -1,
            ok_iso ? (int)p_iso : -1,
            ok_auto ? (int)p_auto : -1,
            lens_info.raw_shutter, lens_info.raw_iso, lens_info.raw_iso_auto);
}

static void nc_set_m(int tv_src, int av_src, int iso_src)
{
    char capbuf[NC_LABEL_LEN];
    char avbuf[NC_LABEL_LEN];

    if (!nc_base_av)
        nc_base_av = av_src;
    if (nc_base_av)
        av_src = nc_base_av;

    int tv_cap = nc_cap_raw();
    if (!tv_cap || !tv_src || !av_src || !iso_src)
    {
        nc_logf("set M: bad input tv=%d av=%d iso=%d cap=%d",
                tv_src, av_src, iso_src, tv_cap);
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

        if (av_min <= 0)
            av_min = cand;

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

    nc_tv_label(tv_cap, capbuf, sizeof(capbuf));
    nc_format_av(av_src, avbuf, sizeof(avbuf));

    nc_logf("set M: source tv=%d (%d ms) av=%d (%s) iso=%d (%d)",
            tv_src, raw2shutter_ms(tv_src),
            av_src, avbuf,
            iso_src, raw2iso(iso_src));

    nc_format_av(av_target, avbuf, sizeof(avbuf));
    nc_logf("set M: target tv=%d (%s) av=%d (%s) iso=%d (%d) ev=%d",
            tv_cap, capbuf,
            av_target, avbuf,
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
    int cap = nc_cap_raw();

    if (!cap)
    {
        nc_logf("decide: no shutter cap configured");
        return;
    }

    if (!tv || !iso)
    {
        nc_logf("decide: invalid meter values tv=%d iso=%d", tv, iso);
        return;
    }

    char tvbuf[NC_LABEL_LEN];
    char capbuf[NC_LABEL_LEN];
    nc_tv_label(tv, tvbuf, sizeof(tvbuf));
    nc_tv_label(cap, capbuf, sizeof(capbuf));

    if (tv >= cap)
    {
        if (shooting_mode == SHOOTMODE_M)
        {
            nc_logf("decide: below cap (%s <= %s); back to Av", tvbuf, capbuf);
            set_shooting_mode(SHOOTMODE_AV);
            if (nc_base_av)
                lens_set_rawaperture(nc_base_av);
            lens_set_rawiso(0);
        }
        else
        {
            nc_logf("decide: Av shot %s <= cap %s", tvbuf, capbuf);
        }
        return;
    }

    nc_logf("decide: over cap (%s > %s); switching to M", tvbuf, capbuf);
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
        int tv = 0;
        int iso = 0;

        if (!nc_base_av)
            nc_base_av = lens_info.raw_aperture;

        nc_read_meter(&tv, &iso);

        char capbuf[NC_LABEL_LEN];
        nc_tv_label(nc_cap_raw(), capbuf, sizeof(capbuf));
        nc_logf("Av shot: tv=%d (%d ms) av=%d iso=%d (%d) cap=%s",
                tv, raw2shutter_ms(tv),
                lens_info.raw_aperture,
                iso, raw2iso(iso), capbuf);

        /* Auto ISO and the Av Tv value are only reliable after a
         * half-shutter press on this body. */
        if (!tv || !iso)
        {
            int mtv = 0;
            int miso = 0;

            if (nc_meter_av(&mtv, &miso))
            {
                tv = mtv;
                iso = miso;
            }
            else
            {
                nc_logf("meter: fresh Av meter failed (tv=%d iso=%d)",
                        mtv, miso);
            }
        }

        int base_av = nc_base_av ? nc_base_av : lens_info.raw_aperture;

        if (tv && iso)
        {
            nc_decide_av(tv, base_av, iso);
        }
        else if (tv)
        {
            /* Fail safe: a dark Av shot that exceeded the cap has almost
             * certainly already maxed Auto ISO.  Assume 1600 and cap it. */
            nc_logf("decide: ISO unknown; capping with assumed ISO %d",
                    raw2iso(NC_MAX_ISO_RAW));
            nc_set_m(tv, base_av, NC_MAX_ISO_RAW);
        }
        else
        {
            nc_logf("decide: no exposure reading; cannot cap yet");
        }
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

static MENU_UPDATE_FUNC(nc_max_shutter_display)
{
    if (nc_shutter_count > 0)
    {
        if (nc_cap_index < 0)
            nc_cap_index = 0;
        if (nc_cap_index >= nc_shutter_count)
            nc_cap_index = nc_shutter_count - 1;
        MENU_SET_VALUE("%s", nc_shutter_choices[nc_cap_index]);
    }
    else
    {
        MENU_SET_VALUE("n/a");
    }
}

static MENU_UPDATE_FUNC(nc_display)
{
    if (nc_enabled)
    {
        char capbuf[NC_LABEL_LEN];
        nc_tv_label(nc_cap_raw(), capbuf, sizeof(capbuf));
        MENU_SET_VALUE("ON, max %s%s", capbuf,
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
        .select = menu_open_submenu,
        .max = 1,
        .update = nc_display,
        .help = "Cap the shutter in an Av + Auto ISO timelapse.",
        .help2 = "After each shot, checks the Av exposure. If it exceeds the "
                 "cap, switches to M at the cap and raises ISO.",
        .children = (struct menu_entry[])
        {
            {
                .name = "Enabled",
                .priv = &nc_enabled,
                .max = 1,
                .help = "Enable the Night cap shutter limiter.",
            },
            {
                .name = "Max shutter",
                .priv = &nc_cap_index,
                .min = 0,
                .max = 0,       /* set to the Tv list count at init */
                .choices = NULL, /* filled at init */
                .update = nc_max_shutter_display,
                .help = "Longest shutter allowed before switching to M.",
                .help2 = "SET opens the list of Canon Tv values.",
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
            {
                .name = "Log",
                .priv = &nc_log,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Write NIGHTCAP.LOG on the card.",
                .help2 = "<card>:/ML/LOGS/NIGHTCAP.LOG",
            },
            MENU_EOL
        }
    },
};

static unsigned int nc_init(void)
{
    nc_build_shutter_choices();

    if (nc_shutter_count != (int)COUNT(nc_tv_labels))
        printf("[NIGHTCAP] Tv count %d, labels %d\n",
               nc_shutter_count, (int)COUNT(nc_tv_labels));

    if (nc_shutter_count > 0)
    {
        if (nc_cap_index < 0 || nc_cap_index >= nc_shutter_count)
        {
            /* Migrate the old seconds value (nightcap.cap) once. */
            int legacy = COERCE(nc_cap_legacy, 1, 30);
            int raw = shutter_ms_to_raw(legacy * 1000);
            nc_cap_index = nc_cap_index_for_raw(raw);
        }

        nc_menu[0].children[NC_CHILD_MAX_SHUTTER].max = nc_shutter_count - 1;
        nc_menu[0].children[NC_CHILD_MAX_SHUTTER].choices = nc_shutter_choices;
    }
    else
    {
        printf("[NIGHTCAP] no shutter table; Max shutter unavailable\n");
    }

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
    MODULE_CONFIG(nc_cap_legacy)
    MODULE_CONFIG(nc_cap_index)
    MODULE_CONFIG(nc_auto_av)
    MODULE_CONFIG(nc_remeter)
    MODULE_CONFIG(nc_log)
MODULE_CONFIGS_END()
