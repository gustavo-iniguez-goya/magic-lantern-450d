/**
 * intprog diagnostics log.
 *
 * Log lines are formatted into a small RAM buffer and written by a dedicated
 * low-priority task.  The draw/GUI tasks never touch the card, and writes are
 * skipped while the ML menu or the config save is active.
 */

#include <dryos.h>
#include <fio-ml.h>
#include <debug.h>
#include <config.h>
#include <gui-common.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>

#include "intprog.h"

#define IP_LOG_BUF_SIZE 4096
#define IP_LOG_LINE_MAX 320
#define IP_LOG_TASK_PRIORITY 0x1c
#define IP_LOG_TASK_STACK 0x4000
#define IP_LOG_DRAIN_MS 500

static char ip_log_buf[IP_LOG_BUF_SIZE];
static int ip_log_len;
static int ip_log_overflow;
static volatile int ip_log_quit;
static volatile int ip_log_alive;

static void ip_log_append(const char *data, int len)
{
    uint32_t old = cli();

    if (len > 0)
    {
        if (ip_log_len + len <= IP_LOG_BUF_SIZE)
        {
            memcpy(ip_log_buf + ip_log_len, data, len);
            ip_log_len += len;
        }
        else
        {
            ip_log_overflow = 1;
        }
    }

    sei(old);
}

void ip_logf(const char *fmt, ...)
{
    if (!ip_log) return;

    char line[IP_LOG_LINE_MAX];
    int n = snprintf(line, sizeof(line), "[INTPROG] ");
    if (n < 0 || n >= (int)sizeof(line)) return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);

    int len = strlen(line);
    if (len > (int)sizeof(line) - 2) len = (int)sizeof(line) - 2;
    line[len++] = '\n';
    line[len] = 0;

    ip_log_append(line, len);
}

static int ip_log_write_buffer(void)
{
    if (!ip_log)
    {
        /* Logging was turned off (possibly after lines were buffered): drop
         * them instead of creating/appending the file afterwards.  The log
         * task and the shutdown path both call this. */
        uint32_t old = cli();
        ip_log_len = 0;
        ip_log_overflow = 0;
        sei(old);
        return 1;
    }

    if (!ip_log_len) return 1;

    char data[IP_LOG_BUF_SIZE];

    uint32_t old = cli();
    int len = ip_log_len;
    memcpy(data, ip_log_buf, len);
    ip_log_len = 0;
    int overflow = ip_log_overflow;
    ip_log_overflow = 0;
    sei(old);

    FILE *f = FIO_CreateFileOrAppend("B:/ML/LOGS/INTPROG.LOG");
    if (!f)
    {
        static int dir_created = 0;
        if (!dir_created)
        {
            FIO_CreateDirectory("ML/LOGS");
            dir_created = 1;
        }
        f = FIO_CreateFileOrAppend("ML/LOGS/intprog.log");
    }

    if (!f)
    {
        DryosDebugMsg(0, 3, "[INTPROG] cannot open log file");
        return 0;
    }

    if (overflow)
    {
        const char *o = "[INTPROG] log buffer overflow\n";
        FIO_WriteFile(f, o, strlen(o));
    }

    FIO_WriteFile(f, data, len);
    FIO_CloseFile(f);
    return 1;
}

static void ip_log_task(void *unused)
{
    (void)unused;
    ip_log_alive = 1;

    while (!ip_log_quit)
    {
        if (!gui_menu_shown() && !ip_config_save_in_progress())
            ip_log_write_buffer();

        msleep(IP_LOG_DRAIN_MS);
    }

    if (!gui_menu_shown() && !ip_config_save_in_progress())
        ip_log_write_buffer();

    ip_log_alive = 0;
}

void ip_log_init(void)
{
    ip_log_quit = 0;
    ip_log_alive = 0;
    ip_log_len = 0;
    ip_log_overflow = 0;

    struct task *t = task_create("intprog_log", IP_LOG_TASK_PRIORITY,
                                 IP_LOG_TASK_STACK, ip_log_task, 0);
    if (!t)
        ML_TRACE(1, "[INTPROG] log task_create failed");
}

void ip_log_shutdown(void)
{
    ip_log_quit = 1;

    for (int i = 0; i < 300 && ip_log_alive; i++)
        msleep(10);

    if (!ip_log_alive && !gui_menu_shown() && !ip_config_save_in_progress())
        ip_log_write_buffer();
}
