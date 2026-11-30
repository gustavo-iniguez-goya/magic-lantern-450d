#ifndef _interval_h_
#define _interval_h_

#include <features.h>

/* The feature exists when the port builds the intervalometer.  The progress
 * and cancel entry points are part of the same implementation. */
#ifdef FEATURE_INTERVALOMETER
#define FEATURE_INTERVAL_PROGRESS
#define FEATURE_INTERVAL_CANCEL
#endif

#define INTERVAL_TRIGGER_LEAVE_MENU   0
#define INTERVAL_TRIGGER_HALF_SHUTTER 1
#define INTERVAL_TRIGGER_TAKE_PIC     2

/* Snapshot of the intervalometer state for status/progress displays.
 * shots_remaining < 0 means unlimited (interval.stop.after == 0);
 * eta_seconds < 0 means unknown/unlimited. */
struct interval_progress
{
    int enabled;
    int running;
    int trigger;
    int shots;
    int shots_total;
    int shots_remaining;
    int next_shot_in;
    int eta_seconds;
};

/*
 * Phase 2: the state machine lives here.  shoot.c keeps the menu tree and the
 * actual capture; it calls interval_tick(), interval_wait_for_shot() and
 * interval_shot_finished().
 */
extern int interval_enabled;
extern int interval_trigger;
extern int interval_time;
extern int interval_adaptive;
extern int interval_margin;
extern int interval_start_time;
extern int interval_stop_after;
extern int interval_scripts;

extern int intervalometer_running;
extern int intervalometer_pictures_taken;
extern int intervalometer_next_shot_time;

int is_intervalometer_enabled(void);
int is_intervalometer_running(void);
int get_interval_count(void);
int get_interval_time(void);
void set_interval_time(int seconds);
int get_interval_progress(struct interval_progress *out);
void intervalometer_stop(void);
void intervalometer_cancel(void);
void interval_create_script(int f0);

/* Phase 2 state machine: the shooting loop only performs the actual capture. */
void interval_tick(void);
void interval_auto_start(void);
void interval_note_picture_taken(void);
int interval_prepare_shot(void);
void interval_shot_finished(int canceled, int shots, int dt);
int interval_wait_for_shot(void);
void interval_idle_reset(void);

/* Status-line notices, shared by the interval state machine. */
void interval_bar_message(const char *msg, int duration_ms);
void interval_bar_clear_message(void);

#endif
