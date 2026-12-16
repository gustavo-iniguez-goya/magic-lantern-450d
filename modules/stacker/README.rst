Stacker
=======

On-camera multi-frame stacker/blender for the Canon EOS 450D.

The module has two workflows.  ``Stack last N`` is a post-sequence tool: it
scans the most recent JPEGs in ``B:/DCIM``, decodes them with picojpeg (or
the ROM decoder in a native build) and blends them into a single 24-bit BMP
or JPEG.  ``Live stack`` accumulates new JPEGs one at a time while an
intervalometer sequence is running, so long star-trail or Max/Min sequences
are not limited by the Stack last N frame cap.  Original JPEGs are never modified or
deleted in either mode.

The menu is under ``Shoot -> Stacker``:

* ``Status`` - ready / queued / auto / working / saving / saved / error.
  Progress and the last result are shown here.  Warnings appear on this row.
  After blending, if the ML menu is open, it shows
  ``finished; close menu to save``.
* ``Live stack`` - submenu for live accumulation while shooting:
  * ``Live stack`` - starts a session (``Start``), resumes an unfinished
    checkpoint (``Resume``), or ends the active session (``Stop & save``).
    Close the menu after selecting Start.  Only JPEGs captured after Start
    are included.  Supported blends: Max, Min, Average, Sum, Screen and
    Trails; ``Source`` must be ``Full JPEG``.  The worker is low priority and
    pauses while the ML menu is open.
    How it works: Press Start -> enable the intervalometer -> wait until it
    finishes -> wait for Stacker to finish stacking the final image.
  * ``Live status`` - live state, checkpoint frame count, stacked/skipped
    counts and warnings.  ``Live Sum``/``Screen`` use the same 8-bit blends
    as offline stacking and still saturate on very long runs; use ``Trails``
    for star trails.
  * ``Finalize checkpoint`` - loads the newest valid checkpoint and writes
    the normal ``STKnnnn`` output without waiting for more shots.
  * ``Live auto save`` - finish and save when the intervalometer stops.
  * ``Checkpoint every`` - save a resumable raw accumulator every N frames
    (0 disables checkpoints and snapshots; default 10).
  * ``Viewable snapshot`` - when ON, also write a viewable BMP/JPEG copy
    after each completed checkpoint.
* ``Stack last N`` - blend the last ``Frames`` JPEGs.  **Take the shots
  first**; this processes existing files, it does not trigger or wait for new
  shots.  Close the ML menu to let the worker start.  Refused while the
  intervalometer is running.
* ``Frames`` - number of recent JPEGs to blend (2..1000, default 20).  Median
  is capped at 32 frames (the hardware path may use fewer when memory is
  short), Zones always uses exactly 3 frames, and HDR Fuse is capped at 16
  frames.
* ``Source`` - ``Thumbnail`` (fast, 160x120/256x192) or ``Full JPEG``.
  Full JPEG streams the real image.  Max, Min, Average, Sum, Screen, Trails
  and Zones use an ~18 MB YUV12 accumulator; Sharpest needs one decoded
  frame; the picojpeg Focus/HDR Fuse paths need roughly 50/48 MB.  The
  hardware paths use the ROM decoder and stay much smaller.  Picojpeg is
  slow on the DIGIC III.
* ``Hardware JPEG`` - use the 450D ROM decoder for ``Full JPEG`` with any
  blend: ``Max``, ``Average``, ``Median``, ``Focus``, ``Zones`` or ``HDR
  Fuse``.  A native build (``ML_JPEG_DECODER=rom``) defaults this ON and
  ``Source`` to ``Full JPEG``; the picojpeg build shows ``Not built``.
  Auto scale with a 4 MB cap gives 1068x712 for L, 1544x1028 for M and
  1128x752 for S.  The stack is therefore lower resolution than the
  picojpeg full-res path, but much faster and with much lower memory use.
  Do not switch from hardware JPEG to a picojpeg mode in the same boot;
  reboot to change decoder.  Config: `stacker.hw_jpeg`, `stacker.hw_scale`
  (0 = auto) and `stacker.hw_max_kb` (default 4096); raise the cap to 8192
  for L scale 2 after scale 4 is stable.
* ``HW quality`` - ``Fast (L 1068x712)``, ``Good (L 2136x1424)``,
  ``Better (S 2256x1504)`` or ``Custom``.  Fast uses scale 4/4 MB, Good
  scale 2/8 MB, Better full S scale 1/16 MB and will abort on L/M because
  the output is too large.  Custom uses `stacker.hw_scale` and
  `stacker.hw_max_kb`.  Enabled only with ``Hardware JPEG = ON``.
* ``Blend`` - ``Max``, ``Average``, ``Median``, ``Focus``, ``Zones``,
  ``HDR Fuse``, ``Min``, ``Sum``, ``Screen``, ``Trails``, ``Sharpest`` or
  ``Robust``.
* ``Focus crop`` - ``Auto`` (default), ``100%``, ``75%`` or ``50%``.  Applies
  a centered crop to full-resolution ``Focus`` stacks.  ``Auto`` starts at
  100% and retries 75%/50% when a full-frame L image does not fit in RAM.
  M and smaller images normally stay at 100%.  With ``Hardware JPEG = ON``,
  the crop is applied to the hardware-sized image instead.
* ``Focus margin`` - 0..16, default 2.  Hysteresis for the Focus blend:
  a frame must beat the current local score by this margin before it
  replaces a pixel.  Higher values reduce speckles around edges; 0 switches
  more often and keeps a little more fine detail.
* ``Trail decay`` - 0..100%, default 85.  Used only by ``Blend = Trails``:
  older light is multiplied by this percentage before the new frame is
  merged.  100% keeps full trails; lower values fade the tails.
* ``Auto stack`` - when ON, wait for the intervalometer to stop and process
  the last ``Frames`` automatically.  Arm it before starting the sequence.
* ``Log`` - append progress to ``B:/STACKER.LOG``.

Manual workflow:

1. Take the shots with the intervalometer or by hand.
2. Open ``Shoot -> Stacker`` and set ``Frames``, ``Source`` and ``Blend``
   (and ``Focus crop`` when using ``Blend = Focus``).
3. Select ``Stack last N`` and close the menu.
4. Stacker shows a transparent status line at the bottom of the photo-mode
   screen (``Stacker: working 5/20``, ``Stacker: saving...``, and so on).
5. The blue LED blinks while work is in progress.  Two short blinks mean the
   BMP was saved; four short blinks mean an error.

The photo-mode status line is only drawn on the normal shooting screen.  It
is not shown in LiveView or over Canon/ML menus.

Automatic workflow:

1. Set ``Auto stack = ON``.
2. Start the intervalometer as usual.
3. When it stops, Stacker waits briefly for Canon's write queue and then
   stacks the last ``Frames`` JPEGs.

Live workflow (long sequences):

1. Set ``Source = Full JPEG``, ``Blend = Trails``, ``Trail decay = 100%``
   (or Max/Min/Average/Sum/Screen) and the usual hardware/output settings.
   In ``Shoot -> Stacker ->Live stack``, set ``Checkpoint every`` (default 10 frames)
   and optionally enable ``Viewable snapshot``.
2. Open the ``Live stack`` submenu and select ``Live stack -> Start``, then
   close the ML menu.  The worker records the newest existing JPEG as a
   baseline and waits.
3. Start the intervalometer.  Each new JPEG is detected after the shot
   callback (with a fallback directory poll for manual shots), waited on
   until its size is stable, decoded and merged into the single in-RAM
   accumulator.  JPEGs already on the card before Start are not included.
4. When the intervalometer stops with ``Live auto save = ON``, the worker
   drains the last file, waits for Canon to finish writing, and writes
   ``STKnnnn.BMP``/``JPG``.  With auto save OFF, select ``Live stack`` again
   to Stop & save, or stop the intervalometer first if it is still running.

Checkpoints and battery loss
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

During a live session the accumulator is periodically written as raw
YUV12 to alternating files ``B:/STKLIVE0.DAT`` and ``B:/STKLIVE1.DAT``.
Each slot has a header (blend, size, frame count, skipped count, JPEG mode,
hardware scale/cap, trail decay, last processed folder/file number) and a
payload checksum.  The older slot stays valid while the other is rewritten,
so a battery cutoff during a checkpoint leaves the previous checkpoint
usable.  After swapping the battery, power on and open ``Shoot -> Stacker ->
Live stack``: ``Live status`` shows the saved checkpoint, ``Live stack``
becomes ``Resume`` (continue adding new frames) and ``Finalize checkpoint``
writes the result immediately.  Resuming requires the same blend and
hardware JPEG settings (and the same Trail decay for Trails).

With ``Viewable snapshot = ON``, each completed checkpoint also writes
``B:/DCIM/STKLIVE0.BMP/JPG`` or ``STKLIVE1`` (alternating slots, format
following ``Output``: JPEG when ``Output`` is JPEG or BMP+JPEG, otherwise
BMP).  These snapshots can be opened directly on a PC even if the camera
cannot be powered on again.  The newest snapshot corresponds to the
newest checkpoint slot.

A successful final save removes the checkpoints and snapshot slots.  Final
output is written directly under its final ``STK``/``HDR`` name because this
port's ``FIO_RenameFile`` is a copy+delete fallback rather than an atomic
rename.  For JPEG output, the file is checked for SOI/EOI markers before the
save is accepted; if the save fails or is interrupted, the raw accumulator
checkpoint remains available for Finalize.

Live stacking does not create a file per shot and never rewrites the result
JPEG; the final encoder runs once.  Decoding still has to keep up with the
shooting interval: the worker processes one frame at a time, skips
unreadable/incomplete files, and reports the skipped count.  If decoding is
slower than the interval, use the hardware JPEG path or a longer interval.
Without a completed checkpoint, a power loss discards the accumulator since
the last checkpoint; the original JPEGs remain on the card.

Blend modes:

* **Max** keeps the brightest sample at each pixel.  Use it for meteors,
  lightning and other bright transients.  Full-resolution support.
  Example: take 3 stills of the Moon each in a different position (left, center, right). Final image will contain the 3 stills in their position.
* **Average** reduces noise and creates motion ghosts.  Useful for noise
  reduction or deliberately combining people in different poses.  Full-
  resolution support uses one ~18 MB YUV12 accumulator; the 8-bit running
  average trades some precision for memory.
* **Min** keeps the darkest sample at each pixel.  It removes bright
  transients (headlights, torches, hot pixels) from a fixed scene, and is
  the natural counterpart of Max.  Full-resolution support, ~18 MB.
* **Max**, **Min** and **Average** accumulate Y, U and V separately.  Max
  and Min apply the extreme per YUV component; for unusual mixed-colour
  highlights the chroma may differ slightly from an RGB per-channel result.
  Max works well to create stars trails or to create a collage of the moon at different posisitions.
* **Sum** adds the luma of every frame with saturation, while chroma stays a
  running mean.  This is the classic additive stack for lightning and fireworks.
  It clips quickly in bright areas, so underexpose
  or use fewer frames.  Full-resolution support, ~18 MB.
* **Screen** lightens softly instead of clipping: ``y = a + b - a*b/255`` per
  luma sample, with the same chroma handling as Sum. Full-resolution support, ~18 MB.
* **Trails** keeps a decaying maximum: each new frame is merged after the
  previous result has been multiplied by ``Trail decay``.  This gives star
  trails with fading tails; a static background and a tripod are required.
  Full-resolution support, ~18 MB.
  For stars trails, start with Trail decay: 100%.
* **Sharpest** captures a burst and keeps the single sharpest frame instead
  of blending.  Each frame is scored by gradient energy on the same 1/8-scale
  luma used for alignment, then only the winner is decoded at full
  resolution.  Memory is one output frame, so it also works with L images.
  Use it for handheld night shots or any "best of N" selection.
* **Median** removes transient objects such as people, cars or satellites
  from a fixed background.  It needs all samples in memory.  The picojpeg
  path uses thumbnails and is capped at 32 frames.  With ``Hardware JPEG =
  ON``, median uses the ROM decoder at the selected ``HW quality`` and keeps
  as many full frames as memory allows; the actual count is reported in the
  Status row and the log.
* **Robust** is a trimmed mean: the lowest and highest sample at each
  position are dropped and the rest averaged.  It removes satellites, rain
  and people while keeping more faint detail than Median.  Unlike Median it
  streams: one sum/min/max state is updated per frame, so memory does not
  grow with the frame count.  Without the ROM decoder Full JPEG falls back
  to thumbnails; with ``Hardware JPEG = ON`` the hardware path streams at
  the selected ``HW quality`` and needs roughly 9 bytes/pixel of state
  (about 6.8 MB at Fast L, 27 MB at Good L).
* **Focus** keeps the sharpest pixel at each position using a local 3x3
  Sobel score with hysteresis, and aligns the frames before selecting pixels.
  Alignment is measured on a 1/8-scale decode of each full JPEG and applied
  as a full-resolution translation, so it is translation-only: focus
  breathing, rotation and scale changes are not corrected.  Use it on a
  focus bracket and keep the camera on a tripod.  Full-res Focus needs
  roughly 50 MB and is slow.  With ``Hardware JPEG = ON``, the ROM decoder
  supplies the frames and alignment uses a 1/4-scale hardware decode, which
  is fast and lower resolution.  The ``Thumbnail`` source is a fast preview
  and is not aligned.  For L images, ``Focus crop = Auto`` retries a 75% or
  50% centered crop when the full-frame map does not fit.  The chosen crop is
  reported in the Status row and the log.
* **HDR Fuse** blends a bracketed set by weighting each pixel with its
  well-exposedness and local luma contrast, then normalizing by the total
  weight.  Use it on a 3-frame Canon AEB set or a manually shot bracket.
  No alignment is performed, so use a tripod.  The input is 8-bit JPEG, not
  RAW; make sure the darkest frame holds the highlights.  Full-res HDR Fuse
  needs roughly 48 MB and is slow.  ``Frames`` is capped at 16.  With
  ``Hardware JPEG = ON``, the ROM decoder supplies the frames and the output
  is at the selected ``HW quality`` resolution.
* **Zones** copies the three newest frames by vertical thirds: the oldest
  shot supplies the left third, the next the middle third and the newest the
  right third.  It is a collage rather than a blend, so the subject does not
  need to be brighter than the background.  ``Frames`` is forced to 3 and the
  3 newest JPEGs are used.  Use a tripod and manual exposure, and keep each
  pose (and its shadow) entirely inside its third.  The cuts at the 1/3 and
  2/3 boundaries are hard; auto exposure can leave visible vertical steps.
  With ``Hardware JPEG = ON``, Zones runs on the ROM decoder and is fast, but
  the output is at the selected ``HW quality`` resolution (for example
  1068x712 at Fast), not the full sensor frame.  With ``Hardware JPEG = OFF``,
  picojpeg streams into a full-frame YUV12 accumulator and copies each zone
  directly into it.  That uses about 18 MB for L instead of a 36 MB RGB24
  frame, so full-resolution Zones works on L.  The resulting YUV12 image can
  still be written as JPEG by the hardware encoder, or as BMP.

With ``Source = Thumbnail``, Max, Min, Sum, Screen and Trails operate on the
small RGB preview per channel; ``Full JPEG`` uses the YUV12 rules above.
Thumbnail output is a fast preview, not the final-quality composite.

Typical recipes:

* Moon compositing: ``Source = Full JPEG``, ``Blend = Max``. Shoot the moon every ~5-30 minutes, without moving the camera. The Moon will appear in the same scene at different positions.
* Lightning composite: ``Source = Full JPEG``, ``Blend = Max`` or ``Sum``.
* Star trails: ``Source = Full JPEG``, ``Blend = Screen`` (soft, no hard
  clipping) or ``Sum`` for bright, continuous trails.  ``Trails`` with
  ``Trail decay`` below 100% gives fading tails; ``Max`` still works as a
  thin-line fallback.
* Remove headlights or torches from a night scene: ``Blend = Min``.
* Noise reduction: ``Source = Full JPEG``, ``Blend = Average``; use
  ``Robust`` when satellites or rain must be rejected as well.
* Empty scene from a busy location: ``Source = Thumbnail``,
  ``Blend = Median`` or ``Robust``.
* Best frame of a handheld burst: ``Source = Full JPEG``,
  ``Blend = Sharpest``.  No alignment or averaging is performed.
* Several poses of a person, reliably: ``Source = Full JPEG``,
  ``Blend = Zones``.  Shoot the left, middle and right poses in that order
  and keep each pose entirely inside its third.  ``Average`` or ``Max`` can
  also combine poses, but they depend on brightness/ghosting.
* Several poses in overlapping positions or crossing a third boundary:
  use ``Average`` (ghosts) or ``Max`` (bright subjects only); ``Zones``
  cannot separate overlapping poses.
* Focus stacking: capture a focus bracket, then ``Source = Full JPEG``,
  ``Blend = Focus``.  Start with 3-5 frames and a tripod; check memory and
  processing time before using a long bracket.  Keep ``Focus crop = Auto``
  for L images so the worker can fall back to a smaller centered crop if the
  full-frame maps do not fit.  Use manual exposure and manual white balance;
  the frames should differ only in focus, and not much., otherwise there will be ghost images or spare pixels.
* HDR/exposure fusion: shoot a 3-frame Canon AEB bracket (or a manual
  bracket), then ``Source = Full JPEG``, ``Blend = HDR Fuse``.  Use a tripod
  and keep white balance and picture style fixed.  The output is
  ``HDR0001.BMP``.

Focus stacking in practice
--------------------------

Stacker only processes existing JPEGs.  Capture the bracket first.

Capture
~~~~~~~

Use the camera's core focus-bracket menu:

``Focus -> Focus Stacking -> Custom sequence``

- The first shot is taken at the **current focus**.  Focus on the closest
  object first.
- ``Shots`` is the number of frames (2..8).
- ``Step 1`` .. ``Step 8`` are **signed focus-command counts** applied after
  each shot.  The last one is unused for the final shot.
- ``Invert steps`` flips the sign of every step.
- ``Effective steps`` shows the signed sequence that will actually run.
- ``Focus Settings -> Step Size`` controls the drive strength.  On the tested
  lens, step size 1 or 2 moved too little; **use 3**.
- ``Settle delay`` waits after a focus move and before the shutter; the
  default is 2 s.
- The defaults ``Step 1..3 = +2, +3, +15`` are only an example.  Tune them
  for the lens and subject.
- ``Run 3-shot test`` is a quick uniform check (``front=1, behind=1``) using
  the current step count and step size.
- ``Move focus test`` moves +N/−N without taking photos, for
  direction/magnitude checks.
- The 450D does not report a usable LiveView focus distance (``fd=0``), so
  distances such as 0.49 m / 3 m / 30 m cannot be entered directly.  They
  must be calibrated into focus-step counts.
- Direction is controlled by the sign, not the order: ``1,5,10`` and
  ``10,5,1`` are different spacings; use negative values or ``Invert steps``
  to change direction.  Do not reorder the steps to reverse direction.
- Drive mode may be Single, Continuous or the 2 s self-timer.  Continuous
  works if it takes exactly one frame per release.  Avoid self-timer
  continuous: it adds a 10 s delay per frame and may burst.
- Each frame is a normal mirror/shutter cycle.  Use a tripod, manual exposure
  and manual white balance.

Stack
~~~~~

Set:

- ``Source = Full JPEG``
- ``Blend = Focus``
- ``Focus crop = Auto``
- ``Frames =`` the number of bracket frames
- ``Focus margin = 2`` to ``8`` (higher reduces speckles)
- ``Log = ON``

The Focus blend uses a local 3x3 Sobel score and hysteresis.  ``Focus margin``
only suppresses score noise; it cannot correct geometry.

Focus breathing and scale
~~~~~~~~~~~~~~~~~~~~~~~~~

The Focus alignment is translation-only, measured on a 1/8-scale decode of
each frame.  It does **not** correct focus breathing, magnification change or
rotation.

A Hugin ``align_image_stack`` run on a 6-frame 3088x2056 focus bracket showed:

- horizontal FOV changing from about 63.54 to 62.16 degrees;
- about **2.7% magnification** change from the first to the last frame;
- about **42 px** radial edge displacement;
- the first focus step alone was about **1.4%** magnification change.

With that much scale change, per-pixel focus selection leaves sparse/ghost
pixels around object edges.  ``Focus margin = 16`` may reduce them but cannot
remove them; it is a score threshold, not a geometric correction.

Practical options:

- split the near-focus step into smaller steps (the first pair is often the
  worst);
- use more frames with smaller deltas, so adjacent frames differ less;
- use a focus rail for macro work, which avoids lens breathing;
- stack the JPEGs on a PC with Hugin/Enfuse for critical work;
- a future cropped scale-aware Stacker mode would be needed for clean
  full-frame in-camera stacking with a breathing lens.

PC stacking with Hugin/Enfuse
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Install the tools (Debian/Ubuntu; on other distributions install the Hugin
tools and Enblend/Enfuse):

.. code-block:: console

   sudo apt install hugin-tools enblend

Use the original JPEGs, not the camera BMP:

.. code-block:: console

   align_image_stack -m -i -C -t 4 -p align.pto -a aligned IMG_0127.JPG IMG_0128.JPG IMG_0129.JPG IMG_0130.JPG IMG_0131.JPG IMG_0132.JPG

   enfuse --exposure-weight=0 --saturation-weight=0 --contrast-weight=1 --hard-mask --output=stacked.tif aligned_*.tif

``-m`` optimizes magnification for focus breathing; ``-i`` optimizes image
center shift; ``-C`` crops to the common area; ``-t 4`` relaxes the control
point error threshold.  ``align.pto`` contains the per-image FOV, rotation and
distortion parameters and is useful for diagnosing the scale change.

The PC result is a quality reference and a fallback for critical frames; it
is not an input to the camera's Focus mode.

Logging
~~~~~~~

With ``Log = ON``, ``B:/STACKER.LOG`` records:

- ``scan`` counts;
- per-frame ``align`` shifts and failures;
- ``focus frame ... shift=... crop=...``;
- final ``saved ... aligned=N/M`` and the crop used.

If the final ``aligned`` denominator looks implausible, trust the per-frame
``align`` lines; an impossible denominator has been observed and is still
under investigation.

Full JPEG output uses the JPEG pixel orientation; the EXIF orientation tag is
not applied.  If the camera was rotated, rotate the BMP on the PC.  In Zones
mode the thirds therefore follow the stored JPEG pixels; in portrait
orientation they appear as top/middle/bottom after rotation.

Output is written as ``B:/DCIM/STK0001.BMP`` for normal blends and
``B:/DCIM/HDR0001.BMP`` for HDR Fuse (or the next free number).  Set
``Output = JPEG`` to write ``STK0001.JPG`` / ``HDR0001.JPG`` with the 450D ROM
hardware encoder instead, or ``Output = BMP+JPEG`` to write both with the same
number.  JPEG output is compiled only when ``FEATURE_ROM_JPEG_ENCODER`` is
available; otherwise the menu offers BMP only.  JPEG is much smaller and camera-viewable; it has no EXIF (enable Log
for the run settings), and the encoder pads the width to a multiple of 4.  BMP
remains the default and is lossless.

Focus-stack limitations:

* alignment is translation-only; focus breathing, magnification and rotation
  are not corrected;
* ``Focus margin`` reduces per-pixel score noise only; it cannot correct a
  geometric scale mismatch.  At about 2.7% magnification change the edge
  displacement is roughly 42 px on a 3088-pixel-wide frame;
* split the first/near focus step and use more, smaller steps; a focus rail
  or PC stacking with ``align_image_stack``/``enfuse`` is needed when the lens
  breathes significantly;
* alignment search is limited to about 96 full pixels; larger movement is
  left unaligned;
* the alignment reference is a central ROI, so a low-contrast or uniform
  centre can leave a frame unaligned (the log records the shift and failures);
* ``Source = Thumbnail`` Focus is a fast preview and is not aligned;
* ``Focus crop`` is centered; framing is reduced when it is below 100%;
* a full-frame L Focus stack needs about 50 MB for the maps.  If that does
  not fit, use ``Focus crop = Auto`` or shoot M.

:Author: Gustavo Iñiguez Goya
:License: GPL
:Summary: Max/average/median/focus/HDR stacks and 3-zone pose collages of recent JPEGs into one BMP or JPEG.
