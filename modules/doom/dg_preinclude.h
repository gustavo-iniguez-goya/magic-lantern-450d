#ifndef _DG_PREINCLUDE_H_
#define _DG_PREINCLUDE_H_

/* Newlib's <ctype.h> defines macros that reference its private _ctype_
 * table.  ML exports the ctype functions but not _ctype_, so use the
 * functions instead.  This file is force-included for every module object. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>

/* Use ML's allocator for every engine malloc/free.  stdlib.h must come
 * first so its declarations are not rewritten by the mem.h macros. */
#include "mem.h"

#undef isalnum
#undef isalpha
#undef iscntrl
#undef isdigit
#undef isgraph
#undef islower
#undef isprint
#undef ispunct
#undef isspace
#undef isupper
#undef isxdigit
#undef tolower
#undef toupper
#undef stdin
#undef stdout
#undef stderr

extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;

extern int isalnum(int c);
extern int isalpha(int c);
extern int iscntrl(int c);
extern int isdigit(int c);
extern int isgraph(int c);
extern int islower(int c);
extern int isprint(int c);
extern int ispunct(int c);
extern int isspace(int c);
extern int isupper(int c);
extern int isxdigit(int c);
extern int tolower(int c);
extern int toupper(int c);

#endif
