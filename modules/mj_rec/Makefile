
# this is a very simple makefile for modules
TOP_DIR=../..

# define the module name - make sure name is max 8 characters
MODULE_NAME=mj_rec
MODULE_OBJS=mj_rec.o mj_rec_log.o mj_rec_avi.o mj_rec_capture.o \
            mj_rec_gui.o mj_rec_menu.o mj_rec_dirs.o

# Modules do not inherit Makefile.user.  Enable ML_TRACE so the recorder's
# state and memory readings land in ML/LOGS/ml_trace_live.log.
MODULE_CFLAGS += -DCONFIG_DEBUG_INTERCEPT

# include modules environment
include $(TOP_DIR)/modules/Makefile.modules
