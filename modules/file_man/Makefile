
# define the module name - make sure name is max 8 characters
MODULE_NAME=file_man
MODULE_OBJS=file_man.o

# include modules environment
include ../Makefile.modules

# 450D-only: delete DCF files through the FC catalog.  Other platforms keep
# the original FIO_RemoveFile/FIO_MoveFile behavior.
ifneq ($(findstring 450D.110,$(PLATFORM_INC)),)
FILEMAN_DCIM_GUARD ?= 0
CFLAGS += -DCONFIG_450D -DFILEMAN_DCIM_GUARD_DEFAULT=$(FILEMAN_DCIM_GUARD)
endif
