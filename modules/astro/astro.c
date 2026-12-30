/* Astrophotography Helper Module - 450D: measures on the LiveView JPEG */
#include <module.h>
#include <dryos.h>
#include <property.h>
#include <bmp.h>
#include <config.h>
#include <menu.h>
#include <mem.h>
#include "zebra.h"
#include "shoot.h"
#include "lens.h"
#include "beep.h"
#include "picojpeg.h"
#include "jpeg_common.h"

#define LV_JPEG_SIZE MEM(0x8304)
#define LV_JPEG_BUF  MEM(0x8308)
#define MAX_JPEG     (320 * 1024)
#define MAX_W        480
#define MAX_H        360

extern int bmp_color_scheme;

static CONFIG_INT("starfocus.enabled", starfocus_enabled, 0);
static CONFIG_INT("starfocus.starlevel", starfocus_starlevel, 15); /* % below peak */
static CONFIG_INT("starfocus.bgrlevel", starfocus_bgrlevel, 30);   /* % of peak over sky */
static CONFIG_INT("polalign.enabled", polal_enabled, 0);
static CONFIG_INT("polalign.hemisphere", polal_hemisphere, 0);
static CONFIG_INT("polalign.tutorial", polal_tutorial, 1);
static CONFIG_INT("color.scheme", color_scheme, 0);
static CONFIG_INT("starfocus.posy", starfocus_posy, 3);            /* y position of astro menu overlay */

static volatile int starfocus_running = 0;
static volatile int polalign_running = 0;
static volatile int module_stop = 0;

typedef struct { int x; int y; int hfd; int maxpixel; } starinfo;
static starinfo start_info, turn_info, end_info;

/* ---------- LiveView JPEG -> 1/4 luma image ---------- */

static uint8_t* jpg = 0;
static uint8_t* luma = 0;
static int luma_w = 0, luma_h = 0;
static int bad_frame_streak = 0;
static const char* frame_error = 0;

/* ---------- flicker-free overlay (PITFALLS 3.20, 17.7) ---------- */
static uint8_t* offscreen = 0;
static volatile int offscreen_ready = 0;
static volatile int draw_running = 0;

static int frame_update(void)
{
    uint32_t size = LV_JPEG_SIZE;
    uint8_t* src = (uint8_t*) LV_JPEG_BUF;
    if (!src || size < 4 || size > MAX_JPEG)
    {
        if (++bad_frame_streak >= 3) frame_error = "no LV JPEG";
        return 0;
    }

    if (!jpg) jpg = fio_malloc(MAX_JPEG);
    if (!luma) luma = fio_malloc(MAX_W * MAX_H);
    if (!jpg || !luma)
    {
        frame_error = "no memory";
        return 0;
    }
    if (CACHEABLE(src) >= CACHEABLE(jpg) && CACHEABLE(src) < CACHEABLE(jpg) + MAX_JPEG)
    {
        if (++bad_frame_streak >= 3) frame_error = "bad frame";
        return 0;
    }

    /* Cacheable copy reduces 130 KB read from 25-140 ms to ~3 ms (PITFALLS 17.7) */
    clean_d_cache();
    uint8_t* csrc = (uint8_t*) CACHEABLE(src);
    uint8_t* dst = (uint8_t*) CACHEABLE(jpg);
    memcpy(dst, csrc, size);

    if (size != LV_JPEG_SIZE || dst[0] != 0xFF || dst[1] != 0xD8)
    {
        if (++bad_frame_streak >= 3) frame_error = "bad frame";
        return 0;
    }

    jpeg_src_t js;
    js.data = dst; js.size = size; js.pos = 0;
    pjpeg_image_info_t info;
    if (pjpeg_decode_init(&info, jpeg_common_need_bytes, &js, 2))
    {
        if (++bad_frame_streak >= 3) frame_error = "bad frame";
        return 0;
    }

    int mw = info.m_MCUWidth / 4, mh = info.m_MCUHeight / 4;
    int w = info.m_MCUSPerRow * mw, h = info.m_MCUSPerCol * mh;
    if (mw <= 0 || mh <= 0 || w <= 0 || h <= 0 || w > MAX_W || h > MAX_H || !info.m_pMCUBufR)
    {
        if (++bad_frame_streak >= 3) frame_error = "bad frame";
        return 0;
    }

    luma_w = 0; /* invalid while decoding */
    for (int my = 0; my < info.m_MCUSPerCol; my++)
    {
        for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
        {
            if (pjpeg_decode_mcu())
            {
                if (++bad_frame_streak >= 3) frame_error = "bad frame";
                return 0;
            }
            for (int y = 0; y < mh; y++)
                memcpy(&luma[(my * mh + y) * w + mx * mw], info.m_pMCUBufR + y * mw, mw);
        }
        msleep(1);
        if (module_stop) return 0;
    }
    luma_w = w; luma_h = h;
    bad_frame_streak = 0;
    frame_error = 0;
    return 1;
}

static uint32_t isqrt32(uint32_t n)
{
    uint32_t r = 0, bit = 1u << 30;
    while (bit > n) bit >>= 2;
    while (bit)
    {
        if (n >= r + bit) { n -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

/* Measure the star in a square window given in BMP (screen) coordinates.
 * Results are in BMP coordinates too; hfd is in screen pixels x100. */
static int get_hfd_for_da(int px, int py, int pr, starinfo * info)
{
    info->hfd = 0; info->maxpixel = 0; info->x = px; info->y = py;
    if (!luma_w || os.x_ex <= 0 || os.y_ex <= 0) return 0;

    int cx = (px - os.x0) * luma_w / os.x_ex;
    int cy = (py - os.y0) * luma_h / os.y_ex;
    int r = MAX(pr * luma_w / os.x_ex, 3);
    int x1 = MAX(cx - r, 0), x2 = MIN(cx + r, luma_w - 1);
    int y1 = MAX(cy - r, 0), y2 = MIN(cy + r, luma_h - 1);
    if (x1 >= x2 || y1 >= y2) return 0;

    int peak = 0, n = 0;
    unsigned total = 0;
    for (int y = y1; y <= y2; y++)
        for (int x = x1; x <= x2; x++)
        {
            int v = luma[y * luma_w + x];
            peak = MAX(peak, v);
            total += v; n++;
        }
    int sky = total / n;
    info->maxpixel = peak;
    if (peak - sky < 30) return 0; /* no star here */

    int core = peak - (peak - sky) * starfocus_starlevel / 100;
    int sx = 0, sy = 0, cnt = 0;
    for (int y = y1; y <= y2; y++)
        for (int x = x1; x <= x2; x++)
            if (luma[y * luma_w + x] >= core) { sx += x; sy += y; cnt++; }
    if (!cnt) return 0;

    /* fixed point: luma coordinates x16 (no float or division in pixel loops) */
    int gx = sx * 16 / cnt, gy = sy * 16 / cnt;

    int floor_level = sky + (peak - sky) * starfocus_bgrlevel / 100;
    uint32_t sum = 0, sumd = 0;
    for (int y = y1; y <= y2; y++)
        for (int x = x1; x <= x2; x++)
        {
            int v = luma[y * luma_w + x];
            if (v <= floor_level) continue;
            int dx = x * 16 - gx, dy = y * 16 - gy;
            sum += v - sky;
            sumd += (v - sky) * isqrt32(dx * dx + dy * dy);
        }
    if (!sum) return 0;

    info->hfd = (uint64_t) sumd * 200 * os.x_ex / ((uint64_t) sum * 16 * luma_w);
    info->x = os.x0 + gx * os.x_ex / (16 * luma_w);
    info->y = os.y0 + gy * os.y_ex / (16 * luma_h);
    return 1;
}

static int is_starinfo_similar(starinfo * a, starinfo * b, int thres)
{
    return ABS(a->hfd - b->hfd) < thres * 10 && ABS(a->maxpixel - b->maxpixel) < thres * 2;
}

/* ---------- Star focus ---------- */

static starinfo focus_star;
static int focus_valid = 0;
static int focus_x = 360, focus_y = 240;

static void starfocus_draw(void)
{
    if (gui_menu_shown() || !lv) return;
    draw_circle(focus_x, focus_y, 10, COLOR_WHITE);
    draw_circle(focus_x, focus_y, 40, COLOR_WHITE);
    draw_line(focus_x - 3, focus_y, focus_x + 3, focus_y, COLOR_WHITE);
    draw_line(focus_x, focus_y - 3, focus_x, focus_y + 3, COLOR_WHITE);

    int hfd = focus_valid ? focus_star.hfd : 0;
    int hfd_bar = COERCE(hfd * 280 / 4000, 1, 280);
    int br_bar = COERCE(focus_star.maxpixel * 280 / 255, 1, 280);
    int fnt = FONT(FONT_MED, COLOR_WHITE, COLOR_EMPTY);

    int y = starfocus_posy;
    if (frame_error)
        bmp_printf(fnt, 20, y, "HFD: %s", frame_error);
    else if (focus_valid)
        bmp_printf(fnt, 20, y, "HFD: %d.%02d px", hfd / 100, hfd % 100);
    else
        bmp_printf(fnt, 20, y, "HFD: no star");
    bmp_draw_rect(COLOR_WHITE, 20, y + 22, 284, 14);
    bmp_fill(COLOR_WHITE, 22, y + 24, hfd_bar, 10);

    bmp_printf(fnt, 20, y + 38, "Max: %d", focus_star.maxpixel);
    bmp_draw_rect(COLOR_WHITE, 20, y + 60, 284, 14);
    bmp_fill(COLOR_WHITE, 22, y + 62, br_bar, 10);
}

static int overlay_allowed(void)
{
    return lv && DISPLAY_IS_ON && !gui_menu_shown() && !PLAY_MODE && !QR_MODE
        && get_global_draw() && lv_dispsize == 1;
}

/* Render into private offscreen buffer by temporarily redirecting bmp_vram_idle */
static void overlay_render(void (*draw)(void))
{
    if (!offscreen || !overlay_allowed()) return;
    BMP_LOCK(
        /* Use idle buffer to render, then immediately copy to private offscreen
         * and restore idle buffer to clean state so Canon's OSD is never polluted */
        uint8_t* idle = BMP_VRAM_START(bmp_vram_idle());
        bmp_draw_to_idle(1);
        memset(idle, 0, BMP_VRAM_SIZE);
        draw();
        memcpy(offscreen, idle, BMP_VRAM_SIZE);
        memset(idle, 0, BMP_VRAM_SIZE);
        bmp_draw_to_idle(0);
        offscreen_ready = 1;
    )
}

/* Copy full 86 KB offscreen cache every 10 ms (PITFALLS 3.20 / 3A.2) */
static void astro_draw_task()
{
    while ((starfocus_enabled || polal_enabled) && !module_stop)
    {
        if (!overlay_allowed())
        {
            offscreen_ready = 0;
            msleep(100);
            continue;
        }
        BMP_LOCK(
            if (offscreen_ready && overlay_allowed() && !bmp_is_drawing_to_idle())
            {
                uint8_t* real = BMP_VRAM_START(bmp_vram_real());
                if (real)
                {
                    memcpy(real, offscreen, BMP_VRAM_SIZE);
                    set_ml_palette();
                }
            }
        )
        msleep(10);
    }
    offscreen_ready = 0;
    draw_running = 0;
}

static void starfocus_task()
{
    msleep(1000);
    while (starfocus_enabled && !module_stop)
    {
        if (!overlay_allowed())
        {
            msleep(300);
            continue;
        }
        int ax = 360, ay = 240;
        get_afframe_pos(720, 480, &ax, &ay);
        focus_x = COERCE(N2BM_X(ax), os.x0 + 50, os.x_max - 50);
        focus_y = COERCE(N2BM_Y(ay), os.y0 + 50, os.y_max - 50);

        overlay_render(starfocus_draw);
        if (frame_update())
            focus_valid = get_hfd_for_da(focus_x, focus_y, 40, &focus_star);
        overlay_render(starfocus_draw);
        msleep(100);
    }
    clrscr();
    starfocus_running = 0;
}

static int polal_dirty = 0;

#define PA_STEP_CAMERA_ALIGN_INFO 0
#define PA_STEP_CAMERA_ALIGN 1
#define PA_STEP_ALIGN_AZ_INFO 2
#define PA_STEP_ALIGN_AZ 3
#define PA_STEP_ALIGN_AL_INFO 4
#define PA_STEP_ALIGN_AL 5

#define PA_MAX_STEPS 5

static int polal_curr_step = 0;

#define PA_D_WAIT_START 0
#define PA_D_WAIT_TURN 1
#define PA_D_WAIT_END 2
#define PA_D_SHOW_RESULT 3

#define PA_D_MAX_STEPS 3

int barsize = 30;
static int current_da_step = 0;
static int n_times_less_then_bgr = 0;

void reset_drift()
{
    current_da_step = 0;
}

void compute_drift()
{
    int dcr = 10; /* detection circle radius */
    int fnt_title = FONT(FONT_LARGE, COLOR_WHITE, COLOR_EMPTY);
    int fnt = FONT(FONT_MED, COLOR_WHITE, COLOR_EMPTY);

    switch (current_da_step)
    {
    case PA_D_WAIT_START:
        reset_drift();

        bmp_printf(
                   fnt | FONT_ALIGN_CENTER,
                   720 / 2, font_large.height + 8 + barsize,
                   "Slew your mount until the star gets inside the circle."
                   );

        draw_line(720, 480 / 2, 680, 480 / 2, COLOR_WHITE);
        draw_circle(680 - dcr, 480 / 2, dcr, COLOR_WHITE);
        draw_line(0, 480 / 2, 680 - dcr * 2, 480 / 2, COLOR_WHITE);

        if (!get_hfd_for_da(680 - 10, 480 / 2, 20, &start_info)) break;

        /* TODO: sample averaging */
        if (start_info.hfd > 0)
        {
            n_times_less_then_bgr++;
            if (n_times_less_then_bgr > 2)
            {
                get_hfd_for_da(680 - 10, 480 / 2, 20, &start_info);
                n_times_less_then_bgr = 0;
                polal_dirty = 1;
                current_da_step++;
                beep_custom(50, 500, 0);
            }
        }
        else n_times_less_then_bgr = 0;
        break;

    case PA_D_WAIT_TURN:
        bmp_printf(
                   fnt | FONT_ALIGN_CENTER,
                   720 / 2, font_large.height + 8 + barsize,
                   "Slew your mount with your GoTo controller so that the star is\n"
                   "inside the circle on the left."
                   );

        draw_line(720, 480 / 2, 680, 480 / 2, COLOR_WHITE);
        draw_circle(680 - dcr, 480 / 2, dcr, COLOR_GREEN2);

        draw_line(50 + dcr, 480 / 2, 680 - dcr * 2, 480 / 2, COLOR_WHITE);
        draw_circle(60 - dcr, 480 / 2, dcr, COLOR_WHITE);
        draw_line(0, 480 / 2, 40, 480 / 2, COLOR_WHITE);

        if (!get_hfd_for_da(60 - 10, 480 / 2, 20, &turn_info)) break;

        if (is_starinfo_similar(&start_info, &turn_info, 30))
        {
            n_times_less_then_bgr++;
            if (n_times_less_then_bgr > 1)
            {
                get_hfd_for_da(60 - 10, 480 / 2, 20, &turn_info);
                polal_dirty = 1;
                current_da_step++;
                beep_custom(50, 500, 1);
                beep_custom(50, 500, 0);
            }
        }
        else n_times_less_then_bgr = 0;
        break;

    case PA_D_WAIT_END:
        for (int i = 10; i < 460; i += 20)
        {
            end_info.hfd = 0;
            end_info.maxpixel = 0;
            if (!get_hfd_for_da(680 - 10, i, 14, &end_info)) continue;
            if (is_starinfo_similar(&start_info, &end_info, 30))
            {
                n_times_less_then_bgr++;
                if (n_times_less_then_bgr > 1)
                {
                    get_hfd_for_da(680 - 10, i, 14, &end_info);
                    polal_dirty = 1;
                    current_da_step++;
                    beep_custom(50, 500, 1);
                    beep_custom(50, 500, 1);
                    msleep(100);
                    beep_custom(50, 500, 0);
                    n_times_less_then_bgr = 0;
                    break;
                }
            }
        }

        bmp_printf(
                   fnt | FONT_ALIGN_CENTER,
                   720 / 2, font_large.height + 8 + barsize,
                   "Now slew backward until the star touches the \n"
                   "dotted vertical line, then stop."
                   );

        fill_circle(start_info.x, start_info.y, 4, COLOR_WHITE);
        fill_circle(turn_info.x, turn_info.y, 4, COLOR_WHITE);
        draw_line(start_info.x, start_info.y, turn_info.x, turn_info.y, COLOR_WHITE);

        for (int y = 0; y < 480; y += 10)
            draw_line(680 - dcr, y, 680 - dcr, y + 5, COLOR_WHITE);
        break;

    case PA_D_SHOW_RESULT:
        fill_circle(start_info.x, start_info.y, 4, COLOR_WHITE);
        fill_circle(turn_info.x, turn_info.y, 4, COLOR_WHITE);
        fill_circle(end_info.x, end_info.y, 4, COLOR_WHITE);
        draw_line(start_info.x, start_info.y, turn_info.x, turn_info.y, COLOR_WHITE);
        draw_line(turn_info.x, turn_info.y, end_info.x, end_info.y, COLOR_WHITE);

        int diff = start_info.y - end_info.y;
        int abs_diff = ABS(start_info.y - end_info.y);

        if (polal_curr_step == PA_STEP_ALIGN_AZ)
        {
            if (abs_diff > 5)
            {
                if (polal_hemisphere < 1)
                {
                    bmp_printf(
                               fnt | FONT_ALIGN_CENTER,
                               720 / 2, 120 - font_med.height * 2,
                               "Difference: %d\nThe telescope is pointing too far %s.\nMake a correction to the azimuth control\nby moving the telescope %s.",
                               abs_diff, diff > 0 ? "West" : "East", diff > 0 ? "East" : "West"
                               );
                }
                else
                {
                    bmp_printf(
                               fnt | FONT_ALIGN_CENTER,
                               720 / 2, 120 - font_med.height * 2,
                               "Difference: %d\nTelescope is pointing too far %s.\nMake a correction to the azimuth control\nby moving the telescope %s.",
                               abs_diff, diff > 0 ? "East" : "West", diff > 0 ? "West" : "East"
                               );
                }
            }
            else
            {
                if (polal_hemisphere < 1)
                {
                    bmp_printf(
                               fnt | FONT_ALIGN_CENTER,
                               720 / 2, 120 - font_med.height * 2,
                               "Difference: %d\nSeems OK!\nBut you can make just a little correction to the azimuth\nby moving the telescope %s.",
                               abs_diff, diff > 0 ? "East" : "West"
                               );
                }
                else
                {
                    bmp_printf(
                               fnt | FONT_ALIGN_CENTER,
                               720 / 2, 120 - font_med.height * 2,
                               "Difference: %d\nSeems OK!\nBut you can make just a little correction to the azimuth\nby moving the telescope %s.",
                               abs_diff, diff > 0 ? "West" : "East"
                               );
                }
            }

            bmp_printf(
                       fnt_title | FONT_ALIGN_CENTER,
                       720 / 2, 480 - font_med.height * 3 - barsize,
                       "Press SET to align Altitude!"
                       );
        }
        else if (polal_curr_step == PA_STEP_ALIGN_AL)
        {
            if (abs_diff > 5)
            {
                if (polal_hemisphere < 1)
                {
                    bmp_printf(
                               fnt | FONT_ALIGN_CENTER,
                               720 / 2, 120 - font_med.height * 2,
                               "Difference: %d\nThe telescope is pointing too %s.\n%s the altitude a bit, then try again!",
                               abs_diff, diff > 0 ? "high" : "low", diff > 0 ? "Lower" : "Raise"
                               );
                }
                else
                {
                    bmp_printf(
                               fnt | FONT_ALIGN_CENTER,
                               720 / 2, 120 - font_med.height * 2,
                               "Difference: %d\nThe telescope is pointing too %s.\n%s the altitude a bit, then try again!",
                               abs_diff, diff > 0 ? "low" : "high", diff > 0 ? "Raise" : "Lower"
                               );
                }
            }
            else
            {
                if (polal_hemisphere < 1)
                {
                    bmp_printf(
                               fnt | FONT_ALIGN_CENTER,
                               720 / 2, 120 - font_med.height * 2,
                               "Difference: %d\nSeems OK!\nBut you can still %s the altitude a little bit if you want.",
                               abs_diff, diff > 0 ? "raise" : "lower"
                               );
                }
                else
                {
                    bmp_printf(
                               fnt | FONT_ALIGN_CENTER,
                               720 / 2, 120 - font_med.height * 2,
                               "Difference: %d\nSeems OK!\nBut you can still %s the altitude a little bit if you want.",
                               abs_diff, diff > 0 ? "lower" : "raise"
                               );
                }
            }

            bmp_printf(
                       fnt | FONT_ALIGN_CENTER,
                       720 / 2, 480 - font_med.height * 4 - barsize,
                       "Press Right to recheck azimuth again!"
                       );

            bmp_printf(
                       fnt | FONT_ALIGN_CENTER,
                       720 / 2, 480 - font_med.height * 3 - barsize,
                       "Press SET to Quit!"
                       );
        }
        break;
    }
}

void draw_cam_align_info(void)
{
    int fnt_title = FONT(FONT_LARGE, COLOR_WHITE, COLOR_EMPTY);

    bmp_printf(
               fnt_title | FONT_ALIGN_CENTER,
               720 / 2, 5 + barsize,
               "Camera Alignment"
               );

    bmp_printf(
               fnt_title | FONT_ALIGN_CENTER,
               720 / 2, 480 / 2 - font_med.height * 2,
               "First align your camera, so that the stars\nmove horizontally across the\ncamera's sensor.\n\nPress SET to start!"
               );
}

void draw_cam_align()
{
    int fnt_title = FONT(FONT_LARGE, COLOR_WHITE, COLOR_EMPTY);
    int fnt = FONT(FONT_MED, COLOR_WHITE, COLOR_EMPTY);

    bmp_printf(
               fnt_title | FONT_ALIGN_CENTER,
               720 / 2, 5 + barsize,
               "Aligning camera"
               );

    bmp_printf(
               fnt | FONT_ALIGN_CENTER,
               720 / 2, font_large.height + 8 + barsize,
               "Rotate your camera, until the stars move horizontally across\nthe camera's sensor."
               );

    draw_line(0, 480 / 2, 720, 480 / 2, COLOR_WHITE);

    bmp_printf(
               fnt_title | FONT_ALIGN_CENTER,
               720 / 2, 480 - font_med.height * 3 - barsize,
               "Press SET if you are done!"
               );
}

void draw_pol_align_az_info()
{
    int fnt_title = FONT(FONT_LARGE, COLOR_WHITE, COLOR_EMPTY);
    int fnt = FONT(FONT_MED, COLOR_WHITE, COLOR_EMPTY);

    bmp_printf(
               fnt_title | FONT_ALIGN_CENTER,
               720 / 2, 5 + barsize,
               "Azimuth Polar Alignment"
               );

    bmp_printf(
               fnt_title,
               20, font_large.height + 8,
               "Now:"
               );

    bmp_printf(
               fnt,
               20, font_med.height * 2 + 24,
               "1: Point your telescope at a fairly bright star, near the meridian\n"
               "   and towards to %s.",
               polal_hemisphere > 0 ? "North" : "South"
               );
    bmp_printf(
               fnt,
               20, font_med.height * 4 + 27,
               "2: Now slew your mount until the star goes inside the circle\n"
               "   on the left side of the screen (%s side of your FOV)",
               polal_hemisphere > 0 ? "West" : "East"
               );
    bmp_printf(
               fnt,
               20, font_med.height * 6 + 27,
               "   If the circle turns to green, you're ready to slew your\n"
               "   scope towards %s with your GoTo controller.",
               polal_hemisphere > 0 ? "East" : "West"
               );
    bmp_printf(
               fnt,
               20, font_med.height * 8 + 27,
               "   Set your mount's slewing speed to be just likely faster than\n"
               "   it's natural tracking speed (2x,4x,8x...)."
               );
    bmp_printf(
               fnt,
               20, font_med.height * 10 + 27,
               "3: Now slew your mount until the star goes into the circle\n"
               "   on the left side of the screen (%s side of your FOV).",
               polal_hemisphere > 0 ? "East" : "West"
               );
    bmp_printf(
               fnt,
               20, font_med.height * 12 + 27,
               "   When the circle on the left side turns to green, slew your\n"
               "   scope backward towards %s with your GoTo controller until",
               polal_hemisphere > 0 ? "West" : "East"
               );
    bmp_printf(
               fnt,
               20, font_med.height * 14 + 27,
               "   the star goes through the dotted vertical line."
               );

    bmp_printf(
               fnt_title | FONT_ALIGN_CENTER,
               720 / 2, 480 - font_med.height * 2 - barsize,
               "Press SET to start!"
               );
}

void draw_pol_align_az()
{
    int fnt_title = FONT(FONT_LARGE, COLOR_WHITE, COLOR_EMPTY);
    int fnt = FONT(FONT_MED, COLOR_WHITE, COLOR_EMPTY);

    bmp_printf(
               fnt_title | FONT_ALIGN_CENTER,
               720 / 2, 5 + barsize,
               "Azimuth Polar Alignment"
               );

    compute_drift();

    bmp_printf(
               fnt,
               10, 480 - font_med.height - 5 - barsize,
               "Hemisphere: %s",
               polal_hemisphere > 0 ? "Southern" : "Northern"
               );

    bmp_printf(
               fnt | FONT_ALIGN_RIGHT,
               720 - 10, 480 - font_med.height - 5 - barsize,
               "Press Right to realign Azimuth"
               );
}

void draw_pol_align_al_info()
{
    int fnt_title = FONT(FONT_LARGE, COLOR_WHITE, COLOR_EMPTY);
    int fnt = FONT(FONT_MED, COLOR_WHITE, COLOR_EMPTY);

    bmp_printf(
               fnt_title | FONT_ALIGN_CENTER,
               720 / 2, 5 + barsize,
               "Altitude Polar Alignment"
               );

    bmp_printf(
               fnt_title,
               20, font_large.height + 8,
               "Now"
               );

    bmp_printf(
               fnt,
               20, font_med.height * 2 + 24,
               "1: Point your telescope at a fairly bright star, near the western\n"
               "   or eastern horizon, and do the same test again,"
               );
    bmp_printf(
               fnt,
               20, font_med.height * 4 + 24,
               "   but this time adjust your mount's altitude adjustment T-bolts."
               );
    bmp_printf(
               fnt,
               20, font_med.height * 5 + 27,
               "2: So slew your mount until the star is inside the circle\n"
               "   on the right side of the screen."
               );
    bmp_printf(
               fnt,
               20, font_med.height * 7 + 27,
               "   If the circle turns to green, you're ready to slew your\n"
               "   scope with your GoTo controller."
               );
    bmp_printf(
               fnt,
               20, font_med.height * 9 + 27,
               "   Set your mount's slewing speed to be just likely faster than\n"
               "   it's natural tracking speed (2x,4x,8x...)."
               );
    bmp_printf(
               fnt,
               20, font_med.height * 11 + 27,
               "3: Now slew your mount until the star goes into the circle\n"
               "   on the left side of the screen."
               );
    bmp_printf(
               fnt,
               20, font_med.height * 13 + 27,
               "   When the circle on the left side turns to green, slew your\n"
               "   scope to the opposite direction with your"
               );
    bmp_printf(
               fnt,
               20, font_med.height * 15 + 27,
               "   GoTo controller, until the star touches or goes through the\n"
               "   dotted vertical line."
               );

    bmp_printf(
               fnt_title | FONT_ALIGN_CENTER,
               720 / 2, 480 - font_med.height * 2 - barsize + 10,
               "Press SET to start!"
               );
}

void draw_pol_align_al()
{
    int fnt_title = FONT(FONT_LARGE, COLOR_WHITE, COLOR_EMPTY);
    int fnt = FONT(FONT_MED, COLOR_WHITE, COLOR_EMPTY);

    bmp_printf(
               fnt_title | FONT_ALIGN_CENTER,
               720 / 2, 5 + barsize,
               "Altitude Polar Alignment"
               );

    compute_drift();

    bmp_printf(
               fnt,
               10, 480 - font_med.height - 5 - barsize,
               "Hemisphere: %s",
               polal_hemisphere > 0 ? "Southern" : "Northern"
               );

    bmp_printf(
               fnt | FONT_ALIGN_RIGHT,
               720 - 10, 480 - font_med.height - 5 - barsize,
               "Press Right to realign Altitude"
               );
}

static void polalign_draw(void)
{
    switch (polal_curr_step)
    {
    case PA_STEP_CAMERA_ALIGN_INFO:
        if (!polal_tutorial)
        {
            polal_curr_step++;
            break;
        }
        draw_cam_align_info();
        break;
    case PA_STEP_CAMERA_ALIGN:
        draw_cam_align();
        break;
    case PA_STEP_ALIGN_AZ_INFO:
        if (!polal_tutorial)
        {
            polal_curr_step++;
            break;
        }
        draw_pol_align_az_info();
        break;
    case PA_STEP_ALIGN_AZ:
        draw_pol_align_az();
        break;
    case PA_STEP_ALIGN_AL_INFO:
        if (!polal_tutorial)
        {
            polal_curr_step++;
            break;
        }
        draw_pol_align_al_info();
        break;
    case PA_STEP_ALIGN_AL:
        draw_pol_align_al();
        break;
    }
}

static void polalign_task()
{
    msleep(1000);
    while (polal_enabled && !module_stop)
    {
        if (!overlay_allowed())
        {
            msleep(300);
            continue;
        }
        if ((polal_curr_step == PA_STEP_ALIGN_AZ || polal_curr_step == PA_STEP_ALIGN_AL)
            && !frame_update())
        {
            msleep(200);
            continue;
        }
        if (polal_dirty)
        {
            offscreen_ready = 0;
            polal_dirty = 0;
        }
        overlay_render(polalign_draw);
        msleep(100);
    }
    clrscr();
    polalign_running = 0;
}

static unsigned int astro_keypress_cbr(unsigned int ctx)
{
    if (!lv) return 1;
    if (gui_menu_shown()) return 1;
    if (!get_global_draw()) return 1;
    if (polal_enabled)
    {
        if (ctx == MODULE_KEY_PRESS_RIGHT)
        {
            polal_curr_step = PA_STEP_ALIGN_AZ_INFO;
            polal_dirty = 1;
            current_da_step = 0;
            return 0;
        }

        if (ctx == MODULE_KEY_PRESS_LEFT && (polal_curr_step == PA_STEP_ALIGN_AZ || polal_curr_step == PA_STEP_ALIGN_AL))
        {
            polal_dirty = 1;
            current_da_step = 0;
            return 0;
        }

        if (ctx == MODULE_KEY_PRESS_SET)
        {
            if (polal_curr_step != PA_STEP_ALIGN_AZ && polal_curr_step != PA_STEP_ALIGN_AL)
            {
                polal_curr_step++;
                if (polal_curr_step > PA_MAX_STEPS)
                    polal_curr_step = 0;
                polal_dirty = 1;
                return 0;
            }
            else if (current_da_step != PA_D_SHOW_RESULT)
            {
                if (current_da_step < PA_D_SHOW_RESULT)
                {
                    current_da_step++;
                    polal_dirty = 1;
                    return 0;
                }
                return 1;
            }
            else if (current_da_step == PA_D_SHOW_RESULT)
            {
                reset_drift();
                polal_curr_step++;
                if (polal_curr_step > PA_MAX_STEPS)
                    polal_curr_step = 0;
                polal_dirty = 1;
                return 0;
            }
            return 1;
        }
    }
    return 1;
}

/* called once every second */
static unsigned int astro_step()
{
    if ((starfocus_enabled || polal_enabled) && !draw_running)
    {
        if (!offscreen) offscreen = malloc(BMP_VRAM_SIZE);
        if (offscreen)
        {
            draw_running = 1;
            task_create("astro_draw_task", 0x1b, 0x2000, astro_draw_task, (void*) 0);
        }
    }
    if (starfocus_enabled && !starfocus_running)
    {
        starfocus_running = 1;
        task_create("starfocus_task", 0x1c, 0x4000, starfocus_task, (void*) 0);
    }
    else if (polal_enabled && !starfocus_enabled && !polalign_running)
    {
        polalign_running = 1;
        task_create("polalign_task", 0x1c, 0x4000, polalign_task, (void*) 0);
    }
    return CBR_RET_CONTINUE;
}

static void starfocus_toggle(void* priv, int delta)
{
    starfocus_enabled = !starfocus_enabled;
    if (starfocus_enabled) polal_enabled = 0;
}

static void polalign_toggle(void* priv, int delta)
{
    polal_enabled = !polal_enabled;
    if (polal_enabled) { starfocus_enabled = 0; polal_curr_step = 0; current_da_step = 0; }
}

static void starlevel_adjust(void* priv, int delta)
{
    starfocus_starlevel = COERCE(starfocus_starlevel + delta, 1, 50);
}

static void bgrlevel_adjust(void* priv, int delta)
{
    starfocus_bgrlevel = COERCE(starfocus_bgrlevel + delta * 5, 5, 70);
}

static void posy_adjust(void* priv, int delta)
{
    starfocus_posy = COERCE(starfocus_posy + delta * 5, 0, 400);
}

static MENU_UPDATE_FUNC(colorscheme_update)
{
    color_scheme > 0 ? (bmp_color_scheme = 0) : (bmp_color_scheme = 4);
}

static struct menu_entry astro_menu[] = {
    {
        .name = "Star Focus",
        .priv = &starfocus_enabled,
        .select = starfocus_toggle,
        .max = 1,
        .depends_on = DEP_LIVEVIEW | DEP_GLOBAL_DRAW,
        .help = "Star focus using Half Flux Diameter (slow: a few s/frame)",
        .children = (struct menu_entry[])
        {
            {
                .name = "Star threshold",
                .priv = &starfocus_starlevel,
                .select = starlevel_adjust,
                .min = 1,
                .max = 50,
                .icon_type = IT_PERCENT_LOG,
                .unit = UNIT_PERCENT,
                .help = "How many pixels are considered as bright pixels (%).",
                .help2 = "The bright pixels constitute the stars.",
            },
            {
                .name = "Background level",
                .priv = &starfocus_bgrlevel,
                .select = bgrlevel_adjust,
                .min = 5,
                .max = 70,
                .icon_type = IT_PERCENT_LOG,
                .unit = UNIT_PERCENT,
                .help = "How many pixels are considered as background pixels (%).",
                .help2 = "Background pixels are usually sky and noise pixels.",
            },
            {
                .name = "Y position",
                .priv = &starfocus_posy,
                .select = posy_adjust,
                .min = 0,
                .max = 400,
                .unit = UNIT_DEC,
                .help = "Vertical position of the Star Focus overlay (px).",
            },
            MENU_EOL,
        },
    },
    {
        .name = "Polar Alignment",
        .priv = &polal_enabled,
        .max = 1,
        .depends_on = DEP_LIVEVIEW | DEP_GLOBAL_DRAW,
        .select = polalign_toggle,
        .help = "Polar alignment of your EQ mount",
        .children = (struct menu_entry[])
        {
            {
                .name = "Hemisphere",
                .priv = &polal_hemisphere,
                .max = 1,
                .choices = (const char *[])
                {"Northern", "Southern"},
                .icon_type = IT_DICE,
                .help = "Which hemisphere are you on?",
            },
            {
                .name = "Tutorials",
                .priv = &polal_tutorial,
                .max = 1,
                .choices = (const char *[])
                {"OFF", "ON"},
                .icon_type = IT_DICE,
                .help = "Some kind of user's manual",
            },
            MENU_EOL
        }
    },
    {
        .name = "Color scheme",
        .priv = &color_scheme,
        .update = colorscheme_update,
        .max = 1,
        .depends_on = DEP_LIVEVIEW | DEP_GLOBAL_DRAW,
        .help = "You can change color scheme here too!",
        .choices = CHOICES("Dark Red", "Default"),
        .icon_type = IT_DICE,
    }
};

static unsigned int astro_init()
{
    menu_add("Focus", astro_menu, COUNT(astro_menu));
    return 0;
}

static unsigned int astro_deinit()
{
    module_stop = 1;
    for (int i = 0; i < 100 && (starfocus_running || polalign_running || draw_running); i++) msleep(100);
    if (!starfocus_running && !polalign_running && !draw_running)
    {
        if (offscreen) free(offscreen);
        if (jpg) fio_free(jpg);
        if (luma) fio_free(luma);
        offscreen = 0; jpg = 0; luma = 0;
    }
    return 0;
}

MODULE_INFO_START()
MODULE_INIT(astro_init)
MODULE_DEINIT(astro_deinit)
MODULE_INFO_END()

MODULE_CBRS_START()
MODULE_CBR(CBR_SECONDS_CLOCK, astro_step, 0)
MODULE_CBR(CBR_KEYPRESS, astro_keypress_cbr, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
MODULE_CONFIG(starfocus_enabled)
MODULE_CONFIG(starfocus_starlevel)
MODULE_CONFIG(starfocus_bgrlevel)
MODULE_CONFIG(polal_enabled)
MODULE_CONFIG(polal_hemisphere)
MODULE_CONFIG(polal_tutorial)
MODULE_CONFIG(color_scheme)
MODULE_CONFIG(starfocus_posy)
MODULE_CONFIGS_END()
