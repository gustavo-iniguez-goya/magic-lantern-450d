/**
 * pano - multi-frame panorama merge.
 *
 * Decodes the newest 2-6 JPEGs, measures the overlaps, composites a
 * reduced-resolution panorama and writes JPEG/BMP.  This is a proof image,
 * not a replacement for a PC stitcher: no lens correction or horizon roll.
 */

#ifndef _pano_h_
#define _pano_h_

#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <property.h>
#include <shoot.h>
#include <fio-ml.h>
#include <fileprefix.h>
#include <lens.h>
#include <propvalues.h>
#include <gui-common.h>
#include <statusbar.h>
#include <beep.h>
#include <string.h>

#define P2_MAX_PATH                 128
#define P2_MAX_NAME                 32
#define P2_MAX_JPEG_BYTES           (32 * 1024 * 1024)
#define P2_MAX_DIM                  4096
#define P2_MAX_CANVAS_DIM           8192
#define P2_MAX_FRAMES               6
#define P2_MIN_FRAMES               2
#define P2_MAX_SCAN                 16
#define P2_FIO_SLACK                1024
#define P2_FIO_ALIGN                32
#define P2_ALLOC_PAD                64
#define P2_ROM_MAX_KB               4096
#define P2_ROM_MAX_KB_HALF          8192

#define P2_SCALE_HALF               2
#define P2_SCALE_QUARTER            4
#define P2_SCALE_EIGHTH             8
#define P2_SCALE_HALF_SHIFT         1
#define P2_SCALE_QUARTER_SHIFT      2
#define P2_SCALE_EIGHTH_SHIFT       3
#define P2_SHUTDOWN_CHECK_MASK      0x3F

#define P2_PI                       3.14159265f
#define P2_SAD_MAX                  0xFFFFFFFFu
#define P2_ALPHA_SCALE              256
#define P2_ALPHA_ROUND              128
#define P2_ALPHA_SHIFT              8

/* Canon EOS 450D APS-C sensor width.  Only used to turn the lens focal
 * length into pixels; verify with a known lens before trusting a large pan. */
#define P2_SENSOR_WIDTH_MM          22.3f
#define P2_SENSOR_HEIGHT_UM         14900
#define P2_SENSOR_ACCEPT_MIN_UM     5000
#define P2_SENSOR_ACCEPT_MAX_UM     60000
#define P2_SENSOR_PLAUSIBLE_MIN_UM  15000
#define P2_SENSOR_PLAUSIBLE_MAX_UM  30000
#define P2_META_SIZE_TOL_DIV        50      /* 2% dimension tolerance */
#define P2_FOCAL_MAX_MM             500
#define P2_FIXED_ONE                65536

/* Memory planning.  The 450D shoot pool is about 27 MB free after the
 * module relocation block and the loaded module set; the old 46 MB figure
 * was theoretical.  A 3 MB safety margin leaves 31 MB for the live image
 * set.  Six 1/2 frames alone are 26.1 MB and the canvas needs another
 * ~9 MB, so 5-6 frames are capped to 1/4; 1/2 remains for 2-4 frames.
 * Every pano buffer stays out of the srm pool: srm returns the uncacheable
 * alias and, with memcheck's 16-byte header zone, the header shares a cache
 * line with the payload ("ID Error ... srm ... yuv12.c:20", refused free,
 * leak). */
#define P2_SHOOT_BUDGET_BYTES       (31 * 1024 * 1024)
#define P2_MEM_MARGIN_BYTES         (2 * 1024 * 1024)
#define P2_MODULE_HEADROOM_BYTES    (1 * 1024 * 1024)
#define P2_SRM_MIN_ALLOC_BYTES      (20 * 1024 * 1024)
#define P2_EST_FILE_BYTES           (6 * 1024 * 1024)
#define P2_JPEG_TAIL_BYTES          (12 * 1024 * 1024)
#define P2_RGB_HEADROOM             64

/* Module error codes.  Keep them below -1000 so they cannot collide with
 * picojpeg (-10 - status) or the ROM decoder's small negative codes. */
#define P2_ERR_ARG                  (-1001)
#define P2_ERR_SIZE                 (-1002)
#define P2_ERR_TOO_LARGE            (-1003)
#define P2_ERR_READ                 (-1004)
#define P2_ERR_OPEN                 (-1005)
#define P2_ERR_SHORT_READ           (-1006)
#define P2_ERR_JPEG_LAYOUT          (-1007)
#define P2_ERR_JPEG_TRUNCATED       (-1008)
#define P2_ERR_NO_MEMORY            (-1009)
#define P2_ERR_CANCELLED            (-1010)
#define P2_ERR_ROM_NOT_BUILT        (-1011)
#define P2_ERR_SCAN_DIR             (-1012)
#define P2_ERR_SCAN_OPEN            (-1013)
#define P2_ERR_SCAN_PATH            (-1014)
#define P2_ERR_OUTPUT_PATH          (-1015)
#define P2_ERR_SIZE_MISMATCH        (-1016)
#define P2_ERR_CANVAS               (-1017)
#define P2_ERR_NO_FOCAL             (-1018)
#define P2_ERR_NO_OVERLAP           (-1019)
#define P2_ERR_EXIF_ABI             (-1020)

/* picojpeg statuses are reported as -10 - pjpeg_status. */
#define P2_ERR_JPEG_BASE            (-10)
#define P2_ERR_JPEG(status)         (P2_ERR_JPEG_BASE - (int)(status))

#define P2_OVERLAP_COUNT            7
extern const int pano_overlap_values[];

#define P2_QUALITY_QUARTER          0   /* 1/4 scale, about 0.8 MP at L */
#define P2_QUALITY_EIGHTH           1   /* 1/8 scale, about 0.2 MP at L */
#define P2_QUALITY_HALF             2   /* 1/2 scale, about 3 MP at L */
#define P2_QUALITY_COUNT            3

#define P2_OUTPUT_JPEG              0
#define P2_OUTPUT_BMP               1
#define P2_OUTPUT_BOTH              2
#define P2_OUTPUT_COUNT             3

#define P2_DECODER_AUTO             0
#define P2_DECODER_PICO             1
#define P2_DECODER_ROM              2
#define P2_DECODER_COUNT            3

#define P2_DIR_LR                   0
#define P2_DIR_RL                   1
#define P2_DIR_UP_DOWN              2
#define P2_DIR_DOWN_UP              3
#define P2_DIR_COUNT                4

#define P2_MODEL_TRANSLATION        0
#define P2_MODEL_CYLINDRICAL        1
#define P2_MODEL_COUNT              2

/* Translation-only parallax choice.  Background keeps the far scene aligned;
 * Foreground keeps the old whole-image result that favours near, higher
 * contrast objects. */
#define P2_PLANE_BACKGROUND         0
#define P2_PLANE_FOREGROUND         1
#define P2_PLANE_COUNT              2

#define P2_SEAM_FULL                0
#define P2_SEAM_AUTO                1
#define P2_SEAM_COUNT               2

#define P2_CROP_OFF                 0
#define P2_CROP_AUTO                1
#define P2_CROP_COUNT               2

#define P2_MIN_OVERLAP_PCT          15
#define P2_MIN_OVERLAP_PX           16
#define P2_SEAM_MARGIN_PCT          4
#define P2_SEAM_FEATHER_PCT         4

#define P2_FMT_RGB                  0
#define P2_FMT_YUV12                1

typedef struct
{
    uint8_t* rgb;   /* RGB24 when fmt=P2_FMT_RGB; packed YUV12 when YUV12 */
    int w;
    int h;
    int stride;     /* bytes per row for YUV12 (w4 * 3/2); 0 for RGB */
    int fmt;        /* P2_FMT_* */
    int top;        /* first visible YUV row after an Auto crop */
} pano_image_t;

typedef struct
{
    int model;
    int frames;
    int dx;
    int dy;
    int theta_mdeg;
    int seam_x;     /* seam column; seam row for a vertical pan */
    int match_pct;
    int vertical;   /* 1 when the main axis is Y */
} pano_geom_t;

/* One frame's EXIF metadata, collected before decoding.  The scan order is
 * newest first, so the first valid record is the reference. */
typedef struct
{
    int ok;             /* pixel dimensions are usable */
    int pixel_w;
    int pixel_h;
    int orientation;    /* EXIF Orientation, 0 if absent */
    int focal_mm;
    int sensor_um;
} pano_meta_t;

/* config */
extern int pano_overlap;
extern int pano_direction;
extern int pano_model;
extern int pano_seam;
extern int pano_crop;
extern int pano_frames;
extern int pano_focal_mm;
extern int pano_quality;
extern int pano_output;
extern int pano_decoder;
extern int pano_align;
extern int pano_plane;
extern int pano_log;

/* shared state */
extern int pano_exif_focal_mm;
extern int pano_exif_sensor_um;
extern int pano_exif_orientation;
extern int pano_exif_pixel_w;
extern int pano_exif_pixel_h;
extern volatile int pano_shutdown;
extern volatile int pano_busy;
extern char pano_status[64];
extern char pano_warning[64];
extern volatile int pano_warn_level;

/* pano_config.c */
int pano_overlap_percent(void);
int pano_frame_count(void);
int pano_direction_vertical(void);
int pano_direction_reversed(void);
int pano_effective_focal_mm(void);
int pano_effective_sensor_um(void);
int pano_collect_exif_meta(char paths[P2_MAX_FRAMES][P2_MAX_PATH],
                            char names[P2_MAX_FRAMES][P2_MAX_NAME],
                            int count, pano_meta_t* metas);
const char* pano_drive_letter(void);
void pano_logf(const char* fmt, ...);
void pano_log_flush(void);
void pano_set_warning(int level, const char* fmt, ...);
int pano_wait_menu_closed(void);
int pano_scan_last(int want,
                    char paths[P2_MAX_FRAMES][P2_MAX_PATH],
                    char names[P2_MAX_FRAMES][P2_MAX_NAME]);
int pano_output_path(const char* source_path, const char* ext,
                      char* out, int out_len);

/* pano_jpeg.c */
int pano_decode(const char* path, int scale, int orientation,
                 pano_image_t* img);
int pano_rotate_frame(pano_image_t* img, int orientation);
void pano_image_free(pano_image_t* img);
void* pano_rgb_alloc(size_t bytes, const char* what);
void* pano_cpu_alloc(size_t bytes, const char* what);
void pano_rgb_free(void* p);
const char* pano_decoder_name(void);
int pano_decoder_available(void);
int pano_decoder_is_rom(void);

/* pano_stitch.c */
int pano_stitch(const pano_image_t* frames, int count,
                 int model, int overlap_percent, int refine,
                 int focal_mm, int sensor_um, int seam_mode, int crop_mode,
                 int vertical, pano_image_t* out, pano_geom_t* geom);
int pano_write_jpeg(const char* path, pano_image_t* img);
int pano_write_bmp(const char* path, const pano_image_t* img);

/* pano.c */
void pano_request_stitch(void);

/* pano_menus.c */
void pano_menu_add(void);

#endif
