# 450D LiveView raw capture: where the consumer went

Status: **investigation complete (2026-11-26).  Continuous LiveView raw is
not implemented on the 450D.  `lv_save_raw` is a parameter flag with no
consumer; the FA raw hooks are `mov pc, lr` stubs and the value it stores is
never read.**  The supported raw data path on this body is the still-capture
buffer.  The dynamic-range table's five whole-stop values were measured from
CR2 stills offline; the procedure is in section 9.

This note records the ROM/RAM evidence behind the conclusion, so the question
does not have to be re-opened.  All addresses are runtime addresses in
`ROM1.BIN` (load base `0xFF800000`); RAM addresses refer to `RAM.BIN`
(`0x00000000`..`0x00A00000`).

## 1. The assumption in the port

`raw.c` documents the usual Magic Lantern recipe:

```text
call("lv_save_raw", 1)
  -> an EDMAC channel starts streaming raw
  -> read the buffer address from that channel
```

The 450D defines `RAW_LV_EDMAC = 0xC0F04508` (channel 5) and
`RAW_PHOTO_EDMAC = 0xC0F04108` (channel 1) in `src/raw.c`.  The assumption is
fine on other bodies, but it does not hold here.  `Measure now` therefore finds
a stale channel-5 descriptor (`buf = 0x108088ac`, `sn = 0x450003`, `sb = 0`,
`state = 0`) and no usable stream, even with RAW quality and a fixed ISO.

## 2. `lv_save_raw` is called by Canon, not by ML

`lv_save_raw` is a normal LiveView parameter.  Canon's own `lv_start` and
`lv_stop` call it on every LiveView session:

```text
0xFF844194  lv_start
0xFF8441C4  bl  0xFF856838      ; helper call (arg, 5)
0xFF8441D0  bl  0xFFAC19AC      ; store it in the LV context
0xFF8441D4  ldr r0, =0xFF8441F4 ; "lv_save_raw"
0xFF8441D8  mov r1, #1
0xFF8441DC  bl  0xFFCF9788      ; call("lv_save_raw", 1)

0xFF844244  (lv_stop side)
0xFF844248  ldr r0, =0xFF8441F4 ; "lv_save_raw"
0xFF84424C  mov r1, #0
0xFF844250  bl  0xFFCF9788      ; call("lv_save_raw", 0)
```

So `call("lv_save_raw", 1)` is exactly what the camera does when LiveView
starts.  ML is not missing a special mode; if the call armed a raw stream, it
would already be running before ML is involved.

## 3. The name registry and the handler

`call()` is a name lookup over a RAM table, not a direct function call:

```text
0xFFCF9788  call(name, arg)
0xFFCF97B0  bl  0xFFD01120      ; hash + compare the name
0xFFD00CEC  registry lookup, strcmp over the table
```

The `lv_save_raw` node lives around RAM `0x822650`..`0x822690`:

```text
0x822650  0xFFAC1338   handler
0x82266C  "lv_save_raw"
0x822684  0xFFAC1418   setter
```

The handler `0xFFAC1338` does not touch EDMAC.  It reads the value and posts a
LiveView event:

```text
0xFFAC1338  ldr r1, [r0]        ; new value
            ... TryPostEvent(queue, event = 9, param = (value != 0), mask = 0x200)
0xFFD0A7A0  TryPostEvent
```

Neighbouring LV parameters (`lv_magnify`, `lv_tvaf`, and friends) use the same
shape with different masks (`0x40`, `0x100`, `0x200`, `0x1000`).  This is a
generic "LV parameter changed" notification.

## 4. The parameter setter writes two write-only flags

The parameter's setter is `0xFFAC1418`:

```text
0xFFAC1418  set_lv_save_raw(value)
  bl 0xFFBE3FF8     ; mov pc, lr   -- no-op stub
  bl 0xFFBE4708     ; mov pc, lr   -- no-op stub
  bl 0xFFACB664     ; *(u32*)0x7EE8 = value
  bl 0xFFACB520     ; *(u32*)0x7EE4 = value
  TryPostEvent(event = 9, mask = 0x1000)
```

Both hooks are literally a single instruction:

```arm
0xFFBE3FF8:  e1a0f00e  mov pc, lr
0xFFBE4708:  e1a0f00e  mov pc, lr
```

The real effect of the setter is two 32-bit stores to `0x7EE4` and `0x7EE8`.

## 5. Nothing reads the flags

Scanning all of `ROM1.BIN` for the literals `0x00007EE4` and `0x00007EE8`
finds only the setter/getter tables:

| Flag | References in ROM1 | Role |
|---|---|---|
| `0x7EE4` | `0xFFACB514`, `0xFFACB52C` | getter slot + setter |
| `0x7EE8` | `0xFFACB5C8`, `0xFFACB604`, `0xFFACB65C`, `0xFFACB670` | setters only |

There is **no load of either address in any code path**.  The snapshot
`RAM.BIN` agrees: at capture time `0x7EE4 = 0` and `0x7EE8 = 0`.

The raw-related ROM symbols do exist (`FA_GetCrawBuf` at `0xFF84195C`,
`SetCapRawNum`, `AllocRaw`), but nothing in the `lv_save_raw` path calls them.
The still/playback raw code is separate and intact.

## 6. The event path ends at the LV state

The notification still has a destination, which is why this looked plausible:

```text
0xFFAC1338  event 9, mask 0x200
  -> LiveViewMgr queue
     name "LiveViewMgr" at 0xFFABF80C, queue object at 0x8217E8
  -> LVState queue
     name "LVState" at 0xFFAC22F0, queue object at 0x82180C
  -> LV event table at 0xFFAC19C0
     event 9 -> getter 0xFFAC8378
  -> 0xFFAC8378 returns *(u32*)0x7E34
     RAM.BIN: 0x7E34 = 0x82180C (the LVState queue object)
```

The table entries are state getters, not actions.  Event 9 exposes the LV
state pointer; it does not start a capture, allocate a buffer or program an
EDMAC channel.

`ml_hijack_gui_main_task()` only deletes Canon's `GuiMainTask`.  LiveViewMgr
and LVState stay alive, so the event is delivered.  Its absence from
`dm.log` is expected: the line

```text
[LV ERROR] lvEventDispatch : Current = %d, dwEventID = %d, dwParam = %#x
```

is printed by `0xFFAC0B8C` only when dispatch **fails**.  No log line means the
dispatch succeeded, not that the event was dropped.

## 7. Why the EDMAC dump looked like a raw channel

`Measure now` scans channels 0..15 and reports anything with a nonzero
address, `sn` or `sb`.  Channel 5 (`RAW_LV_EDMAC`, `0xC0F04508`) is left over
from an earlier session:

```text
buf = 0x108088ac
sn  = 0x450003
sb  = 0
state = 0
```

`sb = 0` and `state = 0` mean the descriptor is not armed.  The address is a
stale pointer, not a live ring buffer.  A real stream has a nonzero size and a
running state, and the buffer address changes between frames.

Hardware check with RAW quality (`q2 = 0x03060000`) and a fixed ISO found no
other channel either.  The scan is useful as a diagnostic, but it cannot
create a stream.

## 8. Conclusion

```text
call("lv_save_raw", 1)
  -> 0xFFAC1418 setter
     -> two `mov pc, lr` stubs
     -> write 0x7EE4 / 0x7EE8 (never read)
     -> event 9 notification to LVState
  -> state getter 0xFFAC8378
  -> end
```

The consumer that would turn the flag into a raw buffer **does not exist in
the 450D 1.1.0 firmware**.  This is a placeholder inherited from the shared
Canon code base, not a hidden mode.  Consequences:

- `raw_lv_enable()` cannot work on this body; no argument, property or
  quality setting changes that.
- `Measure now` can only fail with `raw params not ready` / `black stdev 0`
  because no raw frame is ever delivered.
- Silent-picture and raw-LiveView features are not implementable from this
  entry point.
- The only raw data the camera produces is the still-capture buffer
  (`RAW_PHOTO_EDMAC`, channel 1) when a CR2 is written.  That path is intact.

For item 1 this means the on-camera `Measure now` route is closed.  Keep the
override mechanism (it works) and fill the 13 values from still CR2 files
measured offline, or type them in from another source.

## 9. Obtaining the 13 values from CR2 stills

The values Magic Lantern wants are `EV x100` and use the noise-based formula
from `compute_dynamic_range_raw()`:

```text
DR = log2(white - black) - log2(sigma)          [EV]
raw.dr.<iso> = round(DR * 100)
```

- `black` - mean level of the optical-black / dark frame, in raw DN.
- `sigma` - temporal read noise: standard deviation of a dark frame.
- `white` - sensor saturation level, in raw DN.

This is the same quantity `Measure now` would have produced, measured on the
still raw instead of a LiveView frame.

### 9.1 Capture

Use a charged battery and M mode.

1. Set quality to **RAW** (not M/S-RAW).  `RAW+JPEG` is fine.
2. Set a **fixed ISO**.  Auto ISO is not usable for this.
3. Dark frames: lens cap on, manual focus, IS off, shutter `1/4000`, 2 s
   timer or mirror lockup.  Take 3-5 frames per ISO.
4. White frames: uniform white surface or a bright lamp, defocused, and
   overexpose by +3..+4 EV until the histogram is hard against the right
   edge.  Take 2 frames.  The ADC saturation level is normally the same at
   every ISO, so one ISO is enough; repeat it if you want a cross-check.
5. Repeat for all 13 ISOs:

```text
100  125  160  200  250  320  400  500  640  800  1000  1250  1600
```

Name the files so the ISO is in the name, for example
`dark_iso100.cr2`, `white_iso100.cr2`.  The helper script reads `isoNNN`
from the file name.

Notes:

- Use the fastest shutter for the dark frames to keep dark current out of the
  noise estimate.
- Do not use long exposures, LiveView, or movie mode.
- A dark frame at ISO 1600 is noisier than one at ISO 100; that is the point.

### 9.2 Convert CR2 to a raw PGM

`dcraw` can extract the raw sensor data without demosaicing, black
subtraction or white balance:

```sh
for f in dark_iso*.cr2 white_iso*.cr2; do
    dcraw -E -4 -c "$f" > "${f%.cr2}.pgm"
done
```

`-E` writes the raw data as a 16-bit PGM, `-4` keeps 16-bit linear output,
and `-c` writes to stdout so the output name is predictable.  RawDigger can
also export a 16-bit PGM/TIFF without processing.

Check the PGM header: if its width is larger than the CR2's `ImageWidth`, it
includes the masked border, and `--black-cols` can use the same left bar ML
uses.  If it is already cropped to the active area, use the whole frame
(the default) - the read noise is the same.  `exiftool -SensorLeftBorder
-SensorTopBorder IMG.CR2` prints the bar size if you want to select it.

### 9.3 Measure

The helper is
`platform/450D.110/docs/investigations/lv_raw_dr_measure.py`.  It needs only
the Python standard library (no numpy, PIL or rawpy).

One ISO:

```sh
python3 lv_raw_dr_measure.py \
    --iso 100 \
    --dark  dark_iso100.pgm \
    --white white_iso100.pgm
```

All ISOs from the file names:

```sh
python3 lv_raw_dr_measure.py \
    --dark  'dark_iso*.pgm' \
    --white 'white_iso*.pgm'
```

If you already know the sensor white level (RawDigger, EXIF, or a previous
run), a dark frame is enough:

```sh
python3 lv_raw_dr_measure.py --iso 100 --dark dark_iso100.pgm \
    --white-level 15500
```

Emit `magic.cfg` lines directly:

```sh
python3 lv_raw_dr_measure.py --dark 'dark_iso*.pgm' \
    --white 'white_iso*.pgm' --cfg
```

Example output:

```text
ISO 100      12.01 EV  black=1023.50 sigma=3.513 white=15500  ...
raw.dr.100 = 1201
```

The script rejects hot pixels with iterative sigma clipping (a 12 MP dark
frame otherwise inflates the standard deviation badly), skips zero pixels
like ML does, and takes the white level from the plateau that holds at least
1% of the bright frame (`--clip-fraction`).

Options worth knowing:

| Option | Meaning |
|---|---|
| `--black-cols N` | use only the first N columns (optical black) |
| `--step N` | sample every Nth pixel/row (faster) |
| `--white-level N` | use a known saturation level, no bright frame |
| `--clip-fraction F` | plateau population for the white level (default 0.01) |

### 9.4 Enter the values

On the camera (simplest):

```text
Debug -> Raw DR -> ISO 100   -> 1064
Debug -> Raw DR -> ISO 200   -> 1059
```

Or edit the config file on the card.  `ML/SETTINGS/magic.cfg` is plain text:

```text
raw.dr.100 = 1064
raw.dr.200 = 1059
...
```

The compiled curve already contains the five measured whole stops
(`1064, 1059, 1046, 1019, 974`), so these entries are only needed to override
an individual ISO or to fill the eight 1/3-stop codes.  Only non-default
values are written, so add the lines if they are missing.  `0` keeps the
compiled value.  The file is read at startup.

Sanity checks:

- `white` should land near the sensor saturation (roughly 13k..16k DN on this
  generation); a value near 4095 means the frame was not clipped enough or
  the output was scaled.
- `sigma` should rise with ISO and `DR` should fall by about 1 EV per stop.
- If `sigma` is zero or implausibly low, the frame may have clipped blacks or
  the converter may have scaled the data; try the optical-black bar
  (`--black-cols N`) and confirm the PGM is 16-bit.
- If a value differs from the previous trimmed 40D curve (`1100, 1094, 1060,
  1005, 919` for ISO 100..1600) by more than about 0.5 EV, re-check the
  capture before trusting it.
- The measured number is noise-based, like ML's, not DxO's normalized print
  DR, so do not compare it with a DxO table at a different print size.

### 9.5 What the values are used for

`get_dxo_dynamic_range()` prefers an exact 1/3-stop value from `raw.dr.<iso>`,
then a whole-stop value, then the compiled curve.  The function is exported in
`450D_110.sym`, but no feature on this body currently consumes it: `dual_iso`
has no 450D CMOS table, ETTR needs `FEATURE_RAW_HISTOGRAM` and raw LV (both
unavailable), and the raw overlays are disabled.  The values only affect
exposure guidance in code that reads them, not image quality.

## 10. Verification checklist

ROM conclusions (already done):

- [x] `lv_save_raw` is called by Canon's `lv_start`/`lv_stop`.
- [x] The handler posts event 9; the setter calls two `mov pc, lr` stubs.
- [x] The stored flags `0x7EE4`/`0x7EE8` have no readers in ROM1.
- [x] LiveViewMgr/LVState deliver event 9 to a state getter only.
- [x] No EDMAC channel is armed by any part of the path.

Offline measurement (user):

- [ ] 13 dark frames and at least one clipped white frame captured as RAW.
- [ ] `dcraw -E -4 -c` produces 16-bit PGMs.
- [ ] Script reports plausible `white`, `sigma` and DR for all 13 ISOs.
- [ ] Values entered in `Debug -> Raw DR` (or `magic.cfg`).
- [ ] Menu shows the new EV values and they persist across a reboot.

## 11. Address reference

| Item | Address / value |
|---|---|
| `lv_save_raw` name string | ROM1 `0xFF84417C` |
| `lv_save_raw` registry name | RAM `0x82266C` |
| `call()` wrapper | `0xFFCF9788` |
| Registry lookup | `0xFFD00CEC` |
| `lv_save_raw` handler | `0xFFAC1338` |
| `lv_save_raw` setter | `0xFFAC1418` |
| No-op hook 1 | `0xFFBE3FF8` (`mov pc, lr`) |
| No-op hook 2 | `0xFFBE4708` (`mov pc, lr`) |
| Flag write | `0x7EE4`, `0x7EE8` |
| `TryPostEvent` | `0xFFD0A7A0` |
| LiveViewMgr name | `0xFFABF80C` |
| LiveViewMgr queue | RAM `0x8217E8` |
| LVState name | `0xFFAC22F0` |
| LVState queue | RAM `0x82180C` |
| LV event table | `0xFFAC19C0` |
| Event 9 getter | `0xFFAC8378` -> `*(u32*)0x7E34` |
| LV error logger | `0xFFAC0B8C` |
| `RAW_LV_EDMAC` (ch 5) | `0xC0F04508` |
| `RAW_PHOTO_EDMAC` (ch 1) | `0xC0F04108` |
