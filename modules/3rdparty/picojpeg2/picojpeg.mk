# Single shared picojpeg decoder for all modules.
#
# Include this AFTER `include $(TOP_DIR)/modules/Makefile.modules`:
# Makefile.setup assigns CFLAGS with `=`, so anything added earlier is
# dropped.  Keep `-include $(MODULE_OBJS:.o=.d)` after this file.
#
# The decoder source is compiled once per module into that module's own
# picojpeg.o (vpath).  No source is copied into the module directory, and no
# module depends on another module's object (PITFALLS.md 15.8).
#
# The decoder is the hot path; -O2 is used for every module instead of the
# module-wide -Os.

PICOJPEG2_DIR ?= ../3rdparty/picojpeg2

CFLAGS += -I$(PICOJPEG2_DIR)
CFLAGS += -DPJPEG_SYMBOL_PREFIX=$(MODULE_NAME)
vpath %.c $(PICOJPEG2_DIR)
vpath %.h $(PICOJPEG2_DIR)

picojpeg.o: CFLAGS += -O2 -mtune=arm926ej-s
