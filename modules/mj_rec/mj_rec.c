/**
 * mj_rec - core lifecycle, polling and module registration.
 */

#include <module.h>
#include "mj_rec.h"

/* Settings (persistent per module config). */
CONFIG_INT( "mj.rec.fps", mj_rec_fps_index, 0 );   /* 0=24, 1=25, 2=30, 3=15, 4=20 */
CONFIG_INT( "mj.rec.size", mj_rec_size, 0 );       /* 0=native, 1=480p, 2=720p */
CONFIG_INT( "mj.rec.buf", mj_rec_buf_index, 1 );   /* 0=512K, 1=1M, 2=1.5M, 3=2M */
CONFIG_INT( "mj.rec.lvq", mj_rec_lvq_index, 0 );   /* 0=Canon, 1..8 = 87..17 */
CONFIG_INT( "mj.rec.hook", mj_rec_hook_enabled, 1 ); /* 1=patch 0xFFAD586C, 0=polling */
CONFIG_INT( "mj.rec.delay", mj_rec_delay_index, 1 ); /* 1=2s */
CONFIG_INT( "mj.rec.log", mj_rec_log_enabled, 0 );
CONFIG_INT( "mj.rec.filecap", mj_rec_filecap_index, FILECAP_IDX_1GB ); /* 0=1GB 1=2GB 2=3GB 3=4GB */

int mj_rec_get_delay(void)
{
    switch (mj_rec_delay_index)
    {
        case 0: return 0;
        case 1: return 1;
        case 2: return 2;
        case 3: return 3;
        case 4: return 5;
        case 5: return 10;
        default: return 2;
    }
}

int mj_rec_get_fps(void)
{
    switch (mj_rec_fps_index)
    {
        case 1: return 25;
        case 2: return 30;
        case 3: return 15;
        case 4: return 20;
        default: return 24;
    }
}

int mj_rec_buf_size(void)
{
    static const int sizes[] = { 512, 1024, 1536, 2048 };
    int i = mj_rec_buf_index;
    if (i < 0 || i > 3) i = 1;
    return sizes[i] * 1024;
}

/* Target maximum final AVI size, including the idx1 chunk.  These are decimal
 * GB, the same units used for card capacity and the file size the user sees.
 * The 4 GB option leaves about 294 MB below the FAT32 4 GiB per-file limit,
 * so the data write and the final idx1 both fit. */
uint32_t mj_rec_filecap_bytes(void)
{
    static const uint32_t caps[] = {
        1000000000u, 2000000000u, 3000000000u, 4000000000u
    };
    int i = mj_rec_filecap_index;
    if (i < FILECAP_IDX_1GB || i > FILECAP_IDX_4GB) i = FILECAP_IDX_2GB;
    return caps[i];
}

/* Set only while mj_rec owns the shared status-bar error line, so a later
 * Start does not clear another module's error. */
static int mj_rec_statusbar_error_shown;

const char* mj_rec_fail_message(void)
{
    switch (mj_rec_fail_reason)
    {
        case MJ_REC_FAIL_WRITE:   return "MJ-rec: card write failed";
        case MJ_REC_FAIL_SPLIT:   return "MJ-rec: split failed";
        case MJ_REC_FAIL_CLOSE:   return "MJ-rec: AVI close failed";
        case MJ_REC_FAIL_TIMEOUT: return "MJ-rec: stop timeout";
        case MJ_REC_FAIL_START:   return "MJ-rec: start failed";
        default:                  return "MJ-rec: recording failed";
    }
}

static void mj_rec_report_failure(void)
{
    statusbar_error_msg(mj_rec_fail_message());
    mj_rec_statusbar_error_shown = 1;
}

static void mj_rec_clear_failure(void)
{
    if (mj_rec_statusbar_error_shown)
    {
        statusbar_error_clear();
        mj_rec_statusbar_error_shown = 0;
    }
}

/* mj_rec.c owns the generated module_strings.h; keep that include out of the
 * other module objects (it has a section definition). */
void mj_rec_avi_set_info(void* p)
{
    mjpegSetInfo(p, "Magic Lantern",
                 "Motion JPEG Movie recorder module", __module_string_f_value);
}

void mj_rec_get_size(int* w, int* h)
{
    if (mj_rec_size == 2)      { *w = 1280; *h = 720; }
    else if (mj_rec_size == 1) { *w = 854;  *h = 480; }
    else                       { *w = 848;  *h = 560; }
}

/* Actual size allocated for the current clip; may be smaller than the menu
 * setting if the preferred allocation failed. */
int mj_rec_active_bufsz;
int mj_rec_active_w = 848;
int mj_rec_active_h = 560;
int mj_rec_active_fps = 24;
int mj_rec_active_delay = 0;

uint32_t mj_rec_next_capture_ms;
uint32_t mj_rec_last_flush;
uint32_t mj_rec_start_time;

volatile int mj_rec_started;
volatile int mj_rec_lowmem;
volatile int mj_rec_limit_hit;
volatile int mj_rec_write_error;
volatile int mj_rec_write_partial;
volatile int mj_rec_fail_reason;
volatile int write_done;

volatile int mj_rec_quit;
volatile int mj_rec_poll_running;
volatile int mj_rec_writer_running;

int mj_rec_start_request;
int mj_rec_stop_request;

uint32_t lvsize;
char* pFioBuf[2];
char* fiobuf[2];
int FrameCount;
int mj_rec_total_written;
int max_frame_size;
int chunk_size[2];
int CurrentBufIndex;
volatile int FioBufIndex;
int DropCount;
volatile int FioBufFull[2];

static int mj_rec_force_buf_size;

static int mj_rec_task_started = 0;
static int mj_rec_poll_task_started = 0;

static void mj_rec_poll_task(void* unused);

/*
 * Allocate the two small capture buffers, create the writer task and install
 * the ROM hook only when the user actually starts recording.  If the hook
 * cannot be installed the poll task falls back to sampling 0x8304/0x8308.
 */
static int mj_rec_prepare(void)
{
    MJ_TRACE("prepare: task=%d patched=%d buf0=%x buf1=%x",
             mj_rec_task_started, mj_rec_patched,
             (unsigned)fiobuf[0], (unsigned)fiobuf[1]);
    mj_mem_trace("prepare enter");
    mj_logf("prepare enter free=%d/%d",
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    bmp_printf(FONT_MED, 0, 20, "MJ-rec: setup...");

    if (!mj_rec_task_started)
    {
        task_create("MJpeg_Rec_task", 0x1b, 0x4000, mj_rec_writer_task, (void*)0);
        mj_rec_task_started = 1;
        MJ_TRACE("writer task created");
        mj_mem_trace("after writer task");
    }

    bmp_printf(FONT_MED, 0, 20, "MJ-rec: allocating...");

    /* A failed previous Start may have left buffers allocated; start fresh so
     * a changed Buffer setting takes effect.  The hook is inert here because
     * mj_rec_started is still 0. */
    if (fiobuf[0] || fiobuf[1])
    {
        if (!write_done)
        {
            MJ_TRACE("prepare: writer still busy");
            mj_logf("prepare: writer still busy");
            return 0;
        }
        mj_rec_free_buffers();
    }

    int bufsz = mj_rec_buf_size();
    if (mj_rec_force_buf_size && bufsz > mj_rec_force_buf_size)
    {
        MJ_TRACE("heap tight: forcing %dK buffers (was %dK)",
                 mj_rec_force_buf_size / 1024, bufsz / 1024);
        mj_logf("heap tight: forcing %dK buffers (was %dK)",
                mj_rec_force_buf_size / 1024, bufsz / 1024);
        bufsz = mj_rec_force_buf_size;
    }

    mj_mem_trace("before alloc buf0");
    bmp_printf(FONT_MED, 0, 40, "MJ-rec: alloc buf0...");
    msleep(20);
    mj_logf("alloc buf0 begin size=%d free=%d/%d", bufsz,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    fiobuf[0] = fio_malloc(bufsz);
    mj_mem_trace("after alloc buf0");
    MJ_TRACE("alloc buf0=%x size=%d free=%d/%d",
             (unsigned)fiobuf[0], bufsz,
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_logf("alloc buf0=%x size=%d free=%d/%d",
            (unsigned)fiobuf[0], bufsz,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_heap_log("after buf0");
    if (fiobuf[0] && mj_heap_level() >= 2)
    {
        int m = GetFreeMemForMalloc();
        int M = GetFreeMemForAllocateMemory();
        MJ_TRACE("prepare refused after buf0 m=%d M=%d", m, M);
        mj_logf("prepare refused after buf0 m=%d M=%d", m, M);
        mj_trace_snapshot_now();
        mj_rec_free_buffers();
        bmp_printf(FONT_MED, 0, 60, "MJ-rec: low mem after buf0");
        return 0;
    }
    mj_trace_snapshot_now();

    mj_mem_trace("before alloc buf1");
    bmp_printf(FONT_MED, 0, 40, "MJ-rec: alloc buf1...");
    msleep(20);
    mj_logf("alloc buf1 begin size=%d free=%d/%d", bufsz,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    fiobuf[1] = fio_malloc(bufsz);
    mj_mem_trace("after alloc buf1");
    MJ_TRACE("alloc buf1=%x size=%d free=%d/%d",
             (unsigned)fiobuf[1], bufsz,
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_logf("alloc buf1=%x size=%d free=%d/%d",
            (unsigned)fiobuf[1], bufsz,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_heap_log("after buf1");
    if (fiobuf[0] && fiobuf[1] && mj_heap_level() >= 2)
    {
        int m = GetFreeMemForMalloc();
        int M = GetFreeMemForAllocateMemory();
        MJ_TRACE("prepare refused after buf1 m=%d M=%d", m, M);
        mj_logf("prepare refused after buf1 m=%d M=%d", m, M);
        mj_trace_snapshot_now();
        mj_rec_free_buffers();
        bmp_printf(FONT_MED, 0, 60, "MJ-rec: low mem after buf1");
        return 0;
    }
    mj_trace_snapshot_now();

    if ((!fiobuf[0] || !fiobuf[1]) && bufsz > 512 * 1024)
    {
        MJ_TRACE("alloc %d failed, retrying at 512K", bufsz);
        mj_logf("alloc %d failed, retrying at 512K", bufsz);
        mj_rec_free_buffers();
        bufsz = 512 * 1024;
        fiobuf[0] = fio_malloc(bufsz);
        fiobuf[1] = fio_malloc(bufsz);
        mj_logf("alloc retry buf0=%x buf1=%x size=%d free=%d/%d",
                (unsigned)fiobuf[0], (unsigned)fiobuf[1], bufsz,
                GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    }

    MJ_TRACE("alloc buf0=%x buf1=%x size=%d",
             (unsigned)fiobuf[0], (unsigned)fiobuf[1], bufsz);

    if (!fiobuf[0] || !fiobuf[1])
    {
        MJ_TRACE("alloc FAILED");
        mj_logf("alloc FAILED");
        mj_rec_free_buffers();
        bmp_printf(FONT_MED, 0, 60, "MJ-rec: malloc failed");
        return 0;
    }

    mj_rec_active_bufsz = bufsz;
    MJ_TRACE("prepare buffers ready size=%d free=%d/%d", bufsz,
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_logf("buffers ready size=%d each free=%d/%d", bufsz,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_trace_snapshot_now();

    mj_rec_hook_install();

    mj_mem_trace("prepare done");
    mj_logf("prepare done free=%d/%d",
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_trace_snapshot_now();
    return 1;
}

int mj_rec_start(int force)
{
    if (mj_rec_started)
        return 0;

    mj_rec_lowmem = 0;
    MJ_TRACE("start helper force=%d free=%d/%d", force,
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_logf("start enter t=%d force=%d free=%d/%d",
            (int)get_ms_clock_value(), force,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

    if (!force && lv && !is_manual_focus())
    {
        /* ignore the AF button; wait for focus to settle */
        bmp_printf(FONT_MED, 0, 50, "Hold on...");
        for (int i = 0; i < 10; i++)
        {
            wait_lv_frames(1);
            if (lv_focus_status == 3)
            {
                MJ_TRACE("start aborted: lv_focus_status=3 (focusing)");
                while (get_halfshutter_pressed())
                {
                    bmp_printf(FONT_MED, 0, 50, "Focusing...");
                    msleep(10);
                }
                redraw();
                return 0;
            }
        }
        MJ_TRACE("focus wait done status=%d", lv_focus_status);
    }

    int heap = mj_heap_level();
    mj_heap_log("start");
    if (heap >= 2)
    {
        int m = GetFreeMemForMalloc();
        int M = GetFreeMemForAllocateMemory();
        MJ_TRACE("start refused: heap critical m=%d M=%d", m, M);
        mj_logf("start refused: heap critical m=%d M=%d", m, M);
        /* Persist the heap line even when the module card log is off. */
        if (ml_trace_enabled())
            ml_trace_snapshot();
        bmp_printf(FONT_MED, 0, 60, "MJ-rec: low mem m=%dK M=%dK",
                   m / 1024, M / 1024);
        return 0;
    }
    mj_rec_force_buf_size = (heap == 1) ? MJ_HEAP_TIGHT_BUF : 0;
    mj_trace_snapshot_now();

    if (!mj_rec_prepare())
        return 0;

    /* The FIO buffers are now allocated; re-check before creating the AVI.
     * If they came from shoot_malloc, M may not have moved; the allocation
     * result is the real test, so only refuse on a genuinely critical pool. */
    heap = mj_heap_level();
    mj_heap_log("after prepare");
    if (heap >= 2)
    {
        int m = GetFreeMemForMalloc();
        int M = GetFreeMemForAllocateMemory();
        MJ_TRACE("start refused: heap critical after prepare m=%d M=%d", m, M);
        mj_logf("start refused: heap critical after prepare m=%d M=%d", m, M);
        mj_rec_free_buffers();
        if (ml_trace_enabled())
            ml_trace_snapshot();
        bmp_printf(FONT_MED, 0, 60, "MJ-rec: low mem m=%dK M=%dK",
                   m / 1024, M / 1024);
        return 0;
    }

    /* The previous clip's stop reason is no longer relevant.  Reset it after
     * prepare so the writer cannot process a stale full buffer while prepare
     * is freeing or reallocating the buffers. */
    mj_rec_limit_hit = 0;
    mj_rec_write_error = 0;
    mj_rec_write_partial = 0;
    mj_rec_fail_reason = MJ_REC_FAIL_NONE;

    /* initial delay */
    if (mj_rec_active_delay > 0){
        bmp_printf(FONT_MED, 10, 10, "Wait...                       ");
        msleep(mj_rec_active_delay*1000);
    }

    mj_trace_snapshot_now();

    int w, h, fps, delay;
    mj_rec_get_size(&w, &h);
    fps = mj_rec_get_fps();
    delay = mj_rec_get_delay();
    mj_rec_active_w = w;
    mj_rec_active_h = h;
    mj_rec_active_fps = fps;
    mj_rec_active_delay = delay;

    char* filename = mj_rec_get_name();
    MJ_TRACE("file name=%s size=%dx%d fps=%d", filename, w, h, fps);
    mj_logf("file name=%s size=%dx%d fps=%d", filename, w, h, fps);
    msleep(250);
    LEDBLUE = LEDON;
    mj_mem_trace("before AVI create");
    mjpeg = mjpegCreateFile(filename);
    bmp_printf(FONT_MED, 0, 60, "%s", filename);

    MJ_TRACE("AVI create -> %x", (unsigned)mjpeg);
    mj_mem_trace("after AVI create");
    mj_logf("AVI create -> %x free=%d/%d", (unsigned)mjpeg,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    if (!mjpeg)
    {
        LEDBLUE = LEDOFF;
        MJ_TRACE("AVI create FAILED");
        mj_logf("AVI create FAILED");
        bmp_printf(FONT_MED, 0, 60, "MJ-rec: cannot create AVI");
        mj_rec_free_buffers();
        return 0;
    }

    mjpegSetup(mjpeg, w, h, (double)fps, 10000);
    pFioBuf[0] = fiobuf[0];
    pFioBuf[1] = fiobuf[1];
    FrameCount = 0;
    mj_rec_total_written = 0;
    DropCount = 0;
    len = 0;
    chunk_size[0] = 0;
    chunk_size[1] = 0;
    FioBufFull[0] = 0;
    FioBufFull[1] = 0;
    FioBufIndex = 0;
    CurrentBufIndex = 0;
    max_frame_size = 0;
    write_done = 1;
    mj_rec_start_time = get_ms_clock_value();
    mj_rec_last_flush = mj_rec_start_time;
    mj_rec_next_capture_ms = 0;
    mj_rec_movi_pos = 4;        /* after the 'movi' fourcc */

    mj_trace_snapshot_now();

    /* Force the LV encoder qscale just before the first frame is accepted.
     * Instruction patch only; MEM(0x2E030) is never dereferenced. */
    mj_rec_lvq_apply();

    mj_rec_started = 1;
    mj_rec_clear_failure();
    MJ_TRACE("recording started hook=%d patched=%d lvq=%d/%d fps=%d bufsz=%d cap=%u free=%d/%d",
             mj_rec_hook_enabled, mj_rec_patched,
             mj_rec_lvq_value(), mj_rec_lvq_instr_patched, fps,
             mj_rec_active_bufsz, (unsigned)mj_rec_filecap_bytes(),
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_logf("recording started t=%d hook=%d patched=%d lvq=%d/%d fps=%d bufsz=%d cap=%u free=%d/%d",
            (int)get_ms_clock_value(), mj_rec_hook_enabled, mj_rec_patched,
            mj_rec_lvq_value(), mj_rec_lvq_instr_patched, fps,
            mj_rec_active_bufsz, (unsigned)mj_rec_filecap_bytes(),
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    bmp_printf(FONT_MED, 0, 60, "MJ-rec: recording");
    if (ml_trace_enabled())
        ml_trace_snapshot();
    return 1;
}

void mj_rec_free_buffers(void)
{
    if (fiobuf[0]) { fio_free(fiobuf[0]); fiobuf[0] = 0; }
    if (fiobuf[1]) { fio_free(fiobuf[1]); fiobuf[1] = 0; }
    pFioBuf[0] = 0;
    pFioBuf[1] = 0;
    chunk_size[0] = 0;
    chunk_size[1] = 0;
    FioBufFull[0] = 0;
    FioBufFull[1] = 0;
    mj_rec_active_bufsz = 0;
    write_done = 1;
}

void mj_rec_stop(void)
{
    if (!mj_rec_started)
        return;

    MJ_TRACE("stop enter frames=%d free=%d/%d", FrameCount,
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_logf("stop enter t=%d frames=%d free=%d/%d",
            (int)get_ms_clock_value(), FrameCount,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

    mj_rec_started = 0;
    LEDBLUE = LEDOFF;

    /* Restore Canon's LV qscale as soon as recording stops. */
    mj_rec_lvq_restore();

    /* Make sure no LV-task hook callback is still using the buffers before
     * unpatching or freeing anything. */
    MJ_BARRIER();
    for (int i = 0; i < 1000 && mj_rec_hook_busy; i++)
        msleep(1);
    if (mj_rec_hook_busy)
    {
        MJ_TRACE("stop: hook still busy, not freeing");
        mj_logf("stop: hook still busy, not freeing");
        return;
    }

    /* Flush the last partially filled buffer, then wait for the writer.
     * The writer has already stopped accepting new frames (mj_rec_started is
     * 0), so it will apply the cap to this buffer instead of splitting. */
    int pending = chunk_size[CurrentBufIndex];
    if (mj_rec_limit_hit || mj_rec_write_error)
    {
        chunk_size[CurrentBufIndex] = 0;
        pFioBuf[CurrentBufIndex] = fiobuf[CurrentBufIndex];
        MJ_TRACE("stop discard pending idx=%d chunk=%d limit=%d err=%d",
                 CurrentBufIndex, pending, mj_rec_limit_hit,
                 mj_rec_write_error);
        mj_logf("stop discard pending idx=%d chunk=%d limit=%d err=%d",
                CurrentBufIndex, pending, mj_rec_limit_hit,
                mj_rec_write_error);
    }
    else if (pending > 0 && !FioBufFull[CurrentBufIndex])
    {
        mj_mark_full(CurrentBufIndex);
        MJ_TRACE("stop flush idx=%d chunk=%d", CurrentBufIndex, pending);
    }

    int waited = 0;
    while ((!write_done || FioBufFull[0] || FioBufFull[1]) && waited < 20000)
    {
        msleep(10);
        waited += 10;
    }
    if (!write_done || FioBufFull[0] || FioBufFull[1])
    {
        MJ_TRACE("stop flush TIMEOUT written=%d full=%d/%d",
                 write_done, FioBufFull[0], FioBufFull[1]);
        mj_logf("stop flush TIMEOUT written=%d full=%d/%d",
                write_done, FioBufFull[0], FioBufFull[1]);
        mj_rec_fail_reason = MJ_REC_FAIL_TIMEOUT;
        mj_rec_report_failure();
        bmp_printf(FONT_MED, 0, 60, "%s", mj_rec_fail_message());
        return;     /* do not free buffers while the writer may use them */
    }

    int w = mj_rec_active_w;
    int h = mj_rec_active_h;
    int fps = mj_rec_active_fps;

    RIFFFILE* rf = (RIFFFILE*)mjpeg;
    int file_written = rf ? (int)rf->frames : 0;
    int written = mj_rec_total_written;
    if (rf)
    {
        uint64_t final_size = (uint64_t)*rf->pFileSize +
                              (uint64_t)rf->index_curpos;
        MJ_TRACE("stop size file=%u index=%u final=%u cap=%u frames=%d written=%d curframes=%d limit=%d err=%d partial=%d",
                 (unsigned)*rf->pFileSize, (unsigned)rf->index_curpos,
                 (unsigned)final_size, (unsigned)mj_rec_filecap_bytes(),
                 FrameCount, written, file_written, mj_rec_limit_hit,
                 mj_rec_write_error, mj_rec_write_partial);
        mj_logf("stop size file=%u index=%u final=%u cap=%u frames=%d written=%d curframes=%d limit=%d err=%d partial=%d",
                (unsigned)*rf->pFileSize, (unsigned)rf->index_curpos,
                (unsigned)final_size, (unsigned)mj_rec_filecap_bytes(),
                FrameCount, written, file_written, mj_rec_limit_hit,
                mj_rec_write_error, mj_rec_write_partial);
    }

    mjpegSetup(mjpeg, w, h, (double)fps, 10000);
    mjpegSetMaxChunkSize(mjpeg, max_frame_size);
    mjpegSetInfo(mjpeg, "Magic Lantern", "Motion JPEG Movie recorder module", __module_string_f_value);
    int close_ret = mjpegCloseFile(mjpeg);
    mjpeg = 0;

    MJ_TRACE("stopped frames=%d written=%d fps=%d size=%dx%d maxframe=%d close=%d free=%d/%d",
             FrameCount, written, fps, w, h, max_frame_size, close_ret,
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_logf("stopped t=%d frames=%d written=%d fps=%d size=%dx%d maxframe=%d close=%d free=%d/%d",
            (int)get_ms_clock_value(), FrameCount, written, fps, w, h,
            max_frame_size, close_ret,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

    mj_rec_free_buffers();
    MJ_TRACE("buffers freed free=%d/%d",
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_logf("buffers freed free=%d/%d",
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

    if (close_ret && !mj_rec_write_error && mj_rec_fail_reason == MJ_REC_FAIL_NONE)
    {
        bmp_printf(FONT_MED, 0, 60, "MJ-rec: saved %d frames", written);
    }
    else
    {
        if (mj_rec_fail_reason == MJ_REC_FAIL_NONE)
            mj_rec_fail_reason = mj_rec_write_error ? MJ_REC_FAIL_WRITE
                                                    : MJ_REC_FAIL_CLOSE;
        mj_rec_report_failure();
        bmp_printf(FONT_MED, 0, 60, "%s", mj_rec_fail_message());
    }
    if (ml_trace_enabled())
        ml_trace_snapshot();
}

/* FA test image code only looks at these 3 properties - doesn't know about auto ISO & stuff */
/* lens_info data may not be in sync, e.g. when using expo override */
/* so, check these props directly before taking a picture */
/* The old PROP_INT handlers are unused by this module and corrupted the core
 * property handler list on the 450D (lv became 0x80000006 and the GUI froze).
 * They are intentionally not registered anymore. */

static unsigned int mj_rec_polling_cbr(unsigned int ctx)
{
    static int mj_rec_countdown;
    static int mj_rec_hs_prev;
    static int last_lv = -1, last_menu = -1, last_hs = -1, last_started = -1;

    (void)ctx;
    int hs = get_halfshutter_pressed();
    int menu = gui_menu_shown();
    int hs_pressed_now = hs && !mj_rec_hs_prev;
    mj_rec_hs_prev = hs;

    if (lv != last_lv || menu != last_menu || hs != last_hs || mj_rec_started != last_started)
    {
        MJ_TRACE("state lv=%d menu=%d hs=%d started=%d frames=%d",
                 lv, menu, hs, mj_rec_started, FrameCount);
        mj_logf("state lv=%d menu=%d hs=%d started=%d frames=%d free=%d/%d",
                lv, menu, hs, mj_rec_started, FrameCount,
                GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

        last_lv = lv;
        last_menu = menu;
        last_hs = hs;
        last_started = mj_rec_started;
    }

    if (hs_pressed_now && !mj_rec_started)
    {
        LEDBLUE = LEDON;
        msleep(20);
        LEDBLUE = LEDOFF;
    }

    mj_rec_draw_status();

    if (!display_idle())
    {
        mj_rec_countdown = 5;
    }
    else if (!hs)
    {
        if (mj_rec_countdown)
            mj_rec_countdown--;
    }

    if (hs_pressed_now)
    {
        MJ_TRACE("half-press edge lv=%d menu=%d started=%d countdown=%d",
                 lv, menu, mj_rec_started, mj_rec_countdown);
        mj_logf("half-press edge lv=%d menu=%d started=%d countdown=%d free=%d/%d",
                lv, menu, mj_rec_started, mj_rec_countdown,
                GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    }

    if (mj_rec_start_request && !mj_rec_started)
    {
        mj_rec_start_request = 0;
        MJ_TRACE("start requested (menu)");

        if (mj_rec_enter_lv())
        {
            if (!mj_rec_start(1))
            {
                mj_rec_fail_reason = MJ_REC_FAIL_START;
                mj_rec_report_failure();
            }
        }
        else
        {
            MJ_TRACE("start aborted: LV not entered");
            mj_rec_fail_reason = MJ_REC_FAIL_START;
            mj_rec_report_failure();
            bmp_printf(FONT_MED, 10, 10,
                       "MJ-rec: cannot enter LV (state=%d mode=%d)   ",
                       gui_state, CURRENT_GUI_MODE);
        }
    }
    else if (mj_rec_stop_request)
    {
        mj_rec_stop_request = 0;
        MJ_TRACE("stop requested (menu)");

        if (gui_menu_shown())
        {
            gui_stop_menu();
            for (int i = 0; i < 20 && gui_menu_shown(); i++)
                msleep(50);
        }

        mj_rec_stop();
    }
    else if (lv && !menu && hs_pressed_now)
    {
        if (mj_rec_started)
        {
            MJ_TRACE("half-press stop");
            mj_logf("half-press stop frames=%d", FrameCount);
            mj_rec_stop();
        }
        else
        {
            MJ_TRACE("half-press start");
            mj_logf("half-press start");

            if (mj_rec_countdown)
            {
                for (int i = 0; i < 10; i++)
                {
                    msleep(50);
                    if (!get_halfshutter_pressed())
                    {
                        MJ_TRACE("start aborted: half-press released");
                        return 0;
                    }
                }
            }

            if (!mj_rec_start(1))
            {
                mj_rec_fail_reason = MJ_REC_FAIL_START;
                mj_rec_report_failure();
            }
        }
    }

    if (mj_rec_started && !lv)
        mj_rec_stop();

    return 0;
}

static void mj_rec_poll_task(void* unused)
{
    (void)unused;
    mj_rec_poll_running = 1;

    /* Let boot/GUI settle, then prove the task runs with a visible message.
     * No card I/O here: FIO from a fresh task can block before the first poll. */
    msleep(3000);
    MJ_TRACE("poll task started free=%d/%d",
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_logf("poll task started t=%d free=%d/%d",
            (int)get_ms_clock_value(),
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

    uint32_t last_rec_log = 0;

    while (!mj_rec_quit)
    {
        mj_rec_polling_cbr(0);

        /* Heap watchdog: stop and finalize the AVI while Canon can still
         * allocate.  Do this before copying another frame. */
        if (mj_rec_started && (mj_rec_lowmem || mj_heap_stop_now()))
        {
            int m = GetFreeMemForMalloc();
            int M = GetFreeMemForAllocateMemory();
            mj_rec_lowmem = 1;
            MJ_TRACE("heap guard: stopping m=%d M=%d", m, M);
            mj_logf("heap guard: stopping m=%d M=%d", m, M);

            /* Capture the final traces before closing the file. */
            if (ml_trace_enabled())
                ml_trace_snapshot();

            mj_rec_stop();
            statusbar_message("MJ-rec: low memory stop", 5000);
            bmp_printf(FONT_MED, 0, 60, "MJ-rec: low memory, stopped");
            msleep(1000);
            continue;
        }

        /* A card write error or a failed split stops the clip.  Auto-split
         * itself does not reach this block. */
        if (mj_rec_started && (mj_rec_limit_hit || mj_rec_write_error))
        {
            int limit = mj_rec_limit_hit;
            MJ_TRACE("file %s: stopping frames=%d limit=%d err=%d reason=%d",
                     limit ? "cap" : "write error", FrameCount,
                     mj_rec_limit_hit, mj_rec_write_error, mj_rec_fail_reason);
            mj_logf("file %s: stopping frames=%d limit=%d err=%d reason=%d",
                    limit ? "cap" : "write error", FrameCount,
                    mj_rec_limit_hit, mj_rec_write_error, mj_rec_fail_reason);

            if (gui_menu_shown())
            {
                gui_stop_menu();
                for (int i = 0; i < 20 && gui_menu_shown(); i++)
                    msleep(50);
            }

            if (ml_trace_enabled())
                ml_trace_snapshot();

            mj_rec_stop();
            if (mj_rec_write_error || mj_rec_fail_reason != MJ_REC_FAIL_NONE)
            {
                mj_rec_report_failure();
                bmp_printf(FONT_MED, 0, 60, "%s", mj_rec_fail_message());
            }
            else
            {
                statusbar_message("MJ-rec: size cap", 3000);
                bmp_printf(FONT_MED, 0, 60, "MJ-rec: size cap");
            }
            msleep(1000);
            continue;
        }

        /* With the ROM hook installed, Canon's LV task pushes each frame into
         * mj_rec_hook_frame().  Only poll if the hook is unavailable. */
        if (mj_rec_started && !mj_rec_patched)
            mj_rec_capture_frame();

        /* If the hook was installed but never fires, fall back to polling so
         * the module still produces a (slower) recording. */
        if (mj_rec_started && mj_rec_patched && FrameCount == 0)
        {
            uint32_t now = get_ms_clock_value();
            if (now - mj_rec_start_time > 2000)
            {
                int uerr = mj_rec_hook_remove();

                /* If the qscale patch is what stalled the encoder, restore it
                 * before polling; Canon then resumes producing LV frames. */
                int had_lvq = mj_rec_lvq_instr_patched;
                mj_rec_lvq_restore();

                MJ_TRACE("hook no frames in 2s, unpatch=%d, lvq_restored=%d, polling fallback",
                         uerr, had_lvq);
                mj_logf("hook no frames in 2s, unpatch=%d, lvq_restored=%d, polling fallback",
                        uerr, had_lvq);
            }
        }

        /* While recording, keep a small persistent trace so the last second
         * before an Err99 survives.  This is diagnostics only. */
        if (mj_rec_started)
        {
            uint32_t now = get_ms_clock_value();
            if (now - last_rec_log >= 1000)
            {
                last_rec_log = now;
                /* Keep the per-second line out of the card log: repeated
                 * FIO open/append during recording showed a steadily falling
                 * malloc counter on hardware.  Debug -> DebugMsg Log still
                 * captures this line through the ML trace ring. */
                uint32_t level = cli();
                RIFFFILE* rf = (RIFFFILE*)mjpeg;
                uint32_t file_size = rf ? *rf->pFileSize + rf->index_curpos : 0;
                sei(level);
                MJ_TRACE("rec frames=%d drop=%d lvsize=%d cur=%d fio=%d chunk=%d/%d full=%d/%d patched=%d bufsz=%d wdt=%d wsize=%d file=%u cap=%u free=%d/%d",
                         FrameCount, DropCount, (int)lvsize,
                         CurrentBufIndex, FioBufIndex,
                         chunk_size[0], chunk_size[1],
                         FioBufFull[0], FioBufFull[1], mj_rec_patched,
                         mj_rec_active_bufsz, FioTime, mj_last_write_size,
                         (unsigned)file_size,
                         (unsigned)mj_rec_filecap_bytes(),
                         GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
            }
        }
        else
        {
            last_rec_log = 0;
        }

        msleep(mj_rec_started ? (1000 / mj_rec_active_fps) : 50);
    }

    mj_rec_poll_running = 0;
}

static unsigned int mjrec_init()
{
    MJ_TRACE("module init");
    mj_rec_quit = 0;

    /* Do not touch the card here: module init runs very early and card I/O
     * made the module disappear after a crash.  The poll task sleeps for
     * 3 seconds before doing anything. */
    mj_rec_menu_register();

    /* Menu callbacks were not firing for this module, so init is the only
     * reliable starting point. */
    mj_rec_poll_task_started = 1;
    task_create("MJpeg_Poll_task", 0x1a, 0x4000, mj_rec_poll_task, 0);

    /* Buffers and the writer task are created lazily in mj_rec_prepare(),
     * when the user actually starts recording. */

    return 0;
}

static unsigned int mjrec_deinit()
{
    MJ_TRACE("deinit started=%d buf0=%x buf1=%x",
             mj_rec_started,
             (unsigned)fiobuf[0], (unsigned)fiobuf[1]);
    mj_mem_trace("deinit enter");

    if (mj_rec_started)
        mj_rec_stop();

    /* mj_rec_stop() restores these on the normal path; repeat them here in
     * case Stop returned early or the module is unloaded while recording. */
    mj_rec_lvq_restore();

    for (int i = 0; i < 1000 && mj_rec_hook_busy; i++)
        msleep(1);

    int uerr = mj_rec_hook_remove();
    MJ_TRACE("deinit unpatch err=%d", uerr);

    mj_rec_quit = 1;
    for (int i = 0; i < 100 && (mj_rec_poll_running || mj_rec_writer_running); i++)
        msleep(10);

    if (!mj_rec_poll_running && !mj_rec_writer_running)
        mj_rec_free_buffers();

    mj_mem_trace("deinit done");
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(mjrec_init)
    MODULE_DEINIT(mjrec_deinit)
MODULE_INFO_END()

MODULE_CBRS_START()
    // MODULE_CBR(CBR_CUSTOM_PICTURE_TAKING, mj_rec_take, 0)
    // Polled from mj_rec_poll_task instead; CBR_SHOOT_TASK does not fire here.
    // MODULE_CBR(CBR_SHOOT_TASK, mj_rec_polling_cbr, 0)
    // MODULE_CBR(CBR_VSYNC, mj_rec_raw_vsync, 0)
    // MODULE_CBR(CBR_DISPLAY_FILTER, mj_rec_preview, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(mj_rec_fps_index)
    MODULE_CONFIG(mj_rec_delay_index)
    MODULE_CONFIG(mj_rec_size)
    MODULE_CONFIG(mj_rec_buf_index)
    MODULE_CONFIG(mj_rec_lvq_index)
    MODULE_CONFIG(mj_rec_hook_enabled)
    MODULE_CONFIG(mj_rec_log_enabled)
    MODULE_CONFIG(mj_rec_filecap_index)
MODULE_CONFIGS_END()

/* No property handlers: the old PROP_ISO/PROP_SHUTTER registration corrupted
 * the 450D property list and froze the GUI.  The recorder does not need them. */
