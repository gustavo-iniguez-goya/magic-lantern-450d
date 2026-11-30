#ifndef _dt_display_h_
#define _dt_display_h_

#include <stdint.h>

/* Results of one display-test run.  Written by the display task, read by the
 * menu status entries.  All fields are aligned ints (atomic on ARM9). */

struct dt_stats
{
    int active;
    int error;              /* 0 none, 1 menu did not close, 2 playback lost,
                             * 4 descriptor invalid, 5 no memory */
    int frames;
    int fps_x10;
    int fill_ms_x10;
    int present_ms_x10;
    int clean_ms_x10;
    int frame_ms_x10;
    int max_frame_ms;
    int base_changes[2];
    uint32_t base[2];
    uint32_t mode[2];
    int w;
    int h;
    int stride;
    int hold_done;
    int hold_diff;
    int hold_samples;
    int hold_base_changed;
    int fast;
    int last_key;
};

int dt_display_run(int fps, int duration_ms, int planes, int upload,
                   int cacheable, int hold, int fast);
void dt_display_request_stop(void);
void dt_display_note_key(int key);
const struct dt_stats *dt_display_stats(void);

#endif
