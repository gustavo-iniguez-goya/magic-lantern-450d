Doom
====

Doom for the Canon EOS 450D (platform 450D.110), using the vendored
`doomgeneric` engine and the playback packed-YUV display path from
`pic_view`.

The module preloads the WAD into the shoot pool and serves it from RAM
(`w_file_mem.c`); there is no card I/O during play.  Doom renders at
360x240 in 8 bits and is presented on the playback packed-YUV descriptors
at 720x240 (full colour, 4:2:2).  The playback view can be scanning either
descriptor, so the finished frame is written to both (descriptor 1 is
rendered directly and copied into descriptor 0).  Writing only descriptor 1
can leave the selected card image on screen; descriptor 0 may be the slot
the playback view is scanning.  The engine runs in playback mode, so the
camera is not in LiveView and Canon's normal screen refresh does not
interfere.  See `platform/450D.110/docs/PLAYBACK_YUV_DESCRIPTORS.md` for the
descriptor layout, both-slot write rule and failure symptoms.

# Install

Build:

```sh
export PATH=/home/$HOME/work/tc/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH
make -C modules/doom
```

Install `doom.mo` in `ML/modules/`.  Use `autoexec.bin` and
`450D_110.sym` from the same build (PITFALLS 1.1).

Place a WAD at one of:

```
ML/DOOM/DOOM1.WAD    shareware Doom (4.2 MB)
ML/DOOM/DOOM.WAD     registered Doom / Ultimate Doom
ML/DOOM/DOOM2.WAD    Doom II
```

The first file found is used.  The name selects the game version in
doomgeneric; do not rename a registered WAD to `DOOM1.WAD`.

# Run

1. Stay in photo mode (not LiveView).
2. Games -> Doom -> Start game.
3. The menu closes.  The WAD is loaded and the Doom zone is preallocated
   **in photo mode**, then the camera enters playback and Doom starts.  This
   order is required: in playback the shoot pool is fragmented (the Phase 0
   log showed 40 MB free but only 2 MB contiguous), so the 4 MB WAD and the
   zone cannot be allocated there.  Loading takes about half a second.
4. PLAY exits the game and returns to photo mode.  MENU or TRASH opens the
   Doom menu (Escape); choose Quit there to exit through the engine.

Controls:

| 450D key | Doom |
|---|---|
| up/down | forward/back |
| left/right | turn |
| SET | Enter (menus) and Use (doors) |
| half-shutter | Fire |
| zoom in / out | strafe right / left |
| INFO | automap |
| MENU / TRASH | Doom menu |
| PLAY | exit the module |
| PICSTYLE | run (one-shot) |

There is no sound and no config file support.  Savegames are written to
`ML/DOOM/doomsavN.dsg` through the card FIO layer.

# Savegames

Doom's save menu writes slot files directly to `ML/DOOM/doomsavN.dsg`; the
load menu reads them back through FIO.  There is no temp-file/rename step
because the rename fallback would need a large `fio_malloc` in playback.  If
a card write fails, the game reports `Save failed` in-game and keeps running.

Delete `ML/DOOM/doomsav*.dsg` when changing the WAD.  The earlier 1.3-demo
WAD produced bogus save slots from the misparsed demo commands; those files
do not belong to the 1.9 WAD.

# One run per boot

doomgeneric keeps a large amount of global state and does not support a
clean reinitialisation.  After the first game the menu reports `finished`
and refuses to start again; reboot the camera (or reload the module) to
play again.

# Memory

- WAD: preloaded with `fio_malloc` (shoot pool), served through
  `CACHEABLE()`; no per-lump card reads.
- Zone: `Zone MB` (default 6 MiB), passed to doomgeneric as `-mb`.
- Module: about 286 KB text, 60 KB data, 37 KB BSS (about 384 KB in the TCC
  relocate block).
- The display test showed that the playback surface is stable for 20 s
  with no Canon writes.  Both descriptors are written every frame because
  the playback view can be scanning either one; descriptor 1 is rendered
  directly and copied into descriptor 0.

If the camera fails to load the module set, remove `doom.mo`.  The
`doomtest` module's `DOOMTEST_BIG_BSS` build is the stress test for the
relocate block.

# Known bring-up risks

- The playback descriptor table must become valid after entering playback.
  The presenter polls both slots for up to about 2 seconds; if neither is
  valid, the module reports `Doom error 4` on screen and exits playback.
- Errors are shown on screen for 5 seconds and written to `B:/DOOM.LOG`
  (fallback `ML/LOGS/doom.log`).  `Games -> Doom -> Status` shows the last
  error code and the captured engine message.
- Error codes: 1 menu did not close, 2 playback not reached, 3 WAD not
  found/read, 4 display descriptor invalid, 5 zone allocation failed; the
  second number is the engine's `longjmp` code (`-1` for `I_Error`).
- The engine's startup expects a valid IWAD.  A PWAD, Heretic/Hexen WAD or
  a corrupt file will stop at `I_Error`; the module logs to the DryOS debug
  log and exits playback.
- Doom's status bar still uses the original 320-pixel layout; at 360 pixels
  the edges may not be pixel-perfect.
- The first hardware run is the real test for the engine's frame rate.  The
  presenter is the `-O2`, 32-bit-store version from the Phase 0 module.

# Engine

`doomgeneric` is vendored under `doomgeneric/` (GPLv2; see
`doomgeneric/LICENSE.doomgeneric`).  CMAP256 (8-bit) is enabled, the
screen is 360x240, sound is disabled, and the WAD file layer is replaced by
`w_file_mem.c`.  ML's allocator is used for engine `malloc`/`free` through
a force-included `mem.h` shim; the missing libc calls are in `dg_shims.c`.

The Doom source and WAD are not part of this repository's license; the WAD
is user-supplied.

:Author: Gustavo Iñiguez Goya
:License: GPLv2
:Summary: Doom (doomgeneric) on the 450D playback YUV surface.
