#ifndef _intprog_h_
#define _intprog_h_

#include <stdint.h>
#include "shoot.h"

/*
 * The progress/cancel API lives in src/interval.c.  A port without
 * FEATURE_INTERVALOMETER cannot provide the page; fail the module build with
 * a clear message instead of linking against missing symbols.
 */
#if !defined(FEATURE_INTERVAL_PROGRESS)
#error "intprog requires the interval progress API (FEATURE_INTERVAL_PROGRESS)"
#endif

/* Optional core integrations with no-op fallbacks. */
void ip_config_save_defer(int defer);
int ip_config_save_in_progress(void);
unsigned int ip_config_save_done_ms(void);

/* Keep the progress page active or hide it.  p may be NULL when show == 0. */
void ip_draw_update(const struct interval_progress *p, int show);

/* Release Canon's front-buffer gate and leave the page. */
void ip_draw_deactivate(void);

/* Force a full page render on the next update (after a display wake). */
void ip_draw_refresh(void);

/* Free the offscreen page after the worker task is gone. */
void ip_draw_free(void);

int ip_draw_active(void);
int ip_draw_alloc_failed(void);
int ip_draw_cache_valid(void);
int ip_draw_active_ms(void);

/* Short status text for the module menu. */
void ip_draw_status_text(char *buf, int size);

/* Color settings are stored as indices into the module's fixed color table. */
enum
{
    IP_COL_BLACK = 0,
    IP_COL_WHITE,
    IP_COL_RED,
    IP_COL_GREEN,
    IP_COL_BLUE,
    IP_COL_CYAN,
    IP_COL_MAGENTA,
    IP_COL_YELLOW,
    IP_COL_ORANGE,
    IP_COL_DARK_GRAY,
    IP_COL_GRAY,
    IP_COL_LIGHT_GRAY,
    IP_COLOR_COUNT
};

extern int ip_color_bg;
extern int ip_color_values;
extern int ip_color_labels;
extern int ip_color_bars;
extern int ip_color_text;
extern int ip_battery;

/* Name of the configured cancel key ("PRINT", "SET", ...). */
const char *ip_cancel_key_name(void);

/* Diagnostic log (B:/ML/LOGS/INTPROG.LOG). */
extern int ip_log;
void ip_log_init(void);
void ip_log_shutdown(void);
void ip_logf(const char *fmt, ...);

#endif
