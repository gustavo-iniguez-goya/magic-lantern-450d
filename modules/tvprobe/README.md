# tvprobe

Small 450D investigation module for Canon exposure properties:

- `PROP_SHUTTER` (`0x80000005`, Tv)
- `PROP_ISO` (`0x80000007`)
- `PROP_APERTURE` (`0x80000006`, Av)
- `PROP_PICTURE_STYLE` (`0x80000028`)
- `PROP_PIC_QUALITY` (`0x8000002F`)

It reads Canon's live property value and length with `prop_get_value()`, then
optionally writes a value with Canon's `_prop_request_change()` at
`0xFFC353AC`.  The ML `prop_request_change()` wrapper is compiled out on this
port, so the module calls the ROM function directly.

Tv is the verified path.  In the live 450D property table ISO and aperture use
the same Canon request handler as Tv (`0xFFC37734`), so the probe is used to
test them with the same method.

## Menu

Debug -> Tv probe:

- **Read current Tv** - read-only; logs Tv, ISO, aperture, auto values, lens
  limits and `lens_info`; captures the Tv A/B baseline.
- **Write same Tv** - reads the current value, writes it back unchanged,
  waits, and reads it again.
- **Toggle Tv A/B** - alternates between the captured value and one EV away.
- **Restore Tv A** - writes the captured value back.
- **Run full Tv sequence** - read, write same, write B, restore A.

Debug -> ISO probe:

- **Read current ISO** - read-only; captures the ISO A/B baseline.
- **Write same ISO** - writes the current ISO back unchanged.
- **Toggle ISO A/B** - alternates between the captured ISO and one 1/3 stop
  away.
- **Probe ISO 50** - writes raw 64, reads back, then restores the old value.
- **Probe ISO 3200** - writes raw 112, reads back, then restores the old value.
- **Run ISO sequence** - writes all 13 Canon 1/3-stop values from ISO 100 to
  1600, then restores the old value.
- **Restore ISO A** - writes the captured ISO back.

Debug -> Av probe:

- **Read current Av** - read-only; logs `PROP_APERTURE`, lens min/max and
  `lens_info`, and captures the Av A/B baseline.
- **Write same Av** - writes the current aperture back unchanged.
- **Toggle Av A/B** - alternates between the captured aperture and one stop
  away.
- **Run Av sequence** - writes f/2.8, f/4, f/5.6, f/8, f/11, f/16, f/22,
  f/32 where the lens supports them, then restores the old value.
- **Restore Av A** - writes the captured aperture back.

Debug -> Prop probe:

- **Read picture props** - read-only; logs `PROP_PICTURE_STYLE`, the 24-byte
  `PROP_PICSTYLE_SETTINGS_*` structures for all nine styles, and
  `PROP_PIC_QUALITY` / `2` / `3` with the observed length.  Captures the
  picture-style and quality baselines.
- **A/B picture style** - writes Monochrome (or Standard when the current
  style is Monochrome), verifies the readback, then writes the original style
  back.
- **A/B picture quality** - writes S Fine (or L Fine when the current quality
  is L Fine), verifies the readback, then restores the original.
- **Quality 2f + shot** - same as above but writes only
  `PROP_PIC_QUALITY`.  Use it to see whether the primary property alone is
  enough.
- **Quality all 3 + shot** - writes the same target to
  `PROP_PIC_QUALITY`, `2` and `3`, waits, requests one normal shot, then
  restores all three.  Confirmed to change Canon's menu and the JPEG size.
- **Restore picture props** - re-writes the style/quality captured by Read or
  A/B.

The old Expo -> Picture Style code used the ML `prop_request_change()` wrapper,
which is compiled out on this port, so those writes were never sent.  This
probe calls `_prop_request_change()` directly, exactly like the Tv/ISO/Av
paths.  It reads the property length first and does not touch the persistent
`0x0206xxxx` settings.

### Read result (450D 1.1.0, photo mode)

`PROP_PICTURE_STYLE` reports **4 bytes** and currently `0x83` (Landscape).
All nine `PROP_PICSTYLE_SETTINGS_*` properties are readable with the expected
24-byte layout:

```text
offset 0  contrast     int32  -4..4
offset 4  sharpness    uint32  0..7
offset 8  saturation   int32  -4..4
offset 12 color_tone   int32  -4..4
offset 16 off_0x10     uint32
offset 20 off_0x14     uint32
```

The observed values match Canon's menu defaults (Standard sharpness 3,
Portrait 2, Landscape 4).  Unused fields are `0xDEADBEEF`, so an untouched
field must never be overwritten with 0.  Monochrome uses `0xDEADBEEF` for
saturation/color tone and 0 for `off_0x10`/`off_0x14`; the extra fields are
likely filter/toning and need their own investigation.

`PROP_PIC_QUALITY` is 4 bytes and encodes the JPEG size in bits 8-11:
`0x03010000` = L Fine, `0x03010100` = M Fine.  On the test body
`PROP_PIC_QUALITY2` held a different value (`M Fine`) from the primary
property, so the probe writes only `PROP_PIC_QUALITY` and leaves 2/3 alone.
Writing `PROP_PIC_QUALITY` alone changes only its readback (`L Fine` <->
`S Fine`); the captured JPEG stays at the old size.  Writing all three quality
properties (`2f`, `30`, `31`) changes Canon's menu and the captured JPEG
(`L Fine` -> `S Fine`), then restores.  **All three are required** on this
body.

`PROP_PICTURE_STYLE` writes are confirmed on hardware: writing `0x86` changed
Canon's menu to Monochrome and `0x83` changed it back to Landscape.

Debug -> LCD probe:

- **Read LCD props** - read-only; logs `0x02040000`, `0x0204000C` (auto
  level), `0x0204000D` (mode) with length/raw/hex, and ML's `backlight_level`.
- **Sample GUI props A** - read-only; stores `0x02040000..0x0204001F` as a
  baseline.
- **Diff GUI props B** - reads the same range again and logs changed IDs and
  values.  Change Canon's LCD brightness between A and B; the ID that follows
  is the real brightness property.  (Older 450D notes mislabelled
  `0x02040000` as `PROP_FLAVOR_MODE`; the hardware test shows it is the
  brightness.)
- **Allow LCD writes** - safety latch; off after reboot.
- **Write same brightness** - writes the current value with the exact length
  from `prop_get_value()`, then reads back.
- **Write brightness 1** / **Write brightness 7** - direct
  `_prop_request_change()` writes; readback plus visual panel check.
- **Restore original** - writes the value saved by the first write action
  (bypasses the latch; it is the recovery action).

LCD test order (matters):

1. `Read LCD props`, note the raw value (normally 1..7).
2. Change Canon's LCD brightness in the camera menu, then `Read LCD props`
   again.  If raw follows, `0x02040000` is the brightness.  If it does not,
   use `Sample GUI props A`, change brightness, then `Diff GUI props B` and
   read the changed ID.
3. Only after the ID is confirmed, enable `Allow LCD writes`.
4. `Write same brightness` -> readback must stay unchanged.
5. `Write brightness 1` -> check the readback and the panel:
   - readback unchanged: Canon rejected the request;
   - readback changes but panel does not: the property is only a mirror;
   - both change: success.
6. `Write brightness 7`, then `Restore original`.

`0x02040000` is a persistent `0x020x` setting.  The probe saves the first
value it sees and restores it, but if the camera loses power while the value
is 1, set the brightness back in Canon's menu.

### LCD result (450D 1.1.0)

`0x02040000` is the LCD brightness: `prop_get_value()` returns 4 bytes and
Canon's menu levels 1..7 read back as raw 1..7.  `0x0204000C` and `0x0204000D`
return err 29 on this body, so there is no auto-brightness/mode property.

The direct write is accepted and changes the panel:

```text
write same:  raw=7 -> 7
write 1:     raw=7 -> 1    (panel dims, backlight_level=1)
write 7:     raw=1 -> 7    (panel brightens)
restore:     raw=7
```

`backlight_level` follows each write and the original restored cleanly.  The
core uses this verified path in `prop_change_lcd_brightness_450d()`.

Debug -> Bulb probe:

- **Read bulb state** - read-only; logs mode, `is_bulb_mode()`, Tv and the
  remote-bulb properties.
- **Write Tv=12 and restore** - writes `SHUTTER_BULB` directly, reads back,
  then restores the old Tv.  No shutter release.
- **Send bulb end only** - writes `PROP_REMOTE_BULB_RELEASE_END`; no start is
  sent.
- **Bulb 300 ms** - Tv=12, start, 300 ms, end.  First exposure test.
- **Bulb 1 s** / **Bulb 2 s** / **Bulb 5 s** - longer versions, only after
  300 ms works.
- **Bulb 1 s +1 s pre**, **Bulb 2 s +1 s pre**, **Bulb 5 s +1 s pre** - wait
  one second after the start command, then count the requested exposure.
- **Bulb 3 s + trace** - 3 s exposure with samples of `0x80030025`
  (`Disp BULB Time`) written to the log after the shutter closes.
- **Bulb 1 s open**, **Bulb 2 s open**, **Bulb 5 s open** - wait for
  `0x80030025` to report the shutter open, then count the exposure.
  *Diagnostic only; this adds one second because the counter increments one
  second after the shutter opens.*
- **Bulb 1 s count**, **Bulb 2 s count**, **Bulb 5 s count** - wait until
  `0x80030025` reaches the requested whole second, then end.
- **Force bulb end** - emergency end command.

The bulb probe is intentionally separate from the `SW1()`/`SW2()` path.
`PROP_REMOTE_SW1` / `PROP_REMOTE_SW2` are not in the 450D property table.
The 450D instead exposes:

| Property | Meaning |
|---|---|
| `0x8002000E` | `PROP_REMOTE_BULB_RELEASE_START` |
| `0x8002000F` | `PROP_REMOTE_BULB_RELEASE_END` |
| `0x8003000A` | `PROP_REMOTE_RELEASE` |

These use the same shared request handler as Tv/ISO/Av (`0xFFC37734`).
The start/end properties are commands, so `prop_get_value()` may not change
after a write.  The real evidence is a new file with the expected exposure
time.

Every line is appended immediately to `<card>:/TVPROBE.LOG` on the shooting
card and printed to the ML console.  Card logging is skipped while the ML menu
is open.

## Result (450D 1.1.0, M mode)

`PROP_SHUTTER` is 4 bytes.  Starting at raw 112 (1/125), the Tv `Toggle A/B`
action wrote raw 120 (1/250) and logged:

```text
current=112 A=112 B=120 target=120
write: prop=80000005 raw=120 len=4 ms=4
after toggle: prop=120 len=4 ms=4 lens_raw=120 lens_ms=4
```

The property and `lens_info.raw_shutter` both follow, and the captured JPEG
EXIF followed A -> B and B -> A in both directions (1/125 <-> 1/250).  This is
the direct Canon `_prop_request_change()` path, not ML's compiled-out wrapper.

`PROP_SHUTTER_RANGE` (`0x80000035`) returns err 29 on this body; ignore it.

The earlier run logged ISO and aperture as 4-byte values:

```text
aperture: prop=80000006 len=4 raw=56 hex=38000000   (f/8.0)
iso:      prop=80000007 len=4 raw=104 hex=68000000  (ISO 1600)
```

## ISO and aperture write test

Primary test: **M mode, LiveView off, Expo Override off, ML menu closed,
intervalometer stopped, lens attached**.

1. `Debug -> ISO probe -> Read current ISO` and `Debug -> Av probe -> Read
   current Av` to record the baselines and lens aperture limits.
2. Run the ISO sequence and compare `PROP_ISO`, `lens_info.raw_iso` and the
   JPEG EXIF ISO for each step.
3. Run the Av sequence and compare `PROP_APERTURE`,
   `lens_info.raw_aperture` and the JPEG EXIF FNumber for each step.
4. Test ISO 50 and ISO 3200 explicitly; both fall back to Auto on this body.
5. Repeat Av in Av mode and ISO with Auto ISO selected, then repeat one write
   in LiveView with Expo Override off.
6. Use **Restore** after each test.  The sequence actions already restore the
   value they found at start.

If a value is rejected, the readback stays unchanged.  If readback changes
but EXIF does not, the property is preview-only.  Do not report a value as
applied without a readback.

## Bulb probe test

Use **M mode**, LiveView off, Single drive, C.Fn-9 off, intervalometer stopped,
HDR off, lens cap on, and a spare/formatted card.  Keep the camera away from
bright light while the shutter may be open.

1. `Debug -> Bulb probe -> Read bulb state`.
2. `Write Tv=12 and restore`.  The log should show Tv readback `12` and
   `is_bulb=1`.  If it does not, stop; do not run the exposure tests.
3. `Send bulb end only`.  No file should be created.  If the property is
   accepted, the log shows the write and readback.
4. `Bulb 300 ms`.  Check the log for:
   - `write Tv=12`;
   - `start`;
   - `start->end elapsed`;
   - a file-number delta.
   Check the resulting JPEG EXIF shutter time on the card.
5. Only if 300 ms works, run `Bulb 1 s`, `Bulb 2 s` and `Bulb 5 s`.
6. If no file is created, do not try longer durations.  Test B-dial mode and
   the `PROP_REMOTE_RELEASE` gate next.

Timing notes from the hardware runs:

- The shutter opens quickly after `PROP_REMOTE_BULB_RELEASE_START`, within
  roughly 100 ms.
- `0x80030025` is Canon's bulb-time counter. It goes to 0 when the start
  command is accepted and to 1 one second after the shutter opens, then
  increments once per second.
- The on-screen timer and EXIF use that whole-second counter. A 2.0 s
  exposure can therefore display `0'01` and `1"`, and a 5.0 s exposure can
  display `0'04` and `4"`. The image is still exposed for ~2 s / ~5 s.
- The `+1 s pre` and `Bulb N s open` actions add a real extra second. They
  looked correct only because EXIF truncates.
- The **Bulb N s count** actions wait for the counter to reach N, then end.
  This gives an exposure slightly longer than N seconds and makes the
  on-screen timer and EXIF read `N"`.
- `get_shooting_card()->file_number` stays 0 in this context; count the files
  on the card instead of relying on the logged delta.

Safety:

- The probe sends end in the same task after the requested duration.
- A watchdog task sends end after `duration + 3 s`.
- `tv_leave()` sends a final end if the probe still thinks an exposure is open.
- No card I/O happens between start and end.
- If the shutter stays open: power off, remove the battery for a few seconds,
  reinsert, power on.  The 450D shutter is spring-returned; a stuck bulb
  exposure is normally recovered this way.  Only the card is at risk if power
  is removed during a write.

Expected log fragments:

```text
=== bulb state ===
bulb: mode=1 (M) is_bulb=0
bulb_start: prop=8002000e len=4 raw=0 hex=00000000
bulb_end:   prop=8002000f len=4 raw=0 hex=00000000
write Tv=12 (SHUTTER_BULB)
after Tv=12: prop=12 len=4 ...
write start prop=8002000e value=1 len=4
write end   prop=8002000f value=1 len=4
after: fn=... delta=1 js=0
```

Debug -> Mode probe:

- **Read mode state** - logs `PROP_SHOOTING_MODE` and the cached
  `shooting_mode`.
- **Toggle M/Av** - writes the other mode through `_prop_request_change()`,
  waits for the property to follow, then restores the original mode.
- **Restore saved mode** - writes the mode saved by Read/Toggle.

Use M or Av, LiveView off, intervalometer stopped.  If the property follows the
write and `shooting_mode` changes, direct Av/M switching is usable for the
exposure-cap design.

Debug -> Meter probe:

- **Read meter state** - logs `PROP_AE`, `PROP_BV`, `PROP_LV_BV`, the auto
  Tv/ISO/Av values and the lens state.
- **Sample 5 s (fake half)** - simulates a half-shutter press and logs the
  meter values every 200 ms.
- **Sample 5 s (hold shutter)** - waits 2 s, then logs while you hold the
  shutter halfway.

Use **M mode** and change the light between runs (lens cap, bright scene,
different shutter/ISO).  The goal is to determine which value follows the
metering in M:

- `PROP_AE` / `lens_info.ae` is the exposure-compensation property;
- `PROP_BV` is the brightness value from device 9;
- `PROP_SHUTTER_AUTO` / `PROP_ISO_AUTO` are Canon's computed values.

**Result (M mode, 2026-11-12):** the fake half-shutter is accepted (`hs=1`),
but `PROP_AE`, `PROP_BV`, `PROP_LV_BV`, `PROP_SHUTTER_AUTO` and
`PROP_ISO_AUTO` stay constant while the light changes.  There is no usable
meter value exposed through those properties in M.

Next check: run the same probe in **Av + Auto ISO**.  If
`PROP_SHUTTER_AUTO` / `PROP_ISO_AUTO` follow the light there, Canon's Av
metering can be used as the light sensor; otherwise the controller must use
JPEG brightness.

The core `bulb_take_pic()` now uses the same start/end properties and the
`0x80030025` counter.  The probe remains useful for re-testing a new body or a
new firmware.  See PITFALLS 5.6 for the tested behaviour.

## ISO result (450D 1.1.0, M mode)

The direct `_prop_request_change(PROP_ISO, &raw, 4)` path is accepted for the
standard range.  The log shows the property and `lens_info.raw_iso` following
each write, and the restore working:

```text
write: prop=80000007 raw=72  iso=100  -> after step: iso prop=72  (100)
write: prop=80000007 raw=75  iso=125  -> after step: iso prop=75  (125)
write: prop=80000007 raw=77  iso=160  -> after step: iso prop=77  (160)
write: prop=80000007 raw=80  iso=200  -> after step: iso prop=80  (200)
write: prop=80000007 raw=83  iso=250  -> after step: iso prop=83  (250)
write: prop=80000007 raw=85  iso=320  -> after step: iso prop=85  (320)
write: prop=80000007 raw=88  iso=400  -> after step: iso prop=88  (400)
write: prop=80000007 raw=91  iso=500  -> after step: iso prop=91  (500)
write: prop=80000007 raw=93  iso=640  -> after step: iso prop=93  (640)
write: prop=80000007 raw=96  iso=800  -> after step: iso prop=96  (800)
write: prop=80000007 raw=99  iso=1000 -> after step: iso prop=99  (1000)
write: prop=80000007 raw=101 iso=1250 -> after step: iso prop=101 (1250)
write: prop=80000007 raw=104 iso=1600 -> after step: iso prop=104 (1600)
```

`raw 64` (the intended ISO 50) is **not** a manual ISO on this body.  The
write was accepted, but Canon stored `PROP_ISO = 0`, i.e. Auto ISO:

```text
before: raw=96 iso=800
write: prop=80000007 raw=64 iso=50 len=4
after probe: iso prop=0 (0) len=4 lens_raw=0 (0)
```

The probe restored ISO 800 afterwards, so the camera did not stay in Auto and
did not fail.  Raw 64 is below the 450D's 72 minimum; do not use raw values
below 72 as ISO settings.

ISO 3200 (raw 112) does the same thing:

```text
write: prop=80000007 raw=112 iso=3200 len=4
after probe: iso prop=0 (0) len=4 lens_raw=0 (0)
```

The usable 450D ISO list is Canon's 1/3-stop table:

```text
72, 75, 77, 80, 83, 85, 88, 91, 93, 96, 99, 101, 104
100,125,160,200,250,320,400,500,640,800,1000,1250,1600
```

The labels come from the `IsoDataToString` switch table at ROM1 `0xFF8D35CC`
(file offset `0xD35CC`).  The table also contains 64 = 50 and 112 = 3200, but
the MPU maps both to Auto on this body.  EXIF ISO has been confirmed in
stills, including ISO 250; Canon's own ISO menu may still show the old value
after a direct write, so use the property readback or EXIF, not the menu.

## Av result (450D 1.1.0, M mode)

`PROP_APERTURE` writes also follow the direct path.  The tested lens
(18-270 mm, range raw 36...79) accepted:

```text
raw 40 -> f/4.0
raw 48 -> f/5.6
raw 56 -> f/8.0
raw 64 -> f/11
raw 72 -> f/16
```

`PROP_APERTURE` and `lens_info.raw_aperture` followed each write, and the
sequence restored the original f/11.  Raw 32, 80 and 88 were correctly skipped
as outside the lens range.  EXIF FNumber is present in stills.

## Notes

- Use **M** or **Tv** for Tv, **M** for ISO, and **M** or **Av** for
  aperture.  In P/Tv the AE task may override aperture.
- The value and byte length are taken from `prop_get_value()`; do not assume
  4 bytes.
- ISO writes are limited to the known 1/3-stop values plus the explicit
  ISO 50 and ISO 3200 probes; the latter two are expected to read back as
  Auto.
- The core Expo → ISO menu uses the same 13-value table on the 450D.  The
  generic "Canon analog ISO" / "Canon digital ISO" subentries are hidden
  because they decompose a 1/3-stop value into an analog whole stop plus
  digital gain (for example ISO 250 shows analog 200 + digital +3).
- Aperture writes are limited to the lens's own
  `raw_aperture_min..raw_aperture_max` and Canon's 1/3 or 1/2 stop values.
- Aperture strings in `TVPROBE.LOG` use ASCII `f/`.  ML's on-screen
  `lens_format_aperture()` uses `SYM_F_SLASH` (`0x81`), a Canon font glyph;
  that byte is not part of `PROP_APERTURE`.  The property itself is a
  4-byte little-endian raw value (for example `38 00 00 00` = raw 56 =
  f/8.0).
- The module does not write persistent `0x020x` settings unless
  `Debug -> LCD probe -> Allow LCD writes` is on; even then it only writes
  `0x02040000` values 1..7, after the A/B identification, and can restore the
  original.
- Tv, ISO and aperture writes are accepted and confirmed by EXIF.  ISO 50
  and ISO 3200 fall back to Auto.

:Author: ML 450D investigation
:License: GPL
:Summary: Read and carefully poke Tv, ISO and aperture on the 450D.
