#ifndef _pic_view_jpeg_h_
#define _pic_view_jpeg_h_

/* Show the embedded preview of a JPEG or CR2 in the viewer.
 * The caller must have requested the image backend already.
 * Returns 1 when drawn, 2 when a background decode is still running (call
 * again on the next redraw), 0 on error. */
int pic_view_jpeg_show(char* filename);
int pic_view_draw_rgb(const uint8_t* rgb, int w, int h);
void pic_view_jpeg_cancel(void);

#endif
