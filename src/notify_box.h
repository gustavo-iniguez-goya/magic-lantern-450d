#ifndef __NOTIFY_BOX_H_
#define __NOTIFY_BOX_H_

void NotifyBoxHide();
void NotifyBox(int timeout, char* fmt, ...) ;
/* Like NotifyBox(), but centered in the current viewport. */
void NotifyBoxCentered(int timeout, char* fmt, ...) ;

#endif
