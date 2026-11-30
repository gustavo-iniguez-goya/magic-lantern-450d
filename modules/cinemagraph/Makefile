# Cinemagraph module
#
# The directory is named cinemagraph, but ML module names are limited to
# 8 characters, so the loadable module is cine.mo.

TOP_DIR=../..

MODULE_NAME=cine
MODULE_OBJS=cine.o cine_menu.o cine_scan.o cine_avi.o cine_pipeline.o picojpeg.o

include $(TOP_DIR)/modules/Makefile.modules

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
