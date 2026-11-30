#ifndef _statusbar_h_
#define _statusbar_h_

/*
 * Shared photo-mode status strip.
 *
 * src/statusbar.c owns the state (transient notice, persistent error line,
 * fullscreen suppression) and drives the port renderer.  All framebuffer,
 * font and palette handling is port-specific; on the 450D it lives in
 * platform/450D.110/interval_bar.c behind interval_bar_port_step().
 *
 * The intervalometer countdown text is produced by interval.c through
 * statusbar_interval_text(), so the intervalometer state stays private there.
 *
 * On ports without FEATURE_INTERVALOMETER (or without CONFIG_450D) all
 * functions are no-ops, so modules can call them unconditionally.
 * See PITFALLS 3A for the strip rules.
 */

/* Generic photo-mode status-line message.  duration_ms <= 0 means "until
 * replaced or cleared". */
void statusbar_message(const char* msg, int duration_ms);
void statusbar_clear(void);

/* Persistent red error/warning line.  It has priority over the intervalometer
 * countdown and ordinary notices.  Pass NULL to clear. */
void statusbar_error_msg(const char* msg);
void statusbar_error_clear(void);

/* Draw/refresh the strip.  Called by the intervalometer task and the GUI task
 * after Canon has drawn its screen. */
void intervalometer_statusbar_step(int force);

/* Ask the strip to stay hidden while a fullscreen page draws.  The
 * suppression expires after ~2 s unless refreshed. */
void interval_statusbar_suppress(int suppress);

/* Implemented by shoot.c: build the intervalometer label.
 *
 * Returns 1 when the intervalometer wants the strip visible, 0 otherwise.
 * When buf is non-NULL and size > 0 it is filled with the label.  buf == NULL
 * is a visibility-only query. */
int statusbar_interval_text(char* buf, int size);

#endif
