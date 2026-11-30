# 450D ROM JPEG encode/decode investigation

Status: **stages 1-4 done; one-shot file decode validated on hardware.**  The
hardware decoder works through the IMPD queue: the JPEG must be wrapped in a
PackMemory suite (`Dp_CreatePackMemory`), and the engine returns packed 4:2:2.
Real 640×480 4:2:0 JPEGs decode to 320×240 in **98 ms** (post-to-callback)
versus picojpeg **655 ms** for luma and **977 ms** for RGB.  The direct worker
path still hangs; only the queue path works.

The 2026-11 matrix validated 640x480, 1280x960 and 1920x1080 full scale, a real
4.4 MB 4272x2848 file at scale 4 and scale 2, and 12 MP at scale 4/2.  All 25
one-shot decodes returned `result=0`, produced a full Y plane, restored
`mfree`/`afree` and ImagePlayer state exactly to baseline, and survived Trash
after every run.  A card-door power cycle after the real 4.4 MB scale-2 decode
recovered cleanly.  The earlier menu/Trash freeze was the copy into
Canon low memory; the direct PackMemory source is now the default.  A
`take_semaphore()` probe on ROM semaphores `0x4EAC`/`0x30098` hung the module
task and has been removed.  The FIO slack reader reported `slack=0/1024` from
9 KB to 4.4 MB, so the overrun did not reproduce; the 1 KB slack remains as
defensive code.

The decoder is not yet integrated into production modules.  Reading into Canon
low memory, or copying to Canon and freeing the fio buffer before decode, still
causes Canon `Err99`.  Embedded/module-memory decode is stable.  Keep picojpeg2
as the production decoder for now; use separate sessions for hardware and
picojpeg.  See
[`../../modules/romjpeg/PLAYBACK_PIPELINE.md`](../../modules/romjpeg/PLAYBACK_PIPELINE.md)
for the pipeline record and the file-backed stability details.

The encode side, including the capture YUV frame layout and the
`JpegEncodePath` hook, is documented in
[`../capture-yuv-hook/README.md`](../capture-yuv-hook/README.md).

The **encode** side is mapped in [`ROM_ENCODE.md`](ROM_ENCODE.md); a future
generic core/backend design is in
[`ROM_ENCODING_GENERIC_ARCH_PROPOSAL.md`](ROM_ENCODING_GENERIC_ARCH_PROPOSAL.md).
The ROM has
a hardware JPEG encoder reachable as ImagePlayer job type 7, with the same
driver/queue prerequisites as decode.  It is memory-to-memory only (no ROM
file writer, no EXIF).  The 160x120 decode -> encode roundtrip is now
hardware-validated: a ROM-decoded YUV frame was fed directly to the type-7
encoder with `+0x00 = 0` (12bpp input), producing a 4,122-byte valid JPEG in
**43 ms**.  The result matched the original test image at all reference points.
The encoder output is 4:2:2.  Key field correction: `+0x00` is the input
bytes-per-pixel mode (0=12bpp, 1=16bpp, 2=32bpp); `+0x34` is not.  Follow-up
results: mode 2 is YUV 4:4:4 (`U,Y,V,0`), not RGB, and a `+0x34 = 0/1/2`
sweep produced byte-identical 4:2:2 files, so it is not the 4:2:0 control.

Scope: can the JPEG machinery in `ROM1.BIN` replace or accelerate picojpeg in
the `bolt_det`, `lvfocus`, `pano`, `stacker` and `sharpstk` modules?

## Dump facts

- `/home/$HOME/work/ROM0.BIN`: 16 MiB, **zero** `jpeg` strings.
- `/home/$HOME/work/ROM1.BIN`: 16 MiB, **546** `jpeg` strings.  Only the
  first 8 MiB are real; the upper half mirrors it.
- Virtual base: `0xFF800000`.  The firmware entry is at `0xFF810000`
  (file offset `0x10000`), consistent with `platform/450D.110/Makefile.platform.default`.
  The `1.1.0` version string at file offset `0x12040` confirms the dump matches
  the supported firmware.
- All addresses below are virtual addresses in that dump.

## Subsystem map

| Region | Role | Examples |
|---|---|---|
| `Dp_*` (`0xFFA6...`-`0xFFAA...`) | DirectPrint: JPEG → YUV, resize/rotate/sharpness/dust reduction, YUV → JPEG | `Dp_ExecuteJpegDecoding`, `Dp_JpegToYuvNew`, `Dp_YuvToJpeg` |
| `IMP*` (`0xFFC4...`-`0xFFC6...`) | ImagePlayer: analysis/decode/encode job queue, playback display | `IMPD_ExecuteJpegDecoding`, `IMP_InitializeImagePlayer`, `IMP_GetJpegSize`, `IMP_GetHistgram` |
| `[PBJDE]` / `[DECWIN]` | playback JPEG decode engine: EDMAC read/write, windowed decode | `RequestDecodeJpeg`, `SetDecJpegParam`, `CompJpCoreDecode`, `CompJpegRdDmac` |
| `EnoJPEG4` (`0xFFBCA410`+) | Canon software JPEG codec (jpgRCore/RScal/RVLC/RClr) | file banners only |
| `[DEV]` / LV | capture and LiveView JPEG encode | `JpegEncodePath`, `LVJpegEncodePath` |

`Dp_*` is the DirectPrint path; `IMP*` is the playback path.  Both reach the
same ImagePlayer decode engine, so both are interesting, but neither is a
standalone `jpeg_decode(src, len, dst)` API.

## Verified entry points

Recovered by finding the string literal, the `ldr rX, [pc, #imm]` that loads
it, then the preceding `push {..., lr}`.  Regenerate with `rommap.py func`.

| Address | Name | Notes |
|---|---|---|
| `0xFFA8B91C` | `Dp_ExecuteJpegDecoding(int idx, A, B, C)` | builds the 0x44-byte job block, calls `IMPD_ExecuteJpegDecoding`, then waits on semaphore `[0x4EAC]` with 15 s timeout |
| `0xFFA8C000` | `Dp_ExecJpegDecodeCBR` | callback: sets result `[0x35780]`, gives semaphore `[0x4EAC]` |
| `0xFFA8A3A8` | `Dp_JpegToYuvNew(...)` | higher-level wrapper; calls `Dp_ExecuteJpegDecoding(0, A, B, C)` |
| `0xFFA8A154` | `Dp_ExecuteJpegEncoding(...)` | encoder wrapper; builds 0x40-byte type-7 block, waits on `[0x4EAC]` |
| `0xFFA8BC1C` | `Dp_ExecJpegEncodeCBR` | encode callback; result in `[0x333A0]`, size in `[0x33380]` |
| `0xFFA9F824` | `Dp_YuvToJpeg(...)` | YUV → JPEG wrapper (Dp static state required) |
| `0xFFA68C24` | `Dp_SetJpegDecodeParameter(...)` | fills a decode-parameter struct |
| `0xFFA897AC` | `Dp_CheckJpegInfo(int idx, A)` | validates dimensions/type in `A`; no decode |
| `0xFFA89BD4` | `Dp_ReadExifJpeg(...)` | reads EXIF/JPEG info |
| `0xFFA77890` | `Dp_GetGreatestCommonDivisor(int, int)` | pure helper, useful as an ABI smoke test |
| `0xFFA8BDD8` | `Dp_GetImagePlayDriverResource(void)` | acquires the decode driver; result handle in `[0x4E98]` |
| `0xFFA8BD88` | `Dp_ReleaseImagePlayDriverResource(void)` | releases `[0x4E98]` |
| `0xFFA8BD38` | `Dp_DeleteImagePlayDriverHandle(void)` | releases `[0x4E9C]` |
| `0xFFC4A520` | `IMPD_ExecuteJpegAnalysis(handle, params, cbr, tag)` | enqueues analysis job (type 8) |
| `0xFFC4A628` | `IMPD_ExecuteJpegDecoding(handle, params, cbr, tag)` | enqueues decode job (type 1) |
| `0xFFC4AC6C` | `IMPD_ExecuteJpegEncoding(...)` | enqueues type-7 encode job with a 0x40-byte block |
| `0xFFC48648` | `StartEncodeJpeg(...)` | type-7 worker; validates block, quality 100, calls `[PBJEN]` |
| `0xFFC3BB24` | `SetParameterEncodeJpeg(...)` | computes output size/scale from the block |
| `0xFFC3BC00` | `RequestEncodeJpeg(...)` | `[PBJEN]` engine/EDMAC/header setup and start |
| `0xFFCB1170` | JpCore encode setup | hardware encoder register/table programming |
| `0xFFCBD728` | JpCore encode window/format | hardware encoder window registers |
| `0xFFC4B0F0` | `IMPD_GetImagePlayDriverResource(void)` | returns static handle `0x300A8` |
| `0xFFC4B138` | `IMPD_ReleaseImagePlayDriverResource(void)` | releases the driver |
| `0xFFC4B01C` | `IMPD_DeleteImagePlayDriverHandle(handle)` | deletes a handle |
| `0xFFC3E1BC` | `RequestDecodeJpeg(int mode)` | playback core; configures EDMAC and starts the engine |
| `0xFFC3FA2C` | `SetParameterDecodeJpeg(...)` | playback public wrapper |
| `0xFFC3E808` | `UpdateParameterDecodeJpeg(...)` | playback public wrapper |
| `0xFFC3F948` | `RegisterCBROfCompleteDecodeJpeg(...)` | playback callback registration |
| `0xFFC3EB70` | `AbortDecodeJpeg(...)` | playback abort |
| `0xFFC60294` | `SetDecJpegParam(...)` | `[DECWIN]` engine buffer/stride setup |
| `0xFFC46EE8` | `StartJpegDecoding(...)` | `[IMPD]` start routine |
| `0xFFC5FE50` | `CompJpCoreDecode(...)` | `[DECWIN]` completion |
| `0xFFC5FF44` | `CompJpegRdDmac(...)` | `[DECWIN]` read-DMA completion |
| `0xFFC52AC8` | `IMP_InitializeImagePlayer(void)` | creates the playback player's semaphores/queue; init flag `[0xDB08]` |
| `0xFFC52EF4` | `IMP_GetJpegSize(int *w, int *h)` | reads the current player image size |
| `0xFFC503A4` | `IMP_GetHistgram(...)` | histogram API (not yet mapped) |

**Trap:** the commented `EngDrvOuts_Jpeg_funcs` at `0xFFCF85B8` in
`platform/450D.110/stubs.S` is **not** a function entry.  Disassembly shows it
is inside the engine-driver init routine.  Do not start there.

## ImagePlayer job queue

`IMPD_ExecuteJpegDecoding` / `_Analysis` allocate a 0x80-byte request, copy a
0x44-byte parameter block into it, and enqueue it on the global queue at
`0x30094`.  The request layout is:

```
+0x00  0xFFC46B9C      ops/vtable ("HIMGPLAYDRV")
+0x04  job type        1 = decode, 8 = analysis
+0x08  lock flag       0 for a normal job
+0x0C  callback        function pointer, runs in the IMPD task
+0x10  tag             caller value, passed to the callback
+0x14  0x44-byte parameter block
```

The callback is the only completion signal.  `Dp_ExecuteJpegDecoding` supplies
`Dp_ExecJpegDecodeCBR` and waits on semaphore `[0x4EAC]`; a direct caller must
provide its own callback and completion wait.

## 0x44-byte parameter block

Captured from Canon playback (`IMPV_MakeHDVram` caller `0xFFC57138`) with the
stage-4 trampoline.  **The earlier version of this section had `+0x00` and
`+0x14` transposed.**  The corrected layout below is confirmed by the type-1
worker's own `[IMPD] add1` / `BaseAdd` debug output at `0xFFC47214`; see
[`../../modules/romjpeg/PLAYBACK_PIPELINE.md`](../../modules/romjpeg/PLAYBACK_PIPELINE.md)
for the disassembly evidence.

```
+0x00  PackMemory suite handle         (worker resolves it to JPEG data)
+0x04  JPEG input size                (worker: "sz")
+0x08  JPEG/source width
+0x0C  JPEG/source height
+0x10  output descriptor word 0       (0 in playback)
+0x14  decoded YUV output address     (worker: "BaseAdd")
+0x18  output base width / stride     (worker: "BaseW")
+0x1C  x
+0x20  y
+0x24  width
+0x28  height
+0x2C  Pfil1
+0x30  PreRes
+0x34  xxa
+0x38  xxb
+0x3C  xya
+0x40  xyb
```

Captured examples:

| Source | JPEG in | Input size | YUV out | Out `+0x18..+0x28` | `Pfil1,PreRes` |
|---|---|---|---|---|---|
| 3088x2056 | `0x007B3248` | `0x001F5A5B` | `0x10A00064` | 1544x1028, stride 1544 | `2,2` |
| 320x240 | `0x0084B7C8` | `0x00002800` | `0x17E9E064` | 320x240, stride 320 | `1,1` |

The four `xxa/xxb/xya/xyb` values are `1,1,1,1` in both captures.  The
earlier guessed table (1/2 = `4,4,...`, input at `+0x10`, size at `+0x14`)
was wrong; that is what made the first decode job hard-hang.  The following
type-4 YUV worker's input `BaseAdd` (params `+0x0C`) is exactly the decode
`+0x14` address, and its `BaseW` matches the decode `+0x18` stride, which
independently confirms the direction.

The JPEG input is in Canon low memory (`0x007B3248`) in the main pass and at
`0x0084B7C8` for the preview.  The decoded YUV output is elsewhere: the main
output was `0x10A00064` and the preview output `0x17E9E064`.  The probe
therefore allocates the JPEG input with Canon `AllocateMemory` (`0xFFD16D74`,
`0x00...`) and the YUV output with `fio_malloc` (`0x17...`), matching the
playback regions.

`+0x00` is a **PackMemory suite handle**, not a raw JPEG pointer.  The
type-1 worker calls `0xFFD03548` (`IsSuiteSignature`) and `0xFFD031B4`
(`IsChunkSignature`) to resolve it.  Use `Dp_CreatePackMemory`
(`0xFFAA2E48`) to wrap the raw buffer and `Dp_DeletePackMemory`
(`0xFFAA3000`) to free it.  A raw pointer leaves the worker stalled even
though the queue accepts the job.

## Globals

| Address | Meaning |
|---|---|
| `0x30090` | IMPD state/status |
| `0x30094` | IMPD job queue |
| `0x300A0` | ImagePlayDriver lock semaphore |
| `0x300A8` | static ImagePlayDriver handle (`[0x300A8] == 1` when valid) |
| `0x4E98` | `Dp` decode-driver handle (set by `Dp_GetImagePlayDriverResource`) |
| `0x4E9C` | `Dp` image-player handle (used by `Dp_DeleteImagePlayDriverHandle`) |
| `0x4EAC` | semaphore given by `Dp_ExecJpegDecodeCBR` |
| `0x35780` | last `Dp` decode result (`0` = ok, `-1` = error) |
| `0x4EBC` | Dp PackMemory suite handle (created by `Dp_CreatePackMemory`) |
| `0x305A0` | playback `IMP` context (width/height at +0x0C/+0x10) |
| `0xDB08` | `IMP_InitializeImagePlayer` done flag |
| `0x30730`-`0x30750` | playback `IMPV` state/requests |
| `0x30894`-`0x308B8` | `[DECWIN]` decode-window parameters |

## Prerequisites / risks

- **Canon's own playback path has already produced `ExternalError 99` on this
  camera.**  In `work/log000.log`, the first error is at `1846.648`, after
  `RequestDecodeJpeg` (1736/1740), `DrawImageToVram` (1734) and
  `SetEffectiveSizeOfJpeg(w:7488 h:4992)` (1457).  That is Canon playback
  zooming a JPEG, not ML.  The later `PROP_ERROR_FOR_DISPLAY(99)` /
  `StartErrForCameraApp` sequence is the aftermath.  Before trusting the ROM
  engine, check whether the file was corrupt or whether a known-good 450D JPEG
  also fails at that zoom.  Do not use the engine on arbitrary JPEGs without a
  fallback to picojpeg.
- The IMPD task must exist and be running; otherwise a job is never consumed.
  `Dp_ExecuteJpegDecoding` fails after a 15 s timeout rather than hanging
  forever, which is why it is the safer first decode entry.
- Acquire/release the driver explicitly (`Dp_GetImagePlayDriverResource` /
  `Dp_ReleaseImagePlayDriverResource`); do not leave it held.
- Do not run any of this while Canon is in playback; playback owns the same
  image-player resources.
- A malformed parameter block can make the engine DMA to a bad address.  Keep
  the test image small (160×120 or the 1/8 preview) and allocate generous
  buffers.
- The addresses are specific to 450D 1.1.0 and must live in the 450D platform
  files, not in shared code.

## Stage 2 probe

`modules/romjpeg/` contains the safe probe:

1. **Dump tasks and globals** — reads the ImagePlayDriver globals and asks
   `get_task_info(0, ...)` for the current task.  Read-only.
2. **Test pure ROM call** — calls
   `Dp_GetGreatestCommonDivisor(12, 18)`; a result of 6 proves the address and
   calling convention.
3. **Test Dp_CheckJpegInfo** — builds a minimal `A` struct and calls
   `Dp_CheckJpegInfo(0/1, A)` with several width/height/type combinations.  It
   only reads `A`; no decode.
4. **Acquire/release driver** (hidden by default) — calls
   `Dp_GetImagePlayDriverResource()`, logs `[0x4E98]`, then
   `Dp_ReleaseImagePlayDriverResource()`.  It refuses to touch a handle that
   Canon already owns.  Enable it with `romjpeg.resource=1`.
5. **Decode 160x120 test** (hidden by default) — the Stage 3 test; enable it
   with `romjpeg.decode_unsafe=1` (unsafe; see below).

Build and install:

```sh
export PATH=/home/$HOME/work/tc/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH
make -C modules/romjpeg
# copy modules/romjpeg/romjpeg.mo to ML/modules/ on the card
```

Run **Debug -> ROM JPEG probe** on the camera.  The action waits for the
menu→shooting GUI transition to settle, then writes each log line to the card
immediately.  A hung decode still leaves the last completed step on the card,
and changing the buffer sizes or descriptors does not change that.  Card I/O
is skipped while the ML menu is open.

### Stage 2 results from `work/ROMJPEG.LOG`

```
Dp_GetGreatestCommonDivisor(12,18) = 6
0xDB08=1, 0x30094=0x00141564, 0x300A0=0x00141464
0x4E98=0, 0x4E9C=0, 0x4EAC=0x000fb8cc
0x305A0=0x00848ff4, 0x30744=720, 0x30748=240
idx=0 type=0/1 4272x2848 -> 0
idx=1 type=0/1/2 160x120 -> 0
```

That is a clean ROM call and a validated `A` struct.  The task list was empty
in the old build because `get_task_info` takes a **task pointer**, not a task
ID; the ID-based `is_taskid_valid` is not stubbed on the 450D.  The current
build only logs `get_task_info(0)`, i.e. the current task.  The IMPD task is
therefore confirmed by the decode timeout, not by the task list.

If `Dp_GetGreatestCommonDivisor` does not return 6, stop: the address or ABI is
wrong.

## Stage 3 decode probes (implemented, hidden)

Enable them with `ML/SETTINGS/romjpeg.cfg`:

```text
romjpeg.decode_unsafe=1
```

Two actions appear under Debug -> ROM JPEG probe.  The input is an embedded
160×120 baseline JPEG (`modules/romjpeg/rj_test_jpeg.h`), so neither has a
card or EXIF dependency.  Both use the corrected block:
`+0x00 jpeg_addr`, `+0x04 jpeg_size`, `+0x08/+0x0C source w/h`,
`+0x14 yuv_out`, `+0x18 out stride`, `+0x1C/+0x20 x/y`,
`+0x24/+0x28 out w/h`, `+0x2C/+0x30 Pfil1/PreRes = 1,1`,
`+0x34..+0x40 = 1,1,1,1`.  The old transposed mapping
(`+0x00 out`, `+0x14 jpeg`) is gone; the `q=0` result from the earlier run
was a malformed-job result, not proof that the analysis step is mandatory.

**Decode 160x120 test** (IMPD queue path):

1. waits for the menu→shooting transition;
2. fills `A` for idx 1, type 0, 160×120, size = embedded JPEG size and calls
   `Dp_CheckJpegInfo(1, A)`;
3. allocates a 64 KiB JPEG input with Canon `AllocateMemory` and a ~260 KiB
   output buffer with `fio_malloc`;
4. acquires `Dp_GetImagePlayDriverResource`, allocates the 0x80-byte request,
   fills header + block, posts it with `PostMessageQueue`, and releases the
   driver;
5. waits up to 3 s for the request callback and logs `post`, `wait`,
   `called`, `result`, and the queue count;
6. cleans the D-cache and dumps the first output bytes.

**Decode 160x120 worker** (direct path):

1. waits for the menu→shooting transition;
2. ensures `IMPD_InitializeImagePlayDriver` (`0xFFC49C24`) has run and the
   completion semaphore `0x30098` exists;
3. allocates and fills the same buffers;
4. allocates a local 0x80-byte request and calls the type-1 worker at
   `0xFFC47214` directly, bypassing the queue and the task dispatcher;
5. logs `worker ret`, callback count/status, `req[8]`, `0x300B0`, `0x300B4`
   and `0x30090`;
6. cleans the D-cache and dumps the Y head/mid/tail, U/V heads, and a
   min/max/mean summary over the Y plane.

The worker path is the Phase 1 experiment.  It does not need the Dp driver
handle; it does need the IMPD completion semaphore.  The worker itself has a
5 s wait, so a failure should return rather than hang indefinitely.  If the
Y plane is non-zero and the callback status is 3, the engine decoded; if the
callback status is 9, it timed out.  The output is expected to be YUV, not
RGB.

The first test is full-scale 160×120.  If it succeeds, the next step is a
half-size decode (`Pfil1=2, PreRes=2`) on a real 450D JPEG.

## Stage 4: capture a real playback job

The engine hard-hangs on the guessed block, so the next step is to capture the
block Canon actually uses.  `modules/romjpeg` can patch the first instruction
of `IMPD_ExecuteJpegDecoding` (`0xFFC4A628`) with a branch to a cache-patched
erased-ROM trampoline at `0xFFEC0000`:

```
0xFFEC0000  ldr pc, [pc, #-4]
0xFFEC0004  <rj_impd_hook>          (patched literal)
```

`rj_impd_hook` saves all registers, calls `rj_impd_capture`, restores the
registers and CPSR, executes the original `push {r4-r9,sl,lr}`, then jumps to
`0xFFC4A62C`.  The capture copies the 0x44-byte params block from r1 and
records the handle, params pointer and caller LR.

Procedure:

1. `romjpeg.capture=1` in `ML/SETTINGS/romjpeg.cfg`, reboot.
2. Shooting mode: **Debug -> ROM JPEG probe -> Install capture hook**.
3. Exit ML, enter Canon playback, display one JPEG, wait for it to render.
4. Return to ML, run **Dump captured blocks**, send `ROMJPEG.LOG`.
5. Reboot (or **Remove capture hook**).

Expected caller: `0xFFC57138` (the `IMPD_ExecuteJpegDecoding` call in
`IMPV_MakeHDVram`).  The block should show Canon's real input/output addresses,
sizes and scale fields.  A `Dp` call would show caller `0xFFA8BA7C`.

A second hook patches `PostMessageQueue` (`0xFFCFE4C4`) and records every
request sent to the IMPD queue `0x30094`: job type (`1` decode, `8` analysis,
etc.), tag and the 0x44 block.  This is needed because the decode job alone
leaves the IMPD task stuck (`q=0`, no callback); the playback path may send an
analysis/setup job first.  Use **Install post capture hook** / **Dump post
captures**.

Risks: these patch playback/core queue code and point into module `.text`; do
not unload the module while installed, and use a spare camera if possible.  A
reboot clears all cache patches.

## Final hardware decode status

The IMPD queue path is the only working hardware decode.  The JPEG must be
wrapped with `Dp_CreatePackMemory` (`0xFFAA2E48`); block `+0x00` is the
PackMemory suite handle, not a raw pointer.  The output is packed 4:2:2
(`U,Y0,V,Y1,Y2,Y3`, stride `width*3/2`).

Measured performance:

| Decode | Output | Time |
|---|---|---|
| ROM engine, 640×480 4:2:0, scale 2 | 320×240 YUV | **98 ms** |
| picojpeg, same file, full luma | 640×480 | **655 ms** |
| picojpeg, same file, full RGB | 640×480 | **977 ms** |

The luma samples match picojpeg at half coordinates.  `Dp_CheckJpegInfo` is
not a general validator: slot 1 accepts exactly 160×120, slot 0 requires
width ≥640.  The probe skips it for 320×240 and file tests.

**Full-scale controls:** the one-shot file path accepts up to 8 MB and 8192
dimensions.  `romjpeg.decode_scale` (0 = auto, 1/2/4/8 = forced) and
`romjpeg.decode_max_kb` (default 4096) pick the output scale.  Auto chooses
the largest of 1/2/4/8 whose packed 4:2:2 frame + Y plane + 256 KB output
slack fits the cap.

The engine writes **whole MCU rows/columns past the nominal `sw x sh`**.
A 4 KB tail is not enough: at 1/8 (534x356) it overwrote the memcheck tail
guard (`over=+32`) and the next block.  `jpeg-rom-decode.c` now reserves
`RJ_DEC_OUTPUT_SLACK` (256 KB) after the packed frame; the visible stride and
`out->bytes` remain `sw*3/2` and `stride*sh`, and callers ignore the tail.
Approximate allocation: 640×480 scale 1 = 772 KB, 1280×960 scale 1 = 3.1 MB,
1920×1080 scale 1 = 5.2 MB, 12 MP scale 4 = 1.9 MB, 12 MP scale 2 = 7.6 MB,
12 MP scale 1 = ~29 MB.  Full-scale 12 MP is infeasible; full-scale 640×480
and 1280×960 fit 4 MB.  The JPEG source is passed directly to `PackMemory`;
the legacy Canon copy (`jpeg_lowmem=1`) is diagnostic only.

File-backed stability:

| Variant | Result |
|---|---|
| Embedded JPEG in module memory | stable |
| Direct `fio_malloc` buffer wrapped by PackMemory | **validated default**; 25-run matrix, Trash after every run, no leaks |
| `fio_malloc` file buffer held through decode | decodes; card-door power-cycle clean |
| Canon `AllocateMemory` copy, fio kept alive | legacy; large/repeated decodes fail `jpg=00000000`, caused the Trash freeze |
| `FIO_ReadFile` into Canon low memory | `Err99` when decode starts |
| `fio_malloc`, copy to Canon, free fio before decode | `Err99` immediately after free |

The old card-door auto-off path left the SD LED on.  In the current mode-4
one-shot test, a 640x480 source at scale 2 and the real 4.4 MB file at scale 2
survived decode -> shot -> playback -> delete -> decode -> card-door
power-off/on -> boot -> decode.  Opening the door powered the camera off; the
SD LED turned off; closing it powered the camera on and reloaded the modules.
Repeat the card-door test before relying on it.  `Dp_DeletePackMemory` and
driver release are already done as before.

**Conclusion:** the one-shot hardware decoder is validated for the matrix
above and is much faster than picojpeg.  Keep picojpeg2 as the production
fallback until the decoder is integrated into stacker/pano and the card-door
test is repeated.  The canonical low-memory copy is gone; do not reintroduce
it.  Do not interleave hardware and picojpeg decodes.

## Reproduce the analysis

```sh
cd investigations/rom-jpeg
./rommap.py map                       # known strings, xrefs, candidate function
./rommap.py func 0xFFA8B894           # string -> ldr -> enclosing push
./rommap.py xref 0xFFC4A628           # literal + BL references
./rommap.py disasm 0xFFA8B91C 0xFFA8BB20
```

`disasm/` holds the ranges used for the notes:
`dp_exec_decode`, `impd_exec_decode`, `dp_jpeg_to_yuv`, `playback_caller`,
`request_decode`, `set_param_decode`, `set_dec_jpeg_param`,
`start_jpeg_decoding`, `comp_jp`, `imp_pub`, `dp_get_resource`,
`dp_check_jpeg`, `dp_gcd`, `dp_read_exif`, `dp_set_decode_param`.

Toolchain used for disassembly:
`/home/$HOME/work/tc/gcc-arm-none-eabi-10.3-2021.10/bin/arm-none-eabi-objdump`.
