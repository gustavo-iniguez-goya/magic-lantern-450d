# Intervalometer progress screen
#
# The directory is intprog; the loadable module is intprog.mo
# (module names are limited to 8 characters).

TOP_DIR=../..

MODULE_NAME=intprog
MODULE_OBJS=intprog.o intprog_draw.o intprog_log.o

# ML_TRACE is enabled only with the debug intercept; used for start/stop and
# allocation diagnostics, never for per-frame output.
MODULE_CFLAGS += -DCONFIG_DEBUG_INTERCEPT

include $(TOP_DIR)/modules/Makefile.modules

-include $(MODULE_OBJS:.o=.d)
