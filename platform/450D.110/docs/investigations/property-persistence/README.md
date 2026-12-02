# Property writes and persistent storage (450D 1.1.0)

Static analysis of the 450D property manager, followed by the on-camera
write tests recorded below.  See `modules/tvprobe/` for the probe actions.

## Summary

`_prop_request_change()` does **not** write NVRAM directly.  It queues a
request to the PropMgr task; the property's handler decides whether the value
is transient, relayed to the MPU, or saved to persistent storage.

Some Canon settings are explicitly saved by the property manager through the
`SaveSlaveProperty` path.  Those are mostly `0x020x` menu/GUI settings, and
they are mapped to storage IDs in the `0x0006xxxx` range.  `PROP_SHUTTER`
(`0x80000005`) and `PROP_DRIVE` (`0x80000003`) are **not** in that table.

The port's warning in `platform/450D.110/internals.h`:

> Properties are persistent (saved in NVRAM) => a mistake can cause permanent
> damage.

is about the persistent GUI-settings class, not about every property.

## Confirmed Tv write (2026-11-12)

`modules/tvprobe` was run on the 450D in M mode.  `PROP_SHUTTER` reports
`len=4`; the starting value was raw 112 (1/125).  Writing raw 120 (1/250) with
Canon's `_prop_request_change()` at `0xFFC353AC` produced:

```text
shutter: prop=80000005 len=4 raw=112 hex=70000000
write:   prop=80000005 raw=120 len=4 ms=4
after:   prop=120 len=4 ms=4 lens_raw=120 lens_ms=4
```

So the direct write is accepted, the property readback changes, and ML's
`lens_info.raw_shutter` follows.  The earlier “AE ignores Tv writes” conclusion
applied to ML's compiled-out `prop_request_change()` wrapper, not to a direct
Canon request.  The captured JPEG EXIF followed A -> B and B -> A in both
directions (1/125 <-> 1/250), so the Tv control path is real.

`PROP_SHUTTER_RANGE` (`0x80000035`) is not available on this body:
`prop_get_value()` returns err 29.

## Confirmed ISO and aperture writes (2026-11-12)

`modules/tvprobe` also tested `PROP_ISO` and `PROP_APERTURE` in M mode.  Both
are 4-byte properties and both use the same Canon request handler as Tv
(`0xFFC37734`), with MPU IDs 7 (ISO) and 6 (Av).

- ISO: raw `72, 75, 77, 80, 83, 85, 88, 91, 93, 96, 99, 101, 104`
  (ISO 100...1600 in 1/3 stops) are accepted; property and
  `lens_info.raw_iso` follow, and EXIF ISO follows.  ISO 250 (raw 83) was
  confirmed in EXIF even though Canon's own ISO menu did not update; see
  PITFALLS 6.5.  Raw 64 (ISO 50) and raw 112 (ISO 3200) are accepted as
  requests but read back as `0` (Auto); they are not manual ISO on this body.
- Aperture: raw 40/48/56/64/72 (f/4...f/16 on the tested 18-270 mm lens) are
  accepted within `raw_aperture_min..raw_aperture_max`; property,
  `lens_info.raw_aperture` and EXIF FNumber follow.

The ISO 1/3-stop labels come from the `IsoDataToString` switch table at ROM1
`0xFF8D35CC` (file offset `0xD35CC`).  The core now uses direct
`prop_change_iso_450d()` / `prop_change_aperture_450d()` helpers, mirroring
the shutter helper.

`PROP_AE` (`0x80000008`) and `PROP_STROBO_AECOMP` (`0x80000009`) also use the
same Canon request handler, with MPU IDs 8 and 9.  Direct
`prop_change_ae_450d()` / `prop_change_flash_ae_450d()` helpers were added so
Advanced Bracket can use AE compensation in non-M modes and flash exposure
compensation.  Those two paths still need a hardware test.

## Confirmed LCD brightness write (2026-12-02)

`PROP_LCD_BRIGHTNESS` (`0x02040000`) is 4 bytes and is a persistent GUI
setting (SaveSlaveProperty `0x0006000c`).  With the Canon/ML menu closed:

```text
Canon menu 1..7  ->  raw 1..7
write same       raw=7 -> 7
write 1          raw=7 -> 1   (panel dims, backlight_level=1)
write 7          raw=1 -> 7   (panel brightens)
restore          raw=7
```

`0x0204000C` (auto level) and `0x0204000D` (brightness mode) return err 29 on
this body, so there is no auto mode to settle first.

This is the **only reviewed `0x020x` write**.  It is exposed through
`prop_change_lcd_brightness_450d()` / `set_backlight_level()`, with the exact
4-byte length and range 1..7.  Because it is persistent, frequent dim/undim
cycles write NVRAM; see PITFALLS 6.8.

## 450D Tv table

The 450D's Tv list is the 1/3-stop set from 1/4000 to 30".  The raw spacing is
not uniform, so `src/lens.c` uses an explicit table:

```c
static const uint8_t canon_450d_shutter_raw[] = {
    152,149,146,144,141,138,136,133,130,128,
    125,122,120,117,114,112,109,106,104,101,
     98, 96, 93, 90, 88, 85, 82, 80, 77, 74,
     72, 69, 66, 64, 61, 58, 56, 53, 50, 48,
     45, 42, 40, 37, 34, 32, 29, 26, 24, 21,
     18, 16
};
```

`Expo -> Shutter` filters to this table.  Values such as 1/350, 1/450, 1/700
or 1/8000 are not in the 450D list and are rounded or refused.  The core
`lens_set_rawshutter()` path uses the same table, so `adv_int` Tv keyframes and
HDR Tv bracketing can now change the shutter.

## Call paths

| Function | Address | Behaviour |
|---|---|---|
| `_prop_request_change` | `0xFFC353AC` | Allocates `len + 8`, copies the caller's data, posts message type 6 to PropMgr. |
| `prop_get_value` | `0xFFC35458` | Posts message type 7, waits for the reply (up to ~1 s), returns a pointer to the live buffer and its real length. |
| `prop_deliver` | `0xFFC35144` | Notifies registered property handlers only; it does **not** change Canon's stored value. |

`_prop_request_change()` does not validate the value range.  PropMgr has its
own checks and logs (`[PROP] Disable RequestChange`, `[PROP] ERROR ILLEGAL
SIZE`, `[PROP] ERROR ILLEGAL PARAM SIZE`).

## Persistent-save path

Strings in the property-manager region:

```text
[PROP] SaveSlaveProperty 0x%lX(%ld)
[PROP] SaveSlaveProperty For DefaultCameraSetting Done
[PROP] SaveSlaveProperty Done ID=0x%lX
[PROP] SAVE_FROM_CUSTOM_MULTICAST Done
[PROP] SAVE_FROM_GREEN_MULTICAST Done
```

The main save loop is in the property-manager code around `0xFFC30200`; the
table is at **`0xFFC30100`**.  It contains 34 `{slave, master}` pairs, 8 bytes
each:

```text
0x02060000 -> 0x00060001
0x02020005 -> 0x0006000f
0x02020006 -> 0x00060010
0x02030004 -> 0x00060011
0x02030005 -> 0x00060012
0x02030003 -> 0x00060017
0x02040007 -> 0x0006000b
0x02040000 -> 0x0006000c
0x02040001 -> 0x0006000d
0x02050006 -> 0x0006001a
0x02070001 -> 0x0006001c
0x02030000 -> 0x0006001f
0x02030001 -> 0x00060020
0x02030002 -> 0x00060021
0x02070000 -> 0x00060022
0x02050005 -> 0x0006001d
0x02050003 -> 0x0006001e
0x02020000 -> 0x00060000
0x02070006 -> 0x00060023
0x80020011 -> 0x00060024
0x02040009 -> 0x00060025
0x0204000b -> 0x00060026
0x02060001 -> 0x00060002
0x02060002 -> 0x00060003
0x02060003 -> 0x00060004
0x02060004 -> 0x00060005
0x02060005 -> 0x00060006
0x02060006 -> 0x00060007
0x02060007 -> 0x00060008
0x02060008 -> 0x00060008
0x02060009 -> 0x00060008
0x0206000a -> 0x00060013
0x0206000b -> 0x00060014
0x0206000c -> 0x00060015
```

The `0x0006xxxx` side is the persistent storage ID.  The save path is also
triggered by mode-dial/property changes such as `0x80000000`,
`0x80020003` and similar AE-mode events, not only at shutdown.

### Examples of persisted settings

- `0x02040009` — display-off / "face" sensor (`GUI_SetDisplayOffSensor`) →
  `0x00060025`.
- `0x0204000b` — OLC display/color setting → `0x00060026`.
- `0x02040000` — LCD brightness (`PROP_LCD_BRIGHTNESS`, 4 bytes, 1..7);
  verified 2026-12-02 (PITFALLS 6.8).  `0x02040001/07` — unidentified; the
  earlier grouped "date/time" description was not verified.
- `0x02060001`–`0x0206000c` — picture-style settings.
- `0x02050003/05/06` — LiveView/menu settings.

### Not in the save table

- `PROP_SHUTTER` (`0x80000005`)
- `PROP_DRIVE` (`0x80000003`)
- `PROP_LIVE_VIEW_FACE_AF` (`0x0205000A`)

That does not prove the AE/MPU never keeps its own copy of the shooting state,
but the generic property-save path does not persist these IDs.

## Implications for ML

- Keep `CONFIG_PROP_REQUEST_CHANGE` disabled on 450D.
- The narrow `prop_request_change_lens_drive_450d()` exception is for a
  transient LiveView lens command, not a persistent setting.
- Do not write `0x020x` properties with guessed lengths or values.  They are
  the ones that can survive a battery pull.  The one reviewed exception is
  the LCD brightness: `0x02040000`, exact 4 bytes, range 1..7 (PITFALLS 6.8).
- If a persistent setting is corrupted and the camera still boots, use Canon's
  **Clear settings** menu (`DlgMnClearSetting.c`, Reset camera / Reset C.Fn).
  A normal reboot may not help.
- A firmware reinstall is not a reliable NVRAM reset.  It rewrites the program
  image; the 450D update procedure also requires the camera to boot to the
  menu.  If the camera does not start, the update usually cannot be run.

## Open questions

- Does the AE/MPU store the last Tv/Av/ISO outside the `SaveSlaveProperty`
  table?
- Which property values are range-checked before being accepted by the AE
  task?  Tv, ISO and Av are now understood; WB and picture style are not.
- Does Canon's Clear Settings reset every `0x0006xxxx` storage ID, or only the
  camera/C.Fn subsets?

The `tvprobe` module logs the live Tv/ISO/Av values and lengths, and can run
read/write/read sequences in M, Tv or Av mode.
