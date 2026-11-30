doomtest
========

Phase 0 spike for a Doom port on the Canon EOS 450D (platform 450D.110).

The game display target is the playback packed-YUV descriptors used by
`pic_view`, not the 4-bit BMP overlay.  The full descriptor layout and
both-slot write rule are in
`platform/450D.110/docs/PLAYBACK_YUV_DESCRIPTORS.md`.  This module answers
the questions that decide whether a Doom port is practical:

- can a module take over the playback Vram descriptors at `0x30528` and
  update them continuously at 10-20 fps?
- how expensive is the palette-LUT to YUV422 conversion and the cache
  write-back (`clean_d_cache`) per frame?
- does Canon overwrite the playback surface while the game owns it?
- can the camera hold a real 4 MB WAD plus the module while the game runs?
- where does this module's TCC relocate block land?

It does not contain Doom.  It renders a 360x240 8-bit source through a
palette LUT and presents it exactly the way the Doom presenter will:
two source pixels become four output pixels and fill one 6-byte YUV group
(`U, Y0, V, Y1, Y2, Y3`) in a 720x240 buffer, double-height on the display.

# Install

Build:

```sh
export PATH=/home/$HOME/work/tc/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH
make -C modules/doomtest
```

The build prints `Will load on: 450D`.  Install `doomtest.mo` into
`ML/modules/` on the card.  Use `autoexec.bin` and `450D_110.sym` from the
same build (PITFALLS 1.1).

Optional: copy the shareware `DOOM1.WAD` to `ML/DOOM/DOOM1.WAD` to test a
real 4 MB load.  Without it, the load test allocates 4 MB of anonymous
memory instead.

# Procedure

1. Stay in photo mode (not LiveView).
2. Games -> Doom test -> Load WAD / 4 MB.  Wait for the notice, then open
   the menu again and check Memory.  Pool free shows the shoot-pool free and
   largest contiguous block after the load.
3. Optional memory-budget test: set Zone MB, choose Alloc zone, then check
   Memory.  The zone is held until Free zone or module deinit.
4. Games -> Doom test -> Start display test.  The menu closes, the camera
   enters playback, and a full-colour moving pattern appears.
5. Press MENU or PLAY to stop.  The module leaves playback and returns to
   photo mode.
6. The run log is written automatically after the test, once the menu is
   closed.  If you only used Load WAD / 4 MB, open the menu, choose Write
   log, then close the menu.  Results are in `ML/LOGS/DOOMTEST.LOG`.

The on-screen HUD shows live fps, fill/present/clean times, descriptor
changes and the last key.  The menu entries Status, Detail and Memory show
the last run after the test stops.

Error codes in the log and Status: 0 none, 1 the ML menu did not close,
2 playback was lost, 4 no valid Vram descriptor slot, 5 no memory for the
private YUV frame.

# Settings

- Planes: 0 = write both descriptors, 1 = descriptor 1, 2 = descriptor 0.
  0 is the reliable takeover mode.  1 and 2 are diagnostics; a single-slot
  run can be invisible depending on which slot the playback view scans.
- Upload: 0 = convert into each plane, 1 = convert once into a private YUV
  frame and copy to the planes.
- Write path: 0 = raw descriptor base, 1 = cacheable alias plus
  `ml_dma_commit`.
- Fast present: 0 = the original byte-store loop, 1 = 32-bit packed stores
  (four source pixels = 12 bytes).  `dt_display.o` is compiled with `-O2` in
  both cases.
- FPS: target frame rate (5-30).
- Duration: automatic stop (5-60 s).
- Hold test: after about 3 s, freeze one frame for 800 ms and compare
  sampled bytes before and after.  A nonzero difference (or a descriptor
  base change) means Canon touched the surface.
- Zone MB / Alloc zone / Free zone: hold a Doom-like zone allocation while
  the display test runs; Memory shows the remaining shoot-pool free.
- Pool free: query the shoot pool (total and largest contiguous) on demand;
  the load and zone actions query it too.

Measure the combinations that matter: cacheable vs raw, convert-per-plane
vs convert-once, byte vs fast present.  Use `Planes = 0` for a reliable
takeover; single-slot runs are diagnostics.  The previous hardware run
measured 33.5 ms present for both planes, 17.0 ms for one plane, and 29.9 ms
for upload-once with both planes, all at 15.3 fps and stable.  The Doom
presenter uses convert-once plus copy into the second slot.

Known display trap: the playback view can scan either descriptor.  Writing
only descriptor 1 can leave the selected card image on screen; pressing the
half-shutter then switches the scanout and the new image appears.  That is a
single-slot write, not a slow renderer.  Write both slots and call
`ml_dma_commit()` after the frame.

The WAD buffer is allocated with `fio_malloc` (DMA/uncacheable), which is
correct for the one-shot card read but slow for Doom's random lump access.
The port should either load the WAD into a cacheable buffer or access it
through `CACHEABLE()`.  The log records the buffer address and the load time.

# What to report

- Status and Detail after a run: fps, fill/present/clean ms, descriptor
  base changes and the hold-test difference.
- Memory after Load WAD / 4 MB: size, address, load ms and free memory.
- The boot log's `relocate ... size=` line, plus the `code=` address from
  `DOOMTEST.LOG` (tells whether the relocate block is in the small heap
  `0x00xxxxxx` or `shoot_malloc` `0x17xxxxxx`).
- Which combination (planes, upload, write path) is fastest and stable.

# Large module test

The normal build adds about 108 KB (text + data + BSS) to the TCC relocate
block.  If the camera fails to load modules or the boot log shows a relocate
error, remove `doomtest.mo`; do not ship it in the normal module set.

To learn whether a Doom-sized module survives the TCC relocate block,
uncomment the `DOOMTEST_BIG_BSS` line in the Makefile (for example 524288
bytes) and rebuild.  Check the boot log for the `relocate ... size=` line,
the module code address in `DOOMTEST.LOG` (`code=...`) and whether the
camera still boots and opens the ML menus normally.  The big variant is a
deliberate stress test, not something to leave installed.

# Expected code map

- `doomtest.c` - module/menu/task/load logic.
- `dt_display.c` - Vram descriptor access, test pattern, YUV present,
  timing, hold test and HUD.
- `dt_log.c` - RAM log buffer and low-priority card writer.

:Author: Magic Lantern
:License: GPLv2
:Summary: Playback YUV display and memory spike for a Doom port.
