# Shared JPEG scaffolding for modules.
#
# Include this AFTER `include $(TOP_DIR)/modules/Makefile.modules`:
# Makefile.setup assigns CFLAGS with `=`, so anything added earlier is
# dropped.  Keep `-include $(MODULE_OBJS:.o=.d)` after this file.
#
# There is no jpeg_common.o: the helpers in jpeg_common.h are `static
# inline`, so each module compiles only the ones it uses into its own
# object.  No cross-module binary dependency, no source copied into the
# module directory, no extra global symbols (PITFALLS 15.8).

JPEG_COMMON_DIR ?= ../3rdparty/jpeg-common

CFLAGS += -I$(JPEG_COMMON_DIR)
vpath %.h $(JPEG_COMMON_DIR)
