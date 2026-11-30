/**
 * doomtest diagnostics log.
 *
 * Formatting is done in RAM.  A dedicated low-priority task writes the buffer
 * to ML/LOGS/DOOMTEST.LOG after the ML menu has closed.  The display task
 * never touches the card.
 */

#include <dryos.h>
#include <fio-ml.h>
#include <gui-common.h>
#include <menu.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>

#include "dt_log.h"

#define DT_LOG_BUF_SIZE       4096
#define DT_LOG_LINE_MAX       320
#define DT_LOG_TASK_PRIORITY  0x1c
#define DT_LOG_TASK_STACK     0x4000

static char dt_log_buf[DT_LOG_BUF_SIZE];
static int dt_log_len;
static int dt_log_overflow;
static int dt_log_task_alive;

static void dt_log_append(const char *data, int len)
{
    uint32_t old = cli();

    if (len > 0)
    {
        if (dt_log_len + len <= DT_LOG_BUF_SIZE)
        {
            memcpy(dt_log_buf + dt_log_len, data, len);
            dt_log_len += len;
        }
        else
        {
            dt_log_overflow = 1;
        }
    }

    sei(old);
}

void dt_logf(const char *fmt, ...)
{
    char line[DT_LOG_LINE_MAX];
    int n = snprintf(line, sizeof(line), "[DOOMTEST] ");
    if (n < 0 || n >= (int)sizeof(line)) return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);

    int len = strlen(line);
    if (len > (int)sizeof(line) - 2) len = (int)sizeof(line) - 2;
    line[len++] = '\n';
    line[len] = 0;

    dt_log_append(line, len);
}

void dt_log_reset(void)
{
    uint32_t old = cli();
    dt_log_len = 0;
    dt_log_overflow = 0;
    sei(old);
}

static int dt_log_write(void)
{
    if (!dt_log_len) return 1;

    char data[DT_LOG_BUF_SIZE];

    uint32_t old = cli();
    int len = dt_log_len;
    memcpy(data, dt_log_buf, len);
    dt_log_len = 0;
    int overflow = dt_log_overflow;
    dt_log_overflow = 0;
    sei(old);

    FILE *f = FIO_CreateFileOrAppend("B:/ML/LOGS/DOOMTEST.LOG");
    if (!f)
    {
        static int dir_created = 0;
        if (!dir_created)
        {
            FIO_CreateDirectory("ML/LOGS");
            dir_created = 1;
        }
        f = FIO_CreateFileOrAppend("ML/LOGS/doomtest.log");
    }

    if (!f)
    {
        DryosDebugMsg(0, 3, "[DOOMTEST] cannot open log file");
        return 0;
    }

    if (overflow)
    {
        const char *o = "[DOOMTEST] log buffer overflow\n";
        FIO_WriteFile(f, o, strlen(o));
    }

    FIO_WriteFile(f, data, len);
    FIO_CloseFile(f);
    return 1;
}

static void dt_log_task(void *unused)
{
    (void)unused;
    dt_log_task_alive = 1;

    /* Let the menu close: FIO from the menu context is unsafe on this port. */
    for (int i = 0; i < 30 && gui_menu_shown(); i++)
        msleep(100);

    if (!gui_menu_shown())
        dt_log_write();

    dt_log_task_alive = 0;
}

void dt_log_flush_async(void)
{
    if (dt_log_task_alive || !dt_log_len) return;

    /* Set the busy flag before task_create: deinit waits on it and must not
     * unload the module between creation and the task's first instruction. */
    dt_log_task_alive = 1;

    if (!task_create("dtlog", DT_LOG_TASK_PRIORITY, DT_LOG_TASK_STACK,
                     dt_log_task, 0))
    {
        dt_log_task_alive = 0;
        DryosDebugMsg(0, 3, "[DOOMTEST] log task_create failed");
    }
}

void dt_log_wait(void)
{
    for (int i = 0; i < 60 && dt_log_task_alive; i++)
        msleep(50);
}
