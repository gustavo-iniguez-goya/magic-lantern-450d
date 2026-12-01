# nightcap porting guide

Status: this implementation targets the Canon EOS 450D, firmware 1.1.0
(platform `450D.110`).  It is not a generic Magic Lantern module.  This document lists
what is camera-specific, why it is there, and what has to change for another
port.

The 450D design background is in `platform/450D.110/docs/PITFALLS.md`:

- section 6.1 - do not run a background half-shutter/SW1 sequence;
- section 6.7 - there is no usable AE meter value; use Av's computed Tv/ISO;
- section 16.3 - `CBR_INTERVALOMETER` fires once per iteration, not per file;
- section 17.6 - this module.

Read those before porting.  The rules are 450D-specific and may not apply to
another body.

## 1. What the module assumes

The control loop is built on the 450D's exposure model:

- In M mode there is no usable AE meter through `PROP_AE`, `PROP_BV` or
  `PROP_LV_BV` on this body.
- In Av + Auto ISO, Canon meters normally.  `PROP_SHUTTER_AUTO` and
  `PROP_ISO_AUTO` carry the computed exposure, but only reliably after a
  half-shutter press.
- `lens_info.raw_shutter` follows the computed Av Tv; `lens_info.raw_iso` is 0
  while ISO is Auto.
- `lens_info.raw_iso_auto` can be 0 at `CBR_INTERVALOMETER` time.  This is why
  the module does a fresh Av half-shutter meter and, if that fails, assumes
  ISO 1600 to enforce the cap.
- Switching Av <-> M with `set_shooting_mode()` works and keeps the
  intervalometer running.
- `lens_set_rawshutter()`, `lens_set_rawiso()` and `lens_set_rawaperture()`
  are real writes on this port, not stubs.
- The shutter cap is enforced by switching to M, writing the cap Tv, and
  raising ISO to preserve the scene EV.
- ISO 1600 is the ceiling.

If any of these is false on the target body, do not just copy the module.
Change the metering strategy first, then the exposure math.

## 2. Build define

`modules/nightcap/Makefile` contains:

```make
MODULE_CFLAGS += -DCONFIG_450D
```

Module builds do not inherit the core model define; this is the accepted
pattern on this port (`ps_post`, `pic_view`, `file_man` do the same).

What it changes in this module:

- `NC_MAX_ISO_RAW` becomes `104` (ISO 1600) instead of `MAX_ISO` (`128`, a
  generic raw-ISO upper bound, ISO 12800 through `raw2iso()`).  Without it the
  Auto aperture loop compares against the wrong limit and never opens the lens
  before the ISO clamp.
- `lens.h` exposes the 450D declarations: `round_450d_iso()`,
  `round_450d_shutter()`, `is_450d_known_shutter()`, etc.

For another port:

- use that port's `CONFIG_*` define if the source/header needs it;
- never define `CONFIG_450D` outside the 450D port;
- if the port does not need a model define, remove `MODULE_CFLAGS`;
- verify the result in the object file.  The 450D build must clamp at 104:

```sh
arm-none-eabi-objdump -dr nightcap.o | grep '#104'
```

## 3. Code map

| Item | 450D-specific part | Porting action |
|---|---|---|
| `NC_MAX_ISO_RAW` / `NC_MIN_ISO_RAW` | 104 / 72 (ISO 1600 / 100) | replace with the target raw ISO range; `MAX_ISO` is only a generic upper bound, not necessarily a valid raw code |
| `nc_tv_labels[]` | Canon 450D 1/3-stop Tv labels, 52 entries | replace with the target's Tv list, or generate labels from `lens_format_shutter()` |
| `nc_build_shutter_choices()` | enumerates `round_450d_shutter()` fixed points | use the target's shutter rounder/table |
| `nc_cap_index_for_raw()` | `round_450d_shutter()` | use the target's shutter rounder |
| `nc_cap_raw()` / `nc_cap_index` | index into the 450D table | new index table per port; do not reuse the saved index across tables |
| `nc_read_meter()` | `PROP_SHUTTER_AUTO`, `PROP_ISO`, `PROP_ISO_AUTO` | verify the properties exist and update; otherwise use a real meter |
| `nc_meter_av()` | fake half-shutter and `PROP_*_AUTO` | verify the half-shutter path; do not run it as a background SW1 sequence |
| `nc_set_m()` | `round_450d_iso()`, `NC_MAX_ISO_RAW`, `lens_set_*` | use the target's raw ISO rounder and range; verify the writes |
| `nc_decide_av()` | raw Tv comparison (`tv >= cap` means at/below cap) | valid while larger raw Tv means shorter exposure, as on Canon ports |
| `nc_cbr()` | `CBR_INTERVALOMETER` once per iteration | verify the target's intervalometer callback semantics |
| menu parent | `.select = menu_open_submenu` plus an `Enabled` child | keep this shape; without it SET toggles the bool and hides the children |
| `NC_CHILD_MAX_SHUTTER` | index 1 in `nc_menu[0].children` | update if children are reordered |
| `nc_logf()` | `SYM_F_SLASH` / `SYM_1_SLASH` ASCII expansion | adjust if the target font uses different symbols |

## 4. Porting steps

### 4.1 Choose the metering strategy

The module exists because the 450D cannot meter in M.  On another body, first
check whether a real meter is available:

- `PROP_AE`, `PROP_BV`, `PROP_LV_BV` may be usable in M/Tv/Av;
- some ports expose a live exposure meter through another property;
- some bodies support M + Auto ISO, which would remove the Av detour.

If a real meter exists, use it and simplify the state machine.  The Av +
Auto ISO logic below is only a fallback for bodies that behave like the 450D.

If you keep the Av meter path, verify:

- `PROP_SHUTTER_AUTO` and `PROP_ISO_AUTO` become nonzero after a half-press;
- they follow the light and stay at the last metered value;
- `lens_info.raw_shutter` follows `PROP_SHUTTER_AUTO`;
- `PROP_ISO` is 0 while Auto ISO is selected;
- `fake_simple_button(BGMT_PRESS_HALFSHUTTER)` is accepted and does not
  collide with a user shutter press.

### 4.2 ISO range and rounding

`NC_MAX_ISO_RAW` / `NC_MIN_ISO_RAW` are raw ISO codes, not display ISO.  On the
450D the accepted codes are 72, 75, 77, 80, 83, 85, 88, 91, 93, 96, 99, 101,
104 (ISO 100...1600).

For a new port:

- find the target's raw ISO table (`src/lens.h`, `src/lens.c`,
  `platform/<CAM>/consts.h`, and the port's PITFALLS document);
- replace the min/max constants;
- replace `round_450d_iso()` with the target's raw-ISO rounder.  The generic
  `is_round_iso()` takes a display ISO, not a raw code, so it is not a drop-in
  replacement;
- keep the clamp.  The computed ISO can exceed the target range, and the
  fallback deliberately clamps instead of failing.

### 4.3 Tv list and Max shutter picker

The picker is built from the core 450D Tv table.  `round_450d_shutter()` maps
any raw value to the nearest allowed one, so enumerating its fixed points
yields the exact allowed list.  The 52 labels in `nc_tv_labels[]` are Canon's
1/3-stop sequence; the core `values_shutter` formatter repeats/offsets a few
long-exposure entries, which is why the labels are local to the module.

For a new port:

- if the port has a reliable shutter table/rounder, enumerate that and use
  `lens_format_shutter()` for labels;
- if the port uses the generic `round_shutter()`/`expo_value_rounding_ok()`
  model, generate the list from the port's own accepted values;
- if there is no table, either provide a small fixed list of practical caps
  (for example 1/30...30 s) or a numeric seconds entry;
- do not reuse `nightcap.cap_idx` across different tables.  The stored value
  is an index, so a different table silently selects a different shutter.
  Introduce a new config key or reset the index on the first run of the new
  port.

The menu wiring is easy to get wrong: `Max shutter` is a `.choices` pickbox,
and its `.max`/`.choices` fields are filled in `nc_init()` **before**
`menu_add()`.  If you reorder the children, update
`NC_CHILD_MAX_SHUTTER`.

### 4.4 Exposure math

`nc_iso_for()` uses the generic APEX10 helpers:

```c
ev = APEX10_RAW2TV(tv) + APEX10_RAW2AV(av) - APEX10_RAW2SV(iso);
sv = APEX10_RAW2TV(tv_cap) + APEX10_RAW2AV(av_target) - ev;
iso_target = APEX10_SV2RAW(sv);
```

This is generic as long as the port uses the same 1/8-EV raw exposure units.
Verify the raw AV/TV/SV macros for the target.  The comparison in
`nc_decide_av()` assumes larger raw Tv means a faster shutter, which is true
on Canon ports.

### 4.5 Property writes

Verify that these are real on the target:

- `lens_set_rawshutter()`
- `lens_set_rawiso()`
- `lens_set_rawaperture()`

On ports where `CONFIG_PROP_REQUEST_CHANGE` is disabled and the direct helper
is missing, these can be silent no-ops.  The 450D added direct
`_prop_request_change()` helpers; a new port needs the equivalent.  Check the
return value and the property readback in the log.

### 4.6 Mode switching

`nc_set_m()` and `nc_decide_av()` call `set_shooting_mode()`.  On the 450D it
writes `PROP_SHOOTING_MODE` directly and sets `ml_changing_shooting_mode` so
the property handler does not stop the intervalometer.  Other ports use
`prop_request_change_wait()`.

For a new port, verify:

- Av <-> M switching actually changes the mode property;
- the intervalometer is not stopped by the mode change;
- the mode change does not close the Canon menu or freeze the GUI;
- a 200-500 ms settle is enough before the next write.

### 4.7 Config migration

Config keys:

| Key | Meaning |
|---|---|
| `nightcap.enabled` | master switch |
| `nightcap.cap` | legacy cap in seconds, used only once for migration |
| `nightcap.cap_idx` | index into the port's Tv table |
| `nightcap.auto_av` | open the aperture before raising ISO |
| `nightcap.remeter` | M-mode remeter period in shots (0 = off) |
| `nightcap.log` | write the card log |

`nc_init()` migrates `nightcap.cap` (seconds) through `shutter_ms_to_raw()`
and `round_450d_shutter()`.  On a new port, replace that migration with the
port's rounder, or force a reset and start from a documented default.

### 4.8 Menu

The parent must be:

```c
.name = "Night cap",
.priv = &nc_enabled,
.select = menu_open_submenu,
.max = 1,
.children = { { "Enabled", ... }, { "Max shutter", ... }, ... }
```

Without `.select = menu_open_submenu`, SET toggles the parent bool and the
children are unreachable.  This is not a 450D-only detail; it is how the ML
menu engine works.  The `Enabled` child is the actual ON/OFF switch; the
parent keeps `.priv`/`.max`/`.update` only so the Intervalometer list can show
the current state.

### 4.9 Logging

`nc_logf()` is fully gated by `nightcap.log`.  When logging is OFF it does not
`printf` and does not touch the card.  The card path is
`<card>:/ML/LOGS/NIGHTCAP.LOG`.

`nc_ascii_copy()` expands the Canon font glyphs `SYM_1_SLASH` (0x82) and
`SYM_F_SLASH` (0x81) to ASCII `1/` and `f/`.  If the target font or formatter
uses different bytes, update that function.  The log is meant to stay plain
ASCII.

## 5. What not to copy blindly

- `NC_MAX_ISO_RAW 104` - valid for the 450D only.
- `nc_tv_labels[]` - the exact Canon 450D 1/3-stop sequence.
- `round_450d_iso()` / `round_450d_shutter()` - 450D-only symbols.
- The assumption that `PROP_ISO` is 0 in Auto ISO.
- The assumption that `PROP_ISO_AUTO` only updates after a half-press.
- The direct `PROP_SHOOTING_MODE` path in `set_shooting_mode()`.
- `nightcap.cap_idx` - an index is only meaningful with the same Tv table.

## 6. Known behaviour and limits

- `CBR_INTERVALOMETER` runs once per interval iteration, not once per frame.
  Bursts (`pics_to_take_at_once > 1`) and crazy mode (`dt == 0`) are not
  covered per frame.
- The first shot uses the current Av settings and can already be over the cap.
- The module changes the shooting mode and, with Auto aperture, the aperture.
  This changes the user's settings and depth of field.
- The remeter path blocks in the shoot task: up to ~2 s waiting for display
  idle, then 800 ms with the fake half-shutter held.  This delays the next
  interval shot.
- The half-shutter can trigger autofocus.  Use manual focus for a stable
  timelapse.
- If ISO cannot be read, the module assumes ISO 1600.  That caps the shutter
  but can underexpose or overexpose if the scene was not actually at maximum
  Auto ISO.
- ISO 50 and ISO 3200 are not usable manual ISO values on the 450D; do not
  add them to the range.
- The module writes only runtime properties; it does not change persistent
  Canon settings.

## 7. Test checklist for a new port

- [ ] `make -C modules/nightcap` prints `Will load on: <camera>`.
- [ ] No unexpected 64-bit divide helpers; `__aeabi_idivmod` only from the
      once-per-shot remeter `%`.
- [ ] `Night cap` -> SET opens the submenu, not the bool toggle.
- [ ] `Max shutter` -> SET opens the Tv list; the value survives a reboot.
- [ ] `Log` OFF stops new `NIGHTCAP.LOG` writes.
- [ ] Dark scene, Av + Auto ISO: the first long shot is followed by a capped
      M shot; check the EXIF exposure time.
- [ ] The log shows the meter source: `meter: props ...`, or
      `decide: ISO unknown; capping with assumed ISO ...`.
- [ ] Light returns and `Remeter every` switches back to Av.
- [ ] `Auto aperture` opens the lens only when ISO would exceed the target
      maximum.
- [ ] No freeze or GUI hang from the half-shutter remeter.
- [ ] `Auto aperture` off keeps the chosen aperture fixed.

## 8. Useful generic pieces

The following are not 450D-specific and can be reused as-is:

- `nc_logf()` / `nc_ascii_copy()` (adjust glyph bytes if needed);
- `nc_read_prop()` (uses `prop_get_value()`);
- `nc_iso_for()` (APEX10 math);
- `nc_decide_av()` / `nc_cbr()` state machine, once the meter and Tv helpers
  are adapted;
- the menu layout and the submenu/pickbox pattern;
- the `nightcap.log` gating.
