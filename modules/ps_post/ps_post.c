/**
 * ps_post - apply a Picture Style-like look to an existing JPEG.
 *
 * Menu: Shoot -> Picture Styles.
 */

#include "ps_post.h"

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <shoot.h>
#include <fio-ml.h>
#include <config.h>
#include <gui-common.h>
#include <propvalues.h>
#include <property.h>
#include <lens.h>
#include <tasks.h>
#include <mem.h>

#include <stdio.h>
#include <stdarg.h>
#include <string.h>

volatile int ps_post_cancel;
volatile int ps_auto_pending;

static volatile int ps_auto_stop;
static volatile int ps_auto_alive;
static char ps_auto_last[128];
static uint32_t ps_auto_baseline_ms;

int ps_style_idx;
CONFIG_INT("ps_post.style_code", ps_style_code, 0);
#ifdef FEATURE_ROM_JPEG_DECODER
#define PS_HW_JPEG_DEFAULT 1
CONFIG_INT("ps_post.hw_jpeg", ps_hw_jpeg, PS_HW_JPEG_DEFAULT);
CONFIG_INT("ps_post.hw_max_kb", ps_hw_max_kb, 12288);
CONFIG_INT("ps_post.rom_defaults_v1", ps_rom_defaults_v1, 0);
#else
int ps_hw_jpeg;
int ps_hw_max_kb;
#endif
CONFIG_INT("ps_post.log", ps_log_enabled, 0);
CONFIG_INT("ps_post.capture", ps_cap_enabled, 0);
CONFIG_INT("ps_post.cap_cache", ps_cap_cache, 0);
CONFIG_INT("ps_post.auto", ps_auto_post, 1);
CONFIG_INT("ps_post.overwrite", ps_overwrite_src, 0);
CONFIG_INT("ps_post.refresh", ps_refresh_index, 1);
CONFIG_INT("ps_post.progress", ps_progress_screen, 1);
CONFIG_INT("ps_post.model", ps_post_model, 1);
CONFIG_INT("ps_post.scale", ps_post_scale, 0);
CONFIG_INT("ps_post.wbiso", ps_wbiso_on, 1);

/* Camera state saved before the first style-driven WB/ISO change.  The
 * applied_* values are what the module last wrote, so a restore can skip a
 * parameter the user changed afterwards.  Both sets are persisted: the
 * camera's own WB/ISO survive a power cycle, so the restore must too. */
CONFIG_INT("ps_post.cam_saved", ps_cam_saved, 0);
CONFIG_INT("ps_post.save_wb_mode", ps_save_wb_mode, 0);
CONFIG_INT("ps_post.save_gm", ps_save_gm, 0);
CONFIG_INT("ps_post.save_ba", ps_save_ba, 0);
CONFIG_INT("ps_post.save_iso", ps_save_iso, 0);
CONFIG_INT("ps_post.app_wb", ps_app_wb, 0);
CONFIG_INT("ps_post.app_wb_mode", ps_app_wb_mode, 0);
CONFIG_INT("ps_post.app_gm", ps_app_gm, 0);
CONFIG_INT("ps_post.app_ba", ps_app_ba, 0);
CONFIG_INT("ps_post.app_iso", ps_app_iso, 0);
CONFIG_INT("ps_post.app_iso_raw", ps_app_iso_raw, 0);

/* State-only config variables.  Referencing the descriptors keeps the linker
 * from dropping them, without listing internal state in the module config
 * menu (ps_wbiso_on is the user-facing one). */
static struct config_var *const __attribute__((used)) ps_cam_config_keep[] =
{
    &__config_ps_cam_saved,
    &__config_ps_save_wb_mode,
    &__config_ps_save_gm,
    &__config_ps_save_ba,
    &__config_ps_save_iso,
    &__config_ps_app_wb,
    &__config_ps_app_wb_mode,
    &__config_ps_app_gm,
    &__config_ps_app_ba,
    &__config_ps_app_iso,
    &__config_ps_app_iso_raw,
};

static int ps_style_last_index = -1;
static int ps_cam_apply_pending;
static uint32_t ps_code_pack(const char *code);

/* The 450D keeps the remembered JPEG size in 2f/31 even in RAW mode; 30 holds
 * the actual capture format.  The hook requires the JPEG bit in all three. */
volatile uint32_t ps_quality2;
volatile uint32_t ps_quality3;

PROP_HANDLER(PROP_PIC_QUALITY2)
{
    ps_quality2 = buf[0];
}

PROP_HANDLER(PROP_PIC_QUALITY3)
{
    ps_quality3 = buf[0];
}

static volatile int ps_busy;
static char ps_status[64] = "idle";
static char ps_last_path[128];
static int ps_styles_loaded_once;

/* Defined in ps_post_editor.c. */
extern struct menu_entry ps_editor_children[];
extern void ps_editor_open(void *priv, int delta);

static const char *ps_drive(void)
{
    struct card_info *card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

static void ps_set_status(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ps_status, sizeof(ps_status), fmt, ap);
    va_end(ap);
}

void ps_log(const char *fmt, ...)
{
    if (!ps_log_enabled)
        return;

    char line[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    char path[48];
    int n = snprintf(path, sizeof(path), "%s:/ML/LOGS/PSTYLE.LOG", ps_drive());
    if (n <= 0 || n >= (int)sizeof(path))
        return;

    FILE *f = FIO_CreateFileOrAppend(path);
    if (!f)
    {
        static int log_dir_created = 0;
        if (!log_dir_created)
        {
            FIO_CreateDirectory("ML/LOGS");
            log_dir_created = 1;
        }
        f = FIO_CreateFileOrAppend("ML/LOGS/PSTYLE.LOG");
    }
    if (!f)
        return;

    FIO_WriteFile(f, line, (int)strlen(line));
    FIO_WriteFile(f, "\n", 1);
    FIO_CloseFile(f);
}

void ps_statusbar(const char *msg, int duration)
{
    if (ps_overlay_active())
        return;
    statusbar_message(msg, duration);
}

static int ps_wait_idle(void)
{    if (PLAY_MODE || QR_MODE)
        exit_play_qr_mode();

    for (int i = 0; i < 60; i++)
    {
        if (!gui_menu_shown() && !PLAY_MODE && !QR_MODE)
            return 1;
        msleep(100);
    }

    return 0;
}

void ps_apply_task(int arg)
{
    (void)arg;

    if (ps_busy)
    {
        ps_set_status("busy");
        return;
    }

    ps_busy = 1;
    ps_post_cancel = 0;
    ps_last_path[0] = 0;

    ps_set_status("starting");
    ps_statusbar("PicStyles: starting", 0);

    if (!ps_wait_idle())
    {
        ps_set_status("camera busy");
        ps_statusbar("PicStyles: camera busy", 5000);
        ps_busy = 0;
        return;
    }

    char path[128];
    if (!ps_scan_newest_jpeg(path, sizeof(path)))
    {
        ps_set_status("no JPEG found");
        ps_statusbar("PicStyles: no JPEG found", 5000);
        ps_log("no JPEG found");
        ps_busy = 0;
        return;
    }

    const ps_style_t *style = ps_style_get(ps_style_idx);
    if (!style)
    {
        ps_set_style_index(0);
        style = ps_style_get(0);
    }

    if (!style)
    {
        ps_set_status("no style");
        ps_statusbar("PicStyles: no style", 5000);
        ps_busy = 0;
        return;
    }

    ps_style_code = (int)ps_code_pack(style->code);
    ps_style_last_index = ps_style_idx;

    ps_overlay_show(style);

    ps_set_status("processing");
    ps_log("start src=%s style=%s idx=%d", path, style->name, ps_style_idx);

    char out[128];
    int r = ps_process_jpeg(path, style, out, sizeof(out));

    if (r != 0 && r != -90 && r != -100 &&
        !(ps_overwrite_src && (r == -102 || r == -103)))
    {
        ps_log("retry %d (%s) src=%s size=%d",
                r, ps_error_name(r), path, (int)ps_last_src_size);
        msleep(250);
        if (ps_post_cancel)
            r = -90;
        else
            r = ps_process_jpeg(path, style, out, sizeof(out));
    }

    ps_overlay_hide();

    if (r == 0)
    {
        snprintf(ps_last_path, sizeof(ps_last_path), "%s", out);
        if (ps_overwrite_src)
        {
            ps_set_status("replaced %d ms", (int)ps_last_apply_ms);
            ps_statusbar("PicStyles: replaced", 5000);
        }
        else
        {
            ps_set_status("done %d ms", (int)ps_last_apply_ms);
            ps_statusbar("PicStyles: done", 5000);
        }
        ps_log("ok out=%s src_size=%d ms=%d", out, (int)ps_last_src_size,
               (int)ps_last_apply_ms);
    }
    else
    {
        ps_set_status("error %d", r);
        ps_statusbar("PicStyles: failed", 5000);
        ps_log("failed %d (%s) src=%s size=%d",
                r, ps_error_name(r), path, (int)ps_last_src_size);
    }

    ps_busy = 0;
}

/* Re-scan the last styled file in Canon's FC catalog and drop its RSC
 * thumbnail cache item.  This is the manual test path; the automatic call
 * after a successful overwrite can be enabled once this is verified. */
static void ps_refresh_task(int arg)
{
    (void)arg;

    if (ps_busy)
    {
        ps_set_status("busy");
        return;
    }

    if (!ps_last_path[0])
    {
        ps_set_status("no last file");
        ps_statusbar("PicStyles: no last file", 5000);
        return;
    }

    ps_busy = 1;

    if (!ps_wait_idle())
    {
        ps_set_status("camera busy");
        ps_statusbar("PicStyles: camera busy", 5000);
        ps_busy = 0;
        return;
    }

    if (ps_refresh_canon_path(ps_last_path))
    {
        ps_set_status("refresh r=%d c=%d",
                      ps_refresh_rescan_rc, ps_refresh_rsc_rc);
        ps_statusbar("PicStyles: refresh done", 5000);
    }
    else
    {
        ps_set_status("not a DCIM file");
        ps_statusbar("PicStyles: not a DCIM file", 5000);
    }

    ps_busy = 0;
}

/* Auto post worker.  The capture hook only sets ps_auto_pending(); this task
 * waits for the file to appear and reuses the manual apply path. */
static void ps_auto_task(void *unused)
{
    (void)unused;

    ps_auto_alive = 1;

    while (!ps_auto_stop && !ml_shutdown_requested)
    {
        msleep(500);

        if (!ps_auto_post)
            continue;

        /* Establish a baseline once so old photos are not treated as new. */
        if (ps_auto_last[0] == 0 && !ps_auto_pending)
        {
            uint32_t now = get_ms_clock_value();
            if (!ps_busy && !lens_info.job_state && !gui_menu_shown() &&
                !PLAY_MODE && !QR_MODE &&
                (uint32_t)(now - ps_auto_baseline_ms) >= 5000)
            {
                ps_auto_baseline_ms = now;
                char base[128];
                if (ps_scan_newest_jpeg(base, sizeof(base)))
                    snprintf(ps_auto_last, sizeof(ps_auto_last), "%s", base);
            }
            continue;
        }

        if (!ps_auto_pending)
            continue;

        if (ps_busy || lens_info.job_state || gui_menu_shown() ||
            PLAY_MODE || QR_MODE)
            continue;

        /* The hook runs before the file is closed; wait for a new name. */
        char path[128];
        int found = 0;

        for (int i = 0; i < 20 && !found; i++)
        {
            if (ps_scan_newest_jpeg(path, sizeof(path)) &&
                (ps_auto_last[0] == 0 || strcmp(path, ps_auto_last) != 0))
                found = 1;
            else
                msleep(250);
        }

        if (!found)
        {
            ps_auto_pending = 0;
            continue;
        }

        ps_auto_pending = 0;
        snprintf(ps_auto_last, sizeof(ps_auto_last), "%s", path);

        if (ps_auto_stop || ml_shutdown_requested)
            break;

        ps_log("auto: apply %s", path);
        ps_apply_task(0);
    }

    ps_auto_alive = 0;
}

static MENU_UPDATE_FUNC(ps_hw_display)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    MENU_SET_VALUE(ps_hw_jpeg ? "ON" : "OFF");
#else
    MENU_SET_ENABLED(0);
    MENU_SET_VALUE("Not built");
#endif
}

static MENU_UPDATE_FUNC(ps_status_display)
{
    if (ps_busy)
        MENU_SET_VALUE("processing...");
    else if (ps_last_path[0])
        MENU_SET_VALUE("%s -> %s", ps_status, ps_last_path);
    else
        MENU_SET_VALUE("%s", ps_status);
}

/* Loaded user names only.  The menu points at this array;
 * ps_styles_refresh_menu() keeps it in sync. */
static const char *ps_style_choices[PS_MAX_STYLES];

static struct menu_entry ps_menu_children[];

/* Implemented in ps_post_capture.c. */
void ps_capture_init(void);
void ps_capture_deinit(void);
void ps_capture_refresh_quality(void);
void ps_cap_toggle(void *priv, int delta);
MENU_UPDATE_FUNC(ps_cap_display);
MENU_UPDATE_FUNC(ps_cap_q1_display);
MENU_UPDATE_FUNC(ps_cap_q23_display);
extern int ps_cap_rows_limit;
extern int ps_cap_dry;
extern int ps_cap_cache;
extern const char *ps_cap_rows_choices[];

static uint32_t ps_code_pack(const char *code)
{
    uint32_t v = 0;

    if (!code)
        return 0;
    for (int i = 0; i < 4 && code[i]; i++)
        v |= (uint32_t)(uint8_t)code[i] << (8 * i);
    return v;
}

static void ps_code_unpack(uint32_t v, char out[PS_CODE_LEN])
{
    int i;

    for (i = 0; i < 4; i++)
        out[i] = (char)((v >> (8 * i)) & 0xFF);
    out[i] = 0;
}

static int ps_find_style_code(const char *code)
{
    int total = ps_total_style_count();

    for (int i = 0; i < total; i++)
        if (!strcmp(ps_user_styles[i].code, code))
            return i;
    return -1;
}

static void ps_style_resolve_code(void)
{
    int total = ps_total_style_count();
    int found = -1;
    char code[PS_CODE_LEN];

    if (total < 1)
    {
        ps_style_idx = 0;
        ps_style_last_index = 0;
        return;
    }

    if (ps_style_code)
    {
        ps_code_unpack((uint32_t)ps_style_code, code);
        found = ps_find_style_code(code);
        if (found < 0)
            printf("[PS] saved style code %s not found\n", code);
    }

    if (found < 0)
        found = 0;

    ps_style_idx = found;
    ps_style_code = (int)ps_code_pack(ps_user_styles[found].code);
    ps_style_last_index = found;
}

MENU_UPDATE_FUNC(ps_style_update)
{
    int total = ps_total_style_count();

    if (total < 1)
    {
        ps_style_last_index = ps_style_idx;
        return;
    }

    if (ps_style_idx < 0)
        ps_style_idx = 0;
    if (ps_style_idx >= total)
        ps_style_idx = total - 1;

    if (ps_style_idx != ps_style_last_index)
    {
        ps_style_code = (int)ps_code_pack(ps_user_styles[ps_style_idx].code);
        ps_style_last_index = ps_style_idx;
    }
}

void ps_set_style_index(int index)
{
    int total = ps_total_style_count();

    if (total < 1)
    {
        ps_style_idx = 0;
        ps_style_last_index = 0;
        return;
    }

    if (index < 0)
        index = 0;
    if (index >= total)
        index = total - 1;

    ps_style_idx = index;
    ps_style_code = (int)ps_code_pack(ps_user_styles[index].code);
    ps_style_last_index = index;
}

/* ------------------------------------------------------------------------- */
/* Camera WB / ISO on style selection                                        */
/* ------------------------------------------------------------------------- */

static int ps_clamp_int(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

#ifdef CONFIG_450D
/* The generic prop_request_change() is compiled out on this port; the older
 * lens_set_kelvin()/lens_set_wbs_*() helpers are therefore no-ops here.
 * ISO uses lens_iso_value_to_raw() and a readback; the WB properties are
 * tested the same way, using the length Canon reports. */

extern int prop_get_value(unsigned property, void **addr, size_t *len);

static void ps_prop_log(unsigned id, const char *name)
{
    void *p = 0;
    size_t len = 0;
    int r = prop_get_value(id, &p, &len);
    if (r != 0 || !p)
    {
        ps_log("%s %x read fail %d", name, id, r);
        return;
    }
    unsigned v = 0;
    size_t n = len < sizeof(v) ? len : sizeof(v);
    if (n)
        memcpy(&v, p, n);
    ps_log("%s %x len=%d val=%08x", name, id, (int)len, v);
}

static int ps_prop_len(unsigned id)
{
    void *p = 0;
    size_t len = 0;
    if (prop_get_value(id, &p, &len) == 0 && len > 0 && len <= 4)
        return (int)len;
    return 4;
}

static void ps_prop_write(unsigned id, int value)
{
    int len = ps_prop_len(id);
    int r = prop_request_change_450d(id, &value, len);
    ps_log("prop write %x len=%d -> %d", id, len, r);
}

static void ps_wb_set_mode(int mode)
{
    int v = mode;

    ps_prop_log(PROP_WB_MODE_LV, "WBMODE_LV before");
    ps_prop_log(PROP_WB_MODE_PH, "WBMODE_PH before");

    ps_prop_write(PROP_WB_MODE_LV, v);
    ps_prop_write(PROP_WB_MODE_PH, v);

    for (int i = 0; i < 20; i++)
    {
        if ((int)lens_info.wb_mode == mode)
            break;
        msleep(10);
    }

    ps_log("WBMODE mode=%d len LV=%d PH=%d lens=%d",
           mode, ps_prop_len(PROP_WB_MODE_LV), ps_prop_len(PROP_WB_MODE_PH),
           (int)lens_info.wb_mode);
    ps_prop_log(PROP_WB_MODE_LV, "WBMODE_LV after");
    ps_prop_log(PROP_WB_MODE_PH, "WBMODE_PH after");
}

static void ps_wb_set_shift(int gm, int ba)
{
    int g = ps_clamp_int(gm, WB_SHIFT_MIN, WB_SHIFT_MAX);
    int b = ps_clamp_int(ba, WB_SHIFT_MIN, WB_SHIFT_MAX);

    ps_prop_log(PROP_WBS_GM, "WBGM before");
    ps_prop_log(PROP_WBS_BA, "WBBA before");

    ps_prop_write(PROP_WBS_GM, g);
    ps_prop_write(PROP_WBS_BA, b);
    msleep(30);

    ps_log("WBSHIFT %d,%d len=%d/%d lens=%d/%d", g, b,
           ps_prop_len(PROP_WBS_GM), ps_prop_len(PROP_WBS_BA),
           lens_info.wbs_gm, lens_info.wbs_ba);
    ps_prop_log(PROP_WBS_GM, "WBGM after");
    ps_prop_log(PROP_WBS_BA, "WBBA after");
}
#else
static void ps_wb_set_mode(int mode) { (void)mode; }
static void ps_wb_set_shift(int gm, int ba) { (void)gm; (void)ba; }
#endif

static void ps_wb_dump(const char *tag)
{
    ps_log("WB dump %s: lens mode=%d k=%d gm=%d ba=%d iso=%d",
           tag, (int)lens_info.wb_mode, (int)lens_info.kelvin,
           lens_info.wbs_gm, lens_info.wbs_ba, (int)lens_info.raw_iso);
    ps_prop_log(PROP_SHOOTING_MODE, "shootmode");
    ps_prop_log(PROP_WB_MODE_LV, "mode LV");
    ps_prop_log(PROP_WB_MODE_PH, "mode PH");
    ps_prop_log(PROP_WB_KELVIN_LV, "kelvin LV");
    ps_prop_log(PROP_WB_KELVIN_PH, "kelvin PH");
    ps_prop_log(PROP_WBS_GM, "wbs GM");
    ps_prop_log(PROP_WBS_BA, "wbs BA");
}

static MENU_SELECT_FUNC(ps_wb_dump_menu)
{
#ifdef CONFIG_450D
    (void)priv;
    (void)delta;
    ps_wb_dump("manual");
#else
    (void)priv;
    (void)delta;
#endif
}

static MENU_SELECT_FUNC(ps_wb_test)
{
#ifdef CONFIG_450D
    (void)priv;
    (void)delta;

    ps_wb_dump("before");
    ps_wb_set_mode(WB_TUNGSTEN);
    msleep(100);
    ps_wb_dump("tungsten");
    ps_wb_set_mode(WB_CUSTOM);
    msleep(100);
    ps_wb_dump("custom");
#else
    (void)priv;
    (void)delta;
#endif
}

static MENU_SELECT_FUNC(ps_wb_shift_test)
{
#ifdef CONFIG_450D
    (void)priv;
    (void)delta;

    ps_wb_dump("shift before");
    ps_wb_set_shift(3, -3);
    msleep(100);
    ps_wb_dump("shift +3/-3");
    ps_wb_set_shift(0, 0);
    msleep(100);
    ps_wb_dump("shift restored");
#else
    (void)priv;
    (void)delta;
#endif
}

/* If the camera WB/ISO was changed outside the module while a style value was
 * applied, make the current values the new baseline before applying another
 * style.  This is what "restore to the latest known value" means after a
 * manual change. */
static void ps_cam_resync_saved(void)
{
    if (!ps_cam_saved)
        return;

    int changed = 0;

    if (ps_app_wb)
    {
        if ((int)lens_info.wb_mode != ps_app_wb_mode ||
            (int)lens_info.wbs_gm != ps_app_gm ||
            (int)lens_info.wbs_ba != ps_app_ba)
            changed = 1;
    }

    if (ps_app_iso && (int)lens_info.raw_iso != ps_app_iso_raw)
        changed = 1;

    if (!changed)
        return;

    ps_save_wb_mode = (int)lens_info.wb_mode;
    ps_save_gm = (int)lens_info.wbs_gm;
    ps_save_ba = (int)lens_info.wbs_ba;
    ps_save_iso = (int)lens_info.raw_iso;
    ps_app_wb = 0;
    ps_app_iso = 0;

    ps_log("camera resync: wb=%d gm=%d ba=%d iso=%d",
           ps_save_wb_mode, ps_save_gm, ps_save_ba, ps_save_iso);
}

/* A style without `wb_*` fields must not inherit the previous style's WB.
 * Restore the value saved before the first style WB change; when no baseline
 * is known and the style was selected explicitly from the menu, fall back to
 * Auto WB. */
static void ps_cam_wb_unstyled(int explicit)
{
    if (ps_app_wb && ps_cam_saved)
    {
        int mode = (ps_save_wb_mode == WB_KELVIN) ? WB_CUSTOM : ps_save_wb_mode;

        ps_wb_set_mode(mode);
        ps_wb_set_shift(ps_save_gm, ps_save_ba);
        ps_app_wb = 0;
        ps_log("camera WB style without WB: restored mode=%d gm=%d ba=%d",
               mode, ps_save_gm, ps_save_ba);
    }
    else if (explicit && !ps_cam_saved)
    {
        ps_wb_set_mode(WB_AUTO);
        ps_wb_set_shift(0, 0);
        ps_app_wb = 0;
        ps_log("camera WB style without WB: no saved value, using Auto");
    }
}

static void ps_cam_apply(const ps_style_t *st, int explicit)
{
    if (!st || !ps_wbiso_on || (!ps_cap_enabled && !ps_auto_post))
        return;

    ps_cam_resync_saved();

    int want_wb = st->wb_mode >= 0;
    int want_iso = st->iso >= 0;

    if (!want_wb)
        ps_cam_wb_unstyled(explicit);

    if (!want_wb && !want_iso)
        return;

    if (!ps_cam_saved)
    {
        ps_save_wb_mode = (int)lens_info.wb_mode;
        ps_save_gm = (int)lens_info.wbs_gm;
        ps_save_ba = (int)lens_info.wbs_ba;
        ps_save_iso = (int)lens_info.raw_iso;
        ps_cam_saved = 1;
        ps_log("camera state saved: wb=%d k=%d gm=%d ba=%d iso=%d",
               ps_save_wb_mode, (int)lens_info.kelvin,
               ps_save_gm, ps_save_ba, ps_save_iso);
    }

    if (want_wb)
    {
        int requested = st->wb_mode;
        int mode = (requested == WB_KELVIN) ? WB_CUSTOM : requested;

        ps_log("camera WB style=%s requested=%d -> mode %d",
               st->code ? st->code : "?", requested, mode);
        if (mode == WB_CUSTOM)
            ps_log("camera WB custom: select Camera Custom WB; gains not applied on 450D");

        ps_wb_set_mode(mode);
        ps_wb_set_shift(st->wb_gm, st->wb_ba);

        ps_app_wb = 1;
        ps_app_wb_mode = mode;
        ps_app_gm = ps_clamp_int(st->wb_gm, WB_SHIFT_MIN, WB_SHIFT_MAX);
        ps_app_ba = ps_clamp_int(st->wb_ba, WB_SHIFT_MIN, WB_SHIFT_MAX);
    }

    if (want_iso)
    {
        int raw = lens_iso_value_to_raw(st->iso);
        if (lens_set_rawiso(raw))
        {
            ps_app_iso = 1;
            ps_app_iso_raw = raw;
            ps_log("camera ISO %d -> raw %d", st->iso, raw);
        }
        else
        {
            ps_set_status("ISO %d rejected", st->iso);
            ps_log("camera ISO %d rejected", st->iso);
        }
    }
}

static void ps_cam_restore(void)
{
    ps_cam_apply_pending = 0;

    if (!ps_cam_saved)
        return;

    int restored = 0;
    int skipped = 0;

    if (ps_app_wb)
    {
        if (ps_app_wb_mode == WB_KELVIN)
            ps_app_wb_mode = WB_CUSTOM;
        if (ps_save_wb_mode == WB_KELVIN)
            ps_save_wb_mode = WB_CUSTOM;

        int cur_mode = (int)lens_info.wb_mode;
        int cur_gm = (int)lens_info.wbs_gm;
        int cur_ba = (int)lens_info.wbs_ba;

        int mode_ok = (cur_mode == ps_app_wb_mode);
        int shift_ok = (cur_gm == ps_app_gm && cur_ba == ps_app_ba);

        if (mode_ok && shift_ok)
        {
            ps_wb_set_mode(ps_save_wb_mode);
            ps_wb_set_shift(ps_save_gm, ps_save_ba);
            restored++;
        }
        else
        {
            skipped++;
        }
        ps_app_wb = 0;
    }

    if (ps_app_iso)
    {
        if ((int)lens_info.raw_iso == ps_app_iso_raw)
        {
            if (lens_set_rawiso(ps_save_iso))
                restored++;
        }
        else
        {
            skipped++;
        }
        ps_app_iso = 0;
    }

    ps_cam_saved = 0;
    ps_set_status("cam restore %d, kept %d", restored, skipped);
    ps_log("camera restore: restored=%d kept=%d", restored, skipped);
}

void ps_cam_hook_changed(void)
{
    ps_cam_apply_pending = 0;

    if (ps_cap_enabled || ps_auto_post)
        ps_cam_apply(ps_style_get(ps_style_idx), 0);
    else
        ps_cam_restore();
}

static MENU_SELECT_FUNC(ps_cam_restore_menu)
{
    (void)priv;
    (void)delta;

    if (!ps_cam_saved)
    {
        ps_set_status("no saved camera state");
        return;
    }
    ps_cam_restore();
}

/* Style is a normal choice entry; a custom select keeps the wraparound but
 * also applies the style's camera WB/ISO. */
static MENU_SELECT_FUNC(ps_style_select)
{
    int total = ps_total_style_count();
    if (total < 1)
        return;

    int idx = *(int *)priv;
    if (idx < 0 || idx >= total)
        idx = 0;

    if (delta > 0)
        idx = (idx + 1 >= total) ? 0 : idx + 1;
    else if (delta < 0)
        idx = (idx <= 0) ? total - 1 : idx - 1;
    else
        return;

    ps_set_style_index(idx);
    ps_cam_apply_pending = 0;
    ps_cam_apply(ps_style_get(idx), 1);
}

void ps_styles_refresh_menu(void)
{
    int i;
    int total = ps_total_style_count();

    if (total < 1)
    {
        ps_style_choices[0] = "No styles";
        ps_style_last_index = ps_style_idx;
        ps_menu_children[0].max = 0;
    }
    else
    {
        for (i = 0; i < total; i++)
            ps_style_choices[i] = ps_user_styles[i].name;

        ps_menu_children[0].max = total - 1;
        ps_style_resolve_code();
    }

    ps_menu_children[0].choices = ps_style_choices;
}

static MENU_SELECT_FUNC(ps_reload_styles)
{
    int n = ps_styles_load();
    ps_styles_refresh_menu();
    if (n < 0)
        ps_set_status("style load failed");
    else if (ps_style_load_skipped)
        ps_set_status("loaded %d, %d dup skipped", n, ps_style_load_skipped);
    else
        ps_set_status("loaded %d user styles", n);
}

static MENU_SELECT_FUNC(ps_menu_open)
{
    ps_capture_refresh_quality();

    if (!ps_styles_loaded_once)
    {
        ps_styles_load();
        ps_styles_refresh_menu();
        ps_styles_loaded_once = 1;
    }

    menu_open_submenu(priv, delta);
}

static unsigned int ps_quality_cbr(unsigned int ctx)
{
    (void)ctx;

    if (ps_cam_apply_pending && !ml_shutdown_requested && !lens_info.job_state)
    {
        ps_cam_apply_pending = 0;
        if (ps_cap_enabled || ps_auto_post)
            ps_cam_apply(ps_style_get(ps_style_idx), 0);
    }

    /* Re-read property 30 even when Canon did not notify the module.  Do not
     * touch the property system during shutdown or while the camera is
     * capturing/writing: prop_get_value can block. */
    if (ps_cap_enabled && !ml_shutdown_requested && !lens_info.job_state)
        ps_capture_refresh_quality();

    if (!ml_shutdown_requested && !lens_info.job_state)
        ps_capture_log_flush();

    return CBR_RET_CONTINUE;
}

static struct menu_entry ps_debug_children[] =
{
    {
        .name = "Log",
        .priv = &ps_log_enabled,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Append results to B:/ML/LOGS/PSTYLE.LOG.",
    },
    {
        .name = "Capture rows",
        .priv = &ps_cap_rows_limit,
        .max = 3,
        .choices = ps_cap_rows_choices,
        .help = "Debug: limit rows written by the capture hook.",
        .help2 = "ALL is normal. Lower values shorten the write.",
    },
    {
        .name = "Capture dry",
        .priv = &ps_cap_dry,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Debug: count hook entries without writing the frame.",
    },
    {
        .name = "Capture cache",
        .priv = &ps_cap_cache,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Write the styled frame through the cacheable alias.",
        .help2 = "Per-line flush; test with Capture rows first.",
    },
    {
        .name = "Quality 2f",
        .update = ps_cap_q1_display,
        .help = "Last PROP_PIC_QUALITY (2f) at encoder entry.",
    },
    {
        .name = "Quality 2/3",
        .update = ps_cap_q23_display,
        .help = "Last PROP_PIC_QUALITY2 and 3 at encoder entry.",
        .help2 = "JPEG 3010000, RAW 3060000, RAW+JPEG 3070000.",
    },
    {
        .name = "WB dump",
        .select = ps_wb_dump_menu,
        .help = "Debug: read and log WB properties without writing.",
    },
    {
        .name = "WB shift test",
        .select = ps_wb_shift_test,
        .help = "Debug: read, write +3/-3, then restore WBShift.",
    },
    {
        .name = "WB test 3200K",
        .select = ps_wb_test,
        .help = "Debug: try Tungsten and Kelvin 3200, log property readback.",
    },
    MENU_EOL,
};

static MENU_SELECT_FUNC(ps_auto_toggle)
{
    (void)priv;
    (void)delta;

    ps_auto_post = !ps_auto_post;

    if (ps_auto_post)
    {
        ps_auto_pending = 0;

        /* Auto post and the capture hook are mutually exclusive.  Turning
         * this on releases the capture hook; WB/ISO follows the style while
         * either mode is active. */
        if (ps_cap_enabled)
            ps_cap_enabled = 0;
    }

    /* The JpegEncodePath patch is shared with the capture hook: it stays
     * installed while either option is on. */
    ps_capture_refresh_install();

    /* Apply the current style's WB/ISO when auto post becomes active, or
     * restore the saved state when it becomes inactive. */
    ps_cam_hook_changed();
}

static MENU_UPDATE_FUNC(ps_auto_display)
{
    MENU_SET_VALUE(ps_auto_post ? "ON" : "OFF");
}

static struct menu_entry ps_options_children[] =
{
    {
        .name = "Auto post",
        .select = ps_auto_toggle,
        .update = ps_auto_display,
        .help = "Style each new JPEG after it is written to the card.",
        .help2 = "Uses the current style/model/scale. Turns Capture hook off.",
    },
    {
        .name = "Overwrite original",
        .priv = &ps_overwrite_src,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Write the styled JPEG over the source file.",
        .help2 = "Auto post and Apply only. Destructive; only EXIF orientation is kept.",
    },
    {
        .name = "Refresh index",
        .priv = &ps_refresh_index,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Refresh Canon's card index and thumbnail after an overwrite.",
        .help2 = "ON makes the styled image visible in Playback immediately.",
    },
    {
        .name = "Refresh last file",
        .select = run_in_separate_task,
        .priv = ps_refresh_task,
        .help = "Re-scan the last styled file in Canon's card index.",
        .help2 = "Use after Overwrite if Playback still shows the old image.",
    },
    {
        .name = "Progress screen",
        .priv = &ps_progress_screen,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Full-screen 'Applying <style>' page during post processing.",
        .help2 = "ON hides the view for a few seconds; OFF keeps the status bar.",
    },
    {
        .name = "Hardware JPEG",
        .priv = &ps_hw_jpeg,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .update = ps_hw_display,
        .help = "Use the ROM decoder, then apply the style and re-encode.",
        .help2 = "Native build only. S full, M/L half scale by default.\n"
                 "Do not mix with picojpeg without rebooting.",
    },
    {
        .name = "Post model",
        .priv = &ps_post_model,
        .max = 1,
        .choices = CHOICES("RGB", "YUV fast"),
        .help = "RGB matches the PC editor; YUV fast matches the capture hook.",
        .help2 = "Hardware JPEG only. YUV fast skips the RGB curve stages.",
    },
    {
        .name = "Post scale",
        .priv = &ps_post_scale,
        .max = 2,
        .choices = CHOICES("Auto", "1/2", "1/4"),
        .help = "Process a smaller frame for speed; hardware JPEG only.",
        .help2 = "Auto uses hw_max_kb; 1/2 and 1/4 reduce the output size.",
    },
    {
        .name = "WB/ISO on select",
        .priv = &ps_wbiso_on,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Apply the style's camera WB and ISO when the style changes.",
        .help2 = "Requires Capture hook or Auto post.",
    },
    MENU_EOL,
};

static struct menu_entry ps_menu_children[] =
{
    {
        .name = "Style",
        .priv = &ps_style_idx,
        .max = 0,
        .select = ps_style_select,
        .update = ps_style_update,
        .help = "Tone curve, colour gains, saturation and sharpness.",
        .help2 = "Loaded from B:/ML/PSTYLES.",
    },
    {
        .name = "Capture hook",
        .select = ps_cap_toggle,
        .update = ps_cap_display,
        .help = "Apply the selected style before JPEG encode; also applies WB/ISO.",
        .help2 = "Turning this on turns Auto post off. JPEG only; RAW skipped.",
    },
    {
        .name = "Post options",
        .select = menu_open_submenu,
        .children = ps_options_children,
        .icon_type = IT_SUBMENU,
        .help = "Auto post, progress page and post-processing options.",
    },
    {
        .name = "Status",
        .update = ps_status_display,
        .help = "Last result. Warnings are shown here only.",
    },
    {
        .name = "Apply to last JPEG",
        .select = run_in_separate_task,
        .priv = ps_apply_task,
        .help = "Process the newest JPG in DCIM/NNNNCANON folders.",
        .help2 = "Writes DCIM/PSTYLE or replaces the source if Overwrite is ON.",
    },
    {
        .name = "Restore camera WB/ISO",
        .select = ps_cam_restore_menu,
        .help = "Restore the WB/ISO saved before the style changed them.",
    },
    {
        .name = "Editor",
        .select = ps_editor_open,
        .children = ps_editor_children,
        .icon_type = IT_SUBMENU,
        .help = "Create and edit user styles in B:/ML/PSTYLES.",
        .help2 = "Names and codes are generated automatically.",
    },
    {
        .name = "Reload user styles",
        .select = ps_reload_styles,
        .help = "Scan B:/ML/PSTYLES/*.PST and rebuild the Style list.",
    },
    {
        .name = "Capture debug",
        .select = menu_open_submenu,
        .children = ps_debug_children,
        .icon_type = IT_SUBMENU,
        .help = "Capture diagnostics and logging.",
    },
    MENU_EOL,
};

static struct menu_entry ps_menu[] =
{
    {
        .name = "Picture Styles",
        .select = ps_menu_open,
        .icon_type = IT_SUBMENU,
        .help = "Apply a Canon-like or film-like look to the newest JPEG.",
        .help2 = "JPG only; user styles load from B:/ML/PSTYLES.",
        .children = ps_menu_children,
    },
};

static unsigned int ps_post_init(void)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    /* One-time build-type seed: old .cfg files may still carry the previous
     * Pico default.  After this flag is set, the menu choice persists. */
    if (!ps_rom_defaults_v1)
    {
        ps_hw_jpeg = 1;
        ps_rom_defaults_v1 = 1;
    }
#endif
    ps_busy = 0;
    ps_post_cancel = 0;
    ps_status[0] = 0;
    ps_set_status("idle");
    ps_last_path[0] = 0;
    ps_styles_loaded_once = 0;

    ps_capture_init();

    /* With a persisted capture hook, the first shot can happen before the
     * Picture Styles menu is opened.  Load user styles now so a saved user
     * style index still resolves on that shot.  The menu reloads later if this
     * early attempt failed (card not ready). */
    if (ps_cap_enabled || ps_auto_post)
        ps_styles_load();

    ps_styles_refresh_menu();

    /* If the capture hook or auto post is persisted ON, configure the camera
     * for the resolved style once the property system is ready (first clock
     * tick). */
    ps_cam_apply_pending = (ps_cap_enabled || ps_auto_post) && ps_wbiso_on;

    menu_add("Shoot", ps_menu, COUNT(ps_menu));

    ps_editor_init();

    ps_auto_stop = 0;
    ps_auto_alive = 0;
    ps_auto_last[0] = 0;
    ps_auto_baseline_ms = 0;
    ps_auto_pending = 0;
    if (!task_create("ps_auto", 0x1b, 0x4000, ps_auto_task, 0))
        ps_log("auto: task create failed");

    ps_overlay_init();

    return 0;
}

static unsigned int ps_post_deinit(void)
{
    ps_post_cancel = 1;
    ps_auto_stop = 1;

    for (int i = 0; i < 200 && ps_busy; i++)
        msleep(50);

    for (int i = 0; i < 100 && ps_auto_alive; i++)
        msleep(50);

    ps_overlay_deinit();

    /* Do not touch camera properties during a shutdown; the saved state is
     * persistent, so a later explicit unload can still restore it. */
    if (!ml_shutdown_requested)
        ps_cam_restore();

    ps_capture_deinit();
    statusbar_clear();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(ps_post_init)
    MODULE_DEINIT(ps_post_deinit)
    MODULE_LONGNAME("Picture Styles")
MODULE_INFO_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_SECONDS_CLOCK, ps_quality_cbr, 0)
MODULE_CBRS_END()

MODULE_PROPHANDLERS_START()
    MODULE_PROPHANDLER(PROP_PIC_QUALITY2)
    MODULE_PROPHANDLER(PROP_PIC_QUALITY3)
MODULE_PROPHANDLERS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(ps_style_code)
    MODULE_CONFIG(ps_log_enabled)
    MODULE_CONFIG(ps_cap_enabled)
    MODULE_CONFIG(ps_wbiso_on)
    MODULE_CONFIG(ps_post_model)
    MODULE_CONFIG(ps_post_scale)
    MODULE_CONFIG(ps_cap_cache)
    MODULE_CONFIG(ps_auto_post)
    MODULE_CONFIG(ps_overwrite_src)
    MODULE_CONFIG(ps_refresh_index)
    MODULE_CONFIG(ps_progress_screen)
#ifdef FEATURE_ROM_JPEG_DECODER
    MODULE_CONFIG(ps_hw_jpeg)
    MODULE_CONFIG(ps_hw_max_kb)
#endif
MODULE_CONFIGS_END()
