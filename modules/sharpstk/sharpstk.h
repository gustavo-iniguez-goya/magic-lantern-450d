/**
 * sharpstk - lucky imaging / sharp stack for the Canon EOS 450D.
 *
 * Post-sequence module: scores recent JPEGs, keeps the sharpest frames,
 * auto-crops a bright/dark target, aligns the crop with a sub-pixel centroid
 * or correlation, stacks in packed YUV12 and writes a weighted-average
 * BMP/JPEG.  Originals are never modified.
 */

#ifndef _sharpstk_h_
#define _sharpstk_h_

#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <shoot.h>
#include <fio-ml.h>
#include <string.h>

#define SHARPSTK_MAX_FRAMES       50
#define SHARPSTK_MAX_KEEP         20
#define SHARPSTK_MAX_DIRS         16
#define SHARPSTK_MAX_PATH         128
#define SHARPSTK_MAX_THUMB_W      256
#define SHARPSTK_MAX_THUMB_H      192
#define SHARPSTK_MAX_THUMB_PIXELS (SHARPSTK_MAX_THUMB_W * SHARPSTK_MAX_THUMB_H)
#define SHARPSTK_MAX_IMAGE_W      4272
#define SHARPSTK_MAX_IMAGE_H      2848

/* Full-res crop cap.  The crop is centered on the target; a very long lens
 * may produce a target larger than this, in which case a center crop is used. */
#define SHARPSTK_MAX_CROP         2400

#define SHARPSTK_MAX_JPEG_BYTES   (32 * 1024 * 1024)
#define SHARPSTK_JPEG_HEADER_SIZE (96 * 1024)

#define SHARPSTK_STATE_IDLE       0
#define SHARPSTK_STATE_RUNNING    1
#define SHARPSTK_STATE_DONE       2
#define SHARPSTK_STATE_ERROR      3

#define SHARPSTK_PHASE_IDLE       0
#define SHARPSTK_PHASE_SCAN       1
#define SHARPSTK_PHASE_SCORE      2
#define SHARPSTK_PHASE_BLEND      3
#define SHARPSTK_PHASE_WAIT_SAVE  4
#define SHARPSTK_PHASE_SAVE       5

#define SHARPSTK_CROP_AUTO        0
#define SHARPSTK_CROP_CENTER      1

#define SHARPSTK_OUTPUT_BMP       0
#ifdef FEATURE_ROM_JPEG_ENCODER
#define SHARPSTK_OUTPUT_JPEG      1
#define SHARPSTK_OUTPUT_BOTH      2
#endif

#define SHARPSTK_STACK_WEIGHTED   0
#define SHARPSTK_STACK_AVERAGE    1

#define SHARPSTK_MODE_STACK       0
#define SHARPSTK_MODE_BEST        1

#define SHARPSTK_BEST_COPY        0
#define SHARPSTK_BEST_REPORT      1
#define SHARPSTK_BEST_BOTH        2

#define SHARPSTK_COPY_BUF_SIZE    (256 * 1024)

#define SHARPSTK_POL_BRIGHT       0
#define SHARPSTK_POL_DARK         1

#define SHARPSTK_ALIGN_AUTO       0
#define SHARPSTK_ALIGN_CENTROID   1
#define SHARPSTK_ALIGN_CORRELATE  2
#define SHARPSTK_ALIGN_OFF        3

#define SHARPSTK_PRESET_MOON      0
#define SHARPSTK_PRESET_SUN       1
#define SHARPSTK_PRESET_PLANET    2
#define SHARPSTK_PRESET_BRIGHT    3
#define SHARPSTK_PRESET_PRODUCT   4
#define SHARPSTK_PRESET_MANUAL    5
#define SHARPSTK_PRESET_COUNT     6

#define SHARPSTK_SEARCH           12

#define SHARPSTK_TRACE(fmt, ...) DryosDebugMsg(0, 3, "[SHARPSTK] " fmt, ## __VA_ARGS__)

typedef struct
{
    char path[SHARPSTK_MAX_PATH];
    int folder;
    int fn;

    /* filled in after decoding the EXIF thumbnail */
    int score;
    int thumb_w;
    int thumb_h;
    int content_x;              /* thumbnail content area after aspect fit */
    int content_y;
    int content_w;
    int content_h;
    int target_found;
    int target_x0;              /* thumbnail bounding box */
    int target_y0;
    int target_x1;
    int target_y1;
    int target_cx;              /* thumbnail center */
    int target_cy;
} sharpstk_frame_t;

/* config */
extern int sharpstk_frames;
extern int sharpstk_keep;
extern int sharpstk_mode;
extern int sharpstk_best_action;
extern int sharpstk_auto;
extern int sharpstk_dir_index;
extern int sharpstk_target_preset;
extern int sharpstk_target_polarity;
extern int sharpstk_threshold;
extern int sharpstk_min_area;
extern int sharpstk_max_area;
extern int sharpstk_margin;
extern int sharpstk_crop_size;
extern int sharpstk_align;
extern int sharpstk_crop_mode;
extern int sharpstk_output;
extern int sharpstk_stack_mode;
extern int sharpstk_sharpen;
extern int sharpstk_sharpen_amount;
extern int sharpstk_log;
#ifdef FEATURE_ROM_JPEG_DECODER
extern int sharpstk_hw_jpeg;
extern int sharpstk_hw_scale;
extern int sharpstk_hw_max_kb;
#endif

/* shared state */
extern volatile int sharpstk_request;
extern volatile int sharpstk_dir_scan_request;
extern volatile int sharpstk_auto_armed;
extern volatile int sharpstk_busy;
extern volatile int sharpstk_shutdown;
extern volatile int sharpstk_poll_alive;
extern volatile int sharpstk_worker_alive;
extern volatile int sharpstk_progress_current;
extern volatile int sharpstk_progress_total;
extern volatile int sharpstk_state;
extern volatile int sharpstk_phase;
extern char sharpstk_status[64];
extern char sharpstk_warning[64];
extern volatile int sharpstk_warn_level;

/* common helpers (sharpstk.c) */
const char* sharpstk_drive_letter(void);
void sharpstk_set_status(const char* fmt, ...);
void sharpstk_set_warning(int level, const char* fmt, ...);
void sharpstk_clear_warning(void);
void sharpstk_logf(const char* fmt, ...);
int sharpstk_wait_menu_closed(void);

/* DCIM scanning (sharpstk_scan.c) */
int sharpstk_scan_latest(sharpstk_frame_t* out, int max_out, int want);
int sharpstk_scan_folder(const char* dir, sharpstk_frame_t* out,
                         int max_out, int want);

/* Directory list for the "Dir" menu option.  Index 0 is always All DCIM. */
int sharpstk_scan_dirs(void);
int sharpstk_dir_count(void);
const char* sharpstk_dir_path(int index);
const char* sharpstk_dir_name(int index);
void sharpstk_dir_save(const char* path);
int sharpstk_dir_load(char* out, int size);

/* EXIF thumbnail decode (sharpstk_jpeg.c).  Only luma is needed for scoring,
 * target detection and centroid alignment. */
int sharpstk_decode_thumbnail_luma(const char* path, uint8_t** luma,
                                   int* w, int* h);
void sharpstk_release_buffers(void);

/* JPEG dimensions without decoding pixels. */
int sharpstk_get_jpeg_size(const char* path, int* w, int* h);

/* Decode a JPEG and copy only the requested crop rectangle as packed 12bpp
 * YUV12.  scale is 1 (full) or 2 (half).  The crop origin and width must be
 * multiples of 4 so the packed chroma groups stay aligned.  Free the result
 * with yuv12_free(). */
int sharpstk_extract_crop(const char* path, int cx, int cy, int cw, int ch,
                          int scale,
                          uint8_t** yuv, int* ow, int* oh,
                          int* iw, int* ih);

/* Copy the Y samples from packed YUV12 into a contiguous luma plane. */
void sharpstk_yuv_to_luma(const uint8_t* yuv, int stride, int w, int h,
                          uint8_t* luma);

/* Largest connected component that matches the target polarity and area
 * limits.  Threshold 0 means Otsu; 1..100 is a max-relative percentage.
 * Areas are in permille of the image. */
int sharpstk_find_target_bbox(const uint8_t* luma, int w, int h,
                              int cx0, int cy0, int cw, int ch,
                              int polarity_dark, int threshold_pct,
                              int min_area_permille, int max_area_permille,
                              int* x0, int* y0, int* x1, int* y1);

/* Correlation alignment: store a central luma ROI from the reference crop,
 * then find its integer/sub-pixel offset in each following crop. */
int sharpstk_make_ref_roi(const uint8_t* luma, int w, int h, int search,
                          uint8_t** roi, int* rw, int* rh, int* rx, int* ry);
int sharpstk_align_correlation(const uint8_t* luma, int w, int h,
                               const uint8_t* ref, int rw, int rh,
                               int rx, int ry, int search,
                               int* dx_q8, int* dy_q8);

/* Average absolute Laplacian (0..1020). */
uint32_t sharpstk_score_luma(const uint8_t* luma, int w, int h);

/* Intensity-weighted centroid in Q8 pixel coordinates.  Returns 0 on
 * success, -1 when there are not enough bright pixels. */
int sharpstk_centroid_luma(const uint8_t* luma, int w, int h,
                           int* cx_q8, int* cy_q8);

/* Weighted running average of packed YUV12 with a Q8 sub-pixel shift.
 * dx_q8/dy_q8 are the current crop's displacement from the reference;
 * sampling uses x+dx, y+dy.  The width must be a multiple of 4. */
void sharpstk_blend_crop(uint8_t* acc, uint8_t* weight, int w, int h,
                         const uint8_t* cur, int cur_w, int cur_h,
                         int dx_q8, int dy_q8, int frame_weight, int force);

/* 3x3 unsharp mask on the luma plane of a packed YUV12 image. */
int sharpstk_unsharp_yuv(uint8_t* yuv, int w, int h, int amount);

/* output (sharpstk_bmp.c) */
int sharpstk_write_bmp(const char* path, const uint8_t* yuv, int w, int h);
#ifdef FEATURE_ROM_JPEG_ENCODER
int sharpstk_write_jpeg(const char* path, uint8_t* yuv, int w, int h);
#endif

/* menu (sharpstk_menu.c) */
void sharpstk_menu_add(void);
void sharpstk_request_run(void);
void sharpstk_request_dirs(void);
void sharpstk_apply_target_preset(int preset);
const char* sharpstk_preset_name(int preset);

#endif
