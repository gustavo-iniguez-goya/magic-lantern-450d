# Spike D+E — 1/4-scale confirmation and strong-candidate skip

Apply **after** A+B+C.  This is one patch because both features touch the
confirmation path and `bolt_det_detect.c`.

## E — strong-candidate skip (point 2)

`Confirm = ON` previously confirmed every flagged frame.  The log showed four
confirms taking 24.6 s, and all four had `resblk=255` with thousands of
residual pixels.  Strong skip accepts those without the confirmation decode.

Rule (in `bolt_detect_run`):

```c
strong = (max_res_block >= BOLT_STRONG_RES_BLOCK) &&
         (raw_count >= BOLT_STRONG_RES_PIXELS ||
          norm_count >= BOLT_STRONG_RES_PIXELS);
```

Defaults:

| constant | value | meaning |
|---|---:|---|
| `BOLT_STRONG_RES_BLOCK` | 255 | a 16x16 screening block is saturated |
| `BOLT_STRONG_RES_PIXELS` | 4000 | total residual pixels (raw or exposure-normalized) |

- New config/menu: **Strong skip** — `OFF`/`ON`, default `ON`.
- The log records `strong candidate, confirm skipped (resblk=... raw=...
  norm=...)` and `detect done ... strong_skipped=N`.
- `flag` stays 1, so the frame is still reported/copied.
- With the five-frame test sequence, all five frames meet the rule; this
  removes essentially all confirm time.  Validate on a no-lightning control
  sequence: a moving cloud edge could in principle produce a saturated block
  plus 4000 residuals.

## D — 1/4-scale confirmation (point 4)

### picojpeg: `reduce = 2`

`pjpeg_decode_init(..., 2)` now produces a **1/4-scale luma** image:

- each 8x8 block contributes a 2x2 pixel block;
- the 2x2 block is computed from DC plus the first horizontal/vertical AC
  coefficients (a low-pass approximation, not a full 8x8 IDCT);
- chroma is skipped; the result is in `m_pMCUBufR`, one
  `(m_MCUWidth/4) x (m_MCUHeight/4)` raster per MCU;
- unscaled quantization tables (`gRawQuant0/1`) are kept for this path;
- all arithmetic is 32-bit, with coefficient clamps so malformed blocks
  cannot overflow.

`reduce = 0` (full) and `reduce = 1` (1/8) are unchanged; their output
checksums still match the A+B+C build.

### bolt_det: 1/4 confirm loop

`bolt_confirm_frame()` now takes a `reduce` argument.  With
`BOLT_CONFIRM_REDUCE = 2`:

- it decodes the candidate at 1/4 scale;
- the confirmation loop reads 2x2 pixels per 8x8 block and maps them back to
  **full-res coordinates** for the 1/8 background and the 16x16 block grid;
- pixel counts are normalized by `BOLT_CONFIRM_QUARTER_SCALE` (default 16)
  in `bolt_confirm_accept()`;
- the 4 MP large-JPEG cap is bypassed at 1/4 scale, so 12 MP JPGs without a
  CR2 sidecar can now be confirmed instead of rejected;
- a matching CR2 preview is still preferred because it is smaller.

The log line gains `q=2`:

```text
confirm max=... res=... bright=... resblk=... brightblk=... bg=1 q=2 ok=1
```

## Host validation

Using the real `IMG_9968.JPG` (4290x2855, 4:2:0):

| check | result |
|---|---|
| 1/4 vs 4x4 box average of full | MAD **1.84**, max 209 |
| full luma decode | 116 ms |
| 1/4 luma decode | **67 ms (1.74x)** |
| full/1/8 checksums vs A+B+C | identical |
| 4:2:0, 4:2:2, 4:4:4, grayscale | OK |
| RST1/RST4 restart markers | OK |
| truncated JPEG | OK, no crash |

The 1/4 output is intentionally low-pass; it preserves cluster location and
brightness structure, but very small/faint strikes may be diluted.  Tune
`BOLT_CONFIRM_QUARTER_SCALE` downward (e.g. 12) if recall drops, or turn
strong skip off while validating.

## Expected effect on the five-frame test

The optimized run was 59.9 s = 29.1 s screening + 24.6 s confirm + 6.2 s
other.  With strong skip on, all five test frames qualify, so most of the
24.6 s is removed.  If strong skip is off, 1/4 confirmation is ~1.7x faster
per frame and can confirm the 12 MP JPEG that was previously skipped.

## Apply

```sh
cd <repo root>
patch -p1 < modules/3rdparty/picojpeg2/patches/0004-DE-reduced-confirm-strong-skip.patch
```

Then rebuild `modules/bolt_det`.

## Tuning and caveats

- `Strong skip` default is ON.  Validate on a control sequence; turn it OFF
  to force 1/4 confirmation of every candidate.
- The strong thresholds are compile-time constants in `bolt_det.h`, not menu
  settings yet.  Change `BOLT_STRONG_RES_PIXELS` if the control run shows
  false positives.
- The 1/4 confirmation uses pure Y (from the B luma-only mode), not the
  chroma-adjusted RGB of the old full decode.  Thresholds may need a small
  retune.
- 1/4 confirmation still reads the full JPEG for `JPEG 1/8` screening
  candidates; card I/O remains part of `total`.
- This patch does not update `PITFALLS.md`.
