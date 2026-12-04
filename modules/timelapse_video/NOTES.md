# timelapse_video — on-camera MJPEG AVI from intervalometer stills

Status: design notes only. No module code yet.

Directory name is `timelapse_video`, but the module name must be **8 characters or
less** (ML limit: `MODULE_NAME_LENGTH 8`). Use `tl_video` as `MODULE_NAME` and
`tl_video.mo` on the card.

## Goal

Build a video from the still JPEGs **on the camera**, without a PC. The 450D
has no H.264 encoder, so the output is a **Motion JPEG AVI**: the still JPEGs
are already valid MJPEG frames, so no re-encoding is needed. The camera only
copies JPEG data into an AVI container.

This is independent of `modules/mj_rec` (the LiveView MJPEG recorder). This
module does not patch ROM, does not touch `0xFFAD586C`, and does not allocate
the 2 × 8 MB LV buffers. It is a file-to-file converter.

## Why stills, not continuous sensor capture

The 450D cannot stream full-resolution frames from the sensor. The only
continuous source is Canon’s LiveView JPEG stream (848 × 560, already used by
`mj_rec`). Everything else is a one-shot mechanical-shutter exposure:

- a single bulb exposure produces exactly one frame;
- the mirror can stay up across frames only in LiveView;
- the 450D has no electronic/silent shutter.

So the only way to get higher-resolution movie frames is a **still-image
timelapse** assembled afterwards. That is what this module does. The stills are
shot by the existing ML intervalometer; the module only turns them into an AVI.

## Final menu and settings

Menu location: **Shoot → Intervalometer → Timelapse video**.

```
Shoot
  Intervalometer >
    ...
    Timelapse video >
      Auto build:   OFF / ON
      Source:       Intervalometer / Folder
      Folders >     (enabled only when Source = Folder)
        Folder:     <combobox of scanned DCIM folders>
        Rescan folders
        Build video
      FPS:          24 / 25 / 30 / 15 / 12 / 10 / 8 / 60 / 20
      Mode:         After sequence / Direct
      Frame size:   Native / L Fine / M Fine / S Fine
      Output dir:   Same as stills
                    B:/DCIM
                    B:/DCIM/TL_VIDEO
                    B:/ML/VIDEO
                    B:/DCIM/TIMELAPSES
      Split size:   4000 MB        (0 = no split; 4 GB card limit)
      Delete stills: OFF / After part / Every 100 MB / Immediately
      Log:          OFF / ON
      Status:       idle / waiting / 12/100 / done
      Cancel:       stop the current conversion
```

`Auto build` defaults **OFF**, so loading the module cannot trigger conversions
by itself.  Manual `Build video` still works with it OFF.

## Two modes

### Mode B: After sequence (post-pass) — first release

Wait until the intervalometer stops, then read the JPEG sequence and build the
AVI. Simpler, no interference with shooting, but the user waits at the end and
the camera must stay on until it finishes. This is the first implementation
target.

### Mode A: Direct AVI (stream while shooting) — second, experimental

Create the AVI when the intervalometer starts and append each new JPEG as it
appears on the card. No post-processing pass. The AVI is finalized when the
intervalometer stops.

Intervals below 5 s are not a priority, but both modes keep them selectable for
experiments. If the interval is too short, or the writer queue overflows,
Direct mode finalizes what has been written and leaves the remaining JPEGs for
Mode B.

## Frame size

The module does not resample or re-encode JPEGs. The AVI dimensions are
whatever Canon writes for the stills. The menu has **Frame size**
(Native / L Fine / M Fine / S Fine).  The module saves the three original
quality values, applies the chosen size only after the intervalometer is
enabled (opening the menu or half-shutter is the start intent), and restores
the originals when the sequence stops.  `CBR_PRE_SHOOT` is only a last-resort
apply.  That helper writes all three quality properties (`0x8000002f/30/31`)
and changes only the JPEG size bits, so RAW/RAW+JPEG flags are preserved.  A
single `0x8000002f` write only changes the property readback, not the capture.
**Native** leaves Canon's setting alone.

## Existing folder source

**Source** defaults to **Intervalometer**.  Set it to **Folder** to convert
stills that are already on the card instead.  The `Folders` submenu is enabled
only while Source = Folder; it is grayed and cannot be opened otherwise.

1. **Rescan folders** — close the menu; the module lists `B:/DCIM` folders
   that contain JPEGs.
2. **Folder** — choose the source folder from the combobox.
3. **Build video** — close the menu; the module builds an AVI from every JPEG
   in that folder.

There is no intervalometer arming and no JPEG-size change in Folder mode.
Frame size/fps/split/delete/output settings still apply.  Folder conversion
does **not** require `Auto build` to be ON.

## File-number gaps

`tl_video` no longer assumes that Canon's file numbers are contiguous.  It
enumerates the actual JPEG numbers in the folder.  A card with a gap such as
`IMG_9089` -> `IMG_9285` used to make the direct worker queue 196 nonexistent
files, wait for them and get cancelled with zero frames.  Direct, after-stop
and folder conversion now walk only real files.

The folder mode also avoids the old `max_fn - count + 1` range calculation in
the after pass.


The 450D has **no S2/S3**. Its JPEG choices are:

| Menu label | Canon quality | Pixels |
|---|---|---|
| L Fine | `PICQ_LARGE_FINE` | 4272 × 2848 |
| L Normal | `PICQ_LARGE_COARSE` | 4272 × 2848 |
| M Fine | `PICQ_MED_FINE` | 3088 × 2056 |
| M Normal | `PICQ_MED_COARSE` | 3088 × 2056 |
| S Fine | `PICQ_SMALL_FINE` | 2256 × 1504 |
| S Normal | `PICQ_SMALL_COARSE` | 2256 × 1504 |

- **S Fine (2256 × 1504)** is a good balance for HD playback and card space.
- The module reads the first JPEG's SOF dimensions and writes them into the AVI
  header, so the AVI always matches the real source.
- If the JPEG size changes during a sequence, the AVI keeps the first size and
  the Status row warns that the AVI may be inconsistent.
- The AVI resolution equals the JPEG resolution. For 720p output the player
  scales S/M/L frames down; the file is not a native 1280 × 720 stream.

## Output directory and file names

Integer choice config (ML’s config system has no string type):

- `0` Same as stills — `get_dcim_dir()` (e.g. `B:/DCIM/100CANON`)
- `1` `B:/DCIM`
- `2` `B:/DCIM/TL_VIDEO`
- `3` `B:/ML/VIDEO`
- `4` `B:/DCIM/TIMELAPSES` (root fallback `B:/TIMELAPSES` only if `DCIM`
  is absent)

Use the shooting card’s drive letter (`get_shooting_card()->drive_letter`) when
building paths rather than hardcoding `B:`; the labels above are for the 450D.

Create the chosen folder by writing and removing a short probe file
(`FIO_CreateFile("<dir>/TLPROBE.TMP")`).  This creates missing parents and
proves the directory is writable; `FIO_CreateDirectory()` and `is_dir()` are
unreliable for empty directories on this port.  If `B:/DCIM` exists but
`B:/DCIM/TIMELAPSES` cannot be created, fall back to the stills folder without
creating a second `B:/TIMELAPSES`.

Output names:

```
TL_0001.AVI
TL_0001_2.AVI   (split part 2)
```

`0001` is the first still number of the sequence. The stills are kept by
default.

## Why a module, not firmware core

- Can be enabled/disabled/removed without rebuilding the firmware.
- No ROM patch or cache lock; safe to load/unload.
- Only allocates a small copy buffer when the user generates a video.
- The firmware core already calls `interval_create_script()` at stop; the module
  can watch `is_intervalometer_running()` from its own poll task instead of
  changing `shoot.c`.

## Mode A: Direct AVI details

### Hook

`CBR_INTERVALOMETER` is called **once per intervalometer iteration**, not once
per picture. It misses `pics_to_take_at_once > 1` and “crazy” mode
(`dt == 0`, many shots in one `take_fast_pictures()` call).

`CBR_SHOOT_TASK` would be ideal, but on this 450D port it did not fire for the
`mj_rec` module. Use a **dedicated module poll task** instead: create it at
module init (after a short delay), priority `0x1a`, stack `0x4000`, and poll
`get_shooting_card()->file_number` / `is_intervalometer_running()` every
50–100 ms. Do not call FIO from the shoot task or a CBR.

### State machine

```
IDLE
  -> ARMED       on rising edge of is_intervalometer_running()
  -> STREAMING   every new file number is queued
  -> FINALIZING  on falling edge, drain the queue and close the AVI
  -> IDLE
```

- On arming: record `last_fn = get_shooting_card()->file_number`.
- Every poll tick: `fn = get_shooting_card()->file_number`.
  If `fn != last_fn`, enqueue `last_fn + 1 ... fn` (using `MOD(..., 10000)`)
  and set `last_fn = fn`.
- This catches normal shots, multi-shot intervals, and crazy mode.
- If `interval_time == 0` or `< 2 s`, or the queue overflows, stop direct
  streaming and fall back to Mode B for the remaining files.

### Writer task

A separate low-priority task (`task_create`, priority lower than the shoot
task, stack 0x2000) drains a ring buffer of file numbers (e.g. 64 entries).

For each file number:

1. Build the path from `get_dcim_dir()` and `get_file_prefix()`.
2. Wait until the JPEG is complete:
   - `FIO_GetFileSize(path, &size)` succeeds and `size > 0`;
   - size is stable across two polls (~100–200 ms);
   - `job_state_ready_to_take_pic()` / `lens_info.job_state` looks idle.
3. `FIO_OpenFile(path, O_RDONLY)`; retry on failure for a few seconds.
4. Append to the AVI:
   - write the `00dc` chunk header with the JPEG size;
   - copy the JPEG in 1 MB chunks through a `fio_malloc` buffer;
   - close the JPEG.
5. Update `frames`, `max_frame_size`, and the in-RAM index entry
   (`offset`, `size`).
6. Show progress: `TL video: 42/100`.

If a file never appears or is unreadable, skip it and log. Do not insert a
bogus frame into the AVI.

### Finalize

On the falling edge of `is_intervalometer_running()`:

1. Stop accepting new files.
2. Drain the queue (wait for the writer task).
3. Populate and write the `idx1` index after the last frame.
4. Update the AVI header (total frames, file size, data size, max chunk size).
5. Seek to 0, write the 4 KB header, close.
6. Show `TL video: N frames saved` on screen or in the menu status.

`mj_rec`’s `mjpegCloseFile()` has the index/header/seek/close sequence, but its
`idx1` is never filled (`pindex_real_size` stays 0). Reuse the sequence and
actually populate the index entries. Avoid `NotifyBox` from the poll/writer
task; it can freeze the GUI on this port.

### Crash/power loss

If the camera dies before finalize, the AVI has a placeholder header and no
index, but the JPEGs are still on the card. A later “repair last AVI” or
Mode B pass can rebuild it.

Optional improvement: rewrite the 4 KB header every N frames (e.g. every 10)
so a power loss leaves a partially playable AVI. This costs a small seek/write
per update.

### Card I/O and timing

Total I/O per shot is the same as Mode B:

- Canon writes the JPEG,
- the module reads it back,
- the module writes the AVI.

The difference is that this happens **during** the interval instead of after
the sequence. At normal intervals (≥ 2 s) the card is idle most of the time,
so this is cheap. At 1 s intervals or crazy mode it can lag and delay the next
shot.

Mitigations:

- low-priority writer task,
- file-number queue,
- fallback to Mode B when the queue is full or the interval is short,
- warn the user in the menu if `interval_time < 2 s`.

### Avoiding the read-back (future optimization)

The remaining inefficiency is reading the JPEG back from the card. The ideal
would be to hook the still-image JPEG buffer or Canon’s file-write path and tee
the bytes into the AVI without a read-back. That cuts card traffic by one
third and removes the wait-for-file logic, but requires reverse-engineering the
450D still-JPEG path and is much riskier. Not for the first version.

### File-size limit: 4 GB card, 2 GB seek

FAT32 allows a 4 GiB − 1 byte file, and the card accepts files up to that
limit.  Two lower limits still matter:

- **450D FIO**: `FIO_SeekFile()` takes an `int32_t position` on this port, and
  `FIO_SeekSkipFile()` casts its `int64_t` argument down to `int32_t`. Any seek
  beyond 2 GiB − 1 cannot be represented.
- **AVI 1.0**: the writer produces a single `movi` list and a normal `idx1`,
  without OpenDML (`AVIX`/`indx`).  The 32-bit RIFF/`movi` sizes are valid up
  to 4 GiB − 1.
- **FAT16** (possible on old ≤ 2 GB SD cards) caps a file at 2 GiB.
- On-camera playback (`mjplay`) rejects files above `0x7FFFFFFF` and its seeks
  are 32-bit too, so parts above 2 GB are for the PC.

The writer therefore never seeks past 2 GiB: `idx1` is written at the current
position, the final header patch only seeks to 0, and the periodic header
rewrite (Direct mode) stops above 2 GiB.  The split check includes the index
bytes, so a 4000 MB limit stays below the 4 GiB card limit.  Parts can
therefore exceed 2 GB; only playback/seeking inside an individual part is
limited to 2 GB.

### Split size

Config integer in MB, default **4000**, range 0–4000:

- **> 0**: split. Before appending a frame, if
  `current_size + frame + index > split_mb * 1MB`, finalize the current AVI and
  open `TL_xxxx_2.AVI`, `_3`, etc.
- **<= 0**: no split. When the AVI reaches the 4 GB limit, finalize and stop,
  and warn the user.
- Menu warnings:
  - `<= 0`: “No split — output stops at ~4 GB.”
  - `> 4000`: “Capped at 4000 MB (card limit).”

Splitting is much simpler and safer than implementing OpenDML AVI 2.0 for this
camera.  Use 1–2 GB parts if the video must also play on the camera.

## Mode B: After sequence details

At intervalometer stop (`interval_create_script()` or a module falling-edge
handler):

1. Use the baseline file number recorded at arm and the current `file_number`
   at stop. The sequence is `baseline + 1 … last` (`MOD(..., 10000)`). Do not
   use `get_interval_count()`; the core resets it at stop.
2. Resolve the input directory (`get_dcim_dir()`), prefix
   (`get_file_prefix()`) and `.JPG` extension.
3. Create the AVI with a placeholder header in the chosen output directory.
4. For each JPEG:
   - wait until the file exists and its size is stable across two polls;
   - read and append as a `00dc` chunk;
   - update the index;
   - honor the split size before appending.
5. Finalize the header/index.
6. Show progress and allow the camera to stay idle.

Mode B can also be used to repair a Direct AVI that was not finalized, or to
process a sequence after a queue-overflow fallback.

## AVI writer (shared by both modes)

Reuse the RIFF/AVI writer from `modules/mj_rec/mj_rec.c`:

- `RIFFFILE`, `mjpegCreateFile`, `mjpegSetup`, `mjpegSetMaxChunkSize`,
  `mjpegSetInfo`, `mjpegCloseFile`
- the `00dc` chunk layout and `idx1` index format

Required fixes for stills:

1. **Index size**
   `mj_rec` allocates `index_size = 0x100` (16 frames). Allocate
   `frames * 16` bytes (e.g. 1000 frames = 16 KB) and write the full index.
   For Direct mode, grow the index in chunks or reserve a maximum (e.g. 5000
   entries = 80 KB).
2. **Frame dimensions**
   `mj_rec` hardcodes 848 × 560. Parse the first JPEG’s SOF0/SOF1/SOF2 marker:
   - marker at `FFC0`/`FFC1`/`FFC2`
   - after the 2-byte segment length: precision, then 2-byte height,
     then 2-byte width
   - `height = (buf[i+5] << 8) | buf[i+6]`
   - `width  = (buf[i+7] << 8) | buf[i+8]`
   Use those values for `dwWidth`, `dwHeight`, and `biSizeImage`.
   Warn if a later frame has different dimensions.
3. **Input source**
   Replace the LV-buffer/EDMAC path with file reads:
   - `FIO_OpenFile(path, O_RDONLY)`
   - `FIO_GetFileSize`
   - write the `00dc` header
   - copy the JPEG in 1 MB chunks
   - `FIO_CloseFile`
4. **Frame rate**
   `dwMicroSecPerFrame = 1000000 / fps`,
   `dwScale = 1000`, `dwRate = 1000 * fps`.

## Memory and performance

- One 1 MB `fio_malloc` copy buffer.
- Index in RAM: `frames * 16` bytes (16 KB per 1000 frames).
- No 8 MB/16 MB buffers, no ROM patch, no cache lock.
- Card I/O dominates: a 400 MB sequence at ~10–20 MB/s is ~20–40 s for Mode B.
- In Direct mode the same bytes are spread across the shooting interval.

## File naming and inputs

- Input: `get_dcim_dir()` + `get_file_prefix()` + `MOD(f0 + i, 10000)` + `.JPG`.
- Output: chosen output directory (see above) + `TL_%04d.AVI`, with `_2`,
  `_3` suffixes when split.
- The intervalometer’s PC-side `INTERVAL.sh`/`.bat` is independent; the module
  can write the AVI before the user removes the card.
- If the user has RAW+JPG, only the `.JPG` files are used. A RAW-only sequence
  cannot be converted; warn and skip.
- Keep the stills by default. An optional “delete JPEGs after appending” mode
  can save space, but only after the AVI write has succeeded.
- The file-range logic uses file numbers, not `get_interval_count()`: the core
  resets the count at stop. At arm, record the current `file_number` as the
  baseline; the sequence is `baseline + 1 … last` (`MOD(..., 10000)`).

## Full-res vs smaller images

450D JPEG sizes and approximate frame counts at the 2 GB playback limit:

| Size | Pixels | Approx. JPEG | Frames per 2 GB |
|---|---|---|---|
| L | 4272 × 2848 | 3–5 MB | ~400–600 |
| M | 3088 × 2056 | 1.5–2.5 MB | ~800–1200 |
| S | 2256 × 1504 | 0.8–1.5 MB | ~1300–2400 |

- Recommended **S Fine**: the best balance for HD playback and on-camera AVI
  size.
- M Fine is a good middle ground if more detail is needed.
- L works but reaches the split quickly.
- There is no S2/S3 on this body, and no resampling: the AVI frame size is the
  Canon JPEG size.

## Reuse vs copy

Do **not** link against `mj_rec.mo` for the AVI functions. Cross-module symbol
dependencies are fragile and the user may not have `mj_rec` loaded. Copy the
small RIFF/AVI writer into `timelapse_video.c` (or a shared header in this
module directory) and adapt it.

The `mj_rec` module is currently experimental and has its own LV-patch issues;
this module must not depend on it.

## Implementation order

1. Module skeleton: `tl_video` name, configs, Movie menu, poll task.
2. Port the AVI writer and fix `idx1` plus JPEG SOF dimension parsing.
3. Mode B (After sequence), including progress and split.
4. Frame-size control (`PROP_PIC_QUALITY`) and verification.
5. Output-directory creation and fallback.
6. Mode A (Direct) with queue and fallback.
7. Test with `ffprobe`/VLC, then hardware.

## Test plan

1. **Mode B**: 5 shots, interval 5 s, S Fine, 24 fps, default output dir.
2. Verify `TL_xxxx.AVI` with `ffprobe` / VLC.
3. Check:
   - correct width/height (matches the JPEG SOF, not a hardcoded 848 × 560)
   - correct frame count
   - index present, seeking works
   - playback speed matches the chosen fps
4. **Frame size (Canon menu)**: set L Fine, M Fine and S Fine in Canon's menu;
   take one shot each; verify the AVI dimensions match the real JPEG. Confirm
   the module menu has **no** Frame size row.
5. **Output dir**: test all five choices; confirm folders are created and the
   fallback works when creation fails.
6. **Split**: set 10–20 MB for a quick multi-file test; confirm `_2`, `_3`
   files are valid. Set 0 and confirm the no-split warning and stop at ~4 GB.
7. **Mode A**: 10 shots, interval 5 s, S Fine. Confirm the AVI is complete at
   stop and the stills are intact.
8. **Mode A, short interval**: 10 shots, interval 1 s. Check for queue
   overflow, delayed shots, and fallback behavior.
9. **Mode A, crazy mode**: `dt == 0`. Confirm it falls back to Mode B or
   refuses direct streaming.
10. **Power loss**: interrupt during Mode A; confirm the JPEGs are intact and
    a repair/post-pass can rebuild the AVI.
11. **File-size limit**: simulated size check for both split and no-split;
    confirm finalize/stop behavior.
12. **RAW-only**: confirm a clear warning and no corrupt AVI.
13. Remove the module and reboot; no ROM patch should remain (this module has
    none), and the original Canon image quality should be restored.

## Open questions

- Fallback behavior on queue overflow: finalize and leave the rest for Mode B,
  or abort direct entirely?
- Include HDR/bracketed sequences? (Skip by default; `is_hdr_bracketing_enabled()`
  is exported if we want to warn.)
- Cancel key/behavior for Mode B.
- Header update interval in Direct mode (every N frames) or only at finalize?
- Should the module restore the Canon quality on every stop, or only when
  disabled/unloaded? (Current plan: only on disable/unload.)

## Dismissed: on-camera JPEG downscaling (720p / 1080p)

Status: **not implemented; idea dismissed on 2026-11-04.** Keep this section as
a record of why, so it is not re-investigated from scratch.

### Proposal

Add an output-size option that resizes every still JPEG to 720p or 1080p before
appending it to the AVI, to make each frame smaller and fit a longer video on the
card.

### Why `mlv_rec` is not a solution

`modules/mlv_rec` records **RAW video**, not JPEG. Its "Resolution" menu changes
the size of the sensor rectangle copied by EDMAC:

```c
resolution_presets_x[] = { 640, 960, 1280, 1600, 1920, ... 3520 };
frame_size = res_x * res_y * 14/8;
```

It does not rescale JPEG stills. Its own `raw2avi.sh` converts on a PC:

```sh
ufraw-batch --out-type=jpg *.dng
ffmpeg -i %6d.jpg -vcodec mjpeg -qscale 1 video.avi
```

The 450D port also has no movie mode (`CONFIG_MOVIE` is undefined), no display
filters (`CONFIG_DISPLAY_FILTERS` is undefined), and no usable JPEG
encoder/decoder stub. So `mlv_rec` is not a base for this feature.

### What real resizing would require

Changing a JPEG's dimensions requires transcoding every frame:

```
decode JPEG -> resample/downscale -> encode JPEG -> append to AVI
```

The current module deliberately **byte-copies** each JPEG into the AVI. That is
why it is fast, lossless, and only needs a 1 MB copy buffer. Resizing would add
a software codec, several MB of working buffers, and seconds of CPU per frame.

### Feasibility on the 450D

| Target | Source | Assessment |
|---|---|---|
| 720p | S Fine `2256x1504` | Realistic |
| 1080p | S Fine / M Fine | Possible, slower |
| 1080p | L Fine `4272x2848` | Needs half-scale decode or tiling |
| Direct mode | any | Not practical; transcoding cannot keep up |
| After sequence | any | Feasible, but seconds per frame |

Main risks:

- **Memory:** roughly 8-16 MB of working buffers; must be tested for
  fragmentation and allocation failure on this port.
- **Speed:** software JPEG decode + encode can take seconds per frame. A long
  sequence could take tens of minutes to hours.
- **Quality:** re-encoding loses quality; encoder quality must be tuned or the
  output may not shrink as much as expected.
- **No hardware encoder:** the 450D JPEG engine is not exposed through a usable
  ML stub, so this is software-only.

The module can set the capture JPEG size with its **Frame size** row, but it
does not resize existing JPEGs.  If the source stays at L, an on-camera
downscaler would be more expensive.

### Considered menu

```
Shoot -> Intervalometer -> Timelapse video
  Output size:  Native        (default)
                1280x720
                1920x1080
  Aspect:       Crop 16:9
                Pad 16:9
```

Behavior considered:

- Only downscale; never upscale.
- Use half-scale decode for L sources to limit memory.
- Append the resized JPEG from memory instead of copying the source file.
- AVI header dimensions come from the resized frames.
- Resize only in **After sequence** mode; Direct falls back to Native.
- Deletion modes stay unchanged, but byte accounting uses the resized frame
  size, and a source JPEG is deleted only after its resized frame was appended
  successfully.

### Decision

Do not implement it now. The recommended Canon image size is **S Fine**
(`2256x1504`), which is a reasonable balance for HD playback and card space.
Users who need smaller files can select S/M in Canon's menu or convert offline.
Adding an on-camera transcoder would make the module much slower,
more memory-sensitive, and less reliable, without being able to produce native
720p/1080p quickly on
this camera.

If this is revisited later:

1. Benchmark a single S Fine frame at 720p first; do not start with 1080p.
2. Confirm the 450D can allocate the required buffers reliably.
3. Use a small public-domain JPEG decoder/encoder, not `mlv_rec`.
4. Keep Native as the default and restrict resizing to After sequence.
