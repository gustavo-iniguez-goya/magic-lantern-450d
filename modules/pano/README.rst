Pano
====

Multi-frame panorama merge for the Canon EOS 450D.

Pano decodes the newest 2-6 JPEGs under ``B:/DCIM`` at reduced resolution,
searches the real overlap, sources the frames one at a time, matches exposure
between them and writes one JPEG or BMP.  The former LiveView capture-guide
module is archived as ``pano_old``; this module only stitches.

Two models are available:

* ``Translation`` - the original shift-and-feather merge.
* ``Cylindrical`` - a rotation about the vertical axis through the nodal
  point.  It uses the focal length to remove the horizontal keystone/scale
  error and applies the vertical bow.

The cylindrical model has no lens-distortion or horizon-roll correction and
no exposure fusion.  Keep the camera level and the focal length fixed; use a
PC stitcher for the highest quality or for a tilted tripod.  The translation
model is the safe fallback when the camera was not rotated on a level tripod.

The menu is under ``Shoot -> Pano``:

* ``Status`` - idle / queued / decoding / aligning / saved / error.
* ``Stitch last N`` - process the newest N JPEGs under ``B:/DCIM``.
  Close the ML menu and leave LiveView; the worker runs in photo mode and
  the blue LED blinks while the frames are aligned and composited.
* ``Frames`` - 2, 3, 4, 5 or 6 frames, newest first.  Single-row pans in any
  of the four directions.
* ``Overlap`` - your real overlap (20/25/33/50/60/70/80%).  ``Search``
  measures the shift.  This value is the 1/2 memory-estimate hint; for 4
  frames a 1/4 probe measures the real overlap when the hint says 1/2 will
  not fit.  5-6 frames are capped to 1/4.  ``Overlap only`` uses it as the placement.
* ``Direction`` - L to R, R to L, Up to Down or Down to Up.  The first name is
  where the older frame sits in the scene; the composite always runs left to
  right or top to bottom.
* ``Model`` - ``Translation`` or ``Cylindrical``.  Translation is the default
  and is the only model for a vertical pan; cylindrical is horizontal only.
* ``Seam`` - ``Full`` feathers the whole overlap; ``Auto`` searches for the
  column (row for a vertical pan) with the lowest mismatch and uses a narrow
  feather there.  Auto is the default and helps with foreground parallax.
* ``Crop`` - ``Auto`` removes the cylindrical black top/bottom corners and
  any uncovered strips; ``OFF`` keeps the full height.  A vertical pan is
  already rectangular, so ``Crop`` has no effect there.
* ``Focal`` - focal length in mm for the cylindrical projection.  ``Auto``
  uses the source JPEG's EXIF ``FocalLength`` first, then the lens value.
  Set it manually for a manual lens or to override a stale value.
* ``Quality`` - 1/4 (about 0.8 MP at L), 1/8 (about 0.2 MP; ROM clamps to
  1/4 because the 1/8 hardware output is unsafe) or 1/2 (about
  3 MP).  1/2 is for 2-4 frames; 5-6 frames use 1/4 because six 1/2 frames
  are 26.1 MB and the real shoot pool is about 27 MB.  A real allocation
  failure still retries at 1/4; only pico then tries 1/8.
* ``Align`` - ``Search`` finds the real shift/angle from the image over a
  wide range; ``Overlap only`` uses the configured overlap.
* ``Align plane`` - ``Background`` (default) keeps the far scene sharp when
  the camera moved instead of rotating; ``Foreground`` keeps the old
  whole-image placement that favours near, higher-contrast objects.  It
  applies to both axes.
* ``Decoder`` - a ROM build defaults to ``ROM``.  ``Auto`` also prefers ROM:
  it claims it when the backend is free and only falls back to picojpeg when
  another module already selected Pico for this boot.  ``Pico`` forces
  picojpeg.  ``ROM`` forces the native decoder and is only available in a
  ROM build.
* ``Output`` - JPEG, BMP or Both.  JPEG is encoded directly from the
  YUV12 canvas by the ROM encoder; BMP converts rows as it writes.
* ``Log`` - append progress to ``B:/ML/LOGS/PANO.LOG``.

Requirements and limits:

* Use JPEG.  CR2 is not decoded by this module.
* The newest N JPEGs under ``B:/DCIM`` are used, even across folders.  They
  must have the same size and a consistent single-row pan direction (all
  horizontal or all vertical).  The
  EXIF metadata is read from every selected frame, newest first: orientation,
  focal length and sensor size come from the newest usable record, and the
  merge stops before decoding if two frames report different stored sizes.
  A frame without EXIF is logged and left to the decoder's size check.
* Portrait frames are supported: the EXIF Orientation tag is applied and the
  short sensor side is used for the cylindrical focal conversion.  A vertical
  pan works in either stored orientation.  This module only stitches; the
  archived ``pano_old`` LiveView guide does not rotate.
* Use M mode, manual focus, fixed WB and the same focal length; a level
  tripod is strongly recommended.  The cylindrical model does not correct
  horizon roll.  With ``Align plane = Background`` (the default) a sideways
  or vertical camera move no longer duplicates the far scene; the near
  foreground is placed slightly off instead.  Set ``Foreground`` if a near
  object must be the one that stays aligned.
* Multi-frame exposure/colour matching is per frame in the overlap, so seams
  do not show brightness steps.
* Cylindrical output has black top/bottom corners because the valid vertical
  range is narrower at the frame edges.  ``Crop = Auto`` removes them.
* A vertical pan uses ``Translation`` even if ``Cylindrical`` is selected; the
  menu shows a notice and the log records the fallback.
* The cylindrical model needs a focal length.  Auto reads the source EXIF
  first; a manual lens without EXIF needs ``Focal`` set by hand.
* 1/2 quality is for 2-4 frames.  5-6 frames use 1/4 because six 1/2 frames
  are 26.1 MB and the real shoot pool is about 27 MB.  Set ``Overlap`` to
  the overlap you actually shoot; it makes the estimate accurate.
* Pano keeps frames, the canvas and the coverage mask out of the srm shooting
  pool.  Frames are cacheable; the canvas stays DMA for the ROM encoder.  On this port a large srm block can leave memcheck with a damaged
  header, which refuses the free and leaks the block (the old "ID Error ...
  srm ... yuv12.c:20" report).  If memory is short, the merge falls back to a
  lower quality instead.
* Update ``autoexec.bin``, the symbol file and every module together.  This
  build changes the core's memcheck header zone (16 to 32 bytes) to stop a
  large uncacheable buffer from corrupting its own header; a module built
  against a different ``exif_scan_t`` also reports "reinstall ML (EXIF ABI)"
  instead of using shifted metadata.
* The worker keeps frames and canvas as YUV12 (half the RGB size) and
  uses the shooting buffer; only runs in photo mode (not LiveView or playback).
* The output has no EXIF.  Files are named ``PAN_0001.JPG`` (or ``.BMP``) in
  ``B:/DCIM/PANORAMAS`` and are never overwritten.

Decoder note: the 450D can only use one JPEG backend per boot.  A ROM build
defaults to ``Decoder = ROM``; ``Auto`` also claims ROM when the backend is
free.  If another module already selected Pico, ``Auto`` uses picojpeg
(much slower but still works) and explicit ``ROM`` reports the backend
conflict.  A picojpeg build has only picojpeg.

Build note: the card package in this tree is built with
``ML_JPEG_DECODER=rom ./build-450d.sh --clean``.  Install
``autoexec.bin``, ``ML/modules/450D_110.sym`` and all modules from the same
build; clean the module objects when switching decoder builds.  The ROM and
picojpeg symbol sets are not interchangeable.

:Author: Gustavo Iñiguez Goya
:License: GPL
:Summary: Merge the newest JPEGs into a reduced-size panorama proof.
