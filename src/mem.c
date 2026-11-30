/**
 * Memory management routines that can wrap all malloc-like memory backends in a transparent way.
 * 
 * Instead of a few small allocation functions, from user code you will only see a huge memory pool, ready to use.
 * 
 * Temporary hack: in order to work with existing code, 
 * it intercepts calls to malloc/free, AllocateMemory, alloc_dma_memory, shoot_malloc and SmallAlloc.
 * 
 * Implementation based on memcheck by g3gg0.
 */
#define NO_MALLOC_REDIRECT

#undef MEM_DEBUG        /* define this one to print a log about who is allocating what */

#include "compiler.h"
#include "tasks.h"
#include "limits.h"
#include "bmp.h"
#include "beep.h"
#include "menu.h"
#include "edmac.h"
#include "util.h"
#include "shoot.h"
#include "boot-log.h"
#include "config.h"

/* Linker-provided ML image bounds, used only to label report addresses.
 * Also used by src/boot-hack.c and src/installer.c, so present on any port. */
extern uint32_t _text_start[], _bss_end[];

#ifdef MEM_DEBUG
#define dbg_printf(fmt,...) { printf(fmt, ## __VA_ARGS__); }
#else
#define dbg_printf(fmt,...) {}
#endif

#define MEMCHECK_CHECK          /* disable if running in qemu with -d memcheck */
/* Reserved head/tail zone per block.  Upstream uses 32.  With 16 the first
 * 16 bytes of user data share the header's 32-byte cache line; on this
 * VxWorks port an uncacheable payload write could leave the line with a
 * stale id while the magic stayed valid ("ID Error ... alias=both", refused
 * free, leak).  32 keeps the header fields in their own line on every
 * allocation, including large pano2/yuv12 buffers. */
#define MEM_SEC_ZONE 32
#ifdef FEATURE_MEMCHECK_SWEEP
#define MEMCHECK_ENTRIES 512    /* diagnostics build: keep more block origins */
#else
#define MEMCHECK_ENTRIES 256
#endif
#define HISTORY_ENTRIES 1024

#define JUST_FREED 0xF12EEEED   /* FREEED */
#define UNTRACKED 0xFFFFFFFF

/* Stored in the last word of the reserved head zone.  If it does not match,
 * allocator/flags/length cannot be trusted: the block was overwritten by a
 * buffer underflow, by Canon reclaiming the memory, or the pointer is not a
 * memcheck block at all.  Never call a free function through a bad header. */
#define MEMCHECK_MAGIC 0x4D4C4D43u  /* "MLMC" */

/* used for faking the cacheable flag (internally we must use the same flag as returned by allocator) */
#define UNCACHEABLE_FLAG 0x8000

typedef void* (*mem_init_func)();
typedef void* (*mem_alloc_func)(size_t size);
typedef void (*mem_free_func)(void* ptr);
typedef int (*mem_get_free_space_func)();
typedef int (*mem_get_max_region_func)();

/* use underscore for allocator functions to prevent other code from calling them directly */
extern void* _malloc(size_t size);
extern void  _free(void* ptr);
extern void* _AllocateMemory(size_t size);
extern void  _FreeMemory(void* ptr);
extern void* _alloc_dma_memory(size_t size);
extern void  _free_dma_memory(void* ptr);
extern int   _shoot_get_free_space();
extern struct memSuite *_shoot_malloc_suite(size_t size);
extern void  _shoot_free_suite(struct memSuite * hSuite);
extern struct memSuite * _shoot_malloc_suite_contig(size_t size);
extern void* _shoot_malloc( size_t len );
extern void  _shoot_free( void * buf );

/* wrappers for the selftest module, not to be used in other code */
#ifndef CONFIG_INSTALLER
void* __priv_malloc(size_t size)           { return _malloc(size);           }
void  __priv_free(void* ptr)               { _free(ptr);                     }
void* __priv_AllocateMemory(size_t size)   { return _AllocateMemory(size);   }
void  __priv_FreeMemory(void* ptr)         { _FreeMemory(ptr);               }
void* __priv_alloc_dma_memory(size_t size) { return _alloc_dma_memory(size); }
void  __priv_free_dma_memory(void* ptr)    { _free_dma_memory(ptr);          }
void* __priv_shoot_malloc(size_t size)     { return _shoot_malloc(size);     }
void  __priv_shoot_free(void* ptr)         { _shoot_free(ptr);               }
#endif

static struct semaphore * mem_sem = 0;

struct mem_allocator
{
    char name[16];                          /* malloc, AllocateMemory, shoot_malloc, task_mem... */
    mem_init_func init;                     /* can be null; called at startup, before all other INIT_FUNCs */
    mem_alloc_func malloc;
    mem_free_func free;
    mem_alloc_func malloc_dma;              /* optional, if you can allocate uncacheable (DMA) memory from here */
    mem_free_func free_dma;
    mem_get_free_space_func get_free_space; /* can be null; if unknown, it's assumed to be large enough (30 MB) */
    mem_get_max_region_func get_max_region; /* can be null; if unknown, it's assumed to be free space / 4 */
    
    int is_preferred_for_temporary_space;   /* prefer using this for memory that will be freed shortly after used */
    
    int preferred_min_alloc_size;           /* if size is outside this range, it will try from other allocators */
    int preferred_max_alloc_size;           /* (but if it can't find any, it may still use this buffer) */
    int preferred_free_space;               /* if free space would drop under this, will try from other allocators first */
    int minimum_free_space;                 /* small blocks ( < minimum_free_space / 64) are allowed to break this limit (until minimum_free_space / 4) */
    int minimum_alloc_size;                 /* will never allocate a buffer smaller than this */
    int depends_on_malloc;                  /* will not allocate if malloc buffer is critically low */
    int try_next_allocator;                 /* if this allocator fails, try the next one */
    
    /* private stuff */
    int mem_used;
    int num_blocks;
};

/* Canon stubs */
extern int GetMemoryInformation(int* total, int* free);
extern int GetSizeOfMaxRegion(int* max_region);

#ifdef CONFIG_VXWORKS
/* VxWorks TCB query also used by src/tasks.c.  For task_id 0 it returns the
 * current task.  info[10] = stack size, info[12] = used, info[13] = free
 * (the 0xEE stack-fill high-water mark).  Returns 0 on success. */
extern int get_task_info(int task_id, int *info);
#endif

int GetFreeMemForAllocateMemory()
{
    int a,b;
    GetMemoryInformation(&a,&b);
    return b;
}

static int GetMaxRegionForAllocateMemory()
{
    int a;
    int err = GetSizeOfMaxRegion(&a);
    if (err) return 0;
    return a;
}

int GetFreeMemForMalloc()
{
    return MALLOC_FREE_MEMORY;
}

static struct mem_allocator allocators[] = {
    {
        .name = "malloc",
        .malloc = _malloc,
        .free = _free,
        .get_free_space = GetFreeMemForMalloc,
        .preferred_min_alloc_size = 0,
        .preferred_max_alloc_size = 512 * 1024,
        .preferred_free_space = 384 * 1024,
        .minimum_free_space = 256 * 1024,
    },

    {
        .name = "AllocateMemory",
        .malloc = _AllocateMemory,
        .free = _FreeMemory,
        .malloc_dma = _alloc_dma_memory,
        .free_dma = _free_dma_memory,
        .get_free_space = GetFreeMemForAllocateMemory,
        .get_max_region = GetMaxRegionForAllocateMemory,
        .preferred_min_alloc_size = 0,
        .preferred_max_alloc_size = 512 * 1024,
        .preferred_free_space = 1024 * 1024 * 3/2,  /* at 1MB free, "dispcheck" may stop working */
        #ifdef CONFIG_1100D
        .minimum_free_space = 384 * 1024,
        #else
        .minimum_free_space = 512 * 1024,           /* Canon code also allocates from here, so keep it free */
        #endif
    },
#ifndef CONFIG_INSTALLER    /* installer only needs the basic allocators */


#if 0 /* not implemented yet */
    {
        .name = "RscMgr",
        .malloc = _rscmgr_malloc,
        .free = _rscmgr_free,
        .get_free_space = rscmgr_get_free_space,
        .preferred_min_alloc_size = 16 * 1024,
        .preferred_max_alloc_size = 2 * 1024 * 1024,
    },
#endif

#if 0 /* not implemented yet */
    {
        .name = "task_mem",
        .malloc = _task_malloc,
        .free = _task_free,
        .get_free_space = task_get_free_space,
        .preferred_min_alloc_size = 64 * 1024,
        .preferred_max_alloc_size = 512 * 1024,
    },
#endif

#if !defined(CONFIG_QEMU)
    /* must be completely free when navigating Canon menus, so only use it as a last resort */
    {
        .name = "shoot_malloc",
        .malloc = _shoot_malloc,
        .free = _shoot_free,
        .malloc_dma = _shoot_malloc,       /* can be used for both cacheable and uncacheable memory */
        .free_dma = _shoot_free,
        .get_free_space = _shoot_get_free_space,
        .get_max_region = _shoot_get_free_space,    /* we usually have a bunch of large contiguous chunks */
        
        .is_preferred_for_temporary_space = 1,  /* if we know we'll free this memory quickly, prefer this one */

        /* AllocateContinuousMemoryResource also calls malloc for each request, and may run out of space (5D3) */
        .depends_on_malloc = 1,

        /* on this allocator, it's easier/faster to try to allocate some particular size,
         * than querying the available size (we don't know how) */
        .try_next_allocator = 1,

        /* no free space check yet; just assume it's BIG */
        .preferred_min_alloc_size = 512 * 1024,
        .preferred_max_alloc_size = 20 * 1024 * 1024,
        .minimum_alloc_size = 64 * 1024,
        .minimum_free_space = 256 * 1024,
    },
#endif

#ifndef CONFIG_VXWORKS 
    /* large buffers (30-40 MB), but you can't even take a picture with one of those allocated */
    {
        .name = "srm_malloc",
        .malloc = _srm_malloc,
        .free = _srm_free,
        .malloc_dma = _srm_malloc,       /* can be used for both cacheable and uncacheable memory */
        .free_dma = _srm_free,
        .get_free_space = _srm_get_free_space,
        .get_max_region = _srm_get_max_region,

        .is_preferred_for_temporary_space = 2,  /* prefer not to use it, use shoot_malloc if you can */

        /* only use it for huge buffers */
        .minimum_alloc_size = 20 * 1024 * 1024,
    },
#endif
#endif  /* CONFIG_INSTALLER */
};

/* total memory allocated (for printing it) */
static volatile int alloc_total = 0;

/* total memory allocated, including memcheck overhead */
static volatile int alloc_total_with_memcheck = 0;

/* peak memory allocated (max value since power on), including memcheck overhead */
static volatile int alloc_total_peak_with_memcheck = 0;

/* to show a graph with memory usage */
static uint16_t history[HISTORY_ENTRIES] = {0};
static int history_index = 0;

struct memcheck_hdr
{
    uint16_t allocator;     /* this is overwritten after calling free */
    uint16_t flags;
    unsigned int length;    /* maybe this too, depending on allocator */
    unsigned int id;        /* on double free attempts, we will read this one after free */
    unsigned int magic;     /* MEMCHECK_MAGIC; occupies bytes 12..15 of the head zone */
};

/* The header must fit entirely in the reserved head zone. */
typedef char memcheck_hdr_fits[(MEM_SEC_ZONE >= sizeof(struct memcheck_hdr)) ? 1 : -1];

struct memcheck_entry
{
    unsigned int ptr;
    char * file;
    uint16_t failed;
    uint16_t line;
    char * task_name;
};

static struct memcheck_entry memcheck_entries[MEMCHECK_ENTRIES];
static unsigned int memcheck_bufpos = 0;

/* Allocation sites lost because the tracking table was full, and entries
 * reclaimed from earlier failures.  Visible in Debug -> Free Memory. */
static int memcheck_untracked_blocks = 0;
static int memcheck_reclaimed_entries = 0;
static int memcheck_refused_frees = 0;
static unsigned int memcheck_refused_bytes = 0;

static volatile int last_error = 0;
static int last_error_reported = 0;
/* Set while the low-priority sweep holds mem_sem: the strip and the boot log
 * take bmp_lock / use FIO-adjacent paths, and a task holding bmp_lock may be
 * waiting for mem_sem.  The sweep reports after releasing mem_sem. */
static volatile int memcheck_defer_report = 0;
static char last_error_msg_short[20] = "";
static char last_error_msg[320] = "";

/* Periodic guard sweep, so the first corruption is timestamped even if the
 * user never opens Debug -> Free Memory.  Hidden flag: mem.sweep=<ms>,
 * 0 disables it.  Port-gated: it costs a task and a 1 Hz mem_sem hold, which
 * only the diagnostic build should pay. */
#ifdef FEATURE_MEMCHECK_SWEEP
static CONFIG_INT("mem.sweep", mem_sweep_ms, 1000);
#endif

/* Surface memory failures on the 450D status strip.  Corruption reports have
 * priority over ordinary allocation failures, and repeated identical
 * allocation failures do not spam the strip. */
#if defined(CONFIG_450D)
static int mem_statusbar_corruption = 0;
static int mem_statusbar_suspended = 0;
static char mem_statusbar_last[24] = "";

/* Boot-time probes (module relocate sizing) must not raise the persistent
 * status error: they only predict a later allocation, and the failure is
 * already in BOOT.LOG and Debug -> Free Memory.  Keep this window tiny and
 * always resume it. */
void mem_statusbar_warn_suspend(int suspend)
{
    mem_statusbar_suspended = suspend;
}

static void mem_statusbar_warn(const char* short_msg, int corruption)
{
    if (mem_statusbar_suspended)
        return;

    if (!short_msg || !short_msg[0])
        return;

    if (!corruption && mem_statusbar_corruption)
        return;

    if (corruption)
        mem_statusbar_corruption = 1;

    if (strcmp(mem_statusbar_last, short_msg) == 0)
        return;

    snprintf(mem_statusbar_last, sizeof(mem_statusbar_last), "%s", short_msg);

    char warn[64];
    snprintf(warn, sizeof(warn), "WARNING: %s", short_msg);
    statusbar_error_msg(warn);
}
#else
void mem_statusbar_warn_suspend(int suspend)
{
    (void)suspend;
}

static void mem_statusbar_warn(const char* short_msg, int corruption)
{
    (void)short_msg;
    (void)corruption;
}
#endif

static char* file_name_without_path(const char* file)
{
    /* only show the file name, not full path */
    char* fn = (char*)file + strlen(file) - 1;
    while (fn > file && *(fn-1) != '/') fn--;
    return fn;
}

/* Which task holds mem_sem and what it is doing.  A task stuck inside a Canon
 * allocator or resource call *while holding mem_sem* blocks every other ML
 * allocation forever, and the boot trace simply stops at whatever that task was
 * doing.  The watchdog below writes the owner and the operation from another
 * task (FIO does not need mem_sem), which is the only way to see the deadlock
 * on the card.  See PITFALLS 15.8a / 15.10.
 *
 * Recorded *after* take_semaphore() returns, so the fields always name the
 * holder, never a waiter: with several tasks queued on mem_sem, the waiter that
 * wrote the fields last would otherwise mask the task that is actually stuck. */
static volatile const char* mem_owner_task = 0;
static volatile unsigned int mem_owner_since = 0;
static volatile int mem_owner_reported = 0;
static char mem_owner_what[72] = "";

static void mem_owner_what_set(const char* what, int size, const char* file, unsigned int line)
{
    if (!what)
        what = "?";

    if (file)
        snprintf(mem_owner_what, sizeof(mem_owner_what), "%s %dB %s:%d",
                 what, size, file_name_without_path(file), (int)line);
    else
        snprintf(mem_owner_what, sizeof(mem_owner_what), "%s %dB", what, size);
}

static void mem_owner_begin(const char* what, int size, const char* file, unsigned int line)
{
    const char* task = get_current_task_name();

    mem_owner_what_set(what, size, file, line);
    mem_owner_reported = 0;
    mem_owner_since = get_ms_clock_value();
    mem_owner_task = task ? task : "?";
}

static void mem_owner_end(void)
{
    mem_owner_task = 0;
    mem_owner_since = 0;
}

/* warning: can't call this twice in the same printf */
const char * format_memory_size(uint64_t size)
{
    static char str[16];
    
    const uint32_t kB = 1024;
    const uint32_t MB = 1024*1024;
    const uint64_t GB = 1024*1024*1024;
    
    if (size >= 10*GB)
    {
        int size_gb = (size + GB/2) / GB;
        snprintf( str, sizeof(str), "%dGB", size_gb);
    }
    else if ( size >= GB)
    {
        int size_gb10 = (size * 10 + GB/2) / GB;
        snprintf( str, sizeof(str), "%d.%dGB", size_gb10/10, size_gb10%10);
    }
    else if ( size >= 10*MB )
    {
        int size_mb = ((int) size + MB/2) / MB;
        snprintf( str, sizeof(str), "%dMB", size_mb);
    }
    else if ( size >= MB )
    {
        int size_mb10 = ((int) size * 10 + MB/2) / MB;
        snprintf( str, sizeof(str), "%d.%dMB", size_mb10/10, size_mb10%10);
    }
    else if ( size >= 10*kB )
    {
        int size_kb = ((int) size + kB/2) / kB;
        snprintf( str, sizeof(str), "%dkB", size_kb);
    }
    else if ( size >= kB )
    {
        int size_kb10 = ((int) size * 10 + kB/2) / kB;
        snprintf( str, sizeof(str), "%d.%dkB", size_kb10/10, size_kb10%10);
    }
    else if (size > 0)
    {
        snprintf( str, sizeof(str), "%d B", (int) size);
    }
    else
    {
        snprintf( str, sizeof(str), "0");
    }

    return str;
}

static const char * format_memory_size_and_flags( unsigned size, unsigned flags)
{
    static char str[32];
    snprintf(str, sizeof(str), format_memory_size(size));
    if (flags & MEM_TEMPORARY) STR_APPEND(str, "|TMP");
    if (flags & MEM_DMA) STR_APPEND(str, "|DMA");
    return str;
}

/* Report label for a block address.  The address may be either cache alias, so
 * normalise with CACHEABLE() first; ML's own image is identified from the
 * linker symbols, not from hardcoded addresses.  The extra 450D bands are
 * empirical (both aliases resolve to the cacheable address above) and only
 * refine the label - an unknown region is reported as "ram". */
static const char* mem_region_name(unsigned int ptr)
{
    unsigned int p = (unsigned int)CACHEABLE((void*)ptr);

    if (p >= (unsigned int)_text_start && p < (unsigned int)_bss_end)
        return "mlram";

#ifdef CONFIG_450D
    if (p < 0x00980000) return "low";
    if (p >= 0x07000000 && p < 0x08000000) return "shoot";
    if (p >= 0x05000000 && p < 0x06000000) return "srm";
#endif

    return "ram";
}

static const char* mem_allocator_name(unsigned int allocator)
{
    if (allocator < COUNT(allocators))
        return allocators[allocator].name;
    return "unk";
}

/* True when both addresses refer to the same physical block, whichever alias
 * the allocator returned and whichever alias the caller holds. */
static int mem_same_block(unsigned int a, unsigned int b)
{
    return (unsigned int)CACHEABLE((void*)a) == (unsigned int)CACHEABLE((void*)b);
}

/* True when this header view names the live entry for `base`: valid magic, a
 * tracked id, and that entry still points at this block. */
static int memcheck_hdr_names_block(struct memcheck_hdr * hdr, unsigned int base)
{
    if (hdr->magic != MEMCHECK_MAGIC)
        return 0;
    if (hdr->id >= MEMCHECK_ENTRIES)
        return 0;

    unsigned int ptr = memcheck_entries[hdr->id].ptr;
    return ptr && ptr != (unsigned int)PTR_INVALID && mem_same_block(ptr, base);
}

/* Return the header view that belongs to this live block.
 *
 * The header is written through whichever alias the allocator returned
 * (cacheable for AllocateMemory/shoot_malloc), while the caller of a MEM_DMA
 * block holds the other alias.  After the allocator reuses an address, the
 * other view can still contain the *previous* block's header: same magic, old
 * id, and for a same-size block even the same length.  Trust only the view
 * that names a tracked entry for this pointer; if neither does, prefer the
 * cacheable view (where the header is normally written).  This is used for the
 * header fields only - the guard checks below still look at the DRAM view, so
 * a real DMA overrun is still caught. */
static struct memcheck_hdr * memcheck_live_hdr(unsigned int base)
{
    struct memcheck_hdr * hdr_u = (struct memcheck_hdr *)base;
    unsigned int base_c = (unsigned int)CACHEABLE((void*)base);

    if (base_c == base)
        return hdr_u;

    struct memcheck_hdr * hdr_c = (struct memcheck_hdr *)base_c;

    if (memcheck_hdr_names_block(hdr_c, base))
        return hdr_c;
    if (memcheck_hdr_names_block(hdr_u, base))
        return hdr_u;
    if (hdr_c->magic == MEMCHECK_MAGIC)
        return hdr_c;
    return hdr_u;
}

/* Write [base, base+len) back to DRAM and drop its cache line(s).
 *
 * memcheck's header and guard bytes are CPU data, but the blocks are DMA
 * buffers whose payload goes through the other alias.  Writing the header
 * through the cacheable alias and then flushing the line keeps DRAM and both
 * views coherent; otherwise a dirty line written by a previous free (with the
 * old JUST_FREED id) can be evicted over the next allocation's header.  Drop
 * the line rather than only cleaning it: a cached-clean guard would later let
 * the tail check treat a real DMA overrun as an artifact. */
static void memcheck_flush_region(unsigned int base, unsigned int len)
{
    if (!len)
        return;

    unsigned int first = (unsigned int)CACHEABLE((void*)base) & ~31u;
    unsigned int last = (unsigned int)CACHEABLE((void*)(base + len - 1)) & ~31u;

    for (;;)
    {
        clean_invalidate_d_cache_line((void*)first);
        if (first >= last)
            break;
        first += 32;
    }

    drain_write_buffer();
}

/* Head zone: reserved bytes still 0xA5, magic intact.  Returns 2 on damage. */
static unsigned int memcheck_head_bad(unsigned char* base, unsigned int* where)
{
    unsigned int bad = 0;

    for (int pos = sizeof(struct memcheck_hdr); pos < MEM_SEC_ZONE; pos++)
    {
        if (base[pos] != 0xA5)
        {
            bad = 2;
            *where = (unsigned int)pos;
        }
    }

    if (((struct memcheck_hdr *)base)->magic != MEMCHECK_MAGIC)
    {
        bad = 2;
        *where = MEM_SEC_ZONE;
    }

    return bad;
}

/* Tail zone: reserved bytes still 0xA5.  Returns 4 on damage, and the number
 * of bytes past the end of the data that were touched. */
static unsigned int memcheck_tail_bad(unsigned char* base, unsigned int len, unsigned int* over)
{
    unsigned int bad = 0;

    /* 24 MB is above the largest allocation this port makes; a larger value
     * is a garbage length and walking it could read far outside the block. */
    if (len >= (24u * 1024 * 1024))
        return 0;

    for (int pos = 0; pos < MEM_SEC_ZONE; pos++)
    {
        int pos2 = MEM_SEC_ZONE + (int)len + pos;
        if (base[pos2] != 0xA5)
        {
            bad = 4;
            *over = (unsigned int)(pos + 1);
        }
    }

    return bad;
}

/* second arg is optional, 0xFFFFFFFF if not available */
static unsigned int memcheck_check(unsigned int ptr, unsigned int entry,
                                   const char* free_file, unsigned int free_line)
{
#ifndef MEMCHECK_CHECK
    return 0;
#endif

    unsigned int failed = 0;
    unsigned int failed_head = 0;
    unsigned int failed_over = 0;

    /* Never dereference something that cannot be an ML pointer.  A bad free or
     * a stale entry used to make memcheck read arbitrary addresses.  Check the
     * cacheable address: on DryOS ports the caller's pointer for a DMA block is
     * the |0x40000000 alias, which a raw range test would reject. */
    if (!IS_ML_PTR(CACHEABLE((void*)ptr)))
    {
        if (!last_error)
        {
            last_error = 32;
            snprintf(last_error_msg_short, sizeof(last_error_msg_short), "bad ptr");
            snprintf(last_error_msg, sizeof(last_error_msg),
                "bad pointer %x, not an ML address, free %s:%d task %s",
                ptr, free_file ? free_file : "?", (int)free_line,
                get_current_task_name() ? get_current_task_name() : "?");
            if (!memcheck_defer_report)
            {
                last_error_reported = 1;
                mem_statusbar_warn(last_error_msg_short, 1);
                boot_log_mem_error(last_error_msg);
            }
        }
        return 32;
    }

    /* The header is written through whichever alias the allocator returned
     * (cacheable for AllocateMemory/shoot_malloc), but the caller holds the
     * uncacheable alias for MEM_DMA blocks, and __mem_free() derives the base
     * from that pointer.  With a write-back D-cache the two views can differ:
     * the cached one has our header, the uncached one still has the previous
     * contents of that DRAM.  Check both and say which one was used, instead
     * of reporting stale DRAM as corruption. */
    unsigned int ptr_c = (unsigned int)CACHEABLE((void*)ptr);
    int have_alias = (ptr_c != ptr);

    struct memcheck_hdr * hdr_u = (struct memcheck_hdr *)ptr;
    struct memcheck_hdr * hdr_c = (struct memcheck_hdr *)ptr_c;

    unsigned int head_u = 0, head_c = 0;
    memcheck_head_bad((unsigned char*)hdr_u, &head_u);
    if (have_alias)
        memcheck_head_bad((unsigned char*)hdr_c, &head_c);
    else
        head_c = head_u;

    struct memcheck_hdr * hdr = hdr_u;
    const char* alias = have_alias ? "u-ok" : "same";

    if (have_alias)
    {
        if ((head_u & 2) && !(head_c & 2))
        {
            /* Uncached view is stale, cached view has our header. */
            hdr = hdr_c;
            alias = "cache";
            failed |= 2;
            failed_head = MEM_SEC_ZONE;
        }
        else if (head_u & 2)
        {
            alias = "bad";
            failed |= 2;
            failed_head = MEM_SEC_ZONE;
        }
        else if (head_c & 2)
        {
            /* DRAM has our header, the cached view is stale. */
            alias = "cache-old";
        }
        else
        {
            alias = "both";
        }
    }
    else if (head_u & 2)
    {
        failed |= 2;
        failed_head = MEM_SEC_ZONE;
    }

    /* The header fields (length, id) come from the view that belongs to this
     * block, not necessarily from the view used for the guards: see
     * memcheck_live_hdr().  A reused DMA block otherwise reports the previous
     * block's id ("ID error") until the header line reaches DRAM. */
    struct memcheck_hdr * hdr_f = memcheck_live_hdr(ptr);

    /* Tail zone; the offset comes from the live header, the bytes from the
     * view chosen above.  If it looks damaged, look again through the other
     * alias: a dirty guard line that never reached DRAM is the same kind of
     * artifact. */
    if (hdr->magic == MEMCHECK_MAGIC)
    {
        unsigned int len = hdr_f->length;
        unsigned int tail = memcheck_tail_bad((unsigned char*)hdr, len, &failed_over);

        if ((tail & 4) && have_alias)
        {
            struct memcheck_hdr * other = (hdr == hdr_u) ? hdr_c : hdr_u;
            unsigned int over2 = 0;
            if (other->magic == MEMCHECK_MAGIC &&
                !memcheck_tail_bad((unsigned char*)other, len, &over2))
            {
                tail = 0;
                failed_over = 0;
                if (hdr == hdr_u) alias = "tail-cache";
            }
        }

        failed |= tail;
    }

    unsigned int id = hdr_f->id;
    int id_ok = 0;
    char id_str[16] = "bad";

    if (id == UNTRACKED)
    {
        /* we no longer keep track of this block => nothing to check */
        snprintf(id_str, sizeof(id_str), "untracked");
    }
    else if (id == JUST_FREED) /* already freed? */
    {
        failed |= 16;
        snprintf(id_str, sizeof(id_str), "freed");
    }
    else if (id >= MEMCHECK_ENTRIES) /* out of range? */
    {
        failed |= 8;
        snprintf(id_str, sizeof(id_str), "range %d", (int)id);
    }
    else if (id != entry && entry != 0xFFFFFFFF)
    {
        /* Sweep: the entry index is authoritative and the block is known by
         * pointer.  A header naming another slot is the previous owner's
         * header (memcheck_live_hdr) or a stale one; the pointer recovery
         * below still names this block, so this is not corruption.  Only the
         * free path keeps the hard ID checks. */
        snprintf(id_str, sizeof(id_str), "stale %d", (int)id);
    }
    else /* ID looks alright */
    {
        id_ok = 1;
        snprintf(id_str, sizeof(id_str), "tracked %d", (int)id);
    }

    /* The ID may belong to a different block: the allocator's base and the
     * caller's pointer can be two aliases of the same block, so compare
     * physical addresses. */
    if (id_ok && !mem_same_block(memcheck_entries[id].ptr, ptr))
    {
        id_ok = 0;
        snprintf(id_str, sizeof(id_str), "stale %d", (int)id);
    }

    /* Last resort: find the entry that points at this block, whatever the id
     * field says.  This recovers the allocation site for untracked/garbage
     * headers. */
    if (!id_ok)
    {
        for (int i = 0; i < MEMCHECK_ENTRIES; i++)
        {
            if (memcheck_entries[i].ptr && mem_same_block(memcheck_entries[i].ptr, ptr))
            {
                id = i;
                id_ok = 1;
                snprintf(id_str, sizeof(id_str), "found %d", i);
                break;
            }
        }
    }

    if (failed && !last_error)
    {
        last_error = failed;

        int flags = hdr_f->flags;
        int size = (int)hdr_f->length;
        int allocator = hdr_f->allocator;
        unsigned int w0 = ((unsigned int *)hdr_u)[0];
        unsigned int w1 = ((unsigned int *)hdr_u)[1];
        unsigned int w2 = ((unsigned int *)hdr_u)[2];
        unsigned int w3 = ((unsigned int *)hdr_u)[3];

        char size_str[24];
        if (hdr_f->magic == MEMCHECK_MAGIC)
            snprintf(size_str, sizeof(size_str), "%s",
                     format_memory_size_and_flags(size, flags));
        else
            snprintf(size_str, sizeof(size_str), "?");

        const char* file = "unk";
        int line = 0;
        const char* task_name = "unk";
        if (id_ok)
        {
            file = memcheck_entries[id].file ? (char*) memcheck_entries[id].file : "unk";
            line = memcheck_entries[id].line;
            task_name = memcheck_entries[id].task_name ? (char*) memcheck_entries[id].task_name : "unk";
        }
        else
        {
            /* Unknown origin; the current task is reported as "found by". */
            task_name = "?";
        }

        char err_flags[40] = "";
        if (failed & 2) STR_APPEND(err_flags, "underflow,");
        if (failed & 4) STR_APPEND(err_flags, "overflow,");
        if (failed & 8) STR_APPEND(err_flags, "ID error,");
        if (failed & 16) STR_APPEND(err_flags, "double free,");
        if (failed & ~(2u|4u|8u|16u)) STR_APPEND(err_flags, "unknown error,");
        if (strlen(err_flags)) err_flags[strlen(err_flags)-1] = 0;

        /* Keep the wording on the status strip short: it reports the first
         * flags only, e.g. "WARNING: underflow,overflow". */
        snprintf(last_error_msg_short, sizeof(last_error_msg_short),
                 "%s%s%s",
                 (failed & 2) ? "underflow" : "",
                 (failed & 2) && (failed & 4) ? "," : "",
                 (failed & 4) ? "overflow" : "");
        if (!last_error_msg_short[0])
            snprintf(last_error_msg_short, sizeof(last_error_msg_short), "%s", err_flags);

        /* One line with everything needed to identify the block and the
         * moment: address, region, alias state, both call sites, allocator,
         * size, id and the raw header as seen through the caller's alias. */
        snprintf(last_error_msg, sizeof(last_error_msg),
            "%s ptr=%x %s alias=%s alloc-by %s:%d %s, found by %s:%d %s, "
            "alloc=%s(%d) len=%d(%s) id=%s head=+%d over=+%d mfree=%d "
            "hdr=%x,%x,%x,%x",
            err_flags, ptr, mem_region_name(ptr), alias,
            file, line, task_name,
            free_file ? free_file : "?", (int)free_line,
            get_current_task_name() ? get_current_task_name() : "?",
            mem_allocator_name(allocator), allocator,
            size, size_str, id_str,
            (int)failed_head, (int)failed_over, (int)MALLOC_FREE_MEMORY,
            w0, w1, w2, w3);

        /* A differing second view is exactly the stale-DRAM case above; keep
         * it in the report so a real header overwrite can be told apart. */
        if (have_alias)
        {
            unsigned int c0 = ((unsigned int *)hdr_c)[0];
            unsigned int c1 = ((unsigned int *)hdr_c)[1];
            unsigned int c2 = ((unsigned int *)hdr_c)[2];
            unsigned int c3 = ((unsigned int *)hdr_c)[3];
            if (c0 != w0 || c1 != w1 || c2 != w2 || c3 != w3)
            {
                int used = strlen(last_error_msg);
                if (used < (int)sizeof(last_error_msg) - 1)
                    snprintf(last_error_msg + used, sizeof(last_error_msg) - used,
                             " hdrc=%x,%x,%x,%x", c0, c1, c2, c3);
            }
        }

        if (!memcheck_defer_report)
        {
            last_error_reported = 1;
            mem_statusbar_warn(last_error_msg_short, 1);
            boot_log_mem_error(last_error_msg);
        }
    }
    if (entry < COUNT(memcheck_entries))
    {
        memcheck_entries[entry].failed |= failed;
    }
    
    return failed;
}

static unsigned int memcheck_get_failed()
{
    unsigned int buf_pos = 0;
    
    for(buf_pos = 0; buf_pos < MEMCHECK_ENTRIES; buf_pos++)
    {
        unsigned int ptr = memcheck_entries[buf_pos].ptr;

        /* PTR_INVALID marks a block that failed a previous check.  It is not
         * a pointer: reading a header from it used to turn one corruption into
         * permanent garbage reports ("unk(...) at unk:0"). */
        if(!ptr || ptr == (unsigned int)PTR_INVALID)
            continue;

        memcheck_check(ptr, buf_pos, 0, 0);
        
        /* marked as failed? */
        if(memcheck_entries[buf_pos].failed)
        {
            return memcheck_entries[buf_pos].failed;
        }
    }
    return 0;
}

/* Periodic guard sweep (hidden flag mem.sweep=<ms>, 0 = off).  Runs from a
 * low-priority task, holds mem_sem so a block cannot be freed underneath it,
 * and stops after the first corruption so the boot log keeps the first event
 * only.  This timestamps the corruption even if nobody opens the ML menu. */
#ifdef FEATURE_MEMCHECK_SWEEP
static void memcheck_scan(void)
{
    if (!mem_sem || last_error)
        return;

    memcheck_defer_report = 1;
    take_semaphore(mem_sem, 0);
    mem_owner_begin("memcheck_scan", 0, 0, 0);
    for (int i = 0; i < MEMCHECK_ENTRIES && !last_error; i++)
    {
        unsigned int ptr = memcheck_entries[i].ptr;
        if (!ptr || ptr == (unsigned int)PTR_INVALID)
            continue;
        memcheck_check(ptr, i, 0, 0);
    }
    give_semaphore(mem_sem);
    mem_owner_end();
    memcheck_defer_report = 0;

    /* Report outside mem_sem: the strip takes bmp_lock, and a bmp_lock holder
     * may be waiting for mem_sem. */
    if (last_error && !last_error_reported)
    {
        last_error_reported = 1;
        mem_statusbar_warn(last_error_msg_short, 1);
        boot_log_mem_error(last_error_msg);
    }
}

static void memcheck_scan_task(void* unused)
{
    /* Let boot, module loading and config save settle first. */
    msleep(3000);

    while (1)
    {
        if (mem_sweep_ms > 0)
            memcheck_scan();

        msleep(mem_sweep_ms > 0 ? mem_sweep_ms : 1000);
    }
}

TASK_CREATE("mem_scan", memcheck_scan_task, 0, 0x1e, 0x2000);
#endif  /* FEATURE_MEMCHECK_SWEEP */

/* mem_sem hold watchdog.  Not part of the memcheck sweep: a task stuck inside a
 * Canon allocator with mem_sem held freezes every other ML allocation, loader
 * included.  The holder cannot report it, so watch it from here and write the
 * owner + operation to the boot trace (FIO does not take mem_sem).
 * Hidden flag: mem.watch=<ms> threshold, 0 disables. */
static CONFIG_INT("mem.watch", mem_watch_ms, 3000);

static void mem_watch_task(void* unused)
{
    while (1)
    {
        const volatile char* task = mem_owner_task;
        unsigned int since = mem_owner_since;

        if (task && since && mem_watch_ms > 0 && !mem_owner_reported)
        {
            unsigned int held = get_ms_clock_value() - since;
            if (held > (unsigned int)mem_watch_ms)
            {
                mem_owner_reported = 1;
                boot_log("mem: sem held %d ms by %s: %s",
                         (int)held, task, mem_owner_what);
            }
        }

        /* Deliver buffered memcheck/allocator reports even if the task that
         * found them never writes another trace line (e.g. a report issued
         * from the menu or from a free during shutdown).  No mem_sem here, so
         * the FIO write is safe. */
        boot_log_flush();

        msleep(1000);
    }
}

TASK_CREATE("mem_watch", mem_watch_task, 0, 0x1e, 0x2000);

static void memcheck_add(unsigned int ptr, const char *file, unsigned int line)
{
#ifndef MEMCHECK_CHECK
    return;
#endif

    int tries = MEMCHECK_ENTRIES;
    
    unsigned int state = cli();
    while(memcheck_entries[memcheck_bufpos].ptr != 0)
    {
        memcheck_bufpos++;
        memcheck_bufpos %= MEMCHECK_ENTRIES;
        
        if(--tries <= 0)
        {
            /* Table full: reclaim an entry that a previous failed check
             * invalidated, instead of losing the origin of every new block.
             * Those entries are only diagnostic leftovers at this point. */
            int reclaimed = -1;
            for (int i = 0; i < MEMCHECK_ENTRIES; i++)
            {
                if (memcheck_entries[i].ptr == (unsigned int)PTR_INVALID)
                {
                    reclaimed = i;
                    break;
                }
            }

            if (reclaimed >= 0)
            {
                memcheck_bufpos = reclaimed;
                memcheck_reclaimed_entries++;
                break;
            }

            ((struct memcheck_hdr *)CACHEABLE((void*)ptr))->id = UNTRACKED;
            memcheck_untracked_blocks++;
            sei(state);
            return;
        }
    }

    memcheck_entries[memcheck_bufpos].ptr = ptr;
    memcheck_entries[memcheck_bufpos].failed = 0;
    memcheck_entries[memcheck_bufpos].file = file_name_without_path(file);
    memcheck_entries[memcheck_bufpos].line = line;
    memcheck_entries[memcheck_bufpos].task_name = get_current_task_name();
    
    ((struct memcheck_hdr *)CACHEABLE((void*)ptr))->id = memcheck_bufpos;
    
    sei(state);
}

static void memcheck_remove(unsigned int ptr, unsigned int failed)
{
#ifndef MEMCHECK_CHECK
    return;
#endif

    /* Read and update the id in the view that belongs to this block.  The
     * caller's alias may be the stale one for a reused MEM_DMA block, and a
     * stale id here invalidates the wrong entry (losing the origin of a live
     * block).  Write through the cacheable alias and flush: a dirty
     * JUST_FREED line left in the cache would be evicted over the next
     * allocation's header (a false "double free" on the following boot). */
    struct memcheck_hdr * hdr = memcheck_live_hdr(ptr);
    unsigned int buf_pos = hdr->id;
    ((struct memcheck_hdr *)CACHEABLE((void*)ptr))->id = JUST_FREED;
    memcheck_flush_region(ptr, MEM_SEC_ZONE);

    if (buf_pos == UNTRACKED)
    {
        /* nothing to do */
        return;
    }

    if (buf_pos >= MEMCHECK_ENTRIES)
    {
        /* ID destroyed; memcheck_check has already reported it.  Make sure no
         * entry keeps pointing at this block, then keep the block allocated
         * (we cannot identify its pool safely). */
        for (int i = 0; i < MEMCHECK_ENTRIES; i++)
        {
            if (memcheck_entries[i].ptr &&
                mem_same_block(memcheck_entries[i].ptr, ptr))
            {
                memcheck_entries[i].ptr = (intptr_t) PTR_INVALID;
                memcheck_entries[i].failed |= (0x00000001 | failed);
            }
        }
        return;
    }

    if (failed || !memcheck_entries[buf_pos].ptr ||
        !mem_same_block(memcheck_entries[buf_pos].ptr, ptr))
    {
        /* anything wrong with the metadata from this buffer?
         * invalidate it and keep the entry there for further diagnostics */
        for (int i = 0; i < MEMCHECK_ENTRIES; i++)
        {
            if (memcheck_entries[i].ptr &&
                mem_same_block(memcheck_entries[i].ptr, ptr))
            {
                memcheck_entries[i].ptr = (intptr_t) PTR_INVALID;
                memcheck_entries[i].failed |= (0x00000001 | failed);
            }            
        }
    }
    else
    {
        /* looks sane? free the memcheck entry */
        memcheck_entries[buf_pos].failed = 0;
        memcheck_entries[buf_pos].file = 0;
        memcheck_entries[buf_pos].ptr = 0;
    }
}

static void *memcheck_malloc( unsigned int len, const char *file, unsigned int line, int allocator_index, unsigned int flags)
{
    unsigned int ptr;
    
    //~ dbg_printf("alloc %d %s:%d\n ", len, file, line);
    //~ int t0 = get_ms_clock_value();

    int requires_dma = flags & MEM_DMA;
    if (requires_dma)
    {
        ptr = (unsigned int) allocators[allocator_index].malloc_dma(len + 2 * MEM_SEC_ZONE);
    }
    else
    {
        ptr = (unsigned int) allocators[allocator_index].malloc(len + 2 * MEM_SEC_ZONE);
    }

    //~ int t1 = get_ms_clock_value();
    //~ dbg_printf("alloc returned %x, took %s%d.%03d s\n", ptr, FMT_FIXEDPOINT3(t1-t0));
    
    /* some allocators may return invalid ptr; discard it and return 0, as C malloc does */
    if ((intptr_t)ptr & 1) return 0;
    if (!ptr) return 0;

    /* Write the header and both guard zones through the cacheable alias, then
     * flush them to DRAM (see memcheck_flush_region()).  The allocator may
     * return either alias; normalizing the writes keeps the header coherent
     * no matter which one the caller gets. */
    unsigned int base_c = (unsigned int)CACHEABLE((void*)ptr);

#ifdef MEMCHECK_CHECK
    /* fill MEM_SEC_ZONE with 0xA5 */
    for(unsigned pos = 0; pos < MEM_SEC_ZONE; pos++)
    {
        ((unsigned char *)base_c)[pos] = 0xA5;
    }

    for(unsigned pos = len + MEM_SEC_ZONE; pos < len + 2 * MEM_SEC_ZONE; pos++)
    {
        ((unsigned char *)base_c)[pos] = 0xA5;
    }
#endif

    /* did our allocator return a cacheable or uncacheable pointer? */
    unsigned int uncacheable_flag = (ptr == (unsigned int) UNCACHEABLE(ptr)) ? UNCACHEABLE_FLAG : 0;
    
    ((struct memcheck_hdr *)base_c)->length = len;
    ((struct memcheck_hdr *)base_c)->allocator = allocator_index;
    ((struct memcheck_hdr *)base_c)->flags = flags | uncacheable_flag;
    ((struct memcheck_hdr *)base_c)->magic = MEMCHECK_MAGIC;

    memcheck_add(ptr, file, line);

    /* Make the header and the guards visible to the DMA view (and to a future
     * sweep) before the caller uses the block. */
    memcheck_flush_region(ptr, MEM_SEC_ZONE);
    memcheck_flush_region(ptr + MEM_SEC_ZONE + len, MEM_SEC_ZONE);
    
    /* keep track of allocated memory and update history */
    allocators[allocator_index].num_blocks++;
    allocators[allocator_index].mem_used += len + 2 * MEM_SEC_ZONE;
    alloc_total += len;
    alloc_total_with_memcheck += len + 2 * MEM_SEC_ZONE;
    alloc_total_peak_with_memcheck = MAX(alloc_total_peak_with_memcheck, alloc_total_with_memcheck);
    history[history_index] = MIN(alloc_total_with_memcheck / 1024, USHRT_MAX);
    history_index = MOD(history_index + 1, HISTORY_ENTRIES);
    
    return (void*)(ptr + MEM_SEC_ZONE);
}

static void memcheck_free( void * buf, int allocator_index, unsigned int flags,
                           const char* free_file, unsigned int free_line)
{
    unsigned int ptr = ((unsigned int)buf - MEM_SEC_ZONE);

    int failed = memcheck_check(ptr, 0xFFFFFFFF, free_file, free_line);
    
    memcheck_remove(ptr, failed);
    
    /* if there are errors, do not free this block */
    if (failed)
    {
        /* A refused free is a leak until the next power cycle.  Count it: a
         * stream of false positives here silently eats the small heap. */
        memcheck_refused_frees++;
        if (((struct memcheck_hdr *)ptr)->magic == MEMCHECK_MAGIC)
            memcheck_refused_bytes += ((struct memcheck_hdr *)ptr)->length + 2 * MEM_SEC_ZONE;
        return;
    }

    /* keep track of allocated memory and update history */
    int len = ((struct memcheck_hdr *)ptr)->length;
    allocators[allocator_index].num_blocks--;
    allocators[allocator_index].mem_used -= (len + 2 * MEM_SEC_ZONE);
    alloc_total -= len;
    alloc_total_with_memcheck -= (len + 2 * MEM_SEC_ZONE);
    history[history_index] = MIN(alloc_total_with_memcheck / 1024, USHRT_MAX);
    history_index = MOD(history_index + 1, HISTORY_ENTRIES);

    /* tell the backend to free this block */
    int requires_dma = flags & MEM_DMA;
    if (requires_dma)
    {
        allocators[allocator_index].free_dma((void*)ptr);
    }
    else
    {
        allocators[allocator_index].free((void*)ptr);
    }

    /* make sure we can still detect double-free bugs */
    /* (the deallocator may overwrite it) */
    //ASSERT(((struct memcheck_hdr *)ptr)->id == JUST_FREED);
}

static int search_for_allocator(int size, int require_preferred_size, int require_preferred_free_space, int require_tmp, int require_dma)
{
    dbg_printf("search_for_allocator(%s, prefer %s%s%s%s)\n",
        format_memory_size(size),
        require_preferred_size > 0       ? "size "  : require_preferred_size == 0       ? "" : "!size ",
        require_preferred_free_space > 0 ? "space " : require_preferred_free_space == 0 ? "" : "!space ",
        require_tmp == 1 ? "tmp1 " : require_tmp == 2 ? "tmp2 " : require_tmp == -1 ? "tmp_no" : require_tmp ? "err" : "",
        require_dma ? "dma " : ""
    );
    
    for (int a = 0; a < COUNT(allocators); a++)
    {
        int has_non_dma = allocators[a].malloc ? 1 : 0;
        int has_dma = allocators[a].malloc_dma ? 1 : 0;
        int preferred_for_tmp = allocators[a].is_preferred_for_temporary_space;
        if (!preferred_for_tmp) preferred_for_tmp = -1;

        /* do we need DMA? */
        if (!(
                (require_dma && has_dma) ||
                (!require_dma && has_non_dma)
           ))
        {
            dbg_printf("%s: dma mismatch (%d,%d,%d)\n", allocators[a].name, require_dma, has_dma, has_non_dma);
            continue;
        }

        /* is this pool preferred for temporary allocations? */
        if (!(
                !require_tmp ||
                (require_tmp == preferred_for_tmp)
           ))
        {
            dbg_printf("%s: tmp mismatch (%d,%d)\n", allocators[a].name, require_tmp, preferred_for_tmp);
            continue;
        }
        
        /* matches preferred size criteria? */
        int preferred_min = allocators[a].preferred_min_alloc_size;
        int preferred_max = allocators[a].preferred_max_alloc_size ? allocators[a].preferred_max_alloc_size : INT_MAX;
        if 
            (!(
                (
                    require_preferred_size <= 0||
                    (size >= preferred_min && size <= preferred_max)
                )
                && 
                (
                    /* minimum_alloc_size is important, but can be relaxed as a last resort
                     * (e.g. don't allocate 5-byte blocks from shoot_malloc, unless there is no other way) */
                    size >= allocators[a].minimum_alloc_size ||
                    require_preferred_size == -1
                )
           ))
        {
            dbg_printf("%s: pref size mismatch (req=%d, pref=%d..%d, min=%d)\n", allocators[a].name, size, preferred_min, preferred_max, allocators[a].minimum_alloc_size);
            continue;
        }
        
        /* do we have enough free space without exceeding the preferred limit? */
        int free_space = allocators[a].get_free_space ? allocators[a].get_free_space() : 30*1024*1024;
        //~ dbg_printf("%s: free space %s\n", allocators[a].name, format_memory_size(free_space));
        if (!(
                (
                    /* preferred free space is... well... optional */
                    (require_preferred_free_space <= 0) ||
                    (free_space - size - 1024 > allocators[a].preferred_free_space)
                )
                &&
                (
                    /* minimum_free_space is important, but can be relaxed as a last resort, for small buffers */
                    (require_preferred_free_space == -1 &&
                     size < allocators[a].minimum_free_space / 64 &&
                     free_space - size - 1024 > allocators[a].minimum_free_space / 4) ||
                    (free_space - size - 1024 > allocators[a].minimum_free_space)
                )
           ))
        {
            dbg_printf("%s: free space mismatch (req=%d,free=%d,pref=%d,min=%d)\n", allocators[a].name, size, free_space, allocators[a].preferred_free_space, allocators[a].minimum_free_space);
            continue;
        }
        
        /* do we have a large enough contiguous chunk? */
        /* use a heuristic if we don't know, use a safety margin even if we know */
        int max_region = allocators[a].get_max_region ? allocators[a].get_max_region() - 1024 : free_space / 4;
        if (size > max_region)
        {
            dbg_printf("%s: max region mismatch %s\n", allocators[a].name, format_memory_size(max_region));
            continue;
        }
        
        /* if this allocator requires malloc for its internal data structures,
         * do we have enough free space there? (if not, we risk ERR70) */
        if (allocators[a].depends_on_malloc && GetFreeMemForMalloc() < 8*1024)
        {
            dbg_printf("%s: not enough space for malloc (%d)\n", allocators[a].name, GetFreeMemForMalloc());
            // if (size > 1024*1024)
			// DryosDebugMsg(0,6, "%s: not enough space for malloc (%d)\n", allocators[a].name, GetFreeMemForMalloc());
            			
            continue;
        }
        
        /* yes, we do! */
        return a;
    }
    return -1;
}

static int choose_allocator(int size, unsigned int flags)
{
    /* note: free space routines may be queried more than once (this can be optimized) */
    
    int needs_dma = (flags & MEM_DMA) ? 1 : 0;
    int prefers_tmp = (flags & MEM_TEMPORARY) ? 1 : (flags & MEM_SRM) ? 2 : -1;
    
    int a;
    
    /* first try to find an allocator that meets all the conditions (preferred size, free space, temporary preference and DMA); */
    a = search_for_allocator(size, 1, 1, prefers_tmp, needs_dma);
    if (a >= 0) return a;

    /* next, try something that doesn't meet the preferred buffer size */
    a = search_for_allocator(size, 0, 1, prefers_tmp, needs_dma);
    if (a >= 0) return a;

    /* next, try something that doesn't meet the preferred free space */
    a = search_for_allocator(size, 0, 0, prefers_tmp, needs_dma);
    if (a >= 0) return a;

    /* next, try something that doesn't meet the temporary preference */
    if (prefers_tmp)
    {
        /* try again preferred size and free space */
        a = search_for_allocator(size, 1, 1, 0, needs_dma);
        if (a >= 0) return a;

        /* relax preferred buffer size */
        a = search_for_allocator(size, 0, 1, 0, needs_dma);
        if (a >= 0) return a;

        /* relax preferred free space as well */
        a = search_for_allocator(size, 0, 0, 0, needs_dma);
        if (a >= 0) return a;
    }
    
    /* DMA is mandatory, don't relax it */

    /* last resort: try ignoring the free space / block size limits */
    a = search_for_allocator(size, -1, -1, 0, needs_dma);
    if (a >= 0) return a;

    /* if we arrive here, you should probably solder some memory chips on the mainboard */
    return -1;
}

/* these two will replace all malloc calls */

/* returns 0 if it couldn't allocate */
void* __mem_malloc(size_t size, unsigned int flags, const char* file, unsigned int line)
{
    ASSERT(mem_sem);
    take_semaphore(mem_sem, 0);
    mem_owner_begin("alloc", (int)size, file, line);

    dbg_printf("alloc(%s) from %s:%d task %s\n", format_memory_size_and_flags(size, flags), file, line, get_current_task_name());
    
    /* show files without full path in error messages (they are too big) */
    file = file_name_without_path(file);

    /* choose an allocator (a preferred memory pool to allocate memory from it) */
    int allocator_index = choose_allocator(size, flags);

    /* Name the pool in the watchdog report: reaching the Canon allocator is
     * where a mem_sem stall shows up. */
    if (allocator_index >= 0 && allocator_index < COUNT(allocators))
    {
        char what[24];
        snprintf(what, sizeof(what), "%s%s", allocators[allocator_index].name,
                 (flags & MEM_DMA) ? "/dma" : "");
        mem_owner_what_set(what, (int)size, file, line);
    }
    
    /* did we find one? */
    if (allocator_index >= 0 && allocator_index < COUNT(allocators))
    {
        /* yes, let's allocate */

        dbg_printf("using %s (%d blocks, %x free, %x max region)\n",
            allocators[allocator_index].name,
            allocators[allocator_index].num_blocks,
            allocators[allocator_index].get_free_space ? allocators[allocator_index].get_free_space() : -1,
            allocators[allocator_index].get_max_region ? allocators[allocator_index].get_max_region() : -1
        );
        
        #ifdef MEM_DEBUG
        int t0 = get_ms_clock_value();
        #endif
        
        void* ptr = memcheck_malloc(size, file, line, allocator_index, flags);
        
        if (!ptr && allocators[allocator_index].try_next_allocator &&
            !(flags & MEM_TEMPORARY) &&
            allocator_index + 1 < (int)COUNT(allocators))
        {
            /* Temporary buffers must not slide into the SRM shooting pool: an
             * SRM request needs a shooting job, locks the shutter and can take
             * seconds, all with mem_sem held.  Let the caller see the failure
             * instead (that is what an exhausted shoot pool means). */
            ptr = memcheck_malloc(size, file, line, allocator_index + 1, flags);
        }

        #ifdef MEM_DEBUG
        int t1 = get_ms_clock_value();
        #endif
        
        if (!ptr)
        {
            /* didn't work? */
            snprintf(last_error_msg_short, sizeof(last_error_msg_short), "%s(%s,%x)", allocators[allocator_index].name, format_memory_size_and_flags(size, flags));
            snprintf(last_error_msg, sizeof(last_error_msg), "%s(%s) failed at %s:%d, %s.", allocators[allocator_index].name, format_memory_size_and_flags(size, flags), file, line, get_current_task_name());
            mem_statusbar_warn(last_error_msg_short, 0);
            boot_log_mem_error(last_error_msg);
            dbg_printf("alloc fail, took %s%d.%03d s\n", FMT_FIXEDPOINT3(t1-t0));
        }
        else
        {
            /* force the cacheable pointer to be the way user requested it */
            /* note: internally, this library must use the vanilla pointer (non-mangled) */
            ptr = (flags & MEM_DMA) ? UNCACHEABLE(ptr) : CACHEABLE(ptr);

            dbg_printf("alloc ok, took %s%d.%03d s => %x (size %x)\n", FMT_FIXEDPOINT3(t1-t0), ptr, size);
        }
        
        give_semaphore(mem_sem);
        mem_owner_end();
        return ptr;
    }
    
    /* could not find an allocator (maybe out of memory?) */
    snprintf(last_error_msg_short, sizeof(last_error_msg_short), "alloc(%s)", format_memory_size_and_flags(size, flags));
    snprintf(last_error_msg, sizeof(last_error_msg), "No allocator for %s at %s:%d, %s.", format_memory_size_and_flags(size, flags), file, line, get_current_task_name());
    mem_statusbar_warn(last_error_msg_short, 0);
    boot_log_mem_error(last_error_msg);
    dbg_printf("alloc not found\n");
    give_semaphore(mem_sem);
    mem_owner_end();
    return 0;
}

void __mem_free_at(void* buf, const char* file, unsigned int line)
{
    if (!buf) return;

    take_semaphore(mem_sem, 0);
    mem_owner_begin("free", 0, file, line);

    /* file:line of the caller, for the report; only the base name */
    file = file ? file_name_without_path(file) : 0;

    unsigned int ptr = (unsigned int)buf - MEM_SEC_ZONE;
    /* The caller of a MEM_DMA block holds one alias while the header lives on
     * the allocator's alias.  Read the live header, or a reused block would be
     * freed with the previous block's allocator/flags. */
    struct memcheck_hdr * hdr = memcheck_live_hdr(ptr);
    int allocator_index = hdr->allocator;
    unsigned int flags = hdr->flags;

    /* Validate the header before trusting allocator/flags: a destroyed header
     * (buffer underflow, Canon reclaiming the block, or a pointer that is not
     * a memcheck block) used to select the free function from garbage.
     *
     * Note: for MEM_DMA blocks this pointer is the caller's (uncacheable)
     * alias while the allocator's base may be the cacheable one; that is a
     * cache-coherency question, not a different block, and memcheck_check()
     * reports the alias state. */
    if (hdr->magic != MEMCHECK_MAGIC)
    {
        /* Do not write to a block that is not demonstrably ours. */
        memcheck_check(ptr, 0xFFFFFFFF, file, line);
        memcheck_refused_frees++;
        give_semaphore(mem_sem);
        mem_owner_end();
        return;
    }

    /* make sure the caching flag is the same as returned by the allocator */
    buf = (flags & UNCACHEABLE_FLAG) ? UNCACHEABLE(buf) : CACHEABLE(buf);

    dbg_printf("free(%x %s) from task %s\n", buf, format_memory_size_and_flags(hdr->length, flags), get_current_task_name());
    
    if (allocator_index >= 0 && allocator_index < COUNT(allocators))
    {
        memcheck_free(buf, allocator_index, flags, file, line);
        dbg_printf("free ok\n");
    }
    else
    {
        /* Reported as "head" by memcheck_check; never call a free function
         * through an out-of-range allocator index. */
        memcheck_check(ptr, 0xFFFFFFFF, file, line);
        memcheck_refused_frees++;
        dbg_printf("free fail\n");
    }
    
    give_semaphore(mem_sem);
    mem_owner_end();
}

/* Compatibility wrapper for code (and already-built modules) that calls
 * __mem_free() directly; the call site is unknown in that case. */
void __mem_free(void* buf)
{
    __mem_free_at(buf, "?", 0);
}

/* Diagnostics only: which allocator owns an ML pointer, or "?" when the
 * pointer is not a live memcheck block. */
const char* mem_block_allocator_name(void* ptr)
{
    if (!ptr || !IS_ML_PTR(CACHEABLE(ptr))) return "?";

    unsigned int base = (unsigned int)ptr - MEM_SEC_ZONE;
    struct memcheck_hdr * hdr = memcheck_live_hdr(base);

    if (hdr->magic != MEMCHECK_MAGIC)
        return "?";

    if (hdr->allocator < COUNT(allocators))
        return allocators[hdr->allocator].name;

    return "?";
}

/* thread-safe wrappers for exmem routines.  These hold mem_sem across a Canon
 * resource request, i.e. the documented 15.8a stall class; the watchdog names
 * them if one never returns. */
struct memSuite *shoot_malloc_suite(size_t size)
{
    take_semaphore(mem_sem, 0);
    mem_owner_begin("shoot_malloc_suite", (int)size, 0, 0);
    void* ans = _shoot_malloc_suite(size);
    give_semaphore(mem_sem);
    mem_owner_end();
    return ans;
}

void shoot_free_suite(struct memSuite * hSuite)
{
    take_semaphore(mem_sem, 0);
    mem_owner_begin("shoot_free_suite", 0, 0, 0);
    _shoot_free_suite(hSuite);
    give_semaphore(mem_sem);
    mem_owner_end();
}

struct memSuite * srm_malloc_suite(int num_requested_buffers)
{
    take_semaphore(mem_sem, 0);
    mem_owner_begin("srm_malloc_suite", num_requested_buffers, 0, 0);
    void* ans = _srm_malloc_suite(num_requested_buffers);
    give_semaphore(mem_sem);
    mem_owner_end();
    return ans;
}

void srm_free_suite(struct memSuite * suite)
{
    take_semaphore(mem_sem, 0);
    mem_owner_begin("srm_free_suite", 0, 0, 0);
    _srm_free_suite(suite);
    give_semaphore(mem_sem);
    mem_owner_end();
}

struct memSuite * shoot_malloc_suite_contig(size_t size)
{
    take_semaphore(mem_sem, 0);
    mem_owner_begin("shoot_malloc_suite_contig", (int)size, 0, 0);
    void* ans = _shoot_malloc_suite_contig(size);
    give_semaphore(mem_sem);
    mem_owner_end();
    return ans;
}


/* initialize memory pools, if any of them needs that */
/* should be called before any mallocs */
void _mem_init()
{
    mem_sem = create_named_semaphore("mem_sem", 1);

    for (int a = 0; a < COUNT(allocators); a++)
    {
        if (allocators[a].init)
        {
            allocators[a].init();
        }
    }
}


/* GUI stuff */

#ifdef CONFIG_INSTALLER
#undef FEATURE_SHOW_FREE_MEMORY
#endif

#ifdef FEATURE_SHOW_FREE_MEMORY

#ifndef CONFIG_VXWORKS
static volatile int max_stack_ack = 0;

static void max_stack_try(void* size) { max_stack_ack = (int) size; }

static int stack_size_crit(int x)
{
    int size = x * 1024;
    task_create("stack_try", 0x1e, size, max_stack_try, (void*) size);
    msleep(50);
    if (max_stack_ack == size) return 1;
    return -1;
}
#endif

static int srm_num_buffers = 0;
static int srm_buffer_size = 0;
static int max_shoot_malloc_mem = 0;
static int max_shoot_malloc_frag_mem = 0;
static char shoot_malloc_frag_desc[70] = "";
static char memory_map[720];

#define MEMORY_MAP_ADDRESS_TO_INDEX(p) ((int)CACHEABLE(p)/1024 * 720 / 512/1024)
#define MEMORY_MAP_INDEX_TO_ADDRESS(i) ALIGN32((i) * 512 * 1024 / 720 * 1024)

/* VxWorks: the current task's free stack is read directly by meminfo_display()
 * through get_task_info(), so no trial task is needed for the stack figure.
 * DryOS: there is still no direct max-stack query; keep the trial workaround. */
/* The max-suite probe allocates through Canon's resource manager and can wedge
 * the camera when the small heap is already at its reserve.  Skip it once the
 * malloc headroom is this low; the menu reports "not available" instead. */
#define GUESS_MEM_MIN_HEADROOM (64 * 1024)

static volatile int guess_mem_running = 0;
static void guess_free_mem_task(void* priv, int delta)
{
    /* reset values */
#ifndef CONFIG_VXWORKS
    max_stack_ack = 0;
#endif
    max_shoot_malloc_mem = 0;
    max_shoot_malloc_frag_mem = 0;

    if (MALLOC_FREE_MEMORY < GUESS_MEM_MIN_HEADROOM)
    {
        boot_log("guess_mem: skipped, malloc headroom %d B",
                 (int)MALLOC_FREE_MEMORY);
        guess_mem_running = 0;
        return;
    }

#ifndef CONFIG_VXWORKS
    bin_search(1, 1024, stack_size_crit);
#endif

    /* we won't keep these things allocated much, so we can pause malloc activity while running this (just so nothing will fail) */
    /* note: we use the _underlined routines here, but please don't do that in user code */
    take_semaphore(mem_sem, 0);
    mem_owner_begin("guess_free_mem", 0, 0, 0);

    {
        struct memSuite * shoot_suite = _shoot_malloc_suite_contig(0);
        if (!shoot_suite)
        {
            beep();
            guess_mem_running = 0;
            mem_owner_end();
            give_semaphore(mem_sem);
            return;
        }
        ASSERT(shoot_suite->num_chunks == 1);
        max_shoot_malloc_mem = shoot_suite->size;
        _shoot_free_suite(shoot_suite);
    }

    struct memSuite * shoot_suite = _shoot_malloc_suite(0);
    if (!shoot_suite)
    {
        beep();
        guess_mem_running = 0;
        mem_owner_end();
        give_semaphore(mem_sem);
        return;
    }
    max_shoot_malloc_frag_mem = shoot_suite->size;

    struct memChunk *currentChunk;
    int chunkAvail;
    void* chunkAddress;
    int total = 0;

    currentChunk = GetFirstChunkFromSuite(shoot_suite);

    snprintf(shoot_malloc_frag_desc, sizeof(shoot_malloc_frag_desc), "");
    memset(memory_map, 0, sizeof(memory_map));

    while(currentChunk)
    {
        chunkAvail = GetSizeOfMemoryChunk(currentChunk);
        chunkAddress = (void*)GetMemoryAddressOfMemoryChunk(currentChunk);
        printf("shoot buffer: %x ... %x\n", chunkAddress, chunkAddress + chunkAvail - 1);

        int mb = 10*chunkAvail/1024/1024;
        STR_APPEND(shoot_malloc_frag_desc, mb%10 ? "%s%d.%d" : "%s%d", total ? "+" : "", mb/10, mb%10);
        total += chunkAvail;

        int start = MEMORY_MAP_ADDRESS_TO_INDEX(chunkAddress);
        int width = MEMORY_MAP_ADDRESS_TO_INDEX(chunkAvail);
        memset(memory_map + start, COLOR_GREEN1, width);

        currentChunk = GetNextMemoryChunk(shoot_suite, currentChunk);
    }
    STR_APPEND(shoot_malloc_frag_desc, " MB.");
    ASSERT(max_shoot_malloc_frag_mem == total);

    exmem_clear(shoot_suite, 0);

    /* test the new SRM job allocator */
    struct memSuite * srm_suite = _srm_malloc_suite(0);
    
    if (!srm_suite)
    {
        beep();
        _shoot_free_suite(shoot_suite);
        guess_mem_running = 0;
        mem_owner_end();
        give_semaphore(mem_sem);
        return;
    }
    
    srm_num_buffers = srm_suite->num_chunks;
    currentChunk = GetFirstChunkFromSuite(srm_suite);
    srm_buffer_size = GetSizeOfMemoryChunk(currentChunk);

    while(currentChunk)
    {
        chunkAvail = GetSizeOfMemoryChunk(currentChunk);
        chunkAddress = (void*)GetMemoryAddressOfMemoryChunk(currentChunk);
        ASSERT(chunkAvail == srm_buffer_size);
        printf("srm buffer: %x ... %x\n", chunkAddress, chunkAddress + chunkAvail - 1);

        int start = MEMORY_MAP_ADDRESS_TO_INDEX(chunkAddress);
        int width = MEMORY_MAP_ADDRESS_TO_INDEX(chunkAvail);
        memset(memory_map + start, COLOR_CYAN, width);

        currentChunk = GetNextMemoryChunk(srm_suite, currentChunk);
    }

    ASSERT(srm_buffer_size * srm_num_buffers == srm_suite->size);

    exmem_clear(srm_suite, 0);
    
    _shoot_free_suite(shoot_suite);
    _srm_free_suite(srm_suite);

    /* mallocs can resume now */
    mem_owner_end();
    give_semaphore(mem_sem);

    /* memory analysis: how much appears unused? */
    for (uint32_t i = 0; i < 720; i++)
    {
        if (memory_map[i])
            continue;

        uint32_t empty = 1;
        uint32_t start = MEMORY_MAP_INDEX_TO_ADDRESS(i);
        uint32_t end = MEMORY_MAP_INDEX_TO_ADDRESS(i+1);

        for (uint32_t p = start; p < end; p += 4)
        {
            uint32_t v = MEM(p);
            #ifdef CONFIG_MARK_UNUSED_MEMORY_AT_STARTUP
            if (v != 0x124B1DE0 /* RA(W)VIDEO*/)
            #else
            if (v != 0 && v != 0xFFFFFFFF)
            #endif
            {
                empty = 0;
                break;
            }
        }

        memory_map[i] = empty ? COLOR_BLUE : COLOR_RED;
    }

    menu_redraw();
    guess_mem_running = 0;
}

static void guess_free_mem()
{
    task_create("guess_mem", 0x1e, 0x4000, guess_free_mem_task, 0);
}

static MENU_UPDATE_FUNC(mem_error_display);

static struct { uint32_t addr; char* name; } common_addresses[] = {
    { RESTARTSTART,         "RST"},
#if 0
    { YUV422_HD_BUFFER_1,   "HD1"},
    { YUV422_HD_BUFFER_1,   "HD2"},
    { YUV422_LV_BUFFER_1,   "LV1"},
    { YUV422_LV_BUFFER_2,   "LV2"},
    { YUV422_LV_BUFFER_3,   "LV3"},
#endif
};

static MENU_UPDATE_FUNC(meminfo_display)
{
    int M = GetFreeMemForAllocateMemory();
    int m = MALLOC_FREE_MEMORY;

#if defined(CONFIG_VXWORKS) && !defined(CONFIG_40D) && !defined(CONFIG_450D)
    MENU_SET_VALUE(
        "%dK",
        M/1024
    );
    if (M < 1024*1024) MENU_SET_WARNING(MENU_WARN_ADVICE, "Not enough free memory.");
#else

    int guess_needed = 0;
    int info_type = (int) entry->priv;
    switch (info_type)
    {
        case 0: // main entry
            MENU_SET_VALUE(
                "%dK + %dK",
                m/1024, M/1024
            );
            //if (M < 1024*1024 || m < 128*1024) MENU_SET_WARNING(MENU_WARN_ADVICE, "Not enough free memory.");
            MENU_SET_ENABLED(1);
            MENU_SET_ICON(MNI_DICE, 0);
            mem_error_display(entry, info);
            break;
#if 0
        case 1: // malloc
            MENU_SET_VALUE("%s", format_memory_size(m));
            if (m < 128*1024) MENU_SET_WARNING(MENU_WARN_ADVICE, "Would be nice to have at least 128K free here.");
            break;

        case 2: // AllocateMemory
            MENU_SET_VALUE("%s", format_memory_size(M));
            if (M < 1024*1024) MENU_SET_WARNING(MENU_WARN_ADVICE, "Canon code requires around 1 MB from here.");
            break;
#endif

        case 3: // task stack
#ifdef CONFIG_VXWORKS
        {
            int ti[16] = {0};
            int r = get_task_info(0, ti);
            int size = ti[10];
            int stack_free = ti[13];
            if (r == 0 && size > 0 && stack_free >= 0 && stack_free <= size)
            {
                MENU_SET_VALUE("%s free", format_memory_size(stack_free));
                MENU_APPEND_VALUE(" of %s", format_memory_size(size));
                char *name = ti[1] ? (char*)ti[1] + 1 : "?";
                MENU_SET_HELP("%s: free stack (VxWorks TCB).", name);
                if (stack_free < 256)
                    MENU_SET_WARNING(MENU_WARN_ADVICE, "Stack almost full.");
            }
            else
            {
                MENU_SET_VALUE("n/a");
                MENU_SET_HELP("Current task stack is not available.");
            }
            break;
        }
#else
            MENU_SET_VALUE("%s", format_memory_size(max_stack_ack));
            guess_needed = 1;
            break;
#endif

        case 4: // shoot_malloc contig
            MENU_SET_VALUE("%s", format_memory_size(max_shoot_malloc_mem));
            guess_needed = 1;
            break;

        case 5: // shoot_malloc fragmented
            MENU_SET_VALUE("%s", format_memory_size(max_shoot_malloc_frag_mem));
            MENU_SET_WARNING(MENU_WARN_INFO, shoot_malloc_frag_desc);
            guess_needed = 1;
            
            /* paint memory map */
            for (int i = 0; i < 720; i++)
                if (memory_map[i])
                    draw_line(i, 400, i, 410, memory_map[i]);
            
            /* show some common addresses on the memory map */
            for (int i = 0; i < COUNT(common_addresses); i++)
            {
                int c = MEMORY_MAP_ADDRESS_TO_INDEX(common_addresses[i].addr);
                draw_line(c, 390, c, 400, COLOR_YELLOW);
                bmp_printf(FONT_SMALL, c, 385, common_addresses[i].name);
            }

            for (int i = 0; i < 32; i++)
            {
                int a = edmac_get_address(i);
                if (a>0 && a<0x7FFFFFFF)
                {
                    int c = MEMORY_MAP_ADDRESS_TO_INDEX(a);
                    draw_line(c, 410, c, 420, COLOR_YELLOW);
                    int msg = i < 10 ? '0'+i : 'a'+i;  /* extended hex to fit in the single character */
                    bmp_printf(FONT_SMALL | FONT_ALIGN_CENTER, c, 415, "%s", (char*) &msg);
                }
            }
            break;

        case 6: // srm job
            MENU_SET_VALUE("%d" SYM_TIMES "%s", srm_num_buffers, format_memory_size(srm_buffer_size));
            guess_needed = 1;
            break;

        case 7: // autoexec size
        {
            extern uint32_t ml_reserved_mem;
            extern uint32_t ml_used_mem;

            if (ABS(ml_used_mem - ml_reserved_mem) < 1024)
            {
                MENU_SET_VALUE("%s", format_memory_size(ml_used_mem));
            }
            else
            {
                MENU_SET_VALUE("%s of ",format_memory_size(ml_used_mem));
                MENU_APPEND_VALUE("%s", format_memory_size(ml_reserved_mem));
            }
            
            if (ml_reserved_mem < ml_used_mem)
            {
                MENU_SET_WARNING(MENU_WARN_ADVICE, "ML uses too much memory!!");
            }

            break;
        }
    }

    if (guess_needed && !guess_mem_running)
    {
        if (MALLOC_FREE_MEMORY < GUESS_MEM_MIN_HEADROOM)
        {
            MENU_SET_WARNING(MENU_WARN_ADVICE,
                "Not enough malloc headroom to probe; unload modules and reopen.");
        }
        else
        {
            /* check this once every 20 seconds (not more often) */
            static int aux = INT_MIN;
            if (should_run_polling_action(20000, &aux))
            {
                guess_mem_running = 1;
                guess_free_mem();
            }
        }
    }

    if (guess_mem_running)
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Trying to guess how much RAM we have...");
    else
        MENU_SET_HELP("GREEN=shoot, CYAN=srm, BLUE=maybe free, RED=maybe used.");
#endif
}

static MENU_UPDATE_FUNC(mem_pool_display)
{
    int index = (int) entry->priv;
    if (index < 0 || index >= COUNT(allocators))
    {
        /* invalid, do not display */
        entry->shidden = 1;
        return;
    }
    
    MENU_SET_NAME(allocators[index].name);

    int used = allocators[index].mem_used;
    int free_space = allocators[index].get_free_space ? allocators[index].get_free_space() : -1;

    if (free_space > 0)
    {
        MENU_SET_VALUE("%s", format_memory_size(free_space));
        MENU_APPEND_VALUE(", %s used", format_memory_size(used));
        MENU_SET_HELP("Free & used memory from %s. %d blocks allocated.", allocators[index].name, allocators[index].num_blocks);
    }
    else
    {
        MENU_SET_VALUE("%s used", format_memory_size(used));
        MENU_SET_HELP("Memory used from %s. %d blocks allocated.", allocators[index].name, allocators[index].num_blocks);
    }
    
    if (allocators[index].get_max_region)
    {
        MENU_SET_WARNING(MENU_WARN_INFO, "Max region: %s.", format_memory_size(allocators[index].get_max_region()));
    }
    else
    {
        MENU_SET_WARNING(MENU_WARN_ADVICE, "This allocator does not implement get_max_region.");
    }
    
    if (free_space > 0 && free_space < allocators[index].preferred_free_space)
    {
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Would be nice to have at least %s free here.", format_memory_size(allocators[index].preferred_free_space));
    }
}

static MENU_UPDATE_FUNC(mem_error_display)
{
    boot_log_flush();

    if (strlen(last_error_msg) == 0)
    {
        /* no error caught yet? do a quick check of all allocated stuff */
        /* this will fill last_error strings if there's any error */
        memcheck_get_failed();
    }
    
    if (strlen(last_error_msg))
    {
        MENU_SET_NAME("Memory Error");
        MENU_SET_VALUE("%s", last_error_msg_short);
        /* The menu buffer keeps 100 characters, so the boot log carries the
         * full report; the first fields are the identifying ones. */
        MENU_SET_WARNING(MENU_WARN_ADVICE, "%s", last_error_msg);
        MENU_SET_ICON(MNI_RECORD, 0); /* red dot */
        return;
    }

    if (memcheck_untracked_blocks || memcheck_reclaimed_entries ||
        memcheck_refused_frees)
    {
        MENU_SET_WARNING(MENU_WARN_INFO,
            "Tracking: %d untracked, %d reclaimed. Refused frees: %d (%s).",
            memcheck_untracked_blocks, memcheck_reclaimed_entries,
            memcheck_refused_frees,
            format_memory_size(memcheck_refused_bytes));
    }
}

static int total_ram_detailed = 0;

static MENU_UPDATE_FUNC(mem_total_display)
{
    if (total_ram_detailed && info->can_custom_draw && entry->selected)
    {
        info->custom_drawing = CUSTOM_DRAW_THIS_MENU;
        bmp_fill(COLOR_BLACK, 0, 0, 720, 480);

        bmp_printf(FONT_LARGE, 10, 10, "Allocated memory");
        int x = 10;
        int y = 50;

        int small_blocks = 0;
        int small_blocks_size = 0;
        for(int buf_pos = 0; buf_pos < MEMCHECK_ENTRIES; buf_pos++)
        {
            unsigned int raw = memcheck_entries[buf_pos].ptr;
            void* ptr = (void*) raw;

            /* PTR_INVALID is a tombstone for a block that failed a check, not
             * a pointer; never dereference it. */
            if (!ptr || raw == (unsigned int)PTR_INVALID) continue;
            
            int size = ((struct memcheck_hdr *)ptr)->length;
            int flags = ((struct memcheck_hdr *)ptr)->flags;
            int allocator = ((struct memcheck_hdr *)ptr)->allocator;
            
            if (size < 32768 || y > 300)
            {
                small_blocks++;
                small_blocks_size += size;
                continue;
            }

            char* file = (char*)memcheck_entries[buf_pos].file;
            int line = memcheck_entries[buf_pos].line;
            char* task_name = (char*)memcheck_entries[buf_pos].task_name;
            char* allocator_name = (char*) mem_allocator_name(allocator);
            if (!file) file = (char*)"untracked";
            if (!task_name) task_name = (char*)"?";
            bmp_printf(FONT_MED, x, y, "%s%s", memcheck_entries[buf_pos].failed ? "[FAIL] " : "", format_memory_size_and_flags(size, flags));
            bmp_printf(FONT_MED, 180, y, "%s:%d task %s", file, line, task_name);
            bmp_printf(FONT_MED | FONT_ALIGN_RIGHT, 710, y, allocator_name);
            y += font_med.height;
        }

        int total_blocks = 0;
        int total_alloc = 0;
        for (int a = 0; a < COUNT(allocators); a++)
        {
            total_blocks += allocators[a].num_blocks;
            total_alloc += allocators[a].mem_used;
        }

        char msg[256] = "";
        STR_APPEND(msg, "%d tracked small blocks (%s), ", small_blocks, format_memory_size(small_blocks_size));
        STR_APPEND(msg, "%d total (%s), ", total_blocks, format_memory_size(total_alloc));
        STR_APPEND(msg, "\noverhead %s (dynamic)", format_memory_size(total_blocks * 2 * MEM_SEC_ZONE));
        STR_APPEND(msg, " + %s (fixed)", format_memory_size(sizeof(memcheck_entries)));
        STR_APPEND(msg, " + %s (history)", format_memory_size(sizeof(history)));

        bmp_printf(FONT_MED, x, y, msg);
        y += font_med.height * 2;
        
        /* show history */
        
        int first_index = history_index + 1;
        while (history[first_index] == 0)
            first_index = MOD(first_index + 1, HISTORY_ENTRIES);
        
        int peak_y = y+10;
        int peak = alloc_total_peak_with_memcheck / 1024;
        int maxh = 480 - peak_y;
        bmp_fill(COLOR_GRAY(20), 0, 480-maxh, 720, maxh);
        for (int i = first_index; i != history_index; i = MOD(i+1, HISTORY_ENTRIES))
        {
            int x = 720 * MOD(i - first_index, HISTORY_ENTRIES) / HISTORY_ENTRIES;
            int x2 = 720 * MOD(i + 1 - first_index, HISTORY_ENTRIES) / HISTORY_ENTRIES;
            int h = MIN((uint64_t)history[i] * maxh / peak, maxh);
            y = 480 - h;
            int w = x2 - x;
            bmp_fill(h == maxh ? COLOR_RED : COLOR_BLUE, x, y, w, h);
        }

        bmp_printf(FONT_MED, 10, peak_y, "%s", format_memory_size(alloc_total_peak_with_memcheck));
        bmp_printf(FONT_MED, 650, MAX(y-20, peak_y), "%s", format_memory_size(alloc_total_with_memcheck));
    }
    else
    {
        total_ram_detailed = 0;
        MENU_SET_VALUE("%s", format_memory_size(alloc_total_with_memcheck));
        MENU_APPEND_VALUE(", peak %s", format_memory_size(alloc_total_peak_with_memcheck));
        int ovh = (alloc_total_with_memcheck + sizeof(memcheck_entries) - alloc_total) * 1000 / alloc_total;
        MENU_SET_WARNING(MENU_WARN_INFO, "Memcheck overhead: %d.%d%%.", ovh/10, ovh%10, 0);
    }
}


static struct menu_entry mem_menus[] = {
#if defined(CONFIG_VXWORKS) && !defined(CONFIG_40D) && !defined(CONFIG_450D)
    {
        .name = "Free Memory",
        .update = meminfo_display,
        .icon_type = IT_ALWAYS_ON,
        .help = "Free memory, shared between ML and Canon firmware.",
    },
};
#else // dryos
    {
        .name = "Free Memory",
        .update = meminfo_display,
        .select = menu_open_submenu,
        .help = "Free memory, shared between ML and Canon firmware.",
        .help2 = "Press SET for detailed info.",
        .submenu_width = 710,
        .children =  (struct menu_entry[]) {
            {
                .name = "Allocated RAM",
                .update = mem_total_display,
                .priv = &total_ram_detailed,
                .max = 1,
                .help = "Total memory allocated by ML. Press SET for detailed info.",
                .icon_type = IT_ALWAYS_ON,
            },
            {
                .name = allocators[0].name,
                .icon_type = IT_ALWAYS_ON,
                .priv = (int*)0,
                .update = mem_pool_display,
            },
            {
                .name = allocators[1].name,
                .icon_type = IT_ALWAYS_ON,
                .priv = (int*)1,
                .update = mem_pool_display,
            },
            {
                .name = allocators[2].name,
                .icon_type = IT_ALWAYS_ON,
                .priv = (int*)2,
                .update = mem_pool_display,
            },
            {
#ifdef CONFIG_VXWORKS
                .name = "stack free",
                .help = "Free stack in the current task (VxWorks TCB).",
#else
                .name = "stack space",
                .help = "Free memory available as stack space for user tasks.",
#endif
                .icon_type = IT_ALWAYS_ON,
                .priv = (int*)3,
                .update = meminfo_display,
            },
            {
                .name = "shoot contig",
                .icon_type = IT_ALWAYS_ON,
                .priv = (int*)4,
                .update = meminfo_display,
                .help = "Largest contiguous block from shoot memory.",
            },
            {
                .name = "shoot total",
                .icon_type = IT_ALWAYS_ON,
                .priv = (int*)5,
                .update = meminfo_display,
                .help = "Largest fragmented block from shoot memory.",
            },
            {
                .name = "SRM job total",
                .icon_type = IT_ALWAYS_ON,
                .priv = (int*)6,
                .update = meminfo_display,
                .help = "Free memory from SRM_AllocateMemoryResourceFor1stJob.",
            },
            {
                .name = "AUTOEXEC.BIN",
                .icon_type = IT_ALWAYS_ON,
                .priv = (int*)7,
                .update = meminfo_display,
                .help = "Memory reserved statically at startup for ML binary.",
            },
            MENU_EOL
        },
    },
};
#endif

void mem_menu_init()
{
    menu_add("Debug", mem_menus, COUNT(mem_menus));
    //~ console_show();
}

#endif // FEATURE_SHOW_FREE_MEMORY
