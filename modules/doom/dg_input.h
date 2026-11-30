#ifndef _dg_input_h_
#define _dg_input_h_

void dg_input_clear(void);
void dg_input_feed(int raw_key);
int dg_key_pop(int *pressed, unsigned char *key);

#endif
