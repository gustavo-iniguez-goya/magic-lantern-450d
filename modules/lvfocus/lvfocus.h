/**
 * lvfocus - LiveView focus peaking from the LV JPEG stream.
 *
 * The 450D's YUV LV buffers and the BMP overlay are not usable as image
 * sources (see PITFALLS 3.18).  The LiveView JPEG buffer exposed by
 * MEM(0x8304)/MEM(0x8308) is the only live image on this port, so this
 * module copies that JPEG, decodes a reduced luma plane with picojpeg and
 * paints sparse edge blocks into the 4-bit BMP overlay.
 */

#ifndef _lvfocus_h_
#define _lvfocus_h_

#include <dryos.h>
#include <debug.h>
#include <bmp.h>
#include <beep.h>
#include <menu.h>
#include <config.h>
#include <module.h>
#include <shoot.h>
#include <propvalues.h>
#include <gui-common.h>
#include <zebra.h>
#include <vram.h>
#include <lens.h>
#include <string.h>

#define LVFOCUS_MAX_JPEG        (320 * 1024)
#define LVFOCUS_MAX_LUMA_W      224
#define LVFOCUS_MAX_LUMA_H      144
#define LVFOCUS_MASK_BYTES      ((LVFOCUS_MAX_LUMA_W * LVFOCUS_MAX_LUMA_H + 7) / 8)
#define LVFOCUS_MAX_DIRTY       3000
#define LVFOCUS_MAX_OVERLAY     2048

/* Focus-score tuning.  The decaying maximum must not collapse to 1, else a
 * flat scene reports 100% quality.  The green zone also needs a minimum
 * absolute score, so an almost featureless frame cannot look "in focus". */
#define LVFOCUS_FOCUS_FLOOR     12
#define LVFOCUS_FOCUS_MIN_GREEN 8

#define LVFOCUS_JPEG_SIZE_ADDR  0x8304
#define LVFOCUS_JPEG_BUF_ADDR   0x8308

#define LVFOCUS_MODE_PICO18     0
#define LVFOCUS_MODE_PICO14     1

extern int lvfocus_enabled;
extern int lvfocus_thr;
extern int lvfocus_sharp;
extern int lvfocus_color;
extern int lvfocus_rate;
extern int lvfocus_mode;
extern int lvfocus_roi;
extern int lvfocus_show_status;
extern int lvfocus_beep;
extern int lvfocus_last_thr;
extern int lvfocus_focus_quality;
extern int lvfocus_focus_score;
extern char lvfocus_status[64];

/* lvfocus_draw.c */
void lvfocus_map_publish(const uint8_t* mask, int w, int h, int edges, int thr);
void lvfocus_draw_map(void);
void lvfocus_map_restore(void);
void lvfocus_overlay_restore(void);
void lvfocus_overlay_rect(uint8_t color4, int x0, int y0, int x1, int y1);
void lvfocus_overlay_fill(uint8_t color4, int x0, int y0, int x1, int y1);

/* lvfocus_menu.c */
void lvfocus_menu_init(void);

#endif
