# Host-only test for jpeg_common.h.  Never invoked by the ML build.
#
#   make        build ./jpeg_common_test
#   make run    build and run it against the embedded fixtures
#   make clean  remove the binaries
#
# A real file can be checked with:
#
#   ./jpeg_common_test /path/to/IMG_0001.JPG

HOSTCC   ?= cc
CFLAGS   ?= -O2 -Wall -Wextra
INCLUDES  = -I.. -I../../picojpeg2 -I../../../romjpeg

all: jpeg_common_test

jpeg_common_test: jpeg_common_test.c picojpeg.o ../jpeg_common.h
	$(HOSTCC) $(CFLAGS) $(INCLUDES) -o $@ jpeg_common_test.c picojpeg.o

# picojpeg has pre-existing unused-variable warnings; do not apply -Wextra.
picojpeg.o: ../../picojpeg2/picojpeg.c
	$(HOSTCC) -O2 $(INCLUDES) -c -o $@ $<

run: jpeg_common_test
	./jpeg_common_test

clean:
	rm -f jpeg_common_test picojpeg.o

.PHONY: all run clean
