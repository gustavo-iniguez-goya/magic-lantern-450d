TOP_DIR=../..

MODULE_NAME=nightcap
MODULE_OBJS=nightcap.o

# Module builds do not inherit CONFIG_450D from the core build.  This module
# is 450D-only and needs the port-specific ISO/Tv tables and helpers.
MODULE_CFLAGS += -DCONFIG_450D

include $(TOP_DIR)/modules/Makefile.modules

-include $(MODULE_OBJS:.o=.d)
