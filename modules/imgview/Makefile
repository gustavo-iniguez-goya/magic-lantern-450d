# Fullscreen JPEG/CR2 viewer for the 450D (native ROM decoder).
#
# The module name is limited to 8 characters.

TOP_DIR=../..

MODULE_NAME=imgview
MODULE_OBJS=imgview.o imgview_menu.o imgview_scan.o imgview_decode.o \
            imgview_display.o imgview_fileman.o

include $(TOP_DIR)/modules/Makefile.modules

# The picojpeg fallback is only built into the native module.  A pico build
# produces a stub that reports "Native build only".
#
# ML_JPEG_DECODER comes from Makefile.top/Makefile.user, which
# Makefile.modules only includes above; testing it before that include sees
# an empty value and silently drops picojpeg.o from a rom build.
# MODULE_OBJS is expanded when the link command runs, but the link rule's
# prerequisites were expanded inside Makefile.modules, hence the extra rule.
ifeq ($(ML_JPEG_DECODER),rom)
MODULE_OBJS += picojpeg.o
$(MODULE_OUTPUT): picojpeg.o
endif

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
