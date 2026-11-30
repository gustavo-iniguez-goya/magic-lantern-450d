# 450D memory corruption investigation: memcheck and the DMA cache alias

Status: **mechanism identified from hardware logs; one confirmation step
pending.**  Diagnostic tooling is in the tree and documented here.  The version
that matters for false reports is now applied (9.1); the cleaner long-term
rewrite is staged (section 9).

Scope: why this port intermittently reports `underflow`/`overflow` from
`Debug -> Free Memory` and from the boot trace, with no
reproducible writer, and why those reports are random across boots with the
same module set.

The short answer: `src/mem.c` writes its own header and guard bytes through
one cache alias of a `MEM_DMA` block and reads them through the other.  On
this VxWorks camera the two views differ while the header line is dirty in the
write-back D-cache, so the free reads the previous contents of that DRAM.  The
"corruption" is stale DRAM, not a wild write.

---

## 1. Symptoms

- Intermittent `WARNING: underflow,overflow` in `Debug -> Free Memory`.
- The matching `BOOT.LOG` line names no usable origin (`unk:0`, `unk(8.3MB)`).
- Frequency is independent of the module set and of boot count; the same set
  may pass five boots and fail once.
- Every report is followed by a silently leaked block: `memcheck_free()`
  refuses to return a block that failed its check.
- Separate, still open: occasional stop between `Loading modules...` and
  `Modules loaded`.  That is a different problem; only the loader tracing was
  improved here.

## 2. Report format

`src/mem.c` prints one line per first corruption, to the red status strip
(short form) and to `BOOT.LOG` via `boot_log_mem_error()`.  Before this work
the line carried only `[failed_pos/len]` and the origin, and an untracked block
degenerated to `unk:0`.  It now carries everything needed to identify the
block and the moment:

```text
mem: underflow ptr=10848320 low alias=cache alloc-by config.c:609 module_task,
found by config.c:616 module_task, alloc=AllocateMemory(1) len=10240(10kB|TMP|DMA)
id=tracked 36 head=+16 over=+0 mfree=669440 hdr=8482d4,848344,24,0
```

This example is the *expected* shape from the current diagnostic build (the
`alias=` field and the recovered origin).  The report observed before those
fields existed is quoted verbatim in 3.2.

Field reference is in `platform/450D.110/docs/PITFALLS.md` section 15A.1.  The two important ones
for this investigation:

- `ptr` - block base (the memcheck header, not the user pointer).
- `alias` - which cache view carried a valid header: `same`, `both`, `cache`
  (uncached view stale, cached view has the header), `cache-old`, `bad`.

## 3. Decoding the reports

### 3.1 Report A (before the magic word existed)

```text
mem: underflow,overflow[8684315/8684300] unk(8.3MB) at unk:0, task tmenu_redr.
```

- `8684300 = 0x8481CC`: not a buffer size (not divisible by 3, not a JPEG or
  DNG geometry) - a pointer-shaped value in the `0x848xxx` heap page.
- `id` read as `0xFFFFFFFF`, i.e. `UNTRACKED`, which is why no `ID error` was
  printed and no origin was available: leftover DRAM.
- Both guards failed, including the trailing one at `length + 15`.
- `task tmenu_redr` is only the task that ran the menu update, not the owner.

### 3.2 Report B (with the magic word and both call sites)

```text
mem: underflow ptr=10848320 ? alloc-by unk:0 ?, found by ../../src/config.c:616
tmodule_ta, alloc=unk(33492) len=8684356(?) id=stale 36 head=+16 over=+0
mfree=669440 hdr=8482d4,848344,24,0
```

- `found by config.c:616` is `fio_free(msg)` in `module_config_load()`;
  `msg` is `fio_malloc(CONFIG_FILE_MAX_SIZE)` = 10240 bytes at line 609, freed
  seven lines later.
- `ptr = 0x10848320` is the **uncacheable** alias of physical `0x00848320`
  (`CONFIG_VXWORKS` -> `UNCACHEABLE(x) = x | 0x10000000`).
- The four header words are not a header: `w0=0x008482d4`, `w1=0x00848344`,
  `w2=0x00000024`, `w3=0`.  Note `w1 - ptr = 0x24 = w2`, and both pointers are
  in the same page: this is a leftover allocator/free-list entry
  (`{next, prev, size, 0}`), i.e. the block's DRAM contents from before it was
  allocated.

## 4. Mechanism

### 4.1 Allocation

`fio_malloc(len)` is `__mem_malloc(len, MEM_TEMPORARY | MEM_DMA, ...)`
(`src/mem.h`).  For `MEM_DMA`, `memcheck_malloc()` calls the allocator's
`malloc_dma` (AllocateMemory -> `_alloc_dma_memory`, `0xFFD12088`) and gets a
**cacheable** pointer `P` (here `0x00848320`).  It then

- fills the two 16-byte reserved zones with `0xA5`,
- writes `allocator`, `flags`, `length`, `id`, `magic` at `P`,
- returns `P + 16`.

All of that goes through the cacheable alias, so the 32-byte line holding the
header is dirty in the write-back D-cache.

`__mem_malloc()` then hands the caller `UNCACHEABLE(P + 16)` = `0x10848330`,
because the flags contain `MEM_DMA`.  Everything the caller writes - the
config text, and any DMA - goes straight to DRAM, bypassing the cache.

`uncacheable_flag` in the header is computed as
`(P == UNCACHEABLE(P))`, which is false here: the allocator returned the
cacheable alias.  So the free path will also normalise the other way.

### 4.2 Free

`fio_free()` -> `__mem_free_at(msg, __FILE__, __LINE__)`:

- `ptr = (unsigned int)msg - 16` = `0x10848320` (the caller's alias),
- `hdr->magic` is read **uncached**,
- the header write from 4.1 is still in the dirty cache line and was never
  written back,
- so the read returns the previous DRAM contents: `8482d4,848344,24,0`,
- the magic check fails, the block is reported and deliberately not freed.

Before the magic word existed, the same read produced
`allocator=0x82d4` (`unk`), `flags=0x0084`, `length=0x848344`; the stale
`flags` sometimes had bit 15 set, which made the guard check run through the
uncached alias as well and report both guards as damaged (Report A).

### 4.3 Why it is random

Nothing invalidates or cleans the header line between allocation and free.
The failure only appears when that 32-byte line survives in the cache for the
whole lifetime of the block.  Any other cache activity in between evicts it,
writes the header to DRAM, and the free looks perfectly healthy.

The shorter the block's lifetime and the less cached traffic in between, the
more likely the failure.  That is why the same module set passes five boots
and fails once.

### 4.4 Why `module_config_load()` is the usual victim

`module_config_load()` allocates a 10 KB payload buffer, builds a text payload
into it through the **uncached** alias (no cache traffic at all), computes a
hash, and frees it microseconds later.  The measured trace:

```text
[14685] config ML/SETTINGS/doom.cfg      <- module_config_load()
[15180] config ML/SETTINGS/stacker.cfg   <- 8 chances per boot
[15699] init doom
[16905] mem: underflow ...               <- first boot_log_flush() after this
```

The error is recorded during the config loop and only appears at the first
`boot_log_flush()` (after the first module init), which is why it looks like
an init-time fault.  The periodic `mem_scan` cannot see it either: the block
is alive for too short a time.

### 4.5 Side effect: a leak per report

`memcheck_free()` returns without freeing when the check fails, so the block
stays allocated until power-off.  Each `module_config_load()` that trips this
leaks 10 KB, with eight config loads per boot, plus whatever else goes through
`fio_malloc`.  `Debug -> Free Memory` now reports refused frees and the leaked
byte count.

## 5. Why this port exposes it

The defect is in upstream memcheck, not in 450D-specific code: the reference
copy in `src/mem(2).c` has the same four steps (`malloc_dma` at line 617,
`ptr + MEM_SEC_ZONE` at 661, `UNCACHEABLE(ptr)` at 889, reading the header from
the mangled pointer at 910-912).  What makes it fire here:

| ingredient | this port | other ports |
|---|---|---|
| alias bit | `0x10000000` (VxWorks) | `0x40000000` (DryOS) |
| `malloc_dma` for `AllocateMemory` | `_alloc_dma_memory` returns a **cacheable** pointer | port dependent |
| which pool wins for a 10 KB `fio_malloc` | `AllocateMemory` (cacheable `malloc_dma`) | often `shoot_malloc` |
| D-cache policy | write-back (see `ml_dma_commit()`), short alloc/free windows | same |
| heap pressure | ~1.19 MB `malloc` free; the 10 KB leaks matter | larger |

Only 450D and 40D define `CONFIG_VXWORKS` here; the other 11 platform
directories are DryOS, but `UNCACHEABLE()` is an abstraction on all of them, so
the same bug class is possible wherever `malloc_dma` returns a cacheable
pointer.

Port-specific detail, separate from the alias issue: `MEM_SEC_ZONE` is 16 here
and 32 upstream, so the header line also contains the first 16 bytes of user
data.  If a tail or `cache-old` artifact survives the alias fix, the next lever
is a line-private zone (section 9).

## 6. Diagnostics added

- Header magic (`MEMCHECK_MAGIC`, bytes 12..15).  The free path refuses to
  trust `allocator`/`flags` when it does not match, instead of selecting a free
  function from garbage.
- Both-alias check with `alias=` in the report (section 2).  This is the
  decisive field for this investigation.
- Origin recovery: if the `id` field is garbage or stale, the tracking entry
  that points at the block is searched for (physical address compare) and the
  origin is reported as `id=found N`.
- `memcheck_get_failed()` skips `PTR_INVALID` tombstones; reading them as
  pointers turned one failure into permanent `unk(...) at unk:0` reports.
- Table 256 -> 512 entries (`FEATURE_MEMCHECK_SWEEP`; 256 otherwise), and a
  full table reclaims an invalidated slot instead of marking new blocks
  `UNTRACKED` (which is why Report A had no origin).
- Low-priority `mem_scan` task (`FEATURE_MEMCHECK_SWEEP`): checks every live
  block's guards every `mem.sweep` ms (default 1000, `0` disables), starting
  3 s after boot, and stops after the first corruption.  It timestamps the
  first event in `BOOT.LOG` even when nobody opens `Debug -> Free Memory`; the
  timestamp is what separates a boot-time corruption from a later one.
- Refused-free/leak counters in `Debug -> Free Memory`.
- Report fields: address, region, alias, allocation site + task, free site +
  task, allocator + index, length + flags, id state, head/over offsets,
  `MALLOC_FREE_MEMORY`, and the four raw header words.
- Boot trace: every `%u` replaced with `(int)` + `%d` (Canon `vsnprintf` has no
  `%u`, so every line previously read `[u] ... u`); boot context line with
  `bss_end`, `ml_used`, `mfree`; relocate buffer address and owning allocator;
  `LOADING.LCK` written before its trace line, plus an `initdone <name>` stage.

## 7. Diffs

Paths are relative to the repository root.  `src/mem.c` is presented as
semantic hunks because its memcheck section was rewritten in place; the file
itself is authoritative.  The other files are complete unified diffs against
their state before this work.

### 7.1 `src/mem.c`

Header structure and table:

```diff
-#define MEMCHECK_ENTRIES 256
+#ifdef FEATURE_MEMCHECK_SWEEP
+#define MEMCHECK_ENTRIES 512    /* diagnostics build: keep more block origins */
+#else
+#define MEMCHECK_ENTRIES 256
+#endif

 #define JUST_FREED 0xF12EEEED   /* FREEED */
 #define UNTRACKED 0xFFFFFFFF
+
+/* Stored in the last word of the reserved head zone.  If it does not match,
+ * allocator/flags/length cannot be trusted ... */
+#define MEMCHECK_MAGIC 0x4D4C4D43u  /* "MLMC" */

 struct memcheck_hdr
 {
     uint16_t allocator;
     uint16_t flags;
     unsigned int length;
     unsigned int id;
+    unsigned int magic;     /* occupies bytes 12..15 of the head zone */
 };
+
+/* The header must fit entirely in the reserved head zone. */
+typedef char memcheck_hdr_fits[(MEM_SEC_ZONE >= sizeof(struct memcheck_hdr)) ? 1 : -1];

 static struct memcheck_entry memcheck_entries[MEMCHECK_ENTRIES];
 static unsigned int memcheck_bufpos = 0;

+static int memcheck_untracked_blocks = 0;
+static int memcheck_reclaimed_entries = 0;
+static int memcheck_refused_frees = 0;
+static unsigned int memcheck_refused_bytes = 0;
+
 static volatile int last_error = 0;
+static int last_error_reported = 0;
+static volatile int memcheck_defer_report = 0;
 static char last_error_msg_short[20] = "";
-static char last_error_msg[100] = "";
+static char last_error_msg[320] = "";
+
+#ifdef FEATURE_MEMCHECK_SWEEP
+static CONFIG_INT("mem.sweep", mem_sweep_ms, 1000);
+#endif
```

Allocation writes the magic:

```diff
     ((struct memcheck_hdr *)ptr)->length = len;
     ((struct memcheck_hdr *)ptr)->allocator = allocator_index;
     ((struct memcheck_hdr *)ptr)->flags = flags | uncacheable_flag;
+    ((struct memcheck_hdr *)ptr)->magic = MEMCHECK_MAGIC;

     memcheck_add(ptr, file, line);
```

Free: carry the call site and account for refused frees.

```diff
-static void memcheck_free( void * buf, int allocator_index, unsigned int flags)
+static void memcheck_free( void * buf, int allocator_index, unsigned int flags,
+                           const char* free_file, unsigned int free_line)
 {
     unsigned int ptr = ((unsigned int)buf - MEM_SEC_ZONE);

-    int failed = memcheck_check(ptr, 0xFFFFFFFF);
+    int failed = memcheck_check(ptr, 0xFFFFFFFF, free_file, free_line);

     memcheck_remove(ptr, failed);

     /* if there are errors, do not free this block */
     if (failed)
     {
+        memcheck_refused_frees++;
+        if (((struct memcheck_hdr *)ptr)->magic == MEMCHECK_MAGIC)
+            memcheck_refused_bytes += ((struct memcheck_hdr *)ptr)->length + 2 * MEM_SEC_ZONE;
         return;
     }
```

`__mem_free()` becomes `__mem_free_at()`; the old symbol remains as a
compatibility wrapper for already-built modules and for `lua`/`doom` shims:

```diff
-void __mem_free(void* buf)
+void __mem_free_at(void* buf, const char* file, unsigned int line)
 {
     if (!buf) return;

     take_semaphore(mem_sem, 0);

+    file = file ? file_name_without_path(file) : 0;
+
     unsigned int ptr = (unsigned int)buf - MEM_SEC_ZONE;
+    struct memcheck_hdr * hdr = (struct memcheck_hdr *)ptr;
+    int allocator_index = hdr->allocator;
+    unsigned int flags = hdr->flags;
+
+    /* Validate the header before trusting allocator/flags: a destroyed header
+     * used to select the free function from garbage. */
+    if (hdr->magic != MEMCHECK_MAGIC)
+    {
+        memcheck_check(ptr, 0xFFFFFFFF, file, line);
+        memcheck_refused_frees++;
+        give_semaphore(mem_sem);
+        return;
+    }

-    int allocator_index = ((struct memcheck_hdr *)ptr)->allocator;
-    unsigned int flags = ((struct memcheck_hdr *)ptr)->flags;
-
     buf = (flags & UNCACHEABLE_FLAG) ? UNCACHEABLE(buf) : CACHEABLE(buf);

     if (allocator_index >= 0 && allocator_index < COUNT(allocators))
     {
-        memcheck_free(buf, allocator_index, flags);
+        memcheck_free(buf, allocator_index, flags, file, line);
     }
+    else
+    {
+        /* never call a free function through an out-of-range index */
+        memcheck_check(ptr, 0xFFFFFFFF, file, line);
+        memcheck_refused_frees++;
+    }
 }
+
+/* compatibility wrapper for direct __mem_free() callers, call site unknown */
+void __mem_free(void* buf) { __mem_free_at(buf, "?", 0); }
+
+/* diagnostics: allocator that owns a live pointer, or "?" */
+const char* mem_block_allocator_name(void* ptr);
```

`memcheck_check()` is rewritten.  Its signature, the new helpers and the
decisive alias logic:

```c
/* New helpers: region label, allocator name, physical-address compare, and
 * separated head/tail guard checks. */
static const char* mem_region_name(unsigned int ptr);      /* masks |0x10000000 */
static const char* mem_allocator_name(unsigned int allocator);
static int mem_same_block(unsigned int a, unsigned int b); /* CACHEABLE() compare */
static unsigned int memcheck_head_bad(unsigned char* base, unsigned int* where);
static unsigned int memcheck_tail_bad(unsigned char* base, unsigned int len,
                                      unsigned int* over);

static unsigned int memcheck_check(unsigned int ptr, unsigned int entry,
                                   const char* free_file, unsigned int free_line)
{
    ...
    /* The header is written through whichever alias the allocator returned,
     * but the caller holds the uncacheable alias for MEM_DMA blocks ... */
    unsigned int ptr_c = (unsigned int)CACHEABLE((void*)ptr);
    int have_alias = (ptr_c != ptr);

    memcheck_head_bad((unsigned char*)hdr_u, &head_u);
    memcheck_head_bad((unsigned char*)hdr_c, &head_c);

    if ((head_u & 2) && !(head_c & 2))
    {
        hdr = hdr_c;            /* uncached view stale, cached view has it */
        alias = "cache";
        failed |= 2;
    }
    else if (head_u & 2)
    {
        alias = "bad";          /* neither view has a header */
        failed |= 2;
    }
    ...
    /* tail guard: check through the header's alias, re-check the other alias
     * when it fails, so a dirty guard line is not reported as an overflow */
```

Report message:

```diff
-        snprintf(last_error_msg, sizeof(last_error_msg),
-            "%s[%d/%d] %s(%s) at %s:%d, task %s.",
-            err_flags, index_err ? failed_pos - MEM_SEC_ZONE : 0,
-            index_err ? size : 0, allocator_name,
-            format_memory_size_and_flags(size, flags), file, line, task_name);
+        snprintf(last_error_msg, sizeof(last_error_msg),
+            "%s ptr=%x %s alias=%s alloc-by %s:%d %s, found by %s:%d %s, "
+            "alloc=%s(%d) len=%d(%s) id=%s head=+%d over=+%d mfree=%d "
+            "hdr=%x,%x,%x,%x",
+            err_flags, ptr, mem_region_name(ptr), alias,
+            file, line, task_name, free_file ? free_file : "?", (int)free_line,
+            get_current_task_name() ? get_current_task_name() : "?",
+            mem_allocator_name(allocator), allocator, size, size_str, id_str,
+            (int)failed_head, (int)failed_over, (int)MALLOC_FREE_MEMORY,
+            w0, w1, w2, w3);
```

Frontier checks and the sweep:

```diff
 static unsigned int memcheck_get_failed()
 {
     for(buf_pos = 0; buf_pos < MEMCHECK_ENTRIES; buf_pos++)
     {
-        if(memcheck_entries[buf_pos].ptr)
+        unsigned int ptr = memcheck_entries[buf_pos].ptr;
+        /* PTR_INVALID is a tombstone, not a pointer */
+        if(!ptr || ptr == (unsigned int)PTR_INVALID)
+            continue;
+
+        memcheck_check(ptr, buf_pos, 0, 0);
-        memcheck_check(memcheck_entries[buf_pos].ptr, buf_pos);
...
+
+/* Port-gated: the periodic sweep costs a task and a 1 Hz mem_sem hold. */
+#ifdef FEATURE_MEMCHECK_SWEEP
+static void memcheck_scan(void);       /* holds mem_sem, stops at first error */
+static void memcheck_scan_task(void* unused);
+TASK_CREATE("mem_scan", memcheck_scan_task, 0, 0x1e, 0x2000);
+#endif
```

Table-full handling in `memcheck_add()`:

```diff
         if(--tries <= 0)
         {
-            ((struct memcheck_hdr *)ptr)->id = UNTRACKED;
-            sei(state);
-            return;
+            /* Reclaim a slot invalidated by an earlier failed check instead of
+             * losing the origin of every new block. */
+            int reclaimed = -1;
+            for (int i = 0; i < MEMCHECK_ENTRIES; i++)
+                if (memcheck_entries[i].ptr == (unsigned int)PTR_INVALID)
+                { reclaimed = i; break; }
+
+            if (reclaimed >= 0)
+            {
+                memcheck_bufpos = reclaimed;
+                memcheck_reclaimed_entries++;
+                break;
+            }
+
+            ((struct memcheck_hdr *)ptr)->id = UNTRACKED;
+            memcheck_untracked_blocks++;
+            sei(state);
+            return;
         }
```

`memcheck_remove()` no longer asserts on a destroyed id; it invalidates any
entry that still points at the block and leaves the block allocated.

Menu: skip tombstones, bounds-check the allocator, and report counters:

```diff
-            void* ptr = (void*) memcheck_entries[buf_pos].ptr;
-            if (!ptr) continue;
+            unsigned int raw = memcheck_entries[buf_pos].ptr;
+            void* ptr = (void*) raw;
+            if (!ptr || raw == (unsigned int)PTR_INVALID) continue;
...
-            char* allocator_name = allocators[allocator].name;
+            char* allocator_name = (char*) mem_allocator_name(allocator);
...
-        MENU_SET_VALUE(last_error_msg_short);
-        MENU_SET_WARNING(MENU_WARN_ADVICE, last_error_msg);
+        MENU_SET_VALUE("%s", last_error_msg_short);
+        MENU_SET_WARNING(MENU_WARN_ADVICE, "%s", last_error_msg);
+    }
+
+    if (memcheck_untracked_blocks || memcheck_reclaimed_entries ||
+        memcheck_refused_frees)
+    {
+        MENU_SET_WARNING(MENU_WARN_INFO,
+            "Tracking: %d untracked, %d reclaimed. Refused frees: %d (%s).",
+            memcheck_untracked_blocks, memcheck_reclaimed_entries,
+            memcheck_refused_frees, format_memory_size(memcheck_refused_bytes));
     }
```

Portability of the diagnostic helpers (no hardcoded platform addresses, no
alias assumption):

```diff
+extern uint32_t _text_start[], _bss_end[];   /* already used by boot-hack.c */
+
 static const char* mem_region_name(unsigned int ptr)
 {
-    unsigned int p = ptr & ~0x10000000u;
+    unsigned int p = (unsigned int)CACHEABLE((void*)ptr);
+
+    if (p >= (unsigned int)_text_start && p < (unsigned int)_bss_end)
+        return "mlram";

-    if (p < 0x00980000) return "low";
-    if (p < 0x00A00000) return "mlram";
+#ifdef CONFIG_450D
+    if (p < 0x00980000) return "low";
     if (p >= 0x07000000 && p < 0x08000000) return "shoot";
     if (p >= 0x05000000 && p < 0x06000000) return "srm";
-    return "?";
+#endif
+
+    return "ram";
 }
+
+/* range check on the cacheable address: on DryOS ports a DMA pointer is the
+ * |0x40000000 alias, which a raw range test would reject and leak */
+    if (!IS_ML_PTR(CACHEABLE((void*)ptr)))
```

### 7.2 `src/mem.h`

```diff
--- a/src/mem.h
+++ b/src/mem.h
@@ -18,6 +18,10 @@
 /* not to be called directly (only via macros) */
 extern void * __mem_malloc( size_t len, unsigned int flags, const char *file, unsigned int line);
 extern void __mem_free( void * buf);
+extern void __mem_free_at( void * buf, const char *file, unsigned int line);
+
+/* diagnostics only: name of the allocator that owns an ML pointer, or "?" */
+extern const char* mem_block_allocator_name(void* ptr);
 
 /* flags */
 #define MEM_DMA       1 /* require uncacheable (DMA) memory (e.g. for file I/O) */
@@ -31,7 +35,14 @@
 #ifndef NO_MALLOC_REDIRECT
 
 #define malloc(len)         __mem_malloc(len, 0, __FILE__, __LINE__)
+#ifdef MODULE
+/* Modules keep the short form: passing __FILE__/__LINE__ to free() costs about
+ * 1.7 KB per module in the relocate block, which is exactly the budget this
+ * port does not have (PITFALLS 15.8).  Their allocation site is still recorded. */
 #define free(buf)           __mem_free(buf)
+#else
+#define free(buf)           __mem_free_at(buf, __FILE__, __LINE__)
+#endif
 
 #define AllocateMemory      please use malloc
 #define FreeMemory          please use free
```

### 7.3 `src/boot-log.c`

```diff
--- a/src/boot-log.c
+++ b/src/boot-log.c
@@ -21,7 +21,7 @@
 #define BOOT_LOG_OLD        "B:/ML/LOGS/BOOT.OLD"
 #define BOOT_LOG_FALLBACK   "ML/BOOT.LOG"
 #define BOOT_LOG_FALLBACK2  "B:/BOOT.LOG"
-#define BOOT_LOG_LINE       192
+#define BOOT_LOG_LINE       384
 #define BOOT_LOG_ROTATE     (128 * 1024)
 
 static CONFIG_INT("debug.bootlog", boot_log_on, 0);
@@ -68,7 +68,7 @@
 
     boot_log_started = 1;
     boot_log_rotate();
-    boot_log("===== boot %u =====", get_ms_clock_value());
+    boot_log("===== boot %d =====", (int)get_ms_clock_value());
 }
 
 void boot_log(const char* fmt, ...)
@@ -82,7 +82,8 @@
         return;
 
     char line[BOOT_LOG_LINE];
-    int n = snprintf(line, sizeof(line), "[%u] ", get_ms_clock_value());
+    /* Canon's vsnprintf has no %u on this port (PITFALLS 4.8), so cast. */
+    int n = snprintf(line, sizeof(line), "[%d] ", (int)get_ms_clock_value());
     if (n < 0 || n >= (int)sizeof(line))
         return;
 
```

### 7.4 `src/module.c`

```diff
--- a/src/module.c
+++ b/src/module.c
@@ -45,20 +45,24 @@
 char *module_lockfile = MODULE_PATH"LOADING.LCK";
 
 /* Last module-loading stage, written into the lock file so the next boot can
- * report it after a freeze.  File I/O only; never call from memcheck. */
+ * report it after a freeze.  File I/O only; never call from memcheck.
+ *
+ * The lock file is written BEFORE the boot-log line: if a card write stalls,
+ * BOOT.LOG keeps the previous line while LOADING.LCK already names the stage
+ * that was being written, which tells an init hang from a trace-write hang. */
 static void module_lock_set(const char* stage)
 {
     if (!stage)
         return;
 
-    boot_log("lock: %s", stage);
-
     FILE* f = FIO_CreateFile(module_lockfile);
-    if (!f)
-        return;
+    if (f)
+    {
+        FIO_WriteFile(f, stage, strlen(stage));
+        FIO_CloseFile(f);
+    }
 
-    FIO_WriteFile(f, stage, strlen(stage));
-    FIO_CloseFile(f);
+    boot_log("lock: %s", stage);
 }
 
 static void module_lock_read(char* out, int size)
@@ -364,14 +368,14 @@
         return;
     }
 
-    boot_log("load all: count=%u", module_cnt);
+    boot_log("load all: count=%d", (int)module_cnt);
     for (uint32_t i = 0; i < module_cnt; i++)
     {
         uint32_t sz = 0;
         FIO_GetFileSize(module_list[i].long_filename, &sz);
-        boot_log("  %s %s %u",
+        boot_log("  %s %s %d",
                  module_list[i].enabled ? "ON" : "off",
-                 module_list[i].filename, sz);
+                 module_list[i].filename, (int)sz);
     }
 
     /* load modules */
@@ -413,8 +417,16 @@
         
         reloc_status = tcc_relocate(state, buf);
         module_code = buf;
+
+        /* The relocate block is a plain malloc: depending on Canon's free
+         * space it can move between the small heap and shoot_malloc, and a
+         * module set that works one boot can fail the next.  Record where it
+         * landed (PITFALLS 15.5/15.8). */
+        boot_log("relocate buf=%x alloc=%s mfree=%d",
+                 (unsigned int)buf, mem_block_allocator_name(buf),
+                 (int)MALLOC_FREE_MEMORY);
     }
-    boot_log("relocate end size=%d status=%d", size, reloc_status);
+    boot_log("relocate end size=%d status=%d", (int)size, (int)reloc_status);
     if(size < 0 || reloc_status < 0)
 #else
     int32_t ret = tcc_relocate(state, TCC_RELOCATE_AUTO);
@@ -540,6 +552,12 @@
             if(module_list[mod].info->init)
             {
                 int err = module_list[mod].info->init();
+                /* Marker written before the trace line: if the boot trace ever
+                 * stalls on the card, LOADING.LCK says the init had already
+                 * returned. */
+                char done[64];
+                snprintf(done, sizeof(done), "initdone %s", module_list[mod].name);
+                module_lock_set(done);
                 boot_log("init done %s err=%d", module_list[mod].name, err);
                 boot_log_flush();
 
```

### 7.5 `platform/450D.110/init.c`

```diff
--- a/platform/450D.110/init.c
+++ b/platform/450D.110/init.c
@@ -116,6 +116,11 @@
 	config_load();
     boot_log_init();
     boot_log("core init: config loaded");
+    /* Fixed context for every boot: ML's top-of-RAM limit is 0xA00000, so keep
+     * an eye on headroom, and record Canon's malloc free space (the relocate
+     * block placement depends on it). */
+    boot_log("core init: bss_end=%x ml_used=%d mfree=%d",
+             (unsigned int)&_bss_end, (int)ml_used_mem, (int)MALLOC_FREE_MEMORY);
     debug_init_stuff();
 	// qprintf("\nHello at QEMU console!\n\n");
     _hold_your_horses = 0; // config read, other overriden tasks may start doing their job
```

### 7.6 `platform/450D.110/features.h` (gating)

```diff
--- a/platform/450D.110/features.h
+++ b/platform/450D.110/features.h
@@ -8,6 +8,14 @@
  * the macro is defined; otherwise they keep their software/BMP fallback. */
 #define FEATURE_ROM_JPEG_ENCODER

+/* Memory-corruption diagnostics: the periodic memcheck guard sweep
+ * ("mem.sweep" config) and the enlarged tracking table.  The memcheck
+ * correctness fixes (header magic, alias-coherent access, origin recovery,
+ * refused-free accounting) are NOT gated: they are correct on every port.
+ * Enabled here because the 450D small heap makes leaked blocks and phantom
+ * reports matter; see docs/investigations/memcheck-leak-bug/README.md. */
+#define FEATURE_MEMCHECK_SWEEP
+
 /** Overlay menu **/
 #define FEATURE_GLOBAL_DRAW
 //~ #define FEATURE_ZEBRA
```

### 7.7 Documentation

- `platform/450D.110/docs/PITFALLS.md` 4.8: added the boot-trace `%u` case to the "known sites".
- `platform/450D.110/docs/PITFALLS.md` 15.2b: report wording updated to `over=+15`.
- `platform/450D.110/docs/PITFALLS.md` 15.10: `LOADING.LCK` ordering, `initdone <name>` stage,
  `%d` rule.
- `platform/450D.110/docs/PITFALLS.md` 15A (new): report fields, magic/safety rules, periodic
  sweep, and the DMA cache-alias trap.

## 8. Build and test protocol

```
export PATH=/home/$HOME/work/tc/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH
make -C platform/450D.110
```

Install `autoexec.bin` and `ML/modules/450D_110.sym` together.  Module `.mo`
files do not need rebuilding: the change is additive, old modules still call
`__mem_free()` and only lose the free call site in reports.

Flags:

- `BOOT.LOG` on the card: enable **Debug -> Boot log** (default Off) or
  `debug.bootlog=1` in `ML/magic.cfg`.
- `mem.sweep=<ms>` - default 1000; `0` disables the guard sweep.

Note: `autoexec.bin` embeds the build timestamp, so its md5 changes on every
rebuild.  Flash the exact file that was hashed.

Successful diagnostic build at the time of writing:

```
autoexec.bin   375968  md5 91cfa6d36b3759204d0e76a85e784c01
450D_110.sym    37025  md5 4060f98985353b8f6cd2a41959ece9a6
_bss_end 0x9EC350 (limit 0xA00000, 79.1 KB headroom)
```

## 9. Fix design (metadata on the caller's alias; staged)

Keep memcheck's metadata on the alias that the caller receives:

1. `memcheck_malloc()`: for `MEM_DMA`, perform the `0xA5` fills, the header and
   the magic **through `UNCACHEABLE(ptr)`**, and return that base + `MEM_SEC_ZONE`,
   so the caller's pointer is the alias the header was written with.  When the
   allocator already returned an uncacheable pointer this is a no-op.
2. `__mem_free_at()` / `memcheck_free()`: keep using `buf - MEM_SEC_ZONE` for
   every header/guard read, and reconstruct the allocator's original pointer
   only for the actual `free`/`free_dma` call from the recorded alias flag.
   Drop the current `CACHEABLE(buf)` normalisation before the check.

This is camera-independent and should be applied unconditionally; an
`#ifdef CONFIG_VXWORKS` guard would leave the latent bug on the 11 DryOS
targets.

Residual risk: a dirty line dirtied by the previous owner of the block can in
principle be evicted over an uncached header write.  If `alias=cache` persists
after the fix, the hardening step is a line-private layout for DMA blocks:
header at `U - 32`, user data 32-byte aligned, tail guard in its own line,
raw pointer stored in the header, at ~96 bytes per DMA block and no cache
maintenance.  `MEM_SEC_ZONE` 16 (this port) vs 32 (upstream) is related: with
16 the header line also contains the first 16 bytes of user data.

### 9.1 Applied: live-header selection (2026-11-21)

Before this, a reused DMA bounce buffer produced a false positive on the
periodic sweep:

```text
ID Error ptr=107b3b38 low alias=both alloc-by rbf_font.c:187
```

`font_read()` allocates and frees its 4 KB bounce buffer three times per font
file at the same address.  The new block's header was in one cache view while
DRAM still held the previous block's header - same magic, same length, old
`id` - and `memcheck_check()` preferred the DRAM view for the fields.  The
guards were intact (no `overflow` flag); only the id was stale.

Applied in `src/mem.c`:

- `memcheck_live_hdr()` returns the header view that names a tracked entry for
  the pointer (falling back to the cacheable view, where the header is written
  for the allocators used here).  It is used for the sweep fields, by
  `memcheck_remove()` for the id, and by `__mem_free_at()` for
  `allocator`/`flags` - so a reused block is no longer freed through the
  previous block's allocator.
- The sweep no longer treats `id != entry` as corruption: the entry index and
  the pointer are authoritative, the id is a hint.  The free path keeps the
  hard checks (out-of-range id; `JUST_FREED` still means double free).
- `memcheck_remove()` compares entries by physical address
  (`mem_same_block()`), so a block is not lost when the caller holds the other
  alias.
- When the two header views differ, the report appends `hdrc=...` so a real
  header overwrite can be told apart from this artifact.

The guard checks are unchanged: the head magic and the DRAM tail still detect
a real overwrite, and the `+512` FIO slack from PITFALLS 15.2b stays in place.
The full rewrite above (metadata on the caller's alias) remains the cleaner
long-term fix; it is still staged.

### 9.2 Applied: 32-byte aligned module relocation payload (2026-11-26)

`module.c` allocated the relocation block with plain `malloc(size)`.  On the
450D that returned `0x07ad50f4` (20 mod 32), so the memcheck header at
`0x07ad50d4` shared its line with the first module data (`pano_status` at
`0x07ad50f4`).  The periodic sweep reported:

```text
mem: ID error ptr=17ad50d4 shoot alias=both
alloc-by module.c:657 tmodule_ta ... len=788278572(?) head=+0 over=+0
```

The loader now allocates `size + 32`, aligns the module image to 32 bytes and
passes that aligned pointer to `tcc_relocate()`.  The header line no longer
contains module data.  The extra 31 bytes are never freed: the relocate block
lives until reboot.  The `relocate buf=... raw=...` boot line shows both
pointers so a future report can confirm the alignment.

### 9.2 Applied: header-line coherency (2026-11-21)

The next boot after 9.1 produced the second half of the same reuse problem:

```text
double free ptr=107b36c0 low alias=both alloc-by rbf_font.c:187
alloc=AllocateMemory(1) len=4608(4.5kB|TMP|DMA) id=found 4 head=+0 over=+0
hdr=80030001,1200,f12eeeed,4d4c4d43
```

Every field is the previous block's header (same allocator, flags, length,
magic); only the id is `JUST_FREED`.  The entry is live (`found 4`), the guards
are intact, and the camera booted normally.  Mechanism:

1. the previous free wrote `JUST_FREED` through the cacheable alias, leaving a
   dirty line;
2. the next allocation wrote its header through the *uncached* alias (this
   block has `UNCACHEABLE_FLAG` set - the raw allocator return is the uncached
   alias), so the dirty line was untouched;
3. the dirty line was evicted later and wrote `JUST_FREED` over the new
   header, so both views agreed on the stale value.

`memcheck_live_hdr()` cannot see this: by the time it looks, both views hold
the clobbered header.  The fix is to make the header writes coherent:

- `memcheck_malloc()` writes the `0xA5` fills and the header through the
  cacheable alias, then cleans and invalidates the 32-byte line(s) of the
  header and of the tail guard (`memcheck_flush_region()`,
  `clean_invalidate_d_cache_line()` = `mcr p15,0,Rd,c7,c14,1`).
- `memcheck_add()` writes `id`/`UNTRACKED` through the same alias.
- `memcheck_remove()` writes `JUST_FREED` through the same alias and flushes
  the header line only (the tail line must keep an overrun's evidence).
- Invalidating (not just cleaning) matters: a cached-clean tail guard would
  let the existing "other view is clean" rescue hide a real DMA overrun.

With the header in DRAM and no dirty line left behind, a reused block cannot
show the previous id or `JUST_FREED`, on either alias.  The line-private layout
mentioned in section 9 (header in its own line) is no longer needed for this
failure mode; the staged full rewrite is still the cleaner shape.

## 10. Gating

`src/mem.c` is shared by all platform directories, so the work is split:

| change | gated? |
|---|---|
| alias-coherent header access (section 9), header magic, validation, origin recovery, `PTR_INVALID` handling, refused-free accounting, `%u` fixes | **no** - correct and cheap on every port |
| `mem_scan` task + `mem.sweep` config | **yes** - `FEATURE_MEMCHECK_SWEEP` in `platform/450D.110/features.h` |
| `MEMCHECK_ENTRIES` 512 (else 256) | **same flag** - +4 KB BSS |
| `mem_region_name()` | not gated after the portability fix below |
| `last_error_msg[320]`, `BOOT_LOG_LINE 384` | not gated (220 B of BSS, stack-only respectively) |

The feature flag is defined only for the 450D; the 11 DryOS platform
directories compile the correctness changes and the short 256-entry table, with
no extra task and no 1 Hz `mem_sem` hold.

Two portability changes ride along, both needed for a shared `src/mem.c`:

- `mem_region_name()` no longer hardcodes 450D addresses.  ML's own image is
  identified from `_text_start`/`_bss_end` (already used by
  `src/boot-hack.c`), the address is normalised with `CACHEABLE()` so both
  aliases classify the same, and the `low`/`shoot`/`srm` bands are applied
  only under `CONFIG_450D`.  Anything else is reported as `ram`.
- the pointer sanity check in the free path tests the **cacheable** address
  (`IS_ML_PTR(CACHEABLE(ptr))`).  On a DryOS port a DMA block reaches
  `__mem_free_at()` as the `|0x40000000` alias, which the raw range test would
  reject and leak with a false "bad ptr" report.

`mem.sweep=0` remains a runtime switch on top of the compile-time gate.

## 11. Loader freeze: the relocate block vs the 64 KB temp buffers

This is the second symptom in this investigation, and it is a different bug
from the alias issue: **memory exhaustion**, not a stale header.

Measured on hardware with the same module set except `tl_video`:

| modules | relocate block | ends at | boot result |
|---|---|---|---|
| 11 | `buf=0x07b1d0fc size=1365296` | `0x07c6a5bc` | loads, 11 configs, modules loaded |
| 12 | `buf=0x07c35114 size=1417040` | `0x07d8f064` | wedges at the **second** `config ML/SETTINGS/*.cfg` |

`tl_video` adds 51,744 bytes to the block; it no longer fits the chunk the
11-module block used and lands 1.15 MB higher, taking the contiguous shoot
space the loader needed.  `read_entire_file()` then requested 64 KB per module
config (its minimum), the first read succeeded and the second did not.

The failure turned into a hang because of the allocator's failure path:
`_shoot_free()`/`_shoot_free_suite()` waited on Canon's callback with
`take_semaphore(free_sem, 0)` = WAIT_FOREVER, `shoot_malloc_suite_int()`
dereferenced a NULL suite when a completion was stale, and a failed shoot
request fell through to `srm_malloc`, which probes with real SRM allocations.
All of it runs with `mem_sem` held, so ML died while Canon stayed alive: no SD
activity, the ML menu drew once and then blocked on the first allocation, and
the power-off LED stayed on.

Evidence that it is the config read and nothing else: with every
`ML/SETTINGS/*.cfg` moved away (same 12 modules) the boot completes and the ML
menu works.

Fixes applied:

- `read_entire_file()` has a 4 KB tier for files up to ~3.5 KB.  4096 is below
  shoot's 64 KB minimum, so module configs, help pages and fonts are served by
  `AllocateMemory` and the boot path no longer touches shoot apart from the
  relocate block itself.  `size + 512` keeps a full sector of DMA slack.
- `_shoot_free()`/`_shoot_free_suite()` waits are bounded to 1000 ticks and
  report `alloc: shoot free timeout ...` via the new
  `boot_log_alloc_error()` (buffered, safe with `mem_sem` held).
- `shoot_malloc_suite_int()` returns failure instead of dereferencing a NULL
  suite, and reports a short suite.
- `MEM_TEMPORARY|MEM_DMA` requests no longer fall back to `srm_malloc`.
- `_srm_get_free_space()`/`_srm_get_max_region()` return the 32 MB assumption
  instead of probing with a real SRM allocation.
- the loader logs `relocate end size=... est=...` and runs a 64 KB temp probe
  right after relocation (`relocate leaves no 64 KB temp` + red status warning
  when it fails), because the chunk cliff cannot be predicted from the size.
- **enable-time budget**: `module_estimate_relocate()` reads each `.mo` ELF
  section table at boot and sums the sections TCC copies into the relocate
  block (SHF_ALLOC + REL/RELA + SYMTAB/STRTAB, with alignment).  Measured
  against boot logs the estimate is -14%..+3%:

  | set | measured | estimate | error |
  |---|---|---|---|
  | 5 small | 315,536 | 318,554 | +1.0% |
  | 4 with doom | 849,440 | 734,821 | -13.5% |
  | 8 | 1,126,656 | 1,065,530 | -5.4% |
  | 11 | 1,365,296 | 1,329,850 | -2.6% |
  | 12 | 1,417,040 | 1,394,977 | -1.6% |

  The Modules menu shows measured/estimated use, and enabling a module predicts
  `measured + estimate * 1.15`; above `MODULE_RELOCATE_MAX_KB` (platform
  `consts.h`, 450D: 1350 KB; `module.max_kb` overrides, 0 disables) the toggle
  is refused with `Would need ~N KB, budget N KB`.

Residual: with 12 modules the pool still has no room for 64 KB shoot requests
at runtime (`pic_view` thumbnails, `stacker`/`sharpstk` file reads).  Those now
fail with an `alloc:` line and a status message instead of freezing.  Freeing
space means dropping a large module (`doom.mo` is 506 KB); the module set is at
the memory edge, not merely close to it.

## 12. 2026-11-18: failed module load plus a stall at the second config

A `BOOT.LOG` with 15 boots (8 modules + `tvprobe`, 1350 KB budget not
exceeded) contained exactly one truncated boot.  Relocate landed in
`AllocateMemory` (`buf=0x08981cc size=437376 mfree=262492`), the 64 KB probe
passed, so this is **not** the section 11 exhaustion path.  Three separate
anomalies in the same boot:

1. `add end LVSTACK.MO ret=-1` after the normal ~900 ms read; the same file
   loaded `ret=0` in the other 14 boots.  `ret=-1` is `tcc_load_object_file()`
   failing on data it read from the card (`_tcc_read()` returned a short count,
   or `load_data()` read a partial section table).  No sections were merged:
   the relocate size matches the enabled file set exactly.
2. The `config ML/SETTINGS/file_man.cfg` trace line is missing, although its
   ~84 ms iteration slot is present (the next line is `config .../intprog.cfg`,
   ~84 ms later).  The file size equals the sum of the visible lines, so the
   write did nothing rather than being truncated.
3. The trace ends at `config .../intprog.cfg`.  That is either a stall inside
   `module_config_load()` (its `fio_malloc()` is the first `mem_sem`
   allocation after the failed load) or a stall in the trace write that should
   precede `config .../mj_rec.cfg`.

Anomaly 2 and 3 point at card I/O; anomaly 3 would also fit the `mem_sem`
deadlock class from 15.8a.  The trace could not distinguish them, so the
following diagnostics were added:

- `tcc_set_error_func()` in `_module_load_all()` / `module_load()`: TCC's
  message goes to `BOOT.LOG` as `tcc: <message>` and to the module's status
  line (the old status used `"Load failed: %s"` with no argument).  The
  function had to be added to the `localsyms` whitelist in `tcc/Makefile`.
- `_tcc_read()`/`_tcc_lseek()`/`_tcc_open()` count and log FIO failures
  (`tcc: short read got=..`); every `add end` line now ends with
  `ioerr=<count> iopos=<offset>`.
- `configdone <name>` is written to `LOADING.LCK` (and the trace) after each
  `module_config_load()`, in the same before-the-trace-line style as
  `initdone`: the lock then says whether the load returned.
- `boot_log()` counts failed opens/short writes and emits
  `===== N trace write(s) lost =====` with the next successful line.
- `mem_watch` task (in `src/mem.c`): every `mem_sem` holder records its task,
  operation, size and call site; a hold longer than `mem.watch` ms (default
  3000, 0 disables) is written as
  `mem: sem held <ms> by <task>: <allocator> <size> <file:line>`.

Reading the next hang:

| trace | lock file | conclusion |
|---|---|---|
| ends at `config <x>.cfg`, `configdone <x>` present | `configdone <x>` | trace write stalled: card I/O |
| ends at `config <x>.cfg`, no `configdone <x>` | last `configdone <y>` | stall inside `module_config_load(<x>)`; see `mem: sem held` |
| `mem: sem held ... by ...` within seconds | any | `mem_sem` deadlock; the line names the stuck allocator call |
| `tcc: short read` before `ret=-1` | - | card read failure, not a bad `.mo` |
| `===== N trace write(s) lost =====` | - | card write failure |

## 13. The failed add poisons the linker state (fixed)

The next log (`BOOT.LOG`, three boots, same module set, same files) had the
diagnostics in place and named the failure:

```text
[10409] lock: add LVSTACK.MO
[10844] tcc: ML/MODULES/LVSTACK.MO: error: Invalid relocation entry [ 2] '.rel.text' @ .8x
[10871] add end LVSTACK.MO ret=-1 ioerr=0 iopos=0 mfree=628996
...
[24030] init intprog
[24486] lock: init intprog      <- last line; LOADING.LCK = "init intprog"
```

- `ioerr=0`: no failed read, seek or short read.  The file itself is valid
  (all 19 section headers in bounds, 206 symbols, 574 relocations, every
  symbol index < nb_syms, no symbol in a non-merged section).  TCC saw
  corrupted data or a corrupted index, not a card error.
- The first two boots report `relocate end size=485184 est=527229`; the third,
  with `lvstack` rejected, reports **the same 485184**.  A clean boot without
  lvstack would be ~50 KB smaller, so the rejected file's sections were still
  in the state.
- The hang moved from `module_config_load(intprog)` (previous boot) to
  `intprog`'s init, always right after a failed lvstack add.

Mechanism: `tcc_load_object_file()` merges sections **before** it validates
relocations.  On the first bad entry it `goto fail`, leaving:

- the merged sections in the state;
- the current relocation section's remaining entries with the file's own
  `r_offset` (not rebased) and `r_info` (the file's symbol indexes);
- every later relocation section (`.rel.rodata`, `.rel.data`,
  `.rel.config_vars`, `.rel.module_strings`) completely unprocessed.

The loader then only marked the module `error` and called `tcc_relocate()`
(`tcc_relocate_ex()` even clears `nb_errors`), so `relocate_section()` applied
those entries at lvstack-relative offsets inside the **merged** sections, i.e.
patched file_man's and intprog's code and data.  The next step that touched
intprog (config list or init) then hung.  A module-count- and size-independent
failure: any rejected `.mo` poisons the boot.

Fixes:

- on `tcc_add_file() < 0`, the loader deletes the state, builds a fresh one
  (`module_state_new()`: tcc_new + options + error callback + core symbols),
  and repeats the add pass with the failed module marked `error`
  (`load restart without <mo>`, `LOADING.LCK = "restart without <mo>"`).  At
  most one restart per module; if the state cannot be rebuilt, all modules are
  marked and the boot continues without them (`load aborted: no linker state`).
- TCC's error text now prints the offset and indexes
  (`@ 0x%x sym=%d raw=%d nb=%d rinfo=0x%x`); the old `%.8x` is unsupported by
  Canon's `vsnprintf` and printed as `.8x`.
- FIO sector slack (15.2b) for the remaining exact-size reads: `load_data()`,
  the section merge in `tcc_load_object_file()`,
  `tcc_load_offline_section()`, `module_load_symbols()` (plus NUL
  termination) and `module_estimate_relocate()` (static header + section
  table).  The DMA overrun is a plausible source of the corrupted parse data.

Open question: what corrupts the parse data in the first place.  With the
restart fix it costs one module instead of the boot; the next occurrence will
report the corrupted entry's offset and indexes, which separates "relocation
entry overwritten" (offset mid-section) from "symbol table damaged"
(`raw` index huge) and shows whether the bytes came from another section.

## 14. Open questions

- Does the next `alias=` report say `cache` (mechanism confirmed) or `bad`
  (genuine overwrite, different investigation)?
- Whether `shoot_malloc`-backed DMA blocks show the same alias artifact after a
  long-lived allocation; those have a larger alloc/free window and have not
  been caught yet.
- Whether the 12-module set can be made to fit by shrinking the relocate block
  (module BSS/text) instead of by dropping a module; `doom.mo` dominates.
