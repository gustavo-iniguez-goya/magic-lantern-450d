MJPEG playback test
===================

:Author: Magic Lantern 450D port
:License: GPL
:Summary: Decode an MJPEG AVI with the ROM JPEG engine and measure frame time.

Diagnostic module for the 450D.  It reads an MJPEG AVI from `B:/DCIM`, decodes
the `00dc` JPEG frames with the ROM JPEG decoder, renders them to the 720x240
playback canvas and presents them on the playback Vram descriptors.  It is
not a player and is not part of the production module set.

The menu is under **Debug -> MJPEG playback test**.  Choose an AVI, a decode
scale (Auto, 1/1, 1/2, 1/4), a target FPS (Max, 24, 30) and a frame count.
**Run** closes the menu and starts the test.  PLAY, MENU or WB aborts.

Each run writes a summary to `B:/ML/LOGS/MJTEST.LOG`:

- AVI FPS and decoded source size
- read, decode, render and present time (average, minimum, maximum)
- total busy time and wall time
- effective FPS, busy-only FPS and late frames versus the target

Build with the native core:

```sh
make -C modules/mjtest ML_JPEG_DECODER=rom
```

The test decodes the first frame in photo mode, enters playback and then uses
`JPEG_ROM_DECODE_ALLOW_PLAY` for the remaining frames.  It stops on the first
non-retryable decoder error; a timeout or failed release requires a reboot.
