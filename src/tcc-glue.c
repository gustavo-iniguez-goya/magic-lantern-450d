/* TCC Hello World example */
/* It compiles C programs on the camera and runs them as scripts at native speed! */
/* Memory usage: 150K as ARM, 115K as Thumb */

/* You will have to link this with libtcc.a and dietlib. */

/* Based on tests/tcctest.c from tcc-0.9.26 */

#include "dryos.h"
#include "libtcc.h"
#include "console.h"
#include "boot-log.h"
#include "tcc-glue.h"

#include <setjmp.h>

/* FIO failures seen while streaming a .mo into TCC.  TCC does not check every
 * read (tccelf.c load_data() ignores read errors), so a single short read
 * surfaces only as a failed tcc_add_file() with a misleading ELF message.
 * module.c logs these counters on every "add end" line and the boot trace
 * records the failing operation itself. */
int tcc_io_errors = 0;
int tcc_io_last_off = 0;

/* Module loading opens one .mo at a time through _tcc_open().  Remember it so
 * a fatal TCC exit can close the FIO handle before longjmp; otherwise the
 * handle stays open for the rest of the session. */
static FILE *tcc_open_file = NULL;
static void *tcc_open_mem = NULL;

static void tcc_io_note(const char* what, int got, int want, int pos)
{
    tcc_io_errors++;
    tcc_io_last_off = pos;
    boot_log("tcc: %s got=%d want=%d pos=%d", what, got, want, pos);
}

/* _tcc_exit() runs in the task that called TCC.  A guard installed by one of
 * the tcc_guard_* wrappers turns a fatal TCC exit into a longjmp back to that
 * wrapper, so module.c can tcc_delete() the state, mark the module failed and
 * keep the loader task alive.  The jump target is the wrapper's stack frame;
 * the wrapper clears the pointer before returning, so a later exit cannot
 * jump into a dead frame.
 *
 * Without a guard there is no safe way back into TCC (exit() is noreturn and
 * the compiler state is inconsistent), so park this task with a sleep and let
 * the rest of the camera run. */
static jmp_buf *tcc_exit_jmp = NULL;
static volatile int tcc_exit_code = 0;

int tcc_exit_code_get(void)
{
    return tcc_exit_code;
}

void _tcc_exit(int code)
{
    boot_log("tcc: exit %d", code);
    tcc_exit_code = code;

    /* close a file TCC was parsing; the jump skips its normal _tcc_close() */
    if (tcc_open_file)
    {
        FIO_CloseFile(tcc_open_file);
        tcc_open_file = NULL;
    }
    if (tcc_open_mem)
    {
        free(tcc_open_mem);
        tcc_open_mem = NULL;
    }

    if (tcc_exit_jmp)
    {
        jmp_buf *jb = tcc_exit_jmp;
        tcc_exit_jmp = NULL;
        longjmp(*jb, 1);
    }

    printf("exit(%d)\n", code);
    console_show();
    while (1) msleep(100);
}

/* each wrapper: install the stack-local jump buffer for the duration of the
 * TCC call, then restore the previous target (nesting) */
TCCState *tcc_guard_new(void)
{
    jmp_buf jb;
    jmp_buf *prev = tcc_exit_jmp;
    TCCState *state;

    if (setjmp(jb) != 0)
    {
        tcc_exit_jmp = prev;
        return NULL;
    }

    tcc_exit_jmp = &jb;
    state = tcc_new();
    tcc_exit_jmp = prev;
    return state;
}

int tcc_guard_set_options(TCCState *state, const char *opts)
{
    jmp_buf jb;
    jmp_buf *prev = tcc_exit_jmp;

    if (setjmp(jb) != 0)
    {
        tcc_exit_jmp = prev;
        return -1;
    }

    tcc_exit_jmp = &jb;
    tcc_set_options(state, opts);
    tcc_exit_jmp = prev;
    return 0;
}

int tcc_guard_add_file(TCCState *state, const char *filename, int *ret)
{
    jmp_buf jb;
    jmp_buf *prev = tcc_exit_jmp;

    if (setjmp(jb) != 0)
    {
        tcc_exit_jmp = prev;
        return -1;
    }

    tcc_exit_jmp = &jb;
    *ret = tcc_add_file(state, filename);
    tcc_exit_jmp = prev;
    return 0;
}

int tcc_guard_relocate(TCCState *state, void *ptr, int *ret)
{
    jmp_buf jb;
    jmp_buf *prev = tcc_exit_jmp;

    if (setjmp(jb) != 0)
    {
        tcc_exit_jmp = prev;
        return -1;
    }

    tcc_exit_jmp = &jb;
    *ret = tcc_relocate(state, ptr);
    tcc_exit_jmp = prev;
    return 0;
}

int tcc_guard_add_symbol(TCCState *state, const char *name, const void *addr)
{
    jmp_buf jb;
    jmp_buf *prev = tcc_exit_jmp;

    if (setjmp(jb) != 0)
    {
        tcc_exit_jmp = prev;
        return -1;
    }

    tcc_exit_jmp = &jb;
    tcc_add_symbol(state, name, addr);
    tcc_exit_jmp = prev;
    return 0;
}

/* Stream module files through FIO instead of copying the whole .mo into a
 * temporary DMA buffer.  A 57 KB module is below shoot_malloc's 64 KB
 * minimum and a 64 KB minimum then hits shoot_malloc's malloc-dependency or
 * AllocateMemory's 512 KB floor.  Keeping only the FIO handle avoids the
 * large allocation entirely. */
typedef struct
{
    FILE *file;
    int size;
    int pos;
} filehandle_t;

int _tcc_open(const char *pathname, int flags)
{
    uint32_t size = 0;

    if (FIO_GetFileSize(pathname, &size) != 0)
    {
        printf("Error loading '%s': File does not exist\n", pathname);
        tcc_io_note("stat failed", 0, 0, 0);
        return -1;
    }

    FILE *file = FIO_OpenFile(pathname, flags);
    if (!file)
    {
        printf("Error loading '%s': File does not exist\n", pathname);
        tcc_io_note("open failed", 0, (int)size, 0);
        return -1;
    }

    filehandle_t *handle = malloc(sizeof(filehandle_t));
    if (!handle)
    {
        printf("Error loading '%s': Out of memory\n", pathname);
        tcc_io_note("handle malloc failed", 0, (int)sizeof(filehandle_t), 0);
        FIO_CloseFile(file);
        return -1;
    }

    handle->file = file;
    handle->size = (int)size;
    handle->pos = 0;

    tcc_open_file = file;
    tcc_open_mem = handle;

    return (int)handle;
}

int _tcc_read(int fd, void *buf, int size)
{
    filehandle_t *handle = (filehandle_t *)fd;
    if (!handle || !buf || size <= 0) return 0;

    int left = handle->size - handle->pos;
    if (left <= 0) return 0;
    if (size > left) size = left;

    int done = 0;
    while (done < size)
    {
        int r = FIO_ReadFile(handle->file, (char*)buf + done, size - done);
        if (r <= 0)
            break;
        done += r;
    }

    handle->pos += done;

    if (done < size)
    {
        /* The caller would keep whatever was in the rest of the buffer.  From
         * here it looks like a corrupted .mo ("invalid object file"), so say
         * it was the read. */
        tcc_io_note("short read", done, size, handle->pos);
    }

    return done;
}

int _tcc_close(int fd)
{
    filehandle_t *handle = (filehandle_t *)fd;
    if (!handle) return 0;
    if (tcc_open_mem == handle)
    {
        tcc_open_file = NULL;
        tcc_open_mem = NULL;
    }
    FIO_CloseFile(handle->file);
    free(handle);
    return 0;
}

int _tcc_lseek(int fd, int offset, int whence)
{
    filehandle_t *handle = (filehandle_t *)fd;
    if (!handle) return -1;

    int64_t pos = FIO_SeekSkipFile(handle->file, offset, whence);
    if (pos < 0)
    {
        tcc_io_note("seek failed", (int)offset, (int)whence, handle->pos);
        return -1;
    }
    handle->pos = (int)pos;
    return handle->pos;
}

/*
for debugging: compile TCC with CFLAGS+=-finstrument-functions

void __cyg_profile_func_enter(void *this_fn, void *call_site)
                              __attribute__((no_instrument_function));

void __cyg_profile_func_enter(void *this_fn, void *call_site) {
  printf("ENTER: %x, from %x\n", this_fn, call_site);
}

void __cyg_profile_func_exit(void *this_fn, void *call_site)
                             __attribute__((no_instrument_function));
void __cyg_profile_func_exit(void *this_fn, void *call_site) {
  printf("EXIT:  %x, from %x\n", this_fn, call_site);
}

*/
