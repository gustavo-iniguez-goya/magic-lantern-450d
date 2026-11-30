# Host checksum/timing harness

`pjcheck.c` decodes a JPEG at full and 1/8 reduce scale, prints a luma
checksum and best-of-N timing.  It is useful for checking that a patch does
not change the bitstream output, and for a quick relative timing before
building for the camera.

Build against the baseline or any patched `picojpeg.c`:

```sh
# baseline / A / C with luma-only disabled
cc -O2 -I.. -o pjcheck pjcheck.c ../picojpeg.c

# B / C with luma-only enabled
cc -O2 -I.. -DHAS_LUMA_ONLY=1 -DUSE_LUMA_ONLY=1 -o pjcheck_luma pjcheck.c ../picojpeg.c

# C with luma-only explicitly disabled (must match baseline output)
cc -O2 -I.. -DHAS_LUMA_ONLY=1 -DUSE_LUMA_ONLY=0 -o pjcheck_noluma pjcheck.c ../picojpeg.c
```

Run:

```sh
./pjcheck image.jpg 3
```

The checksum is over the Y plane in decode order.  Compare full/1/8 sums and
hashes between builds.  The 1/8 path should be identical for baseline, A, B
and C; the full path is identical for baseline, A and C-with-luma-disabled,
and differs slightly for the luma-only mode (pure Y vs chroma-adjusted RGB).
