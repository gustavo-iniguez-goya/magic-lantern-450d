/**
 * Doom bring-up log.
 *
 * The module and the engine error handler append to a RAM buffer; a
 * low-priority task writes B:/ML/LOGS/DOOM.LOG after the game has left playback.
 * This is the only reliable way to see what happened on the camera.
 */

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>

#include <dryos.h>
#include <fio-ml.h>
#include <menu.h>

#include "dg_log.h"

#define DG_LOG_BUF_SIZE      4096
#define DG_LOG_LINE_MAX      320
#define DG_LOG_TASK_PRIORITY 0x1c
#define DG_LOG_TASK_STACK    0x2000

/* Config gate lives in doom.c (Games -> Doom -> Log, default Off). */
extern int doom_log_enabled;

static char dg_log_buf[DG_LOG_BUF_SIZE];
static int dg_log_len;
static int dg_log_overflow;
static int dg_log_busy;

static void dg_log_append(const char *data, int len)
{
    uint32_t old = cli();

    if (len > 0)
    {
        if (dg_log_len + len <= DG_LOG_BUF_SIZE)
        {
            memcpy(dg_log_buf + dg_log_len, data, len);
            dg_log_len += len;
        }
        else
        {
            dg_log_overflow = 1;
        }
    }

    sei(old);
}

void dg_logf(const char *fmt, ...)
{
    if (!doom_log_enabled) return;

    char line[DG_LOG_LINE_MAX];
    int n = snprintf(line, sizeof(line), "[DOOM] ");
    if (n < 0 || n >= (int)sizeof(line)) return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n - 1, fmt, ap);
    va_end(ap);

    int len = strlen(line);
    if (len > (int)sizeof(line) - 2) len = (int)sizeof(line) - 2;
    line[len++] = '\n';
    line[len] = 0;

    dg_log_append(line, len);
}

void dg_log_reset(void)
{
    uint32_t old = cli();
    dg_log_len = 0;
    dg_log_overflow = 0;
    sei(old);
}

static void dg_log_write(void)
{
    if (!dg_log_len) return;

    /* Logging may have been turned off after lines were buffered: drop them
     * instead of creating/appending the file afterwards. */
    if (!doom_log_enabled)
    {
        dg_log_reset();
        return;
    }

    char data[DG_LOG_BUF_SIZE];

    uint32_t old = cli();
    int len = dg_log_len;
    memcpy(data, dg_log_buf, len);
    dg_log_len = 0;
    int overflow = dg_log_overflow;
    dg_log_overflow = 0;
    sei(old);

    FILE *f = FIO_CreateFileOrAppend("B:/ML/LOGS/DOOM.LOG");
    if (!f)
    {
        FIO_CreateDirectory("ML/LOGS");
        f = FIO_CreateFileOrAppend("ML/LOGS/DOOM.LOG");
    }

    if (!f)
    {
        DryosDebugMsg(0, 3, "[DOOM] cannot open log file");
        return;
    }

    if (overflow)
    {
        const char *o = "[DOOM] log buffer overflow\n";
        FIO_WriteFile(f, o, strlen(o));
    }

    FIO_WriteFile(f, data, len);
    FIO_CloseFile(f);
}

static void dg_log_task(void *unused)
{
    (void)unused;

    /* Give the menu/screen a moment, then write even if the menu is still
     * open; this is a bring-up log. */
    for (int i = 0; i < 20 && gui_menu_shown(); i++)
        msleep(100);

    dg_log_write();
    dg_log_busy = 0;
}

void dg_log_flush_async(void)
{
    if (dg_log_busy || !dg_log_len) return;

    dg_log_busy = 1;
    if (!task_create("dglog", DG_LOG_TASK_PRIORITY, DG_LOG_TASK_STACK,
                     dg_log_task, 0))
    {
        dg_log_busy = 0;
        DryosDebugMsg(0, 3, "[DOOM] log task_create failed");
    }
}

void dg_log_wait(void)
{
    for (int i = 0; i < 40 && dg_log_busy; i++)
        msleep(50);
}
