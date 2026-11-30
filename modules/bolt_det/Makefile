# Lightning stills detector module
#
# The directory is named bolt_det; the loadable module is bolt_det.mo
# (module names are limited to 8 characters).

TOP_DIR=../..

MODULE_NAME=bolt_det
MODULE_OBJS=bolt_det.o \
	    bolt_det_menu.o \
	    bolt_det_scan.o \
            bolt_det_detect.o \
	    bolt_det_output.o \
	    picojpeg.o

include $(TOP_DIR)/modules/Makefile.modules

include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk

-include $(MODULE_OBJS:.o=.d)
