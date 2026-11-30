#ifndef _DG_FORMAT_H_
#define _DG_FORMAT_H_

/* Rewrite a Doom printf format for Canon's limited vsnprintf:
 *   %i and %u -> %d
 *   %p       -> %x
 *   length modifiers (h, hh, l, ll, j, z, t, L) are dropped
 * Flags, width and precision are preserved.  The engine's critical paths
 * use %i for config variable names, which Canon's formatter would print
 * literally as an "i". */

int dg_fix_format(const char *src, char *dst, int dstlen);

#endif
