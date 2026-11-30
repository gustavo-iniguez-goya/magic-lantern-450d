# Pano improvements

Working notes for the next Pano changes.  The list is ordered by the agreed
priority: the **phase timing instrumentation** is the first item and is
already done; **YUV12 is the first major image-pipeline change**, ahead of the
search/composite optimizations.

Current baseline: 450D, **ROM build** (`ML_JPEG_DECODER=rom`), pano `1/2`
output at `B:/DCIM/PANORAMAS`, log at `B:/ML/LOGS/PANO.LOG`.

Tick an item only when the change is implemented *and* built into the module.

## Measured baseline (2026-11-26, YUV12 build)

| Run | decode | plan | compose | crop | jpeg | total | estimate |
|---|---:|---:|---:|---:|---:|---:|---:|
| 1/2, 2 frames | 18.4 s | 212.5 s | 19.8 s | 6.2 s | 0.9 s | **258.4 s** | 25 MB |
| 1/2, 4 frames | 36.9 s | 638.4 s | 42.3 s | 8.3 s | 1.0 s | **727.7 s** | 45 MB |
| 1/4, 6 frames | 16.6 s | 101.2 s | 16.1 s | 2.5 s | 0.4 s | **137.7 s** | 57 MB -> 1/4 |

Findings:

- Alignment was the bottleneck: **212.5 s per 1/2 pair**, 20.5 s per
  1/4 pair.  The old pairwise NCC evaluated about **301 M samples** at 1/2
  and 28.5 M at 1/4, both at a nearly constant 1.4 M samples/s.
- Decode doubled after YUV12: the ROM YUV was converted to RGB and then back
  to YUV12.  At 1/2 that is 9.0-9.3 s/frame even though the hardware decode
  itself is about 0.2 s.
- Compose (18-42 s) and crop (6-8 s) were byte-wise uncached loops; the crop
  scan was column-major and then `memmove()`d the whole canvas.
- YUV12 itself worked: the 2-frame 1/2 estimate fell to 25 MB and the 4-frame
  run fit.  Later allocation logs showed the real shoot pool is about 27 MB
  after the relocation block and the module set, not the theoretical 46 MB.
  Six 1/2 frames alone are 26.1 MB, so **5-6 frames must use 1/4**; 1/2 is
  for 2-4 frames.  A true 6 x 1/2 needs a streaming/re-decode pipeline.

Expected after the alignment/decode/compose round (to be verified on card):

| Run | Before | Current |
|---|---:|---:|
| 1/2, 2 frames | 258 s | 10 s |
| 1/2, 4 frames | 728 s | 25-30 s (includes the 1/4 probe) |
| 1/4, 6 frames | 138 s | 13-16 s |
| 1/2, 6 frames | not supported (needs streaming) | - |

---

## 1. Phase timing instrumentation  `[x]`

Added to the existing log lines (all in ms):

```text
scan+meta Nms
decode 1/2 Nms
decoded 2 frames scale=2 in Nms
pair 1/1 dx=... dy=... theta=... match=... find=Nms theta=Nms
phases plan=Nms compose=Nms crop=Nms
stitch scale=2 Nms
bmp ... ok=1 Nms
jpeg ... ok=1 Nms
done Nms
```

- `decode i/N` is the per-frame decode/rotation.
- `pair ... find=` is `pano_find_shift()` including the luma build and NCC;
  `theta=` is `pano_refine_theta()` including its own luma rebuild.
- `phases plan` is `pano_plan_pairs()` (the sum of the pair lines plus the
  pair log writes), `compose` is the gain/seam/composite frame loop, `crop`
  is the Auto-crop scan and `memmove`.
- `stitch` is the whole `pano_stitch()` call; `done` is the whole run.
- Log writes are card I/O.  The pair/gain logs inside a measured phase inflate
  that phase; compare with `stitch`/`done` before drawing conclusions.

**Why first:** the 2-3′ status hint is not a profile.  These numbers show
whether the next work should go to decode, alignment, compositing or save.

---

## 1b. Diagnostics and log I/O  `[x]`

- `[x]` Replace `%%` in the pair/canvas log formats with `pct` so the Canon
  `vsnprintf` does not shift the following `%d` arguments.
- `[x]` Log `decoder=%s` in the model line (`pano_decoder_name()`).
- `[x]` Remove the `mkdir ... failed rc=1` log; rely on `FIO_CreateFile()`
  to create the folder.
- `[x]` Buffer all `pano_logf()` lines in an 8 KB RAM buffer and flush once
  at the end of `pano_run()` (after the frames/canvas are freed).  Flush in
  `pano_deinit()` as well.  This removes the card writes from the measured
  phases and from the memory-pressure window.
- `[x]` ROM decode policy: user-selected `Decoder = ROM` works; `Auto`
  still needs an acquire policy and the pico `-1011` fallback (item 7).

---

## 1c. ROM decoder output slack  `[x]`

The ROM hardware writes whole MCU rows/columns past the nominal
`sw x sh` image.  The old 4 KB tail was overrun at 1/8 (534x356): the
memcheck tail guard was overwritten (`over=+32`) and the next block was at
risk.  `jpeg-rom-decode.c` now reserves `RJ_DEC_OUTPUT_SLACK` (256 KB) after
the packed frame; the visible stride and `out->bytes` are unchanged.
The 1/8 output still overruns by more than that, so Pano now uses 1/4 for
the overlap probe and clamps ROM 1/8 to 1/4.  The 256 KB slack remains for
the 1/4 and 1/2 outputs.

---

## 1d. Module relocation header alignment  `[x]`

The module relocation block was `malloc(size)` and returned `0x07ad50f4`
(20 mod 32).  Its memcheck header shared a cache line with the first module
data (`pano_status`), producing the `mem: ID error ptr=17ad50d4` sweep report.
`module.c` now allocates `size + 32`, aligns the image to 32 bytes and passes
the aligned pointer to `tcc_relocate()`.  The 31 extra bytes are never freed
because the relocate block lives until reboot.  The temporary BOOT.LOG
stage markers (`pano start / probe dec / ... / saved`) were removed once the
1/4 probe and the 5-6 frame cap stabilized; the diagnostics now stay in
PANO.LOG, which still has the pair/frame/phase lines and flushes.

---

## 2. YUV12 pipeline  `[x]`

Priority: **first major change** (user choice).  This is primarily a memory /
bandwidth change, with a large decode/save CPU win on the ROM path.

**Impact on pano generation**

- Frames and canvas drop from 3 bytes/pixel to 1.5.  For 1/2 L, a frame is
  about 4.4 MB instead of 8.7 MB; 6 frames are about 26 MB instead of 52 MB.
  The real shoot pool is about 27 MB; 1/2 fits 2-4 frames, while 5-6 use
  1/4.
- The source is YUV and the ROM encoder wants YUV.  Keeping YUV avoids the
  decode→RGB→YUV round trip, which currently costs a full-frame CPU copy on
  the ROM decode and another in-place conversion before encoding.
- Compositing moves 1.5 bytes/pixel instead of 3.  Y is blended per pixel;
  U/V per 2×2 block.
- The ROM decoder already produces YUV.  A YUV path can keep it (rotate the
  planes for portrait) and avoid the RGB frame entirely for landscape.

**Risks / work**

- Blending gain and the Auto seam should be decided on Y.  U/V need the same
  seam but at half resolution; per-channel RGB gains do not transfer directly,
  so compute Y/U/V gains from the overlap means.
- Pico decode must write YUV12 directly (2×2 chroma average) or convert per
  MCU; that also removes the full RGB frame from the pico path.
- Portrait rotation must rotate Y and the half-resolution U/V planes.
- Cylindrical mapping must sample U/V at half resolution.
- The memory estimate, the 20 MB cap, `pano_rgb_alloc()` sizes and the overlap
  guard all change to 1.5 bytes/pixel.
- BMP/Both still need an RGB conversion for the BMP writer; JPEG-only is the
  direct YUV case.
- The encoder needs a YUV entry point (the ROM encoder already has
  `jpeg_rom_encode_yuv()`); the canvas must reserve space for the JPEG tail or
  use a separate output buffer.
- Crop must move Y and the U/V planes; the coverage mask is unchanged.

**Expected:** biggest quality/scale win; less bandwidth and fewer full-frame
conversions; high implementation effort and the highest regression risk.

**Implemented (2026-11-26):**

- Frames and canvas are packed YUV12 (`U,Y0,V,Y1,Y2,Y3`, `yuv12_stride()`).
  The RGB frame is a decode/conversion temporary only.
- ROM landscape (`orientation == 1`) keeps the decoder's YUV directly: it is
  copied into a cacheable frame and both YUV->RGB and RGB->YUV are skipped.
  Pico and portrait still produce a rotated RGB frame, then
  `pano_finish_frame()` converts it to YUV and frees the RGB.
- The estimate uses 1.5 bytes/pixel for frames/canvas and one 3-byte RGB
  temporary for the decode peak.
- The compositor blends Y per pixel and U/V per group; gain is computed per
  Y/U/V component; Auto seam and coverage stay per pixel.
- The canvas padding columns to a multiple of 4 are filled from the last pixel.
- JPEG output uses `jpeg_rom_encode_yuv()` into a separate 12 MB buffer;
  BMP converts each YUV row with `yuv12_row_to_rgb()`.
- Crop is an offset (`pano_image_t.top`), not a `memmove()`.  The first
  visible row is rounded so the encoder's cropped pointer stays 32-byte
  aligned; BMP uses the same offset.

Memory effect: 1/2 L frames are about 4.4 MB instead of 8.7 MB; the 2-frame
1/2 estimate drops to roughly 23 MB, the 4-frame L 1/2 to roughly 44 MB, and
6 L 1/2 does not fit: the six frames alone are 26.1 MB and the canvas needs
~9 MB.  5-6 frames use 1/4; a true 6 x 1/2 needs streaming.  Re-measure after
the first camera run.

---

## 3. Bilinear / box resampling  `[ ]`

Quality change, not a cost reduction.  Do it selectively.

**Impact on pano generation**

- 1/2 currently uses nearest-neighbour downsampling, which aliases and shows
  2×2 blockiness at 3 MP.  A **2×2 area/box average** is the correct
  anti-aliasing filter for an integer 2× reduction and is cheaper than true
  bilinear.  For 1/4/1/8 a box filter over the scale footprint is also
  correct; the source is in the pico MCU buffer, so the extra reads are mostly
  cache.
- The cylindrical compositor uses nearest (`sxq[x] >> 16`, `invc`), which
  produces jagged edges and shimmer.  **Bilinear only in the cylindrical
  compositor** (and possibly the seam feather) visibly improves those edges.
- Keep nearest for the NCC, gain sampling and seam-error statistics; they are
  statistics, not output pixels.

**Cost**

- The cylindrical bilinear sample is 4 reads/pixel from **uncached** frame
  memory unless the frames become YUV/cacheable; this can be a significant
  bandwidth increase.  The 1/2 box filter is 4 reads/output, 1/4 is 16, 1/8
  is 64; the source is hot in the MCU buffer.
- Do not apply bilinear everywhere.  A menu option (`Resample: Nearest /
  Smooth`) or “box at 1/2, bilinear only for cylindrical” keeps the cost
  predictable.

---

## 4. Alignment search cost  `[x]`

**Implemented (2026-11-26):**

- One step-4 luma and one step-16 luma per frame, built once in
  `pano_align.c` and freed before the canvas is allocated.
- Coarse full search at step 16; medium refine at step 4 around the best two
  well-separated coarse peaks; final +-2 px refine directly on the Y plane.
- Coarse/medium use SAD; only the final match percentage uses NCC.  Medium
  SAD samples at 2x4 and searches +-4 medium pixels around two coarse peaks.
- `pano_refine_theta()` reuses the cached step-4 luma instead of rebuilding
  a step-2 pair.
- For 4 frames, if the menu `Overlap` hint says 1/2 will not fit, a 1/4
  probe decodes and aligns the frames, measures the real `sum dx` (x2 for
  1/2), and uses that for the 1/2 estimate.  A high real overlap no longer
  falls to 1/4 just because the hint is at 33%.  5-6 frames are hard-capped
  to 1/4 because the real shoot pool is about 27 MB.  1/4, not 1/8: the ROM
  1/8 output writes beyond its nominal buffer; Pano clamps ROM 1/8 to 1/4.
- A luma allocation failure now returns `P2_ERR_NO_MEMORY`, so the normal
  retry drops to 1/4 instead of stitching on a blind overlap hint.

Expected sample count is about 5-6 M per 1/2 pair instead of 301 M.  The
`pair ... find=` line should fall from ~212 s to about 2 s at 1/2 and
from ~20 s to well under a second at 1/4.

## 5. Compositing fast path  `[x]`

**Implemented (2026-11-26):**

- Translation mode splits each row into alpha==0 (skip/fill fringe),
  narrow feather, and alpha==256 direct-copy runs.
- Direct runs skip the canvas read; gain is applied with 256-byte Y/U/V LUTs
  only when the gain is not 256.
- Aligned 4-pixel groups are copied with three 16-bit stores per group
  (YUV12 is 6 bytes/group).  Gained or unaligned groups build the 6-byte
  group in registers and write the same three halfwords, so the per-pixel
  gain path no longer does six uncached byte stores per group.
- Auto crop is an offset, no `memmove()`; translation crop comes from the
  frame rectangles, cylindrical crop uses a row-major mask scan.
- The cropped row is rounded so the ROM encoder gets a 32-byte-aligned
  pointer without copying the canvas.
- Translation no longer clears the whole uncached canvas; only the common
  top/bottom fringes are zeroed (a superset of the uncovered pixels).
  Cylindrical keeps the full clear for its corners.
- Coverage is packed to **one bit per pixel**: 6.5 MB -> 0.8 MB at 6 x 1/2.
  The estimate and stitch check also add 1 MB of module/relocate headroom.
- The log is flushed at the probe, decode, pair, frame-gain and phase
  boundaries so the next crash leaves the last completed stage on card.

Expected compose drops from 18-42 s to a few seconds; crop from 6-8 s to
well under a second.

## 6. Reduce gain/seam sampling  `[ ]`

- Gain every 8×8 instead of 4×4; seam error every 2nd column and 8th row.
- Restrict `pano_choose_seam()` to a window around the expected cut.
- Small quality impact, noticeable cost reduction on large overlaps.

---

## 7. ROM decode policy / pico fallback  `[ ]`

- The current build is ROM; `Decoder = ROM` acquires the backend and is the
  fast path.  `Auto` only uses ROM when another module already selected it.
- Decide the one-shot policy: a stitching-only Pano can acquire ROM for the
  merge; documents that pico-based modules cannot use the backend afterwards.
- Implement the `-1011` fallback: a pico module with a stored
  `Decoder = ROM` should log “ROM decoder not built; using Pico” and continue
  instead of failing.

---

## 8. Scaled pico IDCT  `[ ]`

- For 1/2/1/4/1/8, use only the low-frequency DCT coefficients
  (4×4/2×2/1×1) and skip the full 8×8 IDCT.
- Entropy decode remains, but the IDCT cost drops sharply.  Medium/high
  effort; large win only for pico builds.

---

## 9. Cacheable vs uncacheable buffers  `[x]`

**Implemented (2026-11-26):**

- `pano_cpu_alloc()` uses `MEM_TEMPORARY` without `MEM_DMA`, so decoded
  frames, RGB temporaries and rotate buffers are cacheable.
- `pano_rgb_alloc()` remains the DMA/uncached path for the canvas and the
  JPEG output buffer, which the ROM encoder reads.
- `pano_ranges_overlap()` still normalises the cache alias, and the srm
  refusal check is unchanged.
- Cacheable buffers are cleaned **before** they are freed, so a later DMA
  allocation cannot be corrupted by a dirty-line eviction from the old
  block.  The same guard is in `pano_read_file()`.

Still worth watching: the allocator name for the large `buf frame` lines.
The canvas must stay uncached; the frames only need to be cacheable.

## 10. Batch log I/O  `[x]`

- `pano_logf()` opens and closes the card file for every line.  Buffer the
  run’s lines and write once, or keep the file open for the run.
- Mostly removes I/O from the measured phases and makes the timing numbers
  cleaner.

---

## 11. Avoid re-decoding on fallback  `[ ]`

- The pre-decode estimate should prevent 1/2 attempts that cannot fit.  If a
  post-align canvas check still fails, the retry decodes every frame again.
- A “decode once, choose the canvas scale” path would save time, but is a
  larger refactor.

---

## 12. Other NOTES next steps (not scheduled yet)

- [ ] Lens-distortion correction and horizon-roll/homography if needed.
- [ ] Multi-row / vertical pans after a real global alignment model.
- [ ] Optional sidecar with source names, offsets/angles and focal.
- [ ] Automatic “stitch after the last frame” if the sequence is useful.

---

## Suggested order

1. `[x]` Phase timing instrumentation.
2. `[x]` Diagnostics and log I/O (`%%`, decoder log, mkdir noise, RAM log
   buffer flushed after the image buffers are freed).
3. `[ ]` ROM decode policy: use `Decoder = ROM` on ROM builds; `Auto`
   acquire policy and pico `-1011` fallback.
4. `[x]` **YUV12 pipeline** (frames/canvas at 1.5 bytes/pixel, decode RGB
   temporary, YUV JPEG output, BMP row conversion).
5. `[x]` Luma cache + multiscale SAD/NCC + cheaper theta.
6. `[x]` Translation compositing fast path + gain LUT; crop offset instead
   of memmove.
7. `[ ]` Reduce gain/seam sampling.
8. `[ ]` Scaled pico IDCT.
9. `[ ]` Selective box/bilinear (box at 1/2, bilinear in cylindrical).
10. `[x]` Cacheable frames (canvas/JPEG output stay DMA); re-decode
    avoidance and the remaining NOTES items are still open.

Re-measure with the phase timings after each step.  With the log buffered,
the measured phases should now reflect compute rather than card I/O.
