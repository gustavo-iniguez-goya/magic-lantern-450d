# picojpeg2 — shared picojpeg decoder

This is the single picojpeg source tree for this port.  It is compiled once
per module into that module's own `picojpeg.o` (no source copies, no
cross-module binary dependency).

Each module compiles it with `-DPJPEG_SYMBOL_PREFIX=$(MODULE_NAME)`, so the
three public entry points are exported as `<module>_pjpeg_decode_init`,
`<module>_pjpeg_decode_mcu` and `<module>_pjpeg_set_luma_only`.  This keeps
them private per module and avoids ML's “defined twice” module-loader errors
when several modules include the decoder.

Modules that use it: `bolt_det`, `lvfocus`, `pano`, `sharpstk` and `stacker`.
The `*-noopt` / `bolt_det-noop` directories are comparison controls and keep
their own local copies; they are expected to drift.

The tree carries the decoder optimisations that were measured here:

* **A** — selective inlining plus branchless `huffExtend`
* **B** — opt-in luma-only full decode (`pjpeg_set_luma_only`)
* **C** — 32-bit entropy reservoir and 9-bit fast Huffman table
* **D** — 1/4-scale luma decode (`reduce = 2`)
* **E** — `bolt_det`-only strong-candidate skip

A and C are output-identical to baseline; B and D are inert unless a caller
opts in.  `bolt_det` uses B and the 1/4-scale confirmation.  `stacker` and
`sharpstk` must **not** enable B (they need RGB).

The patches in `patches/` are the historical record of how this state was
reached.  They are cumulative and `apply.sh` skips levels that are already
applied, so running it is safe but has nothing left to do.

## Layout

```
modules/3rdparty/picojpeg2/
  picojpeg.c                 decoder with A/B/C + D/E applied
  picojpeg.h
  picojpeg.mk                shared build fragment (include path, vpath, -O2)
  README.md                  this file
  apply.sh                   apply A/B/C/D cumulatively
  bench/
    README.md
    pjcheck.c                host checksum/timing harness
  patches/
    0000-bolt-det-setup.md           measurement harness notes
    0001-A-inline-fast-extend.patch  + .md
    0002-B-luma-only.patch           + .md
    0003-C-fast-huffman.patch        + .md
    0004-DE-reduced-confirm-strong-skip.patch + .md
```

The patches are **cumulative**:

* A changes only `picojpeg.c`.
* B changes `picojpeg.c`, `picojpeg.h`, and one call site in
  `modules/bolt_det/bolt_det_detect.c`.
* C changes only `picojpeg.c`.
* D+E adds the 1/4-scale confirmation decoder (`reduce = 2`), the 1/4
  confirmation loop in `bolt_det`, and the strong-candidate skip.

Apply A, then B, then C, then D+E.  Reversing must be done in the opposite
order.

## Module integration

All five modules use the shared source:

* `bolt_det`, `lvfocus`, `pano`, `sharpstk` and `stacker` no longer have a
  local `picojpeg.c`/`picojpeg.h`.
* Each Makefile includes `modules/3rdparty/picojpeg2/picojpeg.mk` **after**
  `include $(TOP_DIR)/modules/Makefile.modules` (Makefile.setup assigns
  CFLAGS with `=`, so an earlier include would be dropped).  The fragment
  adds the include path and `vpath`, so the shared source is compiled **into
  the module directory** as `picojpeg.o` (no cross-module binary dependency).
* `picojpeg.o` is built with `-O2 -mtune=arm926ej-s` instead of the
  module-wide `-Os`.
* `bolt_det` uses `pjpeg_set_luma_only(1)`; the other modules must not.
* `bolt_det_detect.c` logs decoder timing when `Log = ON`:

  ```
  timing total=<ms> decode=<ms> frames=<n> avg=<ms> confirm=<ms>
  ```

  `decode` is CPU time inside the screening decoder loops and excludes the
  card read of the JPEG/header.  `confirm` is the optional 1/4-scale
  confirmation pass (includes its own file reads).  `total` is the whole
  scan.  `frames` counts decoder calls, so the median-window overlap can make
  it larger than the number of unique files in a scan.

To build every module that uses the decoder (required after any change to the
shared source or to `picojpeg.mk`, because a flag change alone does not
invalidate `picojpeg.o`):

```sh
export PATH=/home/$HOME/work/tc/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH
for m in bolt_det lvfocus pano sharpstk stacker; do
    make -C modules/$m clean && make -C modules/$m
done
```

`modules/<m>/picojpeg.d` must reference `../3rdparty/picojpeg2/picojpeg.c`;
that is what proves the source is shared rather than copied.

## Patch history

The working tree already has all of them applied.  This section is only for
reproducing or reversing the experiment.

From the repository root:

```sh
# A only
./modules/3rdparty/picojpeg2/apply.sh A

# A + B
./modules/3rdparty/picojpeg2/apply.sh B

# A + B + C
./modules/3rdparty/picojpeg2/apply.sh C

# A + B + C + D+E (1/4 confirm + strong skip)
./modules/3rdparty/picojpeg2/apply.sh D
```

`apply.sh` accepts `A`, `B`, `C`, `D`, `1`, `2`, `3`, `4`, or `all`.  It
simply runs `patch -p1` in order; it skips patches that are already applied.

Manual equivalent:

```sh
patch -p1 < modules/3rdparty/picojpeg2/patches/0001-A-inline-fast-extend.patch
patch -p1 < modules/3rdparty/picojpeg2/patches/0002-B-luma-only.patch
patch -p1 < modules/3rdparty/picojpeg2/patches/0003-C-fast-huffman.patch
patch -p1 < modules/3rdparty/picojpeg2/patches/0004-DE-reduced-confirm-strong-skip.patch
```

Reverse in the opposite order with `patch -R -p1`.

## On-camera measurement

1. Build and install `bolt_det.mo` (and any other module being measured).
   Install the matching `autoexec.bin` and `ML/modules/450D_110.sym` from the
   same build (`PITFALLS.md` 1.1).
2. On the camera: **Shoot -> Lightning stills -> Log = ON**.
3. Choose the source:
   * `Thumbnail` exercises the full-decode path (best for A and B).
   * `JPEG 1/8` exercises the reduce/entropy path (best for C).
4. Use **Scan now** on the same folder/sequence for every build.  A sequence
   of 20-30 stills is ideal; do not change the card, folder or file set
   between runs.
5. For D+E, also compare **Strong skip** ON/OFF and check the confirm lines.
   `q=2` means the 1/4-scale confirmation path was used; `strong candidate,
   confirm skipped` means the strong-candidate shortcut was taken.
6. Read `B:/BOLT_DET.LOG` and compare:

   ```
   timing total=...ms decode=...ms frames=N avg=...ms confirm=...ms
   ```

   Run each build at least twice and compare the second run (the first can be
   affected by card cache/state).  `decode` is the number to watch for the
   decoder; `total` includes card I/O and scanning.

For `Source = JPEG 1/8`, the card read of a 12 MP file can dominate `total`;
`decode` isolates the decoder loop.  For `Source = Thumbnail`, the header
read is outside `decode` as well.

## Expected host results

The host numbers below are from an x86-64 build.  They are useful for relative
comparison, not as camera predictions.  The 450D is ARMv5TE and roughly
100-1000x slower for this kind of code.

848x560 4:2:2, gcc `-O2`, best of 3 (host timings vary by a few percent
between runs; treat them as relative):

| build | full | 1/8 |
|---|---:|---:|
| baseline | 11.89 ms | 4.81 ms |
| A | 10.25 ms (1.16x) | 4.31 ms (1.12x) |
| A+B | 6.98 ms (1.70x) | ~4.2 ms (unchanged output) |
| A+B+C | **4.75 ms (2.50x)** | **2.14 ms (2.25x)** |

4272x2848 4:2:2:

| build | full | 1/8 |
|---|---:|---:|
| baseline | 253 ms | 87 ms |
| A+B+C | **114 ms (2.22x)** | **46.5 ms (1.87x)** |

D+E confirmation, real 4290x2855 JPEG (`IMG_9968.JPG`, 4:2:0):

| path | time |
|---|---:|
| full luma decode | 116 ms |
| 1/4 luma decode (`reduce=2`) | **67 ms (1.74x)** |
| 1/4 vs 4x4 box average of full | MAD **1.84** |

On the five-frame camera run, confirmation was 24.6 s.  With strong skip on,
all five test frames meet the saturated-cluster rule, so that cost is mostly
removed.  Note that this also accepts the 12 MP `IMG_9968.JPG` that was
previously rejected for lack of a safe full decode; verify that it is a true
strike.  With strong skip off, the 1/4 path is ~1.7x faster per confirm and
can confirm 12 MP JPEGs that were previously rejected.

On the camera, expect a somewhat smaller relative gain if card I/O or other
overheads dominate a particular path.  Against the **stock `-Os` baseline**
(no inlining), the host 848x560 numbers are roughly 12.8 ms -> 4.7 ms full
and 5.4 ms -> 2.1 ms at 1/8, i.e. about **2.6-2.7x**; the table above uses an
`-O2` control so A/B/C are compared on equal compiler flags.

## Correctness checks already done

Host-side, with a small harness that decodes to a luma plane and checksums it:

* A and C-with-luma-disabled produce **identical output** to baseline on
  4:2:2, 4:2:0, 4:4:4, grayscale, RST1/RST4 restart-marker and truncated
  JPEGs.
* B/C luma-only full decode produces pure Y; 1/8 output remains identical to
  baseline because luma-only is restricted to full decode.
* D/E 1/4 decode was compared with a 4x4 box average of the full luma plane:
  MAD **1.84** on a real 4290x2855 450D JPEG; 1/4 works on 4:2:0, 4:2:2,
  4:4:4, grayscale, restart-marker and truncated JPEGs.  The full and 1/8
  checksums are unchanged by D/E.
* Progressive JPEGs still fail cleanly with `PJPG_UNSUPPORTED_MODE` (37).

Not yet tested on hardware: real Canon LV JPEGs, real 12 MP stills/CR2
previews, module load/unload, menu/playback/recording coexistence, and
Err99 stress.

## Caveats

* A increases decoder code size.  Watch the ARM926 I-cache and module size;
  if needed, demote `clamp`/`addAndClamp`/`subAndClamp`/`getChar`/`getOctet`
  to out-of-line first.
* B changes full-decode luma from chroma-adjusted RGB to pure Y.  The 1/8
  screening path is unchanged; `Confirm = ON` metrics may shift slightly.
  Re-check thresholds on real frames.
* C adds 4 KB BSS.  The restart-marker path and truncated inputs were tested
  on the host, but need camera validation.  Canon files normally do not use
  restart markers, but do not assume that.
* D+E: strong skip is ON by default.  Validate it on a no-lightning control
  sequence; a moving cloud edge can in principle produce a saturated block
  plus 4000 residuals.  The 1/4 confirmation is low-pass, so very small/faint
  strikes may be diluted; tune `BOLT_CONFIRM_QUARTER_SCALE` or turn strong
  skip off while validating.
* `stacker`/`sharpstk` need RGB output; do not enable luma-only there.
* The `*-noopt` / `bolt_det-noop` directories are the only remaining local
  copies; they are A/B controls built from the old baseline and are not
  updated with this tree.
* Code size: on ARM, A raises the decoder from about 10 KB to about 28 KB of
  text, and C/D add about 4.4 KB of BSS per module.  Watch the ARM926
  I-cache; demoting `getChar`/`getOctet` from `always_inline` saves about
  6 KB if needed.
* If the ARM toolchain rejects `-mtune=arm926ej-s`, remove that flag from
  `picojpeg.mk`; the source changes do not depend on it.

## Why not just use JPEGDEC?

That was the earlier analysis.  JPEGDEC is faster and has a true 1/4-scale
decode, but it is Apache-2.0 (GPLv2 compatibility problem), needs a C++
wrapper or a local C port, and uses ~18 KB of state.  These patches stay
public-domain, C-only and small.  The remaining gap is mostly the true 1/4
reduced IDCT, which is a separate (larger) spike.
