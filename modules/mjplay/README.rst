MJPEG player
============

:Author: Gustavo Iñiguez Goya
:License: GPL
:Summary: Play MJPEG AVI files with the 450D ROM JPEG decoder.

Video-only MJPEG player.  It decodes the AVI `00dc` JPEG frames with the
ROM JPEG decoder and presents them on the playback Vram descriptors.  The
first frame decodes in photo mode; the rest decode while the previous frame
stays on screen.

Menu: **Movie -> MJPEG player**.  SET plays the selected AVI; Q/WB opens the
settings.  An AVI can also be opened with **View** in the File Manager.

Settings:

- `AVI file` - choose an AVI under `B:/DCIM` (including `VIDEOS`).
- `Rescan AVIs` - rescan `B:/DCIM`.
- `Output width` - 480 (default), 640 or 720.  480 is the real-time target.
  Zoom in/out while playing cycles the width live.
- `Scale` - Auto, 1/1, 1/2 or 1/4 decode scale.
- `Loop` - restart at the end.
- `Drop frames` - ON by default. When late, skip whole AVI frames to keep
  wall-clock time. OFF shows every frame and plays slower than real time.
- `Max KB` - allocation cap for one ROM decode.
- `Log` - write start/stop details to `B:/ML/LOGS/MJPLAY.LOG`.

Playback is paced to the AVI frame rate.  When late, whole AVI frames are
skipped without decoding so wall-clock time is kept.  Audio chunks (`01wb`)
are skipped; there is no audio playback.

Controls while playing:

- `PLAY` / `MENU` - exit to photo mode.
- `WB` - exit and reopen the menu that launched the player.
- `SET` - pause/resume.
- `LEFT` / main dial left - seek back 1 second.
- `RIGHT` / main dial right - seek forward 1 second.
- `UP` - seek forward 5 seconds.
- `DOWN` - seek back 5 seconds.
- `ZOOM +` / `ZOOM -` - cycle the live output width 480 -> 640 -> 720,
  in reverse for zoom out.

Seeks use the AVI `idx1` frame index when present, or a chunk scan at open.
They clamp at the first and last frame.

Build with the native core:

```sh
make -C modules/mjplay ML_JPEG_DECODER=rom
```

Notes:
- MJ_JPEG_DECODER is mandatory on the 450D.
- A decoder timeout or failed release requires a reboot.
- TODO: audio support.
