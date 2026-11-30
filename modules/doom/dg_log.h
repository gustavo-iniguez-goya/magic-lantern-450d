#ifndef _DG_LOG_H_
#define _DG_LOG_H_

void dg_logf(const char *fmt, ...);
void dg_log_flush_async(void);
void dg_log_wait(void);
void dg_log_reset(void);

#endif
