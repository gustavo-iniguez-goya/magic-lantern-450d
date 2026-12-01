/* Crash-surviving boot trace.
 *
 * Enabled only by the hidden config flag "debug.bootlog=1" in ML/magic.cfg.
 * Each line is written synchronously and the file is closed, so the last
 * completed line survives a camera freeze or battery pull.
 *
 * Do not call boot_log() from memcheck/allocator context (mem_sem held): the
 * FIO path can allocate.  Use boot_log_mem_error() there and flush later.
 */

#include "boot-log.h"

#include <dryos.h>
#include <fio-ml.h>
#include <config.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#define BOOT_LOG_PATH       "B:/ML/LOGS/BOOT.LOG"
#define BOOT_LOG_OLD        "B:/ML/LOGS/BOOT.OLD"
#define BOOT_LOG_FALLBACK   "ML/BOOT.LOG"
#define BOOT_LOG_FALLBACK2  "B:/BOOT.LOG"
#define BOOT_LOG_LINE       384
#define BOOT_LOG_ROTATE     (128 * 1024)

/* Debug -> Boot log.  Non-static so src/debug.c can bind a menu entry to it;
 * the menu writes the CONFIG_INT value and config_save() persists it. */
CONFIG_INT("debug.bootlog", boot_log_on, 0);

static volatile int boot_log_busy = 0;
static int boot_log_started = 0;

/* Memory/allocation failure lines.  One save can fail in magic.cfg and then in
 * every module config while mem_sem is held and the trace cannot be written;
 * with a single slot the last line overwrote the first (which is how the
 * 10 KB config failure hid the earlier site).  Keep a short ring. */
#define BOOT_LOG_MEM_SLOTS 4
static char boot_log_mem_pending[BOOT_LOG_MEM_SLOTS][BOOT_LOG_LINE];
static volatile int boot_log_mem_head = 0;
static volatile int boot_log_mem_tail = 0;

/* Several allocator failures can happen back-to-back while mem_sem is held and
 * the trace cannot be written.  Keep a few, so a later max-suite request does
 * not overwrite the earlier one (which hid the 44 MB probe behind the 47 MB
 * one). */
#define BOOT_LOG_ALLOC_SLOTS 4
static char boot_log_alloc_pending[BOOT_LOG_ALLOC_SLOTS][BOOT_LOG_LINE];
static volatile int boot_log_alloc_head = 0;
static volatile int boot_log_alloc_tail = 0;

/* Lines that never reached the card (open failed or short write).  A boot trace
 * with a hole is worse than useless: report the hole with the next line that
 * does get through. */
static int boot_log_lost = 0;

static FILE* boot_log_open(void);

static void boot_log_report_lost(void)
{
    if (!boot_log_lost)
        return;

    char msg[96];
    int lost = boot_log_lost;
    boot_log_lost = 0;

    int n = snprintf(msg, sizeof(msg), "[%d] ===== %d trace write(s) lost =====\n",
                     (int)get_ms_clock_value(), lost);
    if (n <= 0 || n >= (int)sizeof(msg))
        return;

    FILE* f = boot_log_open();
    if (!f)
    {
        boot_log_lost += lost;
        return;
    }

    if (FIO_WriteFile(f, msg, n) != n)
        boot_log_lost += lost;
    FIO_CloseFile(f);
}

/* Allocator-side failures (shoot alloc/free).  Also buffered: they happen with
 * mem_sem held, where FIO is not safe. */

static void boot_log_rotate(void)
{
    uint32_t size = 0;
    if (FIO_GetFileSize(BOOT_LOG_PATH, &size) != 0)
        return;
    if (size <= BOOT_LOG_ROTATE)
        return;

    FIO_RemoveFile(BOOT_LOG_OLD);
    FIO_RenameFile((char*)BOOT_LOG_PATH, (char*)BOOT_LOG_OLD);
}

static FILE* boot_log_open(void)
{
    static int dir_ready = 0;
    if (!dir_ready)
    {
        FIO_CreateDirectory("ML/LOGS");
        dir_ready = 1;
    }

    FILE* f = FIO_CreateFileOrAppend(BOOT_LOG_PATH);
    if (!f)
        f = FIO_CreateFileOrAppend(BOOT_LOG_FALLBACK);
    if (!f)
        f = FIO_CreateFileOrAppend(BOOT_LOG_FALLBACK2);
    return f;
}

void boot_log_init(void)
{
    if (!boot_log_on || boot_log_started)
        return;

    boot_log_started = 1;
    boot_log_rotate();

    /* Called at boot, or lazily by boot_log() after the user enables
     * Debug -> Boot log.  Mark the latter so a mid-session enable is not
     * mistaken for a new boot. */
    extern int ml_started;
    boot_log(ml_started ? "===== trace on %d =====" : "===== boot %d =====",
             (int)get_ms_clock_value());
}

void boot_log(const char* fmt, ...)
{
    if (!boot_log_on || boot_log_busy)
        return;

    if (!boot_log_started)
        boot_log_init();
    if (!boot_log_on)
        return;

    char line[BOOT_LOG_LINE];
    /* Canon's vsnprintf has no %u on this port (PITFALLS 4.8), so cast. */
    int n = snprintf(line, sizeof(line), "[%d] ", (int)get_ms_clock_value());
    if (n < 0 || n >= (int)sizeof(line))
        return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);

    int len = strlen(line);
    if (len <= 0)
        return;
    if (len < (int)sizeof(line) - 1)
    {
        line[len++] = '\n';
        line[len] = 0;
    }

    boot_log_busy = 1;

    /* A hole from an earlier failed write is reported before this line, so the
     * trace itself says it is incomplete. */
    boot_log_report_lost();

    FILE* f = boot_log_open();
    if (f)
    {
        if (FIO_WriteFile(f, line, len) != len)
            boot_log_lost++;
        FIO_CloseFile(f);
    }
    else
    {
        boot_log_lost++;
    }
    boot_log_busy = 0;

    /* Deliver buffered allocator/mem errors at the next safe write.  While the
     * module loader is stuck, its own TASK_LOOP never runs, so this is the
     * channel that gets the message out once the loader continues. */
    if (boot_log_mem_head != boot_log_mem_tail ||
        boot_log_alloc_head != boot_log_alloc_tail)
        boot_log_flush();
}

void boot_log_mem_error(const char* msg)
{
    if (!msg || !msg[0])
        return;

    /* Buffer even while the trace is still off: the interesting failures can
     * happen before config_load() has read debug.bootlog (fonts, early
     * allocations), and dropping them here lost the first report of a boot.
     * No FIO here: memcheck may hold mem_sem. */
    int head = boot_log_mem_head;
    int next = (head + 1) % BOOT_LOG_MEM_SLOTS;
    if (next == boot_log_mem_tail)
    {
        /* Ring full: drop the oldest buffered failure. */
        boot_log_mem_tail = (boot_log_mem_tail + 1) % BOOT_LOG_MEM_SLOTS;
    }

    snprintf(boot_log_mem_pending[head], BOOT_LOG_LINE, "%s", msg);
    boot_log_mem_head = next;
}

/* Allocator-side failure, formatted.  Buffered for the same reason as
 * boot_log_mem_error(): the allocator paths run with mem_sem held. */
void boot_log_alloc_error(const char* fmt, ...)
{
    if (!fmt || !fmt[0])
        return;

    /* Buffered even while the trace is off, for the same reason as
     * boot_log_mem_error(): early allocator failures happen before
     * config_load() enables the trace. */
    int head = boot_log_alloc_head;
    int next = (head + 1) % BOOT_LOG_ALLOC_SLOTS;
    if (next == boot_log_alloc_tail)
    {
        /* Ring full: drop the oldest buffered failure. */
        boot_log_alloc_tail = (boot_log_alloc_tail + 1) % BOOT_LOG_ALLOC_SLOTS;
    }

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(boot_log_alloc_pending[head], BOOT_LOG_LINE, fmt, ap);
    va_end(ap);

    boot_log_alloc_head = next;
}

void boot_log_flush(void)
{
    if (!boot_log_on)
        return;

    /* A write is in progress: keep the pending flags set so the next line or
     * the watchdog retries, instead of losing the message to boot_log_busy. */
    if (boot_log_busy)
        return;

    while (boot_log_mem_head != boot_log_mem_tail)
    {
        char msg[BOOT_LOG_LINE];
        int tail = boot_log_mem_tail;
        snprintf(msg, sizeof(msg), "%s", boot_log_mem_pending[tail]);
        boot_log_mem_tail = (tail + 1) % BOOT_LOG_MEM_SLOTS;
        boot_log("mem: %s", msg);
    }

    while (boot_log_alloc_head != boot_log_alloc_tail)
    {
        char msg[BOOT_LOG_LINE];
        int tail = boot_log_alloc_tail;
        snprintf(msg, sizeof(msg), "%s", boot_log_alloc_pending[tail]);
        boot_log_alloc_tail = (tail + 1) % BOOT_LOG_ALLOC_SLOTS;
        boot_log("alloc: %s", msg);
    }
}
