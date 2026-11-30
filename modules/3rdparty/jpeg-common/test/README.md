# jpeg-common host test

`jpeg_common_test` decodes a JPEG with the `jpeg_common.h` helpers and with
**frozen copies of the per-module code they replaced**, then compares the
output byte for byte.

It covers the four modes the module set actually uses:

| mode | helper | used by |
|---|---|---|
| full-resolution RGB888 | `jpeg_mcu_rgb()` | stacker, sharpstk, pic_view thumbnail |
| full-resolution luma plane | `jpeg_mcu_luma()` | pano, bolt_det |
| 1/8 block-resolution RGB | `jpeg_mcu_rgb8()` | pic_view preview |
| 1/8 block-resolution luma | `jpeg_block()` loop | lvstack accumulator |

The `ref_*` functions are deliberately unmaintained copies of the old
`*_decode_jpeg_rgb()`, `pano_decode_jpeg()`, `pic_view`'s 1/8 path and
lvstack's block loop.  They are the oracle: if a helper and the oracle
disagree, one of them changed behaviour, and that needs a decision rather than
a quick edit to the reference.

## Run

```sh
make -C modules/3rdparty/jpeg-common/test run
```

With no arguments the test uses the two generated ROM-JPEG fixtures from
`modules/romjpeg/rj_test_jpeg*.h` (160x120 and 320x240, grayscale ramp plus
colour bars).  They are small, synthetic and already in the tree, so the test
needs no binary assets.

Real files:

```sh
make -C modules/3rdparty/jpeg-common/test
modules/3rdparty/jpeg-common/test/jpeg_common_test /mnt/card/DCIM/100CANON/IMG_0001.JPG
```

Useful files to try: a camera JPEG with a 4:2:0 thumbnail, a 4:2:2 one, a
progressive JPEG (expected to fail the decode on both sides) and a
grayscale JPEG.

## Notes

- Host compiler only; no ARM toolchain, no camera, no cross build.
- `picojpeg.c` is compiled separately at `-O2` without `-Wextra` because it has
  pre-existing unused-variable warnings.  The test itself must stay
  warning-free.
- Nothing in this directory is referenced by the ML build: `modules/Makefile`
  only iterates the configured module lists, and this directory is two levels
  below a module directory.
