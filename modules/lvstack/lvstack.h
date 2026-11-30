/**
 * lvstack - LiveView running-average "live stacking" prototype for the 450D.
 *
 * Polls the LiveView JPEG buffer (MEM(0x8304)/MEM(0x8308)), decodes it directly
 * with picojpeg, and keeps a 4x4-binned running average.  The result is drawn
 * into the 4-bit BMP overlay, so the live view becomes a slowly-improving
 * "long exposure" while framing faint nebulae and star fields.
 *
 * Prototype A: no alignment, no colour, no file output.  Tripod use.
 */

#ifndef _lvstack_h_
#define _lvstack_h_

#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <propvalues.h>
#include <gui-common.h>
#include <zebra.h>
#include <string.h>
#include <stdarg.h>

#define LVSTACK_JPEG_MAX      (320 * 1024)
#define LVSTACK_JPEG_BUF      (320 * 1024)
#define LVSTACK_MAX_W         1024
#define LVSTACK_MAX_H         768

/* The overlay is 720x480 but the VxWorks 4-bit bitmap is stored as 360x240
 * bytes (two horizontal pixels per byte, two vertical lines per byte).
 * picojpeg reduce=1 gives one DC sample per 8x8 block: 106x70 for 848x560.
 * The accumulator is only a few KB; the display upscales it. */
#define LVSTACK_ACC_MAX_W     160
#define LVSTACK_ACC_MAX_H     120

#define LVSTACK_MODE_GRAY     0
#define LVSTACK_MODE_HEAT     1

#define LVSTACK_BOOST_1X      0
#define LVSTACK_BOOST_2X      1
#define LVSTACK_BOOST_4X      2

/* config (CONFIG_INT lives in lvstack.c) */
extern int lvstack_frames_index;    /* 0=8, 1=16, 2=32, 3=64, 4=128 */
extern int lvstack_mode;            /* Gray / Heat */
extern int lvstack_boost;           /* 1x / 2x / 4x */
extern int lvstack_log_enabled;     /* persistent B:/ML/LOGS/LVSTACK.LOG */

/* shared state */
extern volatile int lvstack_running;
extern volatile int lvstack_start_request;
extern volatile int lvstack_stop_request;
extern volatile int lvstack_worker_busy;
extern volatile int lvstack_task_alive;
extern volatile int lvstack_frames;
extern volatile int lvstack_drops;
extern volatile int lvstack_decode_errors;
extern volatile int lvstack_fps;
extern volatile int lvstack_acc_w;
extern volatile int lvstack_acc_h;
extern volatile int lvstack_overlay_shown;
extern volatile int lvstack_image_ready;
extern volatile int lvstack_lut_dirty;
extern volatile int lvstack_paint_count;
extern volatile int lvstack_flip_count;
extern volatile int lvstack_draw_gap;
extern volatile int lvstack_draw_ms;
extern volatile int lvstack_lock_ms;
extern volatile int lvstack_copy_ms;
extern volatile int lvstack_pal_ms;
extern volatile int lvstack_render_ms;
extern uint8_t* lvstack_accum;
extern uint8_t* lvstack_image;      /* front: draw task reads this */
extern uint8_t* lvstack_image_back; /* back: decode task renders here */
extern char lvstack_status[64];

/* menu */
void lvstack_menu_add(void);
void lvstack_set_status(const char* fmt, ...);
int lvstack_get_shift(void);

/* jpeg / accumulator */
int lvstack_decode_accumulate(const uint8_t* data, int size);

/* display */
int lvstack_render_image(void);
void lvstack_draw_image(void);
void lvstack_clear_display(void);

#endif
