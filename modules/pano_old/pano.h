/**
 * pano - panorama capture assistant.
 *
 * Shutter-driven capture helper for horizontal panoramas.  It decodes the
 * EXIF thumbnail of each new still, extracts a sparse edge mask and draws the
 * previous frame's edges as a ghost in LiveView.  Stitching itself is left to
 * Hugin / PTGui / ICE.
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
#include <zebra.h>
#include <string.h>

#define PANO_MAX_PATH               128
#define PANO_MAX_NAME               32
#define PANO_MAX_THUMB_W            256
#define PANO_MAX_THUMB_H            192
#define PANO_MAX_THUMB_PIXELS       (PANO_MAX_THUMB_W * PANO_MAX_THUMB_H)
#define PANO_HW_MAX_W               1024
#define PANO_HW_MAX_H               768
#define PANO_HW_MAX_PIXELS          (PANO_HW_MAX_W * PANO_HW_MAX_H)
#define PANO_HEADER_BUF_SIZE        (96 * 1024)
#define PANO_MAX_THUMB_JPEG         (128 * 1024)

/* Downsampled luma kept for the optional faint fill.  The BMP overlay is
 * effectively 720x240, so a sparse stipple does not need the full source
 * resolution. */
#define PANO_FILL_MAX_W             256
#define PANO_FILL_MAX_H             192

#define PANO_DETAIL_SPARSE          0
#define PANO_DETAIL_NORMAL          1
#define PANO_DETAIL_DENSE           2
#define PANO_DETAIL_COUNT           3

#define PANO_STYLE_THIN             0
#define PANO_STYLE_BLOCKS           1
#define PANO_STYLE_COUNT            2

#define PANO_FILL_OFF               0
#define PANO_FILL_FAINT             1
#define PANO_FILL_NORMAL            2
#define PANO_FILL_COUNT             3

#define PANO_STATE_OFF              0
#define PANO_STATE_ARMED            1
#define PANO_STATE_WAIT_FILE        2
#define PANO_STATE_DECODE           3
#define PANO_STATE_GHOST_READY      4
#define PANO_STATE_ERROR            5

#define PANO_DIR_LR                 0
#define PANO_DIR_RL                 1

/* pano.overlap is an index into this table. */
#define PANO_OVERLAP_COUNT          4
extern const int pano_overlap_values[];

typedef struct
{
    uint8_t* edge;      /* 1 bpp edge mask, w*h bits */
    uint8_t* luma;      /* 8 bpp crop for the optional fill, lw*lh */
    int w;
    int h;
    int lw;
    int lh;
} pano_frame_t;

/* config */
extern int pano_enabled;
extern int pano_overlap;
extern int pano_direction;
extern int pano_ghost;
extern int pano_detail;
extern int pano_style;
extern int pano_fill;
extern int pano_log;
extern int pano_hw_jpeg;
extern int pano_hw_max_kb;

/* shared state */
extern volatile int pano_state;
extern volatile int pano_frame_count;
extern volatile int pano_shutdown;
extern char pano_status[64];
extern char pano_warning[64];
extern volatile int pano_warn_level;

/* pano_jpeg.c */
int pano_frame_load(const char* path, pano_frame_t* frame);
void pano_frame_free(pano_frame_t* frame);
void pano_jpeg_release_buffers(void);

/* pano_draw.c */
int pano_draw_ghost(const pano_frame_t* frame, int overlap, int direction,
                    int force);
void pano_draw_restore(void);
void pano_draw_discard(void);
void pano_draw_status(const char* text);

/* pano_config.c */
int pano_overlap_percent(void);
const char* pano_drive_letter(void);
void pano_logf(const char* fmt, ...);
void pano_set_warning(int level, const char* fmt, ...);
int pano_wait_menu_closed(void);
void pano_sidecar_append(const char* frame_path, const char* name, int index);
void pano_sidecar_finish(void);
int pano_scan_current(char* path, int path_len,
                      char* name, int name_len, int* fn);
int pano_scan_newest(char* path, int path_len,
                     char* name, int name_len, int* fn);
const char* pano_safe_prefix(void);
void pano_build_path(const char* dir, const char* prefix, int fn,
                     const char* ext, char* path, int len);
int pano_wait_stable(const char* path);
int pano_wait_candidate(const char* jpg, const char* cr2,
                        char* chosen, int chosen_len);
void pano_copy_dirname(const char* path, char* out, int out_len);

/* pano.c */
void pano_request_reset(void);

/* pano_menus.c */
void pano_menu_add(void);

#endif
