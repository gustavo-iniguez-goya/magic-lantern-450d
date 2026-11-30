# Lucky imaging / sharp stack module
#
# The module name is limited to 8 characters; sharpstk.mo is 8 characters.

TOP_DIR=../..

MODULE_NAME=sharpstk
MODULE_OBJS=sharpstk.o sharpstk_menu.o sharpstk_scan.o sharpstk_jpeg.o \
            sharpstk_bmp.o sharpstk_romjpeg.o picojpeg.o

include $(TOP_DIR)/modules/Makefile.modules

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
