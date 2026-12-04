/**
 * Timelapse video - shared definitions.
 */

#ifndef _tl_video_h_
#define _tl_video_h_

#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <property.h>
#include <propvalues.h>
#include <shoot.h>
#include <lens.h>
#include <fio-ml.h>
#include <fileprefix.h>
#include <string.h>

#define TL_MAX_PATH             128
#define TL_MAX_PREFIX           8
#define TL_COPY_BUF_SIZE        (1024 * 1024)
#define TL_MAX_QUEUE            64
#define TL_MAX_DCIM_FOLDERS     16
/* FAT32 allows a 4 GiB - 1 file.  4000 MB leaves room for the AVI header
 * and idx1 while staying below the 32-bit RIFF/movi fields.  The writer
 * avoids seeking past 2 GiB (FIO_SeekFile is 32-bit); see tl_video_avi.c. */
#define TL_MAX_SPLIT_MB         4000
#define TL_MAX_SPLIT_BYTES      (TL_MAX_SPLIT_MB * 1024ul * 1024ul)

#define TL_MODE_AFTER           0
#define TL_MODE_DIRECT          1
#define TL_MODE_MANUAL          2

#define TL_SOURCE_INTERVAL      0
#define TL_SOURCE_FOLDER        1

#define TL_DELETE_OFF           0
#define TL_DELETE_AFTER_PART    1
#define TL_DELETE_CHUNK         2
#define TL_DELETE_IMMEDIATE     3
#define TL_DELETE_CHUNK_BYTES   (100 * 1024 * 1024)

#define TL_STATE_IDLE           0
#define TL_STATE_ARMED          1
#define TL_STATE_STREAMING      2
#define TL_STATE_CONVERTING     3
#define TL_STATE_DONE           4
#define TL_STATE_ERROR          5

#define TL_APPEND_OK            1
#define TL_APPEND_LIMIT         2
#define TL_APPEND_ERROR        -1

#define TL_OUT_IDX_SAME            0
#define TL_OUT_IDX_DCIM            1
#define TL_OUT_IDX_VIDEO           2
#define TL_OUT_IDX_MLVIDEO         3
#define TL_OUT_IDX_TIMELAPSES      4

#define TL_OUT_DIR_DCIM            "DCIM"
#define TL_OUT_DIR_VIDEO           "DCIM/VIDEO"
#define TL_OUT_DIR_MLVIDEO         "ML/VIDEO"
#define TL_OUT_DIR_TIMELAPSES      "DCIM/TIMELAPSES"

#define TL_TRACE(fmt, ...) DryosDebugMsg(0, 3, "[TLVID] " fmt, ## __VA_ARGS__)

typedef struct
{
    char name[16];
    int count;
    int max_fn;
} tl_folder_baseline_t;

typedef struct
{
    char name[16];
    char path[TL_MAX_PATH];
    char prefix[TL_MAX_PREFIX];
    int count;
    int min_fn;
    int max_fn;
} tl_folder_info_t;

typedef struct
{
    char name[16];
    int last_fn;
} tl_proc_folder_t;

typedef struct
{
    int mode;
    int baseline;
    int last;
    int shots;
    int late_arm;
    int short_interval;
    int fps;
    int split_mb;
    int output_same;
    int start_max_fn;
    int start_count;
    int start_folder_count;
    tl_folder_baseline_t start_folders[TL_MAX_DCIM_FOLDERS];
    char input_dir[TL_MAX_PATH];
    char input_prefix[TL_MAX_PREFIX];
    char start_dir[TL_MAX_PATH];
    char output_dir[TL_MAX_PATH];
} tl_job_t;

typedef struct tl_avi tl_avi_t;

typedef struct
{
    const tl_job_t* job;
    char dir[TL_MAX_PATH];
    int base_fn;
    int part;
    char current_path[TL_MAX_PATH];

    int delete_frames;          /* captured "delete stills" mode */
    int delete_mode;
    int track_frames;
    char* frame_paths;          /* frame_cap entries of TL_MAX_PATH */
    uint32_t frame_cap;
    uint32_t frame_count;
    uint32_t frame_bytes;       /* bytes tracked since last deletion */
} tl_output_t;

/* config */
extern int tl_video_enabled;
extern int tl_video_mode;
extern int tl_video_output_dir;
extern int tl_video_split_mb;
extern int tl_video_fps_index;
extern int tl_video_delete_stills;
extern int tl_video_log_enabled;
extern int tl_video_jpeg_size;
extern int tl_video_source;
extern int tl_video_folder_index;

/* shared state */
extern tl_job_t tl_job;
extern volatile int tl_poll_alive;
extern volatile int tl_worker_alive;
extern volatile int tl_worker_active;
extern volatile int tl_shutdown;
extern volatile int tl_cancel;
extern volatile int tl_interval_count_max;
extern volatile int tl_state;
extern volatile int tl_progress_current;
extern volatile int tl_progress_total;
extern volatile int tl_frames_total;
extern volatile int tl_dims_mismatch;
extern volatile int tl_output_fallback;
extern volatile int tl_direct_completed;
extern volatile int tl_direct_needs_post;
extern char tl_status[64];
extern unsigned char* tl_copy_buf;
extern uint32_t tl_last_frame_w;
extern uint32_t tl_last_frame_h;
extern int tl_dims_checked;

/* helpers */
int tl_video_get_fps(void);
uint32_t tl_video_split_bytes(int split_mb);
int tl_files_per_interval(void);

const char* tl_drive_letter(void);
const char* tl_safe_file_prefix(void);
int tl_card_file_number(void);
void tl_set_status(const char* fmt, ...);
void tl_logf(const char* fmt, ...);
void tl_log_reset(void);
int tl_wait_menu_closed(void);

#define TL_EVENT(fmt, ...) do { \
    TL_TRACE(fmt, ## __VA_ARGS__); \
    tl_logf(fmt, ## __VA_ARGS__); \
} while (0)

/* paths / DCIM scanning */
void tl_make_input_path_ext(const tl_job_t* job, char* buf, int len,
                            int fn, const char* ext);
void tl_make_input_path(const tl_job_t* job, char* buf, int len, int fn);
tl_folder_baseline_t* tl_find_start_folder(tl_job_t* job, const char* name);
tl_proc_folder_t* tl_proc_get(tl_proc_folder_t* proc, int* count,
                              const char* name, int initial_last);
tl_folder_info_t* tl_resolve_still_folder(tl_job_t* job,
                                          tl_folder_info_t* folders,
                                          int* folder_count);
void tl_refresh_dirs(tl_job_t* job);
void tl_resolve_output_dir(char* out, int len, const char* input_dir);
void tl_snapshot_job(tl_job_t* job, int mode, int baseline, int last);
int tl_collect_jpegs(const char* dir, const char* prefix,
                     int* out, int max_out,
                     char* found_prefix, int found_prefix_len);
int tl_scan_folders(tl_folder_info_t* out, int max_out);

/* manual folder conversion */
void tl_request_folder_scan(void);
void tl_request_folder_convert(void);
extern tl_folder_info_t tl_folders[TL_MAX_DCIM_FOLDERS];
extern volatile int tl_folder_count;

/* AVI writer */
tl_avi_t* tl_avi_create(const char* path, int fps);
int tl_avi_append_jpeg(tl_avi_t* avi, const char* path,
                       uint32_t jpeg_size, int direct);
int tl_avi_finish(tl_avi_t* avi);
void tl_avi_flush_header(tl_avi_t* avi);
uint32_t tl_avi_frames(const tl_avi_t* avi);
uint32_t tl_avi_file_size(const tl_avi_t* avi);
const char* tl_avi_path(const tl_avi_t* avi);

/* output sequence / conversion */
void tl_output_init(tl_output_t* out, const tl_job_t* job, int first_fn);
tl_avi_t* tl_output_open(tl_output_t* out);
int tl_output_append(tl_output_t* out, tl_avi_t** pavi,
                     const char* path, uint32_t jpeg_size, int direct);
void tl_output_delete_frames(tl_output_t* out);
void tl_output_free(tl_output_t* out);

int tl_wait_file(const char* path, uint32_t* out_size, int timeout_ms);
void tl_check_first_dims(const tl_job_t* job);
void tl_run_after_files(tl_job_t* job, int* nums, int count);
void tl_run_after_manual(tl_job_t* job);
void tl_run_after_auto(tl_job_t* job);
void tl_run_direct(tl_job_t* job);
void tl_worker_task(void* unused);

/* menu */
void tl_video_menu_add(void);

#endif
