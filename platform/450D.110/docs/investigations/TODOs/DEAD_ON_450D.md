# TODO/FIXME markers that are dead on the 450D (37)

Status: **reference list.**  None of these need action on this port.  They are
compiled into `autoexec.bin` for some files, but the enclosing guard, the
platform feature set, or a dedicated 450D branch means the marked code cannot
run here.

Companion files: `README.md` (inventory) and `FIX_QUEUE.md` (the 18 live
items).

How each decision was made:

- `platform/450D.110/internals.h` and `features.h` define what this build has.
  `all_features.h` is not included on this port; `src/config-defines.h`
  includes only the platform `features.h`.
- The enclosing `#if`/`#ifdef` chain was read for every marker.
- `platform/450D.110/location.map` confirms which objects are linked.

Counts: 15 other-camera guards + 3 dedicated 450D branches + 3
hardware-absent + 14 disabled-feature + 2 unused constants = **37**.

## A. Other-camera code behind `#ifdef` (15)

| Marker | Comment | Why dead here |
|---|---|---|
| `src/raw.c:326` | `TODO: Check 700D/100D` | `#if defined(CONFIG_650D) \|\| CONFIG_EOSM \|\| CONFIG_700D \|\| CONFIG_100D` |
| `src/raw.c:407` | `TODO: FIXME: correct values` | `#ifdef CONFIG_40D` |
| `src/raw.c:594` | `#warning FIXME: 1080p or 720p values` | `#ifdef CONFIG_500D` |
| `src/raw.c:600` | `#warning FIXME: 720p/crop values` | `#if defined(CONFIG_550D) \|\| CONFIG_600D` |
| `src/raw.c:620` | `#warning FIXME: 720p/crop values` | `#if defined(CONFIG_650D) \|\| CONFIG_EOSM \|\| CONFIG_100D` |
| `src/raw.c:635` | `#warning FIXME: 720p/crop values` | `#ifdef CONFIG_7D` |
| `src/raw.c:1913` | `todo: enqueue in a vsync hook` | `#if defined(CONFIG_5D2) \|\| CONFIG_50D \|\| CONFIG_500D` |
| `src/shoot.c:526` | `TODO: update bitrate.c to use this` | `#if defined(CONFIG_5D3) \|\| CONFIG_6D` |
| `src/debug.c:95` | `TODO: card LED 0x838C00` | `#if defined(CONFIG_7D)` |
| `src/fps-engio.c:226` | `todo` on `FPS_TIMER_A_MIN` | `#elif defined(CONFIG_7D)` |
| `src/vram.c:373` | `TODO: 650D/6D/EOSM used to have this` | `#elif defined(CONFIG_500D) \|\| CONFIG_7D` |
| `src/fw-signature.h:38` | `TODO: multiple 100D.100` | 100D signature; 450D uses `SIG_450D_110` |
| `src/zebra.c:3640` | `fixme: ugly hack` (`busy_vsync`) | `#if defined(CONFIG_5D2) \|\| CONFIG_EOSM \|\| CONFIG_50D` |
| `src/tweaks.c:3818` | `todo: cleanup this mess` | `#else` of `#ifndef CONFIG_5DC`, i.e. the 5DC block |
| `src/dm-spy-extra.c:90` | `fixme: first call may be missed` | `#ifdef CONFIG_5D3_123` |

The four `#warning FIXME` lines in `raw.c` are compiler warnings for other
models; they are not evaluated in this build.

## B. 450D has its own branch (3)

| Marker | Comment | Why dead here |
|---|---|---|
| `src/shoot.c:1790` | `fixme: these don't work well` | inside `#ifndef CONFIG_450D` (analog ISO toggle) |
| `src/shoot.c:3238` | `todo: is this really needed?` | inside `#else` of `#ifdef CONFIG_450D`; the 450D path calls `lens_set_bulb_shutter_450d()` |
| `src/menu.c:2321` | `TODO: detect if squeezing fails` | inside `#else` of the `#if defined(CONFIG_450D)` truncation branch; this port already truncates instead of squeezing |

`menu.c:2306` is the clearest example of a shared TODO already solved locally:
the 450D branch exists because justified rendering crashes this font backend.

## C. Hardware absent on this body (3)

| Marker | Comment | Why dead here |
|---|---|---|
| `src/screenshot.c:64` | `todo: support HDMI resolutions?` | 450D has no HDMI output; screenshot is 720x480 by design |
| `src/screenshot.c:334` | same, in the 450D packed-BMP path | same |
| `src/fio-ml.c:222` | `maybe todo: which card is bootable` | 450D has one SD slot; no CF/SD choice |

## D. Feature not enabled on this port (14)

| Marker | Comment | Guard / feature |
|---|---|---|
| `src/hdr.c:19` | `todo: refactor with a real menu` | `#ifdef CONFIG_FRAME_SHUTTER_OVERRIDE`; off in `internals.h` |
| `src/hdr.c:192` | `todo: refactor with CBR` | `#ifdef FEATURE_SHUTTER_FINE_TUNING`, needs the same override |
| `src/hdr.c:201` | `todo: refactor with CBR` | `#ifdef FEATURE_GRADUAL_EXPOSURE`, needs `CONFIG_FRAME_ISO_OVERRIDE` |
| `src/hdr.c:240` | `ToDo: one-frame shutter delay on 5D3` | `#ifdef FEATURE_HDR_EXTENDED` |
| `src/lens.c:1115` | `todo: refactor with callbacks` | inside `#ifdef FEATURE_MOVIE_LOGGING`; not defined here |
| `src/lens.c:3008` | `todo: icon?` | `if (is_movie_mode())`; the 450D does not define `CONFIG_MOVIE` |
| `src/shoot.c:6562` | `TODO: spot yuv of target box` | `#ifdef FEATURE_MOTION_DETECT`; not defined here |
| `src/shoot.c:6780` | `TODO: fix in remote_shot` | `#ifdef FEATURE_AUDIO_REMOTE_SHOT`; not defined here and no audio control on this body |
| `src/flexinfo.c:1963` | `ToDo: make defineable` | `features.h` has `#undef FEATURE_FLEXINFO` |
| `src/flexinfo.c:2025` | `ToDo: make defineable` | same |
| `src/bmp.h:558` | `todo: define a structure` (palette) | inside `#ifndef CONFIG_VXWORKS`; `CONFIG_VXWORKS` is defined |
| `src/bmp.h:588` | `todo: remove and refactor display filters` | `FEATURE_ANAMORPHIC_PREVIEW`; `CONFIG_DISPLAY_FILTERS` is off |
| `src/lv-img-engio.c:746` | `fixme: small race condition` | inside the `is_movie_mode()` branch |
| `src/gui-common.c:251` | `FIXME: statically coded for 1100D` | `#ifdef CONFIG_MENU_WITH_AV`; not defined |

Note that `hdr.c` is built and `FEATURE_HDR_BRACKETING` is enabled, but these
four markers are in the HDR-video / frame-override sections, which are not.

## E. Unused constants (2)

| Marker | Comment | Why dead here |
|---|---|---|
| `src/property.h:71` | `TODO: model-specific or bit operation` | `AF_MODE_AI_FOCUS` is not referenced anywhere in `src/` or `modules/` |
| `src/property.h:72` | `TODO: model-specific or bit operation` | `AF_MODE_AI_SERVO` is not referenced anywhere |

## Related but not counted

- `src/raw.c:2006` is an `XXX` (error message placement), not a TODO/FIXME.
  It is the only built `XXX`; the other five are in the unbuilt PTP files.
- `src/cache_hacks.h:44` and `src/dm-spy-extra.c:627`: hardcoded cache
  geometry.  Both are **correct** for this ARM926EJ-S (8 KB, 4-way, 32 B line
  -> index mask `0x7E0`), so they are in the cosmetic list, not here.
