#ifndef _boot_log_h_
#define _boot_log_h_

/* Crash-surviving boot trace, enabled by the hidden magic.cfg flag
 * "debug.bootlog=1" (Debug -> Boot log, default Off).  Writes synchronously
 * to B:/ML/LOGS/BOOT.LOG. */
void boot_log_init(void);
void boot_log(const char* fmt, ...);

/* Debug -> Boot log binds to this; the config default is 0 (Off). */
extern int boot_log_on;

/* Buffer a memory error from allocator/memcheck context.  This must not do
 * file I/O: memcheck can run while mem_sem is held.  boot_log_flush() writes
 * it from a safe context. */
void boot_log_mem_error(const char* msg);

/* Same, for allocator-side failures (shoot alloc/free timeouts), formatted. */
void boot_log_alloc_error(const char* fmt, ...);

void boot_log_flush(void);

#endif
