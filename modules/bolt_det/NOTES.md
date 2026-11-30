# bolt_det — night lightning stills detector

Status: implemented. Thresholds are still starting points pending field tuning.

Directory: `modules/bolt_det/`
Module name: `bolt_det` (8 characters, ML limit is 8)
Output: `bolt_det.mo`

This is a standalone module, separate from `bolt_rec` and `timelapse_video`.

## Goal

After a night / long-exposure intervalometer sequence has finished, scan the
new JPG/CR2 stills on the card, detect frames that contain lightning, and copy
those frames to a separate folder.  For CR2-only frames the embedded JPEG
preview is used for detection; the RAW sensor data is never decoded.

This is a **post-sequence classifier**, not a lightning trigger. It can only
find strikes that were already captured. Reliable capture still depends on a
long enough exposure.

## Decisions

| Item | Decision |
|---|---|
| Module name | `bolt_det` |
| Menu location | `Shoot -> Lightning stills` |
| Default action | **Copy** |
| Save RAW | **ON** by default (user shoots RAW+JPEG) |
| Scan modes | Auto after intervalometer stop **and** manual `Scan now` |
| Default sensitivity | Medium |
| Destination | `B:/DCIM` by default; `B:/DCIM/LIGHTNING` and `B:/ML/LIGHTNING` selectable |
| Log | OFF by default |
| Detection source | EXIF thumbnail (JPG), TIFF IFD1 thumbnail (CR2), or 1/8 JPEG |
| CR2 source | Embedded JPEG preview from IFD0, never RAW sensor data |
| Detection context | Temporal median/background over the sequence |
| Original sequence | Left intact by default |

## Non-goals

- Do not trigger a shutter on lightning.
- Do not record video or create an AVI.
- Do not re-encode or resize JPEGs.
- Do not detect in daylit scenes; this is for night / LE work.
- Do not decode CR2 RAW sensor data or demosaic Bayer data. Use the embedded
  JPEG preview instead.
- Do not link against `bolt_rec` or `timelapse_video`. Copy the small scanner
  logic instead of creating a fragile cross-module dependency.

## Menu

```
Shoot -> Lightning stills
  Enabled:        OFF / ON
  Scan:           Auto + manual / Manual only
  DCIM folder:    B:/DCIM folder pickbox
  Scan now:       last 20 frames in the selected folder
  Refresh list:   rescan B:/DCIM for the pickbox
  Scan count:     20
  Source:         Thumbnail / JPEG 1/8
  Confirm:        OFF / ON
  Strong skip:    OFF / ON
  Sensitivity:    Low / Medium / High / Faint
  Action:         Copy / Move / Report
  Destination:    B:/DCIM / B:/DCIM/LIGHTNING / B:/ML/LIGHTNING
  Save RAW:       OFF / ON
  Log:            OFF / ON
  Status:         idle / scanning 4/10 / found 2
```

`Scan now` processes the last `Scan count` JPG/CR2 stills in the selected
`DCIM folder`.  The pickbox lists every directory directly under `B:/DCIM`
(newest numeric folder first) and remembers the selection by name across
refreshes.  The folder list is a cache: the menu update path never calls FIO.
The poll task refreshes it after startup, when the ML menu or playback closes,
and after a scan finishes; `Refresh list` queues an extra refresh that runs
once the menu is closed.  This is the test path for an existing sequence.

Warnings must only be set from the non-editable `Status` row. Do **not** call
`MENU_SET_WARNING()` from an editable entry: that froze the 450D menu in the
`timelapse_video` module.

## Config names

```c
CONFIG_INT("bolt.det.enabled",     bolt_det_enabled,     0);
CONFIG_INT("bolt.det.scan_auto",   bolt_det_scan_auto,   1);  /* auto + manual */
CONFIG_INT("bolt.det.scan_count",  bolt_det_scan_count,  20);
CONFIG_INT("bolt.det.folder",      bolt_det_folder_index, 0);  /* DCIM pickbox */
CONFIG_INT("bolt.det.sensitivity", bolt_det_sensitivity, 1);  /* 0/1/2/3 */
CONFIG_INT("bolt.det.action",      bolt_det_action,      0);  /* 0 copy, 1 move */
CONFIG_INT("bolt.det.dest",        bolt_det_dest,        0);  /* 0 DCIM, 1 DCIM/LIGHTNING, 2 ML/LIGHTNING */
CONFIG_INT("bolt.det.save_raw",    bolt_det_save_raw,    1);
CONFIG_INT("bolt.det.log",         bolt_det_log,         0);
CONFIG_INT("bolt.det.source",      bolt_det_source,      0);  /* 0 thumb, 1 JPEG 1/8 */
CONFIG_INT("bolt.det.confirm",     bolt_det_confirm,     0);  /* 1/4-scale confirm */
CONFIG_INT("bolt.det.strong_skip", bolt_det_strong_skip, 1);  /* skip confirm on strong screening */
#ifdef FEATURE_ROM_JPEG_DECODER
CONFIG_INT("bolt.det.hw_jpeg",     bolt_det_hw_jpeg,     0);
CONFIG_INT("bolt.det.hw_max_kb",   bolt_det_hw_max_kb,   4096);
CONFIG_INT("bolt.det.hw_window",   bolt_det_hw_window,   12);
#endif
```

All must be listed in `MODULE_CONFIGS_START()` / `MODULE_CONFIGS_END()`.

## Lifecycle

- `MODULE_INIT`:
  - add the Shoot menu,
  - create the poll task after a short delay (3000 ms, like `timelapse_video`),
  - do not touch the card during init.
- `MODULE_DEINIT`:
  - set shutdown/cancel,
  - let an in-progress copy finish or fail cleanly,
  - do not create new files.

Task parameters:

- poll task: priority `0x1a`, stack `0x4000`
- scan worker: priority `0x1b`, stack `0x4000`
- only one scan worker at a time.

Avoid `NotifyBox()` from the worker/poll task; use the menu status row and the
log file.

The scan normally runs after the menu closes, so the Status row is not visible
while it works.  Publish progress through `statusbar_message()` on the 450D
bottom strip, as described in `PITFALLS.md` 3A.1: `BoltDet: scanning card...`
while the DCIM tree is walked, then `BoltDet: scanning N/M` for the
thumbnail/detection pass.  Keep the final result visible for a few seconds
(`statusbar_message(msg, 5000)`) and clear the strip on deinit.  Do not draw
from the menu update path or call card I/O there.

The poll task blinks the blue info LED (`info_led_on/off`, 500 ms) while
`bolt_worker_active` is set, and turns it off when the worker finishes,
fails, is disabled, or the module unloads.  Keep LED handling in the poll
task; do not block the worker on it.

`bolt_wait_menu_closed()` also treats Canon playback as busy.  Playback reads
and decodes files through the same Canon image buffers, so card I/O and
1/4-scale confirmation wait until playback exits.  The worker aborts a
decode if playback starts mid-frame.

## Workflow

### Auto scan

1. Poll `is_intervalometer_running()`.
2. On the rising edge:
   - scan `B:/DCIM`,
   - store a per-folder baseline: folder name, prefix, min/max file number,
   - record whether the module was armed late.
3. On the falling edge:
   - wait 2500 ms for Canon's write queue to publish the last JPG/CR2,
   - wait for the last file to be stable,
   - scan the DCIM tree again,
   - build the list of new stills from the baselines,
   - start the worker.
4. Worker:
   - decode thumbnails and build the median background,
   - score each frame,
   - copy/move flagged frames,
   - log results,
   - update status.

If the module is enabled while the intervalometer is already running, record
the current maximum as the baseline and scan only files that appear afterwards.
Earlier frames can still be processed with `Scan now`.

### Manual scan

`Scan now`:

1. Refuse if the intervalometer is still running.
2. Use the selected `DCIM folder`.  If the pickbox cache is empty (for example
   before the first refresh), fall back to the newest DCIM folder with stills
   (highest numeric folder prefix; fall back to the highest `max_fn` for
   non-numeric names).  File numbers restart at 0001 after a folder rollover,
   so `max_fn` alone is not reliable for this.
3. Take the last `Scan count` stills, sorted by file number ascending.
4. Run the same detection and copy/move pass.
5. Existing destination files are skipped/renamed, so repeated scans are safe.

## DCIM scanning

Do not trust `get_dcim_dir()`, `get_file_prefix()`, or
`get_shooting_card()->file_number` on this port. Observed problems:

- `get_dcim_dir()` remains `000CANON` after the camera creates `100CANON`;
- `get_file_prefix()` can return `.*s`;
- `file_number` can stay `0`.

Use the same approach as `tl_video_scan.c`:

- scan `B:/DCIM/*` directories,
- parse names generically as `<prefix><4 digits>.JPG`,
- try the preferred prefix first, then fall back to the generic parser,
- keep a per-folder baseline.

Suggested limits:

```c
#define BOLT_MAX_PATH       128
#define BOLT_MAX_PREFIX     8
#define BOLT_MAX_FOLDERS    16
#define BOLT_MAX_DIR_NAME   16
#define BOLT_MAX_QUEUE      64
#define BOLT_SCAN_COUNT_MAX 999
```

### Folder pickbox cache

`bolt_refresh_dcim_dirs()` reads only the directory entries directly under
`B:/DCIM` and stores their names, newest numeric folder first.  This is a
separate, cheap pass from `bolt_scan_dcim()`, which still scans each folder's
files for baselines.  The cache is refreshed from the poll task only, never
from the menu update callback; the menu reads `bolt_dcim_dir_count()` and
`bolt_dcim_dir_name()`.  The selected folder is remembered by name across
refreshes, with index 0 as the default (newest).  Directory detection accepts
`ATTR_DIRECTORY`, the observed `mode & 0x22` form, and a numeric name fallback
without a dot.

### Baseline rules

At arm time, for each folder store:

```c
typedef struct
{
    char name[16];
    char prefix[BOLT_MAX_PREFIX];
    int min_fn;
    int max_fn;
    int count;
} bolt_folder_baseline_t;
```

At scan time:

- existing folder: process `baseline.max_fn + 1 ... current.max_fn` using
  `MOD(..., 10000)`;
- folder that did not exist at arm time: process all its stills;
- current `max_fn < baseline.max_fn`: the folder was reset/renumbered; log it
  and skip to avoid reprocessing old frames;
- a delta above ~1000 files is suspicious; log it and skip.

Process files in ascending order so the median background is chronological.

## Detection

### Thumbnail extraction

Read at most 96 KB from the start of the JPEG. The EXIF APP1 segment is limited
to 64 KB, and Canon stores the thumbnail inside it.

Parse:

1. JPEG SOI `FF D8`;
2. APP1 `FF E1` + length;
3. `Exif\0\0`;
4. TIFF header (`II*\0` or `MM\0*`);
5. IFD0, then the next-IFD offset -> IFD1;
6. IFD1 tag `0x0201` = thumbnail offset, `0x0202` = thumbnail length;
7. offsets are relative to the TIFF header.

All offsets and lengths need bounds checks.

Fallback:

- scan the header bytes for a second `FF D8 FF` before the main SOS and try to
  decode from there to `FF D9`;
- if no thumbnail is found, log `no thumbnail` and skip that frame.

### JPEG 1/8 screening

`Source = JPEG 1/8` reads the complete JPEG and calls
`pjpeg_decode_init(..., reduce=1)`.  picojpeg then decodes only the DC
coefficient of each block: one luma sample per 8x8 block.  On a 4272x2848
450D JPEG this gives roughly 534x356 luma, about 11x more pixels than the
EXIF thumbnail and still small enough for the 32-frame temporal median
(~6 MB for all 32 planes).

The reduced MCU layout is not the same as a normal decode.  Copy one sample
per luma block from `m_pMCUBufR/G/B`; the block offsets are the same as the
normal decode (`0, 64, 128, 192`, with the special 8x16 case at `0, 128`).
Do not reuse the 8x8 pixel-copy loop for reduce mode.

Whole-file reads used by this path must be bounds-checked against
`BOLT_MAX_JPEG_BYTES` (32 MB) and freed after picojpeg consumes the stream.

Mixed folders are normal: a JPG 1/8 plane is 534x356 while a 450D CR2 preview
1/8 plane is 282x188.  The window loader therefore normalises all usable
frames to the largest plane with nearest-neighbour sampling before computing
the median.  Log one informational `mixed frame sizes normalized to WxH`
line, not one error per frame.

### Hardware JPEG screening

With `ML_JPEG_DECODER=rom`, `bolt.det.hw_jpeg=1` (menu **HW JPEG**) and
`Source = JPEG 1/8`, the ROM decoder replaces picojpeg for the whole scan.

The decoder has no DC-only mode.  Screening therefore decodes at **scale 4**
and averages each 4x4 group to a **1/16 plane**:

```
4272x2848 -> 1068x712 (hw) -> 267x178 (screening plane)
3088x2056 ->  772x514 (hw) -> 193x128 (screening plane)
2256x1504 ->  564x376 (hw) -> 141x94  (screening plane)
```

The 1/16 plane keeps the native path inside `shoot_malloc`: 12 frames are
about 570 KB instead of 2.3 MB at 1/8.  Screening thresholds are divided by
about four for the native path (minimum residual pixels, strong residual
pixels, bright count, and the Faint cluster count).  The result is coarser
than picojpeg's 1/8 plane, so native and picojpeg metrics are not directly
comparable.

Confirmation still uses scale 4, so it is a true 1/4-scale luma decode.  Its
metrics and block grid are the same as the picojpeg quarter path.

`bolt.det.hw_max_kb` defaults to 4096; a 12 MP scale-4 frame is about 1.1 MB,
so the cap is comfortable.  `bolt.det.hw_window` defaults to 12 and bounds how
many luma planes are held at once; picojpeg keeps the 32-frame window.  The
native path also averages the scale-4 luma directly into the screening plane
(no separate full luma buffer) and frees every plane before confirmation, so
the shoot pool only has to hold the source JPEG plus one decoder image.

The module acquires one decoder backend at the start of the scan.  If the other
backend was already used since boot, the scan fails with `decoder busy; reboot`
instead of mixing decoders.  `Thumbnail` source always uses picojpeg, so HW
JPEG applies only to `JPEG 1/8`.

### CR2 support

A CR2 is TIFF-based, not a JPEG with APP1:

- IFD0 contains a large embedded JPEG preview (2256x1504 on the 450D, tag
  `0x0111` = StripOffset, `0x0117` = StripByteCounts);
- IFD1 contains the usual 160x120 JPEG thumbnail (tags `0x0201`/`0x0202`);
- IFD3 contains the RAW sensor data, which is not decoded here.

Frame selection:

- if both `IMG_1234.JPG` and `IMG_1234.CR2` exist, the JPG is the detection
  source and the CR2 is the `Save RAW` sidecar;
- if only the CR2 exists, the CR2 preview is the detection source and the CR2
  itself is copied for a flagged frame;
- scanner baselines use the union of JPG/CR2 file numbers.

`Source = Thumbnail` parses the CR2 IFD1 thumbnail.  `Source = JPEG 1/8` and
`Confirm = ON` use the IFD0 preview.  A 1 MB header window is read first; if
IFD1 or its thumbnail lies beyond it, the whole file is read once and parsed
again.

Only IFD0 and IFD1 may be searched for the preview.  IFD3 is the RAW payload:
it is a lossless JPEG whose stream also starts with `FF D8 FF` and is much
larger than the preview.  Selecting the largest `FF D8 FF` candidate picks the
RAW stream and makes picojpeg fail.  The 450D sample `IMG_0940.CR2` has its
IFD0 preview at offset `0xA298`, length `0x3E750` (2256x1504, 4:2:2), while
the RAW stream is much larger; this is the regression case to test.

### 1/4-scale confirmation and strong skip

`Confirm = ON` decodes each frame that the screening pass flagged at **1/4
luma scale** and checks for a compact bright/residual cluster before copying.
The 1/4 decoder produces 2x2 pixels per 8x8 block, so it preserves local
brightness structure while avoiding the full 8x8 IDCT.  This is cheap enough
to confirm 12 MP JPGs without a CR2 sidecar; when `IMG_1234.CR2` exists next
to `IMG_1234.JPG`, its 2256x1504 preview is still preferred because it is
smaller.

Thresholds are normalized for the 1/4 pixel count (`BOLT_CONFIRM_QUARTER_SCALE`,
default 16), so the same residual/cluster policy is used at full and 1/4 scale.
With `Source = JPEG 1/8`, each 1/8 background sample maps to a small block of
1/4 pixels; with `Source = Thumbnail`, the saturated-cluster rule is used.

`Strong skip = ON` (the default) accepts a frame without confirmation when the
screening cluster is saturated (`max 16x16 block count = 255`) **and** the
residual count is at least `BOLT_STRONG_RES_PIXELS` (default 4000).  This is
the fastest mode and should be validated on a no-lightning control sequence;
turn it OFF to force 1/4 confirmation of every flagged frame.

The 1/4 confirmation is still candidate-only and streams the JPEG MCU by MCU:
it keeps only the temporary JPEG file buffer and two full-res 16x16 block
counters, not a full-frame luma plane.  It yields with `msleep(1)` every 64
MCUs, updates `BoltDet: confirming N/M` on the status strip, checks
cancel/shutdown/playback, and aborts a candidate after 60 s.
This avoids both the large allocation and the non-yielding CPU loop that made
the camera appear frozen.  A confirmation decode failure or timeout rejects
the candidate and is logged, so an unverified frame is never reported or
copied.

### Decoding

Use a small permissively licensed JPEG decoder such as `picojpeg`.

- Decode the thumbnail to RGB.
- Convert to 8-bit luma:

```c
Y = (77 * R + 150 * G + 29 * B) >> 8;
```

- Store only the luma plane; free the RGB buffer immediately.
- Maximum thumbnail size: allow up to `256x192` (`49152` bytes per frame).
- Reject larger/unsupported thumbnails with a log message.

### Temporal background

For sequences up to `BOLT_MEDIAN_MAX` frames (suggested 32):

- collect one luma plane per frame,
- compute a per-pixel median across the sequence,
- compute the median/background mean.

For longer sequences:

- process in windows of up to 32 frames,
- overlap adjacent windows by ~8 frames so a strike near a boundary is not lost,
- or fall back to previous-frame comparison.

The median is the main advantage of post-sequence detection: static stars, the
moon, hot pixels, and fixed lights cancel out, while a lightning strike remains.

### Scoring

For each frame, with `bg` = background luma and `bg_mean` = background mean:

```c
frame_mean = mean(cur);
raw_res    = cur - bg;
norm_res   = raw_res - (frame_mean - bg_mean);
```

Metrics to log and use:

- `max_luma`
- `frame_mean`
- `bright_count` = pixels with luma >= 250
- `raw_count`  = pixels with `raw_res >= rel_delta`
- `norm_count` = pixels with `norm_res >= rel_delta`

Initial sensitivity table (0-255 luma scale; tune with `Log` on real frames):

| Sensitivity | `rel_delta` | `min_res_pixels` | `mean_delta` | `min_cluster` |
|---|---:|---:|---:|---:|
| Low | 80 | 150 | 20 | 0 |
| Medium | 60 | 60 | 12 | 0 |
| High | 40 | 20 | 8 | 0 |
| Faint | 10 | 20 | 4 | 8 |

`min_cluster` is the minimum number of residual pixels in one 16x16 block.
Faint is for low-contrast bolts; the cluster requirement is what keeps its
very low threshold from turning cloud texture and hot pixels into matches.

Suggested flag rule:

```c
cluster_ok = (min_cluster == 0) || (max_res_block >= min_cluster);
flag = cluster_ok &&
       ((raw_count  >= min_res_pixels)
     || (norm_count >= min_res_pixels)
     || ((frame_mean - bg_mean) >= mean_delta));
```

For a single frame or a sequence with no valid background:

```c
flag = (max_luma >= 250) && (bright_count >= 200);
```

These are starting points, not final values. Calibrate on the real 10-shot LE
sequence in `Log` mode before trusting the copy decision.

Optional improvement: require the residual pixels to form a small cluster
(e.g. count 2x2 blocks) to reject isolated noise and hot pixels. The median
already removes static hot pixels, so this can wait.

### Exposure changes

Night/LE timelapses normally use manual exposure, so no normalization is
needed. If auto exposure is used:

- the `norm_res` term cancels a global exposure shift;
- the `frame_mean - bg_mean` term still catches a broad flash;
- log both and prefer manual exposure.

## Output

Destination (`bolt.det.dest`):

```
0: B:/DCIM                 (default)
1: B:/DCIM/LIGHTNING
2: B:/ML/LIGHTNING
```

`B:/DCIM` normally exists because Canon creates it. The other destinations
are created if missing. `FIO_CreateDirectory()` is not recursive, so create
the parent first if necessary.

Do not verify a new directory with `is_dir()`: on this port
`FIO_FindFirstEx()` can report an error for an existing but empty directory.
Check the parent's directory entries instead, or trust a successful
`FIO_CreateDirectory()`.

File naming:

```
B:/DCIM/100CANON_IMG_1234.JPG
B:/DCIM/100CANON_IMG_1234.CR2
```

The same naming is used in the optional subfolders.

Include the source folder name to avoid collisions between `100CANON`,
`101CANON`, etc. If the resulting name is too long, fall back to the original
name.

Never build a destination name from `get_file_prefix()`.  On this port it can
return `.*s`, which contains an invalid FAT character and makes every flagged
frame target the same impossible path (observed as
`100CANON_.*s.JPG: copy failed`).  Derive the destination from the actual source
filename and validate the final component.

The 450D CFS rejects any path component longer than 20 characters (see
`PITFALLS.md` 7.5).  `100CANON_IMG_1234.JPG` is already 21, so the
folder-prefixed form must fall back to `IMG_1234.JPG`; collision suffixes like
`_1` also count toward the 20-character limit.  Validate the final name and log
`cannot build a valid destination name` instead of attempting an impossible
create.

Collision handling:

- if the destination exists, try `_1`, `_2`, ... before the extension;
- after ~99 attempts, skip and log an error.

### Report

`Action = Report` is a dry run: no output folder is created, no copy buffer is
allocated, and no source is moved or deleted.  Each accepted match is written
to `B:/DCIM/BOLT_DET.TXT` (one full path per line, then `matches: N`) and to
`B:/BOLT_DET.LOG` unconditionally (even when `Log` is OFF) as
`<path>: match (report only)`, followed by `report done found=N`.

### Copy

Implement a safe copy helper rather than relying on `FIO_CopyFile()`:

- open source read-only, create destination,
- copy in 256 KB chunks through a preallocated `fio_malloc` buffer,
- close both,
- on error, remove the incomplete destination and return failure.

`FIO_CopyFile()` allocates its own buffer and has a failure path that can leave
files open; a local helper is easier to control and can reuse one buffer for the
whole scan.

### Move

`Move` = copy first, then remove the source only after a successful copy.

Per frame:

- selected files are the JPEG, plus the `.CR2` if `Save RAW` is ON and it exists;
- a RAW-only frame has only the `.CR2` as its primary source;
- if all selected files copy successfully, remove all source files;
- if any copy fails, keep all source files and log the failure;
- a missing `.CR2` is not a copy failure when `Save RAW` is ON; log it and
  continue with the JPEG.

Never remove a source before its copy is complete.

### Logging

When `Log` is ON, append to:

```
B:/BOLT_DET.LOG
```

Suggested line:

```
[BOLTDET] 100CANON/IMG_1234.JPG max=255 mean=48 raw=120 norm=95 flag=1 copy=ok
```

Also log:

- scan range and frame count,
- each copy/move result,
- missing thumbnails,
- folder resets/suspicious deltas,
- card-full/write errors.

Do not touch the card while the ML menu is open. Use a local
`bolt_wait_menu_closed()` equivalent before FIO calls.

## Files

```
modules/bolt_det/
  Makefile
  README.rst
  NOTES.md
  bolt_det.h
  bolt_det.c
  bolt_det_menu.c
  bolt_det_scan.c
  bolt_det_detect.c
  bolt_det_output.c
  picojpeg.c
  picojpeg.h
```

Responsibilities:

- `bolt_det.c` — configs, shared state, lifecycle, poll task, worker entry.
- `bolt_det_menu.c` — Shoot menu, status updates, DCIM folder pickbox. Warnings only on Status.
- `bolt_det_scan.c` — DCIM scanning, folder pickbox cache, baselines, manual scan selection.
- `bolt_det_detect.c` — EXIF thumbnail parser, picojpeg wrapper, luma, median,
  scoring.
- `bolt_det_output.c` — safe copy/move, naming, folder creation, log.
- `picojpeg.c/h` — thumbnail decoder, with license/attribution header.

### Internal error codes

Negative return values are named in `bolt_det.h` and keep their original
numeric values, so existing `BOLT_DET.LOG` output stays comparable:

- `BOLT_DET_ERR_*` - decode, thumbnail, confirmation and scan-start errors.
- `BOLT_OUT_ERR_*` - copy/move and destination-name errors.
- `BOLT_SCAN_ERR_*` - DCIM listing and queue-building errors.

`BOLT_DET_ERR_PICO(status)` encodes a picojpeg status as `-10 - status`.
ROM decoder errors keep their existing `JPEG_ROM_DECODE_*` names from
`src/jpeg-rom-decode.h`. Picojpeg statuses and the module codes can share the
same numeric value (for example `-20`); check the message context in the log.

## 450D-specific constraints

- Module name is limited to 8 characters; `bolt_det` fits.
- Menu warnings on editable entries freeze the menu. Put them on Status only.
- Card I/O from a newly created task can block if the menu is open. Sleep briefly
  after task creation and wait for the menu to close before FIO calls.
- `get_dcim_dir()`, `get_file_prefix()`, and `file_number` are unreliable on
  this port; use the DCIM tree scanner.
- `FIO_SeekSkipFile()` is 32-bit on this port. Thumbnail reads are small and
  forward-only, so this is not a problem.
- Do not create cross-module dependencies. Copy the scanner helpers.

## Interaction with `timelapse_video`

Both modules may auto-scan after the same intervalometer stop.

- Both will read the DCIM tree and JPEG headers; this is duplicate card I/O but
  usually harmless.
- If `timelapse_video` has `Delete stills` enabled, it can remove JPEGs before
  `bolt_det` scans them. In that case `bolt_det` will find fewer/no frames.
- If `bolt_det` uses `Move`, it removes frames that `timelapse_video` may still
  expect in its sequence range.

Recommendation:

- use `bolt_det` standalone, or
- keep `timelapse_video` deletion OFF when both are enabled, or
- integrate detection into `timelapse_video` later if both features are needed
  on every run.

## Build integration

`Makefile`:

```make
MODULE_NAME=bolt_det
MODULE_OBJS=bolt_det.o bolt_det_menu.o bolt_det_scan.o \
            bolt_det_detect.o bolt_det_output.o picojpeg.o

include ../Makefile.modules
```

Add `bolt_det` to `modules/Makefile.modules.default` only if it should be part
of the full module build. The module can still be built directly from its
directory with `make`.

Verify with:

```sh
cd modules/bolt_det && make
cd modules && python3 checkdep.py bolt_det
```

Expected dependency result: `Will load on: 450D`.

## Test plan

1. Build and dependency check.
2. `Log` ON, `Scan now` on the existing 10-shot LE sequence with
   `Source = Thumbnail`.
   - verify thumbnails are found and decoded;
   - inspect metrics for known lightning frames and clear frames;
   - tune sensitivity thresholds.
3. Repeat with `Source = JPEG 1/8`.
   - confirm reduced dimensions are ~534x356 for L JPEGs;
   - compare `raw`/`norm` counts against the thumbnail run;
   - record per-frame decode time and free memory.
4. Repeat with `Confirm = ON`.
   - verify candidates are accepted/rejected sensibly;
   - check the `confirm max/res/bright/resblk/brightblk` log line;
   - test with zero, one and several candidates.
5. No-lightning control sequence: confirm no copies/false positives.
6. Moon or bright fixed object in frame: confirm the median suppresses it.
7. Auto scan with the intervalometer firing 10 LE shots.
   - confirm the baseline range excludes old frames;
   - confirm flagged copies appear in `B:/ML/LIGHTNING`.
8. RAW+JPEG:
   - both `.JPG` and `.CR2` copied when `Save RAW` is ON;
   - missing `.CR2` logs and continues;
   - Move keeps sources if a copy fails.
9. `Copy` versus `Move`; collision names `_1`, `_2`.
10. Destination folder creation failure: status/log error, no crash.
11. Open the ML menu during a scan: card I/O pauses, menu does not freeze.
12. Card full / write failure: no abort, source remains for Move, log entry.
13. Long sequence >32 frames: windowed median works.
14. Folder rollover (`100CANON` -> `101CANON`) and late arm.
15. RAW-only sequence: CR2 preview is found, detection works, flagged CR2s
    are copied, and missing previews are logged without bogus copies.
16. Mixed JPG/CR2 folder: JPG is preferred for detection, `Save RAW` controls
    the CR2 sidecar, and file numbers are not duplicated.
17. Interaction with `timelapse_video`:
    - deletion OFF: both complete;
    - deletion ON: confirm the documented race and missing frames.

## Calibration and future work

- Thresholds in this document are starting points. The real values must come
  from `Log` runs on the user's night/LE frames.
- `Source = JPEG 1/8` is the first fallback when the 160x120 thumbnail misses
  faint bolts; measure its per-frame time and retune the sensitivity table.
- `Confirm = ON` is a 1/4-scale verification step, not a full-sequence
  detector.  Keep `Strong skip` under review against control sequences.
- CR2 support uses the embedded JPEG preview.  Decoding the RAW sensor data
  would need a Bayer pipeline and is deliberately out of scope.
- A spatial cluster score could reduce false positives further.
- Integrating detection into `timelapse_video` would avoid duplicate scanning
  and the deletion race.
- For reliable lightning *capture*, a hardware lightning trigger or long
  exposures are still required; this module only classifies captured frames.
