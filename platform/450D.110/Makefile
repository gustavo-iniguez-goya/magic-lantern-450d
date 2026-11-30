#Makefile for 450D

MODEL=450D

include ../Makefile.platform

ifeq ($(ML_JPEG_DECODER),rom)
CFLAGS += -DFEATURE_ROM_JPEG_DECODER
endif

# Hardware JPEG encoder hot path.
jpeg-rom.o: CFLAGS += -O2 -mtune=arm926ej-s
