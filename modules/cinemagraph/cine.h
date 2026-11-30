/**
 * cine - on-camera cinemagraph builder.
 *
 * Reads a folder of tripod stills, freezes the background and keeps a chosen
 * region moving, then writes a looping MJPEG AVI.
 */

#ifndef _cine_h_
#define _cine_h_

#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <shoot.h>
#include <fio-ml.h>
#include <string.h>
#include <stdint.h>
#include <yuv12.h>

#define CINE_MAX_PATH            128
#define CINE_MAX_PREFIX          8
#define CINE_MAX_FOLDERS         16
#define CINE_MAX_AVI_FILES       32
#define CINE_MAX_FRAME_LIST      2048
#define CINE_MAX_OUTPUT_FRAMES   256
#define CINE_MAX_JPEG_BYTES      (32 * 1024 * 1024)
#define CINE_JPEG_CAP            (2 * 1024 * 1024)
#define CINE_AVI_FRAME_CAP       (1024 * 1024)
#define CINE_MAX_W               2304
#define CINE_MAX_H               2304
#define CINE_MAX_PIXELS          3500000

#define CINE_POS_TOP             0
#define CINE_POS_BOTTOM          1
#define CINE_POS_LEFT            2
#define CINE_POS_RIGHT           3
#define CINE_POS_CENTRE          4

#define CINE_MENU_SIZE_12        "1/2"
#define CINE_MENU_SIZE_14        "1/4"
#define CINE_MENU_SIZE_18        "1/8"
#define CINE_MENU_SIZE_34        "3/4"
#define CINE_MENU_SIZE_56        "5/6"

#define CINE_SIZE_HALF           0
#define CINE_SIZE_QUARTER        1
#define CINE_SIZE_EIGHTH         2
#define CINE_SIZE_34             3
#define CINE_SIZE_56             4

#define CINE_SOURCE_FOLDER       0
#define CINE_SOURCE_AVI          1

#define CINE_STATE_IDLE          0
#define CINE_STATE_RUNNING       1
#define CINE_STATE_DONE          2
#define CINE_STATE_ERROR         3

#define CINE_TRACE(fmt, ...) DryosDebugMsg(0, 3, "[CINE] " fmt, ## __VA_ARGS__)

typedef struct
{
    char name[16];
    char path[CINE_MAX_PATH];
    char prefix[CINE_MAX_PREFIX];
    int count;
    int min_fn;
    int max_fn;
} cine_folder_t;

typedef struct
{
    char name[16];
    char path[CINE_MAX_PATH];
    uint32_t size;
} cine_avi_file_t;

typedef struct
{
    int x;
    int y;
    int w;
    int h;
} cine_rect_t;

/* config */
extern int cine_pos;
extern int cine_size;
extern int cine_feather_index;
extern int cine_frames_index;
extern int cine_fps_index;
extern int cine_folder_index;
extern int cine_avi_index;
extern int cine_source;
extern int cine_tween_count;
extern int cine_start_frame;
extern int cine_background_frame;
extern int cine_length_index;
extern int cine_log_enabled;

#ifdef FEATURE_ROM_JPEG_DECODER
extern int cine_hw_jpeg;
extern int cine_hw_scale;
extern int cine_hw_max_kb;
#endif

/* shared state */
extern cine_folder_t cine_folders[CINE_MAX_FOLDERS];
extern volatile int cine_folder_count;
extern cine_avi_file_t cine_avi_files[CINE_MAX_AVI_FILES];
extern volatile int cine_avi_file_count;
extern volatile int cine_busy;
extern volatile int cine_task_alive;
extern volatile int cine_shutdown;
extern volatile int cine_cancel;
extern volatile int cine_state;
extern volatile int cine_progress_current;
extern volatile int cine_progress_total;
extern volatile int cine_encoder_stuck;
extern char cine_status[64];

const char* cine_drive_letter(void);
void cine_set_status(const char* fmt, ...);
void cine_logf(const char* fmt, ...);
void cine_log_reset(void);
int cine_wait_menu_closed(void);

int cine_fps_value(int index);
int cine_frames_value(int index);
int cine_feather_pixels(int index);
int cine_length_seconds(int index);
void cine_status_hold(int hold);

void cine_start_scan(void);
void cine_start_work(void);
void cine_run_job(void);

/* scan */
void cine_make_path(const char* dir, const char* prefix, int fn,
                    char* buf, int len);
int cine_collect_jpegs(const char* dir, const char* prefix,
                       int* out, int max_out,
                       char* found_prefix, int found_prefix_len);
int cine_scan_folders(cine_folder_t* out, int max_out);
int cine_scan_avi_files(cine_avi_file_t* out, int max_out);
void cine_output_path(const char* dir, int base_fn, char* buf, int len);
void cine_avi_output_path(const char* source_path, char* buf, int len);

/* AVI writer */
typedef struct cine_avi cine_avi_t;
cine_avi_t* cine_avi_create(const char* path, int fps,
                            uint32_t width, uint32_t height);
int cine_avi_append_mem(cine_avi_t* avi, const uint8_t* jpg, uint32_t size);
int cine_avi_finish(cine_avi_t* avi);
uint32_t cine_avi_frames(const cine_avi_t* avi);
const char* cine_avi_path(const cine_avi_t* avi);

/* menu */
void cine_menu_add(void);

#endif
