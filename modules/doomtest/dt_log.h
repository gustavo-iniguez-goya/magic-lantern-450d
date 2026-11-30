#ifndef _dt_log_h_
#define _dt_log_h_

/* Buffered diagnostics log for the doomtest module.
 * The UI and display tasks only append to RAM; a low-priority task writes
 * the buffer to the card once the menu is closed. */

void dt_logf(const char *fmt, ...);
void dt_log_flush_async(void);
void dt_log_wait(void);
void dt_log_reset(void);

#endif
