/**
 * bolt_det - night lightning stills detector.
 *
 * Post-sequence classifier: scans the JPEGs that an intervalometer sequence
 * produced, finds frames containing lightning and copies (or moves) them to
 * B:/ML/LIGHTNING.  It does not trigger the shutter.
 */

#ifndef _bolt_det_h_
#define _bolt_det_h_

#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <property.h>
#include <shoot.h>
#include <fio-ml.h>
#include <fileprefix.h>
#include <string.h>

#define BOLT_MAX_PATH           128
#define BOLT_MAX_PREFIX         8
#define BOLT_MAX_FOLDERS        16
#define BOLT_MAX_DIR_NAME       16
#define BOLT_MAX_QUEUE          64
#define BOLT_SCAN_COUNT_MAX     999

#define BOLT_MEDIAN_MAX         32
#define BOLT_MEDIAN_OVERLAP     8
#define BOLT_MAX_THUMB_W        256
#define BOLT_MAX_THUMB_H        192
#define BOLT_MAX_THUMB_PIXELS   (BOLT_MAX_THUMB_W * BOLT_MAX_THUMB_H)
#define BOLT_MAX_SCAN_W         544
#define BOLT_MAX_SCAN_H         368
#define BOLT_MAX_SCAN_PIXELS    (BOLT_MAX_SCAN_W * BOLT_MAX_SCAN_H)
#define BOLT_MAX_FULL_W         4400
#define BOLT_MAX_FULL_H         3000
#define BOLT_MAX_MCUS           262144
#define BOLT_CONFIRM_MAX_PIXELS (4 * 1024 * 1024)
#define BOLT_CONFIRM_REDUCE     2   /* 1/4-scale luma confirmation */
#define BOLT_CONFIRM_QUARTER_SCALE 16  /* pixel-count normalization for 1/4 */
#define BOLT_CONFIRM_TIMEOUT_MS (60 * 1000)
#define BOLT_STRONG_RES_BLOCK   255
#define BOLT_STRONG_RES_PIXELS  4000
#define BOLT_MAX_JPEG_BYTES     (32 * 1024 * 1024)
#define BOLT_CR2_HEADER_SIZE    (1024 * 1024)
#define BOLT_COPY_BUF_SIZE      (256 * 1024)
#define BOLT_MAX_DEST_NAME      64
#define BOLT_MAX_NAME_COMPONENT 20
#define BOLT_MAX_COLLISION      99

#define BOLT_STATE_IDLE         0
#define BOLT_STATE_ARMED        1
#define BOLT_STATE_SCANNING     2
#define BOLT_STATE_DONE         3
#define BOLT_STATE_ERROR        4

/* Internal error codes.  All are negative; 0 means success.  The numeric
 * values are unchanged so existing BOLT_DET.LOG output stays comparable. */
#define BOLT_DET_ERR_ARGS               (-1)  /* null/invalid argument */
#define BOLT_DET_ERR_UNSAFE             (-1)  /* menu, playback, shutdown, cancel */
#define BOLT_DET_ERR_START              (-1)  /* scan could not start */
#define BOLT_DET_ERR_FILE_SIZE          (-2)  /* FIO_GetFileSize failed */
#define BOLT_DET_ERR_PLANE_SIZE         (-2)  /* reduced luma plane out of bounds */
#define BOLT_DET_ERR_FRAME_SIZE         (-2)  /* full-resolution frame out of bounds */
#define BOLT_DET_ERR_THUMB_BUFFERS      (-2)  /* thumbnail scratch buffers unavailable */
#define BOLT_DET_ERR_FILE_RANGE         (-3)  /* source file size out of range */
#define BOLT_DET_ERR_LAYOUT             (-3)  /* unsupported JPEG/MCU layout */
#define BOLT_DET_ERR_SOURCE_ALLOC       (-4)  /* whole-file source buffer allocation */
#define BOLT_DET_ERR_EXIF               (-4)  /* thumbnail/preview parse failure */
#define BOLT_DET_ERR_TRUNCATED          (-4)  /* short MCU stream / missing blocks */
#define BOLT_DET_ERR_ALLOC              (-5)  /* decoder/plane/block allocation */
#define BOLT_DET_ERR_OPEN               (-5)  /* FIO file open failure */
#define BOLT_DET_ERR_SHORT_READ         (-6)  /* short or aborted FIO read */
#define BOLT_DET_ERR_PICO_BASE          (-10) /* picojpeg status is subtracted */
#define BOLT_DET_ERR_PICO(status)       (BOLT_DET_ERR_PICO_BASE - (status))
#define BOLT_DET_ERR_BACKEND_BUSY       (-20) /* decoder backend already claimed */
#define BOLT_DET_ERR_ABORTED            (-22) /* shutdown/cancel/playback */
#define BOLT_DET_ERR_CONFIRM_TIMEOUT    (-24) /* confirmation deadline */
#define BOLT_DET_ERR_NO_PREVIEW         (-30) /* CR2 has no embedded preview */
#define BOLT_DET_ERR_CONFIRM_TOO_LARGE  (-31) /* full-res confirmation cap */

/* Copy/report output errors (bolt_det_output.c). */
#define BOLT_OUT_ERR_INVALID            (-1)  /* null/invalid argument */
#define BOLT_OUT_ERR_ABORTED            (-1)  /* menu/playback/shutdown/cancel */
#define BOLT_OUT_ERR_FILE_SIZE          (-2)  /* FIO_GetFileSize failed */
#define BOLT_OUT_ERR_NO_NAME            (-2)  /* no free destination name */
#define BOLT_OUT_ERR_OPEN_SRC           (-3)  /* source open failed */
#define BOLT_OUT_ERR_WRITE              (-3)  /* frame copy/move failed */
#define BOLT_OUT_ERR_CREATE_DST         (-4)  /* destination create failed */
#define BOLT_OUT_ERR_COPY               (-5)  /* read/write/verify failed */
#define BOLT_OUT_ERR_EMPTY_SRC          (-6)  /* zero-length source */

/* DCIM listing/queue errors (bolt_det_scan.c). */
#define BOLT_SCAN_ERR_ABORTED           (-1)  /* invalid job or busy UI */
#define BOLT_SCAN_ERR_DCIM              (-1)  /* DCIM path/listing unavailable */

#define BOLT_ACTION_COPY        0
#define BOLT_ACTION_MOVE        1
#define BOLT_ACTION_REPORT      2

#define BOLT_SOURCE_THUMB       0
#define BOLT_SOURCE_JPEG8       1

#define BOLT_TRACE(fmt, ...) DryosDebugMsg(0, 3, "[BOLTDET] " fmt, ## __VA_ARGS__)

typedef struct
{
    char name[16];
    char prefix[BOLT_MAX_PREFIX];
    int min_fn;
    int max_fn;
    int count;
} bolt_folder_baseline_t;

typedef struct
{
    char name[16];
    char path[BOLT_MAX_PATH];
    char prefix[BOLT_MAX_PREFIX];
    int count;
    int min_fn;
    int max_fn;
} bolt_folder_info_t;

typedef struct
{
    char path[BOLT_MAX_PATH];
    char folder[16];
    char prefix[BOLT_MAX_PREFIX];
    int fn;
    int is_raw;                 /* detection/output source is a .CR2 */
} bolt_frame_t;

typedef struct
{
    int count;
    int late_arm;
    int manual;
    int truncated;
    bolt_frame_t frames[BOLT_MAX_QUEUE];
    bolt_folder_baseline_t baseline[BOLT_MAX_FOLDERS];
    int baseline_count;
} bolt_job_t;

/* config */
extern int bolt_det_enabled;
extern int bolt_det_scan_auto;
extern int bolt_det_scan_count;
extern int bolt_det_folder_index;
extern int bolt_det_sensitivity;
extern int bolt_det_action;
extern int bolt_det_dest;
extern int bolt_det_save_raw;
extern int bolt_det_log;
extern int bolt_det_source;
extern int bolt_det_confirm;
extern int bolt_det_strong_skip;
#ifdef FEATURE_ROM_JPEG_DECODER
extern int bolt_det_hw_jpeg;
extern int bolt_det_hw_max_kb;
extern int bolt_det_hw_window;
#endif

/* shared state */
extern bolt_job_t bolt_job;
extern volatile int bolt_poll_alive;
extern volatile int bolt_worker_alive;
extern volatile int bolt_worker_active;
extern volatile int bolt_shutdown;
extern volatile int bolt_cancel;
extern volatile int bolt_state;
extern volatile int bolt_progress_current;
extern volatile int bolt_progress_total;
extern volatile int bolt_found;
extern volatile int bolt_save_errors;
extern char bolt_status[64];
extern char bolt_warning[64];
extern volatile int bolt_warn_level;

/* common helpers (bolt_det.c) */
const char* bolt_drive_letter(void);
void bolt_set_status(const char* fmt, ...);
void bolt_progress_update(int current, int total);
void bolt_set_warning(int level, const char* fmt, ...);
void bolt_clear_warning(void);
void bolt_logf(const char* fmt, ...);
void bolt_reportf(const char* fmt, ...);
int bolt_wait_menu_closed(void);

/* DCIM scanning / baselines (bolt_det_scan.c) */
int bolt_refresh_dcim_dirs(void);
int bolt_dcim_dir_count(void);
const char* bolt_dcim_dir_name(int index);
int bolt_dcim_dir_path(int index, char* out, int len);
int bolt_selected_dcim_dir_path(char* out, int len);
void bolt_request_folder_refresh(void);
void bolt_arm_baseline(bolt_job_t* job);
int bolt_build_auto_queue(bolt_job_t* job);
int bolt_build_manual_queue(bolt_job_t* job, int count);
void bolt_wait_sequence_settled(void);

/* thumbnail decoding and detection (bolt_det_detect.c) */
int bolt_decode_thumbnail(const char* path, uint8_t** luma, int* w, int* h);
int bolt_detect_run(bolt_job_t* job);

/* copy/move and logging (bolt_det_output.c) */
int bolt_output_begin(void);
void bolt_output_end(void);
int bolt_output_frame(const bolt_frame_t* frame, int save_raw, int action);
const char* bolt_output_current_dir(void);

/* Report-only output: B:/DCIM/BOLT_DET.TXT */
int bolt_report_begin(void);
void bolt_report_frame(const char* path);
void bolt_report_end(int found);

/* menu */
void bolt_det_menu_add(void);
void bolt_request_scan(void);

#endif
