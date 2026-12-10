# Picture Style post-processing for existing JPEGs.
#
# Directory and module name are limited to 8 characters: ps_post.mo.

TOP_DIR=../..

MODULE_NAME=ps_post
MODULE_OBJS=ps_post.o ps_post_jpeg.o ps_post_style.o ps_post_store.o \
            ps_post_editor.o ps_post_capture.o ps_post_overlay.o picojpeg.o

# Module builds do not inherit CONFIG_450D from the core build.  This module
# is 450D-only and needs the direct WB property writes and 450D ISO helpers.
MODULE_CFLAGS += -DCONFIG_450D

include $(TOP_DIR)/modules/Makefile.modules

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

# Hot pixel loops and the sharpen pass.  The module default is -Os; the
# platform does the same for jpeg-rom.o.  -mtune is missing from the module
# flags.
ps_post_jpeg.o ps_post_style.o: CFLAGS += -O3 -mtune=arm926ej-s

-include $(MODULE_OBJS:.o=.d)
