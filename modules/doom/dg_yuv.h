#ifndef _dg_yuv_h_
#define _dg_yuv_h_

#include <stdint.h>

int dg_yuv_init(void);
int dg_yuv_ok(void);
void dg_yuv_present(const uint8_t *src);

#endif
