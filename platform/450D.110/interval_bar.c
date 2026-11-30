/** \file
 * 450D photo-mode status line.
 *
 * This is the 450D-specific renderer for the intervalometer and generic
 * module status messages.  The shared shoot.c code builds the text and
 * decides whether a label is wanted; this file owns all framebuffer,
 * palette, font, snapshot and screen-state handling.
 */

#include "interval_bar.h"

#include "dryos.h"
#include "bmp.h"
#include "consts.h"
#include "debug.h"
#include "dialog.h"
#include "gui-common.h"
#include "menu.h"
#include "propvalues.h"
#include "zebra.h"

static int     interval_bar_shown = 0;
static char    interval_bar_text[64];
static int     interval_bar_text_error = 0;
static int     interval_bar_last_fg_raw = -1;

/* True when Canon owns the screen (menu, playback, LiveView, display off).
 * These transitions repaint the bottom strip, so any label/snapshot from
 * the shooting screen is no longer valid. */
static int interval_bar_canon_screen()
{
    if (lv) return 1;
    if (!DISPLAY_IS_ON) return 1;
    if (gui_menu_shown()) return 1;             /* ML menu */
    if (CURRENT_GUI_MODE != 0) return 1;        /* Canon menu, play, Q... */
    if (PLAY_MODE || MENU_MODE || QR_MODE) return 1; /* Canon screens */
    if (gui_state != GUISTATE_IDLE) return 1;
    return 0;
}

static int interval_bar_screen_ok()
{
    int ok = 1;

    if (interval_bar_canon_screen()) ok = 0;
    else if (!display_idle()) ok = 0;              /* dialog handler must be ShootOlc */

    static int last_ok = -1;
    if (ok != last_ok)
    {
        last_ok = ok;
        ML_TRACE(1, "[ML] intbar screen_ok=%d lv=%d disp=%d mlmenu=%d play=%d menu=%d qr=%d gui=%d mode=%d handler=%x",
                 ok, lv, DISPLAY_IS_ON, gui_menu_shown(),
                 PLAY_MODE, MENU_MODE, QR_MODE, gui_state, CURRENT_GUI_MODE,
                 (unsigned)get_current_dialog_handler());
    }

    return ok;
}


/* Same position as before: x=10, bottom edge of the screen (720x480). */
#define INTERVAL_BAR_TEXT_X 10
#define INTERVAL_BAR_REDRAW_MS 10
/* nudge the label down, away from Canon's widget band; glyph rows that
 * fall past the bottom of the screen are clipped by the font renderer */
#define INTERVAL_BAR_TEXT_DOWN 3

/* Read one 4-bit pixel from the current framebuffer.  Unlike bmp_getpixel()
 * this takes real screen coordinates on the VxWorks 4-bit framebuffer. */
static int interval_bar_read_pixel(int x, int y)
{
    uint8_t* vram = bmp_vram();
    if (!vram) return 0;
#ifdef CONFIG_VXWORKS
    uint8_t b = vram[(x / 2) + (y / 2) * BMPPITCH];
    return (x & 1) ? (b >> 4) : (b & 0x0F);
#else
    return vram[x + y * BMPPITCH];
#endif
}

/* Pick a text color that contrasts with the current strip background.
 *
 * Canon's Screen color setting changes the shooting-settings background but
 * PROP_SCREEN_COLOR is not reliable here (it stays 0).  Sample a clear spot
 * in the same row and use its palette entry instead:
 *  - dark background (black scheme) -> white text;
 *  - neutral light background (gray scheme) -> black text;
 *  - saturated background (blue/brown schemes) -> white text.
 */
static int interval_bar_text_color(int text_y)
{
    extern int RGB_Palette[];

    int stored = interval_bar_read_pixel(600, text_y + fontspec_height(FONT_MED) / 2);
    if (stored == 0 || stored > 15)
        return COLOR_BLACK;

    /* RGB_Palette[] is the packed ARGB palette used by the 4-bit
     * framebuffer: R = bits 8..15, G = 16..23, B = 24..31. */
    uint32_t p = (uint32_t)RGB_Palette[stored];
    int r = (p >>  8) & 0xFF;
    int g = (p >> 16) & 0xFF;
    int b = (p >> 24) & 0xFF;
    int max = r > g ? r : g;
    int min = r < g ? r : g;
    if (b > max) max = b;
    if (b < min) min = b;

    int luma = (r * 299 + g * 587 + b * 114) / 1000;
    int chroma = max - min;

    if (luma < 0x20) return COLOR_WHITE;       /* black background */
    if (chroma < 0x18) return COLOR_BLACK;     /* neutral gray/white */
    return COLOR_WHITE;                        /* blue/brown */
}

/* Palette index closest to red in the palette that is actually on screen.
 *
 * The status strip draws with bmp_palette_hold set, i.e. under Canon's
 * palette, on purpose (see 3A.3/3A.5).  bmp_putpixel_fast()/D2V() would map
 * ML's logical colours through bmp_palette_lut[] (COLOR_RED -> ML palette
 * index 1), and Canon's index 1 is not red - on the 450D it renders white.
 * Look the red entry up in RGB_Palette[] instead and draw the line with the
 * raw pixel writer.  Falls back to whatever entry is least far from red. */
static int interval_bar_red_index(void)
{
    extern int RGB_Palette[];

    int best = 1;
    int best_d = -1;

    for (int i = 1; i < 16; i++)
    {
        uint32_t p = (uint32_t)RGB_Palette[i];
        int r = (p >>  8) & 0xFF;
        int g = (p >> 16) & 0xFF;
        int b = (p >> 24) & 0xFF;
        int d = (255 - r) * (255 - r) + g * g + b * b;   /* distance to red */

        if (best_d < 0 || d < best_d)
        {
            best_d = d;
            best = i;
        }
    }

    return best;
}

/* Advance width of a status-line string, matching interval_bar_render_text().
 * Used to restore the full old-label rectangle from the clean snapshot. */
static int interval_bar_text_advance(const char* text)
{
    struct font* dyn = fontspec_font(FONT_SMALL_MED);
    font* f = dyn ? (font*)dyn->bitmap : 0;
    if (!text || !f || !f->cTable || f->width <= 0)
        return 0;

    int advance = 0;
    for (const char* s = text; *s; s++)
    {
        int ch = (unsigned char)*s;
        if (ch == '\n')
            break;

        if (ch < f->hdr.charFirst || ch > f->hdr.charLast)
        {
            advance += f->width;
            continue;
        }

        int pixel_width = (unsigned char)f->wTable[ch];
        if (pixel_width > f->width)
            pixel_width = f->width;
        advance += pixel_width;
    }

    return advance;
}

/* term20 is a thin bitmap font.  Draw every set glyph pixel a second time
 * one pixel to the right to make the interval text a little heavier.  Only
 * foreground pixels are written, so the transparent background is kept.
 * The same renderer is used by the eraser (with the background color), so
 * the extra bold column is removed as well. */
#define INTERVAL_BAR_BOLD 1

static void interval_bar_render_text(const char* text, int fg, int x, int y)
{
    struct font* dyn = fontspec_font(FONT_SMALL_MED);
    font* f = dyn ? (font*)dyn->bitmap : 0;
    uint8_t* vram = bmp_vram();

    if (!vram || !f || !f->cTable ||
        f->hdr.height <= 0 || f->hdr.charSize <= 0 || f->width <= 0)
    {
        bmp_printf(FONT(FONT_SMALL_MED, fg, 0), x, y, "%s", text);
        return;
    }

    int height = f->hdr.height;
    int stride = f->width;

    for (const char* s = text; *s; s++)
    {
        int ch = (unsigned char)*s;
        if (ch == '\n')
        {
            x = INTERVAL_BAR_TEXT_X;
            y += height;
            continue;
        }
        if (ch < f->hdr.charFirst || ch > f->hdr.charLast)
        {
            x += stride;
            continue;
        }

        char* cdata = &f->cTable[(ch - f->hdr.charFirst) * f->hdr.charSize];
        int pixel_width = (unsigned char)f->wTable[ch];
        if (pixel_width > stride)
            pixel_width = stride;

        for (int yy = 0; yy < height; yy++)
        {
            if (y + yy < BMP_H_MINUS || y + yy >= BMP_H_PLUS)
                continue;

            for (int xx = 0; xx < pixel_width; xx++)
            {
                if (!(cdata[yy * stride / 8 + xx / 8] & (1 << (xx % 8))))
                    continue;

                for (int dx = 0; dx <= INTERVAL_BAR_BOLD; dx++)
                {
                    int px = x + xx + dx;
                    if (px >= BMP_W_MINUS && px < BMP_W_PLUS)
                        bmp_putpixel_fast(vram, px, y + yy, fg);
                }
            }
        }

        x += pixel_width;
    }
}

/* Write a raw 4-bit palette index.  Unlike bmp_putpixel_fast(), this does
 * not go through D2V(), so it can restore transparent/black background
 * pixels (index 0) as well as visible ones. */
static void interval_bar_put_pixel_raw(
    uint8_t* vram, int x, int y, int stored)
{
#ifdef CONFIG_VXWORKS
    uint8_t* p = &vram[(x / 2) + (y / 2) * BMPPITCH];
    if (x & 1)
        *p = (*p & 0x0F) | ((stored & 0x0F) << 4);
    else
        *p = (*p & 0xF0) | (stored & 0x0F);
#else
    vram[x + y * BMPPITCH] = (uint8_t)(stored & 0xFF);
#endif
}

/* Erase glyph pixels using the raw stored background index.  This variant
 * deliberately has no bmp_printf() fallback: fg=bg=0 would be interpreted
 * as "white on black" by bmp_puts() and paint a box. */
static void interval_bar_render_text_raw(
    const char* text, int stored, int x, int y)
{
    struct font* dyn = fontspec_font(FONT_SMALL_MED);
    font* f = dyn ? (font*)dyn->bitmap : 0;
    uint8_t* vram = bmp_vram();

    if (!vram || !f || !f->cTable ||
        f->hdr.height <= 0 || f->hdr.charSize <= 0 || f->width <= 0)
        return;

    int height = f->hdr.height;
    int stride = f->width;

    for (const char* s = text; *s; s++)
    {
        int ch = (unsigned char)*s;
        if (ch == '\n')
        {
            x = INTERVAL_BAR_TEXT_X;
            y += height;
            continue;
        }
        if (ch < f->hdr.charFirst || ch > f->hdr.charLast)
        {
            x += stride;
            continue;
        }

        char* cdata = &f->cTable[(ch - f->hdr.charFirst) * f->hdr.charSize];
        int pixel_width = (unsigned char)f->wTable[ch];
        if (pixel_width > stride)
            pixel_width = stride;

        for (int yy = 0; yy < height; yy++)
        {
            if (y + yy < BMP_H_MINUS || y + yy >= BMP_H_PLUS)
                continue;

            for (int xx = 0; xx < pixel_width; xx++)
            {
                if (!(cdata[yy * stride / 8 + xx / 8] & (1 << (xx % 8))))
                    continue;

                for (int dx = 0; dx <= INTERVAL_BAR_BOLD; dx++)
                {
                    int px = x + xx + dx;
                    if (px >= BMP_W_MINUS && px < BMP_W_PLUS)
                        interval_bar_put_pixel_raw(vram, px, y + yy, stored);
                }
            }
        }

        x += pixel_width;
    }
}

/* Clean background snapshot for the bottom strip.
 *
 * Erasing with a single sampled colour leaves grey/black blocks when the
 * strip is not uniform (Canon's widget band and the Screen colour can both
 * vary across it).  Capture the strip while no status text is shown, then
 * restore the old glyph pixels from this snapshot.
 */
#define INTERVAL_BAR_BG_W 720
#define INTERVAL_BAR_BG_H 24
#define INTERVAL_BAR_BG_Y0 (480 - INTERVAL_BAR_BG_H)
#define INTERVAL_BAR_BG_BYTES ((INTERVAL_BAR_BG_W + 1) / 2)

static uint8_t interval_bar_bg[INTERVAL_BAR_BG_H][INTERVAL_BAR_BG_BYTES];
static int     interval_bar_bg_valid = 0;

/* Packed 4-bit accessors for the clean-strip snapshot. */
static int interval_bar_bg_get(int x, int y)
{
    int row = y - INTERVAL_BAR_BG_Y0;
    if (x < 0 || x >= INTERVAL_BAR_BG_W || row < 0 || row >= INTERVAL_BAR_BG_H)
        return 0;

    uint8_t b = interval_bar_bg[row][x >> 1];
    return (x & 1) ? (b >> 4) : (b & 0x0F);
}

static void interval_bar_bg_set(int x, int y, int stored)
{
    int row = y - INTERVAL_BAR_BG_Y0;
    if (x < 0 || x >= INTERVAL_BAR_BG_W || row < 0 || row >= INTERVAL_BAR_BG_H)
        return;

    uint8_t* p = &interval_bar_bg[row][x >> 1];
    if (x & 1)
        *p = (*p & 0x0F) | ((stored & 0x0F) << 4);
    else
        *p = (*p & 0xF0) | (stored & 0x0F);
}

/* Capture the clean strip.  Call only while no status text is on screen. */
static void interval_bar_capture_bg(void)
{
    int saved_hold = bmp_palette_hold;
    bmp_palette_hold = 1;

    uint8_t* vram = bmp_vram();
    if (!vram)
    {
        interval_bar_bg_valid = 0;
        ML_TRACE(1, "[ML] intbar capture: no vram");
        bmp_palette_hold = saved_hold;
        return;
    }

    for (int row = 0; row < INTERVAL_BAR_BG_H; row++)
    {
        int y = INTERVAL_BAR_BG_Y0 + row;

        for (int x = 0; x < INTERVAL_BAR_BG_W; x++)
        {
#ifdef CONFIG_VXWORKS
            uint8_t b = vram[(x / 2) + (y / 2) * BMPPITCH];
            int stored = (x & 1) ? (b >> 4) : (b & 0x0F);
#else
            int stored = vram[x + y * BMPPITCH];
#endif
            interval_bar_bg_set(x, y, stored);
        }
    }

    interval_bar_bg_valid = 1;
    ML_TRACE(1, "[ML] intbar capture vram=%x real=%x idleptr=%x idleflag=%d shown=%d text='%s'",
             (unsigned)vram, (unsigned)bmp_vram_real(),
             (unsigned)bmp_vram_idle(), bmp_is_drawing_to_idle(),
             interval_bar_shown, interval_bar_text);
    bmp_palette_hold = saved_hold;
}

/* Restore old glyph pixels from the clean background snapshot.  This variant
 * deliberately has no bmp_printf() fallback: fg=bg=0 would be interpreted
 * as "white on black" by bmp_puts() and paint a box. */
static void interval_bar_restore_text(const char* text, int x, int y)
{
    struct font* dyn = fontspec_font(FONT_SMALL_MED);
    font* f = dyn ? (font*)dyn->bitmap : 0;
    uint8_t* vram = bmp_vram();

    if (!vram || !f || !f->cTable ||
        f->hdr.height <= 0 || f->hdr.charSize <= 0 || f->width <= 0)
        return;

    int height = f->hdr.height;
    int stride = f->width;

    for (const char* s = text; *s; s++)
    {
        int ch = (unsigned char)*s;
        if (ch == '\n')
        {
            x = INTERVAL_BAR_TEXT_X;
            y += height;
            continue;
        }
        if (ch < f->hdr.charFirst || ch > f->hdr.charLast)
        {
            x += stride;
            continue;
        }

        char* cdata = &f->cTable[(ch - f->hdr.charFirst) * f->hdr.charSize];
        int pixel_width = (unsigned char)f->wTable[ch];
        if (pixel_width > stride)
            pixel_width = stride;

        for (int yy = 0; yy < height; yy++)
        {
            int py = y + yy;
            if (py < INTERVAL_BAR_BG_Y0 || py >= INTERVAL_BAR_BG_Y0 + INTERVAL_BAR_BG_H)
                continue;

            for (int xx = 0; xx < pixel_width; xx++)
            {
                if (!(cdata[yy * stride / 8 + xx / 8] & (1 << (xx % 8))))
                    continue;

                for (int dx = 0; dx <= INTERVAL_BAR_BOLD; dx++)
                {
                    int px = x + xx + dx;
                    if (px >= 0 && px < INTERVAL_BAR_BG_W)
                        interval_bar_put_pixel_raw(
                            vram, px, py, interval_bar_bg_get(px, py));
                }
            }
        }

        x += pixel_width;
    }
}

/* Restore every pixel of a rectangle from the clean snapshot.  This is used
 * for the old label box instead of relying on the glyph mask: it guarantees
 * that stale glyphs from earlier messages cannot survive a text change.  The
 * snapshot preserves the real background, so this is not the solid-colour
 * rectangle that used to blink. */
static void interval_bar_restore_rect(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0)
        return;

    uint8_t* vram = bmp_vram();
    if (!vram)
        return;

    int x1 = x + w;
    int y1 = y + h;

    if (x < 0) x = 0;
    if (x1 > INTERVAL_BAR_BG_W) x1 = INTERVAL_BAR_BG_W;
    if (y < INTERVAL_BAR_BG_Y0) y = INTERVAL_BAR_BG_Y0;
    if (y1 > INTERVAL_BAR_BG_Y0 + INTERVAL_BAR_BG_H)
        y1 = INTERVAL_BAR_BG_Y0 + INTERVAL_BAR_BG_H;

    for (int py = y; py < y1; py++)
    {
        for (int px = x; px < x1; px++)
            interval_bar_put_pixel_raw(vram, px, py, interval_bar_bg_get(px, py));
    }
}

/* Temporary diagnostic: count old glyph pixels that still differ from the
 * snapshot after the erase.  Zero means the old label is fully gone. */
static int interval_bar_check_erased(const char* text, int x, int y)
{
    struct font* dyn = fontspec_font(FONT_SMALL_MED);
    font* f = dyn ? (font*)dyn->bitmap : 0;
    if (!text || !f || !f->cTable ||
        f->hdr.height <= 0 || f->hdr.charSize <= 0 || f->width <= 0)
        return -1;

    int height = f->hdr.height;
    int stride = f->width;
    int residue = 0;

    for (const char* s = text; *s; s++)
    {
        int ch = (unsigned char)*s;
        if (ch == '\n')
        {
            x = INTERVAL_BAR_TEXT_X;
            y += height;
            continue;
        }
        if (ch < f->hdr.charFirst || ch > f->hdr.charLast)
        {
            x += stride;
            continue;
        }

        char* cdata = &f->cTable[(ch - f->hdr.charFirst) * f->hdr.charSize];
        int pixel_width = (unsigned char)f->wTable[ch];
        if (pixel_width > stride)
            pixel_width = stride;

        for (int yy = 0; yy < height; yy++)
        {
            int py = y + yy;
            if (py < INTERVAL_BAR_BG_Y0 || py >= INTERVAL_BAR_BG_Y0 + INTERVAL_BAR_BG_H)
                continue;

            for (int xx = 0; xx < pixel_width; xx++)
            {
                if (!(cdata[yy * stride / 8 + xx / 8] & (1 << (xx % 8))))
                    continue;

                for (int dx = 0; dx <= INTERVAL_BAR_BOLD; dx++)
                {
                    int px = x + xx + dx;
                    if (px >= 0 && px < INTERVAL_BAR_BG_W &&
                        interval_bar_read_pixel(px, py) != interval_bar_bg_get(px, py))
                        residue++;
                }
            }
        }

        x += pixel_width;
    }

    return residue;
}

/* Diagnostic: count old glyph pixels that still contain the foreground
 * index, either in the live framebuffer or in the captured background. */
static int interval_bar_count_fg(const char* text, int x, int y,
                                 int fg_raw, int from_snapshot)
{
    if (fg_raw < 0)
        return -1;

    struct font* dyn = fontspec_font(FONT_SMALL_MED);
    font* f = dyn ? (font*)dyn->bitmap : 0;
    if (!text || !f || !f->cTable ||
        f->hdr.height <= 0 || f->hdr.charSize <= 0 || f->width <= 0)
        return -1;

    int height = f->hdr.height;
    int stride = f->width;
    int count = 0;

    for (const char* s = text; *s; s++)
    {
        int ch = (unsigned char)*s;
        if (ch == '\n')
        {
            x = INTERVAL_BAR_TEXT_X;
            y += height;
            continue;
        }
        if (ch < f->hdr.charFirst || ch > f->hdr.charLast)
        {
            x += stride;
            continue;
        }

        char* cdata = &f->cTable[(ch - f->hdr.charFirst) * f->hdr.charSize];
        int pixel_width = (unsigned char)f->wTable[ch];
        if (pixel_width > stride)
            pixel_width = stride;

        for (int yy = 0; yy < height; yy++)
        {
            int py = y + yy;
            if (py < INTERVAL_BAR_BG_Y0 || py >= INTERVAL_BAR_BG_Y0 + INTERVAL_BAR_BG_H)
                continue;

            for (int xx = 0; xx < pixel_width; xx++)
            {
                if (!(cdata[yy * stride / 8 + xx / 8] & (1 << (xx % 8))))
                    continue;

                for (int dx = 0; dx <= INTERVAL_BAR_BOLD; dx++)
                {
                    int px = x + xx + dx;
                    if (px < 0 || px >= INTERVAL_BAR_BG_W)
                        continue;

                    int v = from_snapshot
                        ? interval_bar_bg_get(px, py)
                        : interval_bar_read_pixel(px, py);
                    if (v == fg_raw)
                        count++;
                }
            }
        }

        x += pixel_width;
    }

    return count;
}

/* Fallback sampling, used only if the clean snapshot could not be captured.
 * A single sample is fragile when the strip is not uniform, so this is only
 * a last resort; the normal path restores exact pixels from the snapshot. */
static int interval_bar_sample_bg(int text_y)
{
    static const int xs[] = { 5, 600, 715 };
    int votes[16] = { 0 };
    int best = 0, best_count = 0;

    for (int i = 0; i < (int)COUNT(xs); i++)
    {
        int v = interval_bar_read_pixel(xs[i], text_y);
        if (v >= 0 && v < 16)
            votes[v]++;
    }

    for (int v = 0; v < 16; v++)
    {
        if (votes[v] > best_count)
        {
            best = v;
            best_count = votes[v];
        }
    }

    return best;
}

/* Remove an old label by restoring its box from the clean snapshot.  Never
 * fills it with a solid colour, so this cannot produce the old blinking
 * black box; the snapshot contains the exact background pixels. */
static void interval_bar_erase_text(const char* text)
{
    if (!text || !text[0]) return;

    /* bmp_vram() installs the ML palette when it is dirty; the erase only
     * restores raw background indices, so keep Canon's palette untouched. */
    int saved_hold = bmp_palette_hold;
    bmp_palette_hold = 1;

    int font_h = fontspec_height(FONT_MED);
    int y = 480 - font_h + INTERVAL_BAR_TEXT_DOWN;

    int width = interval_bar_text_advance(text);
    if (width <= 0)
    {
        /* Conservative fallback: term20 glyphs are at most 12 px wide.
         * This covers a failed/fallback font path. */
        width = (int)strlen(text) * 12;
    }

    int before_fg = interval_bar_count_fg(
        text, INTERVAL_BAR_TEXT_X, y, interval_bar_last_fg_raw, 0);

    if (interval_bar_bg_valid && width > 0)
    {
        interval_bar_restore_rect(INTERVAL_BAR_TEXT_X, y,
                                  width + INTERVAL_BAR_BOLD, font_h);

        int residue = interval_bar_check_erased(
            text, INTERVAL_BAR_TEXT_X, y);
        int after_fg = interval_bar_count_fg(
            text, INTERVAL_BAR_TEXT_X, y, interval_bar_last_fg_raw, 0);
        int snap_fg = interval_bar_count_fg(
            text, INTERVAL_BAR_TEXT_X, y, interval_bar_last_fg_raw, 1);

        ML_TRACE(1, "[ML] intbar erase bg=%d width=%d vram=%x real=%x idleptr=%x idleflag=%d fg=%d before=%d after=%d snap=%d text='%s'",
                 interval_bar_bg_valid, width, (unsigned)bmp_vram(),
                 (unsigned)bmp_vram_real(), (unsigned)bmp_vram_idle(),
                 bmp_is_drawing_to_idle(),
                 interval_bar_last_fg_raw, before_fg, after_fg, snap_fg, text);

        if (residue > 0)
        {
            ML_TRACE(1, "[ML] intbar erase residue=%d text='%s'",
                     residue, text);
        }
    }
    else if (interval_bar_bg_valid)
    {
        interval_bar_restore_text(text, INTERVAL_BAR_TEXT_X, y);
    }
    else
    {
        int stored = interval_bar_sample_bg(y + font_h / 2);
        interval_bar_render_text_raw(text, stored, INTERVAL_BAR_TEXT_X, y);
        ML_TRACE(1, "[ML] intbar erase fallback sample=%d before=%d text='%s'",
                 stored, before_fg, text);
    }

    bmp_palette_hold = saved_hold;
}

/* call periodically and from the GUI task after Canon has drawn a frame */
void interval_bar_port_step(const char* msg, int visible, int force, int error)
{
    /* Canon is drawing a menu/playback/LV screen.  It will repaint the strip,
     * so drop the old label and snapshot; the next shooting-screen draw must
     * capture a fresh clean background instead of trusting stale pixels. */
    if (interval_bar_canon_screen())
    {
        if (interval_bar_shown || interval_bar_text[0] ||
            interval_bar_bg_valid || interval_bar_last_fg_raw >= 0)
        {
            ML_TRACE(1, "[ML] intbar reset: Canon screen");
            interval_bar_shown = 0;
            interval_bar_text[0] = 0;
            interval_bar_text_error = 0;
            interval_bar_bg_valid = 0;
            interval_bar_last_fg_raw = -1;
        }
        return;
    }

    if (!visible)
    {
        if (interval_bar_shown && interval_bar_screen_ok())
        {
            interval_bar_erase_text(interval_bar_text);
            interval_bar_text[0] = 0;
            interval_bar_text_error = 0;
            interval_bar_shown = 0;
            interval_bar_bg_valid = 0;
            interval_bar_last_fg_raw = -1;
        }
        return;
    }

    if (!interval_bar_screen_ok())
        return;

    /*
     * Redraw the same transparent text periodically.  Canon can erase the
     * glyph pixels while repainting its widget area; there is no background
     * fill, so this is cheap and does not create a rectangle.
     */
    static uint32_t last_text_draw = 0;
    uint32_t now = get_ms_clock_value();
    int text_changed = !interval_bar_shown || !streq(msg, interval_bar_text) ||
                       error != interval_bar_text_error;
    if (!text_changed && now - last_text_draw < INTERVAL_BAR_REDRAW_MS)
        return;

    /* The strip is clean only while no label is shown.  Capture it before
     * painting the first glyph so a later text change can restore the exact
     * background pixels under the old label. */
    if (!interval_bar_shown)
        interval_bar_capture_bg();

    if (text_changed)
    {
        ML_TRACE(1, "[ML] intbar change shown=%d bg=%d old='%s' new='%s'",
                 interval_bar_shown, interval_bar_bg_valid,
                 interval_bar_text, msg);
        if (interval_bar_shown)
            interval_bar_erase_text(interval_bar_text);
        ML_TRACE(3, "[ML] intbar draw force=%d gui=%d mode=%d text='%s'",
                 force, gui_state, CURRENT_GUI_MODE, msg);
        strcpy(interval_bar_text, msg);
        interval_bar_text_error = error;
    	redraw_after(1);
    }
    last_text_draw = now;

    int font_h = fontspec_height(FONT_MED);
    int x = INTERVAL_BAR_TEXT_X;
    int y = 480 - font_h + INTERVAL_BAR_TEXT_DOWN;

    /* Transparent background: only glyph pixels are written.  Error/warning
     * lines are drawn with the red entry of the palette that is actually on
     * screen; ordinary status text follows the strip background (Canon Screen
     * color).
     *
     * Do not use D2V() for the error line: it maps ML's logical colours through
     * bmp_palette_lut[] (COLOR_RED -> ML palette index 1), and this draw runs
     * under Canon's palette, where index 1 is white on this camera.  Hence the
     * raw renderer with an index looked up in RGB_Palette[]. */
    bmp_palette_hold = 1;
    if (error)
    {
        /* Raw palette index: the strip is drawn under Canon's palette, so
         * D2V(COLOR_RED) would resolve to ML's red index (1), which is white
         * here.  interval_bar_red_index() finds the on-screen red entry. */
        int stored = interval_bar_red_index();
        interval_bar_render_text_raw(msg, stored, x, y);
        interval_bar_last_fg_raw = stored;
    }
    else
    {
        int fg = interval_bar_text_color(y);
        interval_bar_render_text(msg, fg, x, y);
        interval_bar_last_fg_raw = D2V(fg) & 0x0F;
    }
    bmp_palette_hold = 0;

    interval_bar_shown = 1;
}

