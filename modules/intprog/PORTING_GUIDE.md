# intprog porting guide

`intprog` is a fullscreen intervalometer progress page. It was written for the
450D.110 port, but the intervalometer state machine now lives in
`src/interval.c` so the page can be built on other ports.

Read this together with:

- `modules/intprog/README.md` - module features and caveats
- `platform/450D.110/docs/PHOTO_MODE_WINDOWS.md` - opaque photo-mode window
  recipe
- `platform/450D.110/docs/PITFALLS.md` - section 18A for battery bars, 3.20
  for the fast-repaint pattern

## Architecture

```text
src/interval.c / interval.h
    intervalometer state and config, progress, cancel, trigger/wait state
    machine, status text, sequence scripts

src/shoot.c
    Shoot menu tree and the actual capture call
    (take_fast_pictures / hdr_shot), plus the rest of the shooting task

src/statusbar.c
    shared status strip; interval_statusbar_suppress() and
    intervalometer_statusbar_step()

platform/<port>/interval_bar.c
    port-specific status strip drawing (450D)

modules/intprog
    the page, menu, colors, battery icon, logging
```

## Hard requirement: interval progress API

`src/interval.h` defines `FEATURE_INTERVAL_PROGRESS` and
`FEATURE_INTERVAL_CANCEL` when `FEATURE_INTERVALOMETER` is enabled.

`modules/intprog/intprog.h` contains:

```c
#if !defined(FEATURE_INTERVAL_PROGRESS)
#error "intprog requires the interval progress API (FEATURE_INTERVAL_PROGRESS)"
#endif
```

The module requires:

- `struct interval_progress`
- `get_interval_progress()`
- `intervalometer_cancel()`
- `is_intervalometer_enabled()`
- `is_intervalometer_running()`

If a port has an intervalometer with a different API, write an adapter in
`src/interval.c` / `interval.h`, or do not build the module. Do not remove the
`#error` unless you also provide a stub module (see below).

## Optional core integrations

| Feature | Macro / symbol | If absent |
|---|---|---|
| Deferred menu autosave | `FEATURE_CONFIG_SAVE_DEFER`, `config_save_defer()` | `ip_config_save_defer()` is a no-op; the page may wait for the normal autosave |
| Save state | `FEATURE_CONFIG_SAVE_STATE`, `config_save_in_progress`, `config_save_done_ms` | `ip_config_save_in_progress()` returns 0, `ip_config_save_done_ms()` returns 0 |
| Status strip suppression | `interval_statusbar_suppress()` | non-450D `statusbar.c` already provides a stub |
| Battery menu/icon | `CONFIG_BATTERY_INFO` | menu entry and icon are omitted |
| Battery bars | `CONFIG_BATTERY_LEVEL_BARS`, `GetBatteryLevelBars()`, `GetBatterySecondsPerPercent()` | three segments are derived from `GetBatteryLevel()` |
| Front-buffer gate | `canon_gui_*` | `CONFIG_5DC` wrappers are no-ops |
| Idle BMP buffer | `bmp_draw_to_idle()`, `bmp_vram_idle()` | runtime fallback to `bmp_vram_real()` |
| ML palette | `CONFIG_VXWORKS`, `set_ml_palette()` | palette calls are compiled out |
| Small/medium font alias | `FONT_SMALL_MED` | falls back to `FONT_SMALL` |
| Screen geometry | `BMP_SCREEN_WIDTH`, `BMP_SCREEN_HEIGHT` | required by the layout |
| Cache copy and bands | `BMP_VRAM_SIZE`, `BM(0, y)` | required by the cache copy |
| Display dim | `set_backlight_level()`, `backlight_level` (`PROP_LCD_BRIGHTNESS`) | 450D: `prop_change_lcd_brightness_450d()` writes `0x02040000` (4 bytes, 1..7, verified).  Other ports need `prop_request_change()` to work or an equivalent helper; otherwise `Dim` does nothing |
| Eye sensor | `display_sensor` (`PROP_DISPSENSOR_CTRL`) | no sensor guard; the wake burst is used |
| Info LED | `info_led_blink()` | no per-shot blink while the panel is off |

The config helpers are in `intprog.c` and exposed through `intprog.h`:

```c
void ip_config_save_defer(int defer);
int ip_config_save_in_progress(void);
unsigned int ip_config_save_done_ms(void);
```

They make the module linkable when the fork-specific config API is missing.

## Porting steps

1. Add `interval.o` to the core build (`src/Makefile.src` is already done in
   this fork). `src/interval.c` owns the state machine.
2. Enable `FEATURE_INTERVALOMETER` in the port's `features.h`.
3. Confirm `FEATURE_INTERVAL_PROGRESS` is defined after including
   `interval.h` / `shoot.h`.
4. Decide the config-save path:
   - port `config_save_defer()` / `config_save_done_ms` and define
     `FEATURE_CONFIG_SAVE_DEFER` / `FEATURE_CONFIG_SAVE_STATE`, or
   - leave the macros undefined; the module helpers degrade to no-op / 0.
5. Battery:
   - Without `CONFIG_BATTERY_INFO`, the battery menu entry and icon are
     omitted.
   - With `CONFIG_BATTERY_INFO` but no percentage, derive bars from the
     percentage. For a 3-bar body define `CONFIG_BATTERY_LEVEL_BARS` and
     provide `GetBatteryLevelBars()` / `GetBatterySecondsPerPercent()`.
6. BMP:
   - Use `BMP_SCREEN_WIDTH` / `BMP_SCREEN_HEIGHT` for layout.
   - The cache is `BMP_VRAM_SIZE` bytes and is copied in full.
   - Band offsets use `BM(0, y)` and `BM(0, y + h)`.
   - If `bmp_vram_idle()` is null, the page renders to `bmp_vram_real()`
     instead.
7. Front buffer:
   - On `CONFIG_5DC`, the wrappers are no-ops. The page may not hold Canon's
     screen; test it before shipping.
8. Menu:
   - The module registers under `menu_add("Intervalometer", ...)`.
   - If the port's intervalometer menu has another name, change `ip_init()`
     and `ip_deinit()` in `intprog.c`.
9. Logging:
   - The log path is `B:/ML/LOGS/INTPROG.LOG` with `ML/LOGS/intprog.log` as a
     fallback. Adjust `intprog_log.c` if the card root differs.

## Display power saving

`Progress Screen -> Display` adds `Keep on`, `Dim 10/30/60s` and
`Off 10/30/60s`.  It only applies while the intervalometer is running; the
armed page stays visible.  The idle timer restarts on a real key, menu close
and the start of a run; shots do not restart it.  Shutter-family keys are
ignored while running: the intervalometer's Canon release can surface both as
half/full-shutter key events and as SW1/SW2 pulses, and either would reset the
timer (and wake the page) once per shot.  Other keys still wake the page.

- `Dim` writes `PROP_LCD_BRIGHTNESS` through `set_backlight_level(1)` and
  remembers `backlight_level` for the restore.  On the 450D,
  `set_backlight_level()` calls the verified
  `prop_change_lcd_brightness_450d()` helper (`0x02040000`, 4 bytes, 1..7);
  the generic `prop_request_change()` is still compiled out.  Other ports need
  their own working brightness write.  If the property is unsupported the
  value stays at 0/1 and the module logs `display dim skipped` once.
- `Off` calls Canon's `display_off()` (`TurnOffDisplay`).  The page stays
  active and cached; `ip_draw_update()` skips the copies while the panel is
  off, and the first tick after a wake copies the cache.
- Any key wakes the page through `CBR_KEYPRESS_RAW` (fake/internal events are
  filtered out with `IS_FAKE`); the first press is consumed, and auto-repeats
  are swallowed for 500 ms so holding the key does not cancel the run.
- `ip_draw_refresh()` forces a full render on wake so the countdown is not
  stale.
- If Canon restores the panel after its own shot blanking, the module calls
  `display_off()` again (at most every `IP_RESLEEP_MS`) instead of treating it
  as a failed sleep.  The re-sleep does not count as user input and does not
  restart the timer.
- When `p.running` drops, `ip_display_restore()` undims/wakes the panel so the
  armed page is visible again.
- The module only asks Canon to wake the panel for a 3 s window after the page
  becomes wanted, never while `display_sensor` says a face is at the
  viewfinder, and never after a sleep the module requested.  It does not fight
  a user's DISP press.  If a port reports the sensor with the opposite
  polarity, invert `ip_sensor_blocks_wake()`.
- While the panel is off, `CBR_INTERVALOMETER` sets a flag and the worker task
  blinks the info LED once per shot.  The blink is done in the worker task so
  the shooting task is not delayed.

If `set_backlight_level()` or `info_led_blink()` does not exist on a port,
compile out the menu entries rather than the whole page.  The call sites are
`ip_display_wake()`, `ip_display_sleep()` and `ip_display_restore()`.

## Making the module a stub instead of #error

If the module must be distributed for ports without the progress API:

1. Remove the `#error` from `intprog.h`, or guard it with a separate macro.
2. In `ip_init()`, register a single menu entry:

```text
Progress Screen: not supported on this port
```

3. Do not start the worker task, do not allocate the cache, and do not call
   the interval API.
4. Keep the module name and the `Will load on:` output valid for the port.

A stub is usually only worth it if users will install the module on a port
that cannot run it. A clear build error is simpler.

## Testing checklist

- [ ] core builds, `interval.o` is linked
- [ ] module builds and prints `Will load on: <port>`
- [ ] menu: Intervalometer -> Progress Screen -> Enable
- [ ] page appears after the menu closes
- [ ] background is opaque; no Canon screen through it
- [ ] values update: shots, remaining, NEXT, TIME LEFT, Tv/Av/ISO
- [ ] cancel key stops the intervalometer
- [ ] MENU/PLAY stop path still works
- [ ] display off/on keeps the page ready and restores it
- [ ] `Off` stays off: no immediate self-wake after `display sleep`
- [ ] internal/fake events do not count as user input (RAW keypress filter)
- [ ] armed page (enabled, not running) never dims or sleeps
- [ ] a run sleeps after the timeout; intervalometer shots do not reset it or wake the page
- [ ] `run idle=` grows during a run; `ignore shutter key=1/2` shows the release events are filtered
- [ ] `dmode=` in `state` shows the selected Display value
- [ ] if Canon restores the panel after a shot, `display re-sleep` puts it back
- [ ] stopping the run restores the panel
- [ ] `Display -> Off 10s`: panel turns off, any key wakes it with fresh values
- [ ] first press on a dark page only wakes; it does not cancel or open a menu
- [ ] holding the wake key does not cancel or stop the run
- [ ] `Display -> Dim 10s`: the panel dims to level 1 and is restored on a key (450D uses the verified brightness helper)
- [ ] no wake fight while the eye sensor reports a face
- [ ] per-shot info-LED blink while the panel is off
- [ ] menu/playback while dimmed or off restores the panel
- [ ] color settings apply and persist
- [ ] battery icon matches the port's battery API
- [ ] stop-after and unlimited modes
- [ ] long run: no cache corruption, no repeated full redraws

If the port has no idle buffer, watch for flicker or a split page. The fallback
draws directly to the visible buffer, which is acceptable only if the real BMP
pointer is stable on that port.

## 450D-specific behaviour

- The page renders into the idle buffer to avoid a split render when the real
  BMP pointer changes mid-frame.
- The ML 4-bit palette is forced after every cache copy.
- The battery reports 0..3 charge bars, not a percentage; the icon uses three
  segments. The 108 s/% fallback gives a rough 3 h estimate.
- The display can be off because of Canon's LCD proximity sensor; the module
  wakes it and keeps the cache ready.
- See `PHOTO_MODE_WINDOWS.md` for the opaque-window recipe and `PITFALLS.md`
  18A for the battery bars.

## Troubleshooting

| Symptom | Likely cause | Fix |
|---|---|---|
| Module fails to build | `FEATURE_INTERVAL_PROGRESS` missing | port `src/interval.c` API or add a stub |
| Module loads but page never appears | idle buffer null and real buffer null, display off, or `ip_show` off | check `INTPROG.LOG`; verify `ip_show`, `DISPLAY_IS_ON`, `bmp_vram_real()` |
| Page background transparent | real BMP pointer changed during render, or palette not forced | use idle-buffer render; force `set_ml_palette()` after each copy |
| Labels blink | palette reset by Canon | force the palette after each copy |
| Battery row missing | `CONFIG_BATTERY_INFO` not defined | define it or accept no battery |
| Battery shows 3% on a full battery | port reports bars, not percent | define `CONFIG_BATTERY_LEVEL_BARS`; map bars |
| `%/h` is garbage | divide by zero in the battery estimate | guard the divisor; skip auto-learn on bar-only bodies |
| Page appears after the save | config deferral unavailable | expected; provide `config_save_defer()` or accept the wait |
| Menu entry missing | core menu is not named `Intervalometer` | adjust `menu_add` in `intprog.c` |
| `Dim` does nothing | brightness property unavailable, wrong ID, or the write rejected | 450D: verify `prop_change_lcd_brightness_450d` and `len == 4`; check for `display dim skipped`; otherwise use `Off` |
| Panel does not turn off | `TurnOffDisplay` blocked by the front-buffer gate on that port | deactivate the page (`ip_draw_deactivate()`) before `display_off()` and re-render on wake |
| Panel wakes by itself | Canon restores the panel after its shot blanking, or the eye sensor turns it on | expected during a run; the module re-issues `display_off()` (log `display re-sleep`).  A key clears the state |
| Page stale after wake | full render not forced | ensure `ip_draw_refresh()` is called from `ip_display_wake()` |
