# Multi-frame stacker/blender module
#
# The module name is limited to 8 characters; stacker.mo is 7 characters.

TOP_DIR=../..

MODULE_NAME=stacker
MODULE_OBJS=stacker.o stacker_menu.o stacker_scan.o stacker_save.o stacker_live.o stacker_checkpoint.o stacker_jpeg.o \
            stacker_jpeg_hw.o stacker_align.o stacker_bmp.o stacker_yuv.o \
            stacker_romjpeg.o picojpeg.o

include $(TOP_DIR)/modules/Makefile.modules

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
