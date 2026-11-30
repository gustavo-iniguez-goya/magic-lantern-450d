# 450D TODO/FIXME inventory under `src/`

Status: **analysis complete; 15 of the 18 live markers fixed in tree on
2026-11-26/27 (`make 450D` clean); 3 remain open.**  See `FIX_QUEUE.md` for
current progress and the hardware checks still pending.  Item 1 now uses the
measured five-stop DR curve; its on-camera measurement path is closed on this
body (no LV raw consumer), see `../LV_RAW_CAPTURE.md`.

Scope: every `TODO`, `FIXME`, `ToDo` and `\todo` comment marker under `src/`,
and a per-marker decision on whether it reaches the 450D build and whether the
code path is reachable on this body.

Tracking:

- `FIX_QUEUE.md` - the 18 markers that are live on this port.  Check items off
  there as they are fixed.
- `DEAD_ON_450D.md` - the 37 markers that are compiled into `autoexec.bin` but
  cannot run on the 450D because of an `#ifdef` guard, a disabled feature, or a
  dedicated 450D branch.

## 1. Headline numbers

| Bucket | Count |
|---|---|
| TODO/FIXME/ToDo markers under `src/` | **106** |
| in files linked into the 450D autoexec | 88 |
| - live on this port (fix queue) | **18** |
| - compiled but cosmetic / refactor / dev-tool only | 33 |
| - compiled but dead on this port | **37** |
| in source files excluded from the 450D build | 16 |
| in makefiles | 2 |

`XXX` markers, the stale `src/*(2).c` duplicates and `src/Doxyfile` are
excluded; see Appendix C.

The short answer: **18 of 106 affect this port; about 13 of those have a
user-visible effect.**  The other 88 are dead here, cosmetic, or not built.

## 2. Method

1. Marker regex (case-insensitive `TODO`, `FIXME`, `ToDo`, `\todo`, lower-case
   `todo`/`fixme` as whole words) over `*.c`, `*.h`, `*.S`, `Makefile*` under
   `src/`.
2. Build gate: a marker is "compiled" if `platform/450D.110/<name>.o` exists
   for its source file.  Headers are compiled if a built object consumes them.
   `platform/450D.110/location.map` was used to confirm the conditionally built
   objects that are actually linked (`console.o`, `tcc-glue.o`, `module.o`,
   `dm-spy.o`, `dm-spy-extra.o`).
3. Reachability: the enclosing `#if`/`#ifdef` chain was read for each marker,
   then checked against `platform/450D.110/internals.h`,
   `platform/450D.110/features.h` and `Makefile.user`.  `all_features.h` is
   **not** included by this port (only `features.h` is, via
   `src/config-defines.h`), so features that exist only there (for example
   `FEATURE_RAW_HISTOGRAM`, `FEATURE_MOTION_DETECT`, `FEATURE_FPS_OVERRIDE`)
   are not defined here.
4. Build overrides that matter: `ML_BOOT_HACK_OBJ=n`, `ML_BITRATE_OBJ=n`,
   `ML_AUDIO_OBJ=n`, `ML_PICSTYLE_AUTO=n` in
   `platform/450D.110/Makefile.setup.default`.
5. Cross-checks against `docs/PITFALLS.md` (1.5 CBRs, 15.5 ROM patch reach),
   `docs/HARDWARE.md` (8 KB 4-way cache, memory map) and
   `docs/investigations/memcheck-leak-bug/README.md`.

## 3. Reproduce the inventory

```sh
grep -rnE '(TODO|FIXME|ToDo|\\todo|\btodo\b|\bfixme\b)' src/ \
  --include='*.c' --include='*.h' --include='*.S' --include='Makefile*' \
  | grep -v '(2)\.' | grep -v Doxyfile
```

That prints 106 lines on this tree.  To split by build gate:

```sh
for f in $(grep -rlE '(TODO|FIXME|ToDo|\\todo|\btodo\b|\bfixme\b)' src/ \
  --include='*.c' --include='*.h' --include='Makefile*' \
  | grep -v '(2)\.' | grep -v Doxyfile); do
    n=$(basename "$f"); n=${n%.*}
    case "$n" in *.h) echo "header $f" ;; esac
    [ -f "platform/450D.110/$n.o" ] && echo "built  $f" || echo "absent $f"
done
```

## 4. Suggested order for this port

1. Small, low-risk fixes first: `raw.c:412`, `lens.c:2899`, `lens.c:1422`,
   `menu.c:1308`, `ml-cbr.c:229`, `tcc-glue.c:37`, `imath.c:33`.
2. Plan work: `patch.c:911` (core trampoline; removes the module-placement
   crash class of PITFALLS 15.5), `menu.c:400` (dynamic module entries),
   `patch.c:183` (patch registry).
3. Leave as documented workarounds: `mem.c:1670`, and the generic half of
   `focus.c:5` (the 450D path is already open-loop in `lens.c`).
4. Do not touch the 37 dead markers from a port-only branch.  They are
   other-camera code; changing them adds risk with no 450D benefit.

## 5. Port-specific findings worth remembering

Several shared TODOs are already neutralised locally, or the local code takes a
different branch:

- `menu.c:2321` - the 450D branch truncates long help lines instead of using
  the crashing justified renderer.  The TODO is in the `#else`, dead here.
- `focus.c:5` - `PROP_LV_FOCUS_DONE` is unreliable on this body;
  `lens.c:604-627` already uses an open-loop drive plus settle delay under
  `#ifdef CONFIG_450D`.
- `shoot.c:3238` - the `PROP_SHUTTER_AUTO` request is in the `#else` of
  `#ifdef CONFIG_450D`; this port uses `lens_set_bulb_shutter_450d()`.
- `shoot.c:1790` - explicitly `#ifndef CONFIG_450D`.
- `screenshot.c:64/334` - the 450D has no HDMI; output is 720x480, which is
  the packed 4-bit BMP surface.
- `debug.c:95` - only `CONFIG_7D`; the 450D uses `LEDON`/`LEDOFF`.
- `cache_hacks.h:44` and `dm-spy-extra.c:627` - the hardcoded 8 KB / 4-way
  values and the `0x7E0` index mask are **correct** for this ARM926EJ-S
  (HARDWARE.md section 3).  Portability notes, not bugs.

## 6. Raw DR calibration (item 1)

The compiled 450D curve is measured from CR2 stills, five full stops
(ISO 100..1600): `1064, 1059, 1046, 1019, 974` (EV x100).  It is no longer the
40D copy.  Per-ISO overrides live in the config for the 13 valid values from
`canon_450d_iso_raw` (lens.c):

`raw.dr.100`, `raw.dr.125`, `raw.dr.160`, `raw.dr.200`, `raw.dr.250`,
`raw.dr.320`, `raw.dr.400`, `raw.dr.500`, `raw.dr.640`, `raw.dr.800`,
`raw.dr.1000`, `raw.dr.1250`, `raw.dr.1600`

Values are EV x100; 0 means the compiled value.  `get_dxo_dynamic_range()` uses
an exact 1/3-stop value when present, otherwise the whole-stop value with the
usual correction, otherwise the compiled curve.

`Debug -> Raw DR` provides:

- one editable entry per valid ISO, for manually supplied values;
- `Measure now` - retained as a diagnostic.  It reads the fixed ISO directly
  from `PROP_ISO`, requests raw LV if no module has it, scans the EDMAC
  channels and stores a value for the exact current ISO.  **On the 450D it
  cannot produce a value**: the firmware has no LV raw consumer, so the
  request never arms a channel (see
  `../LV_RAW_CAPTURE.md`).  It will report `raw params not ready` or
  `black stdev 0`.  Auto ISO is refused with `set a fixed ISO (Auto ISO)`.

The direct `PROP_ISO` read is needed because `lens_info.raw_iso` stays 0 in
LiveView while Canon's LV AE owns `CONTROL_BV`.  Expo Override should be off
or set to the same ISO as the still exposure.

Diagnostics: `Measure now` writes `[RAW]` lines to `BOOT.LOG` when
`Debug -> Boot log` is on, and to the dedicated ML trace when
`Debug -> DebugMsg Log` is on (`Debug -> Dump ML trace` ->
`ML/LOGS/ml_trace.log`; the live task also snapshots
`ML/LOGS/ml_trace_live.log` every 5 s).  The trace includes the
`lv_save_raw(1)` return value, the `RAW_LV_EDMAC` state and a scan of EDMAC
channels 0..15 (`[RAW] edmac ch=...`).  The `Measure now` menu line shows the
short reason.  Note that the ML trace is a no-op unless `DebugMsg Log` is
enabled; `BOOT.LOG` is the simpler target for one-off measurements.

On the 450D, EDMAC/ENGIO register reads use direct `MEM` (`RAW_REG_READ` /
`EDMAC_READ`) because `shamem_read()` is a stub returning 0
(`platform/450D.110/dummy.c`).  This also makes `Debug -> Show EDMAC` useful
on this port.

The quality gate reads `PROP_PIC_QUALITY2` (0x30), where this body stores the
RAW bits (`0x03060000` RAW, `0x03070000` RAW+JPEG); `pic_quality` (0x2F) only
remembers the JPEG size.  A `size_b` of 0 while the buffer is nonzero means the
raw descriptor is not armed, which is the normal result on this body.

The `raw.dr.*` values persist in `ML/SETTINGS/magic.cfg` like any other config
variable and override the compiled curve.  They are only needed to tune an
individual ISO or to fill the eight 1/3-stop codes (the compiled table has
whole stops only).  Measure with `../lv_raw_dr_measure.py` (procedure in
`../LV_RAW_CAPTURE.md`, section 9); `0` keeps the compiled value.

## Appendix A - compiled but cosmetic (33)

These are reachable in principle but are code-move/rename comments, duplicate
code, developer-tool polish, or magic numbers.  No functional change is
expected on the 450D.

Declarations / fields / file moves (24):

| Marker | Comment |
|---|---|
| `src/asm.c:3` | make it a module |
| `src/battery.h:21` | refactor with callbacks |
| `src/bmp.h:571` | move palette function to palette.c/h |
| `src/dryos.h:196` | move `str_make_lowercase` |
| `src/dryos.h:242` | move timing calls to a separate file |
| `src/fio-ml.h:117` | use just one `FIO_GetFileSize` |
| `src/fps.h:3` | get rid of old `fps.c`, rename `fps-engio.c` |
| `src/gui-common.h:243` | refactor handlers with CBRs |
| `src/hdr.h:5` | rename to `hdr-video.c/h` |
| `src/lens.h:72` | move `raw_picstyle` out |
| `src/lens.h:78` | move DOF field near other DOF fields |
| `src/lens.h:262` | move ISO tables into `lens.c` |
| `src/lens.h:387` | ask Guillermo about analog ISO |
| `src/lens.h:426` | move AF button to `cfn.h` |
| `src/picstyle.h:7` | move getters to `picstyle.c` |
| `src/powersave.c:91` | move display on/off here |
| `src/powersave.c:239` | name the -10/-11 focus reasons |
| `src/shoot.h:50` | move `set_lv_zoom` |
| `src/shoot.h:53` | move playback helpers |
| `src/shoot.h:90` | move `get_shootmode_name` |
| `src/zebra.h:58` | move arrow-key helpers |
| `src/zebra.h:61` | move idle helpers to `powersave.c` |
| `src/zebra.c:49` | move battery include |
| `src/raw.c:1606` | move `raw_pixblock` macros to `raw.h` |

Refactor / duplicate code / diagnostics (5):

| Marker | Comment |
|---|---|
| `src/debug.c:375` | first raw frames corrupt, fix in raw backend (dump action) |
| `src/debug.c:2272` | move `_redraw_do` to `gui-common.c` |
| `src/patch.c:1062` | common code with `patch_update` |
| `src/chdk-dng.c:5` | make platform independent, move to modules |
| `src/cache_hacks.h:44` | 5D3 index bits note (8 KB is correct here) |

Developer-tool polish (4):

| Marker | Comment |
|---|---|
| `src/dm-spy.c:313` | check class names for printable characters |
| `src/dm-spy-extra.c:7` | move to module, import patched addresses |
| `src/dm-spy-extra.c:321` | guess names for RAM functions too |
| `src/dm-spy-extra.c:627` | hardcoded cache masks (`0x7E0` correct here) |

## Appendix B - not built for the 450D (16 + 2 makefiles)

Source files excluded by the platform setup or by `CONFIG_*`:

| File | Markers | Why absent |
|---|---|---|
| `src/audio-common.c` | 2 | `ML_AUDIO_OBJ=n`; no audio on this body |
| `src/bitrate-6d.c` | 1 | `ML_BITRATE_OBJ=n`; 6D only |
| `src/boot-hack.c` | 1 | `ML_BOOT_HACK_OBJ=n` |
| `src/gdb.c` | 1 | `CONFIG_GDB` not set |
| `src/installer.c` | 1 | installer profile only |
| `src/patch-simple.c` | 1 | `patch.c` is used instead |
| `src/ptp-ml.c` | 3 | `CONFIG_PTP*` off |
| `src/qemu-util.c` | 3 | `CONFIG_QEMU` off |
| `src/tcc-gui.c` | 1 | TUI variant not built; `tcc-glue.c` is |
| `src/video_hacks.c` | 1 | `FEATURE_VIDEO_HACKS` not defined |
| `src/zebra-5dc.c` | 1 | `zebra.c` is used instead |

Makefiles:

- `src/Makefile.src:345` - "better place for this include", cosmetic build
  organisation.
- `src/Makefile.src.config:9` - dietlibc with `-fPIC`; `CONFIG_PIC` is not set
  for the 450D.

## Appendix C - markers not counted

- `XXX` (6 real markers): `src/ptp.c:10,18`, `src/ptp-chdk.c:235,259,562`
  (none built here) and `src/raw.c:2006` (built; error message placement, not
  a functional issue).  `xxx` loop variables and `xxxx` format strings in
  `rbf_font.c`/`tweaks.c` are false positives.
- `HACK` text: almost all matches are identifier names (`cache_hacks`,
  `boot-hack`, `CONFIG_*_HACK`), not comment markers.
- `src/exmem(2).c`, `src/mem(2).c`, `src/ml-cbr(2).h`,
  `src/rbf_font(2).c`: stale duplicates, not referenced by any makefile.
