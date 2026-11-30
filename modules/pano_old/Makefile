# Panorama capture assistant module (archived)
# Superseded by ../pano.  Not built by build-450d.sh.
#
# The directory is pano_old; the loadable module is pano_old.mo
# (module names are limited to 8 characters).

TOP_DIR=../..

MODULE_NAME=pano_old
MODULE_OBJS=pano.o pano_config.o pano_menus.o pano_jpeg.o pano_draw.o \
            picojpeg.o

include $(TOP_DIR)/modules/Makefile.modules

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
