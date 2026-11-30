/**
 * romjpeg - probe the 450D ROM JPEG pipeline.
 *
 * Investigation tool only; see investigations/rom-jpeg/README.md.
 *
 * Safe actions read the ImagePlayDriver state, call one pure ROM helper and
 * validate a synthetic DirectPrint "A" struct.  The decode action is hidden
 * behind romjpeg.decode_unsafe=1.  It is disabled by default: the current
 * job block hard-hangs the camera when the IMPD task starts.
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <shoot.h>
#include <fio-ml.h>
#include <config.h>
#include <gui-common.h>
#include <propvalues.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>
#include <mem.h>
#include "patch.h"

#include "rj_test_jpeg.h"
#include "rj_test_jpeg_320.h"
#include "picojpeg.h"
#include "jpeg_common.h"
#include <jpeg-rom.h>
#include <jpeg-rom-decode.h>

/* Verified 450D 1.1.0 ROM1 entries (see investigations/rom-jpeg/README.md). */
#define RJ_DP_GCD              0xFFA77890u
#define RJ_DP_CHECK_JPEG_INFO  0xFFA897ACu
#define RJ_DP_EXEC_DECODE      0xFFA8B91Cu
#define RJ_IMPD_EXEC_DECODE    0xFFC4A628u
#define RJ_IMPD_DECODE_WORKER  0xFFC47214u
#define RJ_IMPD_INIT           0xFFC49C24u
#define RJ_IMPD_CLEANUP        0xFFC55A28u  /* release handles + type-10 notify */
#define RJ_MALLOC              0xFFD0679Cu
#define RJ_ALLOC_MEMORY        0xFFD16D74u
#define RJ_FREE_MEMORY         0xFFD16DB4u
#define RJ_POST_QUEUE          0xFFCFE4C4u
#define RJ_IMPD_OPS            0xFFC46B9Cu
#define RJ_DP_GET_RESOURCE     0xFFA8BDD8u
#define RJ_DP_RELEASE_RESOURCE 0xFFA8BD88u
#define RJ_DP_CREATE_PACK_MEMORY 0xFFAA2E48u
#define RJ_DP_DELETE_PACK_MEMORY 0xFFAA3000u
#define RJ_GET_TASK_INFO       0xFFD282ECu

/* EnoJPEG4 software decoder (memory-buffer API).  Static RE only so far; the
 * pixel-decode half has no in-ROM caller.  See investigations/rom-jpeg/eno-jpeg4.md. */
#define RJ_ENO_OPEN_MEMORY     0xFFBCB50Cu
#define RJ_ENO_GET_SIZE        0xFFBCD898u
#define RJ_ENO_GET_NCOMP       0xFFBCD960u
#define RJ_ENO_DECODE          0xFFBCB940u
#define RJ_ENO_DECODE_IMAGE    0xFFBCE8B0u
#define RJ_ENO_CLOSE           0xFFBCD694u

/* Capture hook: patch IMPD_ExecuteJpegDecoding's first instruction with a B
 * to an erased-ROM trampoline.  The trampoline loads the module hook address
 * and jumps there; the hook copies the 0x44-byte parameter block. */
#define RJ_CAPTURE_TARGET      0xFFC4A628u
#define RJ_CAPTURE_TARGET_ORIG 0xE92D47F0u  /* push {r4-r9,sl,lr} */
#define RJ_CAPTURE_CAVE        0xFFEC0000u
#define RJ_CAPTURE_CAVE_ORIG   0xFFFFFFFFu
#define RJ_CAPTURE_LDR_PC      0xE51FF004u  /* ldr pc, [pc, #-4] */
#define RJ_CAPTURE_BRANCH      0xEA09D674u  /* b 0xFFEC0000 from 0xFFC4A628 */

/* Second hook: capture every IMPD message posted to the driver queue, so we
 * see the analysis/setup jobs that precede the decode. */
#define RJ_POST_TARGET         0xFFCFE4C4u  /* PostMessageQueue */
#define RJ_POST_TARGET_ORIG    0xE92D45F0u  /* push {r4,r5,r6,r7,r8,sl,lr} */
#define RJ_POST_CAVE           0xFFEC0020u
#define RJ_POST_CAVE_ORIG      0xFFFFFFFFu
#define RJ_POST_BRANCH         0xEA0706D5u  /* b 0xFFEC0020 from 0xFFCFE4C4 */
#define RJ_POST_RET            0xFFCFE4C8u

/* Third hook: type-8 analysis completion callback.  It receives the info
 * struct pointer in r0; copy the filled struct before it is freed/reused. */
#define RJ_INFO_TARGET         0xFFC5361Cu
#define RJ_INFO_TARGET_ORIG    0xE92D4010u  /* push {r4,lr} */
#define RJ_INFO_CAVE           0xFFEC0040u
#define RJ_INFO_CAVE_ORIG      0xFFFFFFFFu
#define RJ_INFO_BRANCH         0xEA09B287u  /* b 0xFFEC0040 from 0xFFC5361C */
#define RJ_INFO_RET            0xFFC53620u

#define RJ_RD32(a) (*(volatile uint32_t *)(uintptr_t)(a))

/* Decode test sizing.  The output is deliberately much larger than a
 * 160x120 YUV/RGB frame so a wrong stride cannot walk off the end. */
#define RJ_JPG_ALLOC      (64 * 1024)
#define RJ_OUT_BYTES      (256 * 1024)
#define RJ_CANARY_BYTES   4096
#define RJ_OUT_ALLOC      (RJ_OUT_BYTES + RJ_CANARY_BYTES)

CONFIG_INT("romjpeg.decode_unsafe", rj_decode_unsafe, 0);
CONFIG_INT("romjpeg.decode_scale", rj_decode_scale, 0);
CONFIG_INT("romjpeg.decode_max_kb", rj_decode_max_kb, 4096);
CONFIG_INT("romjpeg.jpeg_lowmem", rj_jpeg_lowmem, 0);
CONFIG_INT("romjpeg.memlog", rj_memlog, 1);
CONFIG_INT("romjpeg.settle_ms", rj_settle_ms, 1000);
CONFIG_INT("romjpeg.burst_runs", rj_burst_runs, 8);
CONFIG_INT("romjpeg.burst_scale", rj_burst_scale, 0);
CONFIG_INT("romjpeg.burst_max_kb", rj_burst_max_kb, 4096);
CONFIG_INT("romjpeg.burst_gap_ms", rj_burst_gap_ms, 0);
CONFIG_INT("romjpeg.resource", rj_resource_enabled, 0);
CONFIG_INT("romjpeg.capture", rj_capture_enabled, 0);
CONFIG_INT("romjpeg.bench", rj_bench_enabled, 0);
CONFIG_INT("romjpeg.bench_runs", rj_bench_runs, 5);
CONFIG_INT("romjpeg.bench_gap_ms", rj_bench_gap_ms, 1000);
CONFIG_INT("romjpeg.bench_hw", rj_bench_hw, 1);
CONFIG_INT("romjpeg.bench_pico", rj_bench_pico_enabled, 1);
CONFIG_INT("romjpeg.bench_card_log", rj_bench_card_log, 1);
CONFIG_INT("romjpeg.bench_settle_ms", rj_bench_settle_ms, 1000);
CONFIG_INT("romjpeg.release_after", rj_release_after, 0);
CONFIG_INT("romjpeg.release_mode", rj_release_mode, 4);
CONFIG_INT("romjpeg.eno", rj_eno_enabled, 0);
CONFIG_INT("romjpeg.encode", rj_encode_enabled, 0);
CONFIG_INT("romjpeg.encode_input", rj_encode_input, 0);
CONFIG_INT("romjpeg.encode_max", rj_encode_max, 128 * 1024);
CONFIG_INT("romjpeg.verify", rj_verify_enabled, 0);
CONFIG_INT("romjpeg.dump", rj_dump_enabled, 0);

/* Full-scale decode limits.  The JPEG file limit is 8 MB; the output
 * allocation (packed 4:2:0 frame + Y plane + 4 KB) is capped by
 * romjpeg.decode_max_kb.  romjpeg.decode_scale: 0=auto, 1/2/4/8=forced. */
#define RJ_DECODE_MAX_DIM 8192
#define RJ_DECODE_MAX_FILE (8u * 1024u * 1024u)

static uint32_t rj_decode_max_alloc(void)
{
    int kb = rj_decode_max_kb;
    if (kb < 256)
        kb = 256;
    if (kb > 16384)
        kb = 16384;
    return (uint32_t)kb * 1024u;
}

static int rj_scale_valid(int s)
{
    return s == 1 || s == 2 || s == 4 || s == 8;
}

static int rj_choose_scale(int w, int h, uint32_t max_alloc)
{
    for (int scale = 1; scale <= 8; scale *= 2)
    {
        if ((w % scale) || (h % scale))
            continue;

        int sw = w / scale;
        int sh = h / scale;

        /* Packed 4:2:0 uses width*3/2 bytes per row and pairs of rows.
         * Keep both output axes even so the stride and Y extraction are
         * exact; scale 8 of some valid source sizes would be odd. */
        if ((sw & 1) || (sh & 1))
            continue;

        uint32_t fbytes = (uint32_t)sw * (uint32_t)sh * 3 / 2;
        uint32_t total = fbytes + (uint32_t)sw * (uint32_t)sh + 4096;
        if (total <= max_alloc)
            return scale;
    }
    return 0;
}

static volatile int rj_busy;
static int rj_source_keep;
static volatile int rj_decode_called;
static volatile int rj_decode_result;
static volatile int rj_decode_in_progress;
static volatile int rj_release_active;
static volatile int rj_notify_count;
static uint32_t rj_notify_template[0x80 / 4] __attribute__((aligned(32)));
static volatile uint64_t rj_decode_cb_us;
static volatile int rj_pico_quiet;
static volatile int rj_last_wait = -1;
static volatile int rj_last_called = -1;
static volatile int rj_last_result = -1;
static volatile int rj_last_post = -1;
static uint32_t rj_oneshot_enter_ms;
static uint32_t rj_oneshot_setup_ms;
static uint32_t rj_oneshot_engine_ms;
static uint32_t rj_oneshot_teardn_ms;
static uint32_t rj_oneshot_settle_ms;
static uint32_t rj_oneshot_decode_ms;
static volatile int rj_encode_called;
static volatile int rj_encode_status;
static volatile uint32_t rj_encode_size;

/* Defined with the hook flags; the decode path logs this so a run can be
 * proved hook-free (or identified as confounded) from ROMJPEG.LOG.  Returns
 * a bitmask: 1=capture, 2=post, 4=info. */
static int rj_log_hook_state(const char *where);

/* Transfer the decode output to the caller when a decode->encode roundtrip
 * is requested.  The decode probe normally frees its output itself. */
static volatile int rj_decode_keep;
static uint8_t *rj_kept_yuv;
static uint8_t *rj_kept_yuv_raw;
static int rj_kept_yuv_canon;
static int rj_kept_w;
static int rj_kept_h;

/* ------------------------------------------------------------------------- */
/* logging                                                                   */
/* ------------------------------------------------------------------------- */

static const char *rj_drive(void)
{
    struct card_info *card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

/* Write every line immediately.  A decode probe can hang, so a buffered log
 * would be lost with the battery.  Card I/O is skipped while the ML menu is
 * open, to avoid the menu->shooting transition race. */
static void rj_logf(const char *fmt, ...)
{
    char line[256];
    char path[48];

    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    if (n < 0)
        return;
    if (n > (int)sizeof(line) - 1)
        n = sizeof(line) - 1;

    printf("[ROMJPEG] %s\n", line);

    if (!rj_bench_card_log)
        return;

    if (gui_menu_shown())
        return;

    int p = snprintf(path, sizeof(path), "%s:/ML/LOGS/ROMJPEG.LOG", rj_drive());
    if (p <= 0 || p >= (int)sizeof(path))
        return;

    FILE *f = FIO_CreateFileOrAppend(path);
    if (!f)
        return;

    FIO_WriteFile(f, line, n);
    FIO_WriteFile(f, "\n", 1);
    FIO_CloseFile(f);
}

/* run_in_separate_task() closes the menu and immediately starts the task.
 * Canon takes a moment to finish the GUI transition; doing card I/O or
 * touching the display in that window has produced Err99 on this port. */
static int rj_wait_gui_idle(void)
{
    /* Give Canon time to finish the menu close, LiveView restart and any
     * pending card I/O before the first log write. */
    msleep(2000);

    for (int i = 0; i < 50; i++)
    {
        if (!gui_menu_shown() && !PLAY_MODE)
            return 1;
        msleep(100);
    }

    return 0;
}

static int rj_enter(void)
{
    if (rj_busy)
    {
        rj_logf("busy; wait for the previous probe to finish");
        return 0;
    }
    rj_busy = 1;

    if (!rj_wait_gui_idle())
    {
        rj_logf("aborted: GUI did not become idle");
        rj_busy = 0;
        return 0;
    }

    return 1;
}

static void rj_leave(void)
{
    rj_busy = 0;
}

/* ------------------------------------------------------------------------- */
/* task / globals                                                            */
/* ------------------------------------------------------------------------- */

typedef int (*rj_get_task_info_t)(int, int *);

static void rj_dump_current_task(void)
{
    int info[100];
    memset(info, 0, sizeof(info));

    rj_get_task_info_t get_task_info = (rj_get_task_info_t)RJ_GET_TASK_INFO;
    int r = get_task_info(0, info);
    if (r == 0)
    {
        char *name = (char *)(uintptr_t)info[1];
        if (name)
            name++; /* get_task_info points at a length byte; tasks.c skips it */
        rj_logf("current task: name=%s pri=%d", name ? name : "?", info[2]);
    }
    else
    {
        rj_logf("get_task_info(0) failed: %d", r);
    }
}

static void rj_dump_globals(void)
{
    rj_logf("--- ImagePlayDriver globals ---");
    rj_logf("0x30090=%08x 0x30094=%08x 0x300A0=%08x 0x300A8=%08x",
            RJ_RD32(0x30090), RJ_RD32(0x30094),
            RJ_RD32(0x300A0), RJ_RD32(0x300A8));
    rj_logf("0x4E98=%08x 0x4E9C=%08x 0x4EAC=%08x 0x4EBC=%08x",
            RJ_RD32(0x4E98), RJ_RD32(0x4E9C),
            RJ_RD32(0x4EAC), RJ_RD32(0x4EBC));
    rj_logf("0x35780=%08x 0x305A0=%08x 0xDB08=%08x",
            RJ_RD32(0x35780), RJ_RD32(0x305A0), RJ_RD32(0xDB08));
    rj_logf("0x30730=%08x 0x30734=%08x 0x30738=%08x",
            RJ_RD32(0x30730), RJ_RD32(0x30734), RJ_RD32(0x30738));
    rj_logf("0x30740=%08x 0x30744=%08x 0x30748=%08x 0x3074C=%08x",
            RJ_RD32(0x30740), RJ_RD32(0x30744),
            RJ_RD32(0x30748), RJ_RD32(0x3074C));
    rj_logf("IMPD 0x300A4=%08x 0x30100=%08x 0x30098=%08x 0x3009C=%08x",
            RJ_RD32(0x300A4), RJ_RD32(0x30100),
            RJ_RD32(0x30098), RJ_RD32(0x3009C));

    uint32_t q = RJ_RD32(0x30094);
    rj_logf("IMPD queue 0x30094=%08x type=%d count=%d max=%d",
            q, q ? (int)RJ_RD32(q) : -1,
            q ? (int)RJ_RD32(q + 0x18) : -1,
            q ? (int)RJ_RD32(q + 0x1C) : -1);
    rj_logf("last decode: in_progress=%d post=%d wait=%d called=%d result=%d",
            rj_decode_in_progress, rj_last_post, rj_last_wait,
            rj_last_called, rj_last_result);
}

static void rj_dump_all(void)
{
    if (!rj_enter())
        return;

    rj_logf("=== ROM JPEG probe: tasks and globals ===");
    rj_logf("PLAY_MODE=%d gui_menu_shown=%d", PLAY_MODE ? 1 : 0,
            gui_menu_shown() ? 1 : 0);

    rj_dump_globals();
    rj_dump_current_task();

    rj_logf("=== done ===");
    rj_leave();
}

/* ------------------------------------------------------------------------- */
/* pure ROM call                                                             */
/* ------------------------------------------------------------------------- */

typedef int (*rj_gcd_t)(int, int);

static void rj_test_gcd(void)
{
    if (!rj_enter())
        return;

    rj_logf("=== pure ROM call ===");
    int g = ((rj_gcd_t)RJ_DP_GCD)(12, 18);
    rj_logf("Dp_GetGreatestCommonDivisor(12,18) = %d (expected 6)", g);
    rj_leave();
}

/* ------------------------------------------------------------------------- */
/* Dp_CheckJpegInfo                                                          */
/* ------------------------------------------------------------------------- */

typedef int (*rj_check_jpeg_info_t)(int, void *);

static uint8_t rj_info[0x200] __attribute__((aligned(32)));

static void rj_test_check_info(void)
{
    if (!rj_enter())
        return;

    static const struct
    {
        int w, h;
        uint32_t size;
    } cases[] = {
        { 160, 120, 0x4000 },
        { 534, 356, 0x100000 },
        { 4272, 2848, 0x400000 },
    };

    rj_check_jpeg_info_t check = (rj_check_jpeg_info_t)RJ_DP_CHECK_JPEG_INFO;

    rj_logf("=== Dp_CheckJpegInfo (synthetic A struct) ===");

    for (int idx = 0; idx <= 1; idx++)
    {
        for (unsigned c = 0; c < COUNT(cases); c++)
        {
            for (int type = 0; type <= 2; type++)
            {
                memset(rj_info, 0, sizeof(rj_info));

                /* Recovered from Dp_CheckJpegInfo / Dp_ExecuteJpegDecoding:
                 * +0x44 is a per-index 32-bit size, +0x4C/+0x50 are u16
                 * width/height, +0x5A is a u16, +0xB0 is a u8 type. */
                *(uint32_t *)(rj_info + 0x44 + idx * 4) = cases[c].size;
                *(uint16_t *)(rj_info + 0x4C + idx * 2) = (uint16_t)cases[c].w;
                *(uint16_t *)(rj_info + 0x50 + idx * 2) = (uint16_t)cases[c].h;
                *(uint16_t *)(rj_info + 0x5A) = 0;
                rj_info[0xB0] = (uint8_t)type;

                int r = check(idx, rj_info);
                rj_logf("idx=%d type=%d %dx%d size=0x%x -> 0x%08x",
                        idx, type, cases[c].w, cases[c].h,
                        (unsigned)cases[c].size, (unsigned)r);
            }
        }
    }

    rj_leave();
}

/* ------------------------------------------------------------------------- */
/* driver resource                                                           */
/* ------------------------------------------------------------------------- */

typedef void (*rj_void_fn_t)(void);

static void rj_test_resource(void)
{
    if (!rj_enter())
        return;

    rj_logf("=== ImagePlayDriver resource ===");

    if (PLAY_MODE)
    {
        rj_logf("skipped: camera is in playback mode");
        rj_leave();
        return;
    }

    uint32_t before = RJ_RD32(0x4E98);
    rj_logf("before: [0x4E98]=%08x [0x300A8]=%08x",
            before, RJ_RD32(0x300A8));

    if (before)
    {
        /* Never release a handle we did not acquire; Canon may own it. */
        rj_logf("driver already held; skipping acquire/release");
        rj_leave();
        return;
    }

    ((rj_void_fn_t)RJ_DP_GET_RESOURCE)();
    uint32_t held = RJ_RD32(0x4E98);
    rj_logf("acquired: [0x4E98]=%08x [0x300A8]=%08x",
            held, RJ_RD32(0x300A8));

    ((rj_void_fn_t)RJ_DP_RELEASE_RESOURCE)();
    rj_logf("released: [0x4E98]=%08x [0x300A8]=%08x",
            RJ_RD32(0x4E98), RJ_RD32(0x300A8));

    rj_leave();
}

/* ------------------------------------------------------------------------- */
/* decode test                                                               */
/* ------------------------------------------------------------------------- */

typedef int (*rj_dp_exec_decode_t)(int, void *, void *, void *);
typedef void *(*rj_impd_exec_decode_t)(void *, void *, void (*)(int, int), uint32_t);
typedef void *(*rj_malloc_t)(int);
typedef void *(*rj_alloc_t)(int);
typedef void (*rj_free_t)(void *);
typedef int (*rj_post_queue_t)(void *, void *, int);
typedef int (*rj_create_pack_t)(const void *, int);

static uint8_t  rj_a[0x200] __attribute__((aligned(32)));
static uint32_t rj_block[0x44 / 4] __attribute__((aligned(32)));

static void rj_decode_cbr(int tag, int result)
{
    rj_decode_cb_us = get_us_clock_value();

    /* The release function posts a type-10 copy of the request, which calls
     * this same callback again.  Do not let that second call overwrite the
     * real decode result or be mistaken for a new job. */
    if (rj_release_active)
    {
        rj_notify_count++;
        return;
    }

    rj_decode_result = result;
    rj_decode_called = 1;
}

/* Run Canon's playback release path (0xFFC55A28) after a successful decode.
 * It releases the six ImagePlayDriver handles and posts a type-10 copy of
 * the request.  Wait for that replay callback before the caller frees the
 * JPEG/output buffers and the PackMemory suite.  Returns 0 if the type-10
 * callback never arrived; the caller must then leak, not free. */
static const uint32_t rj_release_handle_addrs[8] =
{
    0xDB54, 0xDB58, 0xDB5C, 0xDB60,
    0xDB64, 0xDB68, 0xDB6C, 0xDB70
};

/* mode 0 = off, 1 = cleanup only, 2 = cleanup + type-10 copy,
 * 3 = type-10 copy only.  The type-10 request is a copy of the type-1
 * request with only the type field changed, as captured from playback. */
static int rj_release_mode_effective(void)
{
    int mode = rj_release_mode;
    if (mode == 0 && rj_release_after)
        mode = 4;
    if (mode < 0 || mode > 4)
        mode = 0;
    return mode;
}

static int rj_release_cleanup(void *orig_req)
{
    int mode = rj_release_mode_effective();
    if (!mode)
        return 1;

    uint32_t before[8];
    uint32_t after[8];
    int m0 = GetFreeMemForMalloc();
    int M0 = GetFreeMemForAllocateMemory();
    for (int i = 0; i < 8; i++)
        before[i] = RJ_RD32(rj_release_handle_addrs[i]);

    rj_release_active = 1;
    rj_notify_count = 0;

    if (mode == 1 || mode == 2)
        ((rj_void_fn_t)RJ_IMPD_CLEANUP)();

    int pr = -1;
    int manual = 0;
    if (mode == 2 || mode == 3)
    {
        void *req = ((rj_malloc_t)RJ_MALLOC)(0x80);
        if (req)
        {
            memcpy(req, rj_notify_template, 0x80);
            uint32_t *r = (uint32_t *)req;
            r[1] = 10;
            r[3] = (uint32_t)(uintptr_t)rj_decode_cbr;
            manual = 1;
            pr = ((rj_post_queue_t)RJ_POST_QUEUE)(
                (void *)(uintptr_t)RJ_RD32(0x30094), req, 0);
        }
        else
        {
            pr = -2;
        }
    }
    else if (mode == 4)
    {
        /* Re-post the original request itself as type 10.  The type-10
         * handler frees it; the original 140-byte/run leak disappears. */
        if (orig_req)
        {
            uint32_t *r = (uint32_t *)orig_req;
            r[1] = 10;
            r[3] = (uint32_t)(uintptr_t)rj_decode_cbr;
            manual = 2;
            pr = ((rj_post_queue_t)RJ_POST_QUEUE)(
                (void *)(uintptr_t)RJ_RD32(0x30094), orig_req, 0);
        }
        else
        {
            pr = -3;
        }
    }

    /* Type 10 does not call the request callback; wait for the queue to
     * drain, then inspect the heap to see whether the request was freed. */
    int count = -1;
    for (int i = 0; i < 50; i++)
    {
        uint32_t q = RJ_RD32(0x30094);
        count = q ? (int)RJ_RD32(q + 0x18) : -1;
        if (count == 0)
            break;
        msleep(10);
    }

    rj_release_active = 0;
    for (int i = 0; i < 8; i++)
        after[i] = RJ_RD32(rj_release_handle_addrs[i]);

    int m1 = GetFreeMemForMalloc();
    int M1 = GetFreeMemForAllocateMemory();
    rj_logf("release mode=%d manual=%d post=%d notify=%d q=%d dm=%d dM=%d",
            mode, manual, pr, rj_notify_count, count,
            m1 - m0, M1 - M0);
    rj_logf("release handles before: %08x %08x %08x %08x %08x %08x %08x %08x",
            before[0], before[1], before[2], before[3],
            before[4], before[5], before[6], before[7]);
    rj_logf("release handles after:  %08x %08x %08x %08x %08x %08x %08x %08x",
            after[0], after[1], after[2], after[3],
            after[4], after[5], after[6], after[7]);

    if (mode == 1)
    {
        /* Cleanup only: no callback is expected.  Proceed when the queue
         * is empty.  The heap delta tells whether the original request was
         * freed by the cleanup path. */
        return count == 0 ? 1 : 0;
    }

    /* Modes 2/3/4: the posted type-10 job must be accepted and consumed. */
    return (pr == 0 && count == 0) ? 1 : 0;
}

static uintptr_t rj_align32(uintptr_t p)
{
    return (p + 31) & ~(uintptr_t)31;
}

static void rj_log_bytes(const char *tag, const uint8_t *p, int n)
{
    char line[256];
    int pos = snprintf(line, sizeof(line), "%s:", tag);

    for (int i = 0; i < n && pos < (int)sizeof(line) - 4; i++)
        pos += snprintf(line + pos, sizeof(line) - pos, " %02x", p[i]);

    rj_logf("%s", line);
}

/* Write a binary dump next to the log, for offline format analysis. */
static void rj_write_bin(const char *name, const uint8_t *p, int n)
{
    char path[64];
    int q = snprintf(path, sizeof(path), "%s:/%s", rj_drive(), name);

    if (q <= 0 || q >= (int)sizeof(path))
        return;

    FILE *f = FIO_CreateFile(path);
    if (!f)
    {
        rj_logf("bin: create %s failed", path);
        return;
    }

    int wr = FIO_WriteFile(f, p, n);
    FIO_CloseFile(f);
    rj_logf("bin: %s %d/%d bytes", path, wr, n);
}

/* FIO/DMA can write a whole sector past the requested data (PITFALLS 15.2b).
 * Every FIO read buffer therefore needs sector slack; the 32 extra bytes let
 * us align the JPEG start without eating into that slack. */
#define RJ_FIO_SLACK 1024

extern int GetSizeOfMaxRegion(int *max_region);

static void rj_log_mem(const char *where)
{
    if (!rj_memlog)
        return;

    int amax = -1;
    if (GetSizeOfMaxRegion(&amax) != 0)
        amax = -1;

    rj_logf("mem %s: mfree=%d afree=%d amax=%d", where,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory(), amax);
}

static void rj_log_state(const char *where)
{
    if (!rj_memlog)
        return;

    rj_logf("state %s: 4E98=%08x 4E9C=%08x 4EAC=%08x 4EBC=%08x 35780=%08x",
            where,
            (unsigned)RJ_RD32(0x4E98), (unsigned)RJ_RD32(0x4E9C),
            (unsigned)RJ_RD32(0x4EAC), (unsigned)RJ_RD32(0x4EBC),
            (unsigned)RJ_RD32(0x35780));
    rj_logf("state %s: 30090=%08x 30094=%08x 300A0=%08x 300A4=%08x "
            "300A8=%08x 30098=%08x 3009C=%08x 30100=%08x 305A0=%08x "
            "DB08=%08x",
            where,
            (unsigned)RJ_RD32(0x30090), (unsigned)RJ_RD32(0x30094),
            (unsigned)RJ_RD32(0x300A0), (unsigned)RJ_RD32(0x300A4),
            (unsigned)RJ_RD32(0x300A8), (unsigned)RJ_RD32(0x30098),
            (unsigned)RJ_RD32(0x3009C), (unsigned)RJ_RD32(0x30100),
            (unsigned)RJ_RD32(0x305A0), (unsigned)RJ_RD32(0xDB08));
}

/* Do not take/give the ROM ImagePlayer semaphores (0x4EAC, 0x30098) from a
 * module task.  They are ROM/VxWorks objects, not module-created semaphores;
 * passing them to take_semaphore() hung the module task in testing.  Read
 * their pointer values in rj_log_state() only. */

/* Read a JPEG with sector slack and a 32-byte aligned start.  Returns 0 and
 * fills data/raw/size; raw is the pointer to pass to fio_free(). */
static int rj_read_jpeg_file(const char *path, const char *tag,
                             uint8_t **out_data, uint8_t **out_raw,
                             uint32_t *out_size)
{
    *out_data = NULL;
    *out_raw = NULL;
    *out_size = 0;

    uint32_t size = 0;
    if (FIO_GetFileSize(path, &size) != 0 || size == 0 ||
        size > (RJ_DECODE_MAX_FILE))
    {
        rj_logf("%s: %s missing or too large (%d)", tag, path, (int)size);
        statusbar_message("RJ: missing or too large", 0);
        return -1;
    }

    uint32_t alloc = size + RJ_FIO_SLACK + 32;
    if (alloc < 4096)
        alloc = 4096;

    uint8_t *raw = fio_malloc(alloc);
    if (!raw)
    {
        rj_logf("%s: allocation failed (%d)", tag, (int)alloc);
        statusbar_message("RJ: file alloc failed", 0);
        return -2;
    }

    uint8_t *data = (uint8_t *)rj_align32((uintptr_t)raw);
    memset(data, 0xA5, size + RJ_FIO_SLACK);

    FILE *f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
    {
        rj_logf("%s: open failed", tag);
        statusbar_message("RJ: file open failed", 0);
        fio_free(raw);
        return -3;
    }

    int rd = FIO_ReadFile(f, data, size);
    FIO_CloseFile(f);
    if (rd != (int)size)
    {
        rj_logf("%s: read %d/%d", tag, rd, (int)size);
        statusbar_message("RJ: short file read", 0);
        fio_free(raw);
        return -4;
    }

    int touched = 0;
    for (uint32_t i = 0; i < RJ_FIO_SLACK; i++)
    {
        if (data[size + i] != 0xA5)
            touched++;
    }

    const char *an = mem_block_allocator_name(raw);
    rj_logf("%s: %s size=%d alloc=%d align=%d allocator=%s slack=%d/%d",
            tag, path, (int)size, (int)alloc,
            (int)((uintptr_t)data & 31), an ? an : "?",
            touched, RJ_FIO_SLACK);
    rj_log_mem("after file read");

    *out_data = data;
    *out_raw = raw;
    *out_size = size;
    return 0;
}


/* The ROM engine writes packed 4:2:0:
 *   row stride = width * 3 / 2
 *   each 6-byte group = U, Y0, V, Y1, Y2, Y3
 * U/V are signed chroma (0 = neutral). */
static void rj_extract_y(const uint8_t *packed, uint8_t *y, int w, int h)
{
    int stride = (w * 3) / 2;
    int groups = w / 4;

    for (int r = 0; r < h; r++)
    {
        const uint8_t *row = packed + r * stride;
        uint8_t *dst = y + r * w;

        for (int g = 0; g < groups; g++)
        {
            const uint8_t *p = row + g * 6;
            dst[g * 4 + 0] = p[1];
            dst[g * 4 + 1] = p[3];
            dst[g * 4 + 2] = p[4];
            dst[g * 4 + 3] = p[5];
        }
    }
}

/* Allocate the decode output: prefer the ML heap, fall back to Canon's
 * large-buffer allocator for frames that exceed the fio_malloc limit. */
static void rj_free_buffer(void *p, int canon)
{
    if (!p)
        return;
    if (canon)
        ((rj_free_t)RJ_FREE_MEMORY)(p);
    else
        fio_free(p);
}

static void rj_dump_y_stats(const uint8_t *out, int w, int h)
{
    int n = w * h;
    int nz = 0, vmin = 255, vmax = 0;
    uint32_t sum = 0;

    for (int i = 0; i < n; i++)
    {
        uint8_t b = out[i];
        if (b) nz++;
        if (b < vmin) vmin = b;
        if (b > vmax) vmax = b;
        sum += b;
    }

    rj_logf("Y stats: nonzero=%d/%d min=%d max=%d mean=%d",
            nz, n, vmin, vmax, (int)(sum / (uint32_t)n));

    rj_log_bytes("Y[0..31]", out, 32);
    rj_log_bytes("Y[mid..]", out + n / 2, 32);
    rj_log_bytes("Y[end..]", out + n - 32, 32);
}

static void rj_eno_sample(const char *tag, const uint8_t *out,
                          uint32_t w, uint32_t h, uint32_t ncomp,
                          int x, int y);

static void rj_queue_decode(const uint8_t *jpeg, int jpeg_size,
                            int w, int h, const char *tag, int skip_check,
                            int scale)
{
    int keep = rj_decode_keep;
    rj_decode_keep = 0;
    rj_source_keep = 0;

    rj_oneshot_enter_ms = 0;
    rj_oneshot_setup_ms = 0;
    rj_oneshot_engine_ms = 0;
    rj_oneshot_teardn_ms = 0;
    rj_oneshot_settle_ms = 0;
    rj_oneshot_decode_ms = 0;

    uint64_t t_fn_start = get_us_clock_value();
    uint64_t t_enter_done = 0;
    uint64_t t_post_us = 0;
    uint64_t t_cb_us = 0;

    if (!rj_enter())
        return;

    t_enter_done = get_us_clock_value();
    rj_oneshot_enter_ms = (uint32_t)((t_enter_done - t_fn_start) / 1000);

    if (rj_log_hook_state("decode start"))
        rj_logf("warning: a capture hook is installed; NOT a clean no-hook run");

    rj_log_mem("job start");
    rj_log_state("job start");

    if (scale < 1 || scale > 8 || (w % scale) || (h % scale))
    {
        rj_logf("aborted: bad scale %d for %dx%d", scale, w, h);
        statusbar_message("RJ: bad scale", 0);
        rj_leave();
        return;
    }

    int sw = w / scale;
    int sh = h / scale;

    rj_logf("=== decode %dx%d queue (%s) scale=%d out=%dx%d ===",
            w, h, tag, scale, sw, sh);
    rj_logf("PLAY_MODE=%d image=%dx%d jpeg=%d bytes",
            PLAY_MODE ? 1 : 0, w, h,
            (int)jpeg_size);

    if (PLAY_MODE)
    {
        rj_logf("skipped: camera is in playback mode");
        statusbar_message("RJ: camera in playback", 0);
        rj_leave();
        return;
    }

    if ((sw & 1) || (sh & 1))
    {
        rj_logf("aborted: output %dx%d must be even (packed 4:2:0 stride); use another scale",
                sw, sh);
        statusbar_message("RJ: odd output size", 0);
        rj_leave();
        return;
    }

    uint32_t stride_bytes = ((uint32_t)sw * 3) / 2;
    uint32_t frame_bytes = stride_bytes * (uint32_t)sh;
    uint32_t y_bytes = (uint32_t)sw * (uint32_t)sh;
    uint32_t alloc_bytes = frame_bytes + y_bytes + 4096;

    if (jpeg_size <= 0 || jpeg_size > (int)RJ_DECODE_MAX_FILE ||
        w <= 0 || h <= 0 || w > RJ_DECODE_MAX_DIM || h > RJ_DECODE_MAX_DIM ||
        sw <= 0 || sh <= 0)
    {
        rj_logf("aborted: unsupported size (jpeg=%d %dx%d frame=%d)",
                jpeg_size, w, h, (int)frame_bytes);
        statusbar_message("RJ: unsupported size", 0);
        rj_leave();
        return;
    }

    if ((w & 7) || (h & 7))
    {
        rj_logf("aborted: %dx%d dimensions must be multiples of 8",
                w, h);
        statusbar_message("RJ: size not multiple of 8", 0);
        rj_leave();
        return;
    }

    uint32_t max_alloc = rj_decode_max_alloc();
    if (alloc_bytes > max_alloc)
    {
        char sb[56];
        snprintf(sb, sizeof(sb), "RJ: need %d KB, cap %d",
                 (int)(alloc_bytes / 1024), rj_decode_max_kb);
        rj_logf("aborted: need %d bytes (frame+Y), max_kb=%d; use scale > 1 or raise romjpeg.decode_max_kb",
                (int)alloc_bytes, rj_decode_max_kb);
        statusbar_message(sb, 0);
        rj_leave();
        return;
    }

    if (RJ_RD32(0x4E98) != 0)
    {
        rj_logf("skipped: driver already held ([0x4E98]=%08x)",
                RJ_RD32(0x4E98));
        statusbar_message("RJ: driver busy", 0);
        rj_leave();
        return;
    }

    if (skip_check || (w == 320 && h == 240))
    {
        /* Dp_CheckJpegInfo is not a general validator: slot 1 is exactly
         * 160x120, slot 0 requires width >= 640.  Playback's 320x240
         * preview and the file test do not use it. */
        rj_logf("skip Dp_CheckJpegInfo (tag=%s)", tag);
    }
    else
    {
        /* A: descriptor.  Slot 1 is exactly 160x120; slot 0 is >=640 wide. */
        memset(rj_a, 0, sizeof(rj_a));
        *(uint32_t *)(rj_a + 0x44 + 1 * 4) = jpeg_size;
        *(uint16_t *)(rj_a + 0x4C + 1 * 2) = w;
        *(uint16_t *)(rj_a + 0x50 + 1 * 2) = h;
        *(uint16_t *)(rj_a + 0x5A) = 0;
        rj_a[0xB0] = 0;

        rj_logf("A idx1: size=%d w=%d h=%d type=%d fmt=%d",
                (int)*(uint32_t *)(rj_a + 0x48),
                (int)*(uint16_t *)(rj_a + 0x4E),
                (int)*(uint16_t *)(rj_a + 0x52),
                (int)*(uint16_t *)(rj_a + 0x5A), rj_a[0xB0]);

        int chk = ((rj_check_jpeg_info_t)RJ_DP_CHECK_JPEG_INFO)(1, rj_a);
        rj_logf("Dp_CheckJpegInfo(1, A) = 0x%08x", (unsigned)chk);

        if (chk != 0)
        {
            /* Some sizes are accepted only in slot 0.  Retry with idx=0. */
            memset(rj_a, 0, sizeof(rj_a));
            *(uint32_t *)(rj_a + 0x44) = jpeg_size;
            *(uint16_t *)(rj_a + 0x4C) = w;
            *(uint16_t *)(rj_a + 0x50) = h;
            *(uint16_t *)(rj_a + 0x5A) = 0;
            rj_a[0xB0] = 0;

            rj_logf("A idx0: size=%d w=%d h=%d type=%d fmt=%d",
                    (int)*(uint32_t *)(rj_a + 0x44),
                    (int)*(uint16_t *)(rj_a + 0x4C),
                    (int)*(uint16_t *)(rj_a + 0x50),
                    (int)*(uint16_t *)(rj_a + 0x5A), rj_a[0xB0]);

            chk = ((rj_check_jpeg_info_t)RJ_DP_CHECK_JPEG_INFO)(0, rj_a);
            rj_logf("Dp_CheckJpegInfo(0, A) = 0x%08x", (unsigned)chk);
        }

        if (chk != 0)
        {
            rj_logf("aborted: A rejected before decode");
            rj_leave();
            return;
        }
    }

    rj_logf("step: allocating buffers");

    uint8_t *jpg_raw = NULL;
    int jpg_canon = 0;
    int jpg_direct = 0;
    uint8_t *jpg = (uint8_t *)jpeg;

    if (rj_jpeg_lowmem)
    {
        jpg_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(jpeg_size + 4096);
        if (jpg_raw)
        {
            jpg = (uint8_t *)rj_align32((uintptr_t)jpg_raw);
            memset(jpg, 0, jpeg_size + 4096);
            memcpy(jpg, jpeg, jpeg_size);
            jpg_canon = 1;
        }
    }
    else if (((uintptr_t)jpeg & 31) == 0)
    {
        jpg_direct = 1;
    }
    else
    {
        /* Unaligned caller buffer: use a high-memory aligned copy. */
        jpg_raw = fio_malloc(jpeg_size + 4096);
        if (jpg_raw)
        {
            jpg = (uint8_t *)rj_align32((uintptr_t)jpg_raw);
            memset(jpg, 0, jpeg_size + 4096);
            memcpy(jpg, jpeg, jpeg_size);
        }
    }

    uint8_t *out_raw = fio_malloc(alloc_bytes);
    int out_canon = 0;

    if (!out_raw)
    {
        out_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(alloc_bytes);
        out_canon = 1;
        rj_logf("step: fio_malloc failed; Canon output=%08x",
                (unsigned)(uintptr_t)out_raw);
    }

    if ((!jpg_direct && !jpg_raw) || !out_raw)
    {
        rj_logf("aborted: allocation failed (src=%08x jpg=%08x out=%08x)",
                (unsigned)(uintptr_t)jpeg, (unsigned)(uintptr_t)jpg_raw,
                (unsigned)(uintptr_t)out_raw);
        statusbar_message("RJ: buffer alloc failed", 0);
        rj_free_buffer(jpg_raw, jpg_canon);
        rj_free_buffer(out_raw, out_canon);
        rj_leave();
        return;
    }

    uint8_t *out = (uint8_t *)rj_align32((uintptr_t)out_raw);
    const char *jan = jpg_direct ? "direct" : (jpg_canon ? "canon" : "fio");
    const char *oan = out_canon ? "canon" : "fio";
    rj_logf("step: buffers jpg=%08x (%s) out=%08x (%s) src=%08x align=%d",
            (unsigned)(uintptr_t)jpg, jan, (unsigned)(uintptr_t)out, oan,
            (unsigned)(uintptr_t)jpeg, (int)((uintptr_t)jpeg & 31));
    if (jpg_raw)
    {
        const char *an = mem_block_allocator_name(jpg_raw);
        rj_logf("step: jpg copy allocator=%s size=%d", an ? an : "?",
                jpeg_size + 4096);
    }
    rj_log_mem("after alloc");

    clean_d_cache();

    rj_logf("IMPD init flag=%08x task=%08x",
            RJ_RD32(0x300A4), RJ_RD32(0x30100));
    if (RJ_RD32(0x300A4) != 1)
    {
        rj_logf("step: calling IMP_InitializeImagePlayDriver");
        ((rj_void_fn_t)RJ_IMPD_INIT)();
        msleep(500);
        rj_logf("after init: flag=%08x task=%08x",
                RJ_RD32(0x300A4), RJ_RD32(0x30100));
    }

    if (RJ_RD32(0x30100) == 0)
    {
        rj_logf("aborted: IMPD task handle is zero");
        rj_free_buffer(jpg_raw, jpg_canon);
        rj_free_buffer(out_raw, out_canon);
        rj_leave();
        return;
    }

    rj_logf("step: acquiring driver");
    ((rj_void_fn_t)RJ_DP_GET_RESOURCE)();
    uint32_t held = RJ_RD32(0x4E98);
    rj_logf("driver: [0x4E98]=%08x [0x300A8]=%08x",
            held, RJ_RD32(0x300A8));

    if (!held)
    {
        rj_logf("aborted: driver acquire failed");
        statusbar_message("RJ: driver acquire failed", 0);
        rj_free_buffer(jpg_raw, jpg_canon);
        rj_free_buffer(out_raw, out_canon);
        rj_leave();
        return;
    }

    rj_logf("step: wrapping JPEG in PackMemory");
    uint32_t old_pack = RJ_RD32(0x4EBC);
    rj_logf("pack: before [0x4EBC]=%08x", old_pack);

    if (old_pack != 0)
    {
        rj_logf("aborted: [0x4EBC] already holds a suite");
        ((rj_void_fn_t)RJ_DP_RELEASE_RESOURCE)();
        rj_free_buffer(jpg_raw, jpg_canon);
        rj_free_buffer(out_raw, out_canon);
        rj_leave();
        return;
    }

    int pk = ((rj_create_pack_t)RJ_DP_CREATE_PACK_MEMORY)(jpg,
                                                          jpeg_size);
    uint32_t suite = RJ_RD32(0x4EBC);
    rj_logf("pack: create ret=%d suite=%08x", pk, suite);

    if (pk != 0 || suite == 0)
    {
        rj_logf("aborted: Dp_CreatePackMemory failed");
        statusbar_message("RJ: PackMemory failed", 0);
        if (suite)
            ((rj_void_fn_t)RJ_DP_DELETE_PACK_MEMORY)();
        ((rj_void_fn_t)RJ_DP_RELEASE_RESOURCE)();
        rj_free_buffer(jpg_raw, jpg_canon);
        rj_free_buffer(out_raw, out_canon);
        rj_leave();
        return;
    }

    rj_logf("step: building block");
    /* Corrected layout, confirmed by the type-1 worker at 0xFFC47214:
     * +0x00 PackMemory suite handle (not the raw JPEG address), +0x04 size,
     * +0x08/+0x0C source w/h, +0x14 YUV output, +0x18 output stride,
     * +0x1C/+0x20 x/y, +0x24/+0x28 output w/h, +0x2C/+0x30 Pfil1/PreRes,
     * +0x34..+0x40 xxa/xxb/xya/xyb.  The worker calls PackMem's
     * IsSuiteSignature/IsChunkSignature accessors on +0x00. */
    memset(rj_block, 0, sizeof(rj_block));
    rj_block[0x00 / 4] = suite;                      /* PackMemory suite */
    rj_block[0x04 / 4] = jpeg_size;          /* JPEG input size */
    rj_block[0x08 / 4] = w;         /* source width */
    rj_block[0x0C / 4] = h;        /* source height */
    rj_block[0x10 / 4] = 0;
    rj_block[0x14 / 4] = (uint32_t)(uintptr_t)out;   /* YUV output address */
    rj_block[0x18 / 4] = sw;         /* output base width */
    rj_block[0x1C / 4] = 0;                          /* x */
    rj_block[0x20 / 4] = 0;                          /* y */
    rj_block[0x24 / 4] = sw;         /* output width */
    rj_block[0x28 / 4] = sh;         /* output height */
    rj_block[0x2C / 4] = scale;                      /* Pfil1 */
    rj_block[0x30 / 4] = scale;                      /* PreRes */
    rj_block[0x34 / 4] = 1;                          /* xxa */
    rj_block[0x38 / 4] = 1;                          /* xxb */
    rj_block[0x3C / 4] = 1;                          /* xya */
    rj_block[0x40 / 4] = 1;                          /* xyb */

    rj_decode_called = 0;
    rj_decode_result = -1;
    rj_decode_in_progress = 1;
    rj_last_wait = -1;
    rj_last_called = -1;
    rj_last_result = -1;

    uint32_t q = RJ_RD32(0x30094);
    rj_logf("queue=%08x type=%d count=%d max=%d",
            q, q ? (int)RJ_RD32(q) : -1,
            q ? (int)RJ_RD32(q + 0x18) : -1,
            q ? (int)RJ_RD32(q + 0x1C) : -1);

    rj_logf("step: malloc IMPD request");
    uint32_t t0 = get_ms_clock_value();
    void *req = ((rj_malloc_t)RJ_MALLOC)(0x80);
    rj_logf("request=%08x", (unsigned)(uintptr_t)req);

    if (!req)
    {
        rj_logf("aborted: IMPD request allocation failed");
        statusbar_message("RJ: request alloc failed", 0);
        ((rj_void_fn_t)RJ_DP_DELETE_PACK_MEMORY)();
        ((rj_void_fn_t)RJ_DP_RELEASE_RESOURCE)();
        rj_free_buffer(jpg_raw, jpg_canon);
        rj_free_buffer(out_raw, out_canon);
        rj_leave();
        return;
    }

    uint32_t *r = (uint32_t *)req;
    r[0] = RJ_IMPD_OPS;
    r[1] = 1;
    r[2] = 0;
    r[3] = (uint32_t)(uintptr_t)rj_decode_cbr;
    r[4] = 0x524A;
    memcpy((uint8_t *)req + 0x14, rj_block, 0x44);
    memcpy(rj_notify_template, req, 0x80);

    rj_logf("step: posting IMPD queue");
    statusbar_message("RJ: posting IMPD", 0);
    uint32_t q0 = q ? RJ_RD32(q + 0x18) : 0xFFFFFFFF;
    uint32_t t_post = get_ms_clock_value();
    t_post_us = get_us_clock_value();
    rj_oneshot_setup_ms = (uint32_t)((t_post_us - t_enter_done) / 1000);
    int pr = ((rj_post_queue_t)RJ_POST_QUEUE)((void *)(uintptr_t)q, req, 0);
    rj_last_post = pr;

    if (pr != 0)
    {
        rj_logf("step: deleting PackMemory after post failure");
        ((rj_void_fn_t)RJ_DP_DELETE_PACK_MEMORY)();
        ((rj_void_fn_t)RJ_DP_RELEASE_RESOURCE)();
        rj_decode_in_progress = 0;
        rj_last_wait = -2;
        rj_last_called = rj_decode_called;
        rj_last_result = rj_decode_result;
        rj_logf("post failed=%d; released [0x4E98]=%08x [0x300A8]=%08x",
                pr, RJ_RD32(0x4E98), RJ_RD32(0x300A8));
        statusbar_message("RJ: post failed", 0);
        rj_free_buffer(jpg_raw, jpg_canon);
        rj_free_buffer(out_raw, out_canon);
        rj_leave();
        return;
    }

    /* Canon's playback path holds the ImagePlayDriver lock while the job
     * runs.  Hold it for up to 3 s (the whole decode window) so a worker that
     * needs the driver does not lose it early; then release and give a
     * lock-waiting task one more second.  Poll at 10 ms for a usable timing. */
    int waiting = 1;
    for (int i = 0; i < 300; i++)
    {
        if (rj_decode_called)
        {
            waiting = 0;
            break;
        }
        msleep(10);
    }

    ((rj_void_fn_t)RJ_DP_RELEASE_RESOURCE)();

    if (waiting != 0)
    {
        for (int i = 0; i < 100; i++)
        {
            if (rj_decode_called)
            {
                waiting = 0;
                break;
            }
            msleep(10);
        }
    }

    uint32_t t_cb = get_ms_clock_value();
    t_cb_us = rj_decode_cb_us ? rj_decode_cb_us : get_us_clock_value();
    rj_oneshot_engine_ms = (uint32_t)((t_cb_us - t_post_us) / 1000);
    uint32_t dt = t_cb - t0;
    uint32_t wait_ms = t_cb - t_post;
    uint32_t q1 = q ? RJ_RD32(q + 0x18) : 0xFFFFFFFF;
    rj_last_wait = waiting;
    rj_last_called = rj_decode_called;
    rj_last_result = rj_decode_result;
    rj_decode_in_progress = 0;
    char sb[64];
    snprintf(sb, sizeof(sb), "RJ p=%d w=%d c=%d r=%d q=%d",
             pr, waiting, rj_decode_called, rj_decode_result, (int)q1);
    statusbar_message(sb, 0);
    rj_logf("post=%d wait=%d called=%d result=%d, total=%d ms, post_to_cb=%d ms",
            pr, waiting, rj_decode_called, rj_decode_result,
            (int)dt, (int)wait_ms);
    rj_logf("queue count %d -> %d, IMPD state=%08x",
            (int)q0, (int)q1, RJ_RD32(0x30090));
    rj_logf("released [0x4E98]=%08x [0x300A8]=%08x",
            RJ_RD32(0x4E98), RJ_RD32(0x300A8));

    rj_log_mem("after job");
    rj_log_state("after job");

    int ti[64];
    memset(ti, 0, sizeof(ti));
    int tr = ((rj_get_task_info_t)RJ_GET_TASK_INFO)((int)RJ_RD32(0x30100), ti);
    if (tr == 0)
    {
        char *tn = (char *)(uintptr_t)ti[1];
        if (tn) tn++;
        rj_logf("task: %s pri=%d", tn ? tn : "?", ti[2]);
    }
    else
    {
        rj_logf("task info ret=%d handle=%08x", tr, RJ_RD32(0x30100));
    }

    if (waiting != 0)
    {
        rj_logf("timeout: IMPD did not call back");
        rj_logf("pack suite %08x and buffers left allocated; reboot",
                suite);
        statusbar_message("RJ: decode timeout", 0);
        if (jpg_direct)
            rj_source_keep = 1;
        /* Do not free the buffers or the PackMemory suite: the queued job
         * may still use them.  The driver lock is already released, so
         * Canon's menu/display should remain usable.  Keep rj_busy set. */
        return;
    }

    if (rj_decode_result != 0)
    {
        rj_logf("decode failed result=%d; not dumping", rj_decode_result);
        rj_logf("reboot before another attempt");
        statusbar_message("RJ decode failed", 0);
        ((rj_void_fn_t)RJ_DP_DELETE_PACK_MEMORY)();
        rj_free_buffer(jpg_raw, jpg_canon);
        rj_free_buffer(out_raw, out_canon);
        rj_leave();
        return;
    }

    if (rj_release_after || rj_release_mode)
    {
        if (!rj_release_cleanup(req))
        {
            rj_logf("release: no type-10 completion; leaking buffers, reboot");
            statusbar_message("RJ: release failed", 0);
            if (jpg_direct)
                rj_source_keep = 1;
            return;
        }
        rj_logf("release cleanup completed");
        rj_log_mem("after release");
        rj_log_state("after release");
    }

    /* The output buffer may be cacheable; make the DMA writes visible. */
    clean_d_cache();

    rj_logf("format: packed 4:2:0 U,Y0,V,Y1,Y2,Y3 stride=%d frame=%d",
            (int)stride_bytes, (int)frame_bytes);

    char yname[32], uvname[32];
    snprintf(yname, sizeof(yname), "ROMJPEG%s.Y", tag);
    snprintf(uvname, sizeof(uvname), "ROMJPEG%s.YUV", tag);

    /* The Y plane is written into the spare tail of the output allocation,
     * so no second heap allocation is needed. */
    uint8_t *yplane = out + frame_bytes;
    rj_extract_y(out, yplane, sw, sh);
    rj_dump_y_stats(yplane, sw, sh);
    rj_eno_sample("Y", yplane,
                  sw, sh, 1, sw / 16, sh / 16);
    rj_eno_sample("Y", yplane,
                  sw, sh, 1, sw * 5 / 8, sh / 4);
    rj_eno_sample("Y", yplane,
                  sw, sh, 1, sw * 7 / 8, sh / 4);
    rj_eno_sample("Y", yplane,
                  sw, sh, 1, sw * 5 / 8, sh * 3 / 4);
    rj_eno_sample("Y", yplane,
                  sw, sh, 1, sw * 7 / 8, sh * 3 / 4);

    if (rj_dump_enabled)
    {
        rj_write_bin(yname, yplane, sw * sh);
        rj_write_bin(uvname, out, frame_bytes);
    }
    else
    {
        rj_logf("dump: disabled (romjpeg.dump=0)");
    }

    rj_logf("step: deleting PackMemory");
    ((rj_void_fn_t)RJ_DP_DELETE_PACK_MEMORY)();
    rj_logf("pack after delete: [0x4EBC]=%08x", RJ_RD32(0x4EBC));

    rj_free_buffer(jpg_raw, jpg_canon);

    if (keep)
    {
        rj_kept_yuv = out;
        rj_kept_yuv_raw = out_raw;
        rj_kept_yuv_canon = out_canon;
        rj_kept_w = sw;
        rj_kept_h = sh;
        rj_logf("kept decode output for roundtrip: yuv=%08x raw=%08x (%s)",
                (unsigned)(uintptr_t)out, (unsigned)(uintptr_t)out_raw,
                out_canon ? "canon" : "fio");
    }
    else
    {
        rj_free_buffer(out_raw, out_canon);
    }

    uint64_t t_teardn_end = get_us_clock_value();
    if (t_cb_us)
        rj_oneshot_teardn_ms = (uint32_t)((t_teardn_end - t_cb_us) / 1000);

    rj_log_mem("after free");
    rj_log_state("after free");

    int settle = rj_settle_ms;
    if (settle < 0)
        settle = 0;
    if (settle > 5000)
        settle = 5000;
    rj_oneshot_settle_ms = (uint32_t)settle;
    rj_oneshot_decode_ms = rj_oneshot_setup_ms + rj_oneshot_engine_ms +
                           rj_oneshot_teardn_ms;

    /* Let the card and Canon's DMA state settle before the task exits. */
    if (settle)
        msleep(settle);

    rj_leave();
}

static void rj_test_decode(void)
{
    rj_queue_decode(rj_test_jpeg, RJ_TEST_JPEG_SIZE,
                    RJ_TEST_JPEG_WIDTH, RJ_TEST_JPEG_HEIGHT, "160", 0, 1);
}

static void rj_test_decode_320(void)
{
    rj_queue_decode(rj_test_jpeg_320, RJ_TEST_JPEG_320_SIZE,
                    RJ_TEST_JPEG_320_WIDTH, RJ_TEST_JPEG_320_HEIGHT, "320", 1, 1);
}

/* Minimal SOF parser for the ROMTEST.JPG probe. */
static int rj_jpeg_dims(const uint8_t *d, int n, int *w, int *h)
{
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8)
        return -1;

    int i = 2;
    while (i + 4 <= n)
    {
        if (d[i] != 0xFF)
        {
            i++;
            continue;
        }

        int m = d[i + 1];
        if (m == 0xD8 || m == 0xD9 || (m >= 0xD0 && m <= 0xD7))
        {
            i += 2;
            continue;
        }

        int len = (d[i + 2] << 8) | d[i + 3];
        if (len < 2 || i + 2 + len > n)
            break;

        if (m == 0xC0 || m == 0xC1)
        {
            if (len < 7 || i + 9 > n)
                break;
            *h = (d[i + 5] << 8) | d[i + 6];
            *w = (d[i + 7] << 8) | d[i + 8];
            return (*w > 0 && *h > 0) ? 0 : -1;
        }

        if (m == 0xC2)
            return -2; /* progressive: not supported by the engine */

        i += 2 + len;
    }

    return -1;
}

static uint8_t *rj_loaded_jpeg;
static uint8_t *rj_loaded_raw;
static int rj_loaded_size;
static int rj_loaded_w;
static int rj_loaded_h;
static int rj_loaded_scale;
static int rj_loaded_canon;

static void rj_test_file(void)
{
    uint64_t t_action_start = get_us_clock_value();

    /* Let the menu->shooting transition settle before touching the card. */
    msleep(2000);
    uint64_t t_menu_done = get_us_clock_value();

    rj_logf("=== decode ROMTEST.JPG queue ===");

    if (PLAY_MODE)
    {
        rj_logf("skipped: camera is in playback mode");
        return;
    }

    char path[64];
    snprintf(path, sizeof(path), "%s:/ROMTEST.JPG", rj_drive());

    uint8_t *data = NULL;
    uint8_t *data_raw = NULL;
    uint32_t size = 0;
    if (rj_read_jpeg_file(path, "file", &data, &data_raw, &size) != 0)
        return;

    int w = 0, h = 0;
    int d = rj_jpeg_dims(data, size, &w, &h);
    if (d != 0)
    {
        rj_logf("file: dims ret=%d (need baseline SOF0/SOF1)", d);
        statusbar_message("RJ: bad JPEG header", 0);
        fio_free(data_raw);
        return;
    }

    uint32_t max_alloc = rj_decode_max_alloc();
    int scale = rj_decode_scale;
    if (scale != 0 && !rj_scale_valid(scale))
    {
        rj_logf("file: invalid decode_scale=%d, using auto", scale);
        scale = 0;
    }
    if (scale == 0)
        scale = rj_choose_scale(w, h, max_alloc);
    if (scale == 0)
    {
        rj_logf("file: no usable scale for %dx%d (max_kb=%d)",
                w, h, rj_decode_max_kb);
        statusbar_message("RJ: no usable scale", 0);
        fio_free(data_raw);
        return;
    }

    int sw = w / scale;
    int sh = h / scale;
    rj_logf("file: %s size=%d dims=%dx%d scale=%d out=%dx%d max_kb=%d",
            path, (int)size, w, h, scale, sw, sh, rj_decode_max_kb);
    uint64_t t_file_done = get_us_clock_value();
    rj_queue_decode(data, (int)size, w, h, "file", 1, scale);
    if (!rj_source_keep)
        fio_free(data_raw);
    uint64_t t_action_done = get_us_clock_value();

    rj_logf("oneshot timing: action=%d menu=%d file=%d enter=%d setup=%d engine=%d teardn=%d settle=%d decode=%d ms",
            (int)((t_action_done - t_action_start) / 1000),
            (int)((t_menu_done - t_action_start) / 1000),
            (int)((t_file_done - t_menu_done) / 1000),
            (int)rj_oneshot_enter_ms, (int)rj_oneshot_setup_ms,
            (int)rj_oneshot_engine_ms, (int)rj_oneshot_teardn_ms,
            (int)rj_oneshot_settle_ms, (int)rj_oneshot_decode_ms);
}

static void rj_burst_file(void)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    if (!rj_enter())
        return;

    char path[64];
    snprintf(path, sizeof(path), "%s:/ROMTEST.JPG", rj_drive());

    int runs = rj_burst_runs;
    if (runs < 1)
        runs = 1;
    if (runs > 32)
        runs = 32;

    int scale = rj_burst_scale;
    if (scale != 0 && scale != 1 && scale != 2 && scale != 4 && scale != 8)
        scale = 0;

    int gap = rj_burst_gap_ms;
    if (gap < 0)
        gap = 0;
    if (gap > 1000)
        gap = 1000;

    rj_logf("=== native JPEG burst: runs=%d scale=%d max_kb=%d gap=%d ===",
            runs, scale, rj_burst_max_kb, gap);

    uint64_t t0 = get_us_clock_value();
    int ok = 0;

    for (int i = 0; i < runs; i++)
    {
        jpeg_rom_image_t img;
        int r = jpeg_rom_decode_file(path, scale, rj_burst_max_kb, &img);

        rj_logf("burst %d/%d: ret=%d", i + 1, runs, r);

        if (r != JPEG_ROM_DECODE_OK)
        {
            rj_logf("burst stopped: err=%d (reboot if timeout/release)",
                    r);
            break;
        }

        rj_logf("burst %d: %dx%d scale=%d bytes=%d",
                i + 1, img.w, img.h, img.scale, (int)img.bytes);

        jpeg_rom_decode_free(&img);
        ok++;

        rj_logf("burst %d mem: mfree=%d afree=%d 4E98=%08x 4EBC=%08x",
                i + 1, GetFreeMemForMalloc(), GetFreeMemForAllocateMemory(),
                RJ_RD32(0x4E98), RJ_RD32(0x4EBC));

        if (gap)
            msleep(gap);
    }

    uint64_t dt = get_us_clock_value() - t0;
    rj_logf("burst done: ok=%d/%d total=%d ms",
            ok, runs, (int)(dt / 1000));

    rj_leave();
#else
    rj_logf("native decoder not compiled; build with ML_JPEG_DECODER=rom");
    statusbar_message("RJ: native decoder not built", 0);
#endif
}

static void rj_load_romtest(void)
{
    msleep(2000);
    rj_logf("=== load ROMTEST.JPG ===");

    if (PLAY_MODE)
    {
        rj_logf("skipped: camera is in playback mode");
        return;
    }

    char path[64];
    snprintf(path, sizeof(path), "%s:/ROMTEST.JPG", rj_drive());

    uint8_t *data = NULL;
    uint8_t *data_raw = NULL;
    uint32_t size = 0;
    if (rj_read_jpeg_file(path, "file", &data, &data_raw, &size) != 0)
        return;

    int w = 0, h = 0;
    int d = rj_jpeg_dims(data, size, &w, &h);
    if (d != 0)
    {
        rj_logf("file: dims ret=%d (need baseline SOF0/SOF1)", d);
        statusbar_message("RJ: bad JPEG header", 0);
        fio_free(data_raw);
        return;
    }

    uint32_t max_alloc = rj_decode_max_alloc();
    int scale = rj_decode_scale;
    if (scale != 0 && !rj_scale_valid(scale))
    {
        rj_logf("loaded: invalid decode_scale=%d, using auto", scale);
        scale = 0;
    }
    if (scale == 0)
        scale = rj_choose_scale(w, h, max_alloc);
    if (scale == 0)
    {
        rj_logf("loaded: no usable scale for %dx%d (max_kb=%d)",
                w, h, rj_decode_max_kb);
        statusbar_message("RJ: no usable scale", 0);
        fio_free(data_raw);
        return;
    }

    if (rj_loaded_raw)
        rj_free_buffer(rj_loaded_raw, rj_loaded_canon);

    rj_loaded_jpeg = data;
    rj_loaded_raw = data_raw;
    rj_loaded_canon = 0;
    rj_loaded_size = (int)size;
    rj_loaded_w = w;
    rj_loaded_h = h;
    rj_loaded_scale = scale;

    rj_logf("loaded: %s size=%d dims=%dx%d scale=%d out=%dx%d max_kb=%d (%s)",
            path, (int)size, w, h, rj_loaded_scale, w / scale, h / scale,
            rj_decode_max_kb, "fio");

    if (rj_loaded_scale == 0)
    {
        rj_logf("loaded: no usable scale; unloading");
        rj_free_buffer(rj_loaded_raw, rj_loaded_canon);
        rj_loaded_jpeg = 0;
        rj_loaded_raw = 0;
        rj_loaded_canon = 0;
        rj_loaded_size = 0;
    }
}

static void rj_decode_loaded(void)
{
    rj_logf("=== decode loaded JPEG ===");

    if (!rj_loaded_jpeg || rj_loaded_size <= 0 || rj_loaded_scale == 0)
    {
        rj_logf("aborted: no loaded JPEG");
        return;
    }

    rj_logf("loaded: size=%d dims=%dx%d scale=%d",
            rj_loaded_size, rj_loaded_w, rj_loaded_h, rj_loaded_scale);

    /* Keep the fio buffer alive through the decode.  Copying the JPEG to Canon
     * low memory, or freeing the fio buffer before the decode, causes Err99 on
     * this port.  The old card-door auto-off path left the SD LED on; the
     * current mode-4 one-shot 640x480 scale-2 test powered off/on cleanly with
     * the SD LED off and the config persisted.  Repeat before relying on it. */
    rj_queue_decode(rj_loaded_jpeg, rj_loaded_size,
                    rj_loaded_w, rj_loaded_h, "loaded", 1, rj_loaded_scale);
}

/* ------------------------------------------------------------------------- */
/* direct type-1 worker                                                      */
/* ------------------------------------------------------------------------- */

typedef int (*rj_worker_t)(void *request);

static volatile int rj_worker_calls;
static volatile int rj_worker_status;

static void rj_worker_cbr(uint32_t tag, uint32_t status)
{
    (void)tag;
    rj_worker_calls++;
    rj_worker_status = (int)status;
}

/* Call the IMPD type-1 worker (0xFFC47214) directly with a local request.
 * This bypasses the queue, the type-8 analysis and the task dispatcher; the
 * worker itself initializes the decode module through 0xFFC3FA60 and waits on
 * the IMPD completion semaphore at 0x30098.  The corrected 0x44 block is used:
 * +0x00 JPEG, +0x14 YUV output. */
static void rj_test_worker(void)
{
    if (!rj_enter())
        return;

    rj_logf("=== decode 160x120 direct worker ===");
    rj_logf("PLAY_MODE=%d image=%dx%d jpeg=%d bytes",
            PLAY_MODE ? 1 : 0, RJ_TEST_JPEG_WIDTH, RJ_TEST_JPEG_HEIGHT,
            (int)RJ_TEST_JPEG_SIZE);

    if (PLAY_MODE)
    {
        rj_logf("skipped: camera is in playback mode");
        rj_leave();
        return;
    }

    rj_logf("IMPD init flag=%08x task=%08x sem=%08x",
            RJ_RD32(0x300A4), RJ_RD32(0x30100), RJ_RD32(0x30098));

    if (RJ_RD32(0x300A4) != 1 || RJ_RD32(0x30098) == 0)
    {
        rj_logf("step: calling IMPD_InitializeImagePlayDriver");
        ((rj_void_fn_t)RJ_IMPD_INIT)();
        msleep(500);
        rj_logf("after init: flag=%08x task=%08x sem=%08x",
                RJ_RD32(0x300A4), RJ_RD32(0x30100), RJ_RD32(0x30098));
    }

    if (RJ_RD32(0x30098) == 0)
    {
        rj_logf("aborted: IMPD completion semaphore is zero");
        rj_leave();
        return;
    }

    rj_logf("step: allocating buffers");
    uint8_t *jpg_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(RJ_JPG_ALLOC + 64);
    uint8_t *out_raw = fio_malloc(RJ_OUT_ALLOC + 64);
    if (!jpg_raw || !out_raw)
    {
        rj_logf("aborted: allocation failed (jpg=%08x out=%08x)",
                (unsigned)(uintptr_t)jpg_raw, (unsigned)(uintptr_t)out_raw);
        if (jpg_raw) ((rj_free_t)RJ_FREE_MEMORY)(jpg_raw);
        if (out_raw) fio_free(out_raw);
        rj_leave();
        return;
    }

    uint8_t *jpg = (uint8_t *)rj_align32((uintptr_t)jpg_raw);
    uint8_t *out = (uint8_t *)rj_align32((uintptr_t)out_raw);
    rj_logf("step: buffers jpg=%08x out=%08x", (unsigned)(uintptr_t)jpg,
            (unsigned)(uintptr_t)out);

    memset(jpg, 0, RJ_JPG_ALLOC);
    memcpy(jpg, rj_test_jpeg, RJ_TEST_JPEG_SIZE);
    memset(out, 0, RJ_OUT_ALLOC);
    clean_d_cache();

    rj_logf("step: building corrected block");
    memset(rj_block, 0, sizeof(rj_block));
    rj_block[0x00 / 4] = (uint32_t)(uintptr_t)jpg;   /* JPEG input */
    rj_block[0x04 / 4] = RJ_TEST_JPEG_SIZE;          /* JPEG size */
    rj_block[0x08 / 4] = RJ_TEST_JPEG_WIDTH;         /* source width */
    rj_block[0x0C / 4] = RJ_TEST_JPEG_HEIGHT;        /* source height */
    rj_block[0x10 / 4] = 0;
    rj_block[0x14 / 4] = (uint32_t)(uintptr_t)out;   /* YUV output */
    rj_block[0x18 / 4] = RJ_TEST_JPEG_WIDTH;         /* output base width */
    rj_block[0x1C / 4] = 0;                          /* x */
    rj_block[0x20 / 4] = 0;                          /* y */
    rj_block[0x24 / 4] = RJ_TEST_JPEG_WIDTH;         /* width */
    rj_block[0x28 / 4] = RJ_TEST_JPEG_HEIGHT;        /* height */
    rj_block[0x2C / 4] = 1;                          /* Pfil1 */
    rj_block[0x30 / 4] = 1;                          /* PreRes */
    rj_block[0x34 / 4] = 1;                          /* xxa */
    rj_block[0x38 / 4] = 1;                          /* xxb */
    rj_block[0x3C / 4] = 1;                          /* xya */
    rj_block[0x40 / 4] = 1;                          /* xyb */

    rj_logf("step: allocating request");
    void *req = ((rj_malloc_t)RJ_MALLOC)(0x80);
    if (!req)
    {
        rj_logf("aborted: request allocation failed");
        ((rj_free_t)RJ_FREE_MEMORY)(jpg_raw);
        fio_free(out_raw);
        rj_leave();
        return;
    }

    memset(req, 0, 0x80);
    uint32_t *r = (uint32_t *)req;
    r[0] = RJ_IMPD_OPS;
    r[1] = 1;                                   /* type 1: decode */
    r[2] = 0;
    r[3] = (uint32_t)(uintptr_t)rj_worker_cbr;  /* callback */
    r[4] = 0x524A;                              /* tag */
    memcpy((uint8_t *)req + 0x14, rj_block, 0x44);

    rj_worker_calls = 0;
    rj_worker_status = -1;
    rj_logf("step: calling worker %08x", RJ_IMPD_DECODE_WORKER);
    statusbar_message("RJ: worker decode", 0);

    uint32_t t0 = get_ms_clock_value();
    int ret = ((rj_worker_t)RJ_IMPD_DECODE_WORKER)(req);
    uint32_t dt = get_ms_clock_value() - t0;

    rj_logf("worker ret=%d calls=%d status=%d, %d ms",
            ret, rj_worker_calls, rj_worker_status, (int)dt);
    rj_logf("req[8]=%08x 0x300B0=%08x 0x300B4=%08x 0x30090=%08x",
            r[2], RJ_RD32(0x300B0), RJ_RD32(0x300B4), RJ_RD32(0x30090));

    clean_d_cache();
    rj_dump_y_stats(out, RJ_TEST_JPEG_WIDTH, RJ_TEST_JPEG_HEIGHT);
    rj_log_bytes("jpeg[0..7]", jpg, 8);

    ((rj_free_t)RJ_FREE_MEMORY)(req);
    ((rj_free_t)RJ_FREE_MEMORY)(jpg_raw);
    fio_free(out_raw);

    rj_leave();
}

/* ------------------------------------------------------------------------- */
/* EnoJPEG4 software decoder probe                                           */
/* ------------------------------------------------------------------------- */

typedef struct
{
    uint32_t width;    /* +0x00 */
    uint32_t height;   /* +0x04 */
    uint32_t stride;   /* +0x08 bytes per line */
    uint32_t bpp;      /* +0x0C 24 for colour, 8 for grayscale */
    uint32_t ncomp;    /* +0x10 3 or 1 */
    uint32_t depth;    /* +0x14 8 */
    uint8_t *out;      /* +0x18 */
    uint32_t reserved; /* +0x1C */
} rj_eno_desc_t;

typedef int (*rj_eno_open_t)(const void *buf, int size, int flags, void **ctx);
typedef int (*rj_eno_get_size_t)(void *ctx, uint32_t *w, uint32_t *h);
typedef int (*rj_eno_get_ncomp_t)(void *ctx, uint32_t *ncomp);
typedef int (*rj_eno_decode_t)(void *ctx, const rj_eno_desc_t *desc, int lines);
typedef int (*rj_eno_decode_image_t)(void *ctx, const rj_eno_desc_t *desc,
                                     int lines, int scale);
typedef void (*rj_eno_close_t)(void *ctx);

static uint8_t *rj_eno_out;

static void rj_eno_sample(const char *tag, const uint8_t *out,
                          uint32_t w, uint32_t h, uint32_t ncomp,
                          int x, int y)
{
    if (x < 0 || y < 0 || (uint32_t)x >= w || (uint32_t)y >= h)
    {
        rj_logf("%s (%d,%d): outside %dx%d", tag, x, y, (int)w, (int)h);
        return;
    }

    const uint8_t *p = out + ((uint32_t)y * w + (uint32_t)x) * ncomp;

    if (ncomp == 3)
    {
        int b = p[0], g = p[1], r = p[2];
        int luma = (77 * r + 150 * g + 29 * b) >> 8;
        rj_logf("%s (%d,%d): B=%d G=%d R=%d luma=%d",
                tag, x, y, b, g, r, luma);
    }
    else
    {
        rj_logf("%s (%d,%d): %d", tag, x, y, p[0]);
    }
}

/* scale: 0 = 1/8, 1 = 1/4, 2 = 1/2, 3 = full. */
static void rj_eno_run(int scale)
{
    void *ctx = 0;
    int r = ((rj_eno_open_t)RJ_ENO_OPEN_MEMORY)(rj_test_jpeg,
                                                RJ_TEST_JPEG_SIZE, 0, &ctx);
    rj_logf("scale=%d open: ret=%08x ctx=%08x", scale, r, ctx);
    if (r || !ctx)
        return;

    uint32_t w = 0, h = 0, ncomp = 0;
    int gs = ((rj_eno_get_size_t)RJ_ENO_GET_SIZE)(ctx, &w, &h);
    int gn = ((rj_eno_get_ncomp_t)RJ_ENO_GET_NCOMP)(ctx, &ncomp);
    rj_logf("scale=%d size: ret=%08x w=%d h=%d ncomp_ret=%08x ncomp=%d",
            scale, gs, (int)w, (int)h, gn, (int)ncomp);

    if (gs || !w || !h)
    {
        rj_logf("scale=%d aborted: jpgRGetSize failed", scale);
        ((rj_eno_close_t)RJ_ENO_CLOSE)(ctx);
        return;
    }

    if (gn || (ncomp != 1 && ncomp != 3))
    {
        rj_logf("scale=%d ncomp query failed; assuming 3", scale);
        ncomp = 3;
    }

    uint32_t div = 1u << (3 - scale);
    uint32_t sw = (w + div - 1) / div;
    uint32_t sh = (h + div - 1) / div;
    uint32_t stride = sw * ncomp;
    uint32_t need = sw * sh * ncomp;

    if (need > RJ_OUT_ALLOC)
    {
        rj_logf("scale=%d aborted: %d bytes needed, buffer has %d",
                scale, (int)need, (int)RJ_OUT_ALLOC);
        ((rj_eno_close_t)RJ_ENO_CLOSE)(ctx);
        return;
    }

    rj_eno_desc_t d;
    memset(&d, 0, sizeof(d));
    d.width = sw;
    d.height = sh;
    d.stride = stride;
    d.bpp = ncomp * 8;
    d.ncomp = ncomp;
    d.depth = 8;
    d.out = rj_eno_out;

    memset(rj_eno_out, 0, RJ_OUT_ALLOC);

    uint32_t t0 = get_ms_clock_value();
    int rd;
    if (scale >= 3)
        rd = ((rj_eno_decode_t)RJ_ENO_DECODE)(ctx, &d, (int)sh);
    else
        rd = ((rj_eno_decode_image_t)RJ_ENO_DECODE_IMAGE)(ctx, &d, (int)sh, scale);
    uint32_t dt = get_ms_clock_value() - t0;

    rj_logf("scale=%d decode: ret=%08x %d ms, %d bytes, %dx%d",
            scale, rd, (int)dt, (int)need, (int)sw, (int)sh);

    int n = (int)need;
    int nz = 0, vmin = 255, vmax = 0;
    uint32_t sum = 0;
    for (int i = 0; i < n; i++)
    {
        uint8_t b = rj_eno_out[i];
        if (b) nz++;
        if (b < vmin) vmin = b;
        if (b > vmax) vmax = b;
        sum += b;
    }
    rj_logf("scale=%d pixels: nonzero=%d/%d min=%d max=%d mean=%d",
            scale, nz, n, vmin, vmax, (int)(sum / (uint32_t)n));

    /* Grayscale ramp at 1/8, then the red/green/blue/white quadrant centres. */
    rj_eno_sample("p", rj_eno_out, sw, sh, ncomp,
                  (int)(sw / 8), (int)(sh / 8));
    rj_eno_sample("p", rj_eno_out, sw, sh, ncomp,
                  (int)(sw * 5 / 8), (int)(sh / 4));
    rj_eno_sample("p", rj_eno_out, sw, sh, ncomp,
                  (int)(sw * 7 / 8), (int)(sh / 4));
    rj_eno_sample("p", rj_eno_out, sw, sh, ncomp,
                  (int)(sw * 5 / 8), (int)(sh * 3 / 4));
    rj_eno_sample("p", rj_eno_out, sw, sh, ncomp,
                  (int)(sw * 7 / 8), (int)(sh * 3 / 4));

    ((rj_eno_close_t)RJ_ENO_CLOSE)(ctx);
}

/* Open a plain memory buffer with jpgROpenMemory and decode it at full size
 * and at 1/2, 1/4 and 1/8.  The test JPEG has a grayscale ramp in the left
 * half and red/green/blue/white quadrants in the right half, so the samples
 * identify the pixel order and the scaled geometry. */
static void rj_test_eno(void)
{
    if (!rj_enter())
        return;

    rj_logf("=== EnoJPEG4 160x120 test ===");
    rj_logf("PLAY_MODE=%d image=%dx%d jpeg=%d bytes",
            PLAY_MODE ? 1 : 0, RJ_TEST_JPEG_WIDTH, RJ_TEST_JPEG_HEIGHT,
            (int)RJ_TEST_JPEG_SIZE);

    rj_eno_out = fio_malloc(RJ_OUT_ALLOC);
    if (!rj_eno_out)
    {
        rj_logf("aborted: output allocation failed");
        rj_leave();
        return;
    }

    for (int scale = 3; scale >= 0; scale--)
        rj_eno_run(scale);

    fio_free(rj_eno_out);
    rj_eno_out = 0;
    rj_leave();
}

/* ------------------------------------------------------------------------- */
/* picojpeg reference decode (benchmark)                                     */
/* ------------------------------------------------------------------------- */




/* Same MCU-to-RGB copy used by stacker/pano, kept small for the benchmark. */
static int rj_picojpeg_decode(const uint8_t *data, int size, uint8_t *out,
                              int cap, int *ow, int *oh, int luma_only,
                              int write_rows)
{
    jpeg_src_t src = { data, size, 0 };
    pjpeg_image_info_t info;

    pjpeg_set_luma_only(luma_only ? 1 : 0);

    unsigned char status = pjpeg_decode_init(&info, jpeg_common_need_bytes, &src, 0);

    if (status)
        return -10 - status;

    int w = info.m_width;
    int h = info.m_height;

    if (!rj_pico_quiet)
        rj_logf("pico info: %dx%d comps=%d mcu=%dx%d mcus=%dx%d scan=%d",
                w, h, info.m_comps, info.m_MCUWidth, info.m_MCUHeight,
                info.m_MCUSPerRow, info.m_MCUSPerCol, (int)info.m_scanType);

    if (w <= 0 || h <= 0 || w > RJ_DECODE_MAX_DIM || h > RJ_DECODE_MAX_DIM)
        return -2;

    if (info.m_comps != 1 && info.m_comps != 3)
    {
        rj_logf("pico: unsupported comps=%d", info.m_comps);
        return -3;
    }

    int in_ncomp = info.m_comps;
    int out_ncomp = luma_only ? 1 : in_ncomp;
    int rows = (write_rows > 0 && write_rows < h) ? write_rows : h;
    if ((uint32_t)w * (uint32_t)rows * (uint32_t)out_ncomp > (uint32_t)cap)
    {
        rj_logf("pico: cap %d too small for %dx%d x%d", cap, w, rows,
                out_ncomp);
        return -2;
    }

    int mcu_w = info.m_MCUWidth;
    int mcu_h = info.m_MCUHeight;

    if (mcu_w < 8 || mcu_h < 8 || (mcu_w & 7) || (mcu_h & 7))
    {
        rj_logf("pico: bad mcu %dx%d", mcu_w, mcu_h);
        return -3;
    }

    int bx = mcu_w / 8;
    int by = mcu_h / 8;

    if (bx <= 0 || by <= 0 || (bx * by) > 4)
    {
        rj_logf("pico: unsupported block layout %dx%d", bx, by);
        return -3;
    }

    int expected = info.m_MCUSPerRow * info.m_MCUSPerCol;
    if (expected <= 0 || expected > 200000)
    {
        rj_logf("pico: bad mcu count %dx%d", info.m_MCUSPerRow,
                info.m_MCUSPerCol);
        return -3;
    }

    int decoded = 0;

    for (int my = 0; my < info.m_MCUSPerCol; my++)
    {
        for (int mx = 0; mx < info.m_MCUSPerRow; mx++)
        {
            status = pjpeg_decode_mcu();

            if (status == PJPG_NO_MORE_BLOCKS)
            {
                if (decoded < expected)
                    return -4;
                goto done;
            }

            if (status)
                return -10 - status;

            decoded++;

            for (int byi = 0; byi < by; byi++)
            {
                for (int bxi = 0; bxi < bx; bxi++)
                {
                    int block = byi * bx + bxi;
                    int off = (info.m_scanType == PJPG_YH1V2)
                            ? (block ? 128 : 0)
                            : block * 64;

                    const uint8_t *R = info.m_pMCUBufR + off;
                    const uint8_t *G = (in_ncomp == 1) ? R : info.m_pMCUBufG + off;
                    const uint8_t *B = (in_ncomp == 1) ? R : info.m_pMCUBufB + off;

                    int gx = mx * mcu_w + bxi * 8;
                    int gy = my * mcu_h + byi * 8;

                    for (int y = 0; y < 8; y++)
                    {
                        int py = gy + y;
                        if (py >= h)
                            break;

                        if (py >= rows)
                            continue;

                        for (int x = 0; x < 8; x++)
                        {
                            int px = gx + x;
                            if (px >= w)
                                break;

                            int idx = y * 8 + x;
                            int o = (py * w + px) * out_ncomp;

                            out[o + 0] = R[idx];
                            if (out_ncomp == 3)
                            {
                                out[o + 1] = G[idx];
                                out[o + 2] = B[idx];
                            }
                        }
                    }
                }
            }
        }
    }

done:
    if (decoded != expected)
        return -4;

    pjpeg_set_luma_only(0);

    *ow = w;
    *oh = h;
    return 0;
}

static void rj_pico_sample(const char *tag, const uint8_t *out,
                           int w, int h, int ncomp, int x, int y)
{
    if (x < 0 || y < 0 || x >= w || y >= h)
    {
        rj_logf("%s (%d,%d): outside %dx%d", tag, x, y, w, h);
        return;
    }

    const uint8_t *p = out + ((uint32_t)y * (uint32_t)w + (uint32_t)x) * ncomp;

    if (ncomp == 3)
    {
        int r = p[0], g = p[1], b = p[2];
        int luma = (77 * r + 150 * g + 29 * b) >> 8;
        rj_logf("%s (%d,%d): R=%d G=%d B=%d luma=%d",
                tag, x, y, r, g, b, luma);
    }
    else
    {
        rj_logf("%s (%d,%d): %d", tag, x, y, p[0]);
    }
}

static void rj_test_picojpeg(void)
{
    if (!rj_enter())
        return;

    rj_logf("=== picojpeg 160x120 test ===");

    uint8_t *out = fio_malloc(RJ_OUT_ALLOC);
    if (!out)
    {
        rj_logf("aborted: output allocation failed");
        rj_leave();
        return;
    }

    for (int luma_only = 0; luma_only <= 1; luma_only++)
    {
        memset(out, 0, RJ_OUT_ALLOC);

        int w = 0, h = 0;
        uint32_t t0 = get_ms_clock_value();
        int r = rj_picojpeg_decode(rj_test_jpeg, RJ_TEST_JPEG_SIZE,
                                   out, RJ_OUT_ALLOC, &w, &h, luma_only, 0);
        uint32_t dt = get_ms_clock_value() - t0;

        rj_logf("picojpeg %s: ret=%d %d ms, w=%d h=%d",
                luma_only ? "luma" : "rgb", r, (int)dt, w, h);

        if (r == 0)
        {
            int ncomp = luma_only ? 1 : 3;
            rj_pico_sample("p", out, w, h, ncomp, 10, 10);
            rj_pico_sample("p", out, w, h, ncomp, 100, 20);
            rj_pico_sample("p", out, w, h, ncomp, 140, 20);
            rj_pico_sample("p", out, w, h, ncomp, 100, 100);
            rj_pico_sample("p", out, w, h, ncomp, 140, 100);
        }
    }

    fio_free(out);
    rj_leave();
}

/* ------------------------------------------------------------------------- */
/* encode test                                                               */
/* ------------------------------------------------------------------------- */

/* Build a 160x120 packed YUV frame in the format the ROM decoder returns:
 * one 6-byte group per 4 horizontal pixels in a row, U,Y0,V,Y1,Y2,Y3, with
 * row stride width*3/2.  Chroma is signed (0 = neutral).  Left half is a
 * horizontal grayscale ramp; right half is the red/green/blue/white quadrant
 * pattern used by the EnoJPEG4 test. */
static void rj_fill_test_yuv(uint8_t *buf, int w, int h)
{
    int stride = (w * 3) / 2;

    memset(buf, 0, (uint32_t)stride * (uint32_t)h);

    for (int y = 0; y < h; y++)
    {
        uint8_t *row = buf + (uint32_t)y * stride;

        for (int g = 0; g < w / 4; g++)
        {
            int x0 = g * 4;
            int y0 = y;
            int yv = 128;
            int u = 0, v = 0;
            int y0v = 128, y1v = 128, y2v = 128, y3v = 128;

            if (x0 < w / 2)
            {
                y0v = (x0 * 255) / (w / 2 - 1);
                y1v = ((x0 + 1) * 255) / (w / 2 - 1);
                y2v = ((x0 + 2) * 255) / (w / 2 - 1);
                y3v = ((x0 + 3) * 255) / (w / 2 - 1);
            }
            else if (y0 < h / 2)
            {
                if (x0 < (3 * w) / 4)
                {
                    yv = 76; u = -43; v = 85;         /* red */
                }
                else
                {
                    yv = 150; u = -84; v = -107;      /* green */
                }
                y0v = y1v = y2v = y3v = yv;
            }
            else
            {
                if (x0 < (3 * w) / 4)
                {
                    yv = 29; u = 127; v = -21;        /* blue */
                }
                else
                {
                    yv = 235; u = 0; v = 0;           /* white */
                }
                y0v = y1v = y2v = y3v = yv;
            }

            uint8_t *p = row + (uint32_t)g * 6;
            uint8_t u8 = (uint8_t)(int8_t)u;
            uint8_t v8 = (uint8_t)(int8_t)v;

            p[0] = u8;
            p[1] = (uint8_t)y0v;
            p[2] = v8;
            p[3] = (uint8_t)y1v;
            p[4] = (uint8_t)y2v;
            p[5] = (uint8_t)y3v;
        }
    }
}

static void rj_encode_cbr(int tag, int status)
{
    rj_encode_status = status;
    rj_encode_called = 1;
}

static int rj_encode_job_ex(const uint8_t *yuv, int w, int h, uint8_t *jpg,
                            uint32_t out_max, int input_mode, int mode34,
                            uint32_t *out_size)
{
    if (RJ_RD32(0x4E98) != 0)
    {
        rj_logf("skipped: driver already held ([0x4E98]=%08x)",
                RJ_RD32(0x4E98));
        return -1;
    }

    if (RJ_RD32(0x300A4) != 1)
    {
        rj_logf("step: calling IMP_InitializeImagePlayDriver");
        ((rj_void_fn_t)RJ_IMPD_INIT)();
        msleep(500);
    }

    if (RJ_RD32(0x30100) == 0)
    {
        rj_logf("aborted: IMPD task handle is zero");
        return -1;
    }

    rj_logf("step: acquiring driver");
    ((rj_void_fn_t)RJ_DP_GET_RESOURCE)();
    uint32_t held = RJ_RD32(0x4E98);
    rj_logf("driver: [0x4E98]=%08x [0x300A8]=%08x",
            held, RJ_RD32(0x300A8));

    if (!held)
    {
        rj_logf("aborted: driver acquire failed");
        return -1;
    }

    /* Type-7 encode block, decoded from StartEncodeJpeg (0xFFC48648):
     * +0x04 input YUV / +0x08 input luma stride, +0x0C..+0x18 crop,
     * +0x1C/+0x20 Pfil1/PreRes scale, +0x24/+0x28 xxa/xya (8 = 1:1),
     * +0x2C JPEG output, +0x30 max output, +0x3C output-size pointer.
     * The worker overwrites +0x38 with quality 100. */
    memset(rj_block, 0, sizeof(rj_block));
    rj_block[0x00 / 4] = (uint32_t)input_mode;
    rj_block[0x04 / 4] = (uint32_t)(uintptr_t)yuv;
    rj_block[0x08 / 4] = w;
    rj_block[0x0C / 4] = 0;
    rj_block[0x10 / 4] = 0;
    rj_block[0x14 / 4] = w;
    rj_block[0x18 / 4] = h;
    rj_block[0x1C / 4] = 1;
    rj_block[0x20 / 4] = 1;
    rj_block[0x24 / 4] = 8;
    rj_block[0x28 / 4] = 8;
    rj_block[0x2C / 4] = (uint32_t)(uintptr_t)jpg;
    rj_block[0x30 / 4] = out_max;
    rj_block[0x34 / 4] = (uint32_t)mode34; /* JPEG/format selector */
    rj_block[0x38 / 4] = 2;
    rj_block[0x3C / 4] = (uint32_t)(uintptr_t)&rj_encode_size;

    rj_encode_called = 0;
    rj_encode_status = -1;
    rj_encode_size = 0;

    void *req = ((rj_malloc_t)RJ_MALLOC)(0x80);
    if (!req)
    {
        rj_logf("aborted: IMPD request allocation failed");
        ((rj_void_fn_t)RJ_DP_RELEASE_RESOURCE)();
        return -1;
    }

    uint32_t *r = (uint32_t *)req;
    r[0] = RJ_IMPD_OPS;
    r[1] = 7;
    r[2] = 0;
    r[3] = (uint32_t)(uintptr_t)rj_encode_cbr;
    r[4] = 0x454E; /* "EN" */
    memcpy((uint8_t *)req + 0x14, rj_block, 0x40);

    uint32_t q = RJ_RD32(0x30094);
    rj_logf("encode: yuv=%08x jpg=%08x max=%d input=%d",
            (unsigned)(uintptr_t)yuv, (unsigned)(uintptr_t)jpg,
            (int)out_max, input_mode);
    rj_logf("queue=%08x type=%d count=%d",
            q, q ? (int)RJ_RD32(q) : -1,
            q ? (int)RJ_RD32(q + 0x18) : -1);

    uint32_t t0 = get_ms_clock_value();
    int pr = ((rj_post_queue_t)RJ_POST_QUEUE)((void *)(uintptr_t)q, req, 0);
    rj_logf("post=%d", pr);

    int waiting = 1;
    if (pr == 0)
    {
        for (int i = 0; i < 500; i++)
        {
            if (rj_encode_called)
            {
                waiting = 0;
                break;
            }
            msleep(10);
        }
    }

    ((rj_void_fn_t)RJ_DP_RELEASE_RESOURCE)();
    uint32_t dt = get_ms_clock_value() - t0;

    rj_logf("wait=%d called=%d status=%d size=%d, total=%d ms",
            waiting, rj_encode_called, rj_encode_status,
            (int)rj_encode_size, (int)dt);

    if (pr != 0)
    {
        rj_logf("aborted: queue post failed");
        return -1;
    }

    if (waiting != 0)
    {
        rj_logf("timeout: IMPD did not call back; reboot before retrying");
        return -2;
    }

    if (rj_encode_status != 0)
    {
        rj_logf("encode failed status=%d; not dumping", rj_encode_status);
        return -1;
    }

    clean_d_cache();

    uint32_t size = rj_encode_size;
    if (size == 0 || size > out_max)
    {
        /* Fall back to the EOI marker if the worker did not fill +0x3C. */
        size = 0;
        for (uint32_t i = 0; i + 1 < out_max; i++)
        {
            if (jpg[i] == 0xFF && jpg[i + 1] == 0xD9)
            {
                size = i + 2;
                break;
            }
        }
        rj_logf("size fallback: EOI at %d", (int)size);
    }

    *out_size = size;
    return 0;
}

static int rj_encode_job(const uint8_t *yuv, int w, int h, uint8_t *jpg,
                         uint32_t out_max, int input_mode, uint32_t *out_size)
{
    return rj_encode_job_ex(yuv, w, h, jpg, out_max, input_mode, 0, out_size);
}

static void rj_verify_encoded_jpeg(const uint8_t *jpg, uint32_t size,
                                   int w, int h, const char *name)
{
    rj_logf("jpeg: size=%d magic=%02x%02x end=%02x%02x",
            (int)size, jpg[0], jpg[1],
            size >= 2 ? jpg[size - 2] : 0,
            size >= 2 ? jpg[size - 1] : 0);
    rj_log_bytes("jpeg[0..31]", jpg, 32);

    if (!(jpg[0] == 0xFF && jpg[1] == 0xD8 && size > 4))
        return;

    /* Write the result first.  A picojpeg verification pass is useful but
     * has hung the card write in a previous run; the JPEG is the evidence
     * that matters. */
    rj_write_bin(name, jpg, (int)size);
    msleep(100);

    if (!rj_verify_enabled)
    {
        rj_logf("verify: disabled (romjpeg.verify=0)");
        return;
    }

    uint8_t *rgb = fio_malloc(3 * w * h + 4096);
    if (!rgb)
    {
        rj_logf("verify: RGB allocation failed");
        return;
    }

    int ow = 0, oh = 0;
    uint32_t td = get_ms_clock_value();
    int dr = rj_picojpeg_decode(jpg, (int)size, rgb,
                                3 * w * h + 4096, &ow, &oh, 0, 0);
    rj_logf("verify picojpeg: ret=%d %d ms, w=%d h=%d",
            dr, (int)(get_ms_clock_value() - td), ow, oh);
    if (dr == 0)
    {
        rj_pico_sample("p", rgb, ow, oh, 3, 10, 10);
        rj_pico_sample("p", rgb, ow, oh, 3, 100, 30);
        rj_pico_sample("p", rgb, ow, oh, 3, 140, 30);
        rj_pico_sample("p", rgb, ow, oh, 3, 100, 90);
        rj_pico_sample("p", rgb, ow, oh, 3, 140, 90);
    }
    fio_free(rgb);
}

static void rj_test_encode(void)
{
    const int w = 160;
    const int h = 120;
    const uint32_t in_bytes = ((uint32_t)w * (uint32_t)h * 3) / 2;
    uint32_t out_max = (rj_encode_max >= 8192 && rj_encode_max <= (2 * 1024 * 1024))
                     ? (uint32_t)rj_encode_max : (128 * 1024);
    int input_mode = (rj_encode_input >= 0 && rj_encode_input <= 2)
                   ? rj_encode_input : 0;

    if (input_mode != 0)
    {
        rj_logf("warning: input=%d expects %s input; forcing 0 for 12bpp source",
                input_mode, input_mode == 1 ? "16bpp" : "32bpp");
        input_mode = 0;
    }

    if (!rj_enter())
        return;

    rj_logf("=== encode %dx%d queue (input=%d max=%d) ===",
            w, h, input_mode, (int)out_max);
    rj_logf("PLAY_MODE=%d", PLAY_MODE ? 1 : 0);

    if (PLAY_MODE)
    {
        rj_logf("skipped: camera is in playback mode");
        rj_leave();
        return;
    }

    rj_logf("step: allocating buffers");
    uint8_t *yuv_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(in_bytes + 4096);
    uint8_t *jpg_raw = fio_malloc(out_max + 4096);
    int jpg_canon = 0;

    if (!jpg_raw)
    {
        jpg_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(out_max + 4096);
        jpg_canon = 1;
    }

    if (!yuv_raw || !jpg_raw)
    {
        rj_logf("aborted: allocation failed (yuv=%08x jpg=%08x)",
                (unsigned)(uintptr_t)yuv_raw,
                (unsigned)(uintptr_t)jpg_raw);
        if (yuv_raw) ((rj_free_t)RJ_FREE_MEMORY)(yuv_raw);
        rj_free_buffer(jpg_raw, jpg_canon);
        rj_leave();
        return;
    }

    uint8_t *yuv = (uint8_t *)rj_align32((uintptr_t)yuv_raw);
    uint8_t *jpg = (uint8_t *)rj_align32((uintptr_t)jpg_raw);
    rj_logf("step: buffers yuv=%08x jpg=%08x (%s)",
            (unsigned)(uintptr_t)yuv, (unsigned)(uintptr_t)jpg,
            jpg_canon ? "canon" : "fio");

    rj_fill_test_yuv(yuv, w, h);
    memset(jpg, 0, out_max);
    clean_d_cache();

    uint32_t size = 0;
    int ret = rj_encode_job(yuv, w, h, jpg, out_max, input_mode, &size);

    if (ret == -2)
    {
        /* The queued job may still touch the buffers.  Keep rj_busy and
         * leave everything allocated, as the decode probe does. */
        return;
    }

    if (ret == 0)
        rj_verify_encoded_jpeg(jpg, size, w, h, "ROMJPEG_ENC.JPG");

    ((rj_free_t)RJ_FREE_MEMORY)(yuv_raw);
    rj_free_buffer(jpg_raw, jpg_canon);
    msleep(1000);
    rj_leave();
}

static void rj_test_roundtrip(void)
{
    uint32_t out_max = (rj_encode_max >= 8192 && rj_encode_max <= (2 * 1024 * 1024))
                     ? (uint32_t)rj_encode_max : (128 * 1024);
    int input_mode = (rj_encode_input >= 0 && rj_encode_input <= 2)
                   ? rj_encode_input : 0;

    if (input_mode != 0)
    {
        rj_logf("warning: input=%d expects %s input; forcing 0 for 12bpp source",
                input_mode, input_mode == 1 ? "16bpp" : "32bpp");
        input_mode = 0;
    }

    /* Step 1: ordinary ROM decode, but keep its YUV output. */
    rj_kept_yuv = NULL;
    rj_kept_yuv_raw = NULL;
    rj_kept_yuv_canon = 0;
    rj_kept_w = 0;
    rj_kept_h = 0;
    rj_decode_keep = 1;

    rj_queue_decode(rj_test_jpeg, RJ_TEST_JPEG_SIZE,
                    RJ_TEST_JPEG_WIDTH, RJ_TEST_JPEG_HEIGHT,
                    "rt", 1, 1);

    if (!rj_kept_yuv)
    {
        rj_logf("roundtrip: decode did not keep an output buffer");
        return;
    }

    uint8_t *jpg_raw = fio_malloc(out_max + 4096);
    int jpg_canon = 0;
    if (!jpg_raw)
    {
        jpg_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(out_max + 4096);
        jpg_canon = 1;
    }
    if (!jpg_raw)
    {
        rj_logf("roundtrip: JPEG output allocation failed");
        rj_free_buffer(rj_kept_yuv_raw, rj_kept_yuv_canon);
        rj_kept_yuv = NULL;
        rj_kept_yuv_raw = NULL;
        return;
    }

    if (!rj_enter())
    {
        rj_free_buffer(rj_kept_yuv_raw, rj_kept_yuv_canon);
        rj_free_buffer(jpg_raw, jpg_canon);
        rj_kept_yuv = NULL;
        rj_kept_yuv_raw = NULL;
        return;
    }

    uint8_t *jpg = (uint8_t *)rj_align32((uintptr_t)jpg_raw);
    memset(jpg, 0, out_max);
    clean_d_cache();

    rj_logf("=== roundtrip: ROM decode %dx%d -> ROM encode (input=%d max=%d) ===",
            rj_kept_w, rj_kept_h, input_mode, (int)out_max);

    uint32_t size = 0;
    int ret = rj_encode_job(rj_kept_yuv, rj_kept_w, rj_kept_h,
                            jpg, out_max, input_mode, &size);

    if (ret == -2)
    {
        /* Keep both buffers and rj_busy: the job may still be running. */
        return;
    }

    if (ret == 0)
    {
        rj_logf("roundtrip source: yuv=%08x (%s) %dx%d",
                (unsigned)(uintptr_t)rj_kept_yuv,
                rj_kept_yuv_canon ? "canon" : "fio",
                rj_kept_w, rj_kept_h);
        rj_verify_encoded_jpeg(jpg, size, rj_kept_w, rj_kept_h,
                               "ROMJPEG_RT.JPG");
    }

    rj_free_buffer(rj_kept_yuv_raw, rj_kept_yuv_canon);
    rj_kept_yuv = NULL;
    rj_kept_yuv_raw = NULL;
    rj_free_buffer(jpg_raw, jpg_canon);
    msleep(1000);
    rj_leave();
}

/* Synthetic RGB source for the 640x480 object-size test. */
static void rj_fill_rgb_pattern(uint8_t *rgb, int w, int h)
{
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            uint8_t *p = rgb + ((uint32_t)y * (uint32_t)w + (uint32_t)x) * 3;

            if (x < w / 2)
            {
                int v = (x * 255) / (w / 2 - 1);
                p[0] = p[1] = p[2] = (uint8_t)v;
            }
            else if (y < h / 2)
            {
                if (x < (3 * w) / 4)
                {
                    p[0] = 255; p[1] = 0; p[2] = 0;
                }
                else
                {
                    p[0] = 0; p[1] = 255; p[2] = 0;
                }
            }
            else
            {
                if (x < (3 * w) / 4)
                {
                    p[0] = 0; p[1] = 0; p[2] = 255;
                }
                else
                {
                    p[0] = p[1] = p[2] = 255;
                }
            }
        }
    }
}

static void rj_encode_rgb_size(const uint8_t *src_jpeg, int src_size,
                               int w, int h, int synthetic)
{
    uint32_t rgb_bytes = (uint32_t)w * (uint32_t)h * 3;
    uint32_t yuv_bytes = rgb_bytes / 2;
    uint32_t alloc_bytes = rgb_bytes + 4096;

    uint8_t *buf = fio_malloc(alloc_bytes + 64);
    int canon = 0;
    if (!buf)
    {
        buf = ((rj_alloc_t)RJ_ALLOC_MEMORY)(alloc_bytes + 64);
        canon = 1;
    }

    if (!buf)
    {
        rj_logf("%dx%d: RGB allocation failed (%d bytes)",
                w, h, (int)alloc_bytes);
        return;
    }

    uint8_t *rgb = (uint8_t *)rj_align32((uintptr_t)buf);
    uint32_t usable = alloc_bytes - (uint32_t)(rgb - buf);
    memset(rgb, 0, rgb_bytes);

    uint32_t t0 = get_ms_clock_value();
    if (synthetic)
    {
        rj_fill_rgb_pattern(rgb, w, h);
    }
    else
    {
        int dw = 0, dh = 0;
        int dr = rj_picojpeg_decode(src_jpeg, src_size, rgb,
                                    rgb_bytes, &dw, &dh, 0, 0);
        if (dr != 0 || dw != w || dh != h)
        {
            rj_logf("%dx%d: source decode failed ret=%d %dx%d",
                    w, h, dr, dw, dh);
            rj_free_buffer(buf, canon);
            return;
        }
    }
    uint32_t t_fill = get_ms_clock_value();

    int cr = jpeg_rom_rgb_to_yuv_inplace(rgb, w, h);
    uint32_t t_conv = get_ms_clock_value();

    if (cr != JPEG_ROM_OK)
    {
        rj_logf("%dx%d: RGB->YUV failed %d", w, h, cr);
        rj_free_buffer(buf, canon);
        return;
    }

    uintptr_t raw = (uintptr_t)rgb + yuv_bytes;
    uintptr_t jpg = (raw + 31) & ~(uintptr_t)31;
    uint32_t tail = usable - (uint32_t)(jpg - (uintptr_t)rgb);
    if (tail > (512 * 1024))
        tail = 512 * 1024;

    uint32_t size = 0;
    int er = JPEG_ROM_EUNSAFE;
    for (int i = 0; i < 30 && er == JPEG_ROM_EUNSAFE; i++)
    {
        er = jpeg_rom_encode_yuv(rgb, w, h, (uint8_t *)jpg, tail, &size);
        if (er == JPEG_ROM_EUNSAFE)
            msleep(100);
    }
    uint32_t t_enc = get_ms_clock_value();

    rj_logf("%dx%d: rgb=%d yuv=%d jpg_max=%d conv=%d ms encode=%d ms total=%d ms ret=%d size=%d",
            w, h, (int)rgb_bytes, (int)yuv_bytes, (int)tail,
            (int)(t_conv - t_fill), (int)(t_enc - t_conv),
            (int)(t_enc - t0), er, (int)size);

    if (er == JPEG_ROM_OK)
    {
        char name[32];
        snprintf(name, sizeof(name), "ROMJPEG_RGB%d.JPG", w);
        rj_verify_encoded_jpeg((const uint8_t *)jpg, size, w, h, name);
    }

    if (er == JPEG_ROM_ETIMEOUT)
    {
        rj_logf("%dx%d: timeout; buffers left allocated, reboot", w, h);
        return;
    }

    rj_free_buffer(buf, canon);
}

static void rj_test_encode_rgb_sizes(void)
{
    if (!rj_enter())
        return;

    rj_logf("=== encode RGB sizes: 160x120, 320x240, 640x480 ===");
    rj_logf("PLAY_MODE=%d", PLAY_MODE ? 1 : 0);

    rj_encode_rgb_size(rj_test_jpeg, RJ_TEST_JPEG_SIZE,
                       RJ_TEST_JPEG_WIDTH, RJ_TEST_JPEG_HEIGHT, 0);
    rj_encode_rgb_size(rj_test_jpeg_320, RJ_TEST_JPEG_320_SIZE,
                       RJ_TEST_JPEG_320_WIDTH, RJ_TEST_JPEG_320_HEIGHT, 0);
    rj_encode_rgb_size(NULL, 0, 640, 480, 1);

    rj_leave();
}

/* Isolated RGB->YUV benchmark: no picojpeg, no encode, no card I/O. */
static void rj_test_conv_bench(void)
{
    static const int sizes[][2] = { {160, 120}, {320, 240}, {640, 480} };
    const int repeats = 3;
    const int max_w = 640, max_h = 480;
    const uint32_t max_bytes = (uint32_t)max_w * (uint32_t)max_h * 3;

    if (!rj_enter())
        return;

    rj_logf("=== RGB->YUV conversion benchmark (min of %d) ===", repeats);

    uint8_t *src_raw = fio_malloc(max_bytes + 64);
    int src_canon = 0;
    if (!src_raw)
    {
        src_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(max_bytes + 64);
        src_canon = 1;
    }

    uint8_t *work_raw = fio_malloc(max_bytes + 64);
    int work_canon = 0;
    if (!work_raw)
    {
        work_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(max_bytes + 64);
        work_canon = 1;
    }

    if (!src_raw || !work_raw)
    {
        rj_logf("aborted: allocation failed");
        if (src_raw) rj_free_buffer(src_raw, src_canon);
        if (work_raw) rj_free_buffer(work_raw, work_canon);
        rj_leave();
        return;
    }

    uint8_t *src = (uint8_t *)rj_align32((uintptr_t)src_raw);
    uint8_t *work = (uint8_t *)rj_align32((uintptr_t)work_raw);

    for (int s = 0; s < (int)(sizeof(sizes) / sizeof(sizes[0])); s++)
    {
        int w = sizes[s][0];
        int h = sizes[s][1];
        uint32_t bytes = (uint32_t)w * (uint32_t)h * 3;

        rj_fill_rgb_pattern(src, w, h);

        uint32_t best = 0xFFFFFFFF;
        uint32_t sum = 0;
        for (int i = 0; i < repeats; i++)
        {
            memcpy(work, src, bytes);
            uint32_t t0 = get_ms_clock_value();
            int r = jpeg_rom_rgb_to_yuv_inplace(work, w, h);
            uint32_t dt = get_ms_clock_value() - t0;
            if (r != JPEG_ROM_OK)
            {
                rj_logf("conv %dx%d: failed %d", w, h, r);
                best = 0;
                break;
            }
            if (dt < best) best = dt;
            sum += dt;
        }

        if (best != 0)
        {
            rj_logf("conv %dx%d: min=%d ms avg=%d ms",
                    w, h, (int)best, (int)(sum / repeats));
        }
    }

    rj_free_buffer(src_raw, src_canon);
    rj_free_buffer(work_raw, work_canon);
    rj_leave();
}

/* ------------------------------------------------------------------------- */
/* 32bpp input-layout probe                                                  */
/* ------------------------------------------------------------------------- */

enum
{
    RJ32_YUV_S = 0,
    RJ32_YVU_S,
    RJ32_YUV_U,
    RJ32_YVU_U,
    RJ32_UYV_S,
    RJ32_BGRX,
    RJ32_RGBX,
    RJ32_XBGR,
    RJ32_XRGB,
    RJ32_BGR255,
    RJ32_COUNT
};

static const char* rj_rgb32_name(int layout)
{
    static const char* names[RJ32_COUNT] = {
        "YUVs", "YVUs", "YUVu", "YVUu", "UYVs",
        "BGRX", "RGBX", "XBGR", "XRGB", "BGR255"
    };

    return (layout >= 0 && layout < RJ32_COUNT) ? names[layout] : "?";
}

static int rj_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void rj_fill_rgb32(uint8_t* dst, const uint8_t* rgb, int w, int h,
                          int layout)
{
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            const uint8_t* s = rgb + ((uint32_t)y * (uint32_t)w +
                                      (uint32_t)x) * 3;
            uint8_t* p = dst + ((uint32_t)y * (uint32_t)w +
                                (uint32_t)x) * 4;
            int r = s[0], g = s[1], b = s[2];
            int yv = rj_clampi((77 * r + 150 * g + 29 * b + 128) >> 8,
                               0, 255);
            int u = rj_clampi((-43 * r - 85 * g + 128 * b + 128) >> 8,
                              -128, 127);
            int v = rj_clampi((128 * r - 107 * g - 21 * b + 128) >> 8,
                              -128, 127);
            uint8_t u8 = (uint8_t)(int8_t)u;
            uint8_t v8 = (uint8_t)(int8_t)v;

            switch (layout)
            {
                case RJ32_YUV_S:
                    p[0] = (uint8_t)yv; p[1] = u8; p[2] = v8; p[3] = 0;
                    break;
                case RJ32_YVU_S:
                    p[0] = (uint8_t)yv; p[1] = v8; p[2] = u8; p[3] = 0;
                    break;
                case RJ32_YUV_U:
                    p[0] = (uint8_t)yv; p[1] = (uint8_t)(u + 128);
                    p[2] = (uint8_t)(v + 128); p[3] = 0;
                    break;
                case RJ32_YVU_U:
                    p[0] = (uint8_t)yv; p[1] = (uint8_t)(v + 128);
                    p[2] = (uint8_t)(u + 128); p[3] = 0;
                    break;
                case RJ32_UYV_S:
                    p[0] = u8; p[1] = (uint8_t)yv; p[2] = v8; p[3] = 0;
                    break;
                case RJ32_BGRX:
                    p[0] = (uint8_t)b; p[1] = (uint8_t)g;
                    p[2] = (uint8_t)r; p[3] = 0;
                    break;
                case RJ32_RGBX:
                    p[0] = (uint8_t)r; p[1] = (uint8_t)g;
                    p[2] = (uint8_t)b; p[3] = 0;
                    break;
                case RJ32_XBGR:
                    p[0] = 0; p[1] = (uint8_t)b;
                    p[2] = (uint8_t)g; p[3] = (uint8_t)r;
                    break;
                case RJ32_XRGB:
                    p[0] = 0; p[1] = (uint8_t)r;
                    p[2] = (uint8_t)g; p[3] = (uint8_t)b;
                    break;
                case RJ32_BGR255:
                    p[0] = (uint8_t)b; p[1] = (uint8_t)g;
                    p[2] = (uint8_t)r; p[3] = 255;
                    break;
                default:
                    p[0] = p[1] = p[2] = p[3] = 0;
                    break;
            }
        }
    }
}

static void rj_test_encode_rgb32(void)
{
    const int w = 160;
    const int h = 120;
    const uint32_t rgb_bytes = (uint32_t)w * (uint32_t)h * 3;
    const uint32_t in_bytes = (uint32_t)w * (uint32_t)h * 4;
    const uint32_t alloc_bytes = in_bytes + (64 * 1024);

    if (!rj_enter())
        return;

    rj_logf("=== 32bpp input layouts (%dx%d) ===", w, h);
    rj_logf("PLAY_MODE=%d", PLAY_MODE ? 1 : 0);

    uint8_t* rgb_raw = fio_malloc(rgb_bytes + 64);
    int rgb_canon = 0;
    if (!rgb_raw)
    {
        rgb_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(rgb_bytes + 64);
        rgb_canon = 1;
    }

    uint8_t* in_raw = fio_malloc(alloc_bytes + 64);
    int in_canon = 0;
    if (!in_raw)
    {
        in_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(alloc_bytes + 64);
        in_canon = 1;
    }

    uint8_t* ver_raw = fio_malloc(rgb_bytes + 4096 + 64);
    int ver_canon = 0;
    if (!ver_raw)
    {
        ver_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(rgb_bytes + 4096 + 64);
        ver_canon = 1;
    }

    if (!rgb_raw || !in_raw || !ver_raw)
    {
        rj_logf("aborted: allocation failed (rgb=%08x in=%08x ver=%08x)",
                (unsigned)(uintptr_t)rgb_raw,
                (unsigned)(uintptr_t)in_raw,
                (unsigned)(uintptr_t)ver_raw);
        if (rgb_raw) rj_free_buffer(rgb_raw, rgb_canon);
        if (in_raw) rj_free_buffer(in_raw, in_canon);
        if (ver_raw) rj_free_buffer(ver_raw, ver_canon);
        rj_leave();
        return;
    }

    uint8_t* rgb = (uint8_t*)rj_align32((uintptr_t)rgb_raw);
    uint8_t* in = (uint8_t*)rj_align32((uintptr_t)in_raw);
    uint8_t* ver = (uint8_t*)rj_align32((uintptr_t)ver_raw);
    uint32_t in_usable = alloc_bytes - (uint32_t)(in - in_raw);

    rj_fill_rgb_pattern(rgb, w, h);

    for (int layout = 0; layout < RJ32_COUNT; layout++)
    {
        memset(in, 0, in_bytes);
        rj_fill_rgb32(in, rgb, w, h, layout);

        uintptr_t jpg_raw = (uintptr_t)in + in_bytes;
        uintptr_t jpg = (jpg_raw + 31) & ~(uintptr_t)31;
        uint32_t max = in_usable - (uint32_t)(jpg - (uintptr_t)in);

        uint32_t size = 0;
        uint32_t t0 = get_ms_clock_value();
        int er = rj_encode_job(in, w, h, (uint8_t*)jpg, max, 2, &size);
        uint32_t dt = get_ms_clock_value() - t0;

        rj_logf("layout %02d %s: ret=%d size=%d time=%d ms",
                layout, rj_rgb32_name(layout), er, (int)size, (int)dt);

        if (er == -2)
        {
            rj_logf("layout probe timeout; buffers left allocated, reboot");
            return;
        }

        if (er != 0)
            continue;

        char name[32];
        snprintf(name, sizeof(name), "RJ32_%02d.JPG", layout);
        rj_write_bin(name, (const uint8_t*)jpg, (int)size);

        int dw = 0, dh = 0;
        memset(ver, 0, rgb_bytes + 4096);
        int dr = rj_picojpeg_decode((const uint8_t*)jpg, (int)size,
                                    ver, rgb_bytes + 4096,
                                    &dw, &dh, 0, 0);
        rj_logf("layout %02d verify: ret=%d %dx%d",
                layout, dr, dw, dh);
        if (dr == 0)
        {
            rj_pico_sample("p", ver, dw, dh, 3, 10, 10);
            rj_pico_sample("p", ver, dw, dh, 3, 100, 30);
            rj_pico_sample("p", ver, dw, dh, 3, 140, 30);
            rj_pico_sample("p", ver, dw, dh, 3, 100, 90);
            rj_pico_sample("p", ver, dw, dh, 3, 140, 90);
        }
    }

    rj_free_buffer(rgb_raw, rgb_canon);
    rj_free_buffer(in_raw, in_canon);
    rj_free_buffer(ver_raw, ver_canon);
    rj_leave();
}

/* Sweep the +0x34 JPEG/format selector with 12bpp input.  The output JPEG's
 * SOF sampling factors (picojpeg mcu/scan) show whether this field controls
 * subsampling, rotation or something else. */
static void rj_test_encode_mode34(void)
{
    const int w = 160;
    const int h = 120;
    const uint32_t in_bytes = ((uint32_t)w * (uint32_t)h * 3) / 2;
    const uint32_t out_max = 64 * 1024;
    const uint32_t ver_bytes = (uint32_t)w * (uint32_t)h * 3 + 4096;

    if (!rj_enter())
        return;

    rj_logf("=== +0x34 sweep (%dx%d, input=0) ===", w, h);

    uint8_t* yuv_raw = fio_malloc(in_bytes + 4096);
    int yuv_canon = 0;
    if (!yuv_raw)
    {
        yuv_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(in_bytes + 4096);
        yuv_canon = 1;
    }

    uint8_t* jpg_raw = fio_malloc(out_max + 4096);
    int jpg_canon = 0;
    if (!jpg_raw)
    {
        jpg_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(out_max + 4096);
        jpg_canon = 1;
    }

    uint8_t* ver_raw = fio_malloc(ver_bytes + 64);
    int ver_canon = 0;
    if (!ver_raw)
    {
        ver_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(ver_bytes + 64);
        ver_canon = 1;
    }

    if (!yuv_raw || !jpg_raw || !ver_raw)
    {
        rj_logf("aborted: allocation failed");
        if (yuv_raw) rj_free_buffer(yuv_raw, yuv_canon);
        if (jpg_raw) rj_free_buffer(jpg_raw, jpg_canon);
        if (ver_raw) rj_free_buffer(ver_raw, ver_canon);
        rj_leave();
        return;
    }

    uint8_t* yuv = (uint8_t*)rj_align32((uintptr_t)yuv_raw);
    uint8_t* jpg = (uint8_t*)rj_align32((uintptr_t)jpg_raw);
    uint8_t* ver = (uint8_t*)rj_align32((uintptr_t)ver_raw);

    rj_fill_test_yuv(yuv, w, h);

    for (int mode34 = 0; mode34 <= 2; mode34++)
    {
        memset(jpg, 0, out_max);
        uint32_t size = 0;
        int er = rj_encode_job_ex(yuv, w, h, jpg, out_max, 0, mode34, &size);

        rj_logf("mode34=%d: ret=%d size=%d magic=%02x%02x end=%02x%02x",
                mode34, er, (int)size, jpg[0], jpg[1],
                size >= 2 ? jpg[size - 2] : 0,
                size >= 2 ? jpg[size - 1] : 0);

        if (er == -2)
        {
            rj_logf("mode34 sweep timeout; buffers left allocated, reboot");
            return;
        }

        if (er != 0)
            continue;

        char name[24];
        snprintf(name, sizeof(name), "RJ34_%d.JPG", mode34);
        rj_write_bin(name, jpg, (int)size);

        int dw = 0, dh = 0;
        memset(ver, 0, ver_bytes);
        int dr = rj_picojpeg_decode(jpg, (int)size, ver, ver_bytes,
                                    &dw, &dh, 0, 0);
        rj_logf("mode34=%d verify: ret=%d %dx%d", mode34, dr, dw, dh);
        if (dr == 0)
        {
            rj_pico_sample("p", ver, dw, dh, 3, 10, 10);
            rj_pico_sample("p", ver, dw, dh, 3, 100, 30);
            rj_pico_sample("p", ver, dw, dh, 3, 140, 30);
            rj_pico_sample("p", ver, dw, dh, 3, 100, 90);
            rj_pico_sample("p", ver, dw, dh, 3, 140, 90);
        }
    }

    rj_free_buffer(yuv_raw, yuv_canon);
    rj_free_buffer(jpg_raw, jpg_canon);
    rj_free_buffer(ver_raw, ver_canon);
    rj_leave();
}

/* L-size allocation and YUV encode probe.  This checks the premise for a
 * YUV12 stacker accumulator: can the camera allocate ~18 MB, and can the
 * hardware encoder consume it? */
static void rj_test_l_yuv(void)
{
    const int w = 4272;
    const int h = 2848;
    const uint32_t yuv_bytes = ((uint32_t)w * (uint32_t)h * 3) / 2;
    const uint32_t rgb_bytes = (uint32_t)w * (uint32_t)h * 3;
    const uint32_t tail_bytes = 4 * 1024 * 1024;
    const uint32_t total = yuv_bytes + tail_bytes + 64;

    if (!rj_enter())
        return;

    rj_logf("=== L-size YUV allocation probe (%dx%d) ===", w, h);
    rj_logf("sizes: rgb=%d yuv=%d total=%d",
            (int)rgb_bytes, (int)yuv_bytes, (int)total);

    /* Compare the old full-RGB size with the proposed YUV size. */
    void *rgb = malloc(rgb_bytes);
    rj_logf("malloc RGB %d: %s ptr=%08x",
            (int)rgb_bytes, rgb ? "ok" : "failed",
            (unsigned)(uintptr_t)rgb);
    if (rgb) free(rgb);

    void *yuv_only = malloc(yuv_bytes);
    rj_logf("malloc YUV %d: %s ptr=%08x",
            (int)yuv_bytes, yuv_only ? "ok" : "failed",
            (unsigned)(uintptr_t)yuv_only);
    if (yuv_only) free(yuv_only);

    void *raw = malloc(total);
    if (!raw)
    {
        rj_logf("malloc YUV+tail %d: failed", (int)total);
        rj_leave();
        return;
    }

    uint8_t *yuv = (uint8_t *)rj_align32((uintptr_t)raw);
    uint32_t usable = total - (uint32_t)(yuv - (uint8_t *)raw);
    uintptr_t jpg_raw = (uintptr_t)yuv + yuv_bytes;
    uintptr_t jpg = (jpg_raw + 31) & ~(uintptr_t)31;
    uint32_t max = usable - (uint32_t)(jpg - (uintptr_t)yuv);

    rj_logf("malloc YUV+tail: ok raw=%08x yuv=%08x align=%d jpg=%08x max=%d",
            (unsigned)(uintptr_t)raw, (unsigned)(uintptr_t)yuv,
            (int)((uintptr_t)yuv & 31), (unsigned)jpg, (int)max);

    /* Neutral gray: U=0, Y=128, V=0 in each 6-byte group. */
    for (int y = 0; y < h; y++)
    {
        uint8_t *row = yuv + (uint32_t)y * (uint32_t)((w * 3) / 2);
        for (int x = 0; x < w; x += 4)
        {
            uint8_t *p = row + (uint32_t)(x / 4) * 6;
            p[0] = 0;
            p[1] = 128;
            p[2] = 0;
            p[3] = 128;
            p[4] = 128;
            p[5] = 128;
        }
    }

    uint32_t size = 0;
    uint32_t t0 = get_ms_clock_value();
    int er = JPEG_ROM_EUNSAFE;
    for (int i = 0; i < 30 && er == JPEG_ROM_EUNSAFE; i++)
    {
        er = jpeg_rom_encode_yuv(yuv, w, h, (uint8_t *)jpg, max, &size);
        if (er == JPEG_ROM_EUNSAFE)
            msleep(100);
    }
    uint32_t dt = get_ms_clock_value() - t0;

    rj_logf("L yuv encode: ret=%d size=%d time=%d ms",
            er, (int)size, (int)dt);

    if (er == JPEG_ROM_OK && size > 0)
    {
        rj_write_bin("ROMJPEG_L_YUV.JPG", (const uint8_t *)jpg, (int)size);
        const uint8_t *jp = (const uint8_t *)jpg;
        rj_logf("L yuv jpeg: magic=%02x%02x end=%02x%02x",
                jp[0], jp[1], jp[size - 2], jp[size - 1]);
    }

    free(raw);
    rj_leave();
}

/* Decode the real ROMTEST.JPG with picojpeg for comparison with the ROM
 * engine.  Full luma and full RGB use Canon AllocateMemory because 640x480
 * needs 300 KiB / 900 KiB. */
static void rj_test_file_picojpeg(void)
{
    uint64_t t_action_start = get_us_clock_value();
    msleep(2000);
    uint64_t t_menu_done = get_us_clock_value();
    rj_logf("=== picojpeg ROMTEST.JPG comparison ===");

#ifdef FEATURE_ROM_JPEG_DECODER
    if (jpeg_rom_backend_acquire(JPEG_BACKEND_PICO) != JPEG_ROM_DECODE_OK)
    {
        rj_logf("picojpeg: native decoder already used; reboot to switch");
        statusbar_message("RJ: reboot to switch decoder", 0);
        return;
    }
#endif

    if (PLAY_MODE)
    {
        rj_logf("skipped: camera is in playback mode");
        return;
    }

    char path[64];
    snprintf(path, sizeof(path), "%s:/ROMTEST.JPG", rj_drive());

    uint8_t *data = NULL;
    uint8_t *data_raw = NULL;
    uint32_t size = 0;
    if (rj_read_jpeg_file(path, "file", &data, &data_raw, &size) != 0)
        return;

    int w = 0, h = 0;
    int d = rj_jpeg_dims(data, size, &w, &h);
    if (d != 0)
    {
        rj_logf("file: dims ret=%d (need baseline SOF0/SOF1)", d);
        statusbar_message("RJ: bad JPEG header", 0);
        fio_free(data_raw);
        return;
    }

    rj_logf("file: %s size=%d dims=%dx%d", path, (int)size, w, h);

    uint64_t t_file_done = get_us_clock_value();
    uint32_t luma_ms = 0;
    uint32_t rgb_ms = 0;

    uint32_t cap = (uint32_t)w * (uint32_t)h;
    uint8_t *out = ((rj_alloc_t)RJ_ALLOC_MEMORY)(cap + 4096);
    if (out)
    {
        int ow = 0, oh = 0;
        uint32_t t0 = get_ms_clock_value();
        int r = rj_picojpeg_decode(data, (int)size, out, (int)cap,
                                   &ow, &oh, 1, 0);
        uint32_t dt = get_ms_clock_value() - t0;
        luma_ms = dt;
        rj_logf("picojpeg luma: ret=%d %d ms, %dx%d",
                r, (int)dt, ow, oh);
        if (r == 0)
        {
            rj_dump_y_stats(out, ow, oh);
            rj_pico_sample("p", out, ow, oh, 1, ow / 16, oh / 16);
            rj_pico_sample("p", out, ow, oh, 1, ow * 5 / 8, oh / 4);
            rj_pico_sample("p", out, ow, oh, 1, ow * 7 / 8, oh / 4);
        }
        ((rj_free_t)RJ_FREE_MEMORY)(out);
    }
    else
    {
        rj_logf("picojpeg luma: output allocation failed (%d)", (int)cap);
    }

    int strip_rows = 64;
    cap = (uint32_t)w * (uint32_t)strip_rows * 3;
    out = ((rj_alloc_t)RJ_ALLOC_MEMORY)(cap + 4096);
    if (out)
    {
        int ow = 0, oh = 0;
        uint32_t t0 = get_ms_clock_value();
        int r = rj_picojpeg_decode(data, (int)size, out, (int)cap,
                                   &ow, &oh, 0, strip_rows);
        uint32_t dt = get_ms_clock_value() - t0;
        rgb_ms = dt;
        rj_logf("picojpeg rgb: ret=%d %d ms, %dx%d (strip %d rows)",
                r, (int)dt, ow, oh, strip_rows);
        if (r == 0)
        {
            rj_pico_sample("p", out, ow, strip_rows, 3, ow / 16, 10);
            rj_pico_sample("p", out, ow, strip_rows, 3, ow * 5 / 8, 20);
            rj_pico_sample("p", out, ow, strip_rows, 3, ow * 7 / 8, 40);
        }
        ((rj_free_t)RJ_FREE_MEMORY)(out);
    }
    else
    {
        rj_logf("picojpeg rgb: output allocation failed (%d)", (int)cap);
    }

    fio_free(data_raw);
    uint64_t t_action_done = get_us_clock_value();

    rj_logf("pico timing: action=%d menu=%d file=%d luma=%d rgb=%d ms",
            (int)((t_action_done - t_action_start) / 1000),
            (int)((t_menu_done - t_action_start) / 1000),
            (int)((t_file_done - t_menu_done) / 1000),
            (int)luma_ms, (int)rgb_ms);
}

/* ------------------------------------------------------------------------- */
/* hardware vs picojpeg benchmark                                            */
/* ------------------------------------------------------------------------- */

#define RJ_BENCH_N 5
#define RJ_BENCH_MAX_ALLOC (4u * 1024u * 1024u)
#define RJ_BENCH_MAX_PICO_RGB (2u * 1024u * 1024u)

typedef struct
{
    uint32_t setup_us;
    uint32_t engine_us;
    uint32_t teardown_us;
    uint32_t total_us;
    int result;
    int out_w;
    int out_h;
    int m_before;
    int M_before;
    int m_after;
    int M_after;
    int canary_ok;
    int release_ok;
    int relmode;
    uint8_t y_sample[4];
} rj_bench_hw_t;

typedef struct
{
    uint32_t min;
    uint32_t med;
    uint32_t mean;
} rj_bench_stat_t;

static void rj_bench_stat(const uint32_t *v, int n, rj_bench_stat_t *s)
{
    uint32_t a[RJ_BENCH_N];
    if (n <= 0)
    {
        s->min = s->med = s->mean = 0;
        return;
    }
    if (n > RJ_BENCH_N)
        n = RJ_BENCH_N;
    for (int i = 0; i < n; i++)
        a[i] = v[i];
    for (int i = 1; i < n; i++)
    {
        uint32_t x = a[i];
        int j = i - 1;
        while (j >= 0 && a[j] > x)
        {
            a[j + 1] = a[j];
            j--;
        }
        a[j + 1] = x;
    }
    uint32_t sum = 0;
    for (int i = 0; i < n; i++)
        sum += a[i];
    s->min = a[0];
    s->med = a[n / 2];
    s->mean = sum / (uint32_t)n;
}

static void rj_bench_sample_y(const uint8_t *y, int w, int h, uint8_t *out)
{
    int xs[4] = { w / 16, w * 5 / 8, w * 7 / 8, w * 5 / 8 };
    int ys[4] = { h / 8, h / 4, h / 4, h * 3 / 4 };

    for (int i = 0; i < 4; i++)
    {
        if (xs[i] < 0) xs[i] = 0;
        if (ys[i] < 0) ys[i] = 0;
        if (xs[i] >= w) xs[i] = w - 1;
        if (ys[i] >= h) ys[i] = h - 1;
        out[i] = y[(uint32_t)ys[i] * (uint32_t)w + (uint32_t)xs[i]];
    }
}

/* One full type-1 queue decode.  Assumes rj_enter() has already been called.
 * No logging inside the timed region; errors are reported after cleanup. */
static int rj_bench_hw_once(const uint8_t *jpeg, int jpeg_size,
                            int w, int h, int scale, uint32_t max_alloc,
                            rj_bench_hw_t *tm)
{
    memset(tm, 0, sizeof(*tm));
    tm->result = -1;

    if (!jpeg || jpeg_size <= 0 || w <= 0 || h <= 0 ||
        scale < 1 || scale > 8 || (w % scale) || (h % scale))
        return -1;

    int sw = w / scale;
    int sh = h / scale;
    uint32_t stride_bytes = ((uint32_t)sw * 3) / 2;
    uint32_t frame_bytes = stride_bytes * (uint32_t)sh;
    uint32_t y_bytes = (uint32_t)sw * (uint32_t)sh;
    uint32_t alloc_bytes = frame_bytes + y_bytes + 4096;

    if (alloc_bytes > max_alloc)
        return -2;

    uint8_t *jpg_raw = 0;
    uint8_t *out_raw = 0;
    uint8_t *jpg = 0;
    uint8_t *out = 0;
    int out_canon = 0;
    int driver_held = 0;
    int pack_created = 0;
    uint32_t suite = 0;
    int ret = -4;

    uint64_t t_start = get_us_clock_value();
    uint64_t t_ready = 0;
    uint64_t t_cb = 0;

    tm->m_before = GetFreeMemForMalloc();
    tm->M_before = GetFreeMemForAllocateMemory();
    tm->canary_ok = 0;
    tm->release_ok = 0;
    tm->relmode = rj_release_mode_effective();

    jpg_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(jpeg_size + 4096);
    out_raw = fio_malloc(alloc_bytes);
    if (!out_raw)
    {
        out_raw = ((rj_alloc_t)RJ_ALLOC_MEMORY)(alloc_bytes);
        out_canon = 1;
    }

    if (!jpg_raw || !out_raw)
    {
        ret = -5;
        goto cleanup;
    }

    jpg = (uint8_t *)rj_align32((uintptr_t)jpg_raw);
    /* Match the proven one-shot placement exactly.  The benchmark used to
     * shift this by 32 bytes for a front canary; the one-shot path never
     * did, and the shifted address is the only remaining harness
     * difference. */
    out = (uint8_t *)rj_align32((uintptr_t)out_raw);

    /* Tail canary only: the engine writes forward from out, and
     * rj_extract_y writes the Y tail inside the same allocation.  The
     * 4 KB slack after frame_bytes + y_bytes holds the canary. */
    memset((uint8_t *)out_raw + alloc_bytes - 32, 0x5A, 32);

    memset(jpg, 0, jpeg_size + 4096);
    memcpy(jpg, jpeg, jpeg_size);
    clean_d_cache();

    if (RJ_RD32(0x4E98) != 0)
    {
        ret = -6;
        goto cleanup;
    }

    ((rj_void_fn_t)RJ_DP_GET_RESOURCE)();
    if (RJ_RD32(0x4E98) == 0)
    {
        ret = -6;
        goto cleanup;
    }
    driver_held = 1;

    int pk = ((rj_create_pack_t)RJ_DP_CREATE_PACK_MEMORY)(jpg, jpeg_size);
    suite = RJ_RD32(0x4EBC);
    if (suite)
        pack_created = 1;
    if (pk != 0 || suite == 0)
    {
        ret = -7;
        goto cleanup;
    }

    memset(rj_block, 0, sizeof(rj_block));
    rj_block[0x00 / 4] = suite;
    rj_block[0x04 / 4] = jpeg_size;
    rj_block[0x08 / 4] = w;
    rj_block[0x0C / 4] = h;
    rj_block[0x10 / 4] = 0;
    rj_block[0x14 / 4] = (uint32_t)(uintptr_t)out;
    rj_block[0x18 / 4] = sw;
    rj_block[0x1C / 4] = 0;
    rj_block[0x20 / 4] = 0;
    rj_block[0x24 / 4] = sw;
    rj_block[0x28 / 4] = sh;
    rj_block[0x2C / 4] = scale;
    rj_block[0x30 / 4] = scale;
    rj_block[0x34 / 4] = 1;
    rj_block[0x38 / 4] = 1;
    rj_block[0x3C / 4] = 1;
    rj_block[0x40 / 4] = 1;

    rj_decode_called = 0;
    rj_decode_result = -1;
    rj_decode_cb_us = 0;

    void *req = ((rj_malloc_t)RJ_MALLOC)(0x80);
    if (!req)
    {
        ret = -8;
        goto cleanup;
    }

    uint32_t *r = (uint32_t *)req;
    r[0] = RJ_IMPD_OPS;
    r[1] = 1;
    r[2] = 0;
    r[3] = (uint32_t)(uintptr_t)rj_decode_cbr;
    r[4] = 0x424E; /* "BN" */
    memcpy((uint8_t *)req + 0x14, rj_block, 0x44);
    memcpy(rj_notify_template, req, 0x80);

    t_ready = get_us_clock_value();
    int pr = ((rj_post_queue_t)RJ_POST_QUEUE)(
        (void *)(uintptr_t)RJ_RD32(0x30094), req, 0);

    if (pr != 0)
    {
        ret = -9;
        goto cleanup;
    }

    for (int i = 0; i < 300 && !rj_decode_called; i++)
        msleep(10);

    if (!rj_decode_called)
    {
        /* Let a lock-waiting worker finish, then check once more. */
        if (driver_held)
        {
            ((rj_void_fn_t)RJ_DP_RELEASE_RESOURCE)();
            driver_held = 0;
        }
        for (int i = 0; i < 100 && !rj_decode_called; i++)
            msleep(10);
    }

    t_cb = rj_decode_cb_us ? rj_decode_cb_us : get_us_clock_value();
    tm->engine_us = (uint32_t)(t_cb - t_ready);
    tm->result = rj_decode_called ? rj_decode_result : -100;
    tm->out_w = sw;
    tm->out_h = sh;

    if (!rj_decode_called)
    {
        /* The queued job may still be using the buffers.  Leak them and
         * stop the benchmark; do not touch the PackMemory suite. */
        tm->setup_us = (uint32_t)(t_ready - t_start);
        tm->total_us = (uint32_t)(get_us_clock_value() - t_start);
        tm->m_after = GetFreeMemForMalloc();
        tm->M_after = GetFreeMemForAllocateMemory();
        return -3;
    }

    /* Sample status 0 and 3 for diagnostics.  Status 3 is documented as a
     * completed decode, but any nonzero status is still treated as unsafe
     * for cleanup below. */
    if (rj_decode_result == 0 || rj_decode_result == 3)
    {
        uint8_t *yplane = out + frame_bytes;
        rj_extract_y(out, yplane, sw, sh);
        rj_bench_sample_y(yplane, sw, sh, tm->y_sample);
    }

    int canary_ok = 1;
    for (int i = 0; i < 32; i++)
    {
        if (((const uint8_t *)out_raw)[alloc_bytes - 32 + i] != 0x5A)
        {
            canary_ok = 0;
            break;
        }
    }
    tm->canary_ok = canary_ok;

    if (driver_held)
    {
        ((rj_void_fn_t)RJ_DP_RELEASE_RESOURCE)();
        driver_held = 0;
    }

    tm->setup_us = (uint32_t)(t_ready - t_start);
    tm->total_us = (uint32_t)(get_us_clock_value() - t_start);
    tm->m_after = GetFreeMemForMalloc();
    tm->M_after = GetFreeMemForAllocateMemory();

    if (rj_decode_result != 0)
    {
        /* Do not delete PackMemory or free the buffers: the job may still
         * be using them.  Leak everything and require a reboot. */
        return -4;
    }

    if (!canary_ok)
    {
        /* The engine wrote outside the frame.  Leaking is safer than
         * freeing a corrupted heap. */
        return -10;
    }

    tm->release_ok = 1;
    if (rj_release_after || rj_release_mode)
    {
        if (!rj_release_cleanup(req))
        {
            tm->release_ok = 0;
            /* The release/type-10 job did not complete; keep the
             * PackMemory suite and buffers alive and stop. */
            return -11;
        }
        tm->release_ok = 1;
    }

    ret = 0;

cleanup:
    if (driver_held)
        ((rj_void_fn_t)RJ_DP_RELEASE_RESOURCE)();
    if (pack_created)
        ((rj_void_fn_t)RJ_DP_DELETE_PACK_MEMORY)();
    if (jpg_raw)
        ((rj_free_t)RJ_FREE_MEMORY)(jpg_raw);
    if (out_raw)
        rj_free_buffer(out_raw, out_canon);

    uint64_t t_done = get_us_clock_value();
    if (t_ready)
        tm->setup_us = (uint32_t)(t_ready - t_start);
    if (t_cb)
        tm->teardown_us = (uint32_t)(t_done - t_cb);
    tm->total_us = (uint32_t)(t_done - t_start);
    tm->m_after = GetFreeMemForMalloc();
    tm->M_after = GetFreeMemForAllocateMemory();
    return ret;
}

static void rj_bench_pico(const uint8_t *data, int size, int w, int h,
                          int n, rj_bench_stat_t *luma_stat,
                          rj_bench_stat_t *rgb_stat, uint8_t *pico_y,
                          int *pico_ok)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    if (jpeg_rom_backend_acquire(JPEG_BACKEND_PICO) != JPEG_ROM_DECODE_OK)
    {
        rj_logf("bench pico: native decoder already used; reboot to switch");
        *pico_ok = 0;
        memset(pico_y, 0, 4);
        return;
    }
#endif

    uint32_t lcap = (uint32_t)w * (uint32_t)h;
    uint32_t rcap = lcap * 3u;
    uint8_t *lout = ((rj_alloc_t)RJ_ALLOC_MEMORY)(lcap + 4096);
    uint8_t *rout = 0;

    *pico_ok = 0;
    memset(pico_y, 0, 4);

    if (rcap <= RJ_BENCH_MAX_PICO_RGB)
        rout = ((rj_alloc_t)RJ_ALLOC_MEMORY)(rcap + 4096);
    else
        rj_logf("bench pico: rgb skipped, %d bytes > %d",
                (int)rcap, (int)RJ_BENCH_MAX_PICO_RGB);

    if (!rout)
        rj_logf("bench pico: rgb allocation failed (%d)", (int)rcap);

    uint32_t lv[RJ_BENCH_N];
    uint32_t rv[RJ_BENCH_N];
    int nl = 0;
    int nr = 0;

    if (!lout)
    {
        rj_logf("bench pico: luma allocation failed (%d)", (int)lcap);
        return;
    }

    for (int i = 0; i < n; i++)
    {
        int ow = 0;
        int oh = 0;
        rj_pico_quiet = 1;
        uint64_t t0 = get_us_clock_value();
        int r = rj_picojpeg_decode(data, size, lout, (int)lcap,
                                   &ow, &oh, 1, 0);
        uint64_t dt = get_us_clock_value() - t0;
        rj_pico_quiet = 0;

        if (r != 0)
        {
            rj_logf("bench pico luma run %d failed: %d", i, r);
            break;
        }

        lv[nl++] = (uint32_t)dt;
        if (i == 0)
        {
            rj_logf("bench pico luma dims=%dx%d", ow, oh);
            rj_bench_sample_y(lout, ow, oh, pico_y);
            *pico_ok = 1;
        }
        if (i + 1 < n && rj_bench_gap_ms > 0)
            msleep(rj_bench_gap_ms);
    }

    if (rout)
    {
        for (int i = 0; i < n; i++)
        {
            int ow = 0;
            int oh = 0;
            rj_pico_quiet = 1;
            uint64_t t0 = get_us_clock_value();
            int r = rj_picojpeg_decode(data, size, rout, (int)rcap,
                                       &ow, &oh, 0, 0);
            uint64_t dt = get_us_clock_value() - t0;
            rj_pico_quiet = 0;

            if (r != 0)
            {
                rj_logf("bench pico rgb run %d failed: %d", i, r);
                break;
            }
            if (i == 0)
                rj_logf("bench pico rgb dims=%dx%d", ow, oh);
            rv[nr++] = (uint32_t)dt;
            if (i + 1 < n && rj_bench_gap_ms > 0)
                msleep(rj_bench_gap_ms);
        }
    }

    rj_bench_stat(lv, nl, luma_stat);
    rj_bench_stat(rv, nr, rgb_stat);

    rj_logf("bench pico runs: luma=%d rgb=%d", nl, nr);

    if (lout)
        ((rj_free_t)RJ_FREE_MEMORY)(lout);
    if (rout)
        ((rj_free_t)RJ_FREE_MEMORY)(rout);
}

static void rj_bench(void)
{
    if (!rj_enter())
        return;

    if (rj_log_hook_state("bench start"))
        rj_logf("warning: a hook is installed; benchmark may be confounded");
    rj_logf("=== benchmark HW type-1 vs picojpeg ===");

    char path[64];
    snprintf(path, sizeof(path), "%s:/ROMTEST.JPG", rj_drive());

    uint8_t *data = NULL;
    uint8_t *data_raw = NULL;
    uint32_t size = 0;
    if (rj_read_jpeg_file(path, "bench", &data, &data_raw, &size) != 0)
    {
        rj_leave();
        return;
    }

    int w = 0;
    int h = 0;
    int d = rj_jpeg_dims(data, size, &w, &h);
    if (d != 0 || w <= 0 || h <= 0)
    {
        rj_logf("bench: dims ret=%d (need baseline SOF0/SOF1)", d);
        fio_free(data_raw);
        rj_leave();
        return;
    }

    if ((w & 7) || (h & 7) || w > 8192 || h > 8192)
    {
        rj_logf("bench: unsupported dims %dx%d (need multiple of 8, max 8192)",
                w, h);
        fio_free(data_raw);
        rj_leave();
        return;
    }

    uint32_t need = ((uint32_t)w * (uint32_t)h * 3u) / 2u +
                    (uint32_t)w * (uint32_t)h + 4096u;
    if (need > RJ_BENCH_MAX_ALLOC)
    {
        rj_logf("bench: %dx%d needs %d bytes at scale 1 (limit %d)",
                w, h, (int)need, (int)RJ_BENCH_MAX_ALLOC);
        rj_logf("bench: use a smaller file; reduced-scale benchmark not enabled yet");
        fio_free(data_raw);
        rj_leave();
        return;
    }

    int runs = rj_bench_runs;
    if (runs < 1) runs = 1;
    if (runs > RJ_BENCH_N) runs = RJ_BENCH_N;

    int do_hw = rj_bench_hw ? 1 : 0;
    int do_pico = rj_bench_pico_enabled ? 1 : 0;

    rj_logf("bench: file=%s size=%d dims=%dx%d scale=1 runs=%d gap=%d hw=%d pico=%d card_log=%d",
            path, (int)size, w, h, runs, rj_bench_gap_ms,
            do_hw, do_pico, rj_bench_card_log);
    rj_logf("bench: heap before m=%d M=%d",
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());

    if (!do_hw && !do_pico)
    {
        rj_logf("bench: hardware and pico both disabled");
        fio_free(data_raw);
        rj_leave();
        return;
    }

    if (do_hw && RJ_RD32(0x300A4) != 1)
    {
        ((rj_void_fn_t)RJ_IMPD_INIT)();
        msleep(200);
    }

    uint32_t setup_v[RJ_BENCH_N];
    uint32_t engine_v[RJ_BENCH_N];
    uint32_t teardown_v[RJ_BENCH_N];
    uint32_t total_v[RJ_BENCH_N];
    int nh = 0;
    int leaked = 0;
    uint8_t hw_y[4] = { 0 };
    int hw_ok = 0;

    if (do_hw)
    {
        for (int i = 0; i < runs; i++)
        {
            rj_bench_hw_t tm;
            int r = rj_bench_hw_once(data, (int)size, w, h, 1,
                                     RJ_BENCH_MAX_ALLOC, &tm);

            rj_logf("bench hw run %d: status=%d setup=%d engine=%d teardn=%d total=%d canary=%d release=%d relmode=%d y=%d,%d,%d,%d",
                    i, tm.result,
                    (int)tm.setup_us, (int)tm.engine_us,
                    (int)tm.teardown_us, (int)tm.total_us,
                    tm.canary_ok, tm.release_ok, tm.relmode,
                    (int)tm.y_sample[0], (int)tm.y_sample[1],
                    (int)tm.y_sample[2], (int)tm.y_sample[3]);
            rj_logf("bench hw run %d res: m=%d M=%d dm=%d dM=%d 4EBC=%08x 4E98=%08x 300A8=%08x",
                    i, tm.m_after, tm.M_after,
                    tm.m_after - tm.m_before, tm.M_after - tm.M_before,
                    (unsigned)RJ_RD32(0x4EBC),
                    (unsigned)RJ_RD32(0x4E98),
                    (unsigned)RJ_RD32(0x300A8));

            if (r != 0)
            {
                rj_logf("bench hw run %d FAILED r=%d; hardware stopped",
                        i, r);
                if (r == -3 || r == -4 || r == -10 || r == -11)
                {
                    rj_logf("bench: buffers/PackMemory leaked; reboot before another run");
                    leaked = 1;
                }
                break;
            }

            setup_v[nh] = tm.setup_us;
            engine_v[nh] = tm.engine_us;
            teardown_v[nh] = tm.teardown_us;
            total_v[nh] = tm.total_us;
            if (i == 0)
            {
                memcpy(hw_y, tm.y_sample, 4);
                hw_ok = 1;
            }
            nh++;

            if (i + 1 < runs && rj_bench_gap_ms > 0)
                msleep(rj_bench_gap_ms);
        }
    }

    rj_bench_stat_t s_setup, s_engine, s_teardown, s_total;
    rj_bench_stat(setup_v, nh, &s_setup);
    rj_bench_stat(engine_v, nh, &s_engine);
    rj_bench_stat(teardown_v, nh, &s_teardown);
    rj_bench_stat(total_v, nh, &s_total);

    rj_bench_stat_t p_luma, p_rgb;
    memset(&p_luma, 0, sizeof(p_luma));
    memset(&p_rgb, 0, sizeof(p_rgb));
    uint8_t pico_y[4] = { 0 };
    int pico_ok = 0;

    if (!do_pico)
        rj_logf("bench: pico disabled");
    else if (leaked)
        rj_logf("bench: pico skipped after leaked hardware failure");
    else
        rj_bench_pico(data, (int)size, w, h, runs,
                      &p_luma, &p_rgb, pico_y, &pico_ok);

    if (do_hw)
    {
        rj_logf("bench hw n=%d setup  min=%d med=%d mean=%d us",
                nh, (int)s_setup.min, (int)s_setup.med, (int)s_setup.mean);
        rj_logf("bench hw n=%d engine min=%d med=%d mean=%d us",
                nh, (int)s_engine.min, (int)s_engine.med, (int)s_engine.mean);
        rj_logf("bench hw n=%d teardn min=%d med=%d mean=%d us",
                nh, (int)s_teardown.min, (int)s_teardown.med, (int)s_teardown.mean);
        rj_logf("bench hw n=%d total  min=%d med=%d mean=%d us",
                nh, (int)s_total.min, (int)s_total.med, (int)s_total.mean);
    }
    else
    {
        rj_logf("bench hw skipped");
    }

    if (do_pico && !leaked)
    {
        rj_logf("bench pico luma min=%d med=%d mean=%d us",
                (int)p_luma.min, (int)p_luma.med, (int)p_luma.mean);
        rj_logf("bench pico rgb  min=%d med=%d mean=%d us",
                (int)p_rgb.min, (int)p_rgb.med, (int)p_rgb.mean);
    }

    if (do_hw && do_pico && !leaked && p_luma.med && s_engine.med)
    {
        uint32_t r_engine = (s_engine.med * 100u) / p_luma.med;
        uint32_t r_total = (s_total.med * 100u) / p_luma.med;
        rj_logf("bench ratio engine/pico_luma=%d.%02d total/pico_luma=%d.%02d",
                (int)(r_engine / 100), (int)(r_engine % 100),
                (int)(r_total / 100), (int)(r_total % 100));
    }

    if (hw_ok && pico_ok)
    {
        rj_logf("bench Y hw:   %d %d %d %d",
                (int)hw_y[0], (int)hw_y[1], (int)hw_y[2], (int)hw_y[3]);
        rj_logf("bench Y pico: %d %d %d %d",
                (int)pico_y[0], (int)pico_y[1], (int)pico_y[2], (int)pico_y[3]);
    }

    if (rj_bench_settle_ms > 0)
    {
        rj_logf("bench: settle %d ms", rj_bench_settle_ms);
        msleep(rj_bench_settle_ms);
    }

    fio_free(data_raw);
    rj_leave();
}

/* ------------------------------------------------------------------------- */
/* playback job capture                                                      */
/* ------------------------------------------------------------------------- */

#define RJ_CAPTURE_MAX 8

typedef struct
{
    uint32_t handle;
    uint32_t params;
    uint32_t caller;
    uint32_t block[0x44 / 4];
} rj_capture_t;

static rj_capture_t rj_captures[RJ_CAPTURE_MAX];
static volatile int rj_capture_count;
static volatile int rj_capture_installed;

void rj_impd_capture(uint32_t *regs) __attribute__((noinline, used));
void rj_impd_capture(uint32_t *regs)
{
    int i = rj_capture_count;
    if (i >= RJ_CAPTURE_MAX)
        i = RJ_CAPTURE_MAX - 1;

    rj_capture_t *c = &rj_captures[i];
    c->handle = regs[1];  /* r0 */
    c->params = regs[2];  /* r1 */
    c->caller = regs[14]; /* lr: return address into the caller */

    if (regs[2])
        memcpy(c->block, (const void *)(uintptr_t)regs[2], sizeof(c->block));

    if (rj_capture_count < RJ_CAPTURE_MAX)
        rj_capture_count++;
}

void rj_impd_hook(void) __attribute__((naked, used));
void rj_impd_hook(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl rj_impd_capture\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D47F0\n"           /* original push {r4-r9,sl,lr} */
        ".word 0xE51FF004\n"           /* ldr pc, [pc, #-4] */
        ".word 0xFFC4A62C\n"           /* target + 4 */
    );
}

static void rj_capture_install(void)
{
    if (!rj_enter())
        return;

    rj_logf("=== install playback capture hook ===");

    if (PLAY_MODE)
    {
        rj_logf("skipped: camera is in playback mode");
        rj_leave();
        return;
    }

    if (rj_capture_installed)
    {
        rj_logf("already installed in this session");
        rj_leave();
        return;
    }

    uint32_t hook = (uint32_t)(uintptr_t)rj_impd_hook;
    rj_logf("hook=%08x target=%08x cave=%08x",
            hook, RJ_CAPTURE_TARGET, RJ_CAPTURE_CAVE);

    int e1 = patch_memory(RJ_CAPTURE_CAVE + 4, RJ_CAPTURE_CAVE_ORIG, hook,
                          "romjpeg capture literal");
    int e2 = patch_instruction(RJ_CAPTURE_CAVE, RJ_CAPTURE_CAVE_ORIG,
                               RJ_CAPTURE_LDR_PC, "romjpeg capture trampoline");
    int e3 = patch_instruction(RJ_CAPTURE_TARGET, RJ_CAPTURE_TARGET_ORIG,
                               RJ_CAPTURE_BRANCH, "romjpeg capture hook");

    rj_logf("patch literal=%d trampoline=%d target=%d", e1, e2, e3);
    rj_logf("cave literal readback=%08x", RJ_RD32(RJ_CAPTURE_CAVE + 4));

    if (e1 == 0 && e2 == 0 && e3 == 0)
    {
        rj_capture_installed = 1;
        rj_logf("installed; exit ML, view a JPEG in playback, return and dump");
    }
    else
    {
        rj_logf("patch failed; reboot before retry");
    }

    rj_leave();
}

static void rj_capture_dump(void)
{
    if (!rj_enter())
        return;

    int n = rj_capture_count;
    rj_logf("=== captured IMPD blocks: %d ===", n);

    for (int i = 0; i < n && i < RJ_CAPTURE_MAX; i++)
    {
        rj_capture_t *c = &rj_captures[i];
        rj_logf("capture %d: handle=%08x params=%08x caller=%08x",
                i, c->handle, c->params, c->caller);

        for (int w = 0; w < (0x44 / 4); w++)
            rj_logf("  +%02x: %08x", w * 4, c->block[w]);
    }

    if (n == 0)
        rj_logf("no captures; install the hook, view a JPEG in playback, then dump");

    rj_leave();
}

static void rj_capture_remove(void)
{
    if (!rj_enter())
        return;

    rj_logf("=== remove playback capture hook ===");

    int e3 = unpatch_memory(RJ_CAPTURE_TARGET);
    int e2 = unpatch_memory(RJ_CAPTURE_CAVE);
    int e1 = unpatch_memory(RJ_CAPTURE_CAVE + 4);

    rj_logf("unpatch target=%d trampoline=%d literal=%d", e3, e2, e1);
    rj_capture_installed = 0;
    rj_leave();
}

/* ------------------------------------------------------------------------- */
/* IMPD post capture                                                         */
/* ------------------------------------------------------------------------- */

#define RJ_POSTCAP_MAX 32

typedef struct
{
    uint32_t type;
    uint32_t tag;
    uint32_t caller;
    uint32_t req[0x80 / 4];
} rj_postcap_t;

static rj_postcap_t rj_postcaps[RJ_POSTCAP_MAX];
static volatile int rj_postcap_count;
static volatile int rj_post_installed;

void rj_post_capture(uint32_t *regs) __attribute__((noinline, used));
void rj_post_capture(uint32_t *regs)
{
    uint32_t queue = regs[1];  /* r0 */
    uint32_t reqp  = regs[2];  /* r1 */

    if (!reqp || queue != RJ_RD32(0x30094))
        return;

    uint32_t *r = (uint32_t *)(uintptr_t)reqp;
    if (r[0] != RJ_IMPD_OPS)
        return;

    int i = rj_postcap_count;
    if (i >= RJ_POSTCAP_MAX)
        i = RJ_POSTCAP_MAX - 1;

    rj_postcaps[i].type = r[1];
    rj_postcaps[i].tag = r[4];
    rj_postcaps[i].caller = regs[14];
    memcpy(rj_postcaps[i].req, r, sizeof(rj_postcaps[i].req));

    if (rj_postcap_count < RJ_POSTCAP_MAX)
        rj_postcap_count++;
}

void rj_post_hook(void) __attribute__((naked, used));
void rj_post_hook(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl rj_post_capture\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D45F0\n"           /* original push {r4,r5,r6,r7,r8,sl,lr} */
        ".word 0xE51FF004\n"           /* ldr pc, [pc, #-4] */
        ".word 0xFFCFE4C8\n"           /* target + 4 */
    );
}

/* ------------------------------------------------------------------------- */
/* type-8 analysis info capture                                              */
/* ------------------------------------------------------------------------- */

#define RJ_INFO_MAX 8

typedef struct
{
    uint32_t tag;
    uint32_t caller;
    uint32_t data[0x200 / 4];
} rj_info_t;

static rj_info_t rj_infos[RJ_INFO_MAX];
static volatile int rj_info_count;
static volatile int rj_info_installed;

void rj_info_capture(uint32_t *regs) __attribute__((noinline, used));
void rj_info_capture(uint32_t *regs)
{
    uint32_t tag = regs[1]; /* r0: info struct pointer */

    if (tag < 0x1000 || tag >= 0x008FF000)
        return;

    int i = rj_info_count;
    if (i >= RJ_INFO_MAX)
        i = RJ_INFO_MAX - 1;

    rj_infos[i].tag = tag;
    rj_infos[i].caller = regs[14];
    memcpy(rj_infos[i].data, (const void *)(uintptr_t)tag,
           sizeof(rj_infos[i].data));

    if (rj_info_count < RJ_INFO_MAX)
        rj_info_count++;
}

void rj_info_hook(void) __attribute__((naked, used));
void rj_info_hook(void)
{
    asm volatile(
        "push {r0-r12, lr}\n"
        "mrs r0, cpsr\n"
        "push {r0}\n"
        "mov r0, sp\n"
        "bl rj_info_capture\n"
        "pop {r0}\n"
        "msr cpsr_f, r0\n"
        "pop {r0-r12, lr}\n"
        ".word 0xE92D4010\n"           /* original push {r4,lr} */
        ".word 0xE51FF004\n"           /* ldr pc, [pc, #-4] */
        ".word 0xFFC53620\n"           /* target + 4 */
    );
}

static int rj_log_hook_state(const char *where)
{
    int hooks = (rj_capture_installed ? 1 : 0) |
                (rj_post_installed ? 2 : 0) |
                (rj_info_installed ? 4 : 0);

    rj_logf("%s: hooks capture=%d post=%d info=%d; shutdown=%d play=%d inprog=%d",
            where, !!(hooks & 1), !!(hooks & 2), !!(hooks & 4),
            ml_shutdown_requested ? 1 : 0,
            PLAY_MODE ? 1 : 0,
            rj_decode_in_progress ? 1 : 0);
    return hooks;
}

static void rj_post_install(void)
{
    if (!rj_enter())
        return;

    rj_logf("=== install IMPD post capture hook ===");

    if (PLAY_MODE)
    {
        rj_logf("skipped: camera is in playback mode");
        rj_leave();
        return;
    }

    if (rj_post_installed)
    {
        rj_logf("already installed in this session");
        rj_leave();
        return;
    }

    uint32_t hook = (uint32_t)(uintptr_t)rj_post_hook;
    rj_logf("post hook=%08x target=%08x cave=%08x",
            hook, RJ_POST_TARGET, RJ_POST_CAVE);

    int e1 = patch_memory(RJ_POST_CAVE + 4, RJ_POST_CAVE_ORIG, hook,
                          "romjpeg post literal");
    int e2 = patch_instruction(RJ_POST_CAVE, RJ_POST_CAVE_ORIG,
                               RJ_CAPTURE_LDR_PC, "romjpeg post trampoline");
    int e3 = patch_instruction(RJ_POST_TARGET, RJ_POST_TARGET_ORIG,
                               RJ_POST_BRANCH, "romjpeg post hook");

    rj_logf("post patch literal=%d trampoline=%d target=%d", e1, e2, e3);
    rj_logf("post cave literal readback=%08x", RJ_RD32(RJ_POST_CAVE + 4));

    uint32_t ihook = (uint32_t)(uintptr_t)rj_info_hook;
    rj_logf("info hook=%08x target=%08x cave=%08x",
            ihook, RJ_INFO_TARGET, RJ_INFO_CAVE);

    int i1 = patch_memory(RJ_INFO_CAVE + 4, RJ_INFO_CAVE_ORIG, ihook,
                          "romjpeg info literal");
    int i2 = patch_instruction(RJ_INFO_CAVE, RJ_INFO_CAVE_ORIG,
                               RJ_CAPTURE_LDR_PC, "romjpeg info trampoline");
    int i3 = patch_instruction(RJ_INFO_TARGET, RJ_INFO_TARGET_ORIG,
                               RJ_INFO_BRANCH, "romjpeg info hook");

    rj_logf("info patch literal=%d trampoline=%d target=%d", i1, i2, i3);
    rj_logf("info cave literal readback=%08x", RJ_RD32(RJ_INFO_CAVE + 4));

    if (e1 == 0 && e2 == 0 && e3 == 0)
    {
        rj_post_installed = 1;
        rj_logf("installed; exit ML, view a JPEG in playback, return and dump posts");
    }
    else
    {
        rj_logf("post patch failed; reboot before retry");
    }

    if (i1 == 0 && i2 == 0 && i3 == 0)
    {
        rj_info_installed = 1;
        rj_logf("info capture installed");
    }
    else
    {
        rj_logf("info patch failed; reboot before retry");
    }

    rj_leave();
}

static void rj_post_dump(void)
{
    if (!rj_enter())
        return;

    int n = rj_postcap_count;
    rj_logf("=== captured IMPD posts: %d ===", n);

    for (int i = 0; i < n && i < RJ_POSTCAP_MAX; i++)
    {
        rj_logf("post %d: type=%d tag=%08x caller=%08x",
                i, (int)rj_postcaps[i].type, rj_postcaps[i].tag,
                rj_postcaps[i].caller);

        if (rj_postcaps[i].type == 4)
            rj_logf("  type4 input=%08x (request+0x20 / params+0x0c)",
                    rj_postcaps[i].req[8]);

        for (int w = 0; w < (0x80 / 4); w += 8)
            rj_logf("  +%02x: %08x %08x %08x %08x %08x %08x %08x %08x",
                    w * 4,
                    rj_postcaps[i].req[w + 0], rj_postcaps[i].req[w + 1],
                    rj_postcaps[i].req[w + 2], rj_postcaps[i].req[w + 3],
                    rj_postcaps[i].req[w + 4], rj_postcaps[i].req[w + 5],
                    rj_postcaps[i].req[w + 6], rj_postcaps[i].req[w + 7]);

    }

    if (n == 0)
        rj_logf("no posts; install the post hook, view a JPEG in playback, then dump");

    int ni = rj_info_count;
    rj_logf("=== captured type8 info structs: %d ===", ni);
    for (int i = 0; i < ni && i < RJ_INFO_MAX; i++)
    {
        rj_logf("info %d: tag=%08x caller=%08x",
                i, rj_infos[i].tag, rj_infos[i].caller);

        for (int w = 0; w < 128; w += 8)
            rj_logf("  info+%03x: %08x %08x %08x %08x %08x %08x %08x %08x",
                    w * 4,
                    rj_infos[i].data[w + 0], rj_infos[i].data[w + 1],
                    rj_infos[i].data[w + 2], rj_infos[i].data[w + 3],
                    rj_infos[i].data[w + 4], rj_infos[i].data[w + 5],
                    rj_infos[i].data[w + 6], rj_infos[i].data[w + 7]);
    }

    rj_leave();
}

static void rj_post_remove(void)
{
    if (!rj_enter())
        return;

    rj_logf("=== remove IMPD post capture hook ===");

    int e3 = unpatch_memory(RJ_POST_TARGET);
    int e2 = unpatch_memory(RJ_POST_CAVE);
    int e1 = unpatch_memory(RJ_POST_CAVE + 4);

    rj_logf("post unpatch target=%d trampoline=%d literal=%d", e3, e2, e1);
    rj_post_installed = 0;

    int i3 = unpatch_memory(RJ_INFO_TARGET);
    int i2 = unpatch_memory(RJ_INFO_CAVE);
    int i1 = unpatch_memory(RJ_INFO_CAVE + 4);

    rj_logf("info unpatch target=%d trampoline=%d literal=%d", i3, i2, i1);
    rj_info_installed = 0;
    rj_leave();
}

/* ------------------------------------------------------------------------- */
/* menu / module                                                             */
/* ------------------------------------------------------------------------- */

enum
{
    RJ_MENU_DUMP = 0,
    RJ_MENU_GCD,
    RJ_MENU_CHECK,
    RJ_MENU_RESOURCE,
    RJ_MENU_DECODE,
    RJ_MENU_DECODE_320,
    RJ_MENU_FILE,
    RJ_MENU_BURST,
    RJ_MENU_LOAD,
    RJ_MENU_LOADED_DECODE,
    RJ_MENU_PICO_FILE,
    RJ_MENU_BENCH,
    RJ_MENU_WORKER,
    RJ_MENU_ENCODE,
    RJ_MENU_ROUNDTRIP,
    RJ_MENU_ENCODE_RGB,
    RJ_MENU_ENCODE_RGB32,
    RJ_MENU_ENCODE_MODE34,
    RJ_MENU_CONV_BENCH,
    RJ_MENU_L_YUV,
    RJ_MENU_ENO,
    RJ_MENU_PICO,
    RJ_MENU_CAPTURE_INSTALL,
    RJ_MENU_CAPTURE_DUMP,
    RJ_MENU_CAPTURE_REMOVE,
    RJ_MENU_POST_INSTALL,
    RJ_MENU_POST_DUMP,
    RJ_MENU_POST_REMOVE,
    RJ_MENU_COUNT
};

static struct menu_entry rj_submenu[] =
{
    {
        .name = "Dump tasks and globals",
        .select = run_in_separate_task,
        .priv = rj_dump_all,
        .help = "Read-only: ImagePlayDriver state and current task.",
    },
    {
        .name = "Test pure ROM call",
        .select = run_in_separate_task,
        .priv = rj_test_gcd,
        .help = "Calls Dp_GetGreatestCommonDivisor(12,18); expect 6.",
    },
    {
        .name = "Test Dp_CheckJpegInfo",
        .select = run_in_separate_task,
        .priv = rj_test_check_info,
        .help = "Validates a synthetic A struct; no decode.",
    },
    {
        .name = "Acquire/release driver",
        .select = run_in_separate_task,
        .priv = rj_test_resource,
        .help = "Round-trips Dp_GetImagePlayDriverResource.",
        .shidden = 1, /* enabled by romjpeg.resource=1 */
    },
    {
        .name = "Decode 160x120 queue",
        .select = run_in_separate_task,
        .priv = rj_test_decode,
        .help = "Post the embedded JPEG to the IMPD queue with the corrected block.",
        .shidden = 1, /* disabled; see romjpeg.decode_unsafe */
    },
    {
        .name = "Decode 320x240 queue",
        .select = run_in_separate_task,
        .priv = rj_test_decode_320,
        .help = "Post a 320x240 embedded JPEG to the IMPD queue.",
        .shidden = 1, /* disabled; see romjpeg.decode_unsafe */
    },
    {
        .name = "Decode ROMTEST.JPG queue",
        .select = run_in_separate_task,
        .priv = rj_test_file,
        .help = "Read A:/ROMTEST.JPG and decode it via the IMPD queue.",
        .shidden = 1, /* disabled; see romjpeg.decode_unsafe */
    },
    {
        .name = "Decode ROMTEST.JPG burst",
        .select = run_in_separate_task,
        .priv = rj_burst_file,
        .help = "Native decoder: N back-to-back decodes, no menu/Trash between.",
        .shidden = 1, /* enabled by ML_JPEG_DECODER=rom + decode_unsafe */
    },
    {
        .name = "Load ROMTEST.JPG",
        .select = run_in_separate_task,
        .priv = rj_load_romtest,
        .help = "Read ROMTEST.JPG into RAM; no decode.",
        .shidden = 1, /* disabled; see romjpeg.decode_unsafe */
    },
    {
        .name = "Decode loaded JPEG",
        .select = run_in_separate_task,
        .priv = rj_decode_loaded,
        .help = "Decode the loaded ROMTEST.JPG with no further file I/O.",
        .shidden = 1, /* disabled; see romjpeg.decode_unsafe */
    },
    {
        .name = "Compare picojpeg ROMTEST.JPG",
        .select = run_in_separate_task,
        .priv = rj_test_file_picojpeg,
        .help = "Decode the real ROMTEST.JPG with picojpeg (full luma/RGB).",
        .shidden = 1, /* disabled; see romjpeg.decode_unsafe */
    },
    {
        .name = "Benchmark HW vs picojpeg",
        .select = run_in_separate_task,
        .priv = rj_bench,
        .help = "5x full-scale type-1 decode vs picojpeg luma/RGB on ROMTEST.JPG.",
        .shidden = 1, /* enabled by romjpeg.bench=1 */
    },
    {
        .name = "Decode 160x120 worker (HANG)",
        .select = run_in_separate_task,
        .priv = rj_test_worker,
        .help = "Call the type-1 worker directly; may hang, use the queue test first.",
        .shidden = 1, /* disabled; see romjpeg.decode_unsafe */
    },
    {
        .name = "Encode 160x120 queue",
        .select = run_in_separate_task,
        .priv = rj_test_encode,
        .help = "Post a type-7 encode job with a synthetic packed-YUV frame.",
        .shidden = 1, /* enabled by romjpeg.encode=1 */
    },
    {
        .name = "Roundtrip decode -> encode",
        .select = run_in_separate_task,
        .priv = rj_test_roundtrip,
        .help = "Decode the embedded JPEG, then feed its YUV to the encoder.",
        .shidden = 1, /* enabled by romjpeg.encode=1 */
    },
    {
        .name = "Encode RGB 160/320/640",
        .select = run_in_separate_task,
        .priv = rj_test_encode_rgb_sizes,
        .help = "RGB->YUV in place, then encode; logs time, size and memory.",
        .shidden = 1, /* enabled by romjpeg.encode=1 */
    },
    {
        .name = "Encode 32bpp layouts",
        .select = run_in_separate_task,
        .priv = rj_test_encode_rgb32,
        .help = "Try RGB/YUV orderings with +0x00=2 (32bpp input).",
        .shidden = 1, /* enabled by romjpeg.encode=1 */
    },
    {
        .name = "Test +0x34 sweep",
        .select = run_in_separate_task,
        .priv = rj_test_encode_mode34,
        .help = "Encode 12bpp input with +0x34 = 0/1/2; inspect SOF/scan.",
        .shidden = 1, /* enabled by romjpeg.encode=1 */
    },
    {
        .name = "Convert RGB->YUV benchmark",
        .select = run_in_separate_task,
        .priv = rj_test_conv_bench,
        .help = "Isolated conversion timing at 160/320/640, min of 3.",
        .shidden = 1, /* enabled by romjpeg.encode=1 */
    },
    {
        .name = "Test L YUV buffer",
        .select = run_in_separate_task,
        .priv = rj_test_l_yuv,
        .help = "Allocate ~18MB YUV and test an L-size hardware encode.",
        .shidden = 1, /* enabled by romjpeg.encode=1 */
    },
    {
        .name = "Decode 160x120 EnoJPEG4",
        .select = run_in_separate_task,
        .priv = rj_test_eno,
        .help = "Decode the embedded JPEG with the EnoJPEG4 software codec.",
        .shidden = 1, /* enabled by romjpeg.eno=1 */
    },
    {
        .name = "Decode 160x120 picojpeg",
        .select = run_in_separate_task,
        .priv = rj_test_picojpeg,
        .help = "Reference decode of the same JPEG with the shared picojpeg2.",
        .shidden = 1, /* enabled by romjpeg.eno=1 */
    },
    {
        .name = "Install capture hook",
        .select = run_in_separate_task,
        .priv = rj_capture_install,
        .help = "Patch playback IMPD_ExecuteJpegDecoding to capture its job block.",
        .shidden = 1, /* enabled by romjpeg.capture=1 */
    },
    {
        .name = "Dump captured blocks",
        .select = run_in_separate_task,
        .priv = rj_capture_dump,
        .help = "Write captured IMPD parameter blocks to ROMJPEG.LOG.",
        .shidden = 1, /* enabled by romjpeg.capture=1 */
    },
    {
        .name = "Remove capture hook",
        .select = run_in_separate_task,
        .priv = rj_capture_remove,
        .help = "Undo the playback capture patch (or just reboot).",
        .shidden = 1, /* enabled by romjpeg.capture=1 */
    },
    {
        .name = "Install post capture hook",
        .select = run_in_separate_task,
        .priv = rj_post_install,
        .help = "Capture every IMPD message posted during playback.",
        .shidden = 1, /* enabled by romjpeg.capture=1 */
    },
    {
        .name = "Dump post captures",
        .select = run_in_separate_task,
        .priv = rj_post_dump,
        .help = "Write captured IMPD message types and blocks to ROMJPEG.LOG.",
        .shidden = 1, /* enabled by romjpeg.capture=1 */
    },
    {
        .name = "Remove post capture hook",
        .select = run_in_separate_task,
        .priv = rj_post_remove,
        .help = "Undo the PostMessageQueue capture patch (or just reboot).",
        .shidden = 1, /* enabled by romjpeg.capture=1 */
    },
    MENU_EOL,
};

static struct menu_entry rj_menu[] =
{
    {
        .name = "ROM JPEG probe",
        .select = menu_open_submenu,
        .help = "Probe Canon's ROM JPEG pipeline (450D 1.1.0).",
        .children = rj_submenu,
    },
};

static unsigned int rj_init(void)
{
    rj_submenu[RJ_MENU_RESOURCE].shidden = rj_resource_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_DECODE].shidden = rj_decode_unsafe ? 0 : 1;
    rj_submenu[RJ_MENU_DECODE_320].shidden = rj_decode_unsafe ? 0 : 1;
    rj_submenu[RJ_MENU_FILE].shidden = rj_decode_unsafe ? 0 : 1;
#ifdef FEATURE_ROM_JPEG_DECODER
    rj_submenu[RJ_MENU_BURST].shidden = rj_decode_unsafe ? 0 : 1;
#else
    rj_submenu[RJ_MENU_BURST].shidden = 1;
#endif
    rj_submenu[RJ_MENU_LOAD].shidden = rj_decode_unsafe ? 0 : 1;
    rj_submenu[RJ_MENU_LOADED_DECODE].shidden = rj_decode_unsafe ? 0 : 1;
    rj_submenu[RJ_MENU_PICO_FILE].shidden = rj_decode_unsafe ? 0 : 1;
    rj_submenu[RJ_MENU_BENCH].shidden = rj_bench_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_WORKER].shidden = rj_decode_unsafe ? 0 : 1;
    rj_submenu[RJ_MENU_ENCODE].shidden = rj_encode_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_ROUNDTRIP].shidden = rj_encode_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_ENCODE_RGB].shidden = rj_encode_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_ENCODE_RGB32].shidden = rj_encode_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_ENCODE_MODE34].shidden = rj_encode_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_CONV_BENCH].shidden = rj_encode_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_L_YUV].shidden = rj_encode_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_ENO].shidden = rj_eno_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_PICO].shidden = rj_eno_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_CAPTURE_INSTALL].shidden = rj_capture_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_CAPTURE_DUMP].shidden = rj_capture_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_CAPTURE_REMOVE].shidden = rj_capture_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_POST_INSTALL].shidden = rj_capture_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_POST_DUMP].shidden = rj_capture_enabled ? 0 : 1;
    rj_submenu[RJ_MENU_POST_REMOVE].shidden = rj_capture_enabled ? 0 : 1;

    menu_add("Debug", rj_menu, COUNT(rj_menu));
    return 0;
}

static unsigned int rj_deinit(void)
{
    if (rj_capture_installed)
    {
        unpatch_memory(RJ_CAPTURE_TARGET);
        unpatch_memory(RJ_CAPTURE_CAVE);
        unpatch_memory(RJ_CAPTURE_CAVE + 4);
    }

    if (rj_post_installed)
    {
        unpatch_memory(RJ_POST_TARGET);
        unpatch_memory(RJ_POST_CAVE);
        unpatch_memory(RJ_POST_CAVE + 4);
    }

    if (rj_info_installed)
    {
        unpatch_memory(RJ_INFO_TARGET);
        unpatch_memory(RJ_INFO_CAVE);
        unpatch_memory(RJ_INFO_CAVE + 4);
    }

    if (rj_loaded_raw)
    {
        rj_free_buffer(rj_loaded_raw, rj_loaded_canon);
        rj_loaded_raw = 0;
        rj_loaded_jpeg = 0;
        rj_loaded_canon = 0;
    }

    menu_remove("ROM JPEG probe", rj_menu, COUNT(rj_menu));
    return 0;
}

MODULE_CONFIGS_START()
    MODULE_CONFIG(rj_decode_unsafe)
    MODULE_CONFIG(rj_decode_scale)
    MODULE_CONFIG(rj_decode_max_kb)
    MODULE_CONFIG(rj_jpeg_lowmem)
    MODULE_CONFIG(rj_memlog)
    MODULE_CONFIG(rj_settle_ms)
    MODULE_CONFIG(rj_burst_runs)
    MODULE_CONFIG(rj_burst_scale)
    MODULE_CONFIG(rj_burst_max_kb)
    MODULE_CONFIG(rj_burst_gap_ms)
    MODULE_CONFIG(rj_resource_enabled)
    MODULE_CONFIG(rj_capture_enabled)
    MODULE_CONFIG(rj_bench_enabled)
    MODULE_CONFIG(rj_bench_runs)
    MODULE_CONFIG(rj_bench_gap_ms)
    MODULE_CONFIG(rj_bench_hw)
    MODULE_CONFIG(rj_bench_pico_enabled)
    MODULE_CONFIG(rj_bench_card_log)
    MODULE_CONFIG(rj_bench_settle_ms)
    MODULE_CONFIG(rj_release_after)
    MODULE_CONFIG(rj_release_mode)
    MODULE_CONFIG(rj_encode_enabled)
    MODULE_CONFIG(rj_encode_input)
    MODULE_CONFIG(rj_encode_max)
    MODULE_CONFIG(rj_verify_enabled)
    MODULE_CONFIG(rj_eno_enabled)
    MODULE_CONFIG(rj_dump_enabled)
MODULE_CONFIGS_END()

MODULE_INFO_START()
    MODULE_INIT(rj_init)
    MODULE_DEINIT(rj_deinit)
MODULE_INFO_END()
