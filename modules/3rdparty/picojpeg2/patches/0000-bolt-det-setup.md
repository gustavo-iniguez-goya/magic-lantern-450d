# Setup 0000 — bolt_det wiring and timing (already applied)

This is not a decoder patch.  It is the measurement harness that makes A/B/C
comparable in `bolt_det`.

Already applied in the working tree:

* `modules/bolt_det/picojpeg.c` and `picojpeg.h` were removed; the module now
  uses the shared `modules/3rdparty/picojpeg2/` source.
* `modules/bolt_det/Makefile`:
  * `PICOJPEG2_DIR ?= ../3rdparty/picojpeg2`
  * `CFLAGS += -I$(PICOJPEG2_DIR)`
  * `vpath %.c $(PICOJPEG2_DIR)` so `picojpeg.o` is built into the module
    directory from the shared source (no cross-module object dependency).
  * `vpath %.h $(PICOJPEG2_DIR)` so stale dependency files that name
    `picojpeg.h` can still resolve the shared header.
  * `picojpeg.o: CFLAGS += -O2 -mtune=arm926ej-s` so the decoder is not built
    with the module-wide `-Os`.
* `modules/bolt_det/bolt_det_detect.c` now accumulates decoder timing and
  logs it when `Log = ON`:

  ```
  timing total=<ms> decode=<ms> frames=<n> avg=<ms> confirm=<ms>
  ```

  `decode` covers `pjpeg_decode_init()` plus the MCU loop, excluding card
  I/O.  `confirm` is the optional full-resolution confirmation pass.  `total`
  is the whole scan.  `frames` counts decode calls, including median-window
  overlap.

## Build note

`make -n picojpeg.o CC=echo` in `modules/bolt_det` shows the intended command:

```
arm-none-eabi-gcc ... -Os ... -I../3rdparty/picojpeg2 -O2 -mtune=arm926ej-s \
    -c -o picojpeg.o ../3rdparty/picojpeg2/picojpeg.c
```

The later `-O2` wins over the earlier `-Os`.  If the toolchain rejects
`-mtune=arm926ej-s`, remove that flag.

All A/B/C builds share this `-O2` flag, so they compare source changes
cleanly.  The stock `bolt_det` module was built with `-Os`.  To measure the
absolute stock-to-C gain, also build a control with the target-specific
`-O2` line removed from `modules/bolt_det/Makefile` and compare that control
with the C build.

## Why timing is in the module, not PITFALLS

This is an experiment.  `PITFALLS.md` is intentionally untouched until the
results are known and the changes are accepted.
