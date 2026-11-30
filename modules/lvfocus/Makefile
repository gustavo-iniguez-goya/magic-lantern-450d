# LiveView focus peaking module
#
# The directory is named lvfocus; the loadable module is lvfocus.mo
# (module names are limited to 8 characters).

TOP_DIR=../..

MODULE_NAME=lvfocus
MODULE_OBJS=lvfocus.o lvfocus_draw.o lvfocus_menu.o picojpeg.o

# Modules do not inherit Makefile.user; enable ML_TRACE for diagnostics.
MODULE_CFLAGS += -DCONFIG_DEBUG_INTERCEPT

include $(TOP_DIR)/modules/Makefile.modules

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
