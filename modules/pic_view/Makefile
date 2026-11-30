
# this is a very simple makefile for modules
TOP_DIR=../..

# define the module name - make sure name is max 8 characters
MODULE_NAME=pic_view
MODULE_OBJS=pic_view.o pic_view_jpeg.o picojpeg.o

# Module builds do not inherit CONFIG_450D from the core build; this module
# is 450D-only and needs the port-specific playback VRAM path.
MODULE_CFLAGS += -DCONFIG_450D

include $(TOP_DIR)/modules/Makefile.modules

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
