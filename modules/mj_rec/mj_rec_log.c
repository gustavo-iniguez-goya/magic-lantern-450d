/**
 * mj_rec - logging, heap guard and trace snapshots.
 */

#include "mj_rec.h"

/* Persistent module log on the card.  Off by default: PITFALLS 1.6 says a
 * module task should not do card I/O; enable it only for diagnostics. */

void mj_logf(const char* fmt, ...)
{
    char msg[220];
    va_list ap;

    if (!mj_rec_log_enabled)
        return;

    /* Never touch the card while the ML menu is being drawn: FIO calls from a
     * freshly created task can block there and stop the poll task before it
     * reaches its loop. */
    if (gui_menu_shown())
        return;

    int n = snprintf(msg, sizeof(msg), "[MJREC] ");
    if (n < 0 || n >= (int)sizeof(msg)) return;

    va_start(ap, fmt);
    vsnprintf(msg + n, sizeof(msg) - n, fmt, ap);
    va_end(ap);

    /* Root of the card is the simplest path; fall back to ML/LOGS. */
    FILE* f = FIO_CreateFileOrAppend("B:/ML/LOGS/MJREC.LOG");
    if (!f)
    {
        static int log_dir_created = 0;
        if (!log_dir_created)
        {
            FIO_CreateDirectory("ML/LOGS");
            log_dir_created = 1;
        }
        f = FIO_CreateFileOrAppend("ML/LOGS/mjrec.log");
    }
    if (!f)
    {
        DryosDebugMsg(0, 3, "[MJREC] cannot open log file");
        return;
    }
    FIO_WriteFile(f, msg, strlen(msg));
    FIO_WriteFile(f, "\n", 1);
    FIO_CloseFile(f);
}

/* The 450D keeps only a small Canon heap; log both counters around every
 * allocation so a crash can be tied to the exact step that consumed it. */
void mj_mem_trace(const char* where)
{
    MJ_TRACE("%s: free malloc=%d alloc=%d", where,
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
}

/* Heap guard.
 *
 * GetFreeMemForMalloc() is already "free malloc - 512 KB reserve"; a negative
 * value means ML's reserve is gone.  GetFreeMemForAllocateMemory() is Canon's
 * AllocateMemory pool.  Keep both pools above the floors below; the 450D
 * raises Err99 when Canon needs memory and it is gone.
 */
#define MJ_HEAP_ALLOC_REFUSE  (384 * 1024)
#define MJ_HEAP_MALLOC_REFUSE (0)
#define MJ_HEAP_ALLOC_TIGHT   (1536 * 1024)
#define MJ_HEAP_MALLOC_TIGHT  (256 * 1024)
#define MJ_HEAP_ALLOC_STOP    (512 * 1024)

/* 0 = comfortable, 1 = force 512 KB buffers, 2 = refuse to start */
int mj_heap_level(void)
{
    int m = GetFreeMemForMalloc();
    int M = GetFreeMemForAllocateMemory();

    if (M < MJ_HEAP_ALLOC_REFUSE || m < MJ_HEAP_MALLOC_REFUSE)
        return 2;
    if (M < MJ_HEAP_ALLOC_TIGHT || m < MJ_HEAP_MALLOC_TIGHT)
        return 1;
    return 0;
}

/* The runtime floor is lower than the start floor: by the time recording has
 * started, the buffers are already allocated and we only need to stop before
 * Canon runs out.  Keep enough for the AVI close/index write. */
int mj_heap_stop_now(void)
{
    return GetFreeMemForAllocateMemory() < MJ_HEAP_ALLOC_STOP ||
           GetFreeMemForMalloc() < 0;
}

void mj_heap_log(const char* where)
{
    int m = GetFreeMemForMalloc();
    int M = GetFreeMemForAllocateMemory();
    int level = mj_heap_level();

    MJ_TRACE("heap %s: m=%d (free=%d) M=%d level=%d",
             where, m, m + 512 * 1024, M, level);
    mj_logf("heap %s: m=%d (free=%d) M=%d level=%d",
            where, m, m + 512 * 1024, M, level);
}

/* Persist the trace ring at critical start points.  The writer task's
 * periodic snapshot cannot help if the camera crashes before the first
 * frame; these one-shot snapshots leave the last completed step on the card. */
void mj_trace_snapshot_now(void)
{
    if (ml_trace_enabled())
        ml_trace_snapshot();
}
