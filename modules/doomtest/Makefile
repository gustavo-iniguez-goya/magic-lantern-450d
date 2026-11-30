# doomtest - Phase 0 playback YUV and memory spike for a Doom port.
#
# The directory is doomtest; the loadable module is doomtest.mo
# (module names are limited to 8 characters).

TOP_DIR=../..

MODULE_NAME=doomtest
MODULE_OBJS=doomtest.o dt_display.o dt_log.o

# Uncomment to simulate a large Doom-like module image (TCC relocate block):
# MODULE_CFLAGS += -DDOOMTEST_BIG_BSS=524288

include $(TOP_DIR)/modules/Makefile.modules

# The presenter is the hottest code; -O2 after the module's -Os is intentional.
dt_display.o: CFLAGS += -O2

-include $(MODULE_OBJS:.o=.d)
