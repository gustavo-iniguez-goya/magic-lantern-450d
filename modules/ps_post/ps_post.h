/**
 * ps_post - apply a Picture Style-like look to an existing JPEG.
 *
 * First milestone: JPEG only.  The style model is a 1D tone curve, channel
 * gains, saturation, optional monochrome and an unsharp-mask sharpness step.
 * No 3D LUT and no CR2 decoding yet.
 */

#ifndef _ps_post_h_
#define _ps_post_h_

#include <stdint.h>

#define PS_MAX_USER_STYLES     32
#define PS_MAX_STYLES          PS_MAX_USER_STYLES
#define PS_NAME_LEN            32
#define PS_CODE_LEN            8
#define PS_STYLE_FILE_MAX      1024

/* Output buffer tail.  A full L-size 450D JPEG is normally below 4 MB and
 * 18.2 MB YUV12 + 4 MB tail is the measured 22.4 MB allocation that works on
 * this port.  A larger output fails cleanly instead of risking the heap. */
#define PS_JPEG_MAX (4u * 1024u * 1024u)

/* Sanity limits for decoded JPEG dimensions. */
#define PS_MAX_W 6000
#define PS_MAX_H 4000

typedef struct
{
    const char *name;
    const char *code;          /* short filename suffix, max 4 chars */

    /* Output values at input 0, 64, 128, 192, 255.  Interpolated to a
     * 256-entry LUT at run time. */
    uint8_t curve[5];

    int16_t r_gain;            /* Q8: 256 = 1.0 */
    int16_t g_gain;
    int16_t b_gain;

    int16_t saturation;        /* Q8: 256 = 1.0, 0 = monochrome */

    int16_t vibrance;          /* Q8: 0 = neutral, -256..256 */
    uint8_t split_balance;     /* 0..255, 128 = neutral midpoint */
    int8_t split_shadow[3];    /* signed RGB offsets, -64..64 */
    int8_t split_high[3];      /* signed RGB offsets, -64..64 */

    uint8_t sharpness;         /* 0..7, mapped to unsharp amount */
    uint8_t sharp_threshold;   /* 0..255 luma delta below which sharpening is skipped */

    uint8_t mono;
    int16_t mono_r;            /* Q8 weights, 0..256, sum about 256 */
    int16_t mono_g;
    int16_t mono_b;
    int8_t mono_tone[3];       /* signed RGB tint, -64..64, applied with luma */

    /* Camera settings applied when the style is selected.  -1 = leave the
     * camera alone.  These are not part of the JPEG maths. */
    int16_t wb_mode;           /* -1 none, 0 auto, 1 sunny, 2 cloudy,
                                  3 tungsten, 4 fluorescent, 5 flash,
                                  6 custom, 8 shade, 9 kelvin */
    int16_t wb_kelvin;         /* 2500..10000 when wb_mode = 9 */
    int8_t wb_gm;              /* white-balance shift, WB_SHIFT_MIN..MAX */
    int8_t wb_ba;
    int16_t wb_gain_r;         /* custom WB gains, stored only on 450D */
    int16_t wb_gain_g;
    int16_t wb_gain_b;
    int16_t iso;               /* -1 none, 0 auto, 100..1600 */
} ps_style_t;

/* YUV style context shared with the capture hook.  Built once per image by
 * ps_yuv_build(); the fast post path and ps_cap_word() both use it. */
typedef struct
{
    int32_t m[9];          /* Q12: Y',Cb',Cr' from Y,Cb,Cr */
    int32_t mono_row[3];   /* Q12: weighted mono value from Y,Cb,Cr */
    uint8_t curve[5];
    int sat;
    int mono;
    int vib;
    int split;
    int ident;
    int sharp_thr;
    int tone;
    int tone_y, tone_cb, tone_cr;
    int sh_y, sh_cb, sh_cr;
    int hi_y, hi_cb, hi_cr;
} ps_yuv_ctx;

void ps_yuv_build(ps_yuv_ctx *c, const ps_style_t *st);

/* LUTs owned by ps_post_capture.c; shared with the fast post path. */
extern uint16_t ps_cap_vib_lut[256];
extern uint16_t ps_cap_ws_lut[256];
extern uint16_t ps_cap_wh_lut[256];
extern uint8_t ps_cap_curve_lut[256];
extern int16_t ps_cap_split_y[256];

/* Post-processing model: 0 = RGB (matches the PC editor), 1 = YUV fast
 * (matches the capture hook).  Scale: 0 = auto, 1 = 1/2, 2 = 1/4. */
extern int ps_post_model;
extern int ps_post_scale;

/* Internal Standard-like default.  Used for parsing fields missing from old
 * .PST files and as the starting point for the in-camera editor.  It is not
 * listed in the Style menu. */
const ps_style_t *ps_default_style(void);

/* Precompute per-style grading tables.  Divisions happen here, once, not in
 * the per-pixel loops (PITFALLS 3.21). */
void ps_build_vibrance_lut(int vibrance, uint16_t lut[256]);
void ps_build_split_luts(int balance, uint16_t shadow[256],
                         uint16_t highlight[256]);

/* Precompute the split-toning result as a signed per-channel delta indexed by
 * luma.  The post path then adds one LUT value per channel instead of doing
 * the shadow/highlight multiply per pixel. */
void ps_build_split_delta(const ps_style_t *style, int16_t lut[3][256]);

/* Current style index, defined by the CONFIG_INT in ps_post.c. */
extern int ps_style_idx;
extern int ps_hw_jpeg;
extern int ps_hw_max_kb;

/* Elapsed milliseconds of the last Apply to last JPEG run. */
extern uint32_t ps_last_apply_ms;

/* Flush the capture hook's per-shot log line from a safe task. */
void ps_capture_log_flush(void);

/* Auto post: style each new JPEG after it is written. */
extern int ps_auto_post;
extern volatile int ps_auto_pending;
void ps_capture_refresh_install(void);

/* Post output: replace the source JPEG instead of writing DCIM/PSTYLE. */
extern int ps_overwrite_src;

/* Refresh Canon's FC catalog / RSC thumbnail after an overwrite. */
extern int ps_refresh_index;

/* Re-scan one DCF still in Canon's FC catalog and drop its RSC thumbnail
 * cache item.  Returns 1 when the path was a DCF still and the refresh was
 * attempted, 0 otherwise.  The two ROM return codes are left in the
 * ps_refresh_* variables for the status line. */
int ps_refresh_canon_path(const char *path);
extern int ps_refresh_rescan_rc;
extern int ps_refresh_rsc_rc;

/* Full-screen progress page. */
extern int ps_progress_screen;
void ps_overlay_init(void);
void ps_overlay_deinit(void);
void ps_overlay_show(const ps_style_t *style);
void ps_overlay_stage(const char *stage);
void ps_overlay_hide(void);
int ps_overlay_active(void);

/* Status bar helper: suppressed while the progress page is active. */
void ps_statusbar(const char *msg, int duration);

/* Loaded user styles.  The name/code pointers point into the static buffers
 * owned by ps_post_store.c. */
extern ps_style_t ps_user_styles[PS_MAX_USER_STYLES];
extern int ps_user_style_count;
extern int ps_style_load_skipped;

/* Loaded user styles only; no compiled built-in list. */
int ps_total_style_count(void);
const ps_style_t *ps_style_get(int index);

/* Load all *.PST files from B:/ML/PSTYLES.  Returns the number of user styles
 * loaded, or a negative error.  Safe to call repeatedly. */
int ps_styles_load(void);

/* Save a style as B:/ML/PSTYLES/<code>.PST.  Returns 0 on success. */
int ps_style_save(const ps_style_t *style);

/* Delete one user style by user index (0..ps_user_style_count-1). */
int ps_style_delete_user(int user_index);

/* Rebuild the dynamic style choice list and clamp ps_style_idx. */
void ps_styles_refresh_menu(void);

/* Select a style by combined index; clamps and refreshes the menu. */
void ps_set_style_index(int index);

/* Capture hook state changed: apply or restore camera WB/ISO. */
void ps_cam_hook_changed(void);

/* Apply the currently selected style to the newest JPEG (menu/task entry). */
void ps_apply_task(int arg);

/* Add the style editor menu (called from ps_post_init). */
void ps_editor_init(void);

/* Set by the module on deinit; long jobs check it between MCU rows. */
extern volatile int ps_post_cancel;

/* Last source file size seen by ps_process_jpeg(), for logging. */
extern uint32_t ps_last_src_size;

/* Human-readable name for a ps_process_jpeg() error. */
const char *ps_error_name(int code);

/* Append a line to B:/ML/LOGS/PSTYLE.LOG when logging is enabled. */
void ps_log(const char *fmt, ...);

void ps_build_curve(const ps_style_t *style, uint8_t curve[256]);
void ps_sharpen_yuv(uint8_t *yuv, int w, int h, int amount, int threshold);

/* Process one JPEG and write a new JPEG to B:/DCIM/PSTYLE.
 * Returns 0 on success, negative on error.  On success out_path receives the
 * written file name. */
int ps_process_jpeg(const char *path, const ps_style_t *style,
                    char *out_path, int out_len);

/* Find the newest .JPG in the DCIM/NNNNCANON folders.  Returns 1 on success. */
int ps_scan_newest_jpeg(char *path, int path_len);

#endif
