# LiveView running-average prototype
TOP_DIR=../..

MODULE_NAME=lvstack
MODULE_OBJS=lvstack.o lvstack_menu.o lvstack_jpeg.o lvstack_display.o \
            picojpeg.o

# ML_TRACE is enabled only with the debug intercept; it is used for start/stop
# and allocation diagnostics, never for per-frame output.
MODULE_CFLAGS += -DCONFIG_DEBUG_INTERCEPT

include $(TOP_DIR)/modules/Makefile.modules

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
