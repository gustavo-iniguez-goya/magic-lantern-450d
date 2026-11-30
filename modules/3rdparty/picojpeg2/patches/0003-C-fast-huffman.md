# Spike C — 32-bit bit reservoir + fast Huffman table

## What it does

Two changes in `picojpeg.c`:

1. **32-bit entropy reservoir.**
   The header/marker reader still uses the original `gBitBuf`/`gBitsLeft`
   16-bit path.  A separate entropy reader keeps up to 32 bits:

   ```c
   static uint32 gEntBits;
   static uint8  gEntBitsLeft;
   ```

   with `entReset()`, `entFill()`, `entPeek(n)` and `entSkip(n)`.
   `getBits2()` and `getBit()` now read from this reservoir, so the
   bit-at-a-time fallback also benefits from fewer refills.

2. **Fast Huffman lookup.**
   `HuffTable` gains `uint16 mFast[512]` (`PJPG_FAST_BITS = 9`).  Entries are
   `0` for a miss, otherwise `(code_length << 8) | decoded_value`.  Codes
   longer than 9 bits leave a zero and fall back to the existing
   bit-at-a-time loop.  Four tables * 512 * 2 bytes = **4 KB of BSS**.

   `huffCreate()` now takes the value array and fills the fast table after
   building the canonical min/max/valptr tables.  The fill loop bounds-checks
   the target index, so a malformed/oversubscribed DHT cannot write past the
   512-entry table; the affected entry falls back to the slow path.

3. **Restart-marker handling.**
   At a restart boundary the stream is byte aligned.  `entFlushToInput()`
   pushes whole unread bytes back into `gInBuf` before `processRestart()`
   scans for the marker; the remaining partial byte is pad data and is
   discarded.  After the marker, `entReset()` / `entFill()` prime the
   reservoir again.  The `fillInBuf()` push-back reserve is increased from 4
   to 8 bytes because `entFlushToInput()` can push up to four bytes on top of
   the two bytes `getOctet()` may already have stuffed back.

## Why

`reduce=1` (the current `lvfocus` Fast path and `bolt_det`'s `JPEG 1/8`
source) already skips AC dequantisation, IDCT and chroma conversion.  What is
left is mostly entropy decoding.  picojpeg's Huffman decoder reads one bit at
a time; a 9-bit table covers most baseline JPEG codes in a single lookup.
The 32-bit reservoir also reduces refill overhead for the long-code fallback.

## Host measurements

848x560 4:2:2, gcc `-O2`, best of 3:

| path | baseline | C (with luma-only) | C with luma-only disabled |
|---|---:|---:|---:|
| full | 11.89 ms | **4.75 ms** (2.50x) | 8.39 ms (1.42x) |
| 1/8  | 4.81 ms | **2.14 ms** (2.25x) | 2.16 ms (2.23x) |

Other host results:

* 4272x2848 full: 253 ms -> 114 ms (2.22x); 1/8: 87 ms -> 46.5 ms (1.87x).
* 160x120 full: 0.63 ms -> 0.30 ms; 1/8: 0.30 ms -> 0.14 ms.

**Output validation:** with luma-only disabled (`pjpeg_set_luma_only(0)`),
C's full and 1/8 checksums match the original picojpeg exactly on 4:2:2,
4:2:0, 4:4:4, grayscale, RST1/RST4 restart-marker and truncated JPEGs.
Progressive JPEGs still fail cleanly with error 37, as before.

## Cost and risks

* +4 KB BSS per module that uses the fast table.  If that matters, set
  `PJPG_FAST_BITS` to 8 (2 KB); if the hit rate is poor, 10 (8 KB).
* Fast-table build runs per image.  It is small (2K writes for four tables),
  but for very small thumbnails it is a larger share.  A future optimisation
  is to cache the tables when the DHT segment is unchanged.
* Long codes (> 9 bits) take the slow fallback; this is expected and still
  correct.
* Restart-marker handling is the main correctness risk.  It was tested with
  `cjpeg -restart 1` and `-restart 4` images, but test with real Canon files
  before relying on it.  Canon LV/still JPEGs normally do not use DRI.
* The 32-bit reservoir assumes `unsigned int` is 32 bits (true on ARMv5 and
  the host).

## Apply

```sh
cd <repo root>
patch -p1 < modules/3rdparty/picojpeg2/patches/0003-C-fast-huffman.patch
```

Apply after B.  The fast table is an internal change; no API change.
