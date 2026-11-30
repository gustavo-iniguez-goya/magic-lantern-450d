# 450D white balance

This note records the WB preset values, the ROM1 strings and the property
write behaviour used by the Picture Styles module.  It is based on
`ROM1.BIN` and hardware tests on a 450D.

## ROM1 preset table

`strings -n 4 ROM1.BIN` around the `White balance` label gives this menu
order and the approximate colour temperature shown by the camera:

```text
White balance
Auto
Daylight                 (Approx. 5200K)
Shade                    (Approx. 7000K)
Cloudy                   (Approx. 6000K)
Tungsten light           (Approx. 3200K)
White fluorescent light  (Approx. 4000K)
Flash
Custom
Color temp.
```

Mapped to the property values and the values used by ML:

| Menu | ML value | Preset | ROM approx. K | Adjustable |
|---|---:|---|---:|---|
| Auto | 0 | Auto | - | no |
| Daylight | 1 | Daylight | 5200 | no |
| Shade | 8 | Shade | 7000 | no |
| Cloudy | 2 | Cloudy | 6000 | no |
| Tungsten | 3 | Tungsten light | 3200 | no |
| White fluorescent | 4 | White fluorescent light | 4000 | no |
| Flash | 5 | Flash | - | no |
| Custom | 6 | Custom | measured | white-object measurement |
| Color temp. | - | Color temp. | - | not exposed on this model |

Notes:

- ROM1.BIN contains **no `Kelvin` string**.  The 450D does not expose a Kelvin
  WB mode in its menu.
- A `Color temp.` label appears after `Custom`, and the firmware contains
  `ColorTempDataToString` and `SetWbColorTempToWinSystemForPlay`.  The exposed
  WB menu has no adjustable Color temp entry on this model; it appears to be
  used for the Custom WB measurement/playback display.  A LiveView check is
  still worthwhile if a hidden path is ever found.
- Shade is a **fixed** ~7000 K preset.  The camera displays its approximate
  value but provides no way to change it.  Only a real Color temp/Kelvin mode
  would allow that, and the 450D does not expose one.
- Custom WB is measured by shooting a white object.  The camera stores the
  result; the module cannot write the custom gains on this port.
- ML's `kelvin_toggle()` uses Daylight 5200, Shade 7000, Cloudy 6000,
  Tungsten 3200, Fluorescent 4000 and Flash 6500.  The Flash value is a guess;
  the ROM shows no approximate value for it.

## Property values

All of these are 4-byte runtime properties:

```text
PROP_WB_MODE_LV      0x80050018
PROP_WB_MODE_PH      0x8000000D
PROP_WB_KELVIN_LV    0x80050019
PROP_WB_KELVIN_PH    0x8000000E
PROP_WBS_GM          0x80000010
PROP_WBS_BA          0x80000011
```

WB mode values:

```text
0 Auto
1 Daylight / Sunny
2 Cloudy
3 Tungsten
4 White fluorescent
5 Flash
6 Custom
8 Shade
```

`7` is undefined and `9` is Kelvin.  The valid 450D set is
`0, 1, 2, 3, 4, 5, 6, 8`.

## Writes on the 450D

The generic `prop_request_change()` wrapper is compiled out on this port, so
use the direct 450D helper:

- `lens_set_wb_mode(mode)` writes `PROP_WB_MODE_LV/PH` with
  `prop_request_change_450d()`.  `lens.c` validates the set above and maps any
  other value (including `7` and Kelvin `9`) to Custom (6).  Shade (8) remains
  valid even though it is numerically greater than Custom.
- `lens_set_wbs_gm/ba()` write `PROP_WBS_GM/BA` directly.  The range is
  `WB_SHIFT_MIN..WB_SHIFT_MAX` (-9..9 in `property.h`).
- `lens_set_kelvin()` selects Custom WB on this model because there is no
  Kelvin mode.
- `PROP_WB_KELVIN_LV/PH` writes are accepted by the property layer, but mode 9
  is not in the Canon WB menu: selecting it leaves the WB button unable to
  cycle through the normal modes.  Do not select Kelvin; use Custom.
- Custom WB gains are not writable on the 450D.  Measure Custom WB with a white
  object in the camera menu.

## Gating

WB/ISO is applied only while the capture hook is ON and `WB/ISO on select` is
ON.  Selecting a style with the hook OFF does not touch the camera.  At boot
with the hook persisted ON, the apply is deferred to the first clock tick so
`lens_info` and the property system are ready.  Turning the hook OFF restores
the saved pre-style values when they were not changed manually.

## Module mapping

`.PST` WB fields:

```text
wb_mode=-1       -1 leave; 0 auto, 1 sunny, 2 cloudy, 3 tungsten,
                 4 fluorescent, 5 flash, 6 custom, 8 shade, 9 kelvin
wb_kelvin=5200   kept for other ports; ignored on the 450D
wb_gm=0          WB shift, WB_SHIFT_MIN..WB_SHIFT_MAX
wb_ba=0
```

On the 450D, `wb_mode=9` selects Custom WB.  800T (`wb_kelvin=3200`) and 250D
(`wb_kelvin=5600`) therefore select Custom WB; measure Custom WB on the camera
for those styles.

`wb_mode=7` is undefined: the module treats it as -1 (leave the camera WB
alone), logs a warning when logging is enabled, and `build_styles.py` rejects
it in the distributed styles.

The Expo menu exposes the same values:

```text
Expo -> White Balance -> WB mode
    Auto, Daylight, Shade, Cloudy, Tungsten, Fluor., Flash, Custom
Expo -> White Balance -> WBShift G/M
Expo -> White Balance -> WBShift B/A
```

The menu order follows the ROM order, not the numeric value order.  The
Picture Styles `Capture debug` menu has `WB dump` (read-only) and
`WB shift test` (read, write +3/-3, read, restore 0/0) for property checks.

## Related notes

- `../../PITFALLS.md` 13: property write acceptance matrix.
- `../../PITFALLS.md` 17.13: 450D WB helpers and the `CONFIG_450D` module flag.
- `../picture-style/README.md`: style `.PST` WB/ISO fields.
