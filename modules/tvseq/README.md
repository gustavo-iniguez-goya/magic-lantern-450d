# tvseq

Fixed four-step Tv sequence for the 450D built-in intervalometer.

This is the cautious follow-up to `tvprobe`. It uses the direct Canon
`_prop_request_change(PROP_SHUTTER)` path verified on the 450D:

```text
1/125  (112)
1/250  (120)
1/500  (128)
1/1000 (136)
```

The sequence is **not looped**. After the fourth shot the module restores the
original Tv and stops the intervalometer.

## Menu

Shoot -> Tv sequence:

- **Arm 4-step sequence** - captures the current Tv, sets 1/125, and arms the
  state machine. Requires M or Tv mode, LiveView off, and a stopped
  intervalometer.
- **Disarm + restore** - restores the captured Tv. Refused while the
  intervalometer is running.
- **Dump sequence log** - writes the RAM log to `A:/TVSEQ.LOG`.
- **State** - shows armed/shots/next value.

## Test procedure

1. M or Tv mode, LiveView off. Any drive mode is allowed.
2. Set the starting shutter to 1/125.
3. Shoot -> Tv sequence -> **Arm 4-step sequence**.
4. Shoot -> Intervalometer:
   - Take a pic every: **3 s** (at least 2 s)
   - Stop after: **4**
   - Number of pics: **0/1** for one frame per interval, or more for a burst
   - Trigger: leave menu / half-shutter / take pic (arm before starting).
5. Leave the menu and let it run.
6. The module sets 1/250 before interval 2, 1/500 before interval 3, 1/1000
   before interval 4. After interval 4 it restores the original Tv and stops
   the intervalometer.
7. Dump the log and compare the JPEGs' EXIF.

## Continuous drive

Tv is advanced **once per interval iteration**, not once per frame. If the
intervalometer takes several frames in one iteration, all frames in that burst
use the same Tv. That is the intended behavior; the module no longer requires
single drive.

## Notes

- The property change is not instantaneous. The 3 s interval gives it time;
  the module refuses to arm with an interval below 2 s, polls
  `lens_info.raw_shutter` for up to 300 ms after each write, and records
  whether it settled.
- No card I/O is done from the intervalometer callback. The per-interval
  records stay in RAM and are written only by **Dump sequence log** (which
  refuses while the intervalometer is running).
- If the intervalometer is stopped early, `CBR_SECONDS_CLOCK` restores the
  original Tv.
- `intervalometer_stop()` turns `interval.enabled` off and saves the config,
  so the sequence does not re-arm after a reboot.

:Author: ML 450D investigation
:License: GPL
:Summary: Four-step Tv sequence for the built-in intervalometer.
