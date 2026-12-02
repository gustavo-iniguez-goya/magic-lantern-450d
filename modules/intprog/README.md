intprog

:Author: Gustavo Iñiguez Goya
:License: GPLv2
:Summary: Fullscreen intervalometer progress page with live Tv/Av/ISO.

Shows a fullscreen, menu-style page over the photo-mode shooting screen while
the intervalometer is armed or running. The page displays the number of shots
taken, the remaining shots, the estimated time left, and the live Tv, Av and
ISO settings.

The page is drawn into the stable idle BMP buffer and snapshotted into an
86 KB offscreen cache; the cache is repainted into the current photo-mode BMP
with the Canon front-buffer gate held. Rendering into the visible buffer
directly can split the image when the 450D's real BMP pointer changes
mid-render. The ML 4-bit palette is re-installed after every cache copy: Canon
resets it during its own screen blits, and without it the black page
background becomes transparent. Canon's normal screen refresh can still
overwrite the page briefly; see Caveats. LiveView keeps using the normal ML
overlays.

# Menu

**Shoot -> Intervalometer -> Progress Screen**

- **Enable** - show/hide the page.
- **Cancel key** - Trash, SET, INFO/DISP, or MENU/PLAY only.
- **Display** - keep the panel on, dim it, or turn it off after 10/30/60 s
  without a key press while the intervalometer is running.  Any key wakes it;
  `Off 30s` is the recommended setting for long runs.  The first press on a
  dark page only wakes it, so a stray press cannot cancel the intervalometer
  or open a menu.  `Dim` needs a writable LCD-brightness property; on the 450D
  the core compiles property writes out, so `Dim` currently has no effect
  there — use `Off`.
- **Colors** - Background, Values, Labels, Bars, Text.  Each is chosen from
  the 450D's fixed 4-bit palette: Black, White, Red, Green, Blue, Cyan,
  Magenta, Yellow, Orange, Dark gray, Gray, Light gray.  Transparent entries
  are excluded so the page stays opaque.  Defaults match the original look:
  black background, white values, blue labels and bars, white bar text.  The
  intervalometer state follows the Text color and is drawn bold.
- **Battery level** - show a three-segment battery icon in the bottom bar.
  The 450D reports 0..3 charge bars, not a percentage.
- **Logging** - write diagnostics to B:/ML/LOGS/INTPROG.LOG.
- **Status** - page state and memory status.

MENU and PLAY always stop the intervalometer through the normal core path.

The default cancel key is **Trash**. While the page is visible, a separated
Trash press cancels the intervalometer instead of opening the ML menu. TRASH
key repeats (the burst generated while holding the button to leave the ML menu)
are ignored. Use MENU/PLAY, or cancel first, if you need the ML menu during a
run.

# Page contents

The page shows:

- shots taken;
- remaining shots (`UNLIMITED` when `Stop after` is 0) and the countdown to
  the next shot (`NEXT 8s`, `NEXT now`, or `NEXT --` when not running), with
  the countdown time at the same large scale as `TIME LEFT`;
- estimated time left (`--` when unlimited or when the interval is 0);
- live Tv, Av and ISO;
- a three-segment battery icon in the bottom-right of the footer.  The 450D
  reports 0..3 charge bars, so the page uses `GetBatteryLevelBars()` and does
  not display a misleading percentage.

Tv/Av/ISO are read from `lens_info` and polled while the page is visible.
Changing the camera dials updates the page within about 100 ms. No module
property handlers are registered.

ISO is shown as `400` when set manually, `A400` when Auto ISO has a known
value, and `AUTO` otherwise. Tv shows `BULB` in bulb mode. Missing values show
`--`.

# Logging

When **Logging** is on (default for bring-up), diagnostics go to:

```text
B:/ML/LOGS/INTPROG.LOG
```

The log records activation/deactivation, render failures, cancel-key events,
and every change of the relevant Canon/intervalometer state flags. A dedicated
low-priority task writes the file; the draw task never touches the card. Writes
are paused while the ML menu or the settings save is active, so the log does
not add more SD-card contention there.

# Page activation

The page is shown in photo mode. It hides for the ML menu, LiveView, sensor
cleaning, playback/menu/Q while waiting, or when the intervalometer is
disabled.  While the display is off the page stops copying but keeps its cache
ready.

The page waits for the ML menu to close, then takes over after a short settle
(~50 ms). The menu autosave is deferred while the page is wanted, so the page
appears before the settings are written to the card. The deferred config is
written when the intervalometer stops or the page is disabled; shutdown still
saves it.

# Display power saving

Display power saving is optional (`Display`) and only applies while the
intervalometer is running; the armed page stays visible.  With a `Dim` or
`Off` setting, the run counts idle time from its start or the last key press;
after the configured delay it either dims the backlight to level 1 or turns
the panel off with Canon's `TurnOffDisplay`.  The page stays active and cached
while the panel is off, so the first tick after a wake copies it back without
a full render; waking also forces a fresh render so the countdown is not
stale.  Any key wakes it, and key auto-repeats are swallowed for 500 ms, so
holding a key to wake the page does not cancel the run or open a menu.  If
Canon restores the panel after its own shot blanking, the module turns it off
again.  While the panel is off, each intervalometer shot blinks the info LED
once.  When the run stops, the panel is restored.

The half/full-shutter key events are not used as input while a run is in
progress: the intervalometer releases through Canon, and on this port the
release can surface both as `BGMT_PRESS_HALFSHUTTER` key events and as
`HALFSHUTTER_PRESSED` (`0x2CD0`) pulses.  Either one would reset the timer and
wake the page once per shot.  Other keys still wake the page.

Wake-on-key is deliberately conservative: the module only asks Canon to turn
the panel on during a short window after the page becomes wanted (menu close
or enable) and never while the eye sensor reports a face at the viewfinder.
It does not fight a user's DISP press or a panel that Canon turned off by
itself.

The panel is the largest steady drain in photo mode: a 3" LCD is on the order
of 0.5 W, which is roughly 5-7 % of an LP-E5 per hour.  Dimming saves only
part of that; `Off` is what matters for multi-hour runs.  The cache copy is
about 4.3 MB/s and is an order of magnitude cheaper than the backlight, so
turning the panel off is worth much more than optimizing the repaint.

# Caveats

- Photo mode only. LiveView uses the normal ML overlays.
- Canon refreshes its normal screen periodically and can briefly overwrite the
  page. This is a 450D display limitation; the page is restored by the fast
  cache repaint.
- Canon also resets the 4-bit palette on its own blits. The page copy re-installs
  the ML palette every 20 ms so the black background stays opaque.
- The module needs one 86 KB allocation. If memory is too low, the page is not
  shown and the Status row says `No memory`.
- `SET` as the cancel key also means SET cannot toggle LiveView while the page
  is visible. `INFO/DISP` leaves SET free.
- While the intervalometer is enabled, config autosave is deferred until it
  stops or the page is disabled.
- `Dim` is only functional where the core sends property writes.  The 450D
  port compiles `prop_request_change()` out (`CONFIG_PROP_REQUEST_CHANGE` is
  off), so `set_backlight_level()` is a no-op and `Dim` does nothing there;
  use `Off`.  On ports where it works, `Dim` writes Canon's LCD brightness and
  restores it on wake, page deactivate and module unload; a hard power-off
  while dimmed can leave the camera at brightness 1.
- The `Off` setting uses Canon's normal display-off state, so Canon's auto
  power off still applies; set it to Off for long unattended runs.

# Porting

See `PORTING_GUIDE.md` for the step-by-step checklist, feature-gate table and
troubleshooting.

The module requires the intervalometer core API in `src/interval.c`:

`src/interval.c` owns the trigger/wait state machine; `shoot.c` keeps only the
menu tree and the actual capture call.

- `get_interval_progress()`
- `intervalometer_cancel()`
- `is_intervalometer_enabled()` / `is_intervalometer_running()`

`src/interval.h` defines `FEATURE_INTERVAL_PROGRESS` and
`FEATURE_INTERVAL_CANCEL` when `FEATURE_INTERVALOMETER` is enabled. A port
without them must port the progress/cancel API; the page cannot work without
it.

Optional integrations:

- `config_save_defer()` / `config_save_done_ms` / `config_save_in_progress` -
  used to let the page appear before the menu autosave and to hold the page
  back while a save is running.  The current code assumes them; a port must
  provide them or add the corresponding gates.
- `interval_statusbar_suppress()` - hides the shared status strip while the
  page is visible.  Non-450D builds already provide stubs in `statusbar.c`.
- `CONFIG_BATTERY_INFO` - battery icon.  The menu entry and drawing are gated;
  ports without it simply have no battery row.  With `CONFIG_BATTERY_LEVEL_BARS`
  the icon uses `GetBatteryLevelBars()`; otherwise it derives three segments
  from `GetBatteryLevel()`.
- `BMP_SCREEN_WIDTH` / `BMP_SCREEN_HEIGHT` - already used for all layout.
- `BMP_VRAM_SIZE` and `BM(0, y)` - the cache copy and band offsets now use the
  portable form; see `PHOTO_MODE_WINDOWS.md`.

# See also

`platform/450D.110/docs/PHOTO_MODE_WINDOWS.md` documents the general
photo-mode opaque-window recipe (idle-buffer render, 20 ms cache repaint,
palette and buffer rules) that this module uses.
