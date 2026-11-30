Lightning stills
================

Post-sequence lightning classifier for night and long-exposure intervalometer
sequences.

The module scans the JPG stills produced by the intervalometer (or CR2 stills
when no matching JPG exists), decodes the EXIF thumbnail of each frame, builds
a temporal median background over the sequence and scores each frame against
it.  Static stars, the moon, hot pixels and fixed lights cancel out in the
median, while a lightning strike remains.  Frames that contain lightning are
copied to ``B:/DCIM`` by default; the original sequence is left intact unless
``Action`` is set to ``Move``.  ``Action = Report`` only lists matches without
copying anything.  ``Destination`` can instead put copies in
``B:/DCIM/LIGHTNING`` or ``B:/ML/LIGHTNING``.

CR2 support uses the JPEG preview embedded in the CR2, not the RAW sensor
data.  With a RAW+JPEG pair the JPG is used for detection and the CR2 is copied
only when ``Save RAW`` is ON.  A RAW-only frame is detected from the CR2
preview and copied as a CR2.

This module does not trigger the shutter.  It only finds strikes that were
already captured, so reliable capture still depends on a long enough
exposure.

The menu is under ``Shoot -> Lightning stills``:

* ``Enabled`` - scan automatically when the intervalometer stops.
* ``Scan`` - ``Auto + manual`` or ``Manual only``.
* ``DCIM folder`` - pickbox listing the directories directly under
  ``B:/DCIM``, newest first.  ``Scan now`` uses the selected folder.  The list
  is refreshed in the background when the module starts, when the ML menu or
  playback closes, and after a scan finishes; use ``Refresh list`` to queue an
  extra rescan (close the ML menu so it can run, then reopen it).
* ``Scan now`` - process the last ``Scan count`` JPG/CR2 stills in the selected
  DCIM folder.  This is the test path for an existing sequence.
* ``Refresh list`` - rescan ``B:/DCIM`` for the folder pickbox.  Close the ML
  menu so the scan can run, then reopen the menu.
* ``Source`` - ``Thumbnail`` (default, fastest) or ``JPEG 1/8``.  The 1/8
  source reads each full JPEG and decodes only the DC coefficient, giving
  roughly 534x356 luma on a 450D.  For a CR2 it decodes the embedded
  2256x1504 JPEG preview at 1/8 scale.  It finds fainter bolts than the tiny
  EXIF thumbnail, at the cost of slower card I/O and CPU.
* ``HW JPEG`` - native builds only; a ROM build defaults
  ``Source = JPEG 1/8`` and this to ``ON``.  When both are set, screening
  uses the 450D ROM
  decoder at 1/4 scale and averages each 4x4 group to a 1/16 luma plane.
  Confirmation then uses the ROM decoder at 1/4 scale directly.
  This replaces picojpeg for the whole scan; it never falls back and never
  mixes decoders in one boot.  ``Source = Thumbnail`` stays on picojpeg, so
  ``HW JPEG`` shows ``n/a (thumb)``.  ``bolt.det.hw_max_kb`` (default 4096)
  caps the decoded frame allocation.  ``bolt.det.hw_window`` (default 12)
  caps how many luma planes are held at once; the native path frees them
  before confirmation.  Native screening thresholds are scaled for the 1/16
  plane, so detection metrics are not directly comparable with picojpeg's
  1/8 metrics.
* ``Confirm`` - ``OFF`` (default) or ``ON``.  Enabling it decodes each frame
  already flagged by the screening pass at 1/4 luma scale and verifies a
  residual or saturated cluster before copying.  This is slower than
  screening, but 1/4-scale confirmation is cheap enough to handle 12 MP JPGs
  without a CR2 sidecar; a matching CR2 preview is still preferred when
  present.  With ``Source = Thumbnail`` confirmation uses the
  saturated-cluster rule; with ``JPEG 1/8`` it compares against the 1/8
  temporal background.  With ``HW JPEG`` ON, confirmation uses the ROM
  decoder at 1/4 scale instead of picojpeg.
* ``Strong skip`` - ``OFF`` or ``ON`` (default ``ON``).  When the 1/8
  screening cluster is saturated (a 16x16 block count of 255) and the
  residual count is at least 4000, accept the frame without running
  confirmation.  This is the fastest mode; validate it on a no-lightning
  control sequence before relying on it.
* ``Sensitivity`` - detection threshold.  ``Low`` is the strictest setting
  (fewest detections, fewest false positives).  ``Medium`` is the default.
  ``High`` is more sensitive.  ``Faint`` uses a much lower residual threshold
  and requires a compact residual cluster; it is intended for low-contrast
  bolts such as a thin strike against a bright cloud, and is the most prone
  to false positives.
* ``Action`` - ``Copy``, ``Move`` or ``Report``.  ``Report`` does not copy or
  delete anything; it writes accepted paths to ``B:/DCIM/BOLT_DET.TXT`` and
  to the log (even when ``Log`` is OFF), and shows the count in Status.
* ``Destination`` - ``B:/DCIM`` (default), ``B:/DCIM/LIGHTNING`` or
  ``B:/ML/LIGHTNING``.
* ``Save RAW`` - also copy the matching ``.CR2`` file when it exists.
* ``Log`` - append metrics and copy results to ``B:/BOLT_DET.LOG``.

While a scan runs with the menu closed, progress is shown on the bottom status
strip (``BoltDet: scanning N/M``), followed by the result for a few seconds.
The Status row shows the same progress if the menu is open.  The blue info LED
blinks while the worker -- including 1/4-scale confirmation -- is active.

Counts and detection thresholds are starting points.  Enable ``Log`` and run
``Scan now`` on real night/LE frames to check the metrics before relying on
the copy decision.

:Author: Gustavo Iñiguez Goya
:License: GPL
:Summary: Finds lightning frames in intervalometer stills and copies them to B:/DCIM.
