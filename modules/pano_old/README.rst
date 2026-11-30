Panorama assist
===============

Guided panorama capture for the Canon EOS 450D.

The camera takes normal stills; the module watches the card for each new
JPEG/CR2 and draws a sparse edge ghost of the previous frame in LiveView.  Rotate
until the live view edges line up with the ghost, shoot the next frame, and let
Hugin, PTGui or ICE do the actual stitching on a PC.

An optional ``Fill`` setting adds a faint stippled preview of the previous
frame under the edges.  The 450D BMP overlay has no alpha, so this is a luma
dither, not a translucent image.  It is off by default; leave it off if the
extra overlay makes LiveView flicker.

For a quick two-frame proof merge in the camera, see the companion module
``pano2``.  It is not a replacement for external stitching.

The menu is under ``Shoot -> Panorama``:

* ``Enable`` - arm the assistant.
* ``Overlap`` - 20, 25, 33 or 50 percent.
* ``Direction`` - left-to-right or right-to-left; the ghost is placed on the
  left for L→R and on the right for R→L.
* ``Detail`` - Sparse / Normal / Dense edge density.
* ``Style`` - Thin line trace or full Blocks.
* ``Fill`` - OFF, Faint or Normal stippled preview of the previous frame
  under the edges (no alpha; a luma dither).
* ``Ghost`` - draw the previous frame's edges or turn the ghost off.
* ``Log`` - append detection/decode diagnostics to ``PANO.LOG`` on the
  shooting card.
* ``Reset`` - clear the current sequence and ghost.
* ``Status`` - armed / waiting / shot N / error, with capture warnings.

Each accepted still is appended to a sidecar file in the same folder as the
stills, for example ``B:/DCIM/100CANON/PANO_0001.TXT``.  The originals are
never modified.

Use M mode, manual focus, a fixed white balance and Picture Style, a tripod and
the same focal length.  The ghost is an alignment aid, not a geometric
correction; wide-angle distortion and parallax are left to the stitcher.

The ghost is shutter-driven: no key interception and no camera exposure
changes.  It is hidden while the ML menu, playback or the intervalometer is
active, and card scanning is paused whenever LiveView is not active.

## Hardware JPEG ghost (native build)

With `ML_JPEG_DECODER=rom`, set `pano.hw_jpeg=1` or **HW JPEG = ON** in the
Panorama menu.  The next still is decoded through the ROM decoder instead of
the EXIF thumbnail and its Y plane is used to build a higher-resolution edge
ghost and fill (about 534x356 for L, 772x514 for M with the default 1 MB cap).
The fill matters more here: an EXIF thumbnail is around 160x120, so a tonal
fill from it will look blocky.

This path is **JPEG only**.  CR2 stills are rejected, because the full CR2 is
not a JPEG and the module does not yet pick the largest embedded preview.
Do not mix it with picojpeg in one boot; the selected decoder is fixed until
reboot.

The decoder runs from the panorama poll task while LiveView is active.  That
is not the same context as the validated shooting-mode one-shot tests; test
it before relying on it.  If it causes display or driver trouble, set
`pano.hw_jpeg=0` and keep the thumbnail ghost.

:Author: Gustavo Iñiguez Goya
:License: GPL
:Summary: Draws a panorama ghost from the previous frame and lists the sequence.
