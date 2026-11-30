TOP_DIR=../..

# Probe module for the 450D ROM JPEG pipeline.  This is an investigation tool,
# not a production module; see investigations/rom-jpeg/README.md.

MODULE_NAME=romjpeg
MODULE_OBJS=romjpeg.o picojpeg.o

include $(TOP_DIR)/modules/Makefile.modules

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
