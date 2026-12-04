Timelapse video
===============

On-camera MJPEG AVI writer for intervalometer stills.

The module turns the JPEG stills taken by the intervalometer into a Motion
JPEG AVI.  The JPEG files are copied unchanged into the AVI container, so no
re-encoding is done and the camera does not need H.264 hardware.

Two modes are available:

* After sequence - wait for the intervalometer to stop, then convert the JPEG
  sequence (the safe mode).
* Direct - create the AVI when the intervalometer starts and append frames as
  they appear (experimental; falls back to After sequence for intervals
  shorter than 2 seconds).

The menu is under Shoot -> Intervalometer -> Timelapse video.

"Auto build" (default OFF) builds the AVI automatically when the
intervalometer runs.  Manual "Build video" still works with it OFF.

"Frame size" can set the still JPEG size (Native / L / M / S) when the
intervalometer starts.  The module saves the original quality values and
restores them when the sequence stops.  With **Native** it leaves Canon's
setting alone.  The AVI always uses the real JPEG dimensions it finds.

"Source" selects **Intervalometer** or **Folder**.  With Source = Folder,
the "Folders" submenu is enabled: use "Rescan folders" (close the menu to
scan), choose a folder from the "Folder" combobox, then run "Build video".
Folder mode does not arm the intervalometer and does not change the JPEG size.

"FPS" sets the playback rate written into the AVI header.  24/25/30 are the
standard rates; 15/12/10/8 give stop-motion or stylized motion, and 60/20 are
alternatives.  The rate only affects playback; the capture interval is still
controlled by the intervalometer.

"Output dir" selects where the AVI is written: the stills folder, the card's
DCIM root, DCIM/TL_VIDEO, ML/VIDEO, or DCIM/TIMELAPSES.  If the card has no
DCIM folder (for example, a card formatted on a PC), DCIM/TIMELAPSES falls
back to TIMELAPSES at the card root, then to the stills folder.  If DCIM exists
but DCIM/TIMELAPSES cannot be created, the module uses the stills folder and
does not create a second root-level TIMELAPSES.

"Split size" caps each AVI.  The default 4000 MB is the card limit; 0 means
no split and also stops at 4 GB.  Parts above 2 GB can be copied off and
converted on a PC, but the camera's player cannot seek/play them; use 1-2 GB
parts if on-camera playback matters.

By default the source JPEGs are kept.  "Delete stills" can remove them after
an AVI part is finalized, every 100 MB, or immediately after each frame.
Immediate deletion saves the most space but removes the recovery source before
the AVI is finalized.

The optional TL_VIDEO.LOG card log is disabled by default; enable it with
Shoot -> Intervalometer -> Timelapse video -> Log.

:Author: Gustavo Iñiguez Goya
:License: GPL
:Summary: Builds an MJPEG AVI from intervalometer stills on the camera.
