# Spike B — luma-only decode

## What it does

Adds an opt-in luma-only mode:

```c
void pjpeg_set_luma_only(int v);
```

When enabled, a **full** decode (`reduce == 0`) still entropy-decodes every
block but:

* returns immediately from `transformBlock()` for chroma blocks, skipping
  their IDCT and chroma upsampling/colour conversion;
* uses the reduce-style AC scan for chroma blocks in `decodeNextMCU()`:
  coefficients are parsed to keep the bitstream in sync, but not dequantised
  or stored;
* leaves `copyY()` writing R = G = B = Y, so existing callers that compute
  `Y = (77R + 150G + 29B) >> 8` keep working unchanged.

The 1/8 `reduce` path is deliberately left **unchanged**.  `skip_chroma` only
applies when `!gReduce`, so 1/8 decoding remains byte-identical to the
baseline.  This matters for `bolt_det`'s `Source = JPEG 1/8` screening path.

`bolt_det` enables the mode once per run in `bolt_detect_run()`:

```c
pjpeg_set_luma_only(1);
```

It only ever needs luma, including for the optional full-resolution
confirmation pass.

## Why

`lvfocus`, `bolt_det` and `pano` consume Y, not RGB.  A full 4:2:2 decode
spends a large fraction of its time on chroma IDCT, upsampling and colour
conversion that is immediately discarded by the caller.

## Host measurements

848x560 4:2:2, gcc `-O2`, best of 3:

| path | A | B | gain over A |
|---|---:|---:|---:|
| full | 10.25 ms | 6.98 ms | **1.47x** |
| 1/8  | 4.31 ms | 4.20 ms | ~1.0x (unchanged output) |

Against the original baseline, B's full decode is **1.70x** faster.

Other host results:

* 4272x2848 full: A 226 ms -> B 141 ms (1.60x over A, 1.80x over baseline).
* 160x120 full: A 0.63 ms -> B 0.44 ms.
* 1/8 checksums are identical to baseline on 4:2:2, 4:2:0, 4:4:4, grayscale,
  restart-marker and truncated JPEGs.
* Full-decode Y checksums differ slightly from baseline.  This is expected:
  the baseline computes Y from the chroma-adjusted RGB, while luma-only uses
  the JPEG's Y directly.  The difference is small but real, so re-check
  `Confirm = ON` thresholds on real frames before trusting the result.

## Cost and risks

* No extra RAM; the change can even allow dropping `gMCUBufG/B` for a
  luma-only build, but this patch keeps them for API compatibility.
* The full-decode luma values are now pure Y instead of the RGB-derived Y.
  Screening with `Source = JPEG 1/8` is unchanged; full-decode confirmation
  metrics may shift slightly.
* `bolt_det` only needs luma, so enabling it unconditionally there is safe.
  For `stacker`/`sharpstk` do **not** call it: they need RGB output.

## Apply

```sh
cd <repo root>
patch -p1 < modules/3rdparty/picojpeg2/patches/0002-B-luma-only.patch
```

Apply after A.  The patch also adds the `bolt_det` call site.
