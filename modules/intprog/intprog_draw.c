/**
 * intprog drawing: opaque, menu-style intervalometer progress page.
 *
 * Photo mode only.  The page is rendered into the BMP framebuffer with the ML
 * palette, snapshotted into an 86 KB cache, and copied back while Canon's
 * front-buffer draw gate is held.  The shared status strip is suppressed while
 * the page is visible.
 */

#include <dryos.h>
#include <bmp.h>
#include <lens.h>
#include <shoot.h>
#include <battery.h>
#include <gui-common.h>
#include <debug.h>
#include <mem.h>
#include <propvalues.h>
#include <config.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "intprog.h"

#ifndef FONT_SMALL_MED
#define FONT_SMALL_MED FONT_SMALL
#endif

/* The front-buffer gate is compiled out on CONFIG_5DC.  Keep the page
 * buildable there; on the 450D the real functions are used. */
#ifdef CONFIG_5DC
static void ip_front_buffer_disable(void) {}
static void ip_front_buffer_enable(int redraw) { (void)redraw; }
static int ip_front_buffer_disabled(void) { return 0; }
#else
static void ip_front_buffer_disable(void) { canon_gui_disable_front_buffer(); }
static void ip_front_buffer_enable(int redraw) { canon_gui_enable_front_buffer(redraw); }
static int ip_front_buffer_disabled(void) { return canon_gui_front_buffer_disabled(); }
#endif

/* Render into the idle buffer when available; otherwise fall back to the
 * visible buffer.  The cache snapshot is taken before ip_end_render(). */
static int ip_render_idle;

static uint8_t *ip_begin_render(void)
{
    bmp_draw_to_idle(1);
    uint8_t *vram = bmp_vram();
    if (!vram)
    {
        bmp_draw_to_idle(0);
        vram = bmp_vram_real();
        ip_render_idle = 0;
    }
    else
    {
        ip_render_idle = 1;
    }
    return vram;
}

static void ip_end_render(void)
{
    if (ip_render_idle)
        bmp_draw_to_idle(0);
    ip_render_idle = 0;
}

#define IP_RENDER_MS 100
#define IP_COPY_MS   20

/*
 * Layout.  The visible canvas is BMP_SCREEN_WIDTH x BMP_SCREEN_HEIGHT; use
 * the bmp.h constants instead of the 720/480 literals so the page follows
 * the platform definition.
 */
#define IP_HEADER_H       40
#define IP_FOOTER_H       36
#define IP_FOOTER_Y       (BMP_SCREEN_HEIGHT - 68)
#define IP_BORDER_MARGIN  4
#define IP_BORDER_Y       (IP_HEADER_H + 4)
#define IP_BORDER_W       (BMP_SCREEN_WIDTH - 2 * IP_BORDER_MARGIN)
#define IP_BORDER_H       (IP_FOOTER_Y - IP_BORDER_Y)
#define IP_RIGHT_MARGIN   12
#define IP_ROW_SHOTS_Y    68
#define IP_ROW_REMAIN_Y   160
#define IP_ROW_ETA_Y      252
#define IP_ROW_SET_Y      344
#define IP_ROW_H          64
#define IP_LABEL_OFFSET   24

/* 450D 4-bit palette entries offered in the Colors menu.  Transparent
 * entries are deliberately excluded so the page stays opaque. */
static const uint8_t ip_color_codes[IP_COLOR_COUNT] =
{
    COLOR_BLACK,
    COLOR_WHITE,
    COLOR_RED,
    COLOR_GREEN1,
    COLOR_BLUE,
    COLOR_CYAN,
    COLOR_MAGENTA,
    COLOR_YELLOW,
    COLOR_ORANGE,
    COLOR_GRAY(25),
    COLOR_GRAY(50),
    COLOR_GRAY(75),
};

static int ip_col_bg;
static int ip_col_values;
static int ip_col_labels;
static int ip_col_bars;
static int ip_col_text;

static int ip_color_value(int index)
{
    if (index < 0 || index >= IP_COLOR_COUNT)
        return COLOR_WHITE;
    return ip_color_codes[index];
}

static void ip_load_colors(void)
{
    ip_col_bg     = ip_color_value(ip_color_bg);
    ip_col_values = ip_color_value(ip_color_values);
    ip_col_labels = ip_color_value(ip_color_labels);
    ip_col_bars   = ip_color_value(ip_color_bars);
    ip_col_text   = ip_color_value(ip_color_text);
}

/* The full page owns the screen; the shared status strip is suppressed
 * separately while the page is visible.  The cache is allocated with
 * BMP_VRAM_SIZE and copied in full, so the same code works on the packed
 * 4-bit VxWorks layout and the 8-bit DryOS layout. */
#define IP_COPY_BYTES BMP_VRAM_SIZE

struct ip_settings
{
    int tv;
    int av;
    int iso;
    int iso_auto;
    int iso_auto_raw;
    int iso_mode;
};

static uint8_t *ip_cache;
static int ip_cache_valid;
static int ip_active;
static int ip_front_held;
static int ip_force_render;
static int ip_alloc_failed;
static uint32_t ip_last_render_ms;
static uint32_t ip_last_copy_ms;
static uint32_t ip_last_palette_ms;
static uint32_t ip_active_since;
static int ip_last_battery_bars = -2;

static struct ip_settings ip_settings;
static struct ip_settings ip_last_settings;
static struct interval_progress ip_last_progress;
static int ip_last_state_id = -1;

enum
{
    IP_STATE_OFF = 0,
    IP_STATE_WAITING,
    IP_STATE_WAIT_HALF,
    IP_STATE_WAIT_PIC,
    IP_STATE_RUNNING,
    IP_STATE_PAUSED,
};

/* ------------------------------------------------------------------ */
/* state                                                              */
/* ------------------------------------------------------------------ */

static void ip_read_settings(struct ip_settings *s)
{
    s->tv = lens_info.raw_shutter;
    s->av = lens_info.raw_aperture;
    s->iso = lens_info.raw_iso;
    s->iso_auto = lens_info.iso_auto;
    s->iso_auto_raw = lens_info.raw_iso_auto;
    s->iso_mode = lens_info.iso;
}

static int ip_state_id(const struct interval_progress *p)
{
    if (!p->running)
    {
        if (!p->enabled) return IP_STATE_OFF;
        if (p->trigger == INTERVAL_TRIGGER_HALF_SHUTTER) return IP_STATE_WAIT_HALF;
        if (p->trigger == INTERVAL_TRIGGER_TAKE_PIC) return IP_STATE_WAIT_PIC;
        return IP_STATE_WAITING;
    }

    if (get_halfshutter_pressed()) return IP_STATE_PAUSED;
    return IP_STATE_RUNNING;
}

static const char *ip_state_name(int state)
{
    switch (state)
    {
        case IP_STATE_RUNNING:   return "RUNNING";
        case IP_STATE_PAUSED:    return "PAUSED";
        case IP_STATE_WAIT_HALF: return "WAIT HALF-SHUTTER";
        case IP_STATE_WAIT_PIC:  return "WAIT FIRST PICTURE";
        case IP_STATE_WAITING:   return "WAITING";
        default:                 return "OFF";
    }
}

static void ip_format_duration(int seconds, char *out, int size)
{
    if (seconds < 0)
    {
        snprintf(out, size, "--");
    }
    else if (seconds >= 3600)
    {
        snprintf(out, size, "%dh %dm", seconds / 3600, (seconds % 3600) / 60);
    }
    else if (seconds >= 60)
    {
        snprintf(out, size, "%dm %ds", seconds / 60, seconds % 60);
    }
    else
    {
        snprintf(out, size, "%ds", seconds);
    }
}

static void ip_format_tv(int raw, char *out, int size)
{
    if (!raw)
    {
        snprintf(out, size, "--");
        return;
    }

    const char *s = lens_format_shutter(raw);
    if (s && s[0] == SYM_1_SLASH[0])
        snprintf(out, size, "1/%s", s + 1);
    else if (s)
        snprintf(out, size, "%s", s);
    else
        snprintf(out, size, "--");
}

static void ip_format_av(int raw, char *out, int size)
{
    if (!raw)
    {
        snprintf(out, size, "--");
        return;
    }

    const char *s = lens_format_aperture(raw);
    if (s && s[0] == SYM_F_SLASH[0])
        snprintf(out, size, "f/%s", s + 1);
    else if (s)
        snprintf(out, size, "%s", s);
    else
        snprintf(out, size, "--");
}

static void ip_format_iso(const struct ip_settings *s, char *out, int size)
{
    if (s->iso)
    {
        snprintf(out, size, s->iso_auto ? "A%d" : "%d", raw2iso(s->iso));
    }
    else if (s->iso_auto && s->iso_auto_raw)
    {
        snprintf(out, size, "A%d", raw2iso(s->iso_auto_raw));
    }
    else
    {
        snprintf(out, size, "AUTO");
    }
}

static void ip_format_shots(const struct interval_progress *p, char *out, int size)
{
    snprintf(out, size, "%d", p->shots);
}

static void ip_format_remaining(const struct interval_progress *p, char *out, int size)
{
    if (p->shots_remaining < 0)
        snprintf(out, size, "UNLIMITED");
    else
        snprintf(out, size, "%d", p->shots_remaining);
}

static void ip_format_next_time(const struct interval_progress *p, char *out, int size)
{
    if (!p->running)
    {
        snprintf(out, size, "--");
        return;
    }

    if (p->next_shot_in <= 0)
    {
        snprintf(out, size, "now");
        return;
    }

    ip_format_duration(p->next_shot_in, out, size);
}

static void ip_format_eta(const struct interval_progress *p, char *out, int size)
{
    ip_format_duration(p->eta_seconds, out, size);
}

static void ip_format_settings(const struct ip_settings *s,
                               char *tv, int tv_size,
                               char *av, int av_size,
                               char *iso, int iso_size)
{
    ip_format_tv(s->tv, tv, tv_size);
    ip_format_av(s->av, av, av_size);
    ip_format_iso(s, iso, iso_size);
}

/* ------------------------------------------------------------------ */
/* text                                                               */
/* ------------------------------------------------------------------ */

static int ip_text_width(const char *text, font *f, int scale)
{
    if (!text || !f) return 0;

    int width = 0;

    for (const char *s = text; *s; s++)
    {
        int ch = (unsigned char)*s;
        if (ch == '\n') continue;

        if (ch < f->hdr.charFirst || ch > f->hdr.charLast)
        {
            width += f->width * scale;
            continue;
        }

        int pw = (unsigned char)f->wTable[ch];
        if (pw > f->width) pw = f->width;
        width += pw * scale;
    }

    return width;
}

/* Only foreground pixels are written, so the page background is kept. */
static void ip_draw_text(const char *text, int x, int y, font *f, int scale, int fg)
{
    if (!text || !f || !f->cTable) return;

    uint8_t *vram = bmp_vram();
    if (!vram) return;

    int height = f->hdr.height;
    int stride = f->width;
    int char_size = f->hdr.charSize;

    if (height <= 0 || stride <= 0 || char_size <= 0) return;

    int row_bytes = (stride + 7) / 8;
    if (row_bytes * height > char_size) return;

    int start_x = x;

    for (const char *s = text; *s; s++)
    {
        int ch = (unsigned char)*s;

        if (ch == '\n')
        {
            x = start_x;
            y += height * scale;
            continue;
        }

        if (ch < f->hdr.charFirst || ch > f->hdr.charLast)
        {
            x += stride * scale;
            continue;
        }

        char *cdata = &f->cTable[(ch - f->hdr.charFirst) * char_size];
        int pw = (unsigned char)f->wTable[ch];
        if (pw > stride) pw = stride;

        for (int yy = 0; yy < height; yy++)
        {
            int py0 = y + yy * scale;
            if (py0 >= BMP_H_PLUS) continue;

            for (int xx = 0; xx < pw; xx++)
            {
                unsigned char bits = (unsigned char)cdata[yy * row_bytes + (xx >> 3)];
                if (!(bits & (1 << (xx & 7)))) continue;

                for (int dy = 0; dy < scale; dy++)
                {
                    int py = py0 + dy;
                    if (py < 0 || py >= BMP_H_PLUS) continue;

                    for (int dx = 0; dx < scale; dx++)
                    {
                        int px = x + xx * scale + dx;
                        if (px >= 0 && px < BMP_W_PLUS)
                            bmp_putpixel_fast(vram, px, py, fg);
                    }

                    /* pseudo-bold: one extra column */
                    int px = x + xx * scale + scale;
                    if (px >= 0 && px < BMP_W_PLUS)
                        bmp_putpixel_fast(vram, px, py, fg);
                }
            }
        }

        x += pw * scale;
    }
}

static void ip_draw_centered(const char *text, int cx, int y, int scale,
                             int fg, int bg)
{
    font *f = (font *)fontspec_font(FONT_LARGE)->bitmap;

    if (!f || !f->cTable)
    {
        int w = bmp_string_width(FONT_LARGE, text);
        bmp_printf(FONT(FONT_LARGE, fg, bg), cx - w / 2, y, "%s", text);
        return;
    }

    int w = ip_text_width(text, f, scale);
    int x = cx - w / 2;
    if (x < 8) x = 8;

    ip_draw_text(text, x, y, f, scale, fg);
}

static void ip_draw_label_centered(const char *text, int cx, int y)
{
    int w = bmp_string_width(FONT_MED, text);
    bmp_printf(FONT(FONT_MED, ip_col_labels, ip_col_bg),
               cx - w / 2, y, "%s", text);
}

/* Remaining shots, the small NEXT label, and the next-shot countdown at the
 * same size as the ETA value.  The group is centred in the row. */
static void ip_draw_remaining_row(const char *remaining, const char *next_time)
{
    font *f = (font *)fontspec_font(FONT_LARGE)->bitmap;

    if (!f || !f->cTable)
    {
        int rw = bmp_string_width(FONT_LARGE, remaining);
        bmp_printf(FONT(FONT_LARGE, ip_col_values, ip_col_bg),
                   BMP_SCREEN_WIDTH / 2 - rw / 2, IP_ROW_REMAIN_Y,
                   "%s", remaining);
        int nw = bmp_string_width(FONT_MED, "NEXT ") +
                 bmp_string_width(FONT_MED, next_time);
        bmp_printf(FONT(FONT_MED, ip_col_labels, ip_col_bg),
                   BMP_SCREEN_WIDTH - IP_RIGHT_MARGIN - nw,
                   IP_ROW_REMAIN_Y + 16, "NEXT %s", next_time);
        return;
    }

    int rw = ip_text_width(remaining, f, 2);
    int lw = bmp_string_width(FONT_MED, "NEXT");
    int tw = ip_text_width(next_time, f, 2);
    int gap1 = 24;
    int gap2 = 12;
    int total = rw + gap1 + lw + gap2 + tw;
    int x = (BMP_SCREEN_WIDTH - total) / 2;
    if (x < 16) x = 16;

    ip_draw_text(remaining, x, IP_ROW_REMAIN_Y, f, 2, ip_col_values);

    int ny = IP_ROW_REMAIN_Y +
             (fontspec_height(FONT_LARGE) * 2 - fontspec_height(FONT_MED)) / 2;
    bmp_printf(FONT(FONT_MED, ip_col_labels, ip_col_bg),
               x + rw + gap1, ny, "NEXT");

    ip_draw_text(next_time, x + rw + gap1 + lw + gap2,
                 IP_ROW_REMAIN_Y, f, 2, ip_col_values);
}

/* Bold state name in the header.  ip_draw_text() adds a one-pixel extra
 * column, which gives a stronger weight without a second background fill. */
static void ip_draw_state(const char *state_name, int y)
{
    font *f = (font *)fontspec_font(FONT_MED)->bitmap;

    if (!f || !f->cTable)
    {
        bmp_printf(FONT(FONT_MED, ip_col_text, ip_col_bars),
                   BMP_SCREEN_WIDTH - IP_RIGHT_MARGIN -
                       bmp_string_width(FONT_MED, state_name),
                   y, "%s", state_name);
        return;
    }

    int w = ip_text_width(state_name, f, 1);
    ip_draw_text(state_name,
                 BMP_SCREEN_WIDTH - IP_RIGHT_MARGIN - w, y,
                 f, 1, ip_col_text);
}

/* Charge bars for the footer icon.  Ports with a percentage-only battery
 * API derive three segments from the percentage. */
static int ip_battery_bars(void)
{
#ifdef CONFIG_BATTERY_INFO
#ifdef CONFIG_BATTERY_LEVEL_BARS
    return GetBatteryLevelBars();
#else
    int level = GetBatteryLevel();
    if (level < 0) return 0;
    return (level * 3 + 50) / 100;
#endif
#else
    return -1;
#endif
}

/* Three-segment battery icon, matching the 450D's Canon icon. */
static void ip_draw_battery(void)
{
    int bars = ip_battery_bars();
    if (bars < 0) return;
    if (bars > 3) bars = 3;

    int right_x = BMP_SCREEN_WIDTH - IP_RIGHT_MARGIN;
    int icon_w = 32;
    int icon_h = 16;
    int icon_x = right_x - icon_w;
    int icon_y = IP_FOOTER_Y + (IP_FOOTER_H - icon_h) / 2;

    bmp_draw_rect(ip_col_text, icon_x, icon_y, icon_w, icon_h);
    bmp_fill(ip_col_text, icon_x + icon_w, icon_y + 3, 2, icon_h - 6);

    int seg_w = 5;
    int seg_gap = 1;
    int seg_x = icon_x + 2;
    int seg_y = icon_y + 2;
    int seg_h = icon_h - 4;

    for (int i = 0; i < 3; i++)
    {
        if (i < bars)
            bmp_fill(ip_col_text, seg_x + i * (seg_w + seg_gap),
                     seg_y, seg_w, seg_h);
    }
}

static void ip_draw_footer(void)
{
    bmp_fill(ip_col_bars, 0, IP_FOOTER_Y, BMP_SCREEN_WIDTH, IP_FOOTER_H);

    char cancel[48];
    snprintf(cancel, sizeof(cancel), "[ CANCEL: %s ]", ip_cancel_key_name());
    bmp_printf(FONT(FONT_MED, ip_col_text, ip_col_bars),
               12, IP_FOOTER_Y + 6, "%s", cancel);

    int hint_x = 12 + bmp_string_width(FONT_MED, cancel) + 24;
    bmp_printf(FONT(FONT_MED, ip_col_text, ip_col_bars),
               hint_x, IP_FOOTER_Y + 10, "(or press Trash)");

    if (ip_battery)
        ip_draw_battery();
}

static void ip_log_battery(void)
{
#ifdef CONFIG_BATTERY_INFO
    int bars = ip_battery_bars();
    int level = GetBatteryLevel();
#ifdef CONFIG_BATTERY_LEVEL_BARS
    ip_logf("battery bars=%d level=%d s=%d drain=%d remain=%d",
            bars, level, GetBatterySecondsPerPercent(),
            GetBatteryDrainRate(), GetBatteryTimeRemaining());
#else
    ip_logf("battery bars=%d level=%d drain=%d remain=%d",
            bars, level, GetBatteryDrainRate(), GetBatteryTimeRemaining());
#endif
#endif
}

/* ------------------------------------------------------------------ */
/* page                                                               */
/* ------------------------------------------------------------------ */

static int ip_render_page(const struct interval_progress *p)
{
    if (!p || !ip_cache || !bmp_lock) return 0;
    if (!DISPLAY_IS_ON || lv || gui_menu_shown()) return 0;
    if (bmp_is_drawing_to_idle()) return 0;

    ip_load_colors();

    ip_read_settings(&ip_settings);

    char shots[24];
    char remaining[32];
    char next_time[24];
    char eta[32];
    char tv[24];
    char av[24];
    char iso[24];

    ip_format_shots(p, shots, sizeof(shots));
    ip_format_remaining(p, remaining, sizeof(remaining));
    ip_format_next_time(p, next_time, sizeof(next_time));
    ip_format_eta(p, eta, sizeof(eta));
    ip_format_settings(&ip_settings,
                       tv, sizeof(tv), av, sizeof(av), iso, sizeof(iso));

    int state = ip_state_id(p);
    const char *state_name = ip_state_name(state);

#ifdef CONFIG_VXWORKS
    /* Ensure the ML palette is active before drawing, not only afterwards. */
    set_ml_palette();
#endif

    /*
     * Draw into the stable idle buffer, never the visible buffer.  The 450D
     * real BMP pointer can change while a render is in progress; the drawing
     * helpers re-read bmp_vram(), so a direct-to-real render can split the
     * page between two buffers while the cache snapshots only one of them.
     * The menu uses the same idle-buffer pattern.  Ports without an idle
     * buffer fall back to the visible buffer.
     */
    uint8_t *vram = ip_begin_render();
    if (!vram)
    {
        ip_end_render();
        return 0;
    }

    BMP_LOCK(
        bmp_fill(ip_col_bg, 0, 0, BMP_SCREEN_WIDTH, BMP_SCREEN_HEIGHT);

        bmp_fill(ip_col_bars, 0, 0, BMP_SCREEN_WIDTH, IP_HEADER_H);
        bmp_draw_rect(ip_col_labels, IP_BORDER_MARGIN, IP_BORDER_Y,
                      IP_BORDER_W, IP_BORDER_H);

        bmp_printf(FONT(FONT_MED, ip_col_text, ip_col_bars),
                   12, 8, "Intervalometer");

        ip_draw_state(state_name, 8);

        bmp_printf(FONT(FONT_MED, ip_col_labels, ip_col_bg),
                   20, IP_ROW_SHOTS_Y - IP_LABEL_OFFSET, "SHOTS");
        ip_draw_centered(shots, BMP_SCREEN_WIDTH / 2, IP_ROW_SHOTS_Y, 2,
                         ip_col_values, ip_col_bg);

        bmp_printf(FONT(FONT_MED, ip_col_labels, ip_col_bg),
                   20, IP_ROW_REMAIN_Y - IP_LABEL_OFFSET, "REMAINING");
        ip_draw_remaining_row(remaining, next_time);

        bmp_printf(FONT(FONT_MED, ip_col_labels, ip_col_bg),
                   20, IP_ROW_ETA_Y - IP_LABEL_OFFSET, "TIME LEFT");
        ip_draw_centered(eta, BMP_SCREEN_WIDTH / 2, IP_ROW_ETA_Y, 2,
                         ip_col_values, ip_col_bg);

        ip_draw_label_centered("TV",  BMP_SCREEN_WIDTH / 6,
                               IP_ROW_SET_Y - IP_LABEL_OFFSET);
        ip_draw_label_centered("AV",  BMP_SCREEN_WIDTH / 2,
                               IP_ROW_SET_Y - IP_LABEL_OFFSET);
        ip_draw_label_centered("ISO", BMP_SCREEN_WIDTH * 5 / 6,
                               IP_ROW_SET_Y - IP_LABEL_OFFSET);

        ip_draw_centered(tv,  BMP_SCREEN_WIDTH / 6, IP_ROW_SET_Y, 2,
                         ip_col_values, ip_col_bg);
        ip_draw_centered(av,  BMP_SCREEN_WIDTH / 2, IP_ROW_SET_Y, 2,
                         ip_col_values, ip_col_bg);
        ip_draw_centered(iso, BMP_SCREEN_WIDTH * 5 / 6, IP_ROW_SET_Y, 2,
                         ip_col_values, ip_col_bg);

        ip_draw_footer();

        memcpy(ip_cache, vram, IP_COPY_BYTES);
    )

    ip_end_render();

    ip_log_battery();

    ip_cache_valid = 1;
    ip_last_settings = ip_settings;
    ip_last_progress = *p;
    ip_last_state_id = state;
    ip_last_battery_bars = ip_battery ? ip_battery_bars() : -1;

#ifdef CONFIG_VXWORKS
    set_ml_palette();
    ip_last_palette_ms = get_ms_clock_value();
#endif

    return 1;
}

/* Copy one redrawn display band from the framebuffer into the cache, so a
 * partial update does not have to recapture the whole screen. */
static void ip_update_cache_band(int y, int h)
{
    if (!ip_cache || !ip_cache_valid) return;

    uint8_t *vram = bmp_vram();
    if (!vram) return;

#ifdef CONFIG_VXWORKS
    if ((y & 1) || (h & 1) || h <= 0) return;
#else
    if (h <= 0) return;
#endif

    int off = BM(0, y);
    int bytes = BM(0, y + h) - off;

    if (off < 0 || bytes <= 0 || off + bytes > BMP_VRAM_SIZE) return;

    memcpy(ip_cache + off, vram + off, bytes);
}

/* Redraw only the fields that changed.  The page layout is opaque, so a
 * changed value can be erased with a black band and redrawn without touching
 * the labels, header or footer. */
static int ip_render_values(const struct interval_progress *p)
{
    if (!p || !ip_cache || !ip_cache_valid || !bmp_lock) return 0;
    if (!DISPLAY_IS_ON || lv || gui_menu_shown()) return 0;
    if (bmp_is_drawing_to_idle()) return 0;

    ip_load_colors();

    struct ip_settings s;
    ip_read_settings(&s);

    int state = ip_state_id(p);
    int state_changed = (state != ip_last_state_id);
    int shots_changed = (p->shots != ip_last_progress.shots);
    int remaining_changed = (p->shots_remaining != ip_last_progress.shots_remaining);
    int next_changed =
        (p->next_shot_in != ip_last_progress.next_shot_in) ||
        (p->running != ip_last_progress.running);
    int eta_changed = (p->eta_seconds != ip_last_progress.eta_seconds);
    int settings_changed =
        (memcmp(&s, &ip_last_settings, sizeof(s)) != 0);
    int battery_bars = ip_battery ? ip_battery_bars() : -1;
    int battery_changed = (battery_bars != ip_last_battery_bars);

    if (!state_changed && !shots_changed && !remaining_changed &&
        !next_changed && !eta_changed && !settings_changed &&
        !battery_changed)
        return 1;                       /* valid page, nothing to redraw */

    char shots[24];
    char remaining[32];
    char next_time[24];
    char eta[32];
    char tv[24];
    char av[24];
    char iso[24];

    ip_format_shots(p, shots, sizeof(shots));
    ip_format_remaining(p, remaining, sizeof(remaining));
    ip_format_next_time(p, next_time, sizeof(next_time));
    ip_format_eta(p, eta, sizeof(eta));
    ip_format_settings(&s, tv, sizeof(tv), av, sizeof(av), iso, sizeof(iso));

    const char *state_name = ip_state_name(state);

#ifdef CONFIG_VXWORKS
    /* Make sure the ML palette is active before the partial fills. */
    set_ml_palette();
#endif

    /* Draw into the stable idle buffer; see ip_render_page().  The idle flag
     * must stay set through ip_update_cache_band(), which re-reads bmp_vram(). */
    uint8_t *vram = ip_begin_render();
    if (!vram)
    {
        ip_end_render();
        return 0;
    }

    BMP_LOCK(
        if (state_changed)
        {
            bmp_fill(ip_col_bars, BMP_SCREEN_WIDTH / 2, 0,
                     BMP_SCREEN_WIDTH / 2, IP_HEADER_H);
            ip_draw_state(state_name, 8);
            ip_update_cache_band(0, IP_HEADER_H);
        }

        if (shots_changed)
        {
            bmp_fill(ip_col_bg, 0, IP_ROW_SHOTS_Y,
                     BMP_SCREEN_WIDTH, IP_ROW_H);
            ip_draw_centered(shots, BMP_SCREEN_WIDTH / 2, IP_ROW_SHOTS_Y, 2,
                             ip_col_values, ip_col_bg);
            ip_update_cache_band(IP_ROW_SHOTS_Y, IP_ROW_H);
        }

        if (remaining_changed || next_changed)
        {
            bmp_fill(ip_col_bg, 0, IP_ROW_REMAIN_Y,
                     BMP_SCREEN_WIDTH, IP_ROW_H);
            ip_draw_remaining_row(remaining, next_time);
            ip_update_cache_band(IP_ROW_REMAIN_Y, IP_ROW_H);
        }

        if (eta_changed)
        {
            bmp_fill(ip_col_bg, 0, IP_ROW_ETA_Y,
                     BMP_SCREEN_WIDTH, IP_ROW_H);
            ip_draw_centered(eta, BMP_SCREEN_WIDTH / 2, IP_ROW_ETA_Y, 2,
                             ip_col_values, ip_col_bg);
            ip_update_cache_band(IP_ROW_ETA_Y, IP_ROW_H);
        }

        if (settings_changed)
        {
            bmp_fill(ip_col_bg, 0, IP_ROW_SET_Y,
                     BMP_SCREEN_WIDTH, IP_ROW_H);
            ip_draw_centered(tv,  BMP_SCREEN_WIDTH / 6, IP_ROW_SET_Y, 2,
                             ip_col_values, ip_col_bg);
            ip_draw_centered(av,  BMP_SCREEN_WIDTH / 2, IP_ROW_SET_Y, 2,
                             ip_col_values, ip_col_bg);
            ip_draw_centered(iso, BMP_SCREEN_WIDTH * 5 / 6, IP_ROW_SET_Y, 2,
                             ip_col_values, ip_col_bg);
            ip_update_cache_band(IP_ROW_SET_Y, IP_ROW_H);
        }

        if (battery_changed)
        {
            ip_draw_footer();
            ip_update_cache_band(IP_FOOTER_Y, IP_FOOTER_H);
        }
    )

    ip_end_render();

    if (battery_changed)
        ip_log_battery();

    ip_last_settings = s;
    ip_last_progress = *p;
    ip_last_state_id = state;
    ip_last_battery_bars = battery_bars;
    return 1;
}

static void ip_copy_cache(void)
{
    if (!ip_cache || !ip_cache_valid || !bmp_lock) return;
    if (!DISPLAY_IS_ON || lv || gui_menu_shown()) return;
    if (bmp_is_drawing_to_idle()) return;

    uint8_t *real = bmp_vram_real();
    if (!real) return;

    /* The 450D real BMP pointer alternates between two buffers, so log it
     * sparsely: a change is still useful to correlate with a split render,
     * but one line every few seconds is enough to keep the log small. */
    static uint8_t *ip_last_real;
    static uint32_t ip_last_real_log_ms;
    uint32_t now = get_ms_clock_value();
    if (real != ip_last_real &&
        (uint32_t)(now - ip_last_real_log_ms) >= 10000)
    {
        ip_logf("bmp real=%x idle=%x", (int)real, (int)bmp_vram_idle());
        ip_last_real = real;
        ip_last_real_log_ms = now;
    }

    ip_front_buffer_disable();

    BMP_LOCK(
        memcpy(BMP_VRAM_START(real), ip_cache, IP_COPY_BYTES);
    )

#ifdef CONFIG_VXWORKS
    /* Canon resets the 4-bit palette on its own screen blits.  Without this,
     * palette index 9 (COLOR_BLACK) becomes transparent and the page shows
     * Canon's GUI through its background.  The LiveView version did this
     * after every copy; the photo-mode port lost it. */
    set_ml_palette();
    ip_last_palette_ms = get_ms_clock_value();
#endif

    ip_front_buffer_disable();
}

/* ------------------------------------------------------------------ */
/* activation                                                         */
/* ------------------------------------------------------------------ */

static int ip_alloc_cache(void)
{
    if (ip_cache) return 1;

    if (GetFreeMemForMalloc() < (int)BMP_VRAM_SIZE + 0x10000)
    {
        ip_alloc_failed = 1;
        ML_TRACE(1, "[INTPROG] alloc refused: malloc=%d",
                 GetFreeMemForMalloc());
        return 0;
    }

    ip_cache = malloc(BMP_VRAM_SIZE);
    if (!ip_cache)
    {
        ip_alloc_failed = 1;
        ML_TRACE(1, "[INTPROG] alloc failed: malloc=%d",
                 GetFreeMemForMalloc());
        return 0;
    }

    ip_alloc_failed = 0;
    ML_TRACE(2, "[INTPROG] cache allocated, malloc free=%d",
             GetFreeMemForMalloc());
    return 1;
}

static int ip_draw_activate(const struct interval_progress *p)
{
    if (!p) return 0;
    if (!DISPLAY_IS_ON || lv)
    {
        ip_logf("activate fail: display=%d lv=%d", DISPLAY_IS_ON, lv);
        return 0;
    }
    if (!bmp_lock) { ip_logf("activate fail: no bmp_lock"); return 0; }
    if (!ip_alloc_cache())
    {
        ip_logf("activate fail: no cache malloc=%d", GetFreeMemForMalloc());
        return 0;
    }
    if (bmp_is_drawing_to_idle() || !bmp_vram_real())
    {
        ip_logf("activate fail: idle=%d vram=%d",
                bmp_is_drawing_to_idle(), (int)bmp_vram_real());
        return 0;
    }

    ip_front_buffer_disable();
    ip_front_held = 1;
    interval_statusbar_suppress(1);

    ip_active = 1;
    ip_active_since = get_ms_clock_value();
    ip_cache_valid = 0;
    ip_force_render = 1;
    ip_last_render_ms = 0;
    ip_last_copy_ms = 0;
    ip_last_palette_ms = 0;
    ip_last_state_id = -1;

    if (!ip_render_page(p))
    {
        ip_logf("activate fail: render lv=%d menu=%d idle=%d",
                lv, gui_menu_shown(), bmp_is_drawing_to_idle());
        ip_draw_deactivate();
        return 0;
    }

    ip_force_render = 0;
    ip_last_render_ms = get_ms_clock_value();
    ip_logf("activate ok cache=%d fb=%d", ip_cache_valid,
            ip_front_buffer_disabled());
    ML_TRACE(2, "[INTPROG] page active fb=%d",
             ip_front_buffer_disabled());
    return 1;
}

/* Force a full page render on the next update.  Used after the panel wakes so
 * the cached values are not the ones from before the sleep. */
void ip_draw_refresh(void)
{
    ip_force_render = 1;
}

void ip_draw_deactivate(void)
{
    if (!ip_active) return;

    int can_redraw =
        !gui_menu_shown() && DISPLAY_IS_ON && !lv &&
        gui_state == GUISTATE_IDLE && CURRENT_GUI_MODE == 0 &&
        !PLAY_MODE && !QR_MODE;

    if (ip_front_held)
    {
        /* If the ML menu took the gate, let menu_close() own it. */
        if (!gui_menu_shown())
            ip_front_buffer_enable(can_redraw ? 1 : 0);
        ip_front_held = 0;
    }

    ip_active = 0;
    ip_cache_valid = 0;
    interval_statusbar_suppress(0);
    ip_logf("deactivate redraw=%d menu=%d lv=%d disp=%d fb=%d",
            can_redraw, gui_menu_shown(), lv, DISPLAY_IS_ON,
            ip_front_buffer_disabled());
    ML_TRACE(2, "[INTPROG] page hidden redraw=%d", can_redraw);
}

void ip_draw_free(void)
{
    if (ip_cache)
    {
        free(ip_cache);
        ip_cache = 0;
    }
    ip_cache_valid = 0;
    ip_alloc_failed = 0;
}

/* ------------------------------------------------------------------ */
/* public entry                                                       */
/* ------------------------------------------------------------------ */

void ip_draw_update(const struct interval_progress *p, int show)
{
    if (lv || gui_menu_shown())
    {
        if (ip_active) ip_draw_deactivate();
        return;
    }

    if (!show || !p)
    {
        if (ip_active) ip_draw_deactivate();
        return;
    }

    if (!ip_active)
    {
        if (!ip_draw_activate(p)) return;
    }

    interval_statusbar_suppress(1);

    if (!ip_front_buffer_disabled())
    {
        ip_front_buffer_disable();
        ip_front_held = 1;
    }

    /* Keep the page and gate alive while the display is off; just do not
     * write to a dark display.  The next tick after it comes back copies the
     * cache immediately. */
    if (!DISPLAY_IS_ON)
        return;

    uint32_t now = get_ms_clock_value();

    if (ip_force_render || !ip_cache_valid)
    {
        ip_force_render = 0;
        if (!ip_render_page(p))
        {
            ip_logf("full render failed lv=%d menu=%d idle=%d",
                    lv, gui_menu_shown(), bmp_is_drawing_to_idle());
            /* Transient failure: keep the page active and retry. */
            if (lv || gui_menu_shown()) ip_draw_deactivate();
            return;
        }
        ip_last_render_ms = now;
    }
    else
    {
        if ((uint32_t)(now - ip_last_render_ms) >= IP_RENDER_MS)
        {
            if (ip_render_values(p))
            {
                ip_last_render_ms = now;
            }
            else if (lv || gui_menu_shown())
            {
                ip_draw_deactivate();
                return;
            }
        }
    }

    if (ip_cache_valid &&
        (uint32_t)(now - ip_last_copy_ms) >= IP_COPY_MS)
    {
        ip_copy_cache();
        ip_last_copy_ms = now;
    }

#ifdef CONFIG_VXWORKS
    /* Canon resets the palette on its own blits; refresh it even when the
     * page values have not changed (for example while waiting for a trigger). */
    if ((uint32_t)(now - ip_last_palette_ms) >= 1000)
    {
        set_ml_palette();
        ip_last_palette_ms = now;
    }
#endif
}

int ip_draw_active(void)
{
    return ip_active;
}

int ip_draw_alloc_failed(void)
{
    return ip_alloc_failed;
}

int ip_draw_cache_valid(void)
{
    return ip_cache_valid;
}

int ip_draw_active_ms(void)
{
    if (!ip_active) return -1;
    return (int)(get_ms_clock_value() - ip_active_since);
}

void ip_draw_status_text(char *buf, int size)
{
    if (!buf || size <= 0) return;

    if (ip_config_save_in_progress())
        snprintf(buf, size, "Saving settings");
    else if (ip_alloc_failed)
        snprintf(buf, size, "No memory");
    else if (ip_active)
        snprintf(buf, size, "Active");
    else if (ip_cache)
        snprintf(buf, size, "Ready");
    else
        snprintf(buf, size, "Waiting");
}
