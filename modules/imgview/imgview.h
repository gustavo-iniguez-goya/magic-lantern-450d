/**
 * imgview - fullscreen JPEG/CR2 viewer for the Canon EOS 450D.
 *
 * The viewer walks one image folder on demand: the clicked file's folder, or
 * Canon's current folder for the menu entry.  Decoding normally runs in photo
 * mode with the 450D ROM decoder.  The finished 720x240 packed-YUV frame is
 * presented on the playback Vram descriptors after enter_play_mode().  With
 * imgview.decode_in_play the viewer may decode into canvas memory while
 * playback keeps scanning the previous frame; the new frame is presented only
 * when it is ready.
 */

#ifndef _imgview_h_
#define _imgview_h_

#include <dryos.h>
#include <menu.h>
#include <config.h>
#include <stdint.h>

#include <jpeg-rom-decode.h>

#define IMGVIEW_MAX_PATH         128
#define IMGVIEW_CANVAS_W         720
#define IMGVIEW_CANVAS_H         240
#define IMGVIEW_CANVAS_STRIDE    (IMGVIEW_CANVAS_W * 3 / 2)
#define IMGVIEW_CANVAS_BYTES     (IMGVIEW_CANVAS_STRIDE * IMGVIEW_CANVAS_H)
#define IMGVIEW_MIN_KB           1024
#define IMGVIEW_MAX_KB           8192

#define IMGVIEW_SRC_NONE         0
#define IMGVIEW_SRC_YUV          1
#define IMGVIEW_SRC_RGB          2

#define IMGVIEW_PHASE_IDLE       0
#define IMGVIEW_PHASE_QUEUED     1
#define IMGVIEW_PHASE_DECODING   2
#define IMGVIEW_PHASE_VIEWING    3

extern int imgview_scale;
extern int imgview_fallback;
extern int imgview_max_kb;
extern int imgview_log;
extern int imgview_decode_in_play;
extern int imgview_wb_key;

extern volatile int imgview_shutdown;
extern volatile int imgview_phase;
extern char imgview_status[64];

typedef struct
{
    int kind;               /* IMGVIEW_SRC_* */
    jpeg_rom_image_t img;   /* valid when kind == IMGVIEW_SRC_YUV */
    uint8_t* rgb;           /* valid when kind == IMGVIEW_SRC_RGB */
    int w;
    int h;
    int scale;
    int fallback;
} imgview_image_t;

/* imgview.c: worker and status */
void imgview_worker_start(void);
void imgview_worker_stop(void);
void imgview_start_path(const char* path);
void imgview_request_last(void);
int imgview_busy(void);
void imgview_set_status(const char* fmt, ...);
void imgview_logf(const char* fmt, ...);

/* imgview_menu.c */
void imgview_menu_add(void);

/* imgview_scan.c */
int imgview_dir_of(const char* path, char* dir, int size);
int imgview_scan_newest(const char* dir, char* out, int size);
int imgview_scan_adjacent(const char* dir, const char* current, int delta,
                          char* out, int size);
int imgview_scan_newest_canon(const char* dcim_root, char* out, int size);

/* imgview_decode.c */
int imgview_decode(const char* path, int scale, int max_kb,
                   int allow_fallback, unsigned flags, imgview_image_t* out);
void imgview_image_free(imgview_image_t* img);

/* imgview_display.c */
void imgview_canvas_black(uint8_t* canvas);
int imgview_render(uint8_t* canvas, const imgview_image_t* img);
int imgview_display_show(const uint8_t* canvas);
void imgview_status_line_show(const char* fmt, ...);
void imgview_status_line_clear(void);
void imgview_status_line_repaint(void);
int imgview_status_line_is_error(void);

/* imgview_fileman.c */
#ifdef FEATURE_ROM_JPEG_DECODER
void imgview_fileman_register(void);
#endif

#endif
