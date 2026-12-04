/**
 * mj_rec - LiveView capture: ROM hook, polling fallback and LV qscale patch.
 */

#include "mj_rec.h"

/* LiveView JPEG quality (LV encoder only).
 *
 * Canon's LV encoder loads the qscale byte through the table pointer that
 * LVJpegEncodePath receives (the pointer is published at MEM(0x2E030) by the
 * property handler for 0xC0F03070 -> message 0x80030003 -> 0xFFBFA994).
 * That pointer is late-bound: it can be rebound, and it can be left dangling
 * after Canon frees the old table, so the table must never be written.
 *
 * Patch the lookup itself instead:
 *
 *     0xFFBFA110  ldrb r4, [ip, r2]    ; qscale = table[8]
 *  -> 0xFFBFA110  mov  r4, #q
 *
 * This is pointer-independent, affects only this LV encode path, and is
 * restored on Stop.  Use only values that exist in Canon's own table
 * (17 26 38 50 61 72 79 87 91 95); an out-of-table value such as 60 made the
 * encoder stop delivering frames.
 *
 * The function is LVJpegEncodePath(r0=ctx, r1=frame).  The frame descriptor
 * is { Y, J, Y411, status, q_index, path_index }; the context contributes
 * width/height.  The q index is the only per-frame compression parameter.
 * PITFALLS 17.14 has the full layout and the JP56 register writes.
 */
#define MJ_LVQ_ADDR      0xFFBFA110u
#define MJ_LVQ_ORIG      0xE7DC4002u     /* ldrb r4, [ip, r2] */
#define MJ_LVQ_MOV_BASE  0xE3A04000u     /* mov r4, #imm */

int mj_rec_lvq_instr_patched;

/* ROM hook state (0xFFAD586C).  mj_rec_hook_busy lets Stop wait for an
 * in-flight callback before unpatching/freeing. */
volatile int mj_rec_patched;
volatile int mj_rec_hook_busy;

/* Optional trampoline used when the relocated module image is out of BL
 * range (shoot_malloc, 0x17xxxxxx). */
static uint32_t* mj_rec_hook_tramp;

int mj_rec_lvq_value(void)
{
    static const int q[] = { 0, 87, 79, 72, 61, 50, 38, 26, 17 };
    int i = mj_rec_lvq_index;
    if (i < 0 || i > 8) i = 0;
    return q[i];
}

void mj_rec_lvq_apply(void)
{
    int q = mj_rec_lvq_value();
    if (q < 2 || mj_rec_lvq_instr_patched)
        return;

    uint32_t old = MEM(MJ_LVQ_ADDR);
    if (old != MJ_LVQ_ORIG)
    {
        MJ_TRACE("lvq: unexpected instr at %x: %x (want %x), not patching",
                 MJ_LVQ_ADDR, old, MJ_LVQ_ORIG);
        mj_logf("lvq: unexpected instr at %x: %x (want %x), not patching",
                MJ_LVQ_ADDR, old, MJ_LVQ_ORIG);
        bmp_printf(FONT_MED, 0, 70, "MJ-rec: lvq instr mismatch");
        return;
    }

    uint32_t new_instr = MJ_LVQ_MOV_BASE | (uint32_t)(q & 0xFF);
    int err = patch_instruction(MJ_LVQ_ADDR, old, new_instr,
                                "mj-rec: LiveView JPEG qscale");
    MJ_TRACE("lvq: q=%d instr patch %x -> %x err=%d", q, old, new_instr, err);
    mj_logf("lvq: q=%d instr patch %x -> %x err=%d", q, old, new_instr, err);

    if (!err)
        mj_rec_lvq_instr_patched = 1;
    else
        bmp_printf(FONT_MED, 0, 70, "MJ-rec: lvq patch err %d", err);
}

void mj_rec_lvq_restore(void)
{
    if (!mj_rec_lvq_instr_patched)
        return;

    int err = unpatch_memory(MJ_LVQ_ADDR);
    mj_rec_lvq_instr_patched = 0;
    MJ_TRACE("lvq: restore err=%d", err);
    mj_logf("lvq: restore err=%d", err);
}

/* True when a BL at pc can reach dest.  The 32-bit PC wraps, so a positive
 * delta that crosses 0xFFFFFFFF is still in range (that is how the low heap
 * at 0x00xxxxxx is reachable from firmware at 0xFFxxxxxx). */
static int mj_bl_reachable(uint32_t pc, uint32_t dest)
{
    int32_t delta = (int32_t)(dest - pc - 8);
    return delta >= -0x2000000 && delta <= 0x1FFFFFC;
}

/* Returns a reachable BL target for dest, or 0 if there is none.
 *
 * With many modules loaded the TCC relocate block comes from shoot_malloc
 * (0x17xxxxxx), which is ~380 MB from the firmware: the BL offset wraps and
 * the camera jumps into the middle of ROM, once per LiveView frame.  That
 * drained ~700 KB of the malloc pool and ended in Err99.  In that case put
 * a two-instruction trampoline in the small Canon heap (0x00xxxxxx, which is
 * reachable) and let it jump to the real function with a full 32-bit load:
 *
 *      E51FF004   ldr pc, [pc, #-4]
 *      <mj_rec_hook_frame>
 */
static uint32_t mj_rec_hook_target(uint32_t dest)
{
    if (mj_bl_reachable(MJ_REC_HOOK_ADDR, dest))
        return dest;

    if (!mj_rec_hook_tramp)
    {
        uint32_t* t = (uint32_t*)malloc(8);
        if (t && mj_bl_reachable(MJ_REC_HOOK_ADDR, (uint32_t)t))
        {
            t[0] = 0xE51FF004u;     /* ldr pc, [pc, #-4] */
            t[1] = dest;
            clean_d_cache();
            mj_rec_hook_tramp = t;
        }
        else if (t)
        {
            free(t);
        }
    }

    return mj_rec_hook_tramp ? (uint32_t)mj_rec_hook_tramp : 0;
}

/* Only call after the ROM has been unpatched and no callback is running. */
static void mj_rec_hook_release_tramp(void)
{
    if (mj_rec_hook_tramp)
    {
        free(mj_rec_hook_tramp);
        mj_rec_hook_tramp = 0;
    }
}

/* ROM hook at 0xFFAD586C.  The original instruction is a call to
 * DryosDebugMsg() in the LiveView JPEG display path; the module replaces it
 * with this function, which runs in Canon's LV task when the JPEG is ready.
 * The signature matches the call site; the arguments are not used. */
static void mj_rec_hook_frame(int class, int level, char* fmt, ...)
{
    uint32_t old = cli();
    mj_rec_hook_busy++;
    if (!mj_rec_started || mj_rec_lowmem ||
        mj_rec_limit_hit || mj_rec_write_error)
    {
        mj_rec_hook_busy--;
        sei(old);
        return;
    }
    sei(old);

    uint32_t now = get_ms_clock_value();
    uint32_t interval = 1000 / mj_rec_active_fps;

    if (!mj_rec_next_capture_ms)
        mj_rec_next_capture_ms = now;

    int32_t delta = (int32_t)(now - mj_rec_next_capture_ms);
    if (delta < 0)
    {
        old = cli();
        mj_rec_hook_busy--;
        sei(old);
        return;
    }

    /* After a stall, resume at the current frame rate instead of bursting. */
    if (delta > (int32_t)interval)
        mj_rec_next_capture_ms = now;
    mj_rec_next_capture_ms += interval;

    uint32_t size = MEM(0x8304);
    char* src = (char*)MEM(0x8308);
    lvsize = size;

    mj_rec_append_frame(src, size, 1);

    old = cli();
    mj_rec_hook_busy--;
    sei(old);
}

/* Install the capture hook, or fall back to polling.  Returns 1 when the
 * hook is active.  Idempotent. */
int mj_rec_hook_install(void)
{
    if (!mj_rec_hook_enabled)
    {
        /* Polling fallback: never patch the ROM.  If a previous Start left
         * the hook installed, remove it first. */
        if (mj_rec_patched)
        {
            int uerr = mj_rec_hook_remove();
            MJ_TRACE("hook disabled: unpatch err=%d", uerr);
            mj_logf("hook disabled: unpatch err=%d", uerr);
        }

        MJ_TRACE("hook disabled, polling fallback");
        mj_logf("hook disabled, polling fallback");
        bmp_printf(FONT_MED, 0, 20, "MJ-rec: polling");
        mj_trace_snapshot_now();
        return 0;
    }

    if (mj_rec_patched)
        return 1;

    MJ_TRACE("hook patch begin free=%d/%d",
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_logf("hook patch begin free=%d/%d",
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_trace_snapshot_now();

    bmp_printf(FONT_MED, 0, 20, "MJ-rec: hook...");
    uint32_t addr = MJ_REC_HOOK_ADDR;
    uint32_t old = MEM(addr);
    uint32_t dest = (uint32_t)&mj_rec_hook_frame;
    uint32_t target = mj_rec_hook_target(dest);

    MJ_TRACE("hook dest=%x tramp=%x target=%x new=%x", dest,
             (unsigned)mj_rec_hook_tramp, target,
             target ? BL_INSTR(addr, target) : 0);
    mj_logf("hook dest=%x tramp=%x target=%x new=%x", dest,
            (unsigned)mj_rec_hook_tramp, target,
            target ? BL_INSTR(addr, target) : 0);

    if (!target)
    {
        /* No reachable BL target: never patch.  A wrapped offset jumps
         * into the middle of firmware ROM and crashes the camera. */
        MJ_TRACE("hook unreachable dest=%x, polling fallback", dest);
        mj_logf("hook unreachable dest=%x, polling fallback", dest);
        bmp_printf(FONT_MED, 0, 60, "MJ-rec: hook unreachable, polling");
        msleep(400);
        mj_rec_hook_release_tramp();
        return 0;
    }

    uint32_t new_instr = BL_INSTR(addr, target);
    MJ_TRACE("patch addr=%x old=%x new=%x", addr, old, new_instr);
    mj_logf("patch addr=%x old=%x new=%x", addr, old, new_instr);

    int err = patch_instruction(
        addr,
        old,
        new_instr,
        "mj-rec: LiveView JPEG frame hook"
    );
    MJ_TRACE("patch returned err=%d free=%d/%d", err,
             GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_logf("patch returned err=%d free=%d/%d", err,
            GetFreeMemForMalloc(), GetFreeMemForAllocateMemory());
    mj_trace_snapshot_now();

    if (err)
    {
        MJ_TRACE("patch FAILED err=%d, polling fallback", err);
        mj_logf("patch FAILED err=%d, polling fallback", err);
        bmp_printf(FONT_MED, 0, 60, "MJ-rec: hook failed (%d), polling", err);
        msleep(400);
        mj_rec_hook_release_tramp();
        return 0;
    }

    mj_rec_patched = 1;
    MJ_TRACE("patch ok");
    mj_mem_trace("after patch");
    return 1;
}

/* Unpatch the ROM and free the trampoline.  Returns the unpatch error. */
int mj_rec_hook_remove(void)
{
    if (!mj_rec_patched)
    {
        mj_rec_hook_release_tramp();
        return 0;
    }

    for (int i = 0; i < 500 && mj_rec_hook_busy; i++)
        msleep(1);

    int uerr = unpatch_memory(MJ_REC_HOOK_ADDR);
    mj_rec_patched = 0;
    mj_rec_hook_release_tramp();
    return uerr;
}

/* Polling fallback: read MEM(0x8304/0x8308) and use a CPU copy. */
void mj_rec_capture_frame(void)
{
    if (mj_rec_lowmem)
        return;

    uint32_t size = MEM(0x8304);
    char* src = (char*)MEM(0x8308);
    lvsize = size;
    mj_rec_append_frame(src, size, 0);
}
