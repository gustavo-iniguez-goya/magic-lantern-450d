/**
 * mjtest - MJPEG playback feasibility benchmark.
 *
 * Reads one MJPEG AVI, decodes its 00dc JPEG frames with the ROM decoder,
 * renders them to the 720x240 playback canvas and presents them on the Vram
 * descriptors.  Logs decode, render, present and total frame times.
 */

#ifndef _mjtest_h_
#define _mjtest_h_

#include <dryos.h>
#include <stdint.h>

#define MJTEST_MAX_PATH         128
#define MJTEST_MAX_AVI          16
#define MJTEST_MAX_JPEG         (2 * 1024 * 1024)
#define MJTEST_JPEG_SLACK       512
#define MJTEST_JPEG_ALIGN       32
#define MJTEST_CANVAS_W         720
#define MJTEST_CANVAS_H         240
#define MJTEST_CANVAS_STRIDE    (MJTEST_CANVAS_W * 3 / 2)
#define MJTEST_CANVAS_BYTES     (MJTEST_CANVAS_STRIDE * MJTEST_CANVAS_H)

typedef struct
{
    char name[32];
    char path[MJTEST_MAX_PATH];
    uint32_t size;
} mjtest_avi_file_t;

typedef struct
{
    FILE* fd;
    uint32_t pos;
    uint32_t file_size;
    int fps;
    uint32_t max_frame;
} mjtest_avi_t;

typedef struct
{
    int x_group;
    int y;
    int groups;
    int rows;
} mjtest_rect_t;

/* mjtest_avi.c */
int mjtest_scan_avi_files(mjtest_avi_file_t* out, int max_out);
int mjtest_avi_open(const char* path, mjtest_avi_t* avi);
int mjtest_avi_next(mjtest_avi_t* avi, uint8_t* buf, uint32_t cap,
                    uint32_t* out_size);
void mjtest_avi_close(mjtest_avi_t* avi);

/* mjtest_display.c */
void mjtest_canvas_black(uint8_t* canvas);
int mjtest_render(uint8_t* canvas, const uint8_t* yuv, int w, int h,
                  int stride, int target_w, mjtest_rect_t* rect);
int mjtest_present(const uint8_t* canvas, const mjtest_rect_t* rect);

#endif
