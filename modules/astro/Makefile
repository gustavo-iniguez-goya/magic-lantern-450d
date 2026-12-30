TOP_DIR=../..
MODULE_NAME=astro
MODULE_OBJS=astro.o picojpeg.o

include $(TOP_DIR)/modules/Makefile.modules
include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
