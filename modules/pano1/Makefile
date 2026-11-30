# Pano - multi-frame panorama merge
#
# The directory and loadable module are both pano (module names are limited
# to 8 characters).  The previous LiveView capture-guide module is archived
# in pano_old/.

TOP_DIR=../..

MODULE_NAME=pano
MODULE_OBJS=pano.o pano_config.o pano_menus.o pano_jpeg.o \
            pano_align.o pano_stitch.o picojpeg.o

include $(TOP_DIR)/modules/Makefile.modules

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
