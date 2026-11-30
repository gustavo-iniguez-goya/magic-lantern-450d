# 450D capture-time YUV hook investigation

Status: **complete for the 450D**.  The capture frame has been located,
characterised and verified; a working implementation ships as the optional
`Capture hook` in `modules/ps_post`.

Addresses are virtual addresses in `ROM1.BIN` (base `0xFF800000`, first 8 MiB
valid).  RAM addresses were observed on hardware and are listed as seen.

Related documents:

- `../picture-style/README.md` - what Canon's Picture Style is and where the
  the style data lives.
- `../rom-jpeg/README.md` - the playback JPEG decode path and the PackMemory
  helpers this document also uses.

---

## 1. Summary

The still JPEG is developed to a full-resolution YUYV frame in DRAM and then
encoded in place.  A hook at the encoder entry can modify that frame, which
gives a capture-time style pass without touching persistent settings.

```text
frame base    M 0x10A14E40 (uncached alias of 0x00A14E40)
              L 0x10A00080
              S 0x10A1D400
format        UYVY (Cb Y0 Cr Y1); luma unsigned, chroma signed, 0 = neutral
stride        8544 bytes = 4272 pixels
size          4272 x 2848 x 2 = 24,333,312 bytes (0x1734C00)
end           L 0x12134C80, M 0x12149A40, S 0x12152000
hook point    JpegEncodePath 0xFFBF9040
entry         push {r4,r5,r6,r7,lr} (0xE92D40F0), return 0xFFBF9044
trampoline    erased ROM 0xFFEC0060, MOV/ORR to absolute hook (I-cache)
```

Measured cost on hardware, M size, same scene:

```text
hook off                     ~2 s
capture hook, style applied  ~11 s
Apply to last JPEG           ~40 s
```

The hook function itself finishes in well under a second.  The remaining time
is the price of writing the frame, detailed in section 8.

---

## 2. Where the capture call comes from

`JpegEncodePath` (`0xFFBF9040`) is called once per capture from
`0xFFABA3D0`, inside the develop function at `0xFFAB8F90`:

```text
ffaba3cc  add  r0, sp, #284        ; struct at sp+0x11c
ffaba3d0  bl   0xFFBF9040
ffaba3d4  ...                      ; return address seen by the hook
```

Normal still capture takes this path, not `ProcessJpegEncodePath`.  The
argument struct was observed at `0x0015BF84` (caller `sp + 0x11c`).

`JpegEncodePath` only reads a few fields:

```text
+0x04   ldr   r1, [r7, #4]      address handed to SetEDmac 0xFFCADCA0
+0x08   ldr   r1, [r7, #8]      PackMemory suite for SetEDmacForMemorySuite
+0x10   ldrb  r2, [r7, #0x10]   byte index
+0x11   ldrb  r3, [r7, #0x11]   byte index (style/quality)
+0x24   str   ...               result word
```

Observed struct (one shot, addresses move between shots):

```text
+00  0x10A00064   JPEG bitstream staging area, not the image
+04  0x17ED9DC0   high-memory buffer used by the encoder path
+08  0x005FE0F4   PackMemory suite, resolves to a 2 MB JPEG output buffer
+0C  low memory    changes per shot
+10  byte 0x07
+11  byte 0x01
+14  0x107B13A0   empty at encode entry
+18  0x1084C568   monotonically increasing values, a statistics buffer
+1C  0x0015C028   pointer to a small sub-structure on the caller stack
+20  0x00000001
```

Two traps here:

- `+0x10` and `+0x11` are **bytes**, not pointer halves.  Reading the struct
  as nine words makes them look like a pointer.
- `+0x08` is a **PackMemory suite** (`MemSuite`/`MemChunk` strings at
  `0xFFD013B4` / `0xFFD013C0`), and it describes the JPEG **output**: its
  chunk data is 2 MB and filled with `0x0F` at encode entry.  It is not the
  YUV input.

The suite walk, for reference:

```text
GetFirstChunkFromSuite   0xFFD03548   returns [suite+0x10] - 4
GetMemoryAddressOfMemoryChunk 0xFFD031B4
                                      [chunk+0x18], or [chunk+0x1c] when
                                      [chunk+0x24] == 1
```

---

## 3. The DMA arms

`SetEDmac` is `0xFFCADCA0` (`push {r4,lr}` at entry, return `0xFFCADCA4`).
Its descriptor programming lives in `0xFFCAD1C4`, which writes eight words to
`0xC0F0400C + channel * 0x100`.

One capture produces exactly four arms:

```text
ch10  0x10D59E90  flags 0x60000000   read,  caller 0xFFBFB3A4
ch4   0x17EDCE00  flags 0x20000000   write, caller 0xFFBF9330
ch10  0x10A3AFA4  flags 0x60000000   read,  caller 0xFFBF935C
ch10  0x10A14E40  flags 0x20000000   write, caller 0xFFBF9400
```

The two `ch10` calls come from inside the encoder setup that
`JpegEncodePath` invokes, and the addresses are **not row aligned**:

```text
0x10A3AFA4 mod 8544 = 4676
0x10A14E40 mod 8544 = 2212
```

Reading the descriptor window gave no transfer size (`0x0FFE0FFF`,
`0x00000001`), so the extent lives in the encoder core, not in the DMA
descriptor.

---

## 4. Locating and identifying the frame

### 4.1 Stride

Sampling the read address and correlating rows gives an unambiguous stride:

```text
stride bytes=8544  px=4272  sad=4439  ctrl=28450
```

`8544 / 2 = 4272`, the 450D full-resolution width.  The correlation minimum
is 5-6x below the control offset, so this is not a harmonic.

### 4.2 Base

Fingerprinting one 8544-byte row at each arm and matching it against the
decoded JPEG rows of the same shot gives, for **M** size:

```text
0x10A14E40  matches JPEG row 0/1   MSE 13 / 19   <- top-left of the frame
0x10A3AFA4  matches row ~366       MSE 1858      (unaligned sample)
0x17EDCE00  no match               MSE 397k      (not image data)
```

`0x10A14E40` is therefore the M-size frame base.

#### Base depends on JPEG size

L and S use different origins.  The encoder ch10 write arm is a small header
before the row-aligned frame origin:

```text
size  ch10 write   frame base    offset from M
L     0x10A00064   0x10A00080    -10 rows
M     0x10A14E40   0x10A14E40      0
S     0x10A1D3D0   0x10A1D400     +4 rows
```

The header is 28 bytes for L and 48 bytes for S.  Using the M base for L left
the first 10 rows unstyled (visible as a colour band in a mono capture);
using it for S would leave the last 4 rows unstyled.

The hook selects the origin from `pic_quality` bits 8-11 (`0` L, `1` M,
`2` S).

### 4.3 Vertical mapping

A 64 KB write at `0x10A3AFA4` appears as JPEG rows 13-18.  The address is
`0x10A3AFA4 - 0x10A14E40 = 156,004` bytes into the frame, i.e. 18.26 rows:

```text
18.26 * (2056 / 2848) = 13.2
```

which matches the observed first affected row exactly.  The JPEG is a 0.7228
scale of the develop frame: 3088/4272 = 2056/2848.  This holds even when the
camera is set to M size; the develop buffer stays full resolution.

### 4.4 Pixel format

Two write tests settled the layout.  A band written as `00 EB 00 EB` came out
**white**; the same position written as `80 EB 80 EB` came out **green**.
With the sampled data showing luma in the odd bytes and slowly varying chroma
in the even bytes, the layout is:

```text
UYVY:  Cb  Y0  Cr  Y1      (2 bytes per pixel, 4:2:2)

luma    unsigned 0..255
chroma  signed, 0 = neutral (stored as two's complement, so -1 is 0xFF)
```

The green band is the tell: writing `Cb = Cr = 0x80` means -128 in both axes,
i.e. maximum chroma.

An earlier assumption of YUV12 (`U Y V Y Y Y`) produced exactly that green
band and cost a round trip.  The byte order of a 32-bit word read through the
CPU is little-endian, which also misleads when reading word dumps: `0xad019e22`
in memory is `22 9e 01 ad`.

---

## 5. Negative results worth keeping

These were tried and are known not to work on this port; they save time later.

| Attempt | Result |
|---|---|
| Trampoline cave at `0xFFEC0080` | hangs in `ps_probe`; the erased area is fine below `0x80` (romjpeg uses `0x00`/`0x20`/`0x40`, ps_post `0x60`) |
| Paint `arg+0x00` (4 KB, then 64 KB) | no visible change; `0x10A00064` is a JPEG/bitstream staging area in 8512-byte blocks (`0x2140`), not image |
| Treat `arg+0x08` as YUV input | it is a PackMemory suite whose chunk is a 2 MB JPEG output buffer |
| Paint 256 KB at four candidate bases at once | crashed the camera twice; at least one candidate held live control data |
| Paint through the bit-30 alias (`addr | 0x40000000`) | not a mirror of the frame: image check fails, nothing written.  This port is `CONFIG_VXWORKS`, so the alias bit is 28: `0x10A14E40` is already the uncached alias of `0x00A14E40` |
| Chroma LUTs during the frame sweep | ~3 s; the 24 MB stream evicts the 512-byte tables every pixel |
| `Clean_d_cache`-only theory | the plain-copy baseline is 0.44 s, so the flush is not the cost |

Rule that came out of the crash: never write to an address that has not been
proven to be image data, and validate several rows across the frame before
the first store.

---

## 6. Timing measurements

Hook entry count and duration, measured inside the hook with
`get_ms_clock_value()`, and wall-clock time from shutter press:

```text
rows written   bytes    wall time   hook time
64             0.55 MB  1.7 s       219 ms
512            4.4 MB   3.1 s       692 ms
1024           8.7 MB   4.7 s       289 ms
2848 (ALL)     24.3 MB  11 s        968 ms
```

Subtracting the ~1.6 s baseline gives about **0.36 s per MB written**, or
~2.8 MB/s of effective cost, and it is paid *after* the hook returns.  The
hook's own timer stays under a second.

Properties of that cost:

- proportional to bytes written, not to bytes changed: an identity transform
  (Neutral style) costs the same as a strong one;
- independent of the JPEG size: styled 1.59 MB vs unstyled 1.79 MB, yet the
  styled shot is the slow one;
- absent when nothing is written: dry-run mode returns in ~1.6 s total;
- not caused by the patch itself: with the hook installed but not writing, the
  camera is as fast as with no hook.

Therefore the floor for a full-frame capture-time style on this camera is
about 9 s, and it is a memory behaviour of the frame buffer, not arithmetic
in our code.  Given `Apply to last JPEG` takes ~40 s, the capture path is
still about 3.6x faster.

The same numbers, together with the PC editor timings, are recorded in
`../picture-style/README.md` section 7.6.

---

## 7. Implementation in `modules/ps_post`

`ps_post_capture.c`, opt-in through `Capture hook` in the Picture Styles menu,
**off by default**.  The choice is a `CONFIG_INT` (`ps_post.capture`), saved
with the module config on menu exit; when enabled it is installed by
`ps_capture_init()` at module load.

- patches `JpegEncodePath` at `0xFFBF9040` through a short branch to an
  erased-ROM trampoline at `0xFFEC0060`, which builds the absolute hook
  address in the I-cache (MOV/ORR, no data literal); a direct branch only
  works while the TCC relocate block lands within 32 MB of the ROM.
  Restored when the option is turned off or the module unloads;
- runs only for a JPEG-only capture.  On the 450D, 2f and 31 keep the
  remembered JPEG size, while 30 carries the actual capture format
  (`3010000` JPEG, `3060000` RAW, `3070000` RAW+JPEG).  RAW-only and RAW+JPEG
  return with `g=200`.  A RAW+JPEG probe shows separate DMA paths, but styling
  the JPEG produced a corrupted output image in testing while the CR2 stayed
  intact; keep RAW+JPEG skipped.  Property 2f supplies the JPEG size for the
  L/M/S frame origin.  Because a quality change made without a restart may not
  notify module handlers, 30 is re-read once per second while the hook is
  enabled (skipped during shutdown or capture);
- reads the current style from the same tables used by the post path;
- a completely neutral style (gains 256, saturation 256, nominal curve,
  sharpness 0, no vibrance/split) skips the frame pass entirely (`ON no-op`);
  identity saturation skips the chroma multiplies, and identity gains use an
  exact four-multiply matrix shortcut.  The general Q12 matrix is kept for
  other gains;
- applies, in this order: colour gains, five-point tone curve, saturation,
  horizontal 3-tap unsharp mask; mono styles instead use the style's RGB
  weights (0..256), then the curve, then the tint, with gains and saturation
  ignored, matching the post path;
- the gains are folded into a single 3x3 Q12 matrix
  `A_in * diag(r,g,b) * A_inv`, so no RGB round trip per pixel;
- the tone curve is interpolated from the style's five control points in
  registers (no LUT, no cache pressure);
- sharpening runs through an 8.5 KB row buffer so the frame is still read
  once and written once;
- applies **once per shot**: a 32-sample luma signature of the frame is stored
  after the transform, and repeat entries for the same frame are skipped;
- validates five rows (four x positions each) with an image-data check before
  writing anything, and reports the mask in the menu (`g=1f` = all rows);
- status line `ON g=1f i1 a1 400ms`: guard mask, hook entries, actual
  applications, accumulated hook time.  `ON RAW skip` means the last entry
  was a RAW-only preview and no frame was written.

Debug options kept for future work: `Capture rows` (limits the write) and
`Capture dry` (counts entries, writes nothing).

Not applied at capture time: vertical sharpening (needs two rows of state
across the frame).  Full unsharp behaviour remains available in the post path,
which also runs at capture resolution without the 0.36 s/MB memory cost.

### 7.1 Hook installation: the erased-ROM trampoline

Two failures shaped this.

**Direct branch.** The first version branched straight from `0xFFBF9040` to
`ps_capture_hook`.  A direct ARM `B` only reaches +/-32 MB, and the TCC
relocate block is a plain `malloc()` of the module set that can move between
the small heap and `shoot_malloc` (see `src/module.c`).  A build that shrank
the module (removing `Capture alias`) crossed a pool boundary and the log
said:

```text
capture hook: unreachable
```

Nothing was patched, so the style was never applied.  A reboot may move the
block back, but the direct branch is luck, not a design.

**Data literal.** The next version borrowed `romjpeg`'s trampoline:

```text
0xFFBF9040   B 0xFFEC0060            (0xEA0B1C06)
0xFFEC0060   ldr pc, [pc, #-4]       (0xE51FF004)
0xFFEC0064   .word ps_capture_hook
```

The literal is not written to ROM: `patch_memory()` fakes it in the **data
cache**.  That fake is fragile.  `ps_cap_install()` and `ps_capture_apply()`
called `clean_d_cache()`, and the FIO path used by `ps_log()` performs cache
maintenance too.  After a shot the camera hung and `Debug -> Memory patches`
showed:

```text
ps_post: capture literal: Patch ffec0064 overwritten
         (expected 7b1e4a0, got ffffffff)
```

The cave then executed `ldr pc` with `0xFFFFFFFF`.  The trampoline and target
words survived because those are faked in the I-cache; only the data literal
was erased.

The frame was not the reason for the clean: `CONFIG_VXWORKS` is defined on
this port, so `0x10A14E40` is already the uncached alias of `0x00A14E40`
(bit 28).  CPU stores go straight to DRAM.  The cleans added nothing and
erased data fakes that other patches may rely on.

**Instruction-only trampoline.**  The cave now builds the absolute address
from four MOV/ORR words and jumps with MOV PC, all patched through
`patch_instruction()` (I-cache only):

```text
0xFFBF9040   B 0xFFEC0060            (0xEA0B1C06)
0xFFEC0060   mov r12, #lo            (0xE3A0C000 | lo)
0xFFEC0064   orr r12, r12, #b1<<8
0xFFEC0068   orr r12, r12, #b2<<16
0xFFEC006C   orr r12, r12, #b3<<24
0xFFEC0070   mov pc, r12             (0xE1A0F00C)
```

For a hook at `0x07B1E4A0` the words are
`E3A0C0A0 E38CCCE4 E38CC8B1 E38CC407 E1A0F00C`.  ARMv5 has no MOVW/MOVT; a
byte shifted by 8/16/24 is still a valid ARM rotated immediate, so four
instructions suffice.  `mov pc, r12` rather than `bx` keeps the core in ARM
state.

`ROM1.BIN` has `0xFFEC0000`-`0xFFEC011F` as 288 bytes of `0xFF`.  `romjpeg`
owns `0x00`, `0x20` and `0x40`; `ps_post` uses `0x60`-`0x73`.  `ps_probe` at
`0x80` hung, so stay below it until that is re-tested.  Multiple patches in
one cache line are safe: `cache_patch_single_word()` writes one word and
preserves the rest.

Install order: the five cave words, then the target branch.  Removal restores
the target first; if that fails, the cave stays.  This module no longer calls
`clean_d_cache()` at all.  The log records `hook=`, `cave=`, `branch=`, the
patch mask and the five code words.

---

## 8. Platform pitfalls found on the way

These cost real time and are not obvious from the ROM:

1. **Module name and strings.**  A new `.c` file in a module must not include
   `<module.h>`: `module_strings.h` defines the same non-static object in
   every translation unit that includes it, so a second file breaks the link
   with `multiple definition of __module_strings_<name>`.  Include
   `<dryos.h>` and `<menu.h>` instead.
2. **`snprintf` in ML does not support `%u`.**  It prints a literal `u`.
   `%d` and `%x` work; cast unsigned values to `int`.
3. **Menu `.priv` with `.choices` stores the choice index**, not the value.
   Map it through a table if the menu labels are numbers.
4. **`CBR_SHOOT_TASK` runs after the capture pipeline** on this build, not
   before: resetting per-shot state there wipes counters that were already
   filled.  Derive the per-shot boundary from the data instead.
5. **`module_info_t` has no `cb_pre_shoot` member** even though the
   `MODULE_CB_PRE_SHOOT` macro exists.
6. **Byte writes are expensive, word writes are not.**  Byte-at-a-time access
   to the frame measured ~4 s; 32-bit words with eight in flight gave ~0.45 s
   for the same 48 MB of traffic.

---

## 9. Open items

- Verify `g=1f` and `a=1` at S and L sizes; only M has been re-checked since
  the guard was made layout-aware.
- Parity check: same style through the capture hook and through
  `Apply to last JPEG`; expect matching colour and contrast, with the post
  path only adding vertical sharpening.
- Vertical sharpening at capture time, if it is judged worth ~0.1 s and the
  two-row state.
- Style strengths were tuned against the post path.  The capture path now
  applies exactly once, so the two should agree; confirm with a strong style.

---

## 10. Code and tooling

```text
modules/ps_post/ps_post_capture.c   capture hook implementation
modules/ps_post/ps_post.c           menu, init/deinit
modules/ps_post/ps_post_style.c     style tables
modules/ps_probe/ps_probe.c         probe used for all the measurements above
```

`modules/ps_probe` still contains the documented probes: `Analyze DMA source`
(statistics and stride), `Fingerprint arms` (row matching), `Log all DMA arms`,
`Style top 16 rows`, and the guarded paint tests.  It is a diagnostic module,
not part of the shipped feature.
