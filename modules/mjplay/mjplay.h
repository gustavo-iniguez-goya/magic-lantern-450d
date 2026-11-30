/**
 * mjplay - MJPEG AVI player for the 450D.
 *
 * Reads an MJPEG AVI, decodes its 00dc JPEG frames with the ROM decoder,
 * renders them to the playback canvas and presents them on the Vram
 * descriptors.  Video only; 01wb audio chunks are skipped.
 */

#ifndef _mjplay_h_
#define _mjplay_h_

#include <dryos.h>
#include <stdint.h>

#define MJPLAY_MAX_PATH         128
#define MJPLAY_MAX_AVI          16
#define MJPLAY_MAX_JPEG         (2 * 1024 * 1024)
#define MJPLAY_JPEG_SLACK       512
#define MJPLAY_JPEG_ALIGN       32
#define MJPLAY_CANVAS_W         720
#define MJPLAY_CANVAS_H         240
#define MJPLAY_CANVAS_STRIDE    (MJPLAY_CANVAS_W * 3 / 2)
#define MJPLAY_CANVAS_BYTES     (MJPLAY_CANVAS_STRIDE * MJPLAY_CANVAS_H)

typedef struct
{
    char name[32];
    char path[MJPLAY_MAX_PATH];
    uint32_t size;
} mjplay_avi_file_t;

typedef struct
{
    FILE* fd;
    uint32_t pos;
    uint32_t file_size;
    int fps;
    int total_frames;
    uint32_t max_frame;
    uint32_t movi_pos;
    uint32_t* frame_pos;
    int index_count;
} mjplay_avi_t;

typedef struct
{
    int x_group;
    int y;
    int groups;
    int rows;
} mjplay_rect_t;

/* mjplay_avi.c */
int mjplay_scan_avi_files(mjplay_avi_file_t* out, int max_out);
int mjplay_avi_open(const char* path, mjplay_avi_t* avi);
int mjplay_avi_next(mjplay_avi_t* avi, uint8_t* buf, uint32_t cap,
                    uint32_t* out_size);
int mjplay_avi_skip(mjplay_avi_t* avi);
int mjplay_avi_seek(mjplay_avi_t* avi, int frame);
void mjplay_avi_close(mjplay_avi_t* avi);

/* mjplay_display.c */
void mjplay_canvas_black(uint8_t* canvas);
int mjplay_render(uint8_t* canvas, const uint8_t* yuv, int w, int h,
                  int stride, int target_w, mjplay_rect_t* rect);
int mjplay_present(const uint8_t* canvas, const mjplay_rect_t* rect);

/* mjplay.c */
void mjplay_start_path(const char* path);

/* mjplay_fileman.c */
void mjplay_fileman_register(void);

#endif
