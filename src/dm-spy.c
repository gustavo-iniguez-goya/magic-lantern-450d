/** 
 * Attempt to intercept all Canon debug messages by overriding DebugMsg call with cache hacks
 * 
 * Usage: in Makefile.user, define one of those:
 * - CONFIG_DEBUG_INTERCEPT=y                     : from ML menu: Debug -> DebugMsg Log
 * - CONFIG_DEBUG_INTERCEPT_STARTUP=y             : intercept startup messages and save a log file after boot is complete
 * - CONFIG_DEBUG_INTERCEPT_STARTUP_BLINK=y       : intercept startup messages and blink the log file via card LED after boot is complete
 * 
 * (note: CONFIG_DEBUG_INTERCEPT_STARTUP_BLINK will also enable CONFIG_DEBUG_INTERCEPT_STARTUP)
 * 
 * 
 **/

/** Some local options */
//~ #define PRINT_EACH_MESSAGE  /* also print each message as soon as it's received (on the screen or via card LED) */
//~ #define PRINT_STACK /* also print the stack contents for each message */

#include "dm-spy.h"
#include "dryos.h"
#include "bmp.h"
#include "beep.h"
#include "patch.h"
#include "blink.h"
#include "asm.h"
#include "qemu-util.h"
#include "fio-ml.h"
#include "menu.h"
#include "config.h"
#include "lens.h"
#include "propvalues.h"

#ifdef CONFIG_DEBUG_INTERCEPT_STARTUP /* for researching the startup process */
    /* we don't have malloc from the beginning
     * we can either use a small static buffer (portable)
     * or, if we need larger logs, we can hijack some unused memory block from RscMgr
     * (see sMemShowFix and http://www.magiclantern.fm/forum/index.php?topic=5071.msg166799#msg166799 )
     */
    #if defined(CONFIG_5D3)
        #define BUF_ADDR (0x4A000000 + 0x00CA8000)  /* between IVA_NVY and SS_DEVELOP1 */
        #define BUF_SIZE (0x4AE00000 - BUF_ADDR)    /* 1.3M unused block */
    #elif defined(CONFIG_70D)
        #define BUF_ADDR 0x55000000                 /* IVA_NVY, hopefully not used at startup */
        #define BUF_SIZE 0x00E00000                 /* 14M */
    #elif defined(CONFIG_60D)
        #define BUF_ADDR 0x5CC280E0                 /* FREE2, hopefully unused */
        #define BUF_SIZE 0x002C1F20                 /* 2.75M */
    #elif defined(CONFIG_550D)
        #define BUF_ADDR (0x4F116000 + 0x00410000)  /* between IMGVRAM3 and LV_WB */
        #define BUF_SIZE (0x4F626000 - BUF_ADDR)    /* 1M unused block */
    #elif defined(CONFIG_600D)
        #define BUF_ADDR 0x4F6BD940                 /* BANK8_FREE1, hopefully unused */
        #define BUF_SIZE 0x000E2740                 /* 0.88M */
    #elif defined(CONFIG_700D)
        #define BUF_ADDR 0x41D00000                 /* before EEKO */
        #define BUF_SIZE 0x00100000                 /* use 1M */
    #elif defined(CONFIG_100D)
        #define BUF_ADDR 0x47E00000                 /* maybe free, by CONFIG_MARK_UNUSED_MEMORY_AT_STARTUP */
        #define BUF_SIZE 0x00F00000                 /* 15M */
    #elif defined(CONFIG_7D)
        #define BUF_ADDR 0x5CC00000                 /* FREE2, hopefully unused, from 0x5CBD3980 size 0x00316680 */
        #define BUF_SIZE 0x00100000                 /* use 1M */
    #elif defined(CONFIG_450D)
        #define BUF_ADDR 0x0B000000                 /*  hopefully unused */
        #define BUF_SIZE 0x00200000                 /* use 2M */		
    #else
        #define BUF_SIZE (64*1024)
        #warning debug message buffer might be too small.
    #endif
#else
    /* we can use a larger buffer, because we have the memory backend up and running */
    #ifdef CONFIG_450D
        /* A 2 MB contiguous block is not available with a full module set on
         * this body.  64 KB matches the module loader's post-relocate probe;
         * the ring wraps sooner, but the intercept still works. */
        #define BUF_SIZE (64*1024)
    #else
        #define BUF_SIZE (2*1024*1024)
    #endif
#endif


extern void dm_spy_extra_install();
extern void dm_spy_extra_uninstall();

static char* buf = 0;
static volatile int len = 0;
static volatile int dm_spy_installed = 0;

/*
 * Tracing used by ML itself.  It stays silent unless the DebugMsg interceptor
 * is installed, so enabling tracing cannot flood Canon's own debug path on a
 * production build (which used to stall the GUI/menu task).
 */
/*
 * Dedicated ML trace ring buffer.
 *
 * Do not send ML_TRACE through Canon's DebugMsg path: on the 450D the
 * class-0 ENGIO/DispCon chatter fills dm.log within seconds, and the menu/
 * LiveView traces we need are lost before the reproduction is finished.
 * Keep the latest ML traces here and dump them with Debug -> Dump ML trace
 * (or when stopping DebugMsg Log).
 */
#if defined(CONFIG_450D)
/* The 450D malloc pool is small and already carries the loaded modules; a
 * 64 KB lazy allocation can fail when the heap is tight.  16 KB still holds
 * the recent lines needed for a crash report. */
#define ML_TRACE_BUF_SIZE (16*1024)
#else
#define ML_TRACE_BUF_SIZE (64*1024)
#endif
static char* ml_trace_buf = 0;
static volatile int ml_trace_len = 0;
static volatile int ml_trace_wraps = 0;
static volatile int ml_trace_dumping = 0;

int ml_trace_enabled(void)
{
    /* Disabled by default; enable Debug -> DebugMsg Log when tracing. */
    return dm_spy_installed;
}

void ml_trace_log(int level, const char* fmt, ...)
{
    if (!ml_trace_buf)
    {
        ml_trace_buf = malloc(ML_TRACE_BUF_SIZE);
        if (!ml_trace_buf) return;
        ml_trace_len = 0;
    }

    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    uint32_t old = cli();

    if (ml_trace_dumping)
    {
        sei(old);
        return;
    }

    int remaining = ML_TRACE_BUF_SIZE - 1 - ml_trace_len;
    if (remaining < 128)
    {
        /* Keep the newest traces; drop the oldest part of the log. */
        ml_trace_len = 0;
        ml_trace_wraps++;
        remaining = ML_TRACE_BUF_SIZE - 1;
    }

    int n = snprintf(ml_trace_buf + ml_trace_len, remaining,
                     "[%d] %s:%d %s\n",
                     get_ms_clock_value(), get_current_task_name(), level, msg);
    if (n > 0)
        ml_trace_len += MIN(n, remaining - 1);

    sei(old);
}

static void ml_trace_dump_task(void* unused)
{
    ml_trace_dump();
}

void ml_trace_dump_async()
{
    task_create("ml_trace_dump", 0x1b, 0x2000, ml_trace_dump_task, 0);
}

void ml_trace_dump()
{
    uint32_t old = cli();
    int len = ml_trace_len;
    if (!ml_trace_buf || len <= 0)
    {
        sei(old);
        NotifyBox(2000, "ML trace is empty.");
        return;
    }

    ml_trace_dumping = 1;
    ml_trace_buf[len] = 0;
    sei(old);

    int err = dump_buf_dma(ml_trace_buf, len, "ML/LOGS/ml_trace.log");
    NotifyBox(2000, "ml_trace.log: %d bytes%s", len, err ? " (write failed)" : "");

    old = cli();
    ml_trace_len = 0;
    ml_trace_dumping = 0;
    sei(old);
}

/* Synchronous, quiet version used from menu_close() as a safety net. */
void ml_trace_dump_silent()
{
    uint32_t old = cli();
    int len = ml_trace_len;
    if (!ml_trace_buf || len <= 0)
    {
        sei(old);
        return;
    }

    ml_trace_dumping = 1;
    ml_trace_buf[len] = 0;
    sei(old);

    dump_buf_dma(ml_trace_buf, len, "ML/LOGS/ml_trace.log");

    old = cli();
    ml_trace_len = 0;
    ml_trace_dumping = 0;
    sei(old);
}

/*
 * Crash-safe snapshot: write the current trace to a live file without
 * stopping tracing or resetting the buffer.  A low-priority task calls this
 * every few seconds so the last traces survive an Err99/reboot.
 */
void ml_trace_snapshot()
{
    /*
     * Do not touch the card while config_save() is rewriting the settings:
     * the snapshot deletes+creates ml_trace_live.log and would add FAT
     * metadata churn to the already expensive save.
     */
    if (config_save_in_progress) return;

    uint32_t old = cli();
    int len = ml_trace_len;
    if (!ml_trace_buf || len <= 0 || ml_trace_dumping)
    {
        sei(old);
        return;
    }

    ml_trace_dumping = 1;
    ml_trace_buf[len] = 0;
    sei(old);

    dump_buf_dma_quiet(ml_trace_buf, len, "ML/LOGS/ml_trace_live.log");

    old = cli();
    ml_trace_dumping = 0;
    sei(old);
}

static void ml_trace_snapshot_task(void* unused)
{
    msleep(5000);
    while (1)
    {
        if (ml_trace_enabled() && ml_trace_len > 0 &&
            !gui_menu_shown() && !RECORDING &&
            job_state_ready_to_take_pic())
        {
            ml_trace_snapshot();
        }
        msleep(5000);
    }
}

static void ml_trace_snapshot_init(void)
{
    task_create("ml_trace_snap", 0x1e, 0x2000, ml_trace_snapshot_task, 0);
}

INIT_FUNC(__FILE__, ml_trace_snapshot_init);

extern void beep();

static void my_DebugMsg(int class, int level, char* fmt, ...)
{
    if (!buf) return;

    /*
     * 450D: class 0 is dominated by ENGIO/DispCon chatter.  It fills the
     * whole dm.log buffer in seconds and pushes the ML traces out before the
     * LiveView/menu reproduction is complete.  Keep class 0 out of the log;
     * ML_TRACE uses DM_MAGIC (0x32).
     */
    if (class == 0) return;
        
    if (class == 21) // engio, lots of messages
        return;
    
    #ifdef CONFIG_7D
    if (class == 0x3E) // IPC, causes ERR70
        return;
    #endif

    /*
     * The log buffer is a fixed block (4 MB in normal use).  Once it fills up,
     * the old code passed (BUF_SIZE - len) to snprintf/vsnprintf; that value
     * goes negative and turns into a huge size_t, so Canon's sprintf happily
     * wrote past the end of the buffer and corrupted the heap.  Stop logging
     * before that can happen.
     */
    int remaining = BUF_SIZE - 1 - len;
    if (remaining < 128) return;
    
    va_list            ap;

    uint32_t old = cli();
    
    char* msg = buf+len;
    
    #ifdef PRINT_STACK
    int len0 = len;
    uintptr_t sp = read_sp();
    #endif
    
    uintptr_t lr = read_lr();
    
    //~ char* classname = dm_names[class]; /* not working, some names are gibberish; todo: check for printable characters? */
    
    char* task_name = get_current_task_name();
    
    /* Canon's vsnprintf doesn't know %20s */
    char task_name_padded[11] = "           ";
    int spaces = 10 - strlen(task_name);
    if (spaces < 0) spaces = 0;
    snprintf(task_name_padded + spaces, 11 - spaces, "%s", task_name);

    int n = snprintf( buf+len, MIN(50, remaining), "%s:%08x:%02x:%02x: ", task_name_padded, lr-4, class, level );
    if (n > 0) len += MIN(n, remaining - 1);

    remaining = BUF_SIZE - 1 - len;
    if (remaining >= 64)
    {
        va_start( ap, fmt );
        n = vsnprintf( buf+len, remaining, fmt, ap );
        va_end( ap );
        if (n > 0) len += MIN(n, remaining - 1);
    }
    
    #ifdef PRINT_STACK
    remaining = BUF_SIZE - 1 - len;
    if (remaining > 320)
    {
        int spaces = COERCE(120 - (len - len0), 0, remaining - 1);
        memset(buf+len, ' ', spaces);
        len += spaces;
        
        remaining = BUF_SIZE - 1 - len;
        n = snprintf( buf+len, remaining, "stack: " );
        if (n > 0) len += MIN(n, remaining - 1);
        for (int i = 0; i < 200; i++)
        {
            uint32_t addr = MEM(sp+i*4) - 4;

            /* does it look like a pointer to some ARM instruction? */
            if (is_sane_ptr(addr) && (MEM(addr) & 0xF0000000) == 0xE0000000)
            {
                remaining = BUF_SIZE - 1 - len;
                if (remaining < 16) break;
                n = snprintf( buf+len, remaining, "%x ", addr);
                if (n > 0) len += MIN(n, remaining - 1);
            }
        }
    }
    #endif

    remaining = BUF_SIZE - 1 - len;
    if (remaining >= 2)
    {
        n = snprintf( buf+len, remaining, "\n" );
        if (n > 0) len += MIN(n, remaining - 1);
    }
    
    #ifdef PRINT_EACH_MESSAGE
        #ifdef CONFIG_DEBUG_INTERCEPT_STARTUP_BLINK
            blink_str(msg);
        #else
            extern int ml_started;
            if (ml_started)
            {
                static int y = 0;
                bmp_printf(FONT_SMALL, 0, y, "%s\n                                                               ", msg);
                y += font_small.height;
                if (y > 450) y = 0;
            }
        #endif
    #endif

    #ifdef CONFIG_QEMU
    /* in QEMU, just print things at the console, without logging,
     * so we aren't limited by buffer size */
    qprint(msg);
    len = 0;
    #endif

    sei(old);
}

#ifdef CONFIG_DEBUG_INTERCEPT_STARTUP /* for researching the startup process */

#ifdef BUF_ADDR
/* logging buffer has some fixed address (model-dependent) */
static char * staticbuf = (char *) CACHEABLE(BUF_ADDR);
#else
/* fallback: allocate logging buffer in ML binary (autoexec.bin) */
/* if we run out of memory, compiling ML without features (empty features.h) helps */
static char staticbuf[BUF_SIZE];
#endif

// call this from boot-hack.c
void debug_intercept()
{
    uint32_t DebugMsg_addr = (uint32_t)&DryosDebugMsg;
    
    if (!buf) // first call, intercept debug messages
    {
        #if defined(PRINT_EACH_MESSAGE) && defined(CONFIG_DEBUG_INTERCEPT_STARTUP_BLINK)
        blink_init();
        #endif
        
        buf = staticbuf;
        dm_spy_extra_install();
        patch_instruction(
            DebugMsg_addr,                              /* hook on the first instruction in DebugMsg */
            MEM(DebugMsg_addr),                         /* do not do any checks; on 5D2 it would be e92d000f, not sure if portable */
            B_INSTR(DebugMsg_addr, my_DebugMsg),        /* replace all calls to DebugMsg with our own function (no need to call the original) */
            "dm-spy: log all DebugMsg calls"
        );
        dm_spy_installed = 1;
    }
    else // subsequent call, uninstall the hook and save log to file
    {
        dm_spy_installed = 0;
        dm_spy_extra_uninstall();
        buf = 0;
        unpatch_memory(DebugMsg_addr);
        staticbuf[len] = 0;
        
        #ifdef CONFIG_DEBUG_INTERCEPT_STARTUP_BLINK
            blink_init();
            blink_str(staticbuf);
        #else
            dump_seg(staticbuf, len, "dm.log");
            NotifyBox(2000, "DebugMsg log: saved %d bytes.", len);
        #endif
        len = 0;
    }
}

#else /* for regular use */

// call this from "don't click me"
void debug_intercept()
{
    uint32_t DebugMsg_addr = (uint32_t)&DryosDebugMsg;
    
    if (!buf) // first call, intercept debug messages
    {
        buf = malloc(BUF_SIZE);                         /* allocate memory for our logs (it's huge) */
        if (!buf)
        {
            NotifyBox(3000, "Not enough memory for dm.log (%d KB)", BUF_SIZE / 1024);
            return;
        }
        
        dm_spy_extra_install();
        
        int err = patch_instruction(
            DebugMsg_addr,                              /* hook on the first instruction in DebugMsg */
            MEM(DebugMsg_addr),                         /* do not do any checks; on 5D2 it would be e92d000f, not sure if portable */
            B_INSTR(DebugMsg_addr, my_DebugMsg),        /* replace all calls to DebugMsg with our own function (no need to call the original) */
            "dm-spy: log all DebugMsg calls"
        );
        
        if (err)
        {
            NotifyBox(2000, "Could not hack DebugMsg (%x)", err);
            free(buf);
            buf = 0;
        }
        else
        {
            dm_spy_installed = 1;
            NotifyBox(2000, "dm-spy: logging to ML/LOGS/dm.log");
        }
        // else
        // {
            // NotifyBox(2000, "Now logging... ALL DebugMsg's :)");
        // }
    }
    else // subsequent call, uninstall the hook and save log to file
    {
        dm_spy_installed = 0;
        dm_spy_extra_uninstall();
        unpatch_memory(DebugMsg_addr);
        buf[len] = 0;
        clean_d_cache();
        dump_buf_dma(buf, len, "ML/LOGS/dm.log");
        NotifyBox(2000, "dm.log: %d bytes", len);
        len = 0;
        fio_free(buf);
        buf = 0;

        /* Also save the focused ML-only trace. */
        ml_trace_dump();
    }
    
    beep();
}

#endif
