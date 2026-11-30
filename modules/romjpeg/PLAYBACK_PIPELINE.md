# 450D ROM JPEG playback pipeline

Research record for the JPEG engine in the 450D 1.1.0 ROM, as used by Canon
playback.  This is the detailed companion to the short probe notes in
[`README.md`](README.md) and to
[`../../investigations/rom-jpeg/README.md`](../../investigations/rom-jpeg/README.md).

Status: **mapped, captured and validated on hardware; not yet integrated in
production.**  The queue + PackMemory path decodes real JPEGs correctly and is
much faster than picojpeg.  The one-shot file path is validated at 640x480,
1280x960 and 1920x1080 full scale, a real 4.4 MB 4272x2848 file at scale 4/2,
and 12 MP at scale 4/2.  Every run in the 2026-11 matrix returned `result=0`,
completed release mode 4, produced a full Y plane, and restored memory and
ImagePlayer state to baseline; Trash was pressed after every run.  The former
menu/Trash freeze was the Canon low-memory JPEG copy and is fixed by the direct
PackMemory source.  The shared picojpeg2 decoder remains the production path;
do not interleave hardware and picojpeg decodes.

The key results are the corrected block layout, the PackMemory suite
requirement, the packed 4:2:0 output format and the file-backed stability
limits.  See [Block layout correction](#block-layout-correction),
[The input is a PackMemory suite](#the-input-is-a-packmemory-suite-not-a-raw-pointer)
and [File-backed decode stability](#file-backed-decode-stability).

All addresses are virtual addresses in `/home/x/work/ROM1.BIN`,
base `0xFF800000`.  Only the first 8 MiB of the dump are real; the upper half
mirrors it.  `ROM0.BIN` contains no JPEG code.

## Summary

Canon playback does not call a single `jpeg_decode(src, size, dst)` function.
It drives the ImagePlayer driver through a job queue:

```text
sequence per displayed image

  RectangleColoring (type 6)   clear/fill the display work area
  JpegAnalysis      (type 8)   read the JPEG, fill a caller-provided info struct
  JpegDecoding      (type 1)   JPEG -> YUV into an output buffer
  YuvResizing       (type 4)   YUV -> display/VRAM window
```

Each public `IMPD_Execute*` function allocates an `0x80`-byte request, fills a
small parameter block, and posts it to the queue at `0x30094`.  The IMPD task
runs the job and calls the request callback with `(tag, status)`.

The analysis step exists because the playback caller needs the image
dimensions and a place to put its info struct before it can build the decode
job.  The decode worker itself takes the job parameters from the `0x44`-byte
block and copies them into the playback decode object at `0x300B0`; we found
no read of the type-8 info struct in that worker.  So a correctly built
type-1 job should not need a preceding type-8 job, although the playback
decode-module globals (`0xDA74` area) still have to be in a sane state.

The earlier direct decode test failed (`q=0`, no callback) because its block
had the JPEG buffer and the YUV buffer swapped.  The engine was asked to
parse the uninitialized output buffer as a JPEG and to write YUV into the
small JPEG staging buffer.  That is a malformed job, not proof that the
analysis context is mandatory.

## How the pipeline was mapped

### Static analysis

`../../investigations/rom-jpeg/rommap.py` finds a string, its literal pool
entry, the `ldr rX, [pc, #imm]` that loads it, and the preceding function
prologue.  `arm-none-eabi-objdump -D -b binary -m armv5te
--adjust-vma=0xFF800000` disassembles the ranges.  The ranges used are in
`../../investigations/rom-jpeg/disasm/`.

Two traps found during the static work:

- The commented `EngDrvOuts_Jpeg_funcs` at `0xFFCF85B8` in
  `platform/450D.110/stubs.S` is **not** a function entry.  It is inside the
  engine-driver init routine.
- `Dp_*` (DirectPrint) and `IMPD_*` (ImagePlayer) both reach the same engine,
  but they are different front ends.  Function names recovered from the
  `[IMPD]`/`[Dp]` log strings are reliable; names guessed from a nearby
  string are not.

### Runtime capture

The probe installs three cache-patched ROM trampolines.  Each trampoline is

```text
cave+0:  ldr pc, [pc, #-4]
cave+4:  <hook address>          (patch_memory, literal)
```

and each hook saves all registers and CPSR, calls a C capture function,
restores everything, executes the instruction that was replaced, then jumps
to `target+4`.

| Hook | Target | Replaced instruction | Cave | Branch |
|---|---|---|---|---|
| `IMPD_ExecuteJpegDecoding` entry | `0xFFC4A628` | `0xE92D47F0` `push {r4-r9,sl,lr}` | `0xFFEC0000` | `0xEA09D674` |
| `PostMessageQueue` entry | `0xFFCFE4C4` | `0xE92D45F0` `push {r4-r8,sl,lr}` | `0xFFEC0020` | `0xEA0706D5` |
| Analysis completion callback | `0xFFC5361C` | `0xE92D4010` `push {r4,lr}` | `0xFFEC0040` | `0xEA09B287` |

`patch_instruction()` / `patch_memory()` write the ROM cache, not the flash
image.  A reboot clears every patch.  Do not unload the module while a hook
is installed: the trampoline literal points into module `.text`.

The `PostMessageQueue` hook filters on queue `0x30094` and on
`request[0] == 0xFFC46B9C`, the ImagePlayer ops pointer.  It records the job
type, tag, callback, the full `0x80`-byte request and the caller LR.  The
analysis hook records the `0x200`-byte info struct at the tag pointer when
the completion callback runs.

## IMPD public entries and job types

Recovered from the `mov r3, #N` before `stmib r4, {r3,r5,r6,r8}` and from the
`[IMPD] (PUB) ...` log string at the start of each function.

| Type | Public function | Address | Parameter bytes | Log name |
|---|---|---|---|---|
| 8 | `IMPD_ExecuteJpegAnalysis` | `0xFFC4A520` | `0x44` | `ExecuteJpegAnalysis` |
| 1 | `IMPD_ExecuteJpegDecoding` | `0xFFC4A628` | `0x44` | `ExecuteJpegDecoding` |
| 4 | `IMPD_ExecuteYuvResizing` | `0xFFC4A73C` | `0x6C` | `ExecuteYuvResizing` |
| 6 | `IMPD_ExecuteRectangleColoring` | `0xFFC4AB64` | `0x3C` | `ExecuteRectangleColoring` |

Other public entries seen in the same table but not used by a still-image
display: types `3` (`0x4C`), `7` (`0x40`), `9` (`0x28`), `12` (`0x40`),
`13` (`0x20`), `14` (`0x44`), `15` (`0x34`), `16` (`0x28`), plus YUV
rotating, rectangle copy and JPEG encoding.

The decode entry is special: it does **not** use a literal type.  It loads
the type from the driver handle:

```asm
ldr   r6, [r4]          ; driver object
cmp   r6, #1            ; must be 1
...
str   r6, [r4, #4]      ; request->type
```

The handle must be non-zero, even (`handle & 1 == 0`) and `[handle] == 1`.
Otherwise the function logs and returns `1` without posting.

## Queue request layout

`0x80` bytes are allocated with the Canon heap allocator at `0xFFD0679C`
(the ROM's `malloc`, not the large-buffer `AllocateMemory`).  Only the header
plus the job's parameter block is initialized; the tail is **uninitialized
heap**:

```text
+0x00  ops pointer       0xFFC46B9C ("HIMGPLAYDRV")
+0x04  job type          1 = decode, 4 = YUV resize, 6 = rectangle color,
                         8 = analysis
+0x08  lock flag         0 for a normal job
+0x0C  callback          function pointer, runs in the IMPD task
+0x10  tag               caller value passed to the callback
+0x14  parameter block   0x3C / 0x44 / 0x6C bytes depending on the job
```

The initialized part therefore ends at `0x50` (type 6), `0x58` (types
1/8) or `0x80` (type 4).  Words beyond that in a dump are stale allocator
contents.  Do not interpret the `+0x58...` words of a type-1 or type-8 dump
as job fields.

The function returns the request pointer in `r0`; a return of `1` means the
handle was rejected.  The caller normally frees the request from the
completion path.

## IMPD task and completion callbacks

Relevant globals:

| Address | Meaning |
|---|---|
| `0x30090` | IMPD state/status |
| `0x30094` | IMPD job queue |
| `0x30098` | queue/driver lock object used around a job |
| `0x300A0` | ImagePlayDriver lock semaphore |
| `0x300A4` | IMPD init done flag, set by `IMPD_InitializeImagePlayDriver` (`0xFFC49C24`) |
| `0x300A8` | static ImagePlayDriver handle |
| `0x30100` | IMPD task handle |
| `0x30110` | analysis completion event/semaphore |
| `0x4E98` | `Dp` decode-driver handle |
| `0x4E9C` | `Dp` image-player handle |
| `0x4EAC` | semaphore given by `Dp_ExecJpegDecodeCBR` |
| `0x35780` | last `Dp` decode result |
| `0xDB08` | older probe flag; not the primary IMPD init flag |

The task dispatcher calls the request callback as:

```c
callback(request->tag, status);
```

with `status == 0` for success and `status == 9` for an error/abort.  The
return address seen by the callback is `0xFFC4709C` (one dispatcher) or
`0xFFC47438`, `0xFFC480F4`, `0xFFC48354`, `0xFFC48540` (error paths).  The
type-8 callback `0xFFC5361C` (`CompleteAnalyzeJpegCBR`) ignores the tag and
only logs/signals; the tag pointer is still in `r0`, which is what the probe
uses to copy the info struct.

The recorded `caller` in the post dump is the **LR at the patched
`PostMessageQueue` entry**, not necessarily a literal `BL` site.  Some paths
reach the queue through a tail branch in a cleanup helper; for those the LR
identifies the enclosing wrapper.  The direct `BL` sites are the ones in the
`IMPD_Execute*` functions (`target+4` of the `BL`).

## Observed message sequence

One JPEG display produced 24 posts in the capture, i.e. three render passes:
the main image followed by the preview/thumbnail twice.  Each pass is:

| Order | Type | Caller LR | Callback | Purpose |
|---|---|---|---|---|
| 1 | 6 | `0xFFC4AC48` | `0xFFC535C8` | `ExecuteRectangleColoring`: clear/fill the work window |
| 2 | 10 | `0xFFC50E8C` | `0xFFC535C8` | completion/cleanup notification for type 6 |
| 3 | 8 | `0xFFC4A604` | `0xFFC5361C` | JPEG analysis; tag is the info-struct pointer |
| 4 | 10 | `0xFFC4E218` | `0xFFC5361C` | completion/cleanup notification for type 8 |
| 5 | 1 | `0xFFC4A718` | `0xFFC5856C` | JPEG decode to YUV |
| 6 | 4 | `0xFFC4A820` | `0xFFC58500` | YUV resize/copy into the display window |
| 7 | 10 | `0xFFC55AD0` | `0xFFC5856C` | completion/cleanup notification for type 1 |
| 8 | 10 | `0xFFC55AEC` | `0xFFC58500` | completion/cleanup notification for type 4 |

Type `10` has no public `Execute*` entry in the image-player table.  It
always follows a real job, repeats that job's parameter block and callback,
and is posted from the driver cleanup path.  The dispatcher sends type 10 to
`0xFFC49B04`, which does:

```text
ldr r0, [sp]      ; request pointer
str r7, [r0]      ; clear [request]
bl  FreeMemory    ; free the request
```

It does **not** call the request callback.  Type 10 is only a
"job finished / free the request" notification.  A direct type-1 decode
therefore must re-post the **original request** with `r[1] = 10`, wait for
the queue to drain (`q == 0`), and only then delete the PackMemory suite and
free the buffers.  Without this, each job leaks the 0x80-byte request
(~140 bytes) and repeated decodes eventually hang Canon's next capture/menu
operation.  `romjpeg.release_mode=4` (default) implements this; five
320x240 decodes + Trash/photo are stable.

The main image pass used `3088x2056`; the preview pass used `320x240`.  The
second preview pass reused `tag = 0x000ECBA0` but with different per-decode
pointers at `+0x09C`, `+0x0E4`, `+0x0E8` and `+0x118`.

## Decode job parameter block

This is the block at request `+0x14` for a type-1 job.  The field names below
are the ones the type-1 worker itself prints in its `[IMPD]` `DebugMsg` calls
at `0xFFC47214`:

```text
[IMPD] add1:0x%lX sz:%ld
[IMPD] BaseAdd:0x%lX BaseW:%ld
[IMPD] x:%ld y:%ld w:%ld h:%ld
[IMPD] Pfil1:%ld PreRes:%ld
[IMPD] xxa:%ld xxb:%ld xya:%ld xyb:%ld
```

### Block layout correction

The earlier notes said `+0x00` was the output and `+0x14` was the JPEG input.
That is transposed.  The type-1 worker loads `params+0x00` and `params+0x04`
into its `add1` / `sz` log and copies them into the engine input descriptor
(`0x300C4` / `0x300C8`).  It loads `params+0x14` and `params+0x18` into the
`BaseAdd` / `BaseW` log and copies them into the engine output descriptor
(`0x300D8` / `0x300DC`).  The following type-4 YUV worker logs its input
`BaseAdd` from params `+0x0C`, and that value is exactly the decode `+0x14`
address, with a matching `BaseW` at `+0x10`; that confirms the direction.

The correct layout is:

```text
+0x00  PackMemory suite handle for the JPEG  (worker resolves it to data)
+0x04  JPEG input size                    (worker: "sz")
+0x08  JPEG/source width
+0x0C  JPEG/source height
+0x10  output descriptor word 0           (0 in playback)
+0x14  output YUV base address            (worker: "BaseAdd")
+0x18  output base width / stride         (worker: "BaseW")
+0x1C  x                                  (worker: "x")
+0x20  y                                  (worker: "y")
+0x24  width                              (worker: "w")
+0x28  height                             (worker: "h")
+0x2C  Pfil1                              (worker: "Pfil1")
+0x30  PreRes                             (worker: "PreRes")
+0x34  xxa                                (worker: "xxa")
+0x38  xxb                                (worker: "xxb")
+0x3C  xya                                (worker: "xya")
+0x40  xyb                                (worker: "xyb")
```

`Pfil1` and `PreRes` are `2,2` for the half-size main decode and `1,1` for
the full-size preview.  The four `xxa/xxb/xya/xyb` values are `1,1,1,1` in
both captured passes.  The earlier interpretation of `+0x2C...` as scale
numerators (`2,2,1,1,1,1`) was wrong.

### Captured blocks

Main image, 1/2 decode:

```text
+0x00  007B3248   PackMemory suite handle (JPEG)
+0x04  001F5A5B   JPEG size (2,056,027 bytes)
+0x08  00000C10   source width  3088
+0x0C  00000808   source height 2056
+0x10  00000000
+0x14  10A00064   decoded YUV output
+0x18  00000608   output base width 1544
+0x1C  00000000   x
+0x20  00000000   y
+0x24  00000608   width 1544
+0x28  00000404   height 1028
+0x2C  00000002   Pfil1
+0x30  00000002   PreRes
+0x34  00000001   xxa
+0x38  00000001   xxb
+0x3C  00000001   xya
+0x40  00000001   xyb
```

Preview, full size:

```text
+0x00  0084B7C8   PackMemory suite handle (JPEG)
+0x04  00002800   JPEG size (10,240 bytes)
+0x08  00000140   source width  320
+0x0C  000000F0   source height 240
+0x10  00000000
+0x14  17E9E064   decoded YUV output
+0x18  00000140   output base width 320
+0x1C  00000000   x
+0x20  00000000   y
+0x24  00000140   width 320
+0x28  000000F0   height 240
+0x2C  00000001   Pfil1
+0x30  00000001   PreRes
+0x34  00000001   xxa
+0x38  00000001   xxb
+0x3C  00000001   xya
+0x40  00000001   xyb
```

The main output address `0x10A00064` is exactly the `BaseAdd` value that the
following type-4 YUV worker logs for its input (params `+0x0C`), with
`BaseW = 0x608` at `+0x10`; that is independent confirmation of the
direction.

### The input is a PackMemory suite, not a raw pointer

Block `+0x00` is a **PackMemory suite handle**.  The type-1 worker calls:

```asm
ldr   r0, [r7, #0x14]     ; block +0x00
bl    0xFFD03548          ; IsSuiteSignature / suite -> chunk
bl    0xFFD031B4          ; IsChunkSignature / chunk -> data
```

`0xFFD03548` and `0xFFD031B4` are from `../PackMemory/PackMem.c`; they check
the `MemSuite`/`MemChunk` signatures and return the JPEG data pointer.  A raw
buffer fails those checks, and the engine never gets a valid input address.

The Dp path wraps the raw JPEG with:

```text
Dp_CreatePackMemory(buf, size)  0xFFAA2E48
  -> wraps buf in a PackMemory suite
  -> stores the suite handle at [0x4EBC]
  -> returns 0 on success

Dp_DeletePackMemory()           0xFFAA3000
  -> deletes the suite at [0x4EBC]
```

`Dp_ExecuteJpegDecoding` reads `[0x4EBC]` and stores it at block `+0x00`.
The output at `+0x14` is still a raw YUV buffer pointer.

## YUV resizing and rectangle coloring blocks

These are the two other jobs in a playback pass.  Their parameter blocks are
different from the decode block.

### Type 4: `ExecuteYuvResizing` (`0x6C` bytes)

The worker at `0xFFC478B8` logs `BaseAdd`/`BaseW` and `x/y/w/h` for an input
and an output region.  The captured main block (request `+0x14`) is:

```text
+0x00  00000000   ZoomMode
+0x08  FFD076BC   YuvMode/table pointer
+0x0C  10A00064   input BaseAdd (the type-1 YUV output)
+0x10  00000608   input BaseW  1544
+0x14  00000000   input x
+0x18  00000000   input y
+0x1C  00000608   input width 1544
+0x20  00000404   input height 1028
+0x28  1067E7F4   output BaseAdd
+0x2C  000002D0   output BaseW 720
+0x30  00000000   output x
+0x34  00000018   output y 24
+0x38  000002D0   output width 720
+0x3C  000000D8   output height 216
+0x40  00000002   YuvMode
+0x44  00000004
+0x48  000000C1
+0x4C  000000B4
+0x50  00000101
+0x54  000000D8
```

The preview block uses input `0x17E9E064` / stride `0x140` and output
`0x10716680` / stride `0x2D0`, with a `0x140 x 0xF0` input and `0x2D0 x 0xF0`
output.  The exact meaning of the `0x40...` tail is not established.

### Type 6: `ExecuteRectangleColoring` (`0x3C` bytes)

The captured block fills a display region:

```text
+0x00..+0x24  00000000
+0x28  1067E7F4   base address
+0x2C  000002D0   base width 720
+0x30  00000000   x
+0x34  00000000   y
+0x38  000002D0   width 720
+0x3C  000000F0   height 240
```

This is the `clear/fill` step that precedes the analysis and decode.  The
offsets are inferred from the decoded values.

## Analysis job and the info struct

The type-8 request uses the same `0x44`-byte block shape but its payload is
analysis-specific.  The first two words are still the JPEG buffer and size:

Main:

```text
+0x00  007B3248   PackMemory suite handle (JPEG)
+0x04  001F5A5B   JPEG size
+0x08  "ect:968660*/"   inline path/name fragment, not a pointer
+0x14  00123300
+0x18  000300A8   driver handle
+0x1C  000008E0
+0x20  00000000
+0x24  001232F8
+0x28  FFD288CC
+0x2C  FFD0B0D0
+0x30  FFCFF48C
+0x34  00030110   analysis completion event
+0x38  00030660
+0x3C  00000000
+0x40  FFC50E94
```

Preview:

```text
+0x00  0084B7C8   PackMemory suite handle (JPEG)
+0x04  00002800   JPEG size
+0x08  "ct:720*/285"     inline path/name fragment
+0x14  00123300
+0x18  000ECBB8
+0x1C  00000000
+0x20  00000000
+0x24  00000028
+0x28  0000000C
+0x2C  0084B7D4
+0x30  00002800
+0x34  00000002
+0x38  FFD120B4
+0x3C  10849148
+0x40  00000000
```

The two payloads are clearly different analysis modes (main vs. preview).
Do not assume a single layout beyond `+0x00`/`+0x04`.

### Info struct captured at completion

The type-8 handler stores results in the caller-provided struct and passes
its pointer as the request `tag`.  The completion callback receives the tag
in `r0`; the probe copies `0x200` bytes there.  Dumping the same pointer
later from the menu is useless: Canon has already freed or reused it (the
deferred dump contained a `[GUI] SetPlayerErrorCode(0)` string).

Main struct at `0x000EC76C`.  The "Meaning" column is inferred from the
values and from the decode block; only `+0x000`/`+0x004` are directly
confirmed by the completed-analysis log:

| Offset | Value | Meaning |
|---|---|---|
| `+0x000` | `00000C10` | width 3088 |
| `+0x004` | `00000808` | height 2056 |
| `+0x008` | `00000001` | analysis valid/complete |
| `+0x00C` | `FF883BCC` | ROM constant/table pointer |
| `+0x018` | `00030668` | small-memory object |
| `+0x01C` | `0003066C` | small-memory object |
| `+0x024` | `FFC4ED1C` | code pointer |
| `+0x044` | `000EC830` | pointer into this block (`tag + 0xC4`) |
| `+0x054` | `000EC7D8` | pointer into this block |
| `+0x058` | `000EC7D4` | pointer into this block |
| `+0x05C` | `FFD288CC` | ROM function pointer |
| `+0x060` | `FFD3367C` | ROM function pointer |
| `+0x068` | `000000D8` | work area value |
| `+0x06C` | `000002D0` | work width 720 |
| `+0x070` | `00000018` | work value 24 |
| `+0x090` | `00848B74` | low-memory work buffer |
| `+0x0D0` | `001F5A5B` | JPEG input size (same as block `+0x04`) |
| `+0x0E0` | `007B3114` | JPEG buffer header |
| `+0x0E4` | `007B3248` | JPEG input address (same as block `+0x00`) |
| `+0x0EC` | `00A00000` | input buffer limit |
| `+0x0F0` | `0C100078` | 3088 in the high half |
| `+0x0F4` | `00000808` | 2056 |
| `+0x108` | `0000007D` | 125 |
| `+0x10C` | `00000008` | 8 |
| `+0x110` | `00000001` | 1 |
| `+0x114` | `06400003` | EXIF tag/field |
| `+0x118` | `36323032...` | ASCII `2026:11:11 16:52:30` (`32 30 32 36 ...`) |
| `+0x188` | `00810081` | component/table value |
| `+0x1A4` | `00000060` | 96 |
| `+0x1A8` | `00090009` | component count/size pair |
| `+0x1AC` | `08080C10` | 3088x2056 packed again |
| `+0x1B0` | `0B2010B0` | component/quantisation table data |
| `+0x1B4` | `00730073` | component data |

Preview struct at `0x000ECBA0` uses a different layout after `+0x00`:

| Offset | Value | Meaning |
|---|---|---|
| `+0x000` | `00000140` | width 320 |
| `+0x004` | `000000F0` | height 240 |
| `+0x008` | `00000000` | not the same "valid" flag |
| `+0x038` | `0084B7C8` | JPEG input address (same as block `+0x00`) |
| `+0x03C` | `00000003` | 3 |
| `+0x044` | `00004B10` | 19216 |
| `+0x048` | `0001AF60` | 110432 |
| `+0x050` | `FF8808AC` | ROM pointer |
| `+0x054` | `000002D0` | 720 |
| `+0x058` | `000000F0` | 240 |
| `+0x05C` | `00486E20` | pointer |
| `+0x068` | `FFCFF284` | ROM pointer |
| `+0x074` | `00122010` | small-memory object |
| `+0x078` | `FFD288CC` | ROM function pointer |
| `+0x0BC` | `1000006C` | high-memory pointer |
| `+0x0E4` | `00017D1C` / `00017D40` | per-decode heap pointer |
| `+0x0F0` | `007AE4CC` | work buffer |
| `+0x104` | `000ECCB8` | pointer to the next sub-object |
| `+0x120` | `EEEEEEEE` | fill pattern |
| `+0x124` | `00000001` | 1 |
| `+0x128` | `0000001E` | 30 |
| `+0x140` | `FFD25D74` | ROM function pointer |
| `+0x1B0` | `00000004` | 4 |
| `+0x1B4` | `00000002` | 2 |
| `+0x1B8` | `00000018` | 24 |
| `+0x1BC` | `00000018` | 24 |

The full 512-byte dumps for all three captures are in
`/home/x/work/ROMJPEG.LOG` under `=== captured type8 info structs ===`.
Only the first two words (width/height) and the JPEG input address are
consistent between the main and preview structs.

## Why the direct type-1 job stalled

The probe's hidden action built a type-1 request with the old mapping:

```text
+0x00 output buffer       (wrong: should be the JPEG input)
+0x14 embedded JPEG       (wrong: should be the output)
```

With `romjpeg.decode_unsafe=1`, the status line reported:

```text
p=0 w=1 c=0 r=-1 q=0
```

which means:

- `p=0`: `PostMessageQueue` succeeded;
- `w=1`: the 3 s wait timed out;
- `c=0`: the callback was never called;
- `r=-1`: no result was written;
- `q=0`: the queue count returned to zero, so the task **did** consume the
  message and is stuck inside the worker.

That is exactly what a transposed block produces: the worker parses the
uninitialized output buffer as JPEG data and writes decoded YUV into the
small JPEG staging buffer.  It is not necessary to invoke the missing
analysis state to explain the first stall.

The transposed block was not the only problem.  After correcting it and the
memory regions, the job still stalled (`q=0`, no callback) because `+0x00`
was still a raw JPEG pointer.  The worker resolves `+0x00` through the
PackMemory suite/chunk accessors; a raw buffer is rejected.  See
[The input is a PackMemory suite](#the-input-is-a-packmemory-suite-not-a-raw-pointer).
The queue path needs `Dp_CreatePackMemory` as well.

The playback caller still sends `type 8` before `type 1`, because the caller
needs the dimensions to build the decode block and the output buffer.  That
is a caller dependency, not an engine dependency.

## Direct-call recipe (corrected)

A standalone type-1 job needs:

1. Call `IMPD_InitializeImagePlayDriver()` (`0xFFC49C24`) once, or confirm
   `[0x300A4] == 1` and `[0x30100] != 0`.  The higher-level
   `IMP_InitializeImagePlayer()` (`0xFFC52AC8`) also exists, but the probe
   uses the IMPD entry directly.
2. Acquire the driver with `Dp_GetImagePlayDriverResource()`
   (`0xFFA8BDD8`) or use the static handle at `0x300A8`.
3. Wrap the JPEG in a PackMemory suite with `Dp_CreatePackMemory(buf, size)`
   (`0xFFAA2E48`).  It stores the suite handle at `[0x4EBC]`.  Do not put the
   raw JPEG pointer in the block; the worker expects the suite handle.  The
   raw buffer must stay alive until the suite is deleted.
4. Allocate the YUV output.  The captured main output is at `0x10A00064` and
   the preview at `0x17E9E064`; the probe uses `fio_malloc` (`0x17...`) for
   the output.  The main 1544x1028 output needs about 2.4 MB at 8-bit YUV
   4:2:0.
5. Fill the block exactly as in [Block layout correction](#block-layout-correction).
   `+0x00` is `[0x4EBC]` (the suite handle); `+0x14` is the raw YUV output.
   Use `Pfil1=1, PreRes=1` and `xxa..xyb=1` for a full-size decode.
6. Allocate the `0x80` request with `0xFFD0679C`, set ops/type/callback/tag
   and copy the `0x44` block.  `PostMessageQueue(queue, request, 0)`
   (`0xFFCFE4C4`).
7. Wait for the callback `(tag, status)`; `status == 0` means success.
8. `clean_d_cache()` before reading the output, because the engine writes
   through DMA.
9. On success, call `Dp_DeletePackMemory()` (`0xFFAA3000`), then free the raw
   buffers.  On timeout, leave both allocated and reboot.

Do not put a raw JPEG pointer at `+0x00`.  The worker's
`IsSuiteSignature`/`IsChunkSignature` accessors will reject it and the job
will stall even though the queue accepted the message.

### Calling the worker directly

The IMPD task dispatcher is not strictly required.  The type-1 worker at
`0xFFC47214` takes a request pointer and performs the whole decode:

```text
build a 0x80-byte request
  +0x00 0xFFC46B9C
  +0x04 1
  +0x08 0
  +0x0C callback (tag, status)
  +0x10 tag
  +0x14 corrected 0x44 block

call 0xFFC47214(request)
```

The worker copies the block into the decode object at `0x300B0`, registers
its own completion callbacks (`0xFFC3F948` / `0xFFC3F9D4`), calls
`SetParameterDecodeJpeg` (`0xFFC3FA60`) to initialize the decode module,
starts `RequestDecodeJpeg(0)` (`0xFFC3E1BC`), and waits on the IMPD
completion semaphore at `0x30098` with a 5 s timeout (`0xFFC46D64`).

Requirements:

- `IMPD_InitializeImagePlayDriver` (`0xFFC49C24`) must have run so `0x30098`
  exists; the worker itself initializes the decode module on first use.
- The Dp resource handle `[0x4E98]` is **not** used by this path.
- Only one decode at a time: the worker uses the static `0x300B0` object and
  the static completion semaphore.
- The request and buffers must be cache-cleaned before the call; the output
  must be cache-cleaned before reading.

The worker calls the request callback with `(tag, 3)` on success and
`(tag, 9)` on timeout/error.  It may call it twice on success (once from
`0xFFC46D64` and once from the outer worker).  The probe action
**Decode 160x120 worker** implements this path.

### Decoded output format (validated)

The engine output is **packed 4:2:0**, not planar:

```text
row stride = width * 3 / 2          (240 bytes for 160 pixels)
frame size = width * height * 3 / 2 (28,800 bytes for 160x120)
each 6-byte group = U, Y0, V, Y1, Y2, Y3
U/V are signed 8-bit chroma, 0 = neutral
```

The Y plane is extracted with `p[1], p[3], p[4], p[5]` from each group.
On the embedded 160×120 test image the extracted Y plane matches the
generator with **MAD 0.17 and max difference 2**:

```text
(10,10)   Y=32   expected 32
(100,20)  Y=76   expected 76   red
(140,20)  Y=150  expected 150  green
(100,100) Y=29   expected 29   blue
(140,100) Y=255  expected 255  white
```

The full decode took **17 ms** from queue post to callback (`post_to_cb`)
for 160×120 and **7 ms** for 320×240.  The 320×240 Y plane also matches the
generator with **MAD 0.175 and max difference 1**.  A real 640×480 4:2:0
baseline JPEG decoded at scale 2 (320×240 output) took **98 ms** and produced
a full Y plane (`nonzero=76800/76800`, min 2, max 254).  On the same file
picojpeg took **655 ms** for full luma and **977 ms** for full RGB (strip
writes), so the engine is ~6.7× faster for luma and ~10× for RGB, while
producing a smaller 320×240 output.  The luma samples match at half
coordinates.

`Dp_CheckJpegInfo` is not a general validator: slot 1 accepts exactly
160×120, and slot 0 requires width ≥640.  Playback’s 320×240 preview does not
use it, so the probe skips the check for 320×240.

### File-backed decode stability

The queue + PackMemory path is stable when the JPEG buffer stays alive in the
fio/ML heap for the whole decode.  Embedded images in module memory are also
stable.  Two file-backed variants crash the camera with Canon `ExternalError
99`:

| Variant | Result |
|---|---|
| Embedded JPEG in module memory | stable |
| `fio_malloc` file buffer held through decode | decodes; 640x480 scale-2 card-door power-cycle clean |
| direct `fio_malloc` buffer wrapped by PackMemory | **validated default**; 2026-11 matrix below, no Canon low-memory copy, no leaks |
| Canon `AllocateMemory` copy, fio kept alive | legacy `jpeg_lowmem=1`; 4.4 MB real file and repeated 252 KB files fail `jpg=00000000`; caused the menu/Trash freeze |
| `FIO_ReadFile` into Canon `AllocateMemory` low memory | `Err99` when decode starts |
| `fio_malloc`, copy to Canon, free fio before decode | `Err99` immediately after free |

Validated one-shot matrix:

| Source | Scale | Output | Runs | Engine |
|---|---:|---:|---:|---:|
| 640x480 | 1 | 772 KB | 3 | 6-89 ms |
| 1280x960 | 1 | 3.1 MB | 5 | 15-103 ms |
| 1920x1080 | 1 | 5.2 MB | 2 | 48-91 ms |
| real 4.4 MB | 4 | 1.9 MB | 3 | 191-194 ms |
| real 4.4 MB | 2 | 7.6 MB | 2 | 182-196 ms |
| 12 MP synthetic | 4 | 1.9 MB | 8 | 120-126 ms |
| 12 MP synthetic | 2 | 7.6 MB | 2 | 120-123 ms |
| 12 MP, forced full | 1 | ~29 MB | — | clean abort |

Every run restored `mfree`/`afree` and the ImagePlayer state exactly to the
job-start baseline; Trash was pressed after each run.  The 640 scale-2 test
followed the sequence below; a later card-door cycle after the real 4.4 MB
scale-2 decode also recovered cleanly.

```text
decode -> shot -> playback -> delete photo -> decode
       -> card-door power-off -> close -> boot -> modules load -> decode
```

Opening the door powered the camera off; closing it powered the camera on,
reloaded the ML modules, and the next decode worked.  Repeat the card-door test
before relying on it in production.  `Dp_DeletePackMemory` and
`Dp_ReleaseImagePlayDriverResource` are still called as before.

Request release is separate from the file-backed limits.  The type-10
notification frees the original request (`0xFFC49B04`); `romjpeg.release_mode=4`
does this after every successful decode.  With it, **eight consecutive
320x240 hardware-only one-shot decodes** completed without a crash; the
earlier five-run test also opened Trash and took a photo.  Picojpeg-only is
also stable, but **interleaving picojpeg comparisons between hardware decodes
crashed** after about four hardware calls; use separate sessions for the two
decoders.

Conclusion: the hardware decoder is very fast (engine 4-12 ms versus picojpeg
luma 122-152 ms and RGB 195-210 ms on 320x240), and the one-shot file path is
validated across the matrix above, including 7.6 MB outputs and a real 4.4 MB
source.  The Canon low-memory copy was the Trash trigger and is gone by
default.  Keep picojpeg2 as the production fallback.  The native path is
integrated into Stacker Max/Average, ps_post, cinemagraph, bolt_det, sharpstk
and an experimental pano JPEG ghost.  bolt_det keeps EXIF thumbnails on
picojpeg and uses the ROM decoder only for its JPEG 1/8 source.  sharpstk uses
the ROM decoder for thumbnails and crops; its default 1/2 scale for M/L bounds
the decoded image.

`imgview` is the native fullscreen viewer.  `pic_view` runs in playback and
therefore stays on picojpeg.  The viewer's default architecture is: decode in
photo mode, render a 720x240 packed-YUV frame, `enter_play_mode()`, then write
both Vram descriptors.  The menu entry starts in Canon's current folder
(`get_dcim_dir()`); LEFT/RIGHT rescans that folder and decodes only the
requested file into one canvas.  A clean pre-job ROM failure can switch the
boot backend to picojpeg one-way through
`jpeg_rom_backend_fallback_pico()`; a timeout or failed release is not
retryable.  Repeat the card-door test before promoting native as the default,
and do not mix the two decoders in one session.

`imgview.decode_in_play` is enabled by default and passes
`JPEG_ROM_DECODE_ALLOW_PLAY`.  It keeps the previous frame on the playback
descriptors and decodes the next requested file into canvas memory,
presenting the new frame only when it is ready.  The guard exists because
Canon playback shares the ImagePlayer; the decoder still returns `EBUSY` if
the driver is held, and imgview falls back to the photo-mode path.  Do not use
the flag from any other module.

## Full-scale decoding

The one-shot file path accepts JPEGs up to 8 MB with dimensions up to 8192
(packed 4:2:0 requires multiples of 8; real Canon files qualify).  Output size
is controlled by two configs:

```text
romjpeg.decode_scale     0 = auto (default), 1/2/4/8 = forced
romjpeg.decode_max_kb    output allocation cap, default 4096 (clamped 256..16384)
romjpeg.jpeg_lowmem      0 = pass the file buffer directly (default)
                         1 = legacy Canon AllocateMemory copy
romjpeg.memlog           1 = mfree/afree/amax and ImagePlayer state
romjpeg.settle_ms        delay before the task exits, default 1000
```

Scale 1 is full resolution.  Auto tries 1, 2, 4, 8 and picks the first whose
allocation fits the cap; forced scale aborts before the engine if it does not
fit, logging the needed bytes and cap.  Output width and height must be even
(packed 4:2:0 stride is `width*3/2`), so auto skips a scale that would produce
an odd axis; scale 8 can do that for some otherwise valid sources.  The
allocation is the packed 4:2:0 frame + Y plane + 4 KB:

| Source | Scale | Output | Allocation |
|---|---:|---:|---:|
| 640x480 | 1 | 640x480 | ~772 KB |
| 1280x960 | 1 | 1280x960 | ~3.1 MB |
| 1920x1080 | 1 | 1920x1080 | ~5.2 MB |
| 12 MP (4272x2848) | 4 | 1068x712 | ~1.9 MB |
| 12 MP | 2 | 2136x1424 | ~7.6 MB |
| 12 MP | 1 | 4272x2848 | ~29 MB (infeasible) |

Full-scale 640x480/1280x960 fit 4 MB; 1920x1080 needs ~6 MB.  Full-scale
12 MP would need ~29 MB and is not attempted.  The file buffer is kept alive
through the decode and passed to `PackMemory` directly.  The old copy into
Canon `AllocateMemory` was removed because that pool has only ~0.6-0.7 MB free
after module relocation; it caused `jpg=00000000` for the 4.4 MB real file and
for the 252 KB 12 MP file after a few runs.  `romjpeg.jpeg_lowmem=1` restores
the copy for comparison.

File reads must leave a full sector of slack (PITFALLS 15.2b).  The readers
allocate `size + 1 KB + 32`, align the JPEG start, fill the slack with `0xA5`
and log `slack=N/1024`.  In the 2026-11 direct-source tests the count was 0 for
9 KB through 4.4 MB, so the overrun did not reproduce there; keep the slack as
defensive code.  The 2026-11 matrix validates 640x480, 1280x960 and 1920x1080
full scale, a real 4.4 MB source at scale 4/2, and 12 MP at scale 4/2, with
Trash after every run and a full-scale card-door cycle.

`romjpeg.memlog=1` logs absolute `mfree/afree/amax` and the ImagePlayer
globals after each job.  Do **not** take/give `0x4EAC` or `0x30098` from a
module task: they are ROM semaphores and doing so hung the task after `state
after job`, leaving `rj_busy` set.  The earlier menu/Trash freeze was the Canon
low-memory copy; the direct source fixed it, and every validated run returned
memory and state to baseline.

## Output-capture alternative

If the goal is only to obtain decoded pixels while Canon playback is
running, hook the type-1 completion callback `0xFFC5856C` instead of
replaying the job.  The callback receives `r0 = tag` and `r1 = status`; the
tag is `0` for playback jobs, so the decoded buffer address must be
remembered from the preceding `PostMessageQueue` capture (the `+0x14` word
of the type-1 block) or read from the request itself in a deeper hook.

Serial playback makes a single "last decode" global sufficient.  The main
output for the captured image was `0x10A00064` (the JPEG input was
`0x007B3248`) and the preview output was `0x17E9E064`.  The next type-4
job reads exactly those addresses.

This route avoids replaying the analysis, but it ties ML to the playback UI
and is not a background decoder.

## Open questions

- The exact meaning of the `Pfil1`, `PreRes`, `xxa`, `xxb`, `xya`, `xyb`
  values beyond the captured `2,2,1,1,1,1` and `1,1,1,1,1,1` cases.
- The YUV pixel format and stride of the decode output.  `BaseW` is the
  output base width; whether the data is 4:2:0, 4:2:2 or planar is not yet
  confirmed by a pixel dump.
- Whether the type-4 job's `+0x2C` VRAM pointer and `+0x30 = 0x2D0` stride
  are the display window or an intermediate buffer.
- The meaning of the type-10 notification and whether it must be sent for
  a one-shot job.  The captured sequence always pairs it with a real job,
  but a direct type-1 job does not need it.
- Whether the analysis info struct is required by any other engine entry
  (for example the twin-decode path at `0xFFC474E8`).  The single decode
  worker does not read it.

## Reproducing the capture

Config in `ML/SETTINGS/romjpeg.cfg`:

```text
romjpeg.capture=1
romjpeg.decode_unsafe=0
romjpeg.resource=0
```

Reboot, then in shooting mode:

1. **Debug -> ROM JPEG probe -> Install post capture hook**.
2. Confirm both readbacks:

```text
post patch literal=0 trampoline=0 target=0
post cave literal readback=008c....
info patch literal=0 trampoline=0 target=0
info cave literal readback=008c....
```

3. Exit ML, enter Canon playback, display one JPEG, wait for it to render.
4. Return to ML, run **Dump post captures**.
5. Copy `ROMJPEG.LOG` and reboot.

The log contains the 24 posts, the per-job `0x80`-byte requests and the
three type-8 info structs.  The probe writes each line to the card as it is
produced, so a hang leaves the last completed step on the card.

## Risks and safety

- The hooks patch playback/core queue code and jump into module `.text`.
  Do not unload the module while installed; reboot to clear.
- A malformed decode block can make the engine DMA to a bad address.  Keep
  test images small and allocate generous output buffers.
- The IMPD task and driver are shared with Canon playback.  Do not run a
  probe job while Canon is in playback.
- Canon playback has already produced `ExternalError 99` on this camera
  (`work/log000.log`, first error after `RequestDecodeJpeg`/`DrawImageToVram`
  while zooming).  Rule out a corrupt file or a known-bad zoom before
  blaming the probe.
- The addresses are specific to 450D 1.1.0.  Keep them in the 450D module,
  not in shared code.

## Evidence map

| File | Contents |
|---|---|
| `romjpeg.c` | probe, hooks, captures, queue/PackMemory hardware decode |
| `rj_test_jpeg.h`, `rj_test_jpeg_320.h` | embedded 160x120 and 320x240 baseline JPEGs |
| `../../investigations/rom-jpeg/make_test_jpeg.py` | generator for both embedded JPEGs |
| `../../investigations/rom-jpeg/README.md` | subsystem map, entry points, stage notes |
| `../../investigations/rom-jpeg/eno-jpeg4.md` | EnoJPEG4 software decoder RE |
| `../../investigations/rom-jpeg/rommap.py` | string/xref/BL/function mapper |
| `../../investigations/rom-jpeg/disasm/` | objdump ranges used above |
| `/home/x/work/ROMJPEG.LOG` | latest capture/decode log |
| `/home/x/work/ROM1.BIN` | 450D 1.1.0 ROM dump, base `0xFF800000` |

Regenerate the static pieces with:

```sh
cd investigations/rom-jpeg
./rommap.py map
./rommap.py func 0xFFC4A520
./rommap.py xref 0xFFC4A628
./rommap.py disasm 0xFFC47214 0xFFC47310
```
