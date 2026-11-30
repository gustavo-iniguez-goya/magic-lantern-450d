#ifndef _tcc_glue_h_
#define _tcc_glue_h_

#include "libtcc.h"

/* Guarded TCC entry points.  TCC calls exit() on memory exhaustion and other
 * unrecoverable errors; tcc-glue.c maps that to _tcc_exit(), which longjmps
 * back to the wrapper instead of parking the calling task.  Each wrapper
 * returns 0 on success (with *ret set) or -1 if TCC aborted.
 *
 * The jump target is a stack-local jmp_buf in the wrapper, so it stays valid
 * for exactly the duration of the TCC call and supports nesting. */
TCCState *tcc_guard_new(void);
int tcc_guard_set_options(TCCState *state, const char *opts);
int tcc_guard_add_file(TCCState *state, const char *filename, int *ret);
int tcc_guard_relocate(TCCState *state, void *ptr, int *ret);
int tcc_guard_add_symbol(TCCState *state, const char *name, const void *addr);

/* last code passed to _tcc_exit(), for BOOT.LOG and diagnostics */
int tcc_exit_code_get(void);

#endif
