# jpeg-common - shared JPEG scaffolding

Header-only helpers shared by every module that decodes a JPEG with
picojpeg.

This is **source**, not a binary library.  ML modules must not depend on each
other (PITFALLS 15.8), so the header is compiled into the module that uses it.
The helpers are `static inline`, which means:

- a module only pays for the helpers it actually calls;
- no global symbols are exported, so there is nothing for the module loader
  to reject as "defined twice";
- no `jpeg_common.o`, no `vpath` source file, no source copies.

## What it removes

Before this, every module carried its own copy of:

- the picojpeg memory-source callback (`*_jpeg_need_bytes`, ~25 lines);
- the structural validation (`MCUWidth/blocks/comps/MCUSPerRow/buffers`,
  ~40 lines duplicated in 10 modules);
- the MCU loop with `PJPG_NO_MORE_BLOCKS` and count handling.

`stacker_decode_jpeg_rgb` and `sharpstk_decode_jpeg_rgb` were byte-identical
apart from two limit constants.

## API

```c
jpeg_dec_t d;
int r = jpeg_open(&d, data, size, 0);      /* reduce: 0 = full, 1 = DC-only */
if (r) return r;
if (d.info.m_width > MY_MAX_W) return -2;  /* module limits stay local */

while ((r = jpeg_next(&d)) == 1)
    jpeg_mcu_rgb(&d, out, d.info.m_width, d.info.m_height);

if (r < 0) return r;
if (jpeg_finish(&d)) return -4;
```

- `jpeg_open()` validates the layout once and stores the geometry in
  `jpeg_dec_t` (`mcu_w/h`, `blocks_x/y`, `mcus_total`, `info`).
- `jpeg_next()` decodes one MCU and advances `mx/my/gx/gy`; it returns 1, 0 at
  the end of the image, or a negative error.
- `jpeg_finish()` returns non-zero if fewer MCUs were decoded than the header
  announced.
- `jpeg_block(d, by, bx, comp)` returns the sample pointer for custom per-MCU
  work (component 0 = R/Y, 1 = G, 2 = B; grayscale has only component 0).
- `jpeg_mcu_rgb()` copies the MCU into an RGB888 image.
- `jpeg_mcu_luma()` copies the MCU's luma into an 8-bit plane.
- `jpeg_mcu_rgb8()` writes one RGB sample per 8x8 block (block-resolution
  image, used for the 1/8 preview).

Errors follow the module convention: `-1` bad arguments, `-2` bad image
dimensions, `-3` unsupported layout, `-4` incomplete decode,
`-10 - pjpeg status`.

## Concurrency

picojpeg itself has a single global decoder state, so only one decode may be
active per module at a time.  This layer does not change that; it is the same
rule as calling `pjpeg_decode_init()` directly.

## Adding it to a module

```make
include $(TOP_DIR)/modules/3rdparty/picojpeg2/picojpeg.mk
include $(TOP_DIR)/modules/3rdparty/jpeg-common/jpeg_common.mk
```

Both must come after `include $(TOP_DIR)/modules/Makefile.modules`
(`Makefile.setup` assigns `CFLAGS` with `=`).  Include `jpeg_common.h` from
one `.c` file per module.

## Test

`test/` is a host-only equivalence test.  It decodes the same JPEG with the
helpers and with frozen copies of the per-module code they replaced, then
compares the output byte for byte in all four modes (full RGB, luma plane,
1/8 RGB, 1/8 luma).  An existing file can be checked directly:

```sh
make -C modules/3rdparty/jpeg-common/test run
modules/3rdparty/jpeg-common/test/jpeg_common_test /path/to/IMG_0001.JPG
```

See `test/README.md` for details and the list of fixtures.

## Still using picojpeg directly

The large full-resolution streaming loops (`stacker_process_full_*`,
`sharpstk_extract_crop`, `ps_post`'s style loop, `bolt_det`'s reduce-2 path,
`cinemagraph`, `lvfocus`, `romjpeg` probes) still call `pjpeg_decode_mcu()`
themselves because they keep per-MCU state across the loop.  They already use
the shared `jpeg_src_t` / `jpeg_common_need_bytes()`.  Converting them to
`jpeg_next()` is mechanical but was not done here to avoid changing stacking
and detection behaviour without hardware validation.
