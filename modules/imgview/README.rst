Image Viewer
============

Fullscreen JPEG and CR2 viewer for the Canon EOS 450D, using the ROM JPEG
decoder in photo mode and the playback packed-YUV surface for display.

The viewer is entered from the file manager: select a `.JPG`, `.JPEG` or
`.CR2` and choose `View`. It can also be started directly with SET on
`Shoot -> Image Viewer`; Q/WB opens that menu's settings.

# How it works

The ROM decoder and Canon playback share the ImagePlayer, so hardware decode
is normally refused while `PLAY_MODE` is active. The viewer therefore decodes
before entering playback by default:

1. The file manager handler or the Image Viewer menu entry closes the menu
   and wakes the worker.
2. If the camera is in playback, it is returned to photo mode.
3. The worker uses the clicked file's folder. From the menu entry it uses
   Canon's current folder from `get_dcim_dir()` (`B:/DCIM/NNNNCANON`) and
   starts at the newest JPEG/CR2 there.
4. Only that one file is decoded and rendered to 720x240 packed YUV in RAM.
5. The worker enters playback, copies the frame to both Vram descriptor slots
   at `0x30528`, and waits for keys.
6. LEFT/RIGHT scans the same folder for the adjacent JPEG/CR2 and decodes
   only that file. There is no preloaded list and no frame-count setting.
   Each file is loaded when requested.
7. With `Decode in play` ON, the viewer stays in playback and decodes into
   canvas memory while the old frame is still on screen, so the Canon photo
   screen does not appear. It falls back to the photo-mode path if the
   decoder refuses or the engine is busy.
8. PLAY exits to photo mode. WB returns to the menu or File Manager dialog
   that started the viewer.

# Menu options

`Shoot -> Image Viewer` enters the viewer directly on SET. Press Q (the
WB/Direct Print button on the 450D) to open the settings submenu.

- `Status` - ready, queued, decoding or viewing, plus warnings.

- `Decode in play` - `ON` by default. Keeps the current image on the
  playback surface while the next one is decoded and falls back to the
  photo-mode path if the decoder is unavailable.

- `Scale` - `Auto` (default), `1/2`, `1/4`, `1/8`. Auto uses the largest
  scale that fits `Max KB`.

- `Fallback` - `ON` by default. If the ROM decoder cannot start, try the
  embedded thumbnail with ROM, then picojpeg at 1/8.

- `Max KB` - allocation cap for one ROM decode (default 4096).

- `Log` - append diagnostics to `B:/ML/LOGS/IMGVIEW.LOG`.

# Decode order

1. ROM decode of the full JPEG, or of the largest embedded preview for a
   CR2.
2. If the scale/memory limits are hit, retry smaller scales.
3. If the ROM decoder cannot parse or start the file, decode the smallest
   embedded thumbnail with ROM.
4. If that fails too, switch the boot backend to picojpeg and decode the
   full file (or CR2 preview) at 1/8.

A picojpeg fallback is one-way for the boot. The menu and log say so, and
other native modules will refuse the ROM decoder until the camera is
rebooted. An engine timeout or a failed release never falls back; the viewer
stops and the decoder requires a reboot.

# Keys

- `LEFT` / `RIGHT` (or the main dial) - previous/next image.
- `PLAY` or `MENU` - exit the viewer to photo mode.
- `SET` - next image.
- `WB` - exit and reopen the menu or File Manager dialog that launched the
  viewer.  The 450D reports the WB button as raw key `0x0e` (press) and
  `0x0f` (release), the code this port also names `BGMT_PRESS_DIRECT_PRINT` /
  `BGMT_Q`.  The raw `0x0e`/`0x1000000e` forms are always accepted;
  `imgview.wb_key` can add another code (0 disables WB handling).  With `Log`
  ON, `IMGVIEW.LOG` records every raw key as
  `raw key type=... param=... arg=...`.

All keys are consumed while the viewer owns the screen.  A status line at the
bottom shows `Loading <file>` during a decode and `Error: <reason>` when a
frame cannot be decoded.

# Build

```sh
make -C modules/imgview clean
make -C modules/imgview ML_JPEG_DECODER=rom
```

The native module needs the native `autoexec.bin` and `450D_110.sym` pair;
it references the `jpeg_rom_*` symbols and the picojpeg fallback. A build
without `ML_JPEG_DECODER=rom` produces a stub that reports `Not built`.

In the native set, `pic_view` keeps BMP/PPM/422/DNG and no longer opens
JPEG/CR2 itself. `imgview` must load after `file_man`; the alphabetical
autoload order does this (`file_man.mo` before `imgview.mo`).

# Notes and limits

- The output is 720x240 packed YUV, displayed as 720x480. The image is
  scaled to fit; it is not cropped.
- There is no EXIF rotation yet, so portrait shots appear sideways.
- There is no zoom or pan.
- Entering from playback costs one mode flip. Without `Decode in play`,
  every image change costs another; with it, changes stay on the playback
  surface.
- LiveView and movie mode are refused; use photo mode.
- The folder is rescanned on every LEFT/RIGHT, so newly added files appear
  immediately and no fixed frame count is needed.
- The menu entry starts in Canon's current shooting folder. If that folder
  property is stale, the viewer falls back to the newest JPEG/CR2 in the
  newest `B:/DCIM/*CANON` folder.

:Author: Gustavo Iñiguez Goya
:License: GPL
:Summary: Fullscreen JPEG/CR2 viewer with ROM decode in photo mode and playback descriptor presentation.
