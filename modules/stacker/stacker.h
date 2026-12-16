/**
 * stacker - on-camera multi-frame stacker/blender.
 *
 * Two workflows: post-sequence stacking of the last N JPEGs, and live
 * accumulation of new JPEGs while the intervalometer runs.  Offline blends:
 * Max, Min, Average, Sum, Screen, Trails, Median, Robust, Focus, Sharpest,
 * Zones and HDR Fuse.  Live blends: Max, Min, Average, Sum, Screen and
 * Trails.  Focus stacks are translation-aligned and may use a centered crop
 * to fit full-frame L images in RAM.  The originals are left untouched.
 */

#ifndef _stacker_h_
#define _stacker_h_

#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <shoot.h>
#include <fio-ml.h>
#include <string.h>

#define STACKER_MAX_FRAMES       1000
#define STACKER_MEDIAN_MAX       32
#define STACKER_MAX_PATH         128
#define STACKER_MAX_THUMB_W      256
#define STACKER_MAX_THUMB_H      192
#define STACKER_MAX_THUMB_PIXELS (STACKER_MAX_THUMB_W * STACKER_MAX_THUMB_H)
/* 450D L JPEGs are not always exactly 4272x2848; real camera samples are
 * 4290x2855/2856.  Keep enough headroom for the encoder's MCU padding. */
#define STACKER_MAX_IMAGE_W      4352
#define STACKER_MAX_IMAGE_H      2880
#define STACKER_MAX_JPEG_BYTES   (32 * 1024 * 1024)

/* Internal return codes.  0 is success; errors are negative.  The first
 * entries mirror the convention documented in jpeg_common.h; the rest are
 * stacker-specific.  Keep the values stable: the worker compares them. */
#define STACKER_EFAIL           (-1)  /* bad argument or generic failure */
#define STACKER_EIMAGE          (-2)  /* unsupported image size/format */
#define STACKER_ELAYOUT         (-3)  /* unsupported JPEG layout/components */
#define STACKER_EDECODE         (-4)  /* incomplete or corrupt JPEG */
#define STACKER_ETHUMB          (-5)  /* thumbnail buffer allocation failed */
#define STACKER_EREAD           (-6)  /* file read size mismatch */
#define STACKER_EPJPG(status)   (-10 - (status)) /* picojpeg status */
#define STACKER_ENOMEM         (-20)  /* allocation failed */
#define STACKER_ESIZE          (-21)  /* frame size differs from output */
#define STACKER_ECANCEL        (-22)  /* cancelled or shutting down */
#define STACKER_EBACKEND       (-30)  /* decoder backend unavailable/failed */

#define STACKER_STATE_IDLE       0
#define STACKER_STATE_RUNNING    1
#define STACKER_STATE_DONE       2
#define STACKER_STATE_ERROR      3

#define STACKER_PHASE_IDLE       0
#define STACKER_PHASE_SCAN       1
#define STACKER_PHASE_BLEND      2
#define STACKER_PHASE_WAIT_SAVE  3
#define STACKER_PHASE_SAVE       4
#define STACKER_PHASE_ALIGN      5

#define STACKER_SOURCE_THUMB     0
#define STACKER_SOURCE_FULL      1

#define STACKER_OUTPUT_BMP       0
#ifdef FEATURE_ROM_JPEG_ENCODER
#define STACKER_OUTPUT_JPEG      1
#define STACKER_OUTPUT_BOTH      2
#endif

/* Focus-stack crop setting.  Auto starts at 100% and retries 75%/50% when
 * the full-frame focus maps do not fit in RAM (typical for L stills). */
#define STACKER_FOCUS_CROP_AUTO  0
#define STACKER_FOCUS_CROP_100   1
#define STACKER_FOCUS_CROP_75    2
#define STACKER_FOCUS_CROP_50    3

/* Alignment is measured on a 1/8-scale (DC-only) decode of the full JPEG;
 * the search radius is in those reduced pixels. */
#define STACKER_ALIGN_SEARCH     12
#define STACKER_MAX_ALIGN_W      1024
#define STACKER_MAX_ALIGN_H      1024

#define STACKER_BLEND_MAX        0
#define STACKER_BLEND_AVERAGE    1
#define STACKER_BLEND_MEDIAN     2
#define STACKER_BLEND_FOCUS      3
#define STACKER_BLEND_ZONES      4
#define STACKER_BLEND_FUSE       5
/* Appended so existing saved indexes keep their meaning. */
#define STACKER_BLEND_MIN        6
#define STACKER_BLEND_SUM        7
#define STACKER_BLEND_SCREEN     8
#define STACKER_BLEND_TRAILS     9
#define STACKER_BLEND_SHARPEST  10
#define STACKER_BLEND_ROBUST    11
#define STACKER_BLEND_LAST      STACKER_BLEND_ROBUST

/* Trails keeps this percentage of the previous sample before taking the new
 * maximum; 100 keeps full trails, lower values fade them. */
#define STACKER_TRAIL_DECAY_DEFAULT 85

#define STACKER_HW_FAST          0
#define STACKER_HW_GOOD          1
#define STACKER_HW_BETTER        2
#define STACKER_HW_CUSTOM        3

#define STACKER_ZONES            3
#define STACKER_FUSE_MAX         16

/* Live stacking processes new JPEGs one at a time while the camera is
 * shooting.  Only the streaming pointwise blends are supported. */
#define STACKER_LIVE_STATE_IDLE      0
#define STACKER_LIVE_STATE_STARTING  1
#define STACKER_LIVE_STATE_WAITING   2
#define STACKER_LIVE_STATE_PROCESSING 3
#define STACKER_LIVE_STATE_FINALIZING 4
#define STACKER_LIVE_STATE_SAVING    5
#define STACKER_LIVE_STATE_DONE      6
#define STACKER_LIVE_STATE_ERROR     7
#define STACKER_LIVE_BATCH           16
#define STACKER_LIVE_CHECKPOINT_MAX  200
#define STACKER_LIVE_CHECKPOINT_DEFAULT 10
#define STACKER_LIVE_MODE_START      0
#define STACKER_LIVE_MODE_FINALIZE   1

#define STACKER_TRACE(fmt, ...) DryosDebugMsg(0, 3, "[STACKER] " fmt, ## __VA_ARGS__)

typedef struct
{
    char path[STACKER_MAX_PATH];
    int folder;
    int fn;

    /* Full-resolution translation from the reference frame.  Filled in by
     * the 1/8-scale alignment pass before the full JPEGs are decoded. */
    int align_dx;
    int align_dy;
    int align_ok;

    /* Gradient energy from the Sharpest scoring pass. */
    uint32_t sharp_score;
} stacker_frame_t;

/* config */
extern int stacker_frames;
extern int stacker_source;
extern int stacker_output;
extern int stacker_blend;
extern int stacker_auto;
extern int stacker_log;
extern int stacker_focus_crop;
extern int stacker_focus_margin;
extern int stacker_hw_jpeg;
extern int stacker_hw_quality;
extern int stacker_hw_scale;
extern int stacker_hw_max_kb;
extern int stacker_trail_decay;
extern int stacker_live_auto;
extern int stacker_live_checkpoint_frames;
extern int stacker_live_snapshot;

/* shared state */
extern volatile int stacker_request;
extern volatile int stacker_busy;
extern volatile int stacker_shutdown;
extern volatile int stacker_poll_alive;
extern volatile int stacker_worker_alive;
extern volatile int stacker_progress_current;
extern volatile int stacker_progress_total;
extern volatile int stacker_state;
extern volatile int stacker_phase;
extern volatile int stacker_auto_armed;
extern char stacker_status[64];
extern char stacker_warning[64];
extern volatile int stacker_warn_level;
extern volatile int stacker_live_state;
extern volatile int stacker_live_start_request;
extern volatile int stacker_live_start_mode;
extern volatile int stacker_live_checkpoint_found;
extern volatile int stacker_live_checkpoint_count;
extern volatile int stacker_live_stop_request;
extern volatile int stacker_live_worker_alive;
extern volatile int stacker_live_shot_seq;
extern volatile int stacker_live_processed;
extern volatile int stacker_live_skipped;
extern char stacker_live_status[64];
extern char stacker_live_warning[64];
extern volatile int stacker_live_warn_level;

/* common helpers (stacker.c) */
const char* stacker_drive_letter(void);
void stacker_set_status(const char* fmt, ...);
void stacker_set_warning(int level, const char* fmt, ...);
void stacker_clear_warning(void);
void stacker_logf(const char* fmt, ...);
int stacker_wait_menu_closed(void);

/* DCIM scanning (stacker_scan.c) */
int stacker_scan_latest(stacker_frame_t* out, int max_out, int want);

/* Return up to max_out JPEGs newer than (after_folder, after_fn) in capture
 * order (oldest first).  The live worker uses this so a sequence is never
 * limited to the newest STACKER_MAX_FRAMES files. */
int stacker_scan_after(stacker_frame_t* out, int max_out,
                       int after_folder, int after_fn);

/* EXIF thumbnail decode (stacker_jpeg.c) */
int stacker_decode_thumbnail_rgb(const char* path, uint8_t** rgb, int* w, int* h);
void stacker_release_buffers(void);

/* 1/8-scale DC-only luma decode of a full JPEG, used for focus-stack
 * alignment.  `w`/`h` are the reduced dimensions, `fw`/`fh` the full JPEG
 * dimensions.  The returned luma plane must be freed with free(). */
int stacker_decode_jpeg8_luma(const char* path, uint8_t** luma,
                              int* w, int* h, int* fw, int* fh);

/* Focus-stack alignment helpers (stacker_align.c).  These are copied from
 * sharpstk's stills alignment code; modules must not link against each
 * other (PITFALLS 15.8). */
int stacker_make_ref_roi_luma(const uint8_t* luma, int w, int h, int search,
                              uint8_t** roi, int* rw, int* rh,
                              int* rx, int* ry);
uint32_t stacker_roi_gradient(const uint8_t* roi, int rw, int rh);
int stacker_align_correlation_luma(const uint8_t* luma, int w, int h,
                                   const uint8_t* ref, int rw, int rh,
                                   int rx, int ry, int search,
                                   int* dx_q8, int* dy_q8);
int stacker_align_scale_shift(int q8, int full_dim, int reduced_dim);

/* Full-size JPEG streaming blend (stacker_jpeg.c).  `*acc` is allocated on
 * the first successful frame as a packed YUV12 buffer (yuv12_bytes(), core);
 * later frames must match its dimensions.  `blended` is the number of frames
 * already accumulated.  Supports Max, Min, Average, Sum, Screen, Trails and
 * Zones.  Sum/Screen/Trails add luma and keep chroma as a running mean;
 * Trails reads `stacker_trail_decay`.  For Zones, `zone` is the vertical
 * third to keep (0=left, 1=middle, 2=right); the first frame is copied in
 * full as the fallback background. */
int stacker_process_full_jpeg(const char* path, uint8_t** acc,
                              int* acc_w, int* acc_h,
                              int blend_mode, int blended, int zone);

#ifdef FEATURE_ROM_JPEG_DECODER
/* Native IMPD decode for every streaming blend (Max, Min, Average, Sum,
 * Screen, Trails, Zones).  scale=0 means auto; max_kb caps the output
 * allocation.  For Zones, `zone` is the vertical third to keep (0=left,
 * 1=middle, 2=right); the first frame is copied in full as the fallback
 * background.  No picojpeg call is made. */
int stacker_process_full_jpeg_hw(const char* path, uint8_t** acc,
                                 int* acc_w, int* acc_h,
                                 int blend_mode, int blended, int zone,
                                 int scale, int max_kb);

/* Hardware-decoded blends.  The ROM decoder returns packed YUV12; these
 * paths convert rows to RGB as needed and never call picojpeg. */
int stacker_process_full_focus_hw(const char* path,
                                  uint8_t** best_rgb, uint8_t** best_sharp,
                                  int* best_w, int* best_h, int force,
                                  int crop_pct, int dx, int dy,
                                  int scale, int max_kb);
int stacker_process_full_fuse_hw(const char* path, uint8_t** acc,
                                 uint8_t** weight, int* acc_w, int* acc_h,
                                 int force, int total, int scale, int max_kb);
/* Retain decoded frames and combine them with a median.  Memory caps the
 * number of frames; `used` reports how many were combined. */
int stacker_process_median_hw(stacker_frame_t* frames, int n,
                              uint8_t** acc, int* acc_w, int* acc_h,
                              int scale, int max_kb, int* used);

/* Streaming hardware Robust (trimmed mean): update a per-sample sum/min/max
 * state one decoded frame at a time, then convert it to YUV12 once. */
int stacker_process_robust_hw(const char* path, uint8_t** state,
                              int* state_w, int* state_h, int* count,
                              int scale, int max_kb);
int stacker_finalize_robust_hw(uint8_t** state, int w, int h, int count,
                               uint8_t** acc);

/* Reduced luma decode for Focus alignment, using the ROM decoder at 1/4 and
 * a 2x2 average.  fw/fh are the approximate full-resolution dimensions. */
int stacker_decode_hw_luma8(const char* path, uint8_t** luma,
                            int* ow, int* oh, int* fw, int* fh);
#endif

/* Full-size focus stack: keeps the sharpest RGB pixel and an 8-bit sharpness
 * map.  The output is a centered crop; crop_pct is 100/75/50.  dx/dy are
 * full-resolution integer offsets from the reference frame. */
int stacker_process_full_focus(const char* path, uint8_t** best_rgb,
                               uint8_t** best_sharp,
                               int* best_w, int* best_h, int force,
                               int crop_pct, int dx, int dy);

/* Full-size exposure fusion (HDR fuse): accumulates a weighted average where
 * each pixel is weighted by well-exposedness and local luma contrast.  The
 * weight map is 8-bit; `total` is the number of frames expected, so weights
 * stay inside one byte.  No alignment is performed. */
int stacker_process_full_fuse(const char* path, uint8_t** acc,
                              uint8_t** weight, int* acc_w, int* acc_h,
                              int force, int total);

/* Thumbnail exposure fusion: same weights and accumulator, but the caller
 * has already decoded the small RGB image. */
int stacker_fuse_thumbnail_rgb(const uint8_t* rgb, int w, int h,
                               uint8_t** acc, uint8_t** weight,
                               int* acc_w, int* acc_h,
                               int force, int total);

/* output (stacker_bmp.c / stacker_romjpeg.c / stacker_yuv.c) */
int stacker_write_bmp(const char* path, const uint8_t* rgb, int w, int h);
int stacker_write_bmp_yuv(const char* path, const uint8_t* yuv, int w, int h);
#ifdef FEATURE_ROM_JPEG_ENCODER
int stacker_write_jpeg(const char* path, uint8_t* rgb, int w, int h,
                       uint32_t alloc_bytes);
int stacker_write_jpeg_yuv(const char* path, const uint8_t* yuv, int w, int h);
#endif

/* shared output writer (stacker_save.c) */
typedef struct
{
    char path[64];
    char path2[64];
    int use_bmp;
    int use_jpg;
    int bmp_ok;
    int jpg_ok;
} stacker_save_result_t;

/* Write the composite using the current stacker_output setting.  For RGB
 * accumulators the JPEG path may consume/alter the buffer, so BMP is written
 * first.  Returns 1 when all selected outputs were written. */
int stacker_save_composite(const char* prefix, const char* fallback,
                           uint8_t* accum, int w, int h, int acc_yuv,
                           stacker_save_result_t* result);

/* live stacking (stacker_live.c) */
int stacker_live_blend_supported(int blend);
void stacker_live_start_worker(void);
void stacker_live_toggle(void);
void stacker_live_request_finalize(void);
void stacker_live_request_stop(void);
void stacker_live_notify_shot(void);
void stacker_live_checkpoint_probe(void);

/* menu (stacker_menu.c) */
void stacker_menu_add(void);
void stacker_request_run(void);

#endif
