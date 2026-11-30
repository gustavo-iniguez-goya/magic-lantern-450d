Cinemagraph
===========

Builds a looping MJPEG AVI from tripod stills or from an existing MJPEG AVI.
By default the Start frame is used as a frozen background; a chosen band or
centred rectangle is taken from each frame, feathered at the edge, composited,
encoded with the 450D ROM JPEG encoder and appended to the output AVI.
Background can point at a separate clean frame.

It works best when feezing a video with a moving object (a runner, a car,
a train), and making only one part of the video continue moving (a leaf, hair, rain).

Two sources:

* Folder: S-size JPEG stills.  The newest contiguous S-size run is selected
  automatically.  Optional Tween blends 1-3 intermediate frames between stills
  as an experiment.
* AVI: an MJPEG AVI, normally from mj_rec.  This is the smooth 848x560 path;
  the output uses the movie's own frame rate and ignores Tween.

This is a manual post-capture module.  It does not arm the intervalometer and
does not change camera properties.  The original stills and source AVI are
kept.  Output is written as CINE_xxxx.AVI next to the source.  With
Length = Custom, Frames = All is capped so the AVI stays inside the AVI 1.0
size limit.

Menu: Shoot -> Cinemagraph.

Workflow: open Options, set Type = Folder or AVI, select Rescan, close the ML
menu so the scan can run, reopen the menu, choose the Folder or AVI file,
then select Build video and close the menu again.  Progress and errors are
shown on the 450D bottom status strip.

Menu layout:

```
Shoot -> Cinemagraph
  Build video
  Status
  Options >
        Type            AVI / Folder
        Folder
        AVI file
        Start           Output start frame.
        Background      Frozen frame; 0 = same as Start.
        Rescan
        Position        Top / Bottom / Left / Right / Centre
        Size            1/2, 1/4, 1/8, 3/4, 5/6
        Length          1 s / 2 s / 3 s / 5 s / Custom
        Frames          16 / 24 / 32 / 48 / 64 / All
        FPS             8 / 10 / 12 / 15 / 24 / 25 / 30
  Effects >     Feather / Tween
  Advanced >    Log / HW JPEG / HW scale
  Cancel
```

Folder mode: set Canon's image quality to S Fine before shooting.  The folder
list includes every DCIM subdirectory, including empty ones; the JPEG count is
shown next to the name.  With Length = Custom, Frames = N uses the newest N
stills from the newest contiguous S-size run.  Length defaults to 1 s.

AVI mode: the scan is recursive under B:/DCIM, so AVIs in VIDEOS, TIMELAPSES
or other subfolders are found.  Select an AVI, normally MJ000001.AVI from
mj_rec.  The reader takes 00dc MJPEG frames, uses the Start or Background
frame as the frozen image and keeps the same region/feather/encode pipeline.
Output is 848x560 at the source frame rate.

Start
-----

`Options > Start = 0` means automatic (first selected frame).  A positive
value selects the first output frame:

* Folder: the JPEG file number, for example `9315`.
* AVI: the 1-based frame index, for example `25`.

If Background is 0, the Start frame is also the frozen background.  Otherwise
the Background option selects a separate frozen frame.  For Folder, the rest
of the contiguous S-size run is used.  For AVI, the reader skips to that frame
and uses the remaining frames.

Background
----------

`Options > Background = 0` means **same as Start**.  A positive value selects a
separate frozen frame:

* Folder: JPEG file number.
* AVI: 1-based frame index.

The background frame must belong to the same folder or AVI and have the same
dimensions as the Start frame.  For Folder, it must be S-size.  It does not
have to be part of the output.  Example: Start = 9315, Background = 9312
freezes `IMG_9312.JPG` but starts the moving sequence at `IMG_9315.JPG`.

Loop length
-----------

`Length` sets the target playback duration:

```
Length = output frames / FPS
```

Choices are `1 s`, `2 s`, `3 s`, `5 s` and `Custom`.

* **AVI:** FPS is the movie's own rate.  Length = 1 s at 24 fps uses 24
  frames, at 25 fps uses 25, at 30 fps uses 30.
* **Folder:** FPS is the `FPS` menu setting.  Length = 1 s at 12 fps uses 12
  source frames; at 24 fps it uses 24.
* **Custom:** uses the `Frames` menu and the `FPS` setting.  Example: 32
  frames at 12 fps = 2.67 s; 24 frames at 24 fps = 1 s.
* **Tween:** output frames are `N + (N - 1) * tween`, where N is the number
  of source frames.  For 16 source frames and Tween 1, the output has 31
  frames.  Tween is ignored for AVI.
* The module caps output at 256 frames.  If the source runs out earlier, the
  actual loop is shorter than the requested length.

Hardware JPEG (native build)
----------------------------

A ROM build (`ML_JPEG_DECODER=rom`) defaults **HW JPEG = ON**
(`cine.hw_jpeg=1`).  Source frames are then decoded by the 450D ROM decoder
instead of picojpeg.  Folder and AVI sources both use the native path.  It is
one decoder per boot: do not mix this with picojpeg in the same session, and
there is no silent fallback.

`cine.hw_scale` is 0 (auto), 1, 2, 4 or 8.  `cine.hw_max_kb` caps the decoded
frame allocation and defaults to 4096, so an S-size still decodes at scale 2
(about 1128x752).  Set `cine.hw_max_kb=8192` and `cine.hw_scale=1` for full
S-size output if the card and camera tolerate the extra ~10 MB.

The moving band, feather, tween and the ROM JPEG encoder are unchanged; only
the source decode is different.  If HW JPEG fails, the build stops with an
error instead of decoding the frame with picojpeg.  Like the other native
modules, HW JPEG must run outside Canon playback mode.

Set Advanced > Log = ON first if you want a diagnostic CINE.LOG under
ML/LOGS on the card.

:Author: Gustavo Iniguez Goya
:License: GPL
:Summary: Build a looping cinemagraph AVI from stills or an MJPEG AVI.
