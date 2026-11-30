# MJPEG playback feasibility test.  Diagnostic module, not part of the
# default module set.  Build with ML_JPEG_DECODER=rom.

TOP_DIR=../..

MODULE_NAME=mjtest
MODULE_OBJS=mjtest.o mjtest_avi.o mjtest_display.o

include $(TOP_DIR)/modules/Makefile.modules

-include $(MODULE_OBJS:.o=.d)
