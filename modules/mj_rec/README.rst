MJPEG video recorder
=========================

Records Motion JPEG AVI video.
In Live View mode press the shutter halfway to start recording.

Clips are written to `B:/DCIM/VIDEOS/MJ000001.AVI` (and so on).  The folder is
created on the first Start; if it cannot be created the module falls back to
`B:/DCIM`.

On the 450D there is no movie mode.  The module hooks the LiveView JPEG
display path (`0xFFAD586C`) and copies each completed JPEG into an AVI 1.0
file.  A BL reaches only +-32 MB, and the TCC relocate block moves between the
small heap and `shoot_malloc` (`0x17xxxxxx`) with the module set.  When the
callback is out of range the module installs a two-instruction trampoline in
the small heap and patches the ROM to that; if no reachable target exists it
does not patch and polls `MEM(0x8304)/MEM(0x8308)` from the first frame.  A
hook that is installed but delivers no frame within 2 s is removed and capture
continues by polling.  Capture uses two configurable FIO buffers (512 KB to
2 MB each, default 1 MB) and the AVI writer fills a proper `idx1` index.

Settings (Movie -> Start recording):

* FPS: 24 (default), 25, 30, 15, 20.  The hook is gated to this rate.
* JPEG quality: Canon (default), 87, 79, 72, 61, 50, 38, 26, 17.  While
  recording, `0xFFBFA110` (`ldrb r4,[ip,r2]`) is replaced by `mov r4,#q`.
  That forces the LiveView encoder qscale without touching the late-bound
  table pointer at `MEM(0x2E030)`; the still/DCF encoders have their own copy
  of this code.  The original instruction is restored on Stop.  Use only the
  values listed: an out-of-table value such as 60 made the encoder stop
  delivering frames.  Lower values give a softer preview and a smaller AVI.
  This is the encoder's only per-frame compression parameter; its other
  inputs are the Y/J/Y411 buffer addresses and the fixed path size
  (PITFALLS 17.14).
* Buffer: 512 KB, 1 MB (default), 1.5 MB or 2 MB for each of the two FIO
  buffers.  Applied on the next Start.  If the heap is tight at Start, 384 KB
  is forced automatically.
* File size cap: 1 GB, 2 GB (default), 3 GB or 4 GB (decimal).  This is the
  auto-split size.  The writer checks the final AVI size (data plus `idx1`)
  before each buffer write; when the next buffer would exceed the cap it closes
  the current AVI, creates the next `MJxxxxxx.AVI`, and writes the buffer
  there.  Recording continues without a Start/Stop.  The 4 GB option leaves a
  safe margin below the FAT32 4 GiB limit.  Use 1-2 GB for normal AVI 1.0
  files; 3-4 GB are test options because AVI 1.0 is only practical to about
  2 GB.
* Hook: On (ROM, default) patches `0xFFAD586C` for per-frame capture.  The
  module checks that a BL from the ROM can actually reach its callback: with
  a small module set the callback is in the small heap and a direct BL works;
  when the TCC relocate block lands in `shoot_malloc` (`0x17xxxxxx`) the
  module installs a two-instruction trampoline in the small heap and patches
  the ROM to that.  If no reachable target exists it does not patch and
  records by polling from the first frame.  Off forces polling
  (`MEM(0x8304)/MEM(0x8308)`); it is slower and may drop frames, but avoids
  the ROM patch and cache lock.
* Log: Off by default.  On writes `B:/ML/LOGS/MJREC.LOG`; keep it off for normal use.

File-size cap, auto-split and write errors:

* The idx1 entries are committed only after the corresponding buffer has been
  written successfully.  A dropped buffer therefore does not leave index
  entries pointing at data that is not on the card.
* A split is clean: the old AVI is closed with its `idx1` and header, the next
  file is created, and the buffer that crossed the cap is written to the new
  file.  The filename is shown on screen and logged.  The hook keeps filling
  the other capture buffer during the split; if both buffers fill before the
  close/create finishes, the affected frames are dropped, so a short gap at
  the split is possible.  Larger buffers reduce that risk.
* A short `FIO_WriteFile()` stops the recording instead of being ignored.  The
  pending buffers are discarded and the file is closed.  If the short write
  left a partial chunk, `idx1` is skipped; the AVI is then unfinalized but the
  written JPEG chunks remain on the card for PC recovery.
* A split or write failure sets a persistent status-bar message such as
  `MJ-rec: split failed` or `MJ-rec: card write failed`, and also shows an
  immediate on-screen notice.  A Start clears the previous MJ-rec status-bar
  error.  The status strip is hidden while LiveView is active, so the message
  becomes visible when returning to photo mode.

Heap guard:

* Start is refused only when `GetFreeMemForAllocateMemory()` is below 384 KB
  or `GetFreeMemForMalloc()` is negative.  The latter is already the free
  malloc size minus ML's 512 KB reserve.  The two 512 KB FIO buffers normally
  come from `shoot_malloc`, so the `AllocateMemory` number is not used as a
  hard gate before the allocation is attempted.
* Below 1.5 MB `AllocateMemory` or 256 KB above the malloc reserve, the two
  FIO buffers are forced to 384 KB (enough for one 320 KB LV JPEG plus EDMAC
  padding).
* While recording, the poll task stops and finalises the AVI when
  `AllocateMemory` falls below 512 KB or the malloc reserve is gone.  This
  leaves memory for the AVI close instead of letting Canon raise Err99.
* The initial AVI index is 4 KB and grows on demand, so a tight start does
  not need a 64 KB allocation.
* The module logs `heap ...: m=... M=... level=...` at Start, and the stop is
  recorded before the AVI is closed.

Crash-safe tracing:

* Enable **Debug -> DebugMsg Log** once.  While recording, the writer task
  writes the ML trace to `ML/LOGS/ml_trace_live.log` every 2 seconds, so the
  `[MJREC]` lines survive a crash.  The core snapshot task is gated by
  `job_state_ready_to_take_pic()` and may not run in LiveView; the writer task
  calls the same snapshot without those gates.
* The last snapshot is up to 2 seconds old.  A low-memory stop takes a final
  snapshot before closing the AVI.
* `Log=Off` is still recommended: the per-second `B:/MJREC.LOG` append was the
  main source of heap pressure.

The quality option patches the lookup instruction, never the table.  The
table pointer is published late by Canon's property handler (property
`0xC0F03070` -> message `0x80030003` -> `0xFFBFA994` -> `MEM(0x2E030)`) and
can be rebound or left dangling after Canon frees the old table, so writing
through it is unsafe; the build that did that was removed.

Verified on hardware (450D, 10 modules loaded): a 17-minute clip at q=17, then
`lvstack`, `lvfocus`, stills at L with no quality loss, and an HDR from four M
frames with `stacker`; no crash.  Canon/87/79/72/50/17 each recorded 20 s clips
with the expected file-size change, and every Stop restored the preview.

Modes:

* Simple: press the shutter halfway to start recording.

:Author: Ant123
:License: GPL
:Summary: Records Motion JPEG AVI video.
