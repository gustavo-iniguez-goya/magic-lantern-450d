# MJPEG AVI player for the 450D.
#
# Video only.  The ROM JPEG decoder is in the native core; build with
# ML_JPEG_DECODER=rom.

TOP_DIR=../..

MODULE_NAME=mjplay
MODULE_OBJS=mjplay.o mjplay_avi.o mjplay_display.o mjplay_fileman.o

include $(TOP_DIR)/modules/Makefile.modules

-include $(MODULE_OBJS:.o=.d)
