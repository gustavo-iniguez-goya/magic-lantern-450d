# Spike A — selective inlining + arithmetic huffExtend

## What it does

This is the low-risk "compiler was fighting us" patch. It changes only
`modules/3rdparty/picojpeg2/picojpeg.c`:

* `PJPG_INLINE` was defined as empty.  It is now
  `__attribute__((always_inline)) inline`, so the tiny hot helpers are inlined:
  `getChar`, `getOctet`, `getBits`, `getBits1`, `getBits2`, `getBit`,
  `huffExtend`, the four `imul_*` Winograd helpers, `clamp`, `addAndClamp` and
  `subAndClamp`.
* `huffDecode` is deliberately kept **out of line**.  Inlining it as well
  doubled the decoder text on the host with no measurable gain.
* `getBits()` is explicitly marked inline; it was not tagged before.
* `huffExtend()` no longer calls `getExtendTest()` / `getExtendOffset()` for
  every nonzero coefficient.  It uses shifts and a conditional instead:
  `x < (1 << (s-1)) ? x - ((1 << s) - 1) : x`.

The module Makefile integration compiles the shared decoder with
`-O2 -mtune=arm926ej-s` instead of the module-wide `-Os`; that is part of the
experiment setup, not this patch, so A can be measured against the same flags.

## Why

`PJPG_INLINE` being empty means every bit read was a function call.  On one
848x560 decode the host profile saw roughly 706k calls to `getBit()` and 196k
calls to `huffDecode()`.  ARMv5 has a much higher call cost than the host.
`huffExtend()` additionally did two switch-based function calls per nonzero
AC/DC coefficient.

## Host measurements

848x560 baseline JPEG, 4:2:2, gcc `-O2`, best of 3:

| path | baseline | A | gain |
|---|---:|---:|---:|
| full | 11.89 ms | 10.25 ms | **1.16x** |
| 1/8  | 4.81 ms | 4.31 ms | **1.12x** |

Other host results:

* 4272x2848: full 253 ms -> 226 ms; 1/8 87 ms -> 74 ms.
* 160x120: full 0.63 ms -> 0.63 ms; 1/8 0.30 ms -> 0.27 ms.

Output is byte-identical to the baseline on 4:2:2, 4:2:0, 4:4:4, grayscale,
RST1/RST4 restart-marker and truncated JPEGs.  (Checksums match exactly.)

## Cost and risks

* Code size grows: on the host x86-64 `-O2` object went from 22.6 KB to
  38.5 KB.  Expect roughly +8-12 KB of ARM text; check `size picojpeg.o` and
  watch the ARM926 I-cache.  If the size is a problem, remove `PJPG_INLINE`
  from `clamp`, `addAndClamp`, `subAndClamp`, `getChar` and `getOctet` first.
* Low risk: no bitstream, API or output changes.

## Apply

```sh
cd <repo root>
patch -p1 < modules/3rdparty/picojpeg2/patches/0001-A-inline-fast-extend.patch
```

Apply this before B and C.  A is a prerequisite for B/C patches as shipped.
