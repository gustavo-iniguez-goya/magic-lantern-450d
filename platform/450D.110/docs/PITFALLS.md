# Magic Lantern 450D.110 - pitfalls and hard-won lessons

This file collects the failures, crashes, freezes and misleading symptoms found
while bringing up ML and the video modules on the 450D.  It is intentionally
practical: each item lists the symptom, the cause, and the rule to follow.

Target: Canon EOS 450D, firmware **1.1.0**, ML port `450D.110`.

Format:
- It must contain only ASCII characters.
- Whenever a new verified claim is added, review and update previous mentions.

Do not consult sources from the Internet, all the sources you need are in this directory.

---

## 1. Boot, symbols and modules

### 1.1 The `.sym`, `autoexec.bin` and module must come from the same build

**Symptom:** `lv` reads `0x80000006` / `-2147483642`; modules misbehave, the GUI
freezes, or the camera crashes after loading a module.

**Cause:** a stale `ML/modules/450D_110.sym` was used with a newer
`autoexec.bin`. The module loader resolves external symbols such as `lv` from
the `.sym`, so a wrong `.sym` makes `lv` point at a Canon property (in this case
`PROP_APERTURE`) instead of the live-view flag.

**Rule:** always install the trio from one build:

```
autoexec.bin
ML/modules/450D_110.sym
ML/modules/*.mo
```

Check that `lv` in the `.sym` is a small data symbol, not a property value.
The address changes between builds; do not hardcode it.

### 1.2 Module names are limited to 8 characters

`MODULE_NAME_LENGTH` is 8. The directory may be longer than the module name:

```
modules/timelapse_video/ -> MODULE_NAME=tl_video -> tl_video.mo
```

### 1.3 Do not register unused property handlers in modules

**Symptom:** `lv` becomes a property value, the GUI freezes, or the camera
misbehaves as soon as the module is loaded.

**Cause:** old `mj_rec` registered `PROP_ISO`/`PROP_SHUTTER` handlers it did not
use. On this port that corrupted the core property-handler list.

**Rule:** a module should register only the property handlers it actually
needs. The current `mj_rec`/`tl_video` modules register none.

### 1.4 Avoid heavy work in module init

**Symptom:** the module disappears on the next boot, or the camera crashes
during startup.

**Cause:** patching ROM, allocating 16 MB, creating tasks or touching the card
very early can starve Canon's startup tasks.

**Rule:** module init should only register menus/configs. Patch ROM, allocate
FIO buffers and create worker tasks lazily, when the user starts the feature.

### 1.5 `CBR_SHOOT_TASK` does not fire on this 450D port

**Symptom:** module CBR code never runs.

**Rule:** use a dedicated poll task (`task_create`, priority `0x1a`, stack
`0x4000`) and poll every 50-100 ms. Do not rely on `CBR_SHOOT_TASK` for modules
on this camera.

`CBR_PRE_SHOOT` was also never invoked.  It is now called from the
intervalometer path in `shoot.c` immediately before an iteration takes its
picture (the check is after the menu/half-shutter guards and before
`take_fast_pictures`).  `tl_video` uses it to apply the JPEG frame size before
the first release.  It is not called for manual shutter presses.

### 1.6 Do not call FIO or `NotifyBox` from a fresh module task

**Symptom:** the poll task stops before reaching its loop, or the GUI freezes.

**Cause:** FIO from a freshly-created task can block, and `NotifyBox` from a
non-GUI task can deadlock the display.

**Rule:** no card I/O or `NotifyBox` from a module task. Use
`DryosDebugMsg`, `bmp_printf` or a menu status value instead. Card I/O belongs
in a low-priority worker, never in the menu redraw path.  `mj_rec`'s
`B:/ML/LOGS/MJREC.LOG` is therefore optional and **Off by default** (`mj.rec.log`,
Movie -> Start recording -> Log); use `ML_TRACE` for normal diagnostics.

### 1.7 Module submenus are keyed by name

**Symptom:** a module submenu opens the global menu of the same name, or its
entries appear there.

**Cause:** submenus are resolved with `menu_find_by_name(entry->name, ...)`,
so the name must be globally unique.  An entry named `Debug` merges its
children into the global `Debug` menu (registered by `src/patch.c`,
`src/mem.c`, `src/module.c`, ...) and selecting it opens that menu instead of
the module's children.

**Rule:** give module submenus unique names (`Capture debug`, `PS debug`, ...).
Do not reuse the top-level menu names: `Shoot`, `Expo`, `Focus`, `Display`,
`Audio`, `Movie`, `Debug`, `Prefs`.

---

## 2. Crashes, freezes and how to diagnose them

### 2.1 `log000.log` is Canon's DryOS log, not an ML crash dump

**Symptom:** `log000.log` shows `ExternalError 99`, `Disp Error : 99`,
`StartErrForCameraApp`, `GUI_Control_Post(-7)`, etc.

**Cause:** ML's `crash_log_step()` sees `ErrForCamera_handler` and calls
`dumpf`, which writes Canon's internal log. It contains no ML stack trace.

**Rule:** do not expect a stack trace. Error 99 is Canon's generic camera
error and can be hardware (shutter/mirror/lens/battery/card) as well as
software. `GUI_Control_Post(-7)` means ML's `MLEV_REDRAW` was rejected while
Canon owned the display.

### 2.2 `dm.log` is unreliable and is not saved on a freeze

**Symptom:** `dm.log` is full of ENGIO noise, or there is no `dm.log` after a
GUI freeze.

**Cause:** the DryOS message buffer fills with Canon `ENGIO` messages, and a
hard GUI freeze never reaches the save path.

**Rule:** for freezes, use an on-screen marker, a RAM trace displayed in the
menu, or a separate low-priority task writing a small trace file. Do **not**
write the trace from the menu task.

### 2.3 Error 99 can be hardware

**Symptom:** error 99 while merely browsing menus, with no ML assert.

The log showed a shutter counter of about 3.95 million and a third-party
18-270 mm lens. Error 99 can be the shutter/mirror assembly, lens aperture
unit, battery or card.

**Rule:** if the camera errors with ML disabled (or with a clean card and a
different lens), treat it as hardware, not an ML regression.  On this port,
however, read 2.4 first: every Err99 investigated so far has been ML-related.

### 2.4 Do not default to "bad SD card" on this port

Every Err99 investigated on this 450D so far was traced to ML/display
behaviour.  The SD card, battery and lens were tested and cleared.

The following Canon log lines have been observed **without** a card fault and
are not evidence that the card is failing:

```text
[SD] sdTrySendCommand1: Timeout
[CFS] Mini Info. (0x1000000e)
```

**Rule:** do not replace the card or blame hardware first.  Reproduce with a
known-good card/lens/battery and with ML disabled.  If the error disappears
with ML disabled, or correlates with an ML feature drawing into the shared
BMP, treat it as an ML regression until proven otherwise.

---

## 3. Canon menu, ML menu and GUI state

### 3.1 `close_canon_menu()` must close the piggybacked Canon menu

**Symptom:** after closing the ML menu, Canon's main menu remains visible; ML
then freezes, or the camera reports error 99.

**Cause:** `piggyback_canon_menu()` opens Canon's menu as a backdrop. On this
port `gui_state` becomes `GUISTATE_MENUDISP`. The old `close_canon_menu()`
returned early in that state, leaving Canon's menu open, then ML re-enabled the
front buffer and called `redraw()` over it.

**Rule:** track whether ML opened the Canon menu. If it did, close it
explicitly with the MENU button and wait until `gui_state` leaves
`GUISTATE_MENUDISP`. Do not close a genuine user-opened Canon dialog.

### 3.2 Never send `MLEV_REDRAW` while Canon's menu is displayed

**Symptom:** `GUI_Control_Post(-7)` in `log000.log`, GUI freeze.

**Cause:** Canon rejects `GUI_Control(MLEV_REDRAW)` while `gui_state` is
`GUISTATE_MENUDISP`.

**Rule:** `redraw()` must skip the request in that state:

```c
if (gui_state == GUISTATE_MENUDISP) return;
```

### 3.3 Do not open `NotifyBox` from a menu callback

**Symptom:** freeze when selecting an entry that is supposed to show a warning.

**Cause:** a dialog opened from inside the menu redraw can leave Canon's GUI in
a bad state.

**Rule:** use `MENU_SET_WARNING(...)` in the entry's update function, not
`NotifyBox`.

### 3.4 The menu help renderer has three traps

**Symptom:** freeze/crash as soon as a menu entry with many or long choices is
selected (for example **Expo -> Picture Style**, or
`Shoot -> Intervalometer -> Timelapse video -> Output dir`).

**Cause 1:** the automatic second help line did:

```c
int len = bmp_string_width(FONT_MED, help2);   // help2 was NULL
```

**Cause 2:** even with the NULL fixed, printing all 9 Picture Style choices as
one long justified line crashes the 450D font backend.

**Cause 3:** five choices are enough if the labels are long. `Output dir`
generated:

```text
Same as stills / B:/DCIM / B:/DCIM/TL_VIDEO / B:/ML/VIDEO /
```

That is 60 characters at `font_med.width` 12 px = 720 px.
`print_help_line()` enables `FONT_ALIGN_JUSTIFIED` above
`720 - 2*10 = 700` px, which crashes the 450D font backend. The line also ended
with a dangling `" / "` because the loop stopped before the last choice.

**Rules:**

- build the width from `help2_buf`, never from the possibly-NULL `help2`;
- only auto-list short choice lists (`num < 6`). The full list remains in the
  pickbox/submenu;
- check the width of the **candidate** line before appending, keep a margin
  below 700 px (the code uses 600 px), and trim a trailing `" / "` when the
  loop stops early;
- give long choice labels an explicit short `.help2` so the auto-list is
  bypassed entirely.
- long explicit module `.help` / `.help2` strings are also affected. On the
  450D, `print_help_line()` now truncates any line that exceeds the available
  width and appends `...` instead of enabling `FONT_ALIGN_JUSTIFIED`. Do not
  re-enable justification on this port without fixing the font backend.

### 3.5 Right-arrow edit mode must not hijack submenus

**Symptom:** pressing right on a submenu entry enters edit mode/pickbox instead
of opening or moving as expected.

**Cause:** the right-arrow handler enters edit mode for any entry with
`edit_mode`, including entries that also have `children`.

**Rule:** only do this when `!entry->children`.

### 3.6 Menu redraw loops

**Symptom:** the menu becomes slower and slower; dozens of redraws per second.

**Cause:** Canon calls `redraw()` often, and ML's menu redraw causes further
Canon display updates; the two can feed each other.

**Rule:** throttle the `gui_menu_shown()` path in `zebra.c` (the current code
allows one redraw per 200 ms). Menu key handling still forces a redraw.

---

### 3.7 `WINSYS_BMP_DIRTY_BIT_NEG` is correct on the 450D

The 450D value was long marked "not sure" because of the 40D cross-reference:

```c
#define WINSYS_BMP_DIRTY_BIT_NEG MEM(0x4D9C) //+ 40D: 0x5C50 not sure
```

It is correct. The 450D 1.1.0 ROM shows the window-system object at
`0x4D6C` (initialised by the code next to `../Window/Window.c`), with:

| Offset | Address | Purpose |
|---|---|---|
| `+0x2C` | `0x4D98` | winsys initialised flag |
| `+0x30` | `0x4D9C` | `WINSYS_BMP_DIRTY_BIT_NEG` (low-level draw skip) |
| `+0x34` | `0x4DA0` | refresh state flag checked by the winsys `End` routine |
| `+0x38` | `0x4DA4` | Canon `DisableRefreshCounter` |

Disassembly evidence (ROM1, base `0xFF800000`; the upper 8 MB of the dump is
a mirror of the first 8 MB):

```text
FF97C0DC:  str r3,[r8]            ; r8=0x4D98, r3=1; init done
FF97D5A0:  winsys begin           ; str 1 -> [0x4D9C] at FF97D5B0
FF97D5C4:  ... full-screen update ...
FF97D62C:  str 0 -> [0x4D9C]      ; winsys end: enable refresh
FF97C300:  ldr [0x4D9C]
FF97C308:  cmp r2, #0
FF97C30C:  bne skip_drawing       ; nonzero = do not draw
```

Older notes used a `0xFFC00000` base for ROM1 and therefore show these as
`0xFFD7....` addresses (offset by `+0x04000000`). With the real base,
`DryosDebugMsg` at `0xFFD07654` is file offset `0x507654` and references the
DM string at `0x507630`; the `0xFFD7....` addresses fall in erased flash.

An idle RAM dump matches: `0x4D98 = 1`, `0x4D9C = 0`. The compiled
`dialog_test.o` also writes `[0x4000, #0xD9C]`, i.e. `0x4D9C`.

Do not "fix" this address. `BMP_LOCK` is only ML's own recursive mutex; the
actual Canon redraw gate is this winsys flag.

There are two nearby fields that are easy to confuse with it:

- `0x4DA0` is read by the winsys `End` routine. It is set/cleared by the
  `0x4DA0` helpers at `0xFF97D66C` / `0xFF97D658`. When it is 1, `End` skips
  its full-screen blit and skips clearing `0x4D9C`. Canon's own wrapper
  clears it immediately before `End`, so it cannot be held externally.
- `0x4DA4` is the real recursive `DisableRefreshCounter` (the assert string
  at `0xFF97C130` is `DisableRefreshCounter > 0`). It is incremented by
  `0xFF97CAD8`, decremented by `0xFF97CA98`, and checked by the function at
  `0xFF97CC64` (the load is at `0xFF97CCA0`). Holding a baseline there still
  does **not** stop Canon's `End` full-screen blit, so it does not fix menu
  flicker either.

### 3.8 `CONFIG_KILL_FLICKER` is not a fix for the 450D

`CONFIG_KILL_FLICKER` was tried and does **not** work on this port:

- the 450D does not define `FEATURE_POWERSAVE_LIVEVIEW`, so the normal
  `idle_kill_flicker()` implementation is compiled out;
- a minimal fallback was added, but Canon still cleared `0x4D9C`;
- holding `0x4DA4` (`DisableRefreshCounter`) or enabling kill-flicker in normal
  LV produced a black screen because it blocks Canon's LV drawing;
- enabling it also made the menu invisible because Canon's full-screen
  `End` blit is not gated by these flags.

The current port does **not** define `CONFIG_KILL_FLICKER`. Do not re-enable
it as a quick fix for menu flicker; use the idle-buffer repaint described in
3.10.

### 3.9 `menu_redraw_flood()` must re-disable the front buffer

`menu_redraw_flood()` runs as a separate task and calls
`canon_gui_enable_front_buffer(0)` on every iteration. It can still be running
when `menu_open()` calls `canon_gui_disable_front_buffer(0)`, so its last
iteration can clear the flag again and let Canon paint its menu over the ML
menu. The flood now calls `canon_gui_disable_front_buffer(0)` once more at the
end if `menu_shown` is still true.

### 3.10 LiveView ML menu: Canon keeps repainting, use the idle buffer

**Symptom:** in LiveView the ML menu opens, then disappears or blinks every
0.5-1 s. In photo mode the same menu is stable.

**What does not work:**

- `SetGUIRequestMode(2)` is ignored while LV is running. The log still shows
  `gui=0 mode=0`.
- `SetGUIRequestMode(28)` does switch to `gui=6 mode=28`, but Canon keeps
  refreshing its LV UI and clears `0x4D9C` during each refresh.
- `PROP_HOUTPUT_TYPE = 0` is already the normal value in this situation;
  it does not stop the repaint.
- The MENU button does not open Canon's static menu while LV is running:
  `open_canon_menu()` returns with `opened=0 gui=0 mode=0`.
- `PauseLiveView()` can report `lv_paused = 1` even when its
  `PROP_LV_ACTION` write is ignored. The log showed `lv=1 paused=1`; do not
  trust `LV_PAUSED` alone, check that `lv` actually became 0.
  This is the **pause/resume** use of the property (`1` = stop/pause,
  `0` = resume) while LiveView is already running. It is unrelated to the
  forbidden `PROP_LV_ACTION = 0` **start** write described in 5.9 and 12.5.
- Holding `0x4DA4` or `0x4D9C` does not stop Canon's `End` full-screen blit.
- A full ML menu redraw takes **150-250 ms** in LV; redrawing periodically is
  exactly what makes it blink.

**What works:** render the menu once into the idle BMP buffer, then copy that
finished image back to the real buffer from a fast watchdog:

- `menu_redraw_do_inner()` draws with `bmp_draw_to_idle(1)` and leaves the
  finished menu in the idle buffer (`menu_idle_valid = 1`);
- before a new full redraw, the previous idle image is copied to
  `menu_backup`, so the watchdog can keep showing it during the 150-250 ms
  redraw (`menu_backup_valid = 1`);
- `menu_repaint_from_idle()` copies the idle or backup image to the real
  buffer with a single `memcpy` of `BMP_VRAM_SIZE` (86 KB);
- `menu_task` wakes every **10 ms** while the LV menu is open, re-arms
  `0x4D9C` before and after the copy, and calls the copy;
- full redraws in LV only happen on `menu_damage` (keypress/navigation), not
  periodically;
- `set_ml_palette()` must be re-applied on every repaint, or Canon's palette
  wins and the menu turns gray/violet.

Keep the original `GUIMODE_ML_MENU (lv ? 28 : 2)` for the menu layout. The
idle-buffer repaint is independent of the GUI mode; reducing the watchdog to
25 ms or reverting to full redraws brings the blink back.

### 3.11 Junkie mode changes the menu layout and persists

**Symptom:** the ML menu suddenly has different spacing, hidden tabs, inline
combo boxes instead of one-row submenu entries, and different colors.

**Cause:** `junkie_mode` was toggled by pressing MENU while the ML menu was
open. `junkie_mode` is `CONFIG_INT("menu.junkie", ...)` and is saved in
`magic.cfg`, so it survives reboots. The menu key trace shows `mode=16`
(the junkie bit).

This was triggered accidentally by an experiment that sent `BGMT_MENU` to
open Canon's menu while the ML menu was already shown; ML consumed it as
the junkie toggle.

**Fix:** press MENU once with the ML menu open to toggle junkie off, or edit
`ML/SETTINGS/magic.cfg` and set `menu.junkie=0`.

**Rule:** never send `BGMT_MENU` while the ML menu is open unless you intend
to toggle junkie mode.

### 3.12 Use the dedicated ML trace for GUI flicker

Canon's `dm.log` fills with class-0 `[ENGIO]`/`[DispCon]` chatter within
seconds and the ML messages are lost. For GUI/menu work use the dedicated
ML trace buffer instead:

- `ML_TRACE()` writes to the dedicated trace ring: 16 KB on the 450D
  (`CONFIG_450D`) and 64 KB elsewhere (class-independent);
- save it with **Debug -> Dump ML trace** to `ML/LOGS/ml_trace.log`;
- closing an LV menu also saves it synchronously;
- while tracing is enabled, a low-priority task snapshots the buffer to
  `ML/LOGS/ml_trace_live.log` every 5 s (skipping menu/recording) so the last
  traces survive an Err99/reboot;
- log `lv`, `gui`, `mode`, `menu_shown`, `bmp`, `fb`, `idle`, `disp`,
  `layout=... os=...` and redraw durations.

A useful trace line is `menu key 5 ... mode=16`; that is what identified the
junkie-mode layout change.

### 3.13 Intervalometer label uses the shared status strip

The countdown label (`x=10`, `y=461`, 20 px) and the intervalometer notices
are drawn on the shared bottom text strip described in **3A**. This section
keeps only intervalometer-specific behaviour:

- the label shows the countdown and the number of pictures taken, or
  `waiting for half-shutter` / `waiting for first picture` before a run;
- notices such as `"Intervalometer stopped."` and the C.Fn-9 mirror-lockup
  warning go through `interval_bar_message()`, which maps to
  `statusbar_message()` on this port and to `NotifyBox()` elsewhere;
- notices are permanent (`duration_ms = 0`) and are cleared when a new
  intervalometer run starts;
- a transient status message replaces the countdown while it is active.

See 3A for the strip geometry, the 10 ms redraw, colour sampling, the
pseudo-bold renderer, the erase/background snapshot and the font structures.

### 3.14 Keep 450D-only code in the port layer

The shared `src/` tree is upstream ML and is built for every model. Camera
particularities belong in one of these places:

| what | where |
|---|---|
| hardware addresses, display positions, `GUIMODE_ML_MENU` | `platform/450D.110/consts.h` |
| feature switches | `platform/450D.110/features.h` |
| file/path length policy (20 per component, 254 total) | `platform/450D.110/features.h` (`CONFIG_FIO_PATH_LIMITS_450D`) + `platform/450D.110/fio-names.c` |
| whole-file overrides (`cfn.c`, `gui.c`, `init.c`) | `platform/450D.110/<name>.c` (same basename wins over `src/<name>.c`) |
| small tweaks in shared code | `#if defined(CONFIG_450D)` block plus a neutral `#else` fallback |

Rules:

- Font aliases used only by the port go in `consts.h`. The `FONT_DYN(n, ...)`
  list in `src/bmp.h` must match the `font_by_name()` order in
  `_load_fonts()`, so do not add model-specific IDs there.
- Shared call sites must compile for every camera, even where the feature is
  disabled: `interval_bar_message()` falls back to `NotifyBox()` outside
  `CONFIG_450D`.
- A new platform-only source file must be added to the build list
  (`ML_SRC_EXTRA_OBJS`); a same-name override needs no registration.
- Put large camera-specific implementation blocks in `platform/<camera>/`
  and keep only a tiny guarded hook in shared code. The 450D interval bar is
  the model: `platform/450D.110/interval_bar.c` owns the framebuffer/font
  code, while `src/shoot.c` keeps the intervalometer text building and calls
  `interval_bar_port_step()` under `CONFIG_450D`.
- Builds are **not** byte-reproducible: `platform/450D.110/version.c` is
  regenerated on every build (`FORCE` rule) and embeds `build_date`, so
  `autoexec.bin` hashes change even when the sources are identical. Compare
  disassembly (`objdump -d`) or `.sym`, not hashes, and always retest the
  450D-only behavior on hardware.

### 3.15 Intentional stub shims and aliases

Several entries in `platform/450D.110/stubs.S` and `platform/450D.110/dummy.c`
look wrong when compared with other ports or with plain libc, but are deliberate.
Do not "fix" them without a replacement that preserves the same ABI.

| Entry | Why it is intentional |
|---|---|
| `DM_TryPostEvent == DryosDebugMsg` (`0xFFD07654`) | The same alias is used on the 40D; Canon's DM function is the post/assert path. |
| `UnregisterEDmacCompleteCBR == PopEDmac` (`0xFFCADDC0`) | The 40D stubs use the same function for both; on these DIGIC III ports the complete-callback unregister is the pop path. |
| `free`/`_free` = `FreeMemory`, `malloc`/`_malloc` = `AllocateMemory` (`0xFFD16DB4`/`0xFFD16D74`) | The port uses Canon's VxWorks allocator, not the C library heap. They are not drop-in libc `malloc`/`free`. |
| `gui_main_struct` = `0x17500` | Canon's object starts at `0x17530`; ML's `struct gui_main_struct` expects `msg_queue` at `+0x30`, so the stub subtracts `0x30`. `platform/450D.110/gui.c` bypasses the stub and uses `0x17530`/`0x17534` directly. Do not use the stub as a raw Canon pointer. |
| `FIO_SeekSkipFile` | Implemented in `platform/450D.110/dummy.c` as `FIO_SeekFile(..., (int32_t)position, ...)`. Seeks are 32-bit and limited to <2 GiB (see 7.4 and 8A.6). |
| `FIO_RenameFile` | Implemented in `src/fio-ml.c` as copy + delete because `CONFIG_FIO_RENAMEFILE_WORKS` is not defined; slower and writes the card twice, but correct. |
| `TryPostEvent_end` / `TryPostStageEvent_end` | End addresses for patch/hook boundaries, not callable entry points. |
| `bmp_vram_info` | The stub points at `0x30A90`, which is a single VRAM pointer, not ML's `bmp_vram_info[]`. The active 450D VRAM pointer is `MEM(0x30970)`; core `bmp.c` uses that directly. Do not use `bmp_vram_info[1].vram2`. |
| `init_task` | Currently `0xdeadbeef`; it is a placeholder and must not be used. The card-boot build does not call it. |

`FIO_SeekFile` itself is the 32-bit primitive. `FIO_SeekSkipFile` must not be
used on files near or above 2 GiB.

### 3.16 Focus peaking: the core implementation was replaced by `lvfocus`

`FEATURE_FOCUS_PEAK` is **disabled** on this port (3.18); the `lvfocus`
module is an attempt to make it work on this port, but it's not finished yet.
Tested only with Tamron 18-270mm, which don't report focus distance. It needs
to be tested with a Canon lens.

This section and 3.16a/3.16b are kept as history: they record
the 4-bit BMP addressing and LV buffer geometry discovered while the core
feature was still enabled, but their conclusions about the image source are
superseded by 3.18.

**Original symptom:** `FEATURE_FOCUS_PEAK` was enabled, `focus.peaking=1`,
Global Draw was on, but no peaking dots appeared in LiveView.

**First cause:** upstream `focus_found_pixel()` only draws where the BMP pixel
is 0 or already equals `bvram_mirror`:

```c
if (pixel != 0 && pixel != mirror) return;
```

That assumes a separate ML overlay plane.  On the 450D the BMP is not the
LiveView image: in LV it is a blank 4-bit drawing surface (3.18), so the gate
was not the whole problem.  Zebra used the same gate and was disabled for the
same reason.  Pano works because it draws directly into the BMP and
saves/restores the affected pixels.

**Historical rule:** the `CONFIG_450D` branch skipped the
`pixel != 0 && pixel != mirror` test, kept the `mirror & 0x8080` cropmark
guard, and restored dirty pixels only when they still equal the mirror value
(`B1 == M1 && B2 == M2`).  That branch is compiled out while
`FEATURE_FOCUS_PEAK` is disabled; do not re-enable it (3.18).

Do **not** call `bmp_vram()` from a draw loop unless the addresses and mode
gate are correct.  Changing the palette while Canon is entering
playback/quick review can trigger error 99.

### 3.16a The 4-bit BMP needs 4-bit addressing (historical)

Upstream `focus_found_pixel()` is written for the 8-bit DryOS BMP:

```c
uint16_t *b_row = (uint16_t*)(bvram + BM_R(y));
int x_half = x >> 1;
```

On the 450D VxWorks BMP, `BM_R(y)` is `y * BMPPITCH` but the 4-bit buffer
row is `(y/2) * BMPPITCH`; `b_row[x_half]` also lands at roughly `2x`.
The result is peaking drawn at ~`(2x, 2y)`, a horizontal band of gray dots,
and writes past `BMP_VRAM_SIZE` for `y > 240` - which caused Err99 crashes.

Use the same addressing as `bmp_putpixel_fast()`:

```c
int offset = (x >> 1) + (y >> 1) * BMPPITCH;
uint8_t *p = bvram + offset;
uint8_t vcolor = D2V(color) & 0x0F;
uint8_t color4 = (vcolor << 4) | vcolor;
p[0] = p[BMPPITCH] = color4;
```

Store the two original bytes and restore them only while both still equal
`bvram_mirror`.  Apply `D2V()`; the BMP stores VxWorks palette indices, not ML
logical colours.  This addressing fix is correct and remains in the
compiled-out 450D branch, but it does not make the BMP an image source (3.18).

### 3.16b The 450D LV buffer is 1024x680, pitch 2048 (historical)

`src/vram.c` used a 768x680/pitch-1536 guess for the 450D.  The real buffer is
1024x680 YUV422 (UYVY):

```text
YUV422_LV_BUFFER_2 - YUV422_LV_BUFFER_1 = 0x154000
                                        = 1,392,640 = 1024 * 680 * 2
```

With pitch 1536, focus peaking scanned the wrong stride: every row drifted
512 bytes into the next, producing a horizontal band of dots and a constant
`n_over` even at threshold 255.  Use 1024x680/pitch 2048 on `CONFIG_450D`.

Also use the **current** buffer from `get_yuv422_vram()->vram`, not the fixed
`YUV422_LV_BUFFER_DISPLAY_ADDR`.  On this port the fastrefresh selection was
also wrong: `YUV422_LV_BUFFER_DISPLAY_ADDR` is fixed to
`YUV422_LV_BUFFER_1`, so `get_yuv422buffer(2)` returned
`YUV422_LV_BUFFER_3`, which is only `YUV422_LV_BUFFER_1 + 4` and is not a
real frame.  `get_fastrefresh_422_buf()` now returns
`YUV422_LV_BUFFER_1` on `CONFIG_450D`.

The real BMP buffer can also alternate.  The peaking dirty-pixel offsets are
only valid for the buffer they were recorded from; if `bmp_vram()` returns a
different pointer, drop the dirty list instead of restoring into the new
image.

The LV buffer is written by DMA.  Read it through the **uncacheable** alias
(`UNCACHEABLE(get_yuv422_vram()->vram)`); the cacheable alias can stay stale
and produce a constant edge map even when the pointer and pitch are correct.

Neither fixed YUV buffer contained the live image, and scanning the BMP gave
`max_e=0` (3.18).  An experimental 450D scan mapped the BMP nibbles to luma
through `RGB_Palette[]` and ran a Laplacian, but it was reading a blank
drawing surface, so it could not produce peaking.  The live image is the
LiveView JPEG buffer.  The geometry above is still the correct description of
the YUV buffers; it is just not a peaking source.

The **Focus Peak** menu entry used to depend on `DEP_GLOBAL_DRAW`, which left
it permanently disabled in photo mode and while the ML menu was open (LV is
paused).  That was a real bug, but the whole core feature is now disabled; use
`DEP_LIVEVIEW` (or no dependency) if similar drawing features are added.

### 3.17 `dialog->handler` is at +0x7C on the 450D

**Symptom:** `lv` is 1 in LiveView, but `liveview_display_idle()` returns
false; histogram, vectorscope, zebra and focus peaking never draw. A trace
shows `handler=0` while `exp=ff8c2350`.

**Cause:** `struct dialog` in `dialog.h` describes `handler` at offset 0x60,
but the 450D's real handler is at **+0x7C**. `dialog.h` already defines
`DIALOG_HANDLER_OFFSET 0x7C` and `dialog_get_handler()`, but
`liveview_display_idle()` still compared `dialog->handler` directly.

**Rule:** always use `dialog_get_handler(dialog)` / `dialog_set_handler()`
when reading or replacing the current dialog handler on the 450D. Do not use
the `dialog->handler` field directly.

### 3.18 Focus peaking on the 450D: use the LV JPEG, not YUV/BMP

The upstream `FEATURE_FOCUS_PEAK` implementation cannot work on this port.
It is now **disabled** in `platform/450D.110/features.h`; use the `lvfocus`
module instead (**Focus -> LV Focus Peaking**).  Here "BMP" means the shared
4-bit display/drawing buffer (3A.2); in LiveView it is blank and is not the
live image.

What was measured on hardware:

- `YUV422_LV_BUFFER_1` and `_2` (`0x1dcefc64` / `0x1de43c64`) do **not**
  contain the live image.  Samples at a fixed offset stayed at `0xF0`, and
  the edge count was a constant 576 with the threshold at 255.
- The BMP is a **transparent 4-bit drawing surface** (an overlay in the loose
  sense, not a separate hardware plane): bytes at the top-left and centre were
  `0x00`, and scanning it gives `max_e=0`.  It is not the image source.
- The live image is the **LiveView JPEG buffer**:

  ```c
  lvsize = MEM(0x8304);
  lvbuf  = MEM(0x8308);   /* observed 0x174040c8 */
  ```

  `lvsize` changes on every frame (observed 147-263 KB).  This is the same
  source `mj_rec` records.

The `lvfocus` module:

- polls `MEM(0x8304)`/`MEM(0x8308)` while in LV;
- copies the JPEG (lazily allocated `fio_malloc` buffer, <=320 KB);
- **picojpeg 1/8 is the default**; **picojpeg 1/4 (slow)** uses the
  picojpeg2 true 1/4 luma path (`reduce=2`, 2x2 per 8x8 block) and falls back
  to 1/8 only if a decode exceeds 6 s;
- **ROM 1/4 / ROM 1/8** were tried and removed from the menu.  During active
  LiveView the type-1 job returns success but **never writes the output
  buffer** (500 ms sentinel poll stayed `0xA5`).  `mjplay` decodes the same
  mj_rec JPEGs correctly in photo/playback, so the format and core path are
  fine; Canon's LV display pipeline owns the engine.  There is no usable ROM
  decode path while LV is active;
- the fixed **LV YUV buffer** was tested and removed from the menu:
  `get_yuv422_vram()->vram` / `YUV422_LV_BUFFER_1` (`0dcefc64`, pitch 2048)
  returned a static high-contrast pattern.  The type-4 `YuvResizing` probe
  (`romjpeg.capture=1`, post capture hook in LV) captured **0 posts**, so the
  LV display path does not use the IMPD queue either.  Both fixed buffers
  (`uv1=55076833`, `uv2=6afd2a1b`) stayed constant across frames; there is no
  live YUV surface.  Fast decode measures **2.2-4.3 s/frame** for the current
  250 KB LV JPEG, so the overlay updates about every 2.5 s; the draw task
  keeps the last mask visible between decodes;
- uses a Laplacian gradient on the luma and maps edges to the 720x480 BMP;
- stores/restores the two original overlay bytes per block, and drops the
  dirty list if the BMP buffer changes;
- menu: **Focus -> LV Focus Peaking**, with Enable, Sensitivity, Sharpness,
  Color, Rate (100/200/500 ms), Decode (Fast 1/8, Detail 1/4), ROI,
  Show status, Beep on focus.

The ROM decoder is no longer linked into `lvfocus`; the module is picojpeg
only.  The core `jpeg_rom_*` functions and the debug-fill/overlap safeguards
remain for the still-image modules.

ROM buffer callers must flush the JPEG copy **before** the call and pass the
DMA/uncached alias, not `CACHEABLE()`.  `jpeg_rom_decode_buffer()` creates the
PackMemory suite before its internal `clean_d_cache()`, so if the source is
still only in the D-cache the engine reads the previous contents of that RAM.
The visible symptom is a frozen luma plane: `dt` tracks the changing JPEG size
but `edges`, `thr` and `score` stay identical, and the overlay shows horizontal
lines from stale memory.  This was found while `lvfocus` still linked the ROM
decoder; it no longer does, but the rule applies to every buffer caller.
`rj_dec_run()` also rejects an output allocation that overlaps the JPEG source
(the output and source are both `MEM_TEMPORARY`), and
`jpeg_rom_debug_fill_output` (debug only, default 0) fills the output with
`0xA5` so a caller can detect that the engine left the buffer untouched.

`FEATURE_FOCUS_PEAK` is off, so the old core `peak enter` / `peak gate` /
`peak wait` traces are no longer emitted.  Peaking is edge-based: a bright
laptop screen can dominate until its edges actually blur.  Detail (true 1/4)
resolves blur better but is slower.

The edge metric is a Laplacian with an adaptive percentile threshold:
`Sensitivity` is the percentage of pixels highlighted (higher = more), so it
adapts to bright and dim scenes instead of using a fixed absolute threshold.
The Laplacian is clamped to 255 **before** the histogram; otherwise the
percentile can land above 255 while the stored map is clamped to 255, and the
mask silently draws nothing (`thr=256`, `edges=0`).

`Sharpness` adds a blur gate.  For each pixel, `L` is the Laplacian and
`G = |right-left| + |down-up|` is the slope.  A sharp step has a large `L` for
its `G`; a blurred ramp has a small `L` for its `G`.  The gate is the
division-free comparison

```text
L * 256 >= s_min * (G + 8)
```

with `s_min = 20 + Sharpness * 2`.  Ineligible pixels are forced to zero and
excluded from the mask.  Synthetic edge profiles give L/G ratios of about 100
for a step, 43 for 1 px blur and 24 for 2 px blur; the default `Sharpness=30`
(`s_min=80`) keeps sharp edges and mild blur, and 50 (`s_min=120`) starts
rejecting 1 px blur.  `[LVF]` logs `smin=` and `elig=` (eligible pixel count)
for tuning.

Decoding and drawing are separate tasks.  A low-priority decode task fills a
thresholded **1-bit edge mask** and publishes it; a fast draw task repaints
the cached mask every ~20 ms.  Two masks are used (front/back) so a decode
cannot tear the mask being drawn.  This is why the dots stay visible instead
of blinking once per decode interval.  `ROI = Centre 50%` restricts both the
threshold and the mask to the centre of the frame.

`[LVF]` logs `n=` (decode counter), `dt=`, `mode=` (0 = Fast, 1 = Detail),
`edges=`, `thr=`, `smin=`, `elig=`, `roi=`, `score=`, `fmax=`, `stable=`,
`fq=`, `green=`, plus `fd=` and `fl=` from `lens_info.focus_dist` /
`focal_len` (`PROP_LV_LENS`).  `[LVF2]` logs the Canon focus properties.  On
the tested 18-270 mm `fl=18` but `fd=0`; a Canon lens may report distance, so
this is worth checking before treating it as a body limitation.

`lvfocus` also provides a software focus aid: it measures Laplacian energy
inside an expanded AF-frame region, keeps a decaying recent maximum, and
shows `f<0..100>` in the status.  The AF frame is outlined green/yellow/red
from that score, a small bar shows the quality, and an optional beep/info-LED
fires on entering the green zone.  The score uses only the LV JPEG, so it
works with lenses that do not report `fd`.  `get_afframe_rect()` in
`src/shoot.c` provides the AF frame in **normalized 720x480** coordinates;
convert with `N2BM_X()` / `N2BM_Y()` before drawing, because `bmp_draw_rect`
and `bmp_fill` take BMP pixel coordinates.

Two details are essential for a usable score:

- the decaying maximum has a floor (`12`), otherwise a flat scene clamps it
  to 1 and reports `fq=100` (observed `score=1 fq=100`);
- the green zone also requires a minimum absolute score (`8`), so a
  featureless frame cannot show green;
- green additionally requires the score to have **stopped climbing** for two
  decodes (`stable`), otherwise the first frame of every focus sweep is the
  sharpest so far and the indicator would be permanently green; there is
  hysteresis (90% to enter, 80% to stay).
- at Fast 1/8 the AF frame is only a few pixels, so the measured region is
  expanded by 50% on each side with a minimum of 1/5 of the luma width/height.

The focus box and bar are drawn through the same save/restore overlay list as
the peaking dots, so disabling the module does not leave them on screen.
`Status` shows `f<quality>*`; the `*` means the green-zone criteria are met.

Module tracing is compiled out unless the module build defines
`CONFIG_DEBUG_INTERCEPT`.  Modules do not inherit `Makefile.user`, so
`modules/lvfocus/Makefile` sets `MODULE_CFLAGS += -DCONFIG_DEBUG_INTERCEPT`;
otherwise `ML_TRACE()` expands to nothing and `[LVF]` lines never appear.

Do not re-enable `FEATURE_FOCUS_PEAK`: its YUV scan and BMP scan both read
non-image data on this body, and its core menu/draw path conflicts with the
module.  The useful core fixes from that work (`dialog_get_handler()` and
the 4-bit BMP addressing notes) remain.

picojpeg is shared: `modules/3rdparty/picojpeg2/` is the single source tree for
`bolt_det`, `lvfocus`, `pano`, `sharpstk` and `stacker`.  Each module includes
`modules/3rdparty/picojpeg2/picojpeg.mk`, which adds the include path, the
`vpath` and the per-module `picojpeg.o` build (with `-O2`).  No module has a
local `picojpeg.c`/`.h` and no module links another module's object.  The
`*-noopt` / `bolt_det-noop` directories are comparison controls and keep their
own copies.  `modules/3rdparty/picojpeg/` is an unreferenced pre-optimisation
archive.

### 3.19 A two-item dynamic combobox is treated as a boolean

**Symptom:** a menu entry whose `choices` and `max` are filled at runtime shows
left/right cycling, but SET does not open a pickbox.

**Cause:** `IS_BOOL()` returns true whenever `max - min == 1`. With exactly two
scanned folders, the entry is treated as a boolean, so SET toggles the value
instead of entering edit mode.

**Rule:** when a dynamic list has more than one item, set
`entry->edit_mode = EM_MANY_VALUES` in the update function. That forces SET
onto the edit-mode/pickbox path even when there are only two entries.

---

### 3.20 Reliable generic LV overlay: fast repaint, not a lock

Canon's 450D clears or repaints the 4-bit BMP overlay during LiveView. There is
no `Kill Canon GUI` menu on this port (3.8), and holding `0x4D9C`/`0x4DA4`
does not stop the full-screen `End` blit and can black-screen.

**What works** (menu 3.10, `lvfocus`, `lvstack`):

- Split the module into a slow **decode/update task** and a fast **draw task**.
- The update task renders the finished overlay into the **idle BMP buffer**
  (`bmp_vram_idle()`) or an **offscreen image cache**, not directly to the
  visible buffer.  Use offscreen memory when idle-buffer contents must not be
  disturbed by Canon's own OSD drawing.
- The draw task copies the cache to `bmp_vram_real()` every **10-20 ms**, then
  calls `set_ml_palette()`. Canon may erase it between copies; the next copy
  restores it.  **Keep the critical section short**: the render also runs
  under `bmp_lock`, and a long hold blanks the overlay (3.21).
- Force the palette with `set_ml_palette()` on every paint, not
  `set_ml_palette_if_dirty()`.  Measured on `lvstack`: the direct call costs
  **1-27 ms**; the "if dirty" variant costs **21-61 ms**, because Canon resets
  the palette every LV frame, so the check does not skip the write, it only
  routes it through the `BmpDDev` semaphore.  When the check does pass while
  the hardware palette is Canon's, the overlay is drawn with Canon's
  (partly transparent) palette and flickers.
- The real BMP pointer can change, but not per frame: `lvstack` measured
  `bmp_vram_real()` changing only **0-5 times per second**.  Re-read it on
  every paint; do not assume it alternates.
- Gate on `lv`, `DISPLAY_IS_ON`, `!gui_menu_shown()`, `!PLAY_MODE`,
  `!QR_MODE`, `get_global_draw()` and `!bmp_is_drawing_to_idle()`.
- Stop the draw task when leaving LiveView. Do not write the BMP overlay
  during Canon's LV teardown; that is one path to a black/frozen screen.
- For sparse overlays, `lvfocus` saves/restores touched bytes instead of
  copying the whole buffer. For a full-screen image, copy the whole 86 KB.
- `Kill Canon GUI` is not the answer; `CONFIG_KILL_FLICKER` is not built here.

**Verified on the 450D (`lvstack`, 2026-11-15):**

- **Idle BMP cache is not safe for a full-screen overlay in normal LV.** Canon
  overwrites it; the LV image showed through every 100-500 ms.  An offscreen
  86 KB `malloc()` cache fixed that.
- **10 ms vs 20 ms repaint made no visible difference** - because the visible
  flicker was not a repaint-rate problem at all (3.21).
- **Writing the image to both alternating real BMP buffers did not help** and
  sometimes looked worse.  Write only to the current `bmp_vram_real()`.
- The real BMP buffer was observed at `0x106541dc` and `0x10669424`, `0x15248`
  apart.  It changes a few times per second, not every frame.
- **Source cacheability matters for the JPEG copy.** Reading the raw
  uncacheable LV JPEG made a 130 KB copy take 25-140 ms, longer than the frame
  interval.  `clean_d_cache()` plus `CACHEABLE(src)` and a cacheable copy
  destination brought it to ~3 ms.  `clean_d_cache()` itself measures 0-1 ms.
- **The BMP buffer does not benefit from the same alias.** Writing the 86 KB
  overlay through `CACHEABLE(real)` (`0x106xxxxx` -> `0x006xxxxx`) measured
  19-33 ms for the copy plus a 0-10 ms flush, versus 8-29 ms for the plain
  uncacheable copy.  Use the plain copy for the BMP.
- picojpeg DC decode (`reduce=1`) is still ~1 s for a detailed 130 KB JPEG on
  this body; the heatmap updates about every 1.5 s.  The draw task keeps the
  last image visible between updates.
- With no EDMAC, no card log in the copy path, no BMP writes during LV
  teardown, and the copy buffer released when `lv` goes 0, pressing Set no
  longer froze the camera in the tested builds.

**Practical conclusion:** the repaint pattern works; the remaining exposure is
whatever time our own tasks hold `bmp_lock` plus Canon's own blit.  See 3.21
for the case that made it look unfixable.

**Photo mode:** the same fast-repaint pattern, plus the idle-buffer render and
palette rules that make a window fully opaque over the Canon screen, is
documented in `PHOTO_MODE_WINDOWS.md`.

---

### 3.21 A constant division in a per-pixel loop becomes `__aeabi_idiv` at `-Os`

Modules build with `-Os` (`Makefile.setup`).  At `-Os` GCC deliberately does
not expand a constant division into a multiply/shift, because the magic-number
sequence is larger than a call to the division helper.  The result is a
library call per division: invisible in the source, catastrophic inside a
per-pixel loop.

Measured in `lvstack` (450D, 2026-11-15):

- the upscale loop used two constant divisions per output byte,
  `(bx * 2 * aw) / 720` and `((bx * 2 + 1) * aw) / 720`;
- that is **172,800 calls to `__aeabi_idiv` per rendered frame**;
- one render took **336-445 ms**, and it holds `bmp_lock`;
- the draw task therefore blocked on the same lock for 293-364 ms, so the
  overlay was erased and not repainted for **~350 ms once per second**.  It
  looked exactly like an unfixable flicker caused by Canon's LV refresh, and
  three earlier attempts (10 ms repaint, painting both BMP buffers, kill
  flicker) were all aimed at the wrong target;
- precomputing the maps with `ml_scale_map_1d()` (`src/imath.h`) removed every
  division from the loop: render **67-115 ms** (including waiting for the draw
  task's paint), longest paint-to-paint gap **67-103 ms** (from 334-417 ms),
  paint rate 22/s -> 33-46/s, and the flicker became imperceptible.

Rules:

- Never divide inside a per-pixel, per-sample or per-MCU loop.  Precompute the
  index map once per size change with `ml_scale_map_1d()` (sample positions) or
  `ml_scale_edges_1d()` (tile/rectangle boundaries: entry `i` is the start of
  tile `i`, so a tile spans `map[i] .. map[i+1]-1`), or use fixed-point
  accumulation.
- Check the object file when a loop looks cheap but runs slow:
  `arm-none-eabi-objdump -d foo.o | grep __aeabi_idiv` or `nm -u foo.o`.
  ARM9 has no hardware divide, so a division is a call, not an instruction.
- A per-object `-O2` (as `jpeg-rom.o` does) also removes the call, but
  precomputing the map additionally removes the work from every iteration.
- If the loop must hold `bmp_lock` (an overlay render), keep it short: the
  lock serialises against the draw task that is keeping Canon's LV bitmap from
  covering the overlay.

### 3.22 Playback display is a packed YUV descriptor, not the LV buffer

Verified on hardware (pic_view, 2026-11-16; Doom, 2026-11-18).  In
playback/menu review the 450D does not scan `get_yuv422_vram()->vram`;
writes there are invisible and the screen keeps showing Canon's previous
image.  The display surface is a dynamic Vram descriptor:

- descriptor table at `0x30528`, entries 20 bytes apart:
  `+0x00` base, `+0x04` stride (pixels), `+0x08` width, `+0x0c` height
  (buffer rows), `+0x10` mode.  Modes 0 and 2 are buffer states, not formats.
- the table has two packed-YUV slots, descriptor 0 and descriptor 1.
  Descriptor 1 is the normal playback surface, but which slot is scanned
  depends on the playback state.  Writing only descriptor 1 is not reliable:
  the screen can keep showing descriptor 0's content, for example the
  selected card image.  Render once into descriptor 1, copy the finished
  frame into descriptor 0, then call `ml_dma_commit()` once.  If the
  geometries differ, render into each valid slot.  `pic_view` already writes
  both slots.
- one 6-byte group covers four horizontal pixels: `U, Y0, V, Y1, Y2, Y3`;
  row stride is `width * 3 / 2` (1080 for 720 pixels).  Do not use a 2x2 YUV420
  layout, it writes twice the stride and scrambles the image.
- the descriptor height is the buffer row count: 240 rows, and the display
  doubles rows, so one buffer row covers two display rows (`240` = `480`).
- the visible rectangle at `0x3073c/0x30740/0x30744/0x30748` leaves the top 24
  buffer rows (48 display rows) unused, which shows as a black band the height
  of the ML tab strip.  For a full-screen viewer draw from buffer row 0 with
  the full descriptor height.
- after writing the buffer, call `ml_dma_commit(NULL)` (global cache clean;
  the argument is ignored); without the write-back
  the display shows the previous frame.

Symptom of using the wrong target: PPM/JPEG/422 viewers appear to do nothing
or show the last Canon image instead of the selected file.

The Doom bring-up hit the single-slot failure directly: the presenter wrote
only descriptor 1 and the screen stayed on the card image.  Pressing the
half-shutter switched the scanout and the Doom frame appeared.  Writing both
slots made the game visible immediately.  Descriptor bases and modes were
stable during the run (`doomtest`: `changes d0=0 d1=0`), so the variable was
which slot was scanned, not descriptor instability.

Rules:

- content appears only after a camera key or half-shutter -> write both slots;
- stale frame -> missing cache write-back;
- double-width/scrambled image -> YUV420 instead of packed 4:2:2;
- black band at the top -> draw from buffer row 0;
- LV-buffer writes invisible in playback -> wrong surface.

Full descriptor layout, both-slot recipe, performance numbers and the test
procedure: `PLAYBACK_YUV_DESCRIPTORS.md`.

Text drawn over this surface must use `COLOR_BG` (transparent palette index 8)
as its background, and a region must be erased with `bmp_fill(COLOR_BG, ...)`.
`COLOR_BLACK` maps to palette index 9, which is opaque black on this port and
leaves a solid black strip over the image, for example when a temporary status
line is cleared.

### 3.23 Screenshots: packed BMP nibbles and the active palette

**Symptom:** `VRAMx.PPM` has thin vertical black lines, ML menu text is
black-on-black, header/footer bars are the wrong colour, and the
Intervalometer page is gray/olive/black instead of red/white/black.  Geometry
and text positions are otherwise correct.

**Cause 1 (global VxWorks screenshot branch):** the 4-bit BMP packs two
horizontal pixels per byte.  Even x is the low nibble, odd x the high nibble,
and one byte row covers two screen rows.  The code used the whole byte for
even x (`p = bmp_copy[...]` without `& 0x0F`), so a blue fill byte `0x33`
resolved to palette index 51 (uninitialised, black) in every second column.
The fix is:

```c
int b = bmp_copy[(x >> 1) + (y >> 1) * BMPPITCH];
p = (x & 1) ? (b >> 4) : (b & 0x0F);
```

The BMP snapshot now uses `BMP_VRAM_SIZE` and `BMPPITCH`.  This bug affects
the 450D and any other VxWorks port with `FEATURE_SCREENSHOT`.

**Cause 2 (global):** the YUV buffer was allocated and copied even for
BMP-only captures, used `width * pitch` instead of `height * pitch` (a 2.0 MB
read from a 1.39 MB 450D LV buffer), and a failed YUV allocation aborted the
whole screenshot.  YUV is now optional and sized correctly.  The 450D/VxWorks
branch also merges it only while LiveView is active; the DryOS branch keeps
its existing transparency path.  Playback uses a different surface.

**Cause 3 (450D only):** the screenshot read its palette with
`shamem_read(LCD_Palette[3*p])`.  On this port `shamem_read()` is a dummy
returning 0 (`platform/450D.110/dummy.c`), and it always fell back to
`LCD_Palette[3*p + 2]`, which is not the active 450D BMP palette.  The active
palette registers at `0xC0F14080` are write-only and read back as zero.  The
readable mirror is `PB_Palette[]` (`PB_Palette[i*3 + 2]`), which Canon updates
for its own palettes.  ML's `set_ml_palette()` wrote the hardware but not the
mirror, so the mirror was stale when ML's palette was active.  The fix:

- `set_ml_palette()` updates `PB_Palette[i*3 + 2]` (450D-gated);
- the screenshot reads `PB_Palette[]` on the 450D and keeps the old
  `LCD_Palette[]` path for other VxWorks ports;
- `bmp_palette_hold` is set around `bmp_vram()` and the BMP snapshot so
  `set_ml_palette_if_dirty()` does not change the captured palette.

The wrong fallback is easy to recognise: index 1 `0x808000ff` renders
`(126,128,128)` gray, index 9 `0xe38389ff` renders `(129,171,0)` olive, and
index 15 `0x00000000` renders black.  With the mirror fixed, the ML palette
gives red (`0x0346de7f`), black (`0x03000000`) and white (`0x03eb0000`) at
those indices.

**Rule:** decode the packed BMP with the nibble mask and the `y >> 1` row
index.  On the 450D do not use `shamem_read()` or `LCD_Palette[]` for the BMP
palette; use the `PB_Palette[]` mirror, keep it in sync from
`set_ml_palette()`, and hold `bmp_palette_hold` while capturing.  Keep the
palette changes under `CONFIG_450D`; the packed-BMP and YUV fixes are generic.

The menu is now `Debug -> Screenshot -> Now / 10s`.

Full investigation, evidence and the global vs 450D-only split:
`investigations/screenshots/README.md`.

---

## 3A. On-screen status messages: the 450D text strip

The 450D has no general on-screen status line. ML adds a one-line text strip
on the last 20 pixel rows of the photo-mode screen, below Canon's widget band:

- `x = 10`;
- `y = 480 - fontspec_height(FONT_MED) + 3 = 461`;
- the 20 px `term20` glyph box then spans `y=461..480`; the bottom row is
  blank in `term20`, so no visible glyph is clipped.

The `+3` was chosen for the generic 23 px `FONT_MED` (`argnor23`).  This
low-resolution port loads 22 px `arghlf22` as `FONT_MED` (see
`_load_fonts()`), so the same expression gives 461, not 460.  If the
expression is changed to `fontspec_height(FONT_SMALL_MED)` (20 px), the `+3`
must be removed or the bottom three rows are clipped.

The strip is used by the intervalometer countdown, the intervalometer
notices, the focus-stacking LiveView notice, `bolt_det`, `pano` and the module
loader. It is not an intervalometer-only feature.

### 3A.1 `statusbar_message()` and `statusbar_clear()`

`statusbar_message(msg, duration_ms)` is the only safe interface for modules:
it only copies the text and the deadline; drawing happens later from the
shoot/GUI tasks, so callers must not do card or GUI work in it.

File layout: `src/statusbar.c` / `src/statusbar.h` own the strip state, the
text precedence (error > transient > countdown) and the public API;
`src/shoot.c` only implements `statusbar_interval_text()` (the intervalometer
label, because its state is private there); all framebuffer, font and palette
work is in `platform/450D.110/interval_bar.c` behind
`interval_bar_port_step()`.  Ports without `CONFIG_450D` or without
`FEATURE_INTERVALOMETER` get no-op stubs from `src/statusbar.c`.

- `duration_ms <= 0` (normally `0`) means "until replaced or cleared"; a
  positive value is a timeout.
- `statusbar_clear()` removes the message immediately.
- The transient message replaces the intervalometer countdown while it is
  active; when it is cleared the countdown returns.
- `statusbar_message()` and `statusbar_clear()` update `interval_bar_transient`
  from module tasks while the shoot/GUI task reads it. Hold `BMP_LOCK` around
  those updates (recursive lock, so nested callers are safe) to avoid copying
  a half-written string.
- On other cameras `interval_bar_message()` falls back to `NotifyBox()`, so
  shared call sites stay camera-neutral.
- `CONFIG_MODULE_LOAD_STATUS` (defined in `platform/450D.110/features.h`)
  makes `src/module.c` route `Loading modules, wait...` and `Modules loaded`
  through `statusbar_message()` instead of relying on the debug console.
- Keep messages to **one line**: a second line at `y=461` would be drawn off
  the bottom of the screen.

### 3A.1a `statusbar_error_msg()` (persistent red warning)

`statusbar_error_msg(msg)` is a higher-priority variant for error/warning
lines.  It keeps the message in a separate buffer, so ordinary
`statusbar_message()` calls cannot overwrite it, and it does not follow the
background contrast colour: the error line is always drawn red.
Passing `NULL` (or `statusbar_error_clear()`) clears it.

Red comes from the **on-screen palette**, not from `COLOR_RED`:

- the strip draws with `bmp_palette_hold = 1`, i.e. under Canon's palette
  (3A.3/3A.5);
- `bmp_putpixel_fast()` maps logical colours through `D2V()` /
  `bmp_palette_lut[]`, which is an **ML palette** table:
  `COLOR_RED` (0x08) -> ML index 1.  Canon's index 1 is not red on the 450D;
  it renders white, so an error line drawn that way looks like ordinary text;
- `interval_bar_red_index()` scans `RGB_Palette[1..15]` for the entry closest
  to pure red, and the error line is written with
  `interval_bar_render_text_raw()` (direct 4-bit index), bypassing `D2V()`.
  Ordinary status text keeps the black/white contrast choice from 3A.3.

If a Screen colour scheme has no red entry, the closest entry (dark red or
orange) is used.  Do not "fix" this by installing ML's palette while the strip
draws: it makes Canon's widget colours cycle (3A.5).

`src/mem.c` uses this for the first memcheck corruption and for allocation
failures: the warning is set from the allocator paths, then appears on the
shooting screen as soon as the strip is allowed to draw.  Corruption reports
take priority over later allocation failures.

Keep it to one line; the error buffer is 64 characters, but the status strip
clips at the screen edge.

### 3A.2 Transparent text, redrawn every 10 ms

Things that do **not** work:

- **Filling the label rectangle** (`bmp_fill`, or rendering into the idle
  buffer and copying the rectangle) gives a black rectangle that blinks
  rapidly. Canon repaints the widget row underneath and ML repaints on top.
- **Drawing once per countdown change**, or even at 100 ms, blinks visibly.
  Canon erases the glyph pixels when it repaints its widgets, so the text
  races with Canon. 33 ms is marginal; **10 ms is stable**.
- **Mask stamping glyph pixels from the idle buffer** produced an all-black
  rectangle; the rendered background/foreground indices are not what the
  code assumes, and the rectangle copy is the real problem anyway.

The working recipe is transparent glyph pixels, repeated every 10 ms while
the text is visible:

```c
bmp_palette_hold = 1;
interval_bar_render_text(msg, interval_bar_text_color(y), 10, y);
bmp_palette_hold = 0;
```

The pseudo-bold renderer is described in 3A.4; a plain `bmp_printf()` with
`bg = 0` was the original, non-bold version of the same idea.

This is not a general "ML flickers on every camera" rule.  It is a consequence
of the 450D display architecture:

- Canon and ML share one 4-bit bitmap display buffer; ML has no separate
  compositor layer.  In photo mode the buffer holds Canon's UI and Canon
  repaints its widget regions into it; in LiveView it is a blank drawing
  surface, not the live image (3.18).
- Canon periodically repaints its widget regions and can do a full-screen
  `End` blit after ML has drawn.  Dirty-bit locks do not reliably prevent it.
- Any ML drawing in a region Canon repaints is therefore a race.  Filled
  rectangles blink; transparent text survives only because it is redrawn
  every 10 ms.

Other ports do **not** automatically avoid this.  Some have a different
display pipeline, a real overlay layer, less aggressive Canon repainting, or
usable idle-buffer/dirty-bit handling.  Conversely, even on the 450D an area
Canon never repaints can be stable without the fast redraw.  Do not generalize
the 10 ms redraw to other cameras, and do not assume drawing over Canon
widgets is safe on them either.

### 3A.3 Colour follows the actual Screen color

The text colour follows the actual **Screen color** background.  Do **not**
use `PROP_SCREEN_COLOR` for this.  The 450D ROM does expose the setting as
`PROP_SCREEN_COLOR` (`0x0204000B`, default 0, tied to GUI event `0x60026`),
but on the real camera:

- the property handler stays at `0` for every Screen color selection;
- `prop_get_value(PROP_SCREEN_COLOR, ...)` also returns `0`;
- when the user changes Screen color it may briefly report a non-zero value,
  which is enough to flash the text white for one frame and then go back to
  black.

The actual shooting-settings background *does* change, so
`interval_bar_text_color()` samples a clear spot in the same row (`x=600`)
and reads that index from `RGB_Palette[]`:

- dark background (`luma < 0x20`) -> `COLOR_WHITE`;
- neutral light background (`chroma < 0x18`, e.g. the gray scheme) -> `COLOR_BLACK`;
- saturated background (blue/brown schemes) -> `COLOR_WHITE`.

`RGB_Palette[stored]` is packed ARGB: `R=(p>>8)`, `G=(p>>16)`, `B=(p>>24)`.
Sampling must happen under `bmp_palette_hold` because `bmp_vram()` would
otherwise reinstall ML's palette.  The sample is a single pixel in a clear
part of the strip; do not sample inside the text or Canon's widget band.

Font choice matters: `FONT_SMALL` (12 px `term12`) is too small to read and
`FONT_MED` (22 px `arghlf22` on this low-resolution port) reaches into
Canon's widgets. Use 20 px `term20` (`FONT_MONO_20`).

### 3A.4 Pseudo-bold `term20` for the low-resolution downscale

`term20` is Terminus Bold, but the 720x480 to 320x240 downscale thins its
2 px stems, so the strip uses a small pseudo-bold renderer instead of
`bmp_printf()`.  There is no separate bold sans font in this port (the
Argand fonts are Normal/Half), and the obvious alternatives do not work:

- `SHADOW_FONT()` thickens text by drawing background pixels around the
  glyph, but the 450D defines `CONFIG_LOW_RESOLUTION_DISPLAY`, which disables
  the shadow halo in `font_draw_char_shadow()`.
- drawing the string twice with `bmp_printf()` and `bg=0` does not work: the
  font renderer writes background pixels too, so the second pass erases the
  first.
- `FONT_EXPAND()` exists in `bmp.h` but is not implemented.

`interval_bar_render_text()` walks the loaded `term20` bitmap directly and
writes every set pixel twice: once at `x`, once at `x + INTERVAL_BAR_BOLD`
(currently 1).  It only writes foreground pixels, so the transparent
background is untouched.  The eraser calls the same renderer with the sampled
background color, which removes both the original glyph and the bold column.
Raise `INTERVAL_BAR_BOLD` to 2 if the result is still too thin.

### 3A.5 Erasing: clean background snapshot, not glyph masks

Replacing a longer text with a shorter one (or removing it) can leave
leftover glyphs, e.g. `Inter` from `Intervalometer stopped.`, because Canon
only repaints part of the strip. The fix is `interval_bar_erase_text()`:
restore the **old label's whole box** from a **clean background snapshot**
captured while no label was shown. A single sampled colour is not enough; the
strip can be non-uniform, so sampling produces grey blocks where a changed
digit used to be. Details:

- `bmp_getpixel()` is unusable here on VxWorks; it indexes the byte array
  with pixel coordinates. Read `vram[(x/2) + (y/2)*BMPPITCH]` and pick the
  low nibble for even `x`, the high nibble for odd `x`.
- erase with a **raw 4-bit nibble writer**, not through
  `bmp_putpixel_fast()`/`D2V()` and not through `bmp_puts()`.  The raw writer
  must restore the stored background index directly, **including index 0**
  (transparent/black).  Mapping the background through a logical colour, or
  skipping index 0, leaves old glyphs behind when the message changes length.
  The `fg=0, bg=0` white-on-black special case belongs only to `bmp_puts()`.
- restore the **text bounding box**, not only the old glyph mask.  Glyph-mask
  erase depends on the font metrics matching exactly and leaves overlapping
  digits when it does not.  `interval_bar_restore_rect()` restores exact
  snapshot pixels, so it preserves gradients and non-uniform backgrounds.
  This is not the old `bmp_fill()` solid-colour rectangle that used to blink.
- capture the clean strip in `interval_bar_capture_bg()` before drawing the
  first glyph.  The snapshot is packed 4-bit (`720x24` pixels, about 8.6 KB),
  and is invalidated when the label is fully cleared.  Keep
  `interval_bar_sample_bg()` only as a fallback for the unlikely case where
  the framebuffer is unavailable.
- **hold the palette while sampling**: `bmp_vram()` calls
  `set_ml_palette_if_dirty()` unless `bmp_palette_hold` is set. The eraser
  runs once per countdown tick, so sampling without the hold replaces
  Canon's palette every second and its widget colors visibly cycle. Set
  `bmp_palette_hold = 1` *before* the first `bmp_vram()` call and clear it
  on every exit path.
- the debug console has the same trap: `console_puts()` draws
  `bmp_printf(FONT_MED, 0, 0, ...)` for every `printf()`, including the
  module-loader messages, so it installs the ML palette while the console is
  supposed to be off. Gate that draw on `console_visible` and do not call
  `console_show()` unconditionally at task startup.
- never clear the strip with `bmp_fill()` or an idle-buffer copy; that is
  the blinking black rectangle described in 3A.2.

### 3A.6 Font structures and the platform split

There are two different font structures, and mixing them up freezes the
camera:

- `fontspec_font(FONT_SMALL_MED)` returns `struct font *` (from `font.h`),
  which only has `height`, `width` and `bitmap`;
- the actual RBF glyph data is `font *` (`struct _font` in `rbf_font.h`),
  reached via `(font*)fontspec_font(...)->bitmap`;
- only that second structure has `hdr`, `wTable` and `cTable`.

The first bold attempt used `font* f = fontspec_font(...)`, so `f->cTable`
pointed into garbage and the camera crashed.  Keep the `dyn->bitmap` cast and
the defensive checks on `cTable`, `height`, `charSize` and `width`.

The 450D framebuffer/font renderer lives in
`platform/450D.110/interval_bar.c`; the shared `src/shoot.c` keeps only the
intervalometer text building, the transient-message buffer and the small
`intervalometer_statusbar_step()` wrapper. The `FONT_SMALL_MED` alias is
defined in `platform/450D.110/consts.h`, not in the shared `src/bmp.h`. See
3.14 for the general rule.

---

## 4. Picture Style - a complete case study

### 4.1 The 450D compiles `picstyle-noauto.c`, not `picstyle.c`

`ML_PICSTYLE_AUTO = n` on the 450D, so `ML_PICSTYLE_OBJ = picstyle-noauto.o`.

**Symptom:** fixes applied to `src/picstyle.c` had no effect.

**Rule:** when changing picture-style code, edit **`src/picstyle-noauto.c`**.
`src/picstyle.c` is for cameras with the Auto picture style.

### 4.2 Out-of-bounds writes in picture-style settings handlers

**Symptom:** freeze/crash when the Picture Style menu is used, especially with a
custom style or a modified default.

**Cause 1:** in `src/picstyle.c` (used by cameras with the Auto style) the
array has `NUM_PICSTYLES + 1` entries but the User 3 handler wrote to
`picstyle_settings[10]`, one past the end on a 9-style body. The 450D compiles
`picstyle-noauto.c`, where the indices are 1-9 and fit, but its handlers still
had no length checks.

**Cause 2:** `memcpy(..., 24)` was unconditional; a short/missing property
buffer could be read past its end.

**Rules:**

- check `len >= 24` before copying a settings struct;
- check the destination index (`idx <= NUM_PICSTYLES`);
- ignore User 3 on a 9-style body.

### 4.3 Custom picture-style names must be length-bounded

**Symptom:** crash when the custom style name is short, empty, or the property
is missing.

**Cause:** `copy_picstyle_name()` did `strlen(name)`, copied `name[0..4]` and
indexed `name[L-3]` without checking the property length.

**Rule:** use the property `len`, cap the maximum (80 bytes was used), copy only
what exists, and only do the digit decoration when `L >= 3`.

### 4.4 Never use a picture-style name as a format string

**Bad:**

```c
MENU_SET_VALUE(get_picstyle_name(...));
```

A custom name containing `%` makes `snprintf` read nonexistent arguments.

**Rule:** always `MENU_SET_VALUE("%s", get_picstyle_name(...))`.

### 4.5 Remove debug `bmp_printf` from menu update paths

`get_prop_picstyle_from_index()` and `get_prop_picstyle_index()` used to draw
`"unk picstyle index"` directly whenever the value was unknown. That is called
from menu update functions and can corrupt/freeze the menu.

**Rule:** library/mapping functions must return a value, never draw.

### 4.6 Clamp `picstyle_settings[]` index access

`lens_info.picstyle` can be `0` (unknown) or `10` (User 3 on a 9-style body).
`lens_get_*`, `lens_get_from_other_picstyle_*` and `lens_set_*` must clamp or
reject out-of-range indices.

### 4.7 Picture Style writes work through the direct helper; settings stay read-only

**Old symptom:** the ML menu showed a new style/sharpness, but Canon's main
menu still showed the old value.

**Real cause (2026-11-13):** the old code called ML's `prop_request_change()`,
which is compiled to an empty function on this port because
`CONFIG_PROP_REQUEST_CHANGE` is off (`platform/450D.110/internals.h`).  The
write was never sent to Canon.  The readback then failed and the code reported
a rejection.

**Current status:** `Debug -> Prop probe` in `modules/tvprobe` now writes
`PROP_PICTURE_STYLE` and `PROP_PIC_QUALITY` through Canon's
`_prop_request_change()` directly, with the property length taken from
`prop_get_value()`.  The read side is verified:

- `PROP_PICTURE_STYLE` is 4 bytes (`0x83` = Landscape on the test body).
- All nine `PROP_PICSTYLE_SETTINGS_*` properties are readable as 24-byte
  structs: contrast @0, sharpness @4, saturation @8, color tone @12, then
  two fields @16/@20.  Unused fields are `0xDEADBEEF`; never write 0 over
  them.  Monochrome stores `0xDEADBEEF` in saturation/color tone and 0 in the
  last two fields (probably filter/toning).
- `PROP_PIC_QUALITY` is 4 bytes; the JPEG size is in bits 8-11
  (`0x03010000` = L Fine, `0x03010100` = M Fine).
- `PROP_PIC_QUALITY2` held a different value from the primary property on the
  test body.  All three must agree for Canon to commit the change; 2F alone
  is not enough.

Write verification:

- `PROP_PICTURE_STYLE`: **confirmed**.  Writing `0x86` changed Canon's menu to
  Monochrome and the readback followed; writing `0x83` restored Landscape.
- `PROP_PIC_QUALITY`: writing **2F alone does not change the real capture**
  even though its readback follows.  Writing all three quality properties
  (`2f/30/31`) changes Canon's menu and the captured JPEG size
  (`L Fine` -> `S Fine`), then restores.  Production code therefore writes
  all three: `lens_set_rawpicquality()` and `lens_set_jpeg_size_450d()`.

What was tried before the diagnosis:

- deferred apply from the shoot task, wait for `display_idle()`, retry 3 times,
  read back with `prop_get_value()`, write with the observed property length
  (1 or 4 bytes).  All of those steps used the disabled wrapper, so they never
  reached Canon.

Rules:

- use `prop_request_change_450d()` (or a direct `_prop_request_change()`
  helper) for reviewed runtime writes;
- still never write persistent `0x020xxxxx` settings without an exact
  read-modify-write and an explicit reason.  The only reviewed exception is
  `PROP_LCD_BRIGHTNESS` (`0x02040000`, 4 bytes, range 1..7), verified on
  hardware 2026-12-02 (6.8).  It is exposed through
  `prop_change_lcd_brightness_450d()` / `set_backlight_level()`;
- `PROP_PICTURE_STYLE` is now applied by the Expo menu through
  `picstyle_send_raw()` -> `prop_request_change_450d()`; the menu verifies the
  readback and only reports failure when the style itself did not change.
- the Expo -> Picture Style **custom settings** (contrast, sharpness,
  saturation, tone) are still preview-only.  They live in the persistent
  `PROP_PICSTYLE_SETTINGS_*` properties, which this port does not write.  The
  menu now shows a separate warning:
  > Style applied; custom settings need Canon's menu.

### 4.8 Canon `vsnprintf` does not support `%.*s` or `%u`

**Symptom 1:** a filename built with

```c
snprintf(name, sizeof(name), "%.*s", len, source);
```

comes out as the literal string `.*s`.  In `bolt_det` this turned every
destination into `100CANON_.*s.JPG`, which contains an invalid FAT character
and always failed to create.

**Symptom 2:** an unsigned integer formatted with `%u` comes out as the
literal character `u`:

```text
source buffer=%u bytes      -> source buffer=u bytes
background dimensions %ux%u -> background dimensions uxu
```

This was observed in `modules/cinemagraph/cine_pipeline.c`: the S-size check
logged `S size only (uxu)` because the dimensions themselves were formatted
with `%u`.  The values were valid; only the conversion was unsupported.

**Cause:** `snprintf()` is implemented on top of Canon's non-standard
`vsnprintf()` (see `src/dryos.h`).  The `*` width/precision modifier and the
`%u` conversion are not implemented there.

**Rule:** do not use `%*s`, `%.*s` or `%u` on this port.  Copy a bounded
substring with `memcpy()` and terminate it yourself:

```c
if (len >= sizeof(buf))
    return;
memcpy(buf, source, len);
buf[len] = 0;
```

For unsigned values, cast to `int` and use `%d` (dimensions and file sizes on
this port fit in 31 bits):

```c
snprintf(msg, sizeof(msg), "size %dx%d", (int)w, (int)h);
```

Fixed-width forms such as `%04d`, `%s`, `%d` and `%x` are fine.  Do not rely
on `%u`, `%lu`, `%zu` or `%llu`; use an explicit cast and `%d`/`%x`.

Known sites in this tree:

- `src/boot-log.c` and `src/module.c` used `%u` for the millisecond clock,
  module counts and `.mo` sizes, so every boot-trace line read `[u] ... u`.
  They now cast to `int` and use `%d`.  Do not reintroduce `%u` in trace code:
  it silently destroys the timestamps needed to locate a hang.
- `modules/timelapse_video/tl_video_scan.c` (`tl_snapshot_job()`) used
  `%.*s` for the initial file prefix on every intervalometer arming.  It now
  uses the bounded `memcpy()` above.  The bad value was masked because
  `tl_scan_dcim()` and the workers replace `input_prefix` with the real
  prefix parsed from the card; a log line such as `prefix=IMG_` therefore
  does not prove that `%.*s` worked.
- `modules/cinemagraph/cine_pipeline.c` used `%u` for frame sizes, byte
  counts and dimensions.  All such sites now cast to `int` and use `%d`.
- `modules/romjpeg/romjpeg.c` benchmark logging used `%u` for microsecond
  timings, byte counts, dimensions and Y samples; every such site now casts
  to `int` and uses `%d`.  The first benchmark build would have logged `u`
  instead of the timings.
- `src/shoot.c` (`copy_picstyle_name()`) intentionally keeps one `%.*s`,
  documented with a `NOTE` comment.  Its output feeds
  `user_picstyle_name_1/2/3`, which are only displayed when
  `PROP_PICSTYLE_OF_USERDEFn < 0x80` (i.e.: when the user defines/renames
   the Picture Style; otherwise the hardcoded `UserDefN` labels are used.
  The Picture Style combo-box entries (`"UserDef1"` etc.)
  are static strings in `src/shoot.c`, so seeing those labels does not test
  this format.  Never use that buffer for a filename; replace it with a
  bounded copy if the gate ever changes.

The original evidence is the old `bolt_dest_name()` in
`ML450D-fixes.patch`: `snprintf(base, ..., "%s_%.*s", folder, base_len,
src_name)` produced `100CANON_.*s.JPG`.

Note: on the 450D platform, users cannot define/rename custom Picture Styles
(at least not from the GUI), so the `copy_picstyle_name()` call
(`src/shoot.c:2569`) shouldn't apply, but it's a latent bug that should be
verified.

---

## 5. Mirror lockup, intervalometer and bulb

### 5.1 `get_mlu()`/`set_mlu()` are stubs on the 450D

Do not rely on ML's generic MLU code. Canon stores mirror lockup in C.Fn-9;
read it with:

```c
GetCFnData(0, 9)
```

LiveView is unaffected because the mirror is already up.

### 5.2 "BlockMirror": never let a simple release fire with C.Fn-9 on

**Symptom:** the first shutter release only locks the mirror; the next ML
release can crash the camera.

**Rule:** in photo mode (`!lv`), refuse ML-initiated captures while C.Fn-9 is
on. Warn the user to set C.Fn-9 to 0. LiveView captures are allowed.

### 5.3 A finished intervalometer must turn itself Off

**Symptom:** after an intervalometer sequence, the setting remained enabled, so
the next boot auto-started it.

**Rule:** `intervalometer_stop()` sets `interval_enabled = 0` and calls
`config_save()` so the OFF state persists across reboot. This applies to a
natural finish (`interval.stop.after`), cancellation and MENU/PLAY stop.

### 5.4 `interval_stop_after` is the natural-finish path

`intervalometer_stop()` is called when the shot count reaches
`interval.stop.after`, when a shot is cancelled, and when MENU/PLAY stops it.
Do not rely on the menu alone to turn the feature off.

### 5.5 Use file numbers, not `get_interval_count()`, for sequence ranges

The core resets `intervalometer_pictures_taken` at stop. A module watching the
sequence should record the baseline file number at arm time and use
`baseline + 1 ... last` with `MOD(..., 10000)`.

### 5.6 Bulb uses remote start/end properties, not SW1/SW2

`bulb_take_pic()` used to use `SW1()`/`SW2()`, which write
`PROP_REMOTE_SW1`/`PROP_REMOTE_SW2`. Those properties are **not present in the
450D property table**, so they are no-ops.  The 450D path now uses the remote
bulb properties directly.

The 450D instead exposes:

| Property | Meaning |
|---|---|
| `0x8002000E` | `PROP_REMOTE_BULB_RELEASE_START` |
| `0x8002000F` | `PROP_REMOTE_BULB_RELEASE_END` |
| `0x8003000A` | `PROP_REMOTE_RELEASE` |

They use the same shared request handler as Tv/ISO/Av (`0xFFC37734`).

**Hardware result (2026-11-12):** the start/end pair works.

- `_prop_request_change(PROP_SHUTTER, 12, 4)` is accepted in M mode; the
  property and `lens_info.raw_shutter` read back 12 and `is_bulb_mode()` is 1;
  restoring the old Tv works.
- `0x8002000E = 1` opens the shutter.
- `0x8002000F = 1` closes it.
- 300 ms, 1 s and 2 s requests each created a file.
- `0x8002000F` readback stays 0: it is a command property, not state.

**Timing behaviour:** the shutter opens quickly after the start command,
within about 100 ms.  `0x80030025` is Canon's bulb-time counter:

- it goes to 0 when the start command is accepted;
- it goes to 1 one second *after* the shutter opens;
- it then increments once per second while the shutter stays open.

The on-screen timer and EXIF use that whole-second counter, so they read one
less than the actual open time for most short exposures:

| Actual exposure | On-screen timer | EXIF |
|---|---|---|
| 1.0 s | `0'00` | 1" |
| 2.0 s | `0'01` | 1" |
| 5.0 s | `0'04` | 4" |

The `+1 s pre` and `Bulb N s open` actions add a real extra second; they only
looked correct because EXIF truncates.  The correct approach is the
`Bulb N s count` action: wait until `0x80030025` reaches N, then end.  That
produces an exposure of about N + 0.1 s and makes the timer/EXIF read `N"`.

**Core implementation (2026-11-12):**

- `src/lens.c` has `lens_set_bulb_shutter_450d()`, `lens_bulb_start_450d()`,
  `lens_bulb_end_450d()` and `lens_bulb_time_450d()`.
- `ensure_bulb_mode()` writes `SHUTTER_BULB` through the direct helper instead
  of the disabled generic wrapper.
- `bulb_take_pic()` now:
  - clears a stale start, opens the shutter with `0x8002000E`;
  - for exposures >= 1 s, waits for `0x80030025` to go `0 -> 1`, back-dates
    the open time by one second, then waits the requested duration;
  - for sub-second exposures, waits a short ~100 ms pre-roll and then sleeps;
  - closes the shutter with `0x8002000F`;
  - restores the previous Tv (including `SHUTTER_BULB`).
- `FEATURE_BULB_TIMER` is enabled for the 450D.  Menu: **Shoot -> Bulb Timer**.
  Trigger: hold the shutter halfway for about one second.
- `BULB_EXPOSURE_CORRECTION` is not added on the 450D; the counter wait replaces
  the old `SW1`/`SW2` latency compensation.

**Hardware result (2026-11-12):**

- Bulb Timer worked at 2 s, 5 s, 10 s and 30 s.
- The intervalometer worked with a 10 s interval and 1 s / 3 s / 5 s
  exposures.
- The 450D has **no separate B dial position**: bulb is selected in M by
  turning the shutter speed past 30".  `CONFIG_SEPARATE_BULB_MODE` stays off
  and the `SHOOTMODE_BULB` branch is effectively unused.

**Still to check:**

- long-exposure noise reduction timing (Canon may double the elapsed time);
- cancellation and Tv restore after a deliberately failed start;
- very long exposures (several minutes) and card-write time.

### 5.7 The mirror cannot stay up between still frames outside LiveView

Canon MLU locks the mirror for one exposure and it returns afterwards. Only
LiveView keeps the mirror up across frames. There is no electronic/silent
shutter on the 450D. A single bulb exposure yields exactly one frame.

### 5.8 Clear the intervalometer status message on every start

**Symptom:** after a sequence, "Intervalometer stopped." stays on the bottom
strip, and a new run never shows the "waiting" or progress text.

**Cause:** `intervalometer_stop()` sets a permanent transient message. The
normal transition check cleared it, but the auto-start path in `shoot_task()`
and the `Take a Pic` start path set `intervalometer_running = 1` directly,
bypassing that check.

**Rule:** clear the transient when `interval_enabled` goes 0->1 (the menu
re-arm), and at every place that starts the intervalometer: auto-start,
half-shutter, Leave Menu and Take a Pic.

### 5.9 Focus-bracket capture spike (`FEATURE_FOCUS_STACKING`)

`FEATURE_FOCUS_STACKING` is enabled in `platform/450D.110/features.h` for a
capture-only spike. It adds **Focus -> Focus Stacking** with the core ML
sequence (LiveView pre-focus, `LensFocus`, `hdr_shot`, focus restore), a
**Run 3-shot test** action that forces `front=1, behind=1`, a
**Move focus test** action that moves +N/-N steps without taking pictures,
and a **Custom sequence** submenu.
The step count and step size come from the menu; the 450D steps cap is 30.
A `focus.stack.settle` delay (default 2 s) waits after each focus move and
before the shutter.

The custom sequence takes the **first shot at the current focus**, then moves
by signed per-shot deltas (`Step 1..8`, default `+2, +3, +15`) with an optional
`Invert steps` (sign flip) and `Restore focus`.  `Effective steps` shows the
signed sequence that will actually run.  It is step-based, not distance-based:
the tested third-party 18-270 mm lens reports `fd=0`, so values such as
0.49 m / 3 m / 30 m must be calibrated into focus steps.  `fd=0` may be
lens-specific rather than a port limitation: `lens_info.focus_dist`/
`focal_len` come from `PROP_LV_LENS`, and `lvfocus` now logs both as `fd=` /
`fl=`.  Test a Canon lens that reports distance before concluding that the
body cannot provide it.

- On the tested lens, **Step Size 3** is needed for visible movement; sizes 1
  and 2 move too little.  `Step 1..8` are counts of focus commands at that
  step size.
- Direction is the sign, not the order.  `1,5,10` and `10,5,1` are different
  spacings; use negative values or `Invert steps` to reverse direction.  Do
  not reorder the steps to change direction.
- `Run 3-shot test` forces `front=1, behind=1` but uses the menu step count
  and step size.  `Move focus test` moves +N/-N without firing the shutter.
- Drive mode: Single, Continuous and 2 s self-timer work.  No drive-mode
  setting is written on this port (`PROP_DRIVE` is in the disabled generic
  property path, so `set_drive_single()` is a no-op).  Continuous must take
  exactly one frame per release; self-timer continuous adds a 10 s delay and
  may burst, so avoid it for a bracket.
- Focus breathing is real on this lens.  A six-frame M bracket measured with
  `align_image_stack -m -i -C -t 4` showed HFOV going from about 63.54 deg to
  62.16 deg, i.e. about 2.7% magnification change from first to last, roughly
  42 px of radial displacement at the frame edge.  The first focus step alone
  was about 1.4%.  Stacker's translation-only Focus alignment cannot correct
  this; `Focus margin` only reduces score switching.
- Mitigations: split the first/near focus step, use more frames with smaller
  deltas, use a focus rail for macro, or stack the JPEGs on a PC with
  `align_image_stack`/`enfuse`.  A cropped scale-aware Stacker mode is future
  work; full-frame scale correction is a much larger change.

- This is not an NVRAM or firmware operation: it uses the LiveView lens-drive
  property, normal shutter release and Canon `PROP_DRIVE`; it does not patch
  ROM, change boot flags or write raw NVRAM.
- The generic `prop_request_change()` is disabled on this port because many
  Canon properties are persistent settings.  The spike adds a single narrow
  exception, `prop_request_change_lens_drive_450d()`, which sends only the
  transient LiveView `PROP_LV_LENS_DRIVE_REMOTE` command.  Do not enable
  `CONFIG_PROP_REQUEST_CHANGE`.
- `PROP_LV_FOCUS_DONE` is not reliable on the 450D; the 450D branch of
  `lens_focus()` therefore sends the command and uses a 50 ms open-loop
  settle instead of waiting for "Focus not confirmed".
- The first spike attempt failed because `prop_request_change()` is a no-op
  when `CONFIG_PROP_REQUEST_CHANGE` is off; the lens never received a command.
  The narrow `PROP_LV_LENS_DRIVE_REMOTE` path above is the fix to test.
  If the lens still does not move, check the ML trace for
  `450D lens_focus cmd=...` / `after fd=...` lines and verify the property
  length/value for this body before trying a different focus property.
- On this port `cfn_set_af_button()` and `get_mlu()`/`set_mlu()` are stubs, so
  the AF-button/MLU parts of `lens_setup_af()`/`hdr_shot()` do not change
  C.Fn settings.
- Use an AF-capable lens switched to AF, keep the intervalometer stopped,
  keep **Shoot -> Post scripts = OFF** for the first test, and use a fresh
  battery/tripod. Each frame is a normal mirror/shutter cycle.
- If it freezes, remove the battery and boot without `autoexec.bin` to
  confirm Canon firmware is unaffected; ML does not flash the camera.
- Capture-only: this does not trigger Stacker automatically. Run
  `Shoot -> Stacker -> Stack last N` afterwards.

**LiveView is a hard requirement** (verified 2026-11-13):

- `BGMT_LV` itself cannot start LiveView: it is `-12345678`
  (`GMT_GUICMD_LOCK_OFF`), and `platform/450D.110/gui.c` drops negative event
  params before Canon sees them, so `fake_simple_button(BGMT_LV)` is a no-op.
- **On the 450D the LiveView button is SET (`p=4`).** The raw event trace
  showed:
  `raw event p=4 lv=0` followed by `LV_ACTION len=4 b0=0 ... lv=0->1`, and
  `raw event p=4 lv=1` followed by `LV_ACTION len=4 b0=1 ... lv=1->0`.
  `force_liveview()` therefore uses `fake_simple_button(BGMT_PRESS_SET)` on
  this port. Going through Canon's normal button path also means a disabled
  LiveView preference is honoured: the SET request is ignored instead of
  starting the LV app.
- Do **not** use `PROP_LV_ACTION` directly for auto-entry. A 4-byte write of
  value 0 (`LV_START`) bypasses Canon's preference check: when LiveView is
  disabled it starts the LV app far enough to hang the GUI (Canon menu and ML
  menu both dead, battery pull required). That helper was removed.
- `focus.stack.lv_auto` (menu: `Focus -> Focus Stacking -> Auto LV`)
  defaults to **1**: the actions press SET and enter LiveView automatically
  when Canon's LiveView function is enabled. Set it to OFF to require manual
  LiveView entry first.
- On failure the actions show one centered `NotifyBox` and keep the same
  notice on the status bar through `statusbar_message(..., 0)` (3A.1). It is
  cleared on a later run that finds LiveView active.
- The upstream retry loop remains for other cameras. On the 450D it is one
  attempt only; repeated fake SET presses would toggle LV back off.
- `Debug -> Show GUI evts` also writes every raw GUI event to the ML trace
  (`[ML] raw event p=...`) before ML handlers can consume it, so the physical
  button code can be captured from `ML/LOGS/ml_trace_live.log` even when the
  on-screen text is unreadable.
- The loop checks for a menu before every GUI call. If Canon's menu is open, or
  is opened during the wait, it returns without `exit_play_qr_mode()`,
  `force_liveview()`, `SetGUIRequestMode()` or any fake button. On this port
  `force_liveview()` also returns early while a menu is open, and it no longer
  calls `SetGUIRequestMode(0)`.
- `focus_stack_ensure_preconditions()` returns 1/0; all callers abort the
  sequence on 0. Do not ignore the return value.
- Older code looped forever until `lv` became 1. With LiveView disabled in
  Canon's menu that was an endless loop: the centered "Please switch to
  LiveView" message kept repainting, and the repeated `SetGUIRequestMode(0)`
  closed/obscured the Canon menu, so the user could not reach the setting and
  had to remove the battery.

---

## 6. Exposure and property writes

### 6.1 ML's wrapper is off; exposure properties can be written through Canon's function

`CONFIG_PROP_REQUEST_CHANGE` is disabled on the 450D, so the normal ML
`prop_request_change()` path is a no-op.  That is why the generic ML exposure
setters did nothing.  Direct Canon calls with the right length do work for Tv,
ISO and aperture; each now has a narrow 450D-specific helper.

A **direct** Canon call with the right length does work for Tv.  Verified with
`modules/tvprobe` in M mode on 450D 1.1.0:

```text
shutter: prop=80000005 len=4 raw=112 hex=70000000
write:   prop=80000005 raw=120 len=4 ms=4
after:   prop=120 len=4 ms=4 lens_raw=120 lens_ms=4
```

So `PROP_SHUTTER` (`0x80000005`) is 4 bytes, and
`_prop_request_change(0x80000005, &raw, 4)` is accepted; the property readback
and ML's `lens_info.raw_shutter` both change.  `PROP_SHUTTER_RANGE` is not
available on this body (`prop_get_value` returns err 29).

Confirmed: the captured JPEG EXIF followed A -> B and B -> A in both
directions (1/125 <-> 1/250).  ISO and aperture use the same Canon request
handler in the live property table (`0xFFC37734`): the three descriptors only
differ in the MPU property ID passed as the handler argument (5 = Tv,
6 = Av, 7 = ISO).

**ISO (tested 2026-11-12, M mode):** direct writes to `PROP_ISO` are accepted
for the Canon 1/3-stop list from ISO 100 to 1600:

```text
raw:  72, 75, 77, 80, 83, 85, 88, 91, 93, 96, 99, 101, 104
ISO: 100,125,160,200,250,320,400,500,640,800,1000,1250,1600
```

The property and `lens_info.raw_iso` follow every value, and restoring the
previous value works; all 13 values were tested with `tvprobe`.  The labels
come from the `IsoDataToString` switch table at ROM1 `0xFF8D35CC` (file offset
`0xD35CC`).  Raw 64 (intended ISO 50) and raw 112 (intended ISO 3200) are
present in that table but are not manual ISO on this body: both writes are
accepted and then read back as `PROP_ISO = 0`, i.e. Auto ISO.  Do not send raw
values below 72 or above 104.  EXIF ISO has been confirmed in stills,
including ISO 250 (raw 83) even though Canon's own ISO menu did not update;
see 6.5.

The generic "Canon analog ISO" / "Canon digital ISO" subentries are hidden on
the 450D: `split_iso()` decomposes a 1/3-stop value into a whole-stop analog
part plus digital gain (e.g. ISO 250 shows analog 200 + digital +3), which is
misleading when the camera itself accepts the full ISO property.  Use the main
ISO entry or Equivalent ISO, which show the real value.

`prop_get_value(PROP_AUTO_ISO_RANGE)` returns `len=0` on this body.  The core
default is `auto_iso_range = 0x4868` (ISO 100...1600), so HDR's upper ISO
limit is still correct.

**Aperture (tested 2026-11-12, M mode):** direct writes to `PROP_APERTURE`
are accepted for the lens's valid stops.  With the 18-270 mm lens (raw range
36...79), raw 40/48/56/64/72 (f/4, f/5.6, f/8, f/11, f/16) all followed in
`PROP_APERTURE` and `lens_info.raw_aperture`, and restore worked.  EXIF
FNumber is present in stills.

`modules/tvprobe` has the Tv, ISO and Av probe actions.

The property manager has a separate persistent-save path for `0x020x` GUI
settings (table at `0xFFC30100`, mapping to `0x0006xxxx` storage IDs).
`PROP_SHUTTER` and `PROP_DRIVE` are not in that table, but that path is why
`CONFIG_PROP_REQUEST_CHANGE` stays off. See
`investigations/property-persistence/README.md` for the full map and the
Clear Settings recovery note.

**Implementation (core, `src/lens.c`):**

- `prop_change_shutter_450d()` calls Canon's
  `_prop_request_change(PROP_SHUTTER, &raw, 4)` directly, then polls
  `lens_info.raw_shutter` for up to ~300 ms (30 x 10 ms).
- `prop_set_rawshutter()` and `prop_set_rawshutter_approx()` use that helper on
  450D and round the requested value to the known table first; other bodies
  keep `prop_request_change_wait()`.
- `lens_set_rawshutter()` therefore actually changes Tv on the 450D, so
  `adv_int` Tv keyframes, HDR Tv bracketing, Expo-lock Tv adjustment and
  `shutter_toggle()` all reach the same path.
- `prop_change_iso_450d()` and `prop_change_aperture_450d()` use the same
  direct call (`PROP_ISO` / `PROP_APERTURE`, 4 bytes) and poll
  `lens_info.raw_iso` / `lens_info.raw_aperture`.
- `prop_set_rawiso()` / `prop_set_rawaperture()` use those helpers on 450D and
  keep the generic `prop_request_change_wait()` path on other bodies.
- `prop_set_rawiso()` rounds to the explicit `canon_450d_iso_raw[]` table and
  never sends raw 64 or 112 (they would become Auto).
- `prop_set_rawaperture()` still uses the Canon 1/3 or 1/2 stop rule and the
  lens's `raw_aperture_min/max`; no body-specific aperture table is needed.

**The 450D ISO table:** the GUI's `IsoDataToString` switch table at ROM1
`0xFF8D35CC` lists the 1/3-stop values:

```c
72, 75, 77, 80, 83, 85, 88, 91, 93, 96, 99, 101, 104
```

`is_450d_known_iso()` / `round_450d_iso()` use this table, and
`is_450d_iso_value()` lets the Expo ISO menu step through it.  The table also
contains 64 (ISO 50) and 112 (ISO 3200), but the MPU maps both to Auto on this
body; do not use them.

**The 450D Tv table:** the body accepts the 1/3-stop set from 1/4000 to 30",
and the raw spacing is **not** uniform, so an explicit 52-entry table is used
(`canon_450d_shutter_raw[]`).  Do not replace it with a `raw % 8` rule:

```c
152,149,146,144,141,138,136,133,130,128,
125,122,120,117,114,112,109,106,104,101,
 98, 96, 93, 90, 88, 85, 82, 80, 77, 74,
 72, 69, 66, 64, 61, 58, 56, 53, 50, 48,
 45, 42, 40, 37, 34, 32, 29, 26, 24, 21,
 18, 16
```

`is_450d_known_shutter()` tests membership and `round_450d_shutter()` snaps to
the nearest entry.  Values outside the list (notably 1/8000, 1/350, 1/450,
1/700) are refused or rounded; 1/4000 is raw 152 and 30" is raw 16.

**Expo -> Shutter/ISO/Aperture (`src/shoot.c`):**

- `shutter_toggle()` does not use `expo_menu_readonly()` on 450D and skips
  every `codes_shutter[]` entry that is not in the 450D table.
- `iso_toggle()` uses `is_round_iso()` which on 450D accepts the 13-value
  Canon 1/3-stop list (via `is_450d_iso_value()`); the menu previews the value
  and `apply_pending_expo()` writes it after Canon's piggybacked menu closes.
  It stops at ISO 100/1600 instead of wrapping to Auto.  The generic "Canon
  analog ISO" / "Canon digital ISO" subentries are hidden on 450D.
- `aperture_toggle()` previews and queues the next stop while the menu is open
  (`pending_av`); `apply_pending_expo()` writes it on close.
- Steps stop at the ends instead of wrapping: 1/4000 does not roll to 30" and
  vice versa.
- Use M or Tv for Tv, M for ISO, and M/Av for aperture; in P/Tv the AE task may
  override a manual value.

**`tvprobe` module:** read/write/toggle probe for `PROP_SHUTTER`, `PROP_ISO`
and `PROP_APERTURE`.  The ISO probe tests the full 1/3-stop list plus explicit
ISO 50/3200 (both fall back to Auto).  Validated logs in `work/TVPROBE.LOG`.

**`tvseq` module:** fixed four-step sequence on top of the same direct path:

```text
1/125 (112) -> 1/250 (120) -> 1/500 (128) -> 1/1000 (136)
```

- Requires M or Tv, LiveView off, a stopped intervalometer and an interval of
  at least 2 s.  **Any drive mode is allowed.**
- Tv is changed **once per interval iteration**, not once per frame.  A burst
  in one iteration uses one Tv; every frame in that burst should have the same
  JPEG EXIF shutter.
- After interval 4 it restores the captured Tv and calls
  `intervalometer_stop()`.  The sequence is not looped.
- Per-interval records stay in RAM; **Dump sequence log** writes
  `A:/TVSEQ.LOG` and refuses while the intervalometer runs.
- Validated log in `work/TVSEQ.LOG`; procedure in `modules/tvseq/README.md`.

**Consequences:**

- Expo Shutter is writable on the 450D through the direct helper, restricted to
  the Canon 1/4000...30" 1/3-stop table;
- Expo ISO is writable through the direct helper, restricted to the Canon
  100...1600 1/3-stop table; ISO 50/3200 fall back to Auto and are not exposed;
- Expo Aperture is writable through the direct helper, restricted to the lens
  range and Canon 1/3 or 1/2 stop values;
- a property-specific helper can call `_prop_request_change()` directly after
  its length/value range has been verified;
- do not enable the generic `CONFIG_PROP_REQUEST_CHANGE`, and do not expose
  `0x020x` settings except the reviewed LCD-brightness helper
  (`prop_change_lcd_brightness_450d()`; `0x02040000`, 4 bytes, 1..7; 6.8);
- do not run a background half-shutter/`SW1` to apply exposure: it can overlap
  the user's own shutter press and crash the camera.

### 6.2 Canon locks properties while its piggybacked menu is open

`piggyback_canon_menu()` opens Canon's menu so ML can draw over it. While that
menu is open, some property writes are ignored.

**Rule:** if a write must happen, defer it until after
`close_canon_menu()` and `display_idle()`, then read it back with
`prop_get_value()` and warn if it did not stick.

The reviewed LCD-brightness write (6.8) was verified with the Canon/ML menu
closed.  `adjust_backlight_level()` from the ML menu still needs a check,
because the ML menu is piggybacked over Canon's menu.

### 6.3 `apply_pending_expo()` must not press the shutter

It only writes properties. Do not add `SW1`/`SW2` or a half-shutter wait there.

### 6.4 `adv_int` exposure keyframes on the 450D (Tv/ISO/Av work; Kelvin WB does not)

**Symptom:** `adv_int` loads, its keyframe menu works and its
`CBR_INTERVALOMETER` runs, but ISO, aperture and WB never change.  Tv was the
first exception (see the update below).

**Cause:** `adv_int_cbr()` calls `lens_set_rawshutter`, `lens_set_rawiso`,
`lens_set_rawaperture` and `lens_set_kelvin`. Those go through
`prop_request_change*()`, which is compiled out on this port because
`CONFIG_PROP_REQUEST_CHANGE` is not defined. Even if it were enabled, the
40D/450D guard in `src/property.c` would only allow `PROP_AFPOINT`.
`platform/450D.110/features.h` still defines `FEATURE_EXPO_ISO`,
`FEATURE_EXPO_SHUTTER`, `FEATURE_EXPO_APERTURE` and `FEATURE_WHITE_BALANCE`, so
the Expo menu and `adv_int` compile and link; the backend was inert for
ISO/aperture/WB.

**Update:** Tv, ISO and aperture are the exceptions.  `lens_set_rawshutter()`,
`lens_set_rawiso()` and `lens_set_rawaperture()` now use direct Canon
`_prop_request_change()` helpers on 450D, rounded to the Canon 1/3-stop tables
(Tv and ISO) or the lens aperture range.  Expo Shutter/ISO/Aperture are
enabled, and `adv_int` keyframes / HDR bracketing can use the same path.  WB
mode and shift writes are direct too (17.13), but there is no Kelvin
temperature mode: `lens_set_kelvin()` selects Custom WB and ignores the
requested value.  The `tvseq` module provides a fixed four-step Tv sequence
for the built-in intervalometer.

**What still works:**

- interval-time keyframes, because `set_config_var("interval.time")` changes an
  ML config value;
- focus keyframes in LiveView/AF, because `lens_focus_enqueue_step()` uses lens
  commands;
- Tv keyframes, through the direct `PROP_SHUTTER` helper, in M/Tv;
- ISO/aperture keyframes, through the direct `PROP_ISO`/`PROP_APERTURE`
  helpers, in M/Av; in other modes the AE task may override them;
- ISO/aperture can also be overridden in LiveView via Expo Override; that path
  writes the LV AE fields (`CONTROL_BV_*`) and does not set Canon's still-image
  menu values or EXIF.
- bulb-duration keyframes now have a real target (`bulb.duration`) because
  `FEATURE_BULB_TIMER` is enabled; they still need a hardware run with
  `adv_int` and bulb mode.

**Rule:** `adv_int` can ramp **Tv, ISO and aperture** on this camera through
the direct helpers, within the Canon value tables.  Kelvin WB keyframes have
no temperature effect: `adv_int` still calls `lens_set_kelvin` after every
intervalometer shot, but on the 450D that call selects Custom WB (17.13) and
ignores the requested value.  WB mode and GM/BA shifts are written directly
and work.

**Test status:** ISO and aperture Expo entries are verified.  Advanced Bracket
(HDR stills) is now enabled; see 6.6.  `adv_int` ISO/Av keyframes and Expo Lock
still need a hardware run; they use the same `lens_set_raw*` / `hdr_set_raw*`
helpers.

### 6.5 Canon's ISO menu/LCD may not follow a direct ISO write

**Symptom:** ML writes ISO (for example ISO 250 via Expo -> ISO), the property
readback and `lens_info.raw_iso` show 250, and the captured JPEG EXIF ISO is
250, but Canon's own ISO menu/LCD still shows the old value.

**Cause:** the direct `_prop_request_change(PROP_ISO)` path reaches the AE/MPU
and the exposure/EXIF path, but Canon's GUI ISO model is not refreshed by that
write.  A change made with Canon's own ISO button updates the menu; an ML
direct write does not necessarily do so.

**Rule:**

- do not use Canon's ISO menu/LCD as the verification for an ML ISO write;
- use `prop_get_value(PROP_ISO)`, `lens_info.raw_iso` and the JPEG EXIF ISO;
- the stale menu does not mean the ISO was rejected: ISO 250 was confirmed in
  EXIF while Canon's menu did not change;
- this is a GUI state-model issue, not an exposure failure;
- expect the same for other direct exposure writes: verify with property
  readback or EXIF, not with Canon's menu display.

### 6.6 Advanced Bracket (HDR stills) is enabled on the 450D

`FEATURE_HDR_BRACKETING` is now defined in
`platform/450D.110/features.h`.  The generic `all_features.h` dependency on
`CONFIG_PROP_REQUEST_CHANGE` is intentionally bypassed because Tv, ISO,
aperture, AE compensation and flash AE compensation now have direct 450D
helpers.  Do not enable the generic wrapper just to get HDR bracketing.

Menu: **Shoot -> Advanced Bracket**.

Settings:

- **Bracket type:** Exposure (Tv,Ae), Exposure (Flash), DOF (Aperture)
- **Frames:** Autodetect or 2...12
- **EV increment:** 0.5...8 EV
- **Sequence:** `0--`, `0-+`, `0++`
- **2-second delay**
- **ISO shifting:** OFF, Full, Half

How it runs:

- one shutter press, first frame at 0 EV, then the configured sequence;
- Exposure (Tv,Ae): M uses shutter, non-M uses AE compensation; ISO shifting
  can consume part or all of each EV step before the main variable;
- DOF (Aperture): changes aperture and compensates with shutter in M (or lets
  Canon meter in auto modes), keeping the overall exposure roughly constant;
- Exposure (Flash): changes flash exposure compensation, optionally with ISO
  shifting first;
- ISO shifting lowers ISO for darker frames (down to ISO 100) and raises it
  for brighter frames (up to max Auto ISO, default 1600), in full-stop steps;
- all changed values are restored after each frame.

Direct helpers used by HDR on the 450D:

- `hdr_set_rawiso()` -> `prop_set_rawiso_approx()` -> `prop_change_iso_450d()`
- `hdr_set_rawaperture()` -> `prop_set_rawaperture_approx()` ->
  `prop_change_aperture_450d()`
- `hdr_set_rawshutter()` -> `prop_set_rawshutter_approx()` ->
  `prop_change_shutter_450d()`
- `hdr_set_ae()` -> `lens_set_ae()` -> `prop_change_ae_450d()`
- `hdr_set_flash_ae()` -> `lens_set_flash_ae()` ->
  `prop_change_flash_ae_450d()`

The `PROP_AE` (`0x80000008`) and `PROP_STROBO_AECOMP` (`0x80000009`) descriptors
use the same Canon request handler as Tv/ISO/Av (`0xFFC37734`), with MPU IDs
8 and 9.

**Test status (2026-11-12):** hardware-tested successfully:

- M-mode exposure bracket with ISO shifting OFF/Full/Half;
- DOF/Aperture bracket in M and Av;
- non-M exposure bracket using the direct `PROP_AE` helper;
- ISO values present in the JPEG EXIF.

Still untested:

- flash bracket using the direct flash-AE helper (needs a flash);
- HDR bracketing with bulb frames.

Caveats:

- use **M mode** for deterministic exposure bracketing; non-M modes rely on
  Canon AE;
- start with fixed **Frames** and a fixed EV increment; Autodetect enters
  playback after each shot to inspect highlights/shadows and is slower;
- set **Single drive manually** (`set_drive_single()` is a no-op on this port);
- turn **C.Fn-9 off**; HDR uses normal shutter releases;
- bulb/very long exposures now work through the 450D remote bulb path (5.6);
  HDR bracketing with bulb frames still needs testing;
- the HDR code's bulb-timer check is guarded by
  `defined(CONFIG_BULB) && defined(FEATURE_BULB_TIMER)`; without that guard the
  450D build fails on `bulb_timer`;
- verify ISO/Av/Tv in the JPEG EXIF, not in Canon's menu.

### 6.7 There is no usable AE meter value; use Av's computed Tv/ISO

The 450D does not expose a live exposure-meter value through the obvious
properties.  Tested with `Debug -> Meter probe` in `modules/tvprobe`, in M and
in Av, with the fake half-shutter confirmed (`hs=1`):

| Property | M mode | Av + Auto ISO | Verdict |
|---|---|---|---|
| `PROP_AE` (`0x80000008`) | 0 | 0 | exposure compensation, not a meter |
| `PROP_BV` (`0x80050010`) | 0 | 0 | not updated |
| `PROP_LV_BV` (`0x80050008`) | 0 | 0 | photo mode 0; LiveView untested |
| `PROP_SHUTTER_AUTO` (`0x8000002C`) | follows the fixed Tv | follows the metered Tv | **useful in Av** |
| `PROP_ISO_AUTO` (`0x8000002E`) | equals the fixed ISO in the probe; M + Auto ISO untested | follows Auto ISO | **useful in Av** |
| `PROP_APERTURE_AUTO` (`0x8000002D`) | fixed Av | fixed Av | not a meter |

Details:

- `PROP_AE` is the exposure-compensation property.  Writing it changes EC;
  reading it returns the last written/Canon EC value, not the meter reading.
  `lens_info.ae` is just a cached copy and stays 0 in normal metering.
- `PROP_BV` is a device-9 property, but the camera does not update it in photo
  mode on this body.  Do not build a meter on it.
- In **Av + Auto ISO**, after a half-shutter press and about 0.8 s,
  `PROP_SHUTTER_AUTO` and `PROP_ISO_AUTO` become nonzero and follow the light.
  They stay at the last metered value and do not update continuously.
- The values are noisy during a light change (for example Tv 107 -> 61 and ISO
  raw 80 -> 96).  A controller needs a settle time, deadband and hysteresis.
- M + Auto ISO was not conclusively tested: the M probe ran with fixed ISO 100,
  so `PROP_ISO_AUTO` simply matched it.  Test with ISO Auto before relying on
  M + Auto ISO.
- `lens_info.raw_shutter` follows `PROP_SHUTTER_AUTO` in Av; when ISO is Auto,
  `lens_info.raw_iso` is 0, so use `lens_info.raw_iso_auto` / `PROP_ISO_AUTO`
  for the actual ISO.  `lens_info.iso_equiv_raw` is set from `raw_iso`, so it
  is 0 in Auto ISO.
- Direct `PROP_SHOOTING_MODE` writes switch Av <-> M.  `set_shooting_mode()`
  now uses that direct path on the 450D and sets `ml_changing_shooting_mode`
  so the property handler does not stop the intervalometer.

Practical consequence:

- a pure M-mode AE loop is not possible through `PROP_AE`/`PROP_BV`;
- use Av + Auto ISO as the meter (`PROP_SHUTTER_AUTO`/`PROP_ISO_AUTO`) and
  either stay in Av or switch to M when a shutter cap is needed;
- the fallback, if Av metering is not enough, is JPEG brightness after each
  shot.

Scene EV from an Av exposure:

```c
ev = APEX10_RAW2TV(raw_shutter)
   + APEX10_RAW2AV(raw_aperture)
   - APEX10_RAW2SV(actual_iso_raw);
```

Then for a target Tv and Av:

```c
sv = APEX10_RAW2TV(tv) + APEX10_RAW2AV(av) - ev;
iso_raw = APEX10_SV2RAW(sv);
```

`modules/nightcap` uses this to cap the shutter.

### 6.8 LCD brightness is the one reviewed `0x020x` write

**Verified on hardware (2026-12-02, 450D 1.1.0), Canon/ML menu closed:**

```text
lcd.brightness: prop=02040000 len=4 raw=1..7   (Canon menu 1..7)
write same:  raw=7 -> 7      (accepted, panel unchanged)
write 1:     raw=7 -> 1      (panel dims, backlight_level=1)
write 7:     raw=1 -> 7      (panel brightens)
restore:     raw=7
```

- `PROP_LCD_BRIGHTNESS` = `0x02040000`, **4 bytes**, range **1..7**.
- `0x0204000C` (auto level) and `0x0204000D` (brightness mode) return
  **err 29** on this body; there is no auto mode to disable.
- The value is persistent (SaveSlaveProperty `0x0006000c`), so each dim/undim
  cycle writes NVRAM.  Prefer `Off` for long unattended runs.
- The write is exposed through `prop_change_lcd_brightness_450d()` in
  `src/property.c` (cached length from `prop_get_prop_len()`, range 1..7) and
  `set_backlight_level()` in `src/tweaks.c`.  `modules/intprog` uses it for
  the `Dim` display option.
- This is the **only** reviewed `0x020x` write.  Do not generalize it to other
  `0x020x` IDs, and do not relax the 4-byte length or the 1..7 range.
- `adjust_backlight_level()` from the ML menu is still untested (6.2).

---

## 7. mj_rec: LiveView MJPEG recorder

### 7.1 Source is the LV JPEG buffer, not a full-resolution sensor stream

`mj_rec` hooks `0xFFAD586C` (LV JPEG encode path) and copies the 848x560 JPEG
into an AVI.  The hook is installed only when a BL from `0xFFAD586C` can
actually reach the callback: the TCC relocate block moves between the small
heap (`0x00xxxxxx`) and `shoot_malloc` (`0x17xxxxxx`) depending on the module
set.  Out of range, the module installs a two-instruction trampoline in the
small heap (15.5); if no reachable target can be built it does not patch at all
and polls `MEM(0x8304)/MEM(0x8308)` from the first frame.  When the hook is
installed but no frame arrives within 2 s it is removed and capture continues
by polling (the `lvfocus` method); polling is slower but works.  It cannot
produce true 720p/1080p; "480p/720p" options only change the AVI header and the
player upscales the native JPEG.

### 7.2 The ROM patch and FIO buffers are lazy for a reason

Patching `0xFFAD586C` locks caches, so `mj_rec_prepare()` does it only when
recording starts, and only after checking that the BL can reach its target
(15.5).  Capture uses two configurable FIO buffers (512 KB to 2 MB each,
default 1 MB), allocated on Start and freed on Stop; the old 2 x 4 MB
allocation consumed ~672 KB of the small Canon heap in `shoot_malloc`
bookkeeping alone and pushed the 512 KB reserve negative.

### 7.3 `mj_rec` now fills the AVI index

The original `mjpegCloseFile()` wrote an empty `idx1` (`pindex_real_size` stayed
0), so seeking did not work.  The module now appends one `00dc` entry per
committed frame and rewrites the RIFF size to include the index.

**ARMv5 unaligned-store trap:** the `ICMT` size field is at header offset 266
and `ICRD` at 338, both 2-byte aligned.  A direct `*(uint32_t*)p = value` is an
unaligned word store; the 450D CPU aligns it down by two bytes, overwriting the
chunk ID (`ICMT` became `IC@\0`) and leaving the size field at 264/336.  ffmpeg
then parses the comment text `Motion JPEG Movie ...` and reports
`tag JPEG has size 1987005728` (`" Mov"`).  Use a byte-safe `memcpy` helper
(`mj_store_u32()`) for every AVI size field at an unaligned offset.

The `tl_video` writer inherited the same header layout and must follow the same
rule.  Its `ICMT`/`ICRD` sizes were written with plain `*(uint32_t*)` stores, so
every timelapse AVI carried a corrupted `INFO` list and ffmpeg reported
`Something went wrong during header parsing, tag se s has size 1819044212`
(the parser had walked into `"Timelapse stills to MJPEG AVI"`).  The video data
was intact and playback continued after the warning.  `tl_video_avi.c` now uses
its `tl_put_u32()` byte store for every header size and keeps the `INFO`
strings 4-byte sized (`MAXSOFTDESC_SZ` 32, `MAXDATE_SZ` 24), so all size
fields are word aligned by construction.

### 7.4 The practical file-size limit is 2 GB, not 4 GB

- FAT32 allows 4 GiB - 1 byte;
- FAT16 caps at 2 GiB;
- this AVI writer is AVI 1.0 (single `movi`, `idx1`, no OpenDML), practically
  ~2 GB;
- the 450D's `FIO_SeekFile()` takes an `int32_t`, and `FIO_SeekSkipFile()`
  casts `int64_t` down to `int32_t`, so seeks beyond 2 GiB - 1 are impossible.

**Rule:** split at ~1.9 GB unless the writer can avoid seeking past 2 GiB.
`mj_rec` and `tl_video` now do: `idx1` is written at the current position, the
final header patch only seeks to 0, and periodic header rewrites stop above
2 GiB.  `mj_rec` auto-splits via menu **File size cap** (1, 2, 3 or 4 GB,
decimal bytes; default 2 GB): when the next buffer would make the final AVI
(data plus `idx1`) exceed the cap, the current file is closed and the next
`MJxxxxxx.AVI` is created without stopping the recording.

`tl_video` uses the same close sequence and menu **Split size** 0-4000 MB
(default 4000).  Its split check includes the index bytes, so a 4000 MB limit
stays below the FAT32 limit.  In Direct mode the periodic header rewrite is
skipped once the part passes 2 GiB; the final patch still runs.  A frame write
that fails midway sets a `partial` flag and `idx1` is skipped (the header
describes only the committed frames).

The 4 GB options leave a safe margin below the FAT32 limit so the index fits.
Use 1-2 GB for parts that must also play on the camera; 3-4 GB are PC-only
because `mjplay` rejects files above `0x7FFFFFFF`.  At 24 fps 1.9 GB is about
7 minutes at Canon quality, ~14 minutes at q=50 and ~30 minutes at q=17
(17.1).

**Observed failure at the wall:** a 16 GB card with 11 GB free produced a
4,294,934,338-byte AVI.  The next 384 KB buffer no longer fit in the 32,957
bytes left before 4 GiB - 1.  `FIO_WriteFile()` failed, the Canon LV screen
went black, the user pressed SET, and the module's `close` returned 0 because
the 891 KB `idx1` could not fit either.  The Canon settings menu and ML menu
kept working, and the heap was healthy.  The write failure is the trigger; do
not rely on handling it after the fact.  Check the remaining file space before
the write and stop/split first.  `mj_rec` now auto-splits at the configured
cap, treats a short `FIO_WriteFile()` as fatal, discards pending buffers, and
skips `idx1` if the file may end in a partial chunk.  Index entries are
committed only after a successful write, so a dropped buffer does not leave
`idx1` pointing at missing data.  A split or write failure posts a persistent
status-bar message (`MJ-rec: split failed`, `MJ-rec: card write failed`, ...);
the strip is hidden in LiveView and appears on return to photo mode.

### 7.5 CFS path limits: 20 chars per component, 254 total

**Symptom:** `dm.log` shows `[CFS] ERROR Code (0x1000000c)` for the AVI path,
even on `catFsCreate`/`catFsDelete`, and no file is recorded. The card still
has free space and other files (for example `ML/SETTINGS/mj_rec.cfg`) are
written normally.

**Cause:** the 450D FSU path parser (ROM1 `0xFFCEB698`) rejects any path
component longer than 20 characters and any full path longer than 254
characters, returning `0x1000000c`. It is **not** an 8.3 limit:
`PANO_0001.TXT` (13), `BOLT_DET.LOG` (12) and `TL_VIDEO.LOG` (12) are fine,
while `video_25_native_000001.avi` (26) is not. `catFsOpen` logs the same error
through its last-error path at `0xFFCE7854`. Invalid characters are a
different error (`0x10000008`), not `0x1000000c`.

**Rule:** keep every path component, including the extension, at 20 characters
or less, and the full path at 254 or less:

```c
snprintf(name, sizeof(name), "B:/DCIM/MJ%06d.AVI", num);
```

`MJ000001.AVI` (12) and `V25NAT_0001.AVI` (15) are fine;
`video_24_native_000001.avi` (26) is not. Store fps/size details in the AVI
header rather than the name.

The port enables `CONFIG_FIO_PATH_LIMITS_450D` and validates every created
file in `_FIO_CreateFileEx()` with `fio_path_is_valid()` from
`platform/450D.110/fio-names.c`. A bad path now fails with
`[FIO] 450D path limit ...` before Canon is called, instead of the opaque
`[CFS] ERROR Code (0x1000000c)`.

### 7.6 Auto-LiveView from the menu needs the Canon menu closed

When the ML menu is opened from the Canon menu, closing ML leaves Canon's menu
on screen. A Start action must:

1. close the ML menu;
2. close the piggybacked Canon menu with MENU and wait;
3. call `force_liveview()` with retries;
4. only then create the AVI.

Without step 2, the camera stays in Canon's menu and never enters LV.

On the 450D the final `fake_simple_button(BGMT_LV)` is a no-op: `BGMT_LV` is
`-12345678`, and `platform/450D.110/gui.c` drops negative event params before
Canon sees them. `force_liveview()` therefore uses
`fake_simple_button(BGMT_PRESS_SET)` (the real LiveView button, `p=4`) instead
(12.5), and does not call `SetGUIRequestMode(0)` on this port. Focus stacking
makes **one** attempt on the 450D; if `lv` stays 0 after it, abort with a
message instead of looping. That means Canon has LiveView disabled or rejected
the press.

### 7.7 `mj_rec` must not depend on another module

Do not link `tl_video` (or anything else) against `mj_rec.mo`. Cross-module
symbols are fragile and the user may not have `mj_rec` loaded. Copy the small
RIFF/AVI writer instead.

---

## 8. tl_video: stills to MJPEG AVI

### 8.1 It is a file-to-file converter

It reads intervalometer JPEGs and appends them to an AVI. No JPEG re-encoding,
no ROM patch, no LV buffers. Keep it independent of `mj_rec`.

### 8.2 The 450D has no S2/S3 JPEG sizes

The available sizes are L/M/S (Fine/Normal). Do not expose S2/S3 labels.
S Fine (2256x1504) is the practical choice for HD playback and on-camera AVI
size.

`tl_video` now has a **Frame size** row (Native / L Fine / M Fine / S Fine).
It is applied when the intervalometer starts, through
`lens_set_jpeg_size_450d()`: all three quality properties (`2f/30/31`) are
written and only the JPEG size bits (8-11) are changed, so RAW/RAW+JPEG flags
are preserved.  Hardware confirmed that L Fine -> S Fine changes the captured
JPEG.  The module still reads the real JPEG dimensions and writes them into the
AVI header.

### 8.3 Direct mode must not starve the shoot task

At intervals below ~2 s, reading the JPEG back from the card and writing the
AVI can delay the next shot. Use a low-priority writer, a file-number queue,
and fall back to After-sequence mode when the queue overflows or the interval is
too short.

### 8.4 Keep stills by default

Do not delete JPEGs until the AVI write has succeeded. A power loss leaves the
stills intact; the AVI may need a repair/post-pass.

### 8.5 The menu is under Shoot -> Intervalometer

The implemented `tl_video` module registers under
**Shoot -> Intervalometer -> Timelapse video**.

The `Auto build` switch controls only the automatic intervalometer conversion.
Manual `Build video` works with it OFF.

---

## 8A. bolt_det and DCIM scanner pitfalls

These came from the lightning-stills module (`modules/bolt_det/`) and apply to
any module that scans the card.

### 8A.1 Menu warnings on editable entries freeze the menu

**Symptom:** the 450D menu freezes when a module sets a warning on a
configurable row.

**Rule:** only call `MENU_SET_WARNING()` from a non-editable **Status** row or
from a display-only entry. Do not set warnings from editable value rows. This
was seen in `timelapse_video` and is a hard rule for `bolt_det`.

### 8A.2 `get_dcim_dir()`, `get_file_prefix()` and `file_number` are unreliable

Observed on this port:

- `get_dcim_dir()` can remain `000CANON` after Canon creates `100CANON`;
- `get_file_prefix()` can return `.*s`;
- `get_shooting_card()->file_number` can remain `0`.

**Rule:** for post-sequence scanners, walk `B:/DCIM/*` yourself, parse names as
`<prefix><4 digits>.JPG`, keep a per-folder baseline, and never rely on those
helpers alone.

Directory enumeration has three more traps on this port:

- opening a subfolder while the parent listing is still open can skip entries
  (450D FIO builds share iteration state).  Collect the folder names, close
  the parent handle, then scan each folder;
- a directory path can require a trailing slash.  Try the path as given, then
  `<path>/`;
- some FAT builds report directory entries with `mode 0x22` instead of
  `ATTR_DIRECTORY`.  For Canon stills the `NNNNCANON` name is enough.

### 8A.3 Do not decode full JPEGs for thumbnails

Canon stores the preview thumbnail in the EXIF APP1 segment. Read at most
96 KB from the start of the JPEG and parse:

```
SOI -> APP1 -> Exif\0\0 -> TIFF header -> IFD0 -> IFD1
IFD1 tag 0x0201 = thumbnail offset
IFD1 tag 0x0202 = thumbnail length
```

Every offset and length must be bounds-checked. A missing/invalid thumbnail
must be skipped, not treated as a zero frame.

### 8A.4 Card I/O while the ML menu is open can block

**Rule:** scanner/worker tasks must wait until the ML menu is closed before
FIO calls. Do not touch the card from menu update functions.

### 8A.5 Module coexistence

`timelapse_video` and `bolt_det` can both scan the same intervalometer stop.
This is usually harmless duplicate I/O, but:

- if `timelapse_video` has "Delete stills" enabled, it can remove JPEGs before
  `bolt_det` scans them;
- if `bolt_det` uses Move, it can remove frames before `timelapse_video`
  converts them.

**Rule:** keep original stills by default; if both modules are enabled, document
the order (convert first, then classify/move) and warn about Delete/Move.

### 8A.6 `FIO_SeekSkipFile()` is 32-bit on this port

Small forward-only thumbnail reads are fine, but never seek beyond 2 GiB - 1.
Do not create cross-module dependencies; copy the small scanner helpers.

### 8A.7 `is_dir()` returns false for empty directories

**Symptom:** a module creates `B:/DCIM/TIMELAPSES`, then immediately thinks it
does not exist and falls back to another path. In `tl_video` this produced
`B:/TIMELAPSES` and a video in `B:/DCIM/000CANON` instead of the selected
`B:/DCIM/TIMELAPSES`.

**Cause:** `is_dir()` is implemented as `FIO_FindFirstEx(path, ...)`. On this
port that call reports an error for a directory with no entries, so a newly
created empty directory is treated as missing. `FIO_CreateDirectory()` calls
`is_dir()` internally too, so a successful creation can be followed by a false
negative.

**Rule:** test a directory by listing its **parent** and comparing the entry
name with `ATTR_DIRECTORY`; do not call `is_dir()` on a directory that may be
empty. For creation, do not trust `FIO_CreateDirectory()` alone: create a short
probe file with `FIO_CreateFile("<dir>/TLPROBE.TMP")`, which creates missing
parents recursively and proves the directory is writable, then remove the
probe. `tl_video` now uses this in `tl_make_dir()` and only uses the root-level
`B:/TIMELAPSES` when `B:/DCIM` is absent; if `DCIM` exists but its
`TIMELAPSES` child cannot be created, it falls back to the stills folder
instead of creating a second directory.

---

## 9. Build system and patch

### 9.1 GCC 10 needs `-fcommon`

The 2010-era source relies on tentative-definition merging. `Makefile.setup`
must contain `-fcommon`, or the link fails with multiple definitions.

### 9.2 Python 3 migration is required

Several build scripts were Python 2. The current patch includes Python 3
versions, including `modules/readme2modulestrings.py` (the module build fails
without it) and `Makefile.user.default` (`PYTHON=python3`).

### 9.3 The patch must include non-firmware files

A firmware-only patch is not enough:

- `modules/mj_rec/mj_rec.c`
- `modules/timelapse_video/*`
- `modules/bolt_det/*`
- module build scripts (`modules/Makefile.modules`,
  `modules/Makefile.modules.default`)

The updated patch applies to pristine commit `68d05174d909` and builds:

```
make 450D
make -C modules/mj_rec
make -C modules/timelapse_video
make -C modules/bolt_det
```

See 18.5 for the full patch scope (firmware, module sources, picojpeg2,
Python scripts and docs).

### 9.4 Exclude generated artifacts from the patch

Do not include `menuindexentries.h`, `version.c`, `module_strings.h`, `.o`,
`.d`, `.dep`, `.mo`, `.sym`, `autoexec`, `build_tools/xor_chk`, or the stale
root `readme2modulestrings.py`.

### 9.5 Only load modules known to be safe on this 450D

`mlv_rec`, `raw_rec` and similar modules with property handlers have caused
property-list corruption on this port.  The modules documented here are
`mj_rec`, `tl_video`, `bolt_det`, `lvfocus`, `tvprobe`, `tvseq`, `stacker` and
`nightcap`; load only what you need, and do not load the upstream
extra-modules set.  Test any new module that registers property handlers in
isolation first.

---

## 10. 450D platform matrix

| Item | 450D.110 |
|---|---|
| Firmware | 1.1.0 |
| Build target | `450D.110` |
| Sensor | 12.2 MP, 4272x2848 |
| Video | **no movie mode, no H.264** |
| LiveView stream | 848x560 JPEG (the only live image source, 7.1); the 1024x680 YUV buffers are separate and are not the image source (3.16b, 3.18) |
| Silent/electronic shutter | **not available** |
| `CONFIG_LIVEVIEW` | yes |
| `CONFIG_BULB` | yes |
| `FEATURE_INTERVALOMETER` | yes |
| `FEATURE_HDR_BRACKETING` | yes (Advanced Bracket; M exposure, DOF and non-M AE tested; flash and bulb-frame HDR untested) |
| `FEATURE_PICSTYLE`, `FEATURE_WHITE_BALANCE` | yes (Picture Style is applied; WB mode and GM/BA writes are confirmed, but Kelvin maps to Custom and `adv_int` Kelvin keyframes have no temperature effect, 6.4, 17.13) |
| `FEATURE_FOCUS_STACKING` | yes (capture-only, 5.9; **Auto LV** default ON presses SET; Canon's LiveView function must be enabled, otherwise the action fails safely with a message) |
| `FEATURE_MLU` | **not enabled** (MLU code paths are not built) |
| `FEATURE_BULB_TIMER` | yes (remote bulb start/end + `0x80030025` counter; 2...30 s tested) |
| Silent-picture support | **not available** |
| `ML_PICSTYLE_AUTO` | `n` -> compiles `picstyle-noauto.c` |
| Module name limit | 8 characters |
| Card | SD/SDHC, mounted as `B:` |
| Display | 720x480, bitmap overlay, no touchscreen |

Consequences:

- "HD video" can only mean upscaled LiveView JPEG or stills assembled into
  MJPEG. There is no true 720p/1080p capture.
- A single bulb exposure yields exactly one frame. The mirror can stay up
  across frames only in LiveView.
- The camera cannot stream full-resolution frames from the sensor.

---

## 11. Boot chain and bootflags

ML does **not** flash Canon firmware. It writes the card boot flag and loads
`autoexec.bin` from the card.

### 11.1 Boot flag offsets

| Filesystem | Partition type | `EOS_DEVELOP` | `BOOTDISK` |
|---|---|---|---|
| FAT16 | `0x06` | `0x2B` (11 bytes) | `0x40` (8 bytes) |
| FAT32 | `0x0B` / `0x0C` | `0x47` (11 bytes) | `0x5C` (8 bytes) |
| exFAT | `0x07` | `130` (11 bytes) | `122` (8 bytes) |

exFAT also writes the backup VBR and recomputes its checksum.

### 11.2 `"BOOTDISK"` is 8 bytes, not 11

**Symptom:** boot flag write corrupts adjacent bytes in the boot sector.

**Cause:** older code copied 11 (`0xB`) bytes from `"BOOTDISK"`, overwriting
three bytes past the 8-character string.

**Rule:** use `memcpy(..., "BOOTDISK", 0x8)` and
`memcpy(..., "EOS_DEVELOP", 0xB)`.

### 11.3 Check the device and allocation

`bootflag_write_bootblock()` must check that `dev` and the `fio_malloc` buffer
are non-NULL before reading/writing. A failed bootflag write prints a message
and returns.

### 11.4 Boot-flag failures and stock boot

If the camera boots Canon firmware instead of ML, check the boot flag, the
card filesystem and `autoexec.bin`. To diagnose a suspected ML regression,
boot without ML: remove/rename `autoexec.bin` or use a clean card.

---

## 12. GUI state and key map

### 12.1 `gui_state` values (non-5DC)

| Value | Name |
|---|---|
| 0 | `GUISTATE_IDLE` |
| 1 | `GUISTATE_PLAYMENU` |
| 2 | `GUISTATE_MENUDISP` |
| 3 | `GUISTATE_QR` |
| 9 | `GUISTATE_QMENU` |
| 12 | `GUISTATE_QR_ZOOM` |

`PLAY_MODE` and `MENU_MODE` are combinations of `gui_state` and
`CURRENT_GUI_MODE`:

```c
#define PLAY_MODE (gui_state == GUISTATE_PLAYMENU && CURRENT_GUI_MODE == GUIMODE_PLAY)
#define MENU_MODE (gui_state == GUISTATE_PLAYMENU && CURRENT_GUI_MODE == GUIMODE_MENU)
```

`GUIMODE_PLAY = 1`, `GUIMODE_MENU = 2`.

### 12.2 The ML menu mode is Canon's menu in photo mode

```c
#define GUIMODE_ML_MENU (lv ? 28 : 2)
```

In photo mode ML asks Canon to show its own menu (mode 2) and draws over it.
That is why closing ML's menu must also close the piggybacked Canon menu.

In LiveView, mode 2 is **ignored** (`gui=0 mode=0` stays unchanged), so the
port uses mode 28 (`gui=6 mode=28`). Mode 28 still leaves Canon refreshing
the LV bitmap; see 3.10 for the idle-buffer repaint workaround.

Do not send the MENU button to open a Canon backdrop in LV. It does not open
a menu (`opened=0`) and, if the ML menu is already shown, the event is
consumed by ML as the junkie-mode toggle (3.11).

Mode 0 hides the ML menu completely on this port; do not use it for the
piggyback.

### 12.3 Key map

| Code | Meaning |
|---|---|
| `BGMT_MENU` 0x05 | Canon menu |
| `BGMT_TRASH` 0x09 | opens the **ML menu** (`handle_ml_menu_erase`) |
| `BGMT_PLAY` 0x08 | playback; also stops the intervalometer |
| `BGMT_PRESS_SET` 0x04 | SET; toggles LiveView on the 450D (start in photo mode, stop in LV) |
| `BGMT_LV` -12345678 | synthetic LiveView request; dropped by the 450D GUI, do not use |
| `MLEV_REDRAW` -7 | internal ML "redraw" request |

Internal ML events with negative param are not passed to Canon's GUI.
`GUI_Control_Post(-7)` means `MLEV_REDRAW` was rejected.

### 12.4 `display_idle()`

```c
if (lv) return liveview_display_idle();
else return gui_state == GUISTATE_IDLE && !gui_menu_shown() &&
    ((!DISPLAY_IS_ON && CURRENT_GUI_MODE == 0) ||
     get_current_dialog_handler() == &ShootOlcApp_handler);
```

Do not do card I/O or property changes until this is true.

### 12.5 Sensor cleaning blocks menu and LiveView work

`sensor_cleaning` causes menu open/close and LiveView entry to be skipped.
`force_liveview()` waits for cleaning, waits for a held half-shutter, calls
`ResumeLiveView()`, then starts LiveView. Retry if `lv` remains 0.

**On the 450D the final step is not the generic `BGMT_LV` fake button.**
`fake_simple_button(BGMT_LV)` sends `-12345678`, and `platform/450D.110/gui.c`
drops negative event params before Canon sees them, so that path cannot start
LiveView here. The real
LiveView button is **SET (`p=4`)**, confirmed by the raw event trace; SET in
photo mode starts LV and SET in LV stops it. `force_liveview()` therefore uses
`fake_simple_button(BGMT_PRESS_SET)` on this port. It also deliberately does
**not** call `SetGUIRequestMode(0)`: that dismissed the Canon menu the user
needed in order to change **LiveView function settings**.

Do **not** use a direct `PROP_LV_ACTION` write for auto-entry. It bypasses
Canon's LiveView-preference check; when LiveView is disabled the LV app starts
far enough to hang the GUI and only a battery pull recovers it. Focus stacking
uses the normal SET button path instead and defaults to `Auto LV = ON` (5.9).

### 12.6 No string config

The ML config system only supports `CONFIG_INT`-style integers. Menus cannot
store a free-text path; output-directory choices must be enumerated.

---

## 13. Property write acceptance matrix

The 450D is not a "write any ML property" camera. Treat this table as the
starting point and verify with `prop_get_value()`.

| Property | Behavior on this port |
|---|---|
| `PROP_SHUTTER` (`0x80000005`) | 4 bytes; direct Canon `_prop_request_change()` accepted; property/lens/EXIF confirm 112<->120; Expo Shutter enabled, restricted to the 1/4000...30" table |
| `PROP_ISO` (`0x80000007`) | 4 bytes; direct Canon `_prop_request_change()` accepted for the 1/3-stop raw list 72,75,77,80,83,85,88,91,93,96,99,101,104 (ISO 100...1600); property, `lens_info.raw_iso` and EXIF follow (ISO 250 confirmed); raw 64/112 fall back to Auto (`0`); Expo ISO enabled; Canon's own ISO menu may remain stale (6.5) |
| `PROP_APERTURE` (`0x80000006`) | 4 bytes; direct Canon `_prop_request_change()` accepted within the lens's `raw_aperture_min/max`; property, `lens_info.raw_aperture` and EXIF follow; Expo Aperture enabled |
| `PROP_AE` (`0x80000008`) | 4 bytes; same Canon request handler as Tv/ISO/Av (MPU ID 8); direct helper added for HDR non-M exposure bracket and Expo compensation; reads 0 in M and Av and is **not** a meter value (6.7) |
| `PROP_STROBO_AECOMP` (`0x80000009`) | 4 bytes; same Canon request handler (MPU ID 9); direct helper added for HDR flash bracket and flash exposure compensation; needs hardware testing with a flash |
| `PROP_BV` (`0x80050010`) | 4 bytes, device 9 command `0x12`; reads 0 in M and Av; **not usable as a meter** (6.7) |
| `PROP_LV_BV` (`0x80050008`) | 3 bytes, special handler; reads 0 in photo mode; LiveView untested (6.7) |
| `PROP_SHUTTER_AUTO` (`0x8000002C`) | 4 bytes, read-only computed value; in Av + Auto ISO it follows Canon's chosen shutter after half-press (6.7) |
| `PROP_ISO_AUTO` (`0x8000002E`) | 4 bytes, read-only computed value; in Av + Auto ISO it follows Canon's chosen ISO after half-press (6.7) |
| `PROP_APERTURE_AUTO` (`0x8000002D`) | 4 bytes, read-only computed value; in Av it follows the fixed aperture |
| `PROP_SHOOTING_MODE` (`0x80000000`) | 4 bytes; direct `_prop_request_change()` Av<->M switching works; `set_shooting_mode()` now uses it on the 450D (6.7) |
| `PROP_PICTURE_STYLE` (`0x80000028`) | runtime 4 bytes; direct write **confirmed**: `0x86` -> Monochrome, `0x83` -> Landscape, and Canon's menu follows; Expo applies the style.  Custom `PROP_PICSTYLE_SETTINGS_*` remain read-only (4.7) |
| `PROP_PICSTYLE_SETTINGS_*` (`0x02060001`-`0x02060009`) | persistent 24-byte structs; read only so far; do not write without an exact read-modify-write (4.7) |
| `PROP_PC_FLAVOR1/2/3` (`0x04010001/3/5`) | read; name buffer may be short/absent |
| `PROP_PIC_QUALITY` (`0x8000002f`) | 4 bytes runtime; writing it alone only changes its readback.  All three (`2f/30/31`) must be written to change the real capture (`L Fine` -> `S Fine` confirmed by JPEG); `lens_set_jpeg_size_450d()` preserves RAW bits |
| `PROP_PIC_QUALITY2/3` (`0x80000030/31`) | 4 bytes runtime; must agree with `2f`; `QUALITY2` held a different value on the test body |
| `PROP_WB_MODE_LV/PH` (`0x80050018`/`0x8000000D`) | 4 bytes; direct writes **confirmed** (Auto/Sunny/Tungsten), property and `lens_info` follow; `lens_set_wb_mode()` uses them |
| `PROP_WB_KELVIN_LV/PH` (`0x80050019`/`0x8000000E`) | 4 bytes; direct writes accepted (e.g. 3200 = `0x0C80`), but Kelvin mode 9 is not in the 450D WB menu: the WB button stops cycling.  Do not select Kelvin; use Custom (6) |
| `PROP_WBS_GM`, `PROP_WBS_BA` (`0x80000010`/`0x80000011`) | 4 bytes; direct writes accepted, readback follows (0,0 tested); `lens_set_wbs_gm()/ba()` use them |
| custom WB gains | `lens_set_custom_wb_gains()` is compiled out on VxWorks -> no-op |
| `PROP_LCD_BRIGHTNESS` (`0x02040000`) | 4 bytes, persistent.  **Verified 2026-12-02:** Canon menu 1..7 read back as raw 1..7; a direct `_prop_request_change()` changes both the property/`backlight_level` and the panel (write 1 dims, 7 brightens, restore works).  The only reviewed `0x020x` write, through `prop_change_lcd_brightness_450d()` / `set_backlight_level()`; range 1..7 only (6.8) |
| `PROP_SCREEN_COLOR` (`0x0204000B`) | persistent GUI setting; the handler and `prop_get_value()` stay at `0` for every Screen color selection; never use it for the status-strip colour (3A.3). Do not write `0x020xxxxx` settings without an exact read-modify-write (4.7); the only reviewed exception is `PROP_LCD_BRIGHTNESS` (6.8) |
| `PROP_DRIVE` (`0x80000003`) | 4 bytes runtime; direct write **untested**. `lens_set_drivemode()` / `set_drive_single()` go through the disabled generic wrapper, so no drive mode is written on this port (5.9, 6.1) |
| `PROP_REMOTE_SW1` / `PROP_REMOTE_SW2` | **unsupported properties** |
| `PROP_REMOTE_RELEASE` (`0x8003000A`) | exposed in the 450D property table; the bulb path uses the start/end pair instead (5.6) |
| `PROP_REMOTE_BULB_RELEASE_START` (`0x8002000E`) | 4 bytes; direct write `1` opens the shutter; command property, no meaningful state readback (5.6) |
| `PROP_REMOTE_BULB_RELEASE_END` (`0x8002000F`) | 4 bytes; direct write `1` closes the shutter; readback stays 0 (5.6) |
| `0x80030025` | 4 bytes; Canon bulb-time counter: 0 while preparing, 1 one second after open, then increments per second (5.6) |
| `PROP_MLU` (`0x80000047`) | ML get/set are stubs; use C.Fn-9 instead |
| `PROP_LV_ACTION` (`0x80050022`) | 4 bytes; `0` = `LV_START`, `1` = `LV_STOP`. `PauseLiveView()`/`ResumeLiveView()` use it while LiveView is already running (3.10). A direct start write (`0`) bypasses Canon's LiveView preference: with LiveView disabled it starts the LV app far enough to hang the GUI, and only a battery pull recovers it. Use `fake_simple_button(BGMT_PRESS_SET)` instead (5.9, 12.5) |
| `PROP_LV_LENS_DRIVE_REMOTE` (`0x80050013`) | transient LiveView lens command; length from `prop_get_prop_len()` (fallback 4). The only reviewed direct write exposed while `CONFIG_PROP_REQUEST_CHANGE` is off; used for focus stepping (5.9) |
| `PROP_LV_FOCUS_DONE` (`0x80050002`) | notification/output; **not reliable** on the 450D; `lens_focus()` uses a 50 ms open-loop settle instead (5.9) |
| `PROP_LV_LENS` (`0x80050000`) | read-only lens state; provides `lens_info.focus_dist` / `focal_len`. The tested third-party 18-270 mm lens reports `fd=0` (5.9) |
| `PROP_HOUTPUT_TYPE` (`0x80030030`) | `0` = no info displayed in LiveView; changing it does not stop Canon's repaint (3.10) |

Rules:

- property lengths vary (1, 3, 4 and 24 bytes); write the length reported by
  `prop_get_value()` / `prop_get_prop_len()`, never assume 4 bytes;
- the reviewed LCD-brightness write is `PROP_LCD_BRIGHTNESS` (`0x02040000`,
  4 bytes, 1..7) through `prop_change_lcd_brightness_450d()`; the dim path uses
  the cached `prop_get_prop_len()` and refuses any other length (6.8);
- `prop_request_change_wait()` result and `prop_get_value()` readback are the
  reliable checks for the property itself;
- Canon's own menu/LCD can remain stale after a direct ISO write; use the
  property readback and the captured JPEG EXIF to confirm the exposure;
- canonical properties may be locked while Canon's piggybacked menu is open;
- never report "applied" without a readback; for stills, confirm the exposure
  in EXIF where possible;
- `lens_set_custom_wb_gains()` is a no-op on this VxWorks port;
- the 450D WB preset table, menu order and valid mode set are in
  `investigations/white-balance/README.md`.

---

## 14. Card, filesystem, config and numbering

### 14.1 Drive letter

The card is `B:` on the 450D. Use
`get_shooting_card()->drive_letter` rather than hardcoding `B:` in new code.

### 14.2 DCIM helpers are unreliable

- `get_dcim_dir()` can remain `000CANON` after Canon creates `100CANON`.
- `get_file_prefix()` can return `.*s`.
- `get_shooting_card()->file_number` can remain `0`.

Use a DCIM tree scanner and parse `<prefix><4 digits>.JPG`; see section 8A.2.

### 14.3 `get_numbered_file_name()` supports one substitution

It does `snprintf(filename, maxlen, pattern, num)`. The pattern must contain
exactly one integer conversion. The module filename patterns like
`video_24_native_%06d.avi` are built with a first `snprintf`, then this helper.

### 14.4 Folder and file-number rollover

Canon file numbers wrap at 9999 and folders can roll over. Sequence code
usually assumes `MOD(file_number + i, 10000)` within one folder; crossing a
folder boundary needs a new baseline/path.

### 14.5 Config is integer-only and stored in `magic.cfg`

- `CONFIG_INT` / `CONFIG_INT_UPDATE` only; no strings.
- `config_save()` is thread-safe and writes `magic.cfg`.
- `config_autosave` can be disabled; explicit `config_save()` is needed when a
  value must survive reboot (for example, turning the intervalometer OFF).
- Menu edits mark config dirty; direct variable assignments do not.

### 14.6 Filesystem limits

- FAT32: 4 GiB - 1 byte per file.
- FAT16: 2 GiB per file.
- AVI 1.0 as written here: 32-bit RIFF/`movi`/`idx1` fields, so 4 GiB - 1;
  `tl_video`/`mj_rec` avoid seeks past 2 GiB when closing the file (7.4).
- `mjplay` rejects files above `0x7FFFFFFF`; parts above 2 GB are PC-only.
- `FIO_SeekFile()` on this port is `int32_t`; never seek past 2 GiB - 1.

### 14.7 Directory creation

`FIO_CreateDirectory()` exists, but it can report success and then treat the
new empty directory as missing because it calls `is_dir()` internally
(8A.7).  Create output folders with the `TLPROBE.TMP` probe described in
8A.7, handle failure, and fall back to the stills folder.

---

### 14.8 Do not delete DCF files with FIO on the 450D

**Symptom:** deleting an image from `DCIM/100CANON` with `file_man` leaves
the image in Playback; erasing that stale entry then crashes with Err 99.

**Cause:** `FIO_RemoveFile()` removes the filesystem entry but does not update
Canon's FM/FC catalog. `FC_ReScanFile()` does not fix it either: it removes
the catalog entry, scans the directory with `FSUopenDir`, still sees the old
entry, and re-adds it with `ctgFileAdd`/`ctgFileSet`.

**Rule:** delete DCF files through the FC handle API instead:

```text
JPG:  FC_RemoveFileWithFreeCluster(handle | byFileType 2, 0, 0)
CR2:  FC_RemoveFileWithFreeCluster(handle | byFileType 1, 0, 0)
both: byFileType 0
```

The packed handle is `drive<<30 | 1<<28 | dir<<18 | file<<4 | byFileType`.
The FC delete wrapper is at `0xFFBB5898`; it is stubbed in
`platform/450D.110/stubs.S`.  A successful delete logs
`ctgFileRemove` and `ctgFileRemove FreeCluster`, with no `ctgFileAdd`.
See `docs/investigations/file-man-dcim-delete/`.

This behavior is 450D-only (`CONFIG_450D`); other platforms keep the
original `FIO_RemoveFile()` path.

**Files written outside Canon's capture pipeline** (for example the pano
module's `P2ST####.JPG`/`.BMP` in a DCIM folder) are not in the catalog until
Canon rescans the folder.  `FC_RemoveFileWithFreeCluster` then returns
`0x82110019` ("no such FC object").  `file_man` treats that code as "not in
the catalog" and falls back to `FIO_RemoveFile()`: there is no catalog entry
that could go stale.  Other FC errors still arm the guard.  Only
`.JPG/.JPEG/.CR2` are sent through FC; other extensions in DCIM (`.BMP`,
`.TXT`) go straight to FIO because Canon never catalogs them.

The catalog is keyed by `(dir, DCF number)`, so `P2ST0001.JPG` and
`IMG_0001.JPG` in the same folder resolve to the same handle.  Before an FC
delete, `fileman_use_fc()` checks for another file with the same number and a
different stem; if found, it uses FIO instead so the wrong file is never
deleted.  A RAW+JPG pair (same stem) is not ambiguous.

On-screen delete errors are readable strings now, e.g.
`Delete failed: card index busy; reboot before Playback`; the numeric code is
only written with `DryosDebugMsg`.

### 14.9 File Manager list right after Delete

**Symptom:** after deleting a file, `file_man` shows the same folder again
with the deleted file still listed (usually highlighted). Leaving the folder
and entering it again clears it, so users press Delete a second time on a
file that no longer exists.

**Cause:** Canon's `FSU`/directory read can still return a just-deleted entry
for a short while (see 14.8 and the `FC_ReScanFile` trace where
`FSUopenDir` still saw the deleted file).  `ScanDir()` therefore rebuilt the
menu with the old entry, and `restore_menu_selection()` selected it again.

**Rule:** the delete callback collects the full paths that were actually
removed in `fileman_hide_paths[]`; `ScanDir()` skips them for the one rescan
that follows, and the list is cleared right after.  The cursor is moved to the
next remaining file (`fileman_select_file_after()`).  This applies to both
DCF (FC) and non-DCIM (FIO) deletes.  Do not rely on an immediate directory
read after a delete without filtering.

The FIO branch (non-DCF paths, e.g. `B:/DCIM/TIMELAPSES/*.AVI`) no longer
ignores the result: every attempt writes
`[FILEMAN] FIO delete <path> = <rc> (0x<rc>)` with `DryosDebugMsg(50, ...)`
and shows `Deleted` or `Delete failed (0x<rc>)` in the menu status.  The raw
code is kept on purpose: `-1` (`0xffffffff`) is Canon's generic FIO failure,
and the next step (open handle, attribute, path) depends on it.  There is no
retry and no extra lookup; the status shows exactly what `FIO_RemoveFile()`
returned.

---

## 15. Memory, tasks, EDMAC and ROM patching

### 15.1 Task priorities and stacks used here

| Task | Priority | Stack |
|---|---|---|
| `shoot_task` | 0x1a | system |
| ML menu / event tasks | 0x1a | system/0x2000-0x8000 |
| `MJpeg_Poll_task` | 0x1a | 0x4000 |
| module writer/worker | 0x1b | 0x4000 |
| low-priority trace/debug | 0x1e | 0x2000 |

Do not create high-priority workers that can starve Canon's GUI or card tasks.

### 15.2 FIO buffers

`mj_rec` allocates two configurable buffers (512 KB to 2 MB each, default
1 MB) only when recording starts and frees them on Stop.  Allocating large
buffers at boot can starve Canon; the old 2 x 4 MB default consumed ~672 KB of
the small heap in allocator bookkeeping.  If the configured size does not fit,
the module retries at 512 KB.

`fio_malloc()` is `MEM_TEMPORARY | MEM_DMA`: suitable for short-lived file or
DMA buffers, not for long-lived module state.  Canon can reclaim it; `lvstack`
had a 330 KB temporary copy buffer reclaimed after about 90 s, after which the
LV JPEG pointer aliased it.  Use `malloc()` for small long-lived buffers and
keep the 512 KB reserve.

### 15.2b Do not allocate exactly the file size for a FIO read

`fio_malloc(size)` for a file read is unsafe on this port:

- a 24-byte `ML/doc/menuidx.dat` made a 24 B `TMP|DMA` block; the FIO/DMA read
  wrote past its end (reported as `over=+15`, i.e. 15 bytes past the data; the
  old format printed this as `[39/24]` underflow/overflow);
- a 57 KB `ML/doc/page-*.bmp` was just below `shoot_malloc`'s 64 KB minimum,
  so it fell back to `AllocateMemory` and failed the 512 KB floor.

The size tiers also select the allocator, which matters on a large module set:

| request | pool |
|---|---|
| `< 4 KB` (files up to ~3.5 KB) | `AllocateMemory` (`_alloc_dma_memory`) |
| `4-64 KB` | rounded up to 64 KB, `shoot_malloc` |
| `>= 64 KB` | exact size, `shoot_malloc` |

The tiny-file tier is deliberate.  `read_entire_file()` used to round everything
below 64 KB up to 64 KB, so every module `.cfg` read at boot took 64 KB from
`shoot_malloc` - and with 12 modules the TCC relocate block (1.4 MB) already
fills that pool.  The first config read succeeded, the second had nowhere to go
and the loader wedged (15.8).  Tiny files now get 4096 bytes (`size + 512`
slack, still >= 8 sectors, so the DMA overrun above cannot recur) and never
touch shoot.

`bmp_load()` keeps the 64 KB minimum (its pages are 20-60 KB).  `font_read()`
uses a fixed 4 KB chunk, and `bmp_load_ram()` rejects files smaller than the
54-byte BMP header.  The menu Help pages under `ML/doc` were the trigger for
the 24 B case; a truncated `menuidx.dat` or page file should now fail cleanly
instead of corrupting the heap.

The TCC module loader must **not** copy the whole `.mo` into a temporary
buffer.  `tvprobe.mo` (58,848 B), `tl_video.mo` (57,480 B) and `lvstack.mo`
(55,836 B) are below `shoot_malloc`'s 64 KB minimum; rounding to 64 KB then
hits `shoot_malloc`'s malloc-dependency guard or `AllocateMemory`'s 512 KB
floor.  `_tcc_open()` in `src/tcc-glue.c` now keeps the FIO `FILE*` and streams
the file in `_tcc_read()`/`_tcc_lseek()`; the handle itself is a small malloc.
`print_help_line()` already prints help text with `"%s"`; non-ASCII help bytes
are indexed as unsigned in the RBF font code.

Because the loader streams instead of copying, **every buffer that FIO reads
into still needs the sector slack** from the rule above, including buffers
inside TCC: `load_data()` (section table, symtab, strtab), the section merge in
`tcc_load_object_file()`, `tcc_load_offline_section()`, and the loader's own
`module_load_symbols()` (`.sym` read) and `module_estimate_relocate()` (ELF
header + section table).  They all allocate/declare `size + 512` (or use the
static buffers with `+FIO_DMA_SLACK`), and the `.sym` read is NUL-terminated
before parsing.  Without the slack, a read's DMA overrun lands in the next heap
block - which is one of the ways a module parse ends up reporting "Invalid
relocation entry".

The same slack is required in the image readers, and the ones that read a
*whole* chunk into an exact-size allocation are the ones that fail first:

| reader | buffer before the fix | symptom |
|---|---|---|
| `font_read()` (`src/rbf_font.c`) | `fio_malloc(4096)`, reads up to 4096 | `overflow ... low alias=both alloc-by rbf_font.c:182` on a font whose table needs a full 4 KB chunk |
| `exif_read_header()` (`src/exif-thumb.c`) | `fio_malloc(EXIF_SCAN_HEADER_SIZE)` (96 KB) | guard damage on every thumbnail/CR2 scan |
| `exif_read_segment()` (`src/exif-thumb.c`) | `max(length, 64 KB)` (exact once `length >= 64 KB`) | same, for larger previews |
| `bmp_load()` (`src/bmp.c`) | `max(size, 64 KB)` (exact for BMPs >= 64 KB) | corrupt guard or the next heap block |

All four now add 512 bytes.  A report with `alias=both` is a genuine overrun
(both cache views agree); `alias=cache` is the DMA alias artifact of 15A.4.
Note that `_load_fonts()` runs before `config_load()`, so the font report used
to be dropped from the trace - see 15.10.

After the slack fix a *reused* DMA block can still be reported once, with a
different flag and no damage:

```text
ID Error ptr=107b3b38 low alias=both alloc-by rbf_font.c:187
```

`font_read()` allocates and frees its bounce buffer three times per font file
(header, width table, char table), and the allocator returns the same address,
so DRAM can still hold the *previous* block's header - same `MEMCHECK_MAGIC`,
same length, old `id`.  The sweep then reads the old id from the wrong cache
view and reports `ID error`.  It is a memcheck artifact, not a new overwrite:
the magic and both guards are intact and there is no `overflow` flag.
`memcheck_live_hdr()` now picks the header view that names the live entry, and
the sweep treats the id as a hint (the entry index and pointer are
authoritative); the free path keeps the hard id checks.  See
`investigations/memcheck-leak-bug/README.md` 9.1.

A second artifact from the same reuse is a false double free:

```text
double free ptr=107b36c0 low alias=both alloc-by rbf_font.c:187
alloc=AllocateMemory(1) len=4608(4.5kB|TMP|DMA) id=found 4 head=+0 over=+0
hdr=80030001,1200,f12eeeed,4d4c4d43
```

The header words are the *previous* block's: same allocator, flags, length and
magic, and the id `JUST_FREED` (0xF12EEEED).  The guards are intact, the entry
is still live (`id=found N`), and the boot continues normally.  The previous
free had written `JUST_FREED` through the cacheable alias and left a dirty
line; the next allocation wrote its header through the uncached alias, and the
dirty line was later evicted over it.  Header writes are now made through the
cacheable alias and their lines are cleaned and invalidated at allocation
(header and both guards) and after `JUST_FREED` at free, so a reused DMA block
can neither show the previous id nor be reported as a double free.  See
`investigations/memcheck-leak-bug/README.md` 9.2.

### 15.3 LiveView JPEG registers

`mj_rec` reads:

- `0x8304` - `lvsize`
- `0x8308` - `lvbuf`

The JPEG frame is copied with `edmac_memcpy` and padded to an even/0x800
boundary before writing the `00dc` chunk.

### 15.4 EDMAC/cache

When using EDMAC or FIO/DMA, clean/invalidate the data cache as required by the
helper used. A raw cacheable pointer can produce a zero-byte file or corrupt
data.

### 15.5 ROM patch

`mj_rec` patches `0xFFAD586C` with a BL to its LV JPEG callback. Patching a ROM
address locks caches on this port.

**A BL can only reach +-32 MB, and the 32-bit PC wrap adds 0x00000000-0x01AD586B
to the reachable set.**  The TCC relocate block changes allocator with the
module set:

- `mj_rec` alone/small sets -> low heap `0x00xxxxxx` -> reachable (through the
  wrap), so a direct BL works;
- large module sets -> `shoot_malloc` `0x17xxxxxx` -> unreachable.  The 24-bit
  offset wraps and the CPU executes the middle of a firmware function, once per
  LiveView frame.

That was the 10-module crash: `new=ebff9afe` decodes to `0xFFABC46C`, while the
real `mj_rec_hook_frame()` was at `0x17ABC46C`.  The stray code ran inside a
firmware function; the malloc pool fell from ~1.23 MB to ~516 KB in five
seconds (`heap guard: stopping m=-8408`), and Canon raised Err99.

With the trampoline the same 10-module boot records through the hook: the trace
shows `hook dest=17xxxxxx tramp=00xxxxxx target=00xxxxxx`, and a 17-minute clip
at q=17 completed with no crash (17.1).

Rules:

- always check `mj_bl_reachable(0xFFAD586C, dest)` before patching; if it is
  false, **do not patch** and use polling;
- when the module function is out of range, `mj_rec` builds a two-instruction
  trampoline in the small heap (reachable `0x00xxxxxx`):
  `E51FF004` (`ldr pc,[pc,#-4]`) + the full 32-bit address of the callback, then
  `clean_d_cache()`; a plain `ldr pc` has no range limit.  This is a **RAM**
  trampoline, so writing it back to DRAM is safe; it is not the erased-ROM
  literal case in 17.9.  Keep the block allocated until the ROM is unpatched;
- free the trampoline only after the ROM is unpatched and no callback is
  running;
- do the patch only when recording starts;
- verify the old instruction and use `patch_instruction()`;
- unpatch with `unpatch_memory(0xFFAD586C)` on deinit/shutdown;
- never ship a module that leaves the patch installed after unloading.

### 15.6 Module unload

Deinit must signal worker tasks, wait for them to stop, free FIO buffers, and
restore any patched instruction. A module image cannot be unloaded while a
task is still executing its code.

### 15.7 Module configs

Every `CONFIG_INT` used by a module must be listed in
`MODULE_CONFIGS_START()`/`MODULE_CONFIGS_END()`, or it will not be saved/loaded.

### 15.8 No cross-module dependencies

Do not link `tl_video`, `bolt_det` or `mj_rec` against each other. Copy the
small helpers (AVI writer, scanner) into the module that needs them.

Sharing a **source** file is different from sharing a binary: the picojpeg
decoder lives in `modules/3rdparty/picojpeg2/` and every module compiles it
into its own `picojpeg.o` through `picojpeg.mk`.  The `.mo` files still have
no binary dependency on each other.  `picojpeg.mk` also defines
`PJPEG_SYMBOL_PREFIX=$(MODULE_NAME)`, so the three public entry points become
`<module>_pjpeg_*`; without that, the module loader reports "defined twice"
when several modules contain their own copy.

The JPEG decode scaffolding (memory source, layout validation, MCU loop and
RGB/luma copies) lives in `modules/3rdparty/jpeg-common/`.  It is a
header-only library of `static inline` helpers: each module compiles only the
helpers it calls, nothing is exported, and no `jpeg_common.o` exists.  Include
`jpeg_common.mk` after `Makefile.modules`, like `picojpeg.mk`.  The big
per-MCU streaming loops in `stacker`, `sharpstk`, `ps_post`, `bolt_det`,
`cinemagraph` and `lvfocus` still drive picojpeg directly, but they share the
memory-source callback from that header.

The EXIF/CR2 embedded-JPEG scanner is **core**, not a per-module source:
`src/exif-thumb.c` is in `ML_SRC_OBJS`, and modules only include
`src/exif-thumb.h`.  It returns all candidates with absolute offsets, tag,
IFD index, tag count and dimensions; each module keeps its own selection
policy and size limit.  This preserves `stacker`/`sharpstk` (first
thumbnail), `pano` (smallest thumbnail under 128 KB plus main-image
dimensions), `bolt_det` (IFD1 thumbnail, largest IFD0 preview) and
`pic_view` (EXIF thumbnail or CR2 preview).

Do **not** compile `exif-thumb.c` into each module.  Measured on the 450D:
five per-module copies added about 3.3 KB each (~16.5 KB total) to the TCC
module set.  That pushed the relocate block over its small-heap threshold
and produced memcheck underflow/overflow reports and boot freezes with
`pic_view`, `sharpstk` and `pano`; removing any one of those modules masked
the problem by shrinking the block again.  The core copy keeps the module
set at its pre-change size.  Rebuild `autoexec.bin` and `450D_110.sym` when
this file changes.

### 15.8a The relocate block competes with boot-time temp buffers

Measured boot traces with the same modules except `tl_video`:

| modules | relocate block | ends at | result |
|---|---|---|---|
| 11 (no `tl_video`) | `buf=0x07b1d0fc size=1365296` | `0x07c6a5bc` | loads, 11 configs, modules loaded |
| 12 (with `tl_video`) | `buf=0x07c35114 size=1417040` | `0x07d8f064` | wedges at the **second** `config ML/SETTINGS/*.cfg` |

`tl_video` adds 51,744 bytes; the block no longer fits the chunk the 11-module
block used and is placed 1.15 MB higher, consuming the contiguous shoot space
that the loader's 64 KB config reads needed.  The first read succeeded, the
second did not, and the allocator's failure path wedged with `mem_sem` held:
Canon kept working, the ML menu opened once and then blocked on the first
allocation, no SD activity.

Rules that follow:

- tiny file reads must not use `shoot_malloc`; see 15.2b (4 KB tier ->
  `AllocateMemory`).  This is what makes the loader independent of the
  relocate block size.
- `module_config_load()` must not allocate the 10 KB payload just to hash it.
  It hashes from a small stack line buffer, so a boot where the relocate block
  leaves both allocator pools at their reserve does not report
  `No allocator for 10kB|TMP|DMA` for every module.
- never wait forever on a Canon resource callback.  `_shoot_free()` used
  `take_semaphore(free_sem, 0)` (WAIT_FOREVER) with `mem_sem` held; it is now
  bounded to 1000 ticks and logs `alloc: shoot free timeout ...` through
  `boot_log_alloc_error()`.  Same for the suite free and the shoot alloc
  (`shoot_malloc_suite_int()` no longer dereferences a NULL suite).
- do not fall back from `shoot_malloc` to `srm_malloc` for
  `MEM_TEMPORARY|MEM_DMA`: SRM needs a shooting job, takes the shutter UI lock
  and probes with real allocations.  A temporary request now just fails.
- `_srm_get_free_space()`/`_srm_get_max_region()` no longer probe by
  allocating; they return the 32 MB assumption until a suite exists.

`mem_sem` stall watchdog: every holder records its task name, the operation
(`malloc`/`AllocateMemory`/`shoot_malloc_suite`/`free`/`memcheck_scan`) and the
size+call site before taking the semaphore.  A 1 Hz `mem_watch` task (0x1e)
writes this to the boot trace when the hold exceeds `mem.watch` ms (default
3000, `0` disables):

```text
mem: sem held 5120 ms by module_task: AllocateMemory/dma 4096 config.c:596
```

The holder cannot report its own stall, so this line is the only way to tell a
`mem_sem` deadlock from a card stall: the boot trace stops at the same place in
both cases, but only the deadlock produces this line within a few seconds.  Do
not raise the threshold above a few seconds; a legitimate hold is milliseconds.

Consequence: with 12 modules the relocate block still leaves no room for 64 KB
shoot requests at runtime (`pic_view` thumbnails, `stacker`/`sharpstk` file
reads).  Those now fail with an `alloc:` line and a status message instead of
freezing; to actually have room, drop a large module (`doom.mo` alone is
about 496 KiB, 507,668 B).

#### Budget and enable-time check

The loader now estimates each module's relocate cost from the `.mo` ELF
section headers at boot (`module_estimate_relocate()`: sum of SHF_ALLOC + REL +
SYMTAB/STRTAB, with alignment) and shows it as **Debug -> Modules -> Modules
memory**.  The estimate is -14%..+3% against the measured block, so the check
adds a 15% margin.

- `platform/<model>/consts.h` defines `MODULE_RELOCATE_MAX_KB` (450D: 1350).
  `src/module.c` falls back to 0 (= no check) when a port does not define it,
  and exposes `module.max_kb` in `magic.cfg` as the runtime override.
- Enabling a module in the menu predicts
  `measured_size + estimate(module) * 1.15`; above the budget the `.en` file is
  not written and the entry reports `Would need ~N KB, budget N KB`.
- At boot, `relocate end size=... est=...` is logged and two probes run right
  after relocation: a 64 KB FIO temp probe and a `BMP_VRAM_SIZE` (84 KB on the
  450D) `malloc` probe.  If the FIO probe fails, `relocate leaves no 64 KB
  temp for 4-64 KB reads` is logged; if the screen-sized probe fails,
  `relocate leaves no 84 KB menu buffer` is logged.  These are **predictions**:
  they are logged only (the allocator also records the failure in
  `Debug -> Free Memory`); they must not raise the persistent status warning.
  The size cannot predict the chunk cliff, the probes can.  The real lazy
  menu-backup allocation failure is logged from `src/menu.c`.
- `Debug -> Free Memory -> shoot_malloc` / `shoot_malloc fragmented` runs the
  same max-suite probe through `guess_free_mem_task()`.  It brute-forces 4 MB
  allocations and ends with a `max + 8 MB - 1 MB` request (47 MB in one
  8-module trace), so it must not run when the mallocs are already at their
  reserve.  The task is skipped when
  `MALLOC_FREE_MEMORY < 64 KB` (the menu says so); incoming NULL/timeout
  completions are now handled without calling `FreeMemoryResource(NULL)`.
  The probe also marks `mem_sem` with `mem_owner_begin("guess_free_mem")`, so
  a long hold appears in `BOOT.LOG` instead of looking like a silent freeze.
- Placement is reserve-aware: after `malloc()` for the block, if
  `MALLOC_FREE_MEMORY` is below `MODULE_RELOCATE_MIN_MALLOC_KB` (450D: 384),
  the block is freed and reallocated through `tmp_malloc()` (`MEM_TEMPORARY`
  prefers `shoot_malloc`).  Measured on the 450D: a 497,472 B block landed in
  the small heap and left `mfree=129484`; Canon then consumed that and both a
  10 KB `module_config_save()` payload and a 295 KB JPEG read had no allocator
  (`No allocator for ... at config.c:686` / `fio-ml.c:805`).  With the block in
  the shoot pool the small heap keeps about 620 KB and the same boot decodes
  normally.  This changes placement only; `MODULE_RELOCATE_MAX_KB` and the
  512 KB reserves are untouched.  If shoot is unavailable the code falls back
  to the small heap.
- Consequence: a block kept in the low heap is within the ROM patch BL reach
  (15.5) and can use a direct branch; a block moved to shoot needs the
  trampoline (15.5) or the erased-ROM cave.  Small sets that still fit the
  margin keep the low-heap path.
- The save side hashes before allocating: `config_save_file()` and
  `module_config_save()` use `config_hash_file_payload()` /
  `module_config_hash()` (small stack line buffer) and only allocate the 10 KB
  `TMP|DMA` payload when the file actually changes.  Unchanged menu-close saves
  are allocation-free.  `boot_log_mem_error()` keeps four pending lines, so
  several failing save sites are not collapsed into the last one.

#### Screen-sized temp buffers

The menu's LV backup, the screenshot copy and the full-console cache each need
one `BMP_VRAM_SIZE` block (86,400 B on the 450D).  A module set can leave more
than 1 MB free and still have no 84 KB contiguous block; a 64 KB probe is not
enough.

- The console cache is freed as soon as the full console deactivates (Canon
  menu, LV, playback or display off), not only when the console is hidden.
- The menu's 84 KB LV backup is allocated only in LV; in photo mode there is
  no second screen-sized copy.  If it cannot be allocated, it is disabled for
  that menu session instead of being retried on every redraw.
- The DebugMsg intercept buffer is 64 KB on the 450D (the generic 2 MB block
  does not fit with a full module set).

Do not hard-code a module *count*: `doom.mo` alone is ~496 KiB, while a dozen
small modules fit in 300 KB.  The budget is about bytes and chunk placement.

Measuring `MODULE_RELOCATE_MAX_KB` for a new camera (five boots):

1. enable modules in increasing sets;
2. record `relocate end size=` from `BOOT.LOG` and whether the config loads
   finish and the 64 KB probe succeeds;
3. take the last size that fully works, round down to a KB value, and add the
   usual ~100 KB headroom.

For the 450D that is 1,365,296 B (1333 KB) working and 1,417,040 B (1384 KB)
not, hence 1350.

### 15.9 Hardware JPEG decode: release the request, then decide

The 450D ROM ImagePlayer/IMPD engine can decode JPEGs from ML.  The working
path is:

- wrap the JPEG with `Dp_CreatePackMemory` (`0xFFAA2E48`);
- put the **PackMemory suite handle**, not the raw pointer, at block `+0x00`;
- post the type-1 request to queue `0x30094`;
- the output is packed 4:2:2 (`U,Y0,V,Y1,Y2,Y3`, stride `width*3/2`).

Real 640x480 4:2:0 -> 320x240 took **98 ms** post-to-callback, versus picojpeg
**655 ms** luma / **977 ms** RGB.

**Request lifetime is the critical part.** A successful type-1 job does not
free the 0x80-byte request.  Canon's cleanup posts a **type-10 notification**;
the type-10 handler at `0xFFC49B04` clears `[request]` and calls
`FreeMemory(request)`.  Type 10 does **not** call the request callback, so a
direct decoder must not wait for a callback: completion is the queue draining
(`q == 0`).

After a successful type-1 decode, re-post the **original request** as type 10:

```c
r[1] = 10;
PostMessageQueue(queue, request);
/* wait for q == 0 */
Dp_DeletePackMemory();
free(output);
free(jpeg);
```

`romjpeg.release_mode=4` (default) does this.  Without it each job leaks the
request (~140 bytes) and after 3-5 jobs Canon's next capture/menu operation
hangs.  Mode 1 (calling `0xFFC55A28` alone) is diagnostic only and crashed
before the decode in testing; the eight ImagePlayDriver handles at
`0xDB54`-`0xDB70` are already `7` in shooting mode, so there is nothing to
release there.

Hardware-only stability: **eight consecutive 320x240 one-shot decodes**
completed without a crash with mode 4; the earlier five-run test also opened
Trash and took a photo.  Picojpeg-only is also stable.  **Do not interleave
picojpeg comparisons between hardware decodes**: that combination crashed
after about four hardware calls even with mode 4, while either decoder alone
survived.  The picojpeg action allocates
and frees low-memory buffers between hardware calls; treat the two decoders as
separate sessions.  The benchmark's hardware+pico loop is diagnostic only.

Measured on 320x240:

```text
hardware engine: 4-12 ms
picojpeg luma:   122-152 ms
picojpeg RGB:    195-210 ms
```

The one-shot action is about 8 s because of the 2 s menu settle, the 2 s
`rj_enter()` GUI wait, card logging/Y extraction and the final 1 s settle.
Its `decode` figure (2.7-3.5 s) is still mostly logging/setup/teardown; the
engine itself is the 4-12 ms number.

The supported contract is **one decode per user action** (one photo), not a
tight batch.  The benchmark defaults `romjpeg.bench_gap_ms` to 1000 and has a
1000 ms final settle; `gap=0` is only a diagnostic tight loop.  The benchmark
now uses the same output placement as the one-shot decode
(`align32(out_raw)`, tail canary only); the earlier 32-byte shift was
benchmark-only.

**Build switch / shared API.**  The production decoder is
`platform/450D.110/jpeg-rom-decode.c` (`src/jpeg-rom-decode.h`).  It is
compiled only when the 450D core and modules are built with
`ML_JPEG_DECODER=rom`:

```sh
make clean
make 450D ML_JPEG_DECODER=rom
make -C modules clean
make -C modules ML_JPEG_DECODER=rom
```

`ML_JPEG_DECODER=picojpeg` (default) leaves the object out and keeps the
current picojpeg-only build.  Native and picojpeg core/module sets must match;
do not install a native module on a picojpeg core.  The API allows one decoder
backend per boot and returns `ESWITCH` after the other backend has been used.
The `Decode ROMTEST.JPG burst` probe action tests N back-to-back native jobs
with no menu/Trash between them, which is the Stacker/Cinemagraph loop case.
`ps_post` uses the same API behind `ps_post.hw_jpeg`: S full, M/L scale 2
(`ps_post.hw_max_kb=12288`); it converts one packed row at a time to RGB for
the style transform, then re-encodes with the ROM encoder.

**640x480 source, scale 2 (320x240 output), card-door power cycle:** three
one-shot decodes with mode 4 succeeded across:

```text
decode -> shot -> playback -> delete photo -> decode
       -> open card door -> camera powers off
       -> close card door -> camera powers on, ML modules load -> decode
```

The SD LED turned off after the power-off and `romjpeg.cfg` persisted.  The
next decode after reboot worked.  Timing: first `setup=4.7 s` cold, later
1.1-1.4 s; `engine=6-88 ms`; action 8.4-12.3 s.  A later card-door test after
the **real 4.4 MB file at scale 2** also recovered cleanly.
Repeat this before relying on it.

The stable measurement path is the one-shot action.  **Decode ROMTEST.JPG
queue** logs:

```text
oneshot timing: action=... menu=... file=... enter=... setup=...
                engine=... teardn=... settle=... decode=... ms
```

`action` is task entry to task return, including the 2 s menu settle, the
`rj_enter()` GUI wait and the final 1 s settle; `decode` is
`setup + engine + teardn` and is the comparable codec number.  **Compare
picojpeg ROMTEST.JPG** logs `pico timing: action/menu/file/luma/rgb`.  Do not
use the benchmark hardware loop for stability; it duplicated the decode and
has crashed even with the same release path.

The one-shot file actions now accept JPEGs up to **8 MB** and dimensions up to
**8192**.  Two configs control the output:

```text
romjpeg.decode_scale     0 = auto (default), 1/2/4/8 = forced
romjpeg.decode_max_kb    output allocation cap, default 4096 (clamped 256..16384)
romjpeg.jpeg_lowmem      0 = pass the file buffer directly (default)
                         1 = old Canon AllocateMemory copy
romjpeg.memlog           1 = log mfree/afree/amax and ImagePlayer state
romjpeg.settle_ms        delay before the task exits, default 1000 (0..5000)
```

Auto picks the largest scale (1, 2, 4, 8) whose packed 4:2:2 frame + Y plane
+ 4 KB fits the cap; it only picks scales with even output width and height.
Forced scale aborts before the engine if it does not fit or has an odd output
axis.  Approximate allocations: 640x480 scale 1 = 772 KB, 1280x960 scale 1 =
3.1 MB, 1920x1080 scale 1 = 5.2 MB, 12 MP scale 4 = 1.9 MB, 12 MP scale 2 =
7.6 MB, 12 MP scale 1 = ~29 MB.  Full-scale 640x480/1280x960 fit the default
4 MB; 1920x1080 needs ~6 MB; full-scale 12 MP is infeasible.  The file buffer
is kept alive through the decode and passed to `PackMemory` directly; the old
copy into Canon `AllocateMemory` is gone by default.  That pool has only
~0.6-0.7 MB free after module relocation, which is why the 4.4 MB real file
and the 252 KB 12 MP file failed with `jpg=00000000`.  The log line reports
`size=... dims=... scale=... out=... max_kb=...`.

**FIO reads need sector slack**, including here (15.2b).  The one-shot, Load,
pico and benchmark readers allocate `size + 1 KB + 32`, align the JPEG to
32 bytes, fill the slack with `0xA5` and log `slack=N/1024`.  In the 2026-11
direct-source runs the count was **0** for 9 KB, 30 KB, 49 KB, 252 KB and
4.4 MB files, so the overrun did not reproduce in this path; the slack is
retained as defensive code.  The earlier exact-size buffers are therefore not
proven to be the Trash-freeze cause.

**Do not take/give the ROM semaphores** at `0x4EAC` or `0x30098` from a module
task.  They are ROM/VxWorks objects, not module-created semaphores.
`take_semaphore()` on `0x4EAC` hung the module task after `state after job`;
`rj_busy` stayed set and every later action logged `busy; wait for the previous
probe to finish`.  Read the pointer values in the `state` lines only.

**2026-11 full-scale validation - resolved.**  The one-shot file path now
passes across the tested range.  Every run returned `result=0`, completed
release mode 4, produced a full Y plane, and returned `mfree`/`afree` and the
ImagePlayer state exactly to the `mem job start`/`state job start` baseline.
Trash was pressed after every run.  A card-door power cycle after the real
4.4 MB scale-2 decode also recovered cleanly.

| Source | Scale | Output | Runs | Engine |
|---|---:|---:|---:|---:|
| 640x480 | 1 | 772 KB | 3 | 6-89 ms |
| 1280x960 | 1 | 3.1 MB | 5 | 15-103 ms |
| 1920x1080 | 1 | 5.2 MB | 2 | 48-91 ms |
| real 4.4 MB, 4272x2848 | 4 | 1.9 MB | 3 | 191-194 ms |
| real 4.4 MB, 4272x2848 | 2 | 7.6 MB | 2 | 182-196 ms |
| 12 MP synthetic | 4 | 1.9 MB | 8 | 120-126 ms |
| 12 MP synthetic | 2 | 7.6 MB | 2 | 120-123 ms |
| 12 MP, forced full | 1 | ~29 MB | - | clean abort |

The earlier menu/Trash freeze was caused by the copy into Canon
`AllocateMemory`: the repeated large input allocations fragmented/exhausted
the ~0.6-0.7 MB low-memory pool.  The default is now `jpeg_lowmem=0`, which
passes the file buffer directly to `PackMemory`; no Canon copy is made.
`jpeg_lowmem=1` keeps the old path for diagnostics only.

Remaining notes:

- keeping the `fio_malloc` buffer alive through the decode is required.  Read
  it into Canon low memory, or copy to Canon and free the fio buffer before
  decode, and Canon raises `Err99`;
- exact-size FIO read buffers are unsafe in general (15.2b).  The readers use
  1 KB of slack and log `slack=N/1024`; the observed count was 0 for 9 KB to
  4.4 MB in the direct-source tests, so keep the slack but do not treat it as
  the Trash fix;
- do not take/give the ROM semaphores at `0x4EAC` or `0x30098` from a module
  task; doing so hung the task and left `rj_busy` set;
- the direct type-1 worker (`0xFFC47214`) hangs; only the queue path works;
- do not interleave picojpeg comparisons between hardware decodes; use
  separate sessions.  Picojpeg2 remains the production decoder.  The native
  path is integrated into all Stacker blend modes, ps_post, cinemagraph,
  bolt_det, sharpstk and imgview; pano has an experimental JPEG-only ghost
  path that runs with LiveView active and needs separate validation.
  bolt_det uses the ROM decoder only for its JPEG 1/8 screenshot path, not
  for EXIF thumbnails.  sharpstk uses it for both EXIF thumbnails and crop
  decodes, with S at full size and M/L at 1/2 by default.
- **do not decode in playback by default.**  `pic_view` is a playback
  viewer, so it cannot use the ROM decoder.  `imgview` is the native
  fullscreen viewer: it decodes in photo mode, renders a 720x240 packed-YUV
  frame, then enters playback and writes the descriptor table.  The menu
  entry uses Canon's current folder (`get_dcim_dir()`), and LEFT/RIGHT rescans
  that folder for the adjacent file.  Only the requested file is decoded into
  one canvas; there is no pre-decoded batch or frame-count setting.  The
  `imgview.decode_in_play` path (enabled by default) passes
  `JPEG_ROM_DECODE_ALLOW_PLAY`, keeps the previous descriptors on screen, and
  decodes into canvas memory.  The engine can still return `EBUSY` when Canon
  playback holds the ImagePlayer; imgview then falls back to the photo-mode
  path.  All other modules must never call `jpeg_rom_decode_*` while
  `PLAY_MODE` is true.
- `imgview` can fall back to picojpeg after a **clean pre-job ROM failure**.
  `jpeg_rom_decode_can_retry()` reports whether the engine is safe to retry;
  `jpeg_rom_backend_fallback_pico()` then makes one-way PICO the boot
  backend, so every later ROM acquire returns `ESWITCH` until reboot.  A
  timeout or failed release sets `rj_dec_stuck` and must not fall back.
- full-scale 12 MP remains infeasible and aborts cleanly at ~30,420,736 bytes.

Full details: `modules/romjpeg/PLAYBACK_PIPELINE.md`.

### 15.10 Crash-surviving boot/module trace

Intermittent module-load freezes need a trace that survives a battery pull.
Enable it with **Debug -> Boot log** (`OFF`/`ON`, default **Off**) or
`debug.bootlog=1` in `ML/magic.cfg`.  The setting is read at boot, so it takes
effect at the next boot; enabling it mid-session starts the trace immediately
and writes a `===== trace on <ms> =====` header instead of a boot header.
It appends to `B:/ML/LOGS/BOOT.LOG` (falling back to `ML/BOOT.LOG`, then
`B:/BOOT.LOG`), one line per event, opened/closed per line so the last
completed line is on the card after a freeze.  Turning it Off stops writes and
leaves the existing file in place.

The trace covers the module directory scan/order and `.mo` sizes,
`tcc_add_file`, `tcc_relocate`, symbol/config registration, each module
`init`, `module_update_core_symbols`, memory errors and allocation failures.
Memory errors are buffered in `boot_log_mem_error()` from memcheck/allocator
context and flushed later, because doing FIO with `mem_sem` held can deadlock.
Buffering happens even while the trace is still disabled: `_load_fonts()` and
the first allocations run before `config_load()` reads `debug.bootlog`, so
without that the first - and often only - report of a boot was dropped (the
red strip and `Debug -> Free Memory` showed it, `BOOT.LOG` did not).  The
buffered line is written right after the `===== boot` header, and the 1 Hz
`mem_watch` task also calls `boot_log_flush()`, so a report found after the
last trace line (menu, free during shutdown) still reaches the card.
Rotate at 128 KB to `BOOT.OLD`.

`ML/MODULES/LOADING.LCK` remains the safety interlock: it is created before
module loading and deleted only on a clean shutdown.  It stores the last
module-loading stage (`add <name>`, `relocate`, `configdone <name>`, `init
<name>`, `initdone <name>`, `loaded`); the next dirty boot reads it and
includes it in the "Skipping module loading" notice.  Do not ignore or delete
it automatically.  `Debug -> Modules debug -> Clear load lock` removes it
without a PC.

The lock file is written **before** the matching boot-log line, and
`initdone <name>` / `configdone <name>` are written right after the init or
config load returns.  After a freeze, compare `LOADING.LCK` with the
`BOOT.LOG` tail:

- both say `init <name>` (or `config <file>.cfg`): the hang is inside that
  module's init (or config load);
- `LOADING.LCK` says `initdone <name>` / `configdone <name>` while `BOOT.LOG`
  ends at `lock: init <name>` / `lock: config <name>.cfg`: the call returned
  and the *trace write* stalled.  That is card I/O, not the module.

Load-stage vocabulary added for I/O failures:

| line | meaning |
|---|---|
| `add start <mo> mfree=N afree=N` | free Canon malloc / AllocateMemory space before the read |
| `add end <mo> ret=N ioerr=N iopos=N mfree=N` | `ioerr` is the running count of failed FIO reads/seeks/short reads while streaming `.mo` files in this load pass; `iopos` is the file offset of the last one |
| `tcc: <message>` | TCC's own error text (`tcc_set_error_func`); the same text is in the module's status line |
| `tcc: short read got=N want=N pos=N` | `_tcc_read()` returned less than TCC asked for; TCC's ELF loader does not check this |
| `tcc: exit N` | a non-recoverable TCC error reached `exit()`, i.e. the `_tcc_exit()` wait loop |
| `load restart without <mo>` | `tcc_add_file()` failed; the polluted linker state was discarded and the whole pass repeated without that module |
| `load aborted: no linker state` | the state could not be rebuilt; no module is initialised this boot |
| `===== N trace write(s) lost =====` | one or more earlier trace lines never reached the card (open or short write) |

A failed `tcc_add_file()` is **not** recoverable in place.  The ELF loader
merges sections before it validates relocations, so a rejected file stays in
the state, and the relocation entries it did not reach keep their
file-relative `r_offset`/`r_info`.  Relocating that state applies them at the
wrong offsets inside the **other** modules' `.text`/`.rodata`/`.data`/
`.config_vars`/`.module_strings` - which is how a failed `LVSTACK.MO` used to
turn into a hang in `intprog` (config load or init), with an identical
relocate size to a clean boot as the fingerprint.  The loader now discards the
state and repeats the pass without the failed module, so a bad module costs
one module, never the boot.

`tcc_set_error_func` is localized out of `libtccx.o` by the `localsyms`
whitelist in `tcc/Makefile`; that whitelist must keep it or the link fails.

The boot trace uses `%d` (with an explicit cast) everywhere: Canon's
`vsnprintf` has no `%u` (4.8), which is why every timestamp and count used to
print as `u`.

---

## 15A. Memory corruption reports (memcheck)

### 15A.1 What a report contains

`src/mem.c` prints one line per first corruption, to the red status strip
(short form) and to `BOOT.LOG` via `boot_log_mem_error()`:

```text
mem: underflow,overflow ptr=8481c4 low alias=cache alloc-by config.c:609
module_task, found by config.c:616 module_task, alloc=AllocateMemory(1)
len=10240(10kB|TMP|DMA) id=tracked 36 head=+16 over=+15 mfree=120000
hdr=8482d4,848344,24,0
```

- `ptr`: block base (the memcheck header, not the user pointer), and an
  empirical region label.  `mlram` comes from the linker symbols
  (`_text_start`..`_bss_end`), so it is correct on any port; the extra bands
  are applied only on `CONFIG_450D`: `low` (< 0x980000, Canon's small heaps),
  `shoot` (0x07xxxxxx/0x17xxxxxx), `srm` (0x05xxxxxx/0x15xxxxxx); anything
  else is `ram`.  This is a VxWorks camera: the same RAM is mapped cacheable
  and again at `|0x10000000`, so the label is computed through `CACHEABLE()`.
- `alias`: which cache view carried a valid header.  `same` - the pointer has
  no alias bit.  `both` - both views agree.  `cache` - **the uncached view is
  stale, the cached view has the header** (a cache-coherency artifact, see
  15A.4, not corruption).  `cache-old` - the reverse.  `bad` - neither view
  has a header, i.e. a real overwrite.
- `alloc-by file:line task`: `memcheck_entries[]` origin (the allocation
  site), when the block was still tracked.  If the id field itself is garbage,
  the entry that points at the block is searched for, and the id is reported
  as `found N`.
- `found by`: the free caller, or `?:0 mem_scan` when the periodic sweep found
  it.  Core `free()` call sites pass `__FILE__`/`__LINE__`; module builds
  (`-DMODULE`) intentionally keep the short `__mem_free()` form, because the
  extra per-call-site data grows each `.mo` by ~1.7 KB and the relocate block
  cannot afford it (15.8).  Module blocks therefore show `?:0`, but their
  allocation site is still recorded.
- `head=+N`: the 16-byte header zone is damaged (`+16` means the magic, i.e.
  `allocator`/`flags`/`length` cannot be trusted).
- `over=+N`: N bytes past the end of the data hit the trailing guard.
- `id`: `tracked N`, `found N`, `untracked` (table was full at allocation),
  `stale N` (the header names another slot; the sweep then reports the block it
  really is, see 15A.3), `range N` (out of range), `freed` (double free).
  A header that names another slot is not corruption on the *sweep*: the entry
  index and the pointer are authoritative and a reused `MEM_DMA` block can
  still show the previous block's header.  The free path keeps the hard checks.
- `hdr=`: the four raw header words over the *current* contents, always read
  through the caller's alias.  With a bad magic this is the overwritten data,
  usually a pointer.  If the other alias carries a different header,
  `hdrc=w0,w1,w2,w3` follows, so a stale-DRAM view can be told from a real
  overwrite.
- `mfree`: `MALLOC_FREE_MEMORY` at report time; the TCC relocate block
  placement depends on it (15.5).

`Debug -> Free Memory` also reports how many blocks were refused a free and
how many bytes that leaks; a refused free is never returned to Canon.

### 15A.2 Header magic and safety rules

Bytes 12..15 of the head zone hold `MEMCHECK_MAGIC` (`0x4D4C4D43`, "MLMC").
`__mem_free()` checks it before reading `allocator`/`flags`; with a bad magic
the block is **not** freed (a deliberate leak until reboot) because calling a
free function through a garbage allocator index can corrupt the wrong pool.
`memcheck_get_failed()` also skips `PTR_INVALID` tombstones; dereferencing them
turned one failure into permanent `unk(...) at unk:0` reports.

The table is 512 entries.  When it is full, an entry invalidated by an earlier
failure is reclaimed instead of marking the new block `UNTRACKED`, so the
origin is no longer lost.  `Debug -> Free Memory` shows the untracked and
reclaimed counters when there is no error.

### 15A.3 Periodic sweep

Gated by `FEATURE_MEMCHECK_SWEEP` (`platform/450D.110/features.h`), because it
costs a task and a 1 Hz `mem_sem` hold that other platforms should not pay.  It
also raises `MEMCHECK_ENTRIES` to 512 on this port.

Holding `mem_sem`, a low-priority `mem_scan` task (0x1e, 0x2000 stack) checks
every tracked block once per interval.  It starts 3 s after boot and stops
after the first corruption, so the timestamp of that first event is in
`BOOT.LOG`.  This is what tells a boot-time corruption (seconds) from a later
one (minutes, i.e. a feature/menu/shot path).

Hidden flag: `mem.sweep=<ms>` in `ML/magic.cfg`, default `1000`; `0` disables
the sweep.  The sweep never frees or writes to a block, only reads the guard
bytes.

The sweep knows which entry it is checking, so the block identity comes from
the entry index and the pointer, not from the header's `id` field.  The header
is read through the view that names this block (`memcheck_live_hdr()`): for a
just-reused `MEM_DMA` block the other view can still hold the previous block's
header (same magic, same length, old id), which used to be reported as
`ID error`.  Only the free path keeps the hard id checks, because there is no
entry to compare against.

### 15A.4 The DMA cache-alias trap (open issue)

`CONFIG_VXWORKS` is defined for this camera, so `UNCACHEABLE(x)` is
`x | 0x10000000`.  `fio_malloc()` is `MEM_TEMPORARY | MEM_DMA`: memcheck asks
`malloc_dma()` (AllocateMemory -> `_alloc_dma_memory`), which returns a
**cacheable** pointer, writes the guards/header through it, and then hands the
caller `UNCACHEABLE(ptr + 16)`.  The header write therefore sits in a dirty
write-back D-cache line while the caller's writes go straight to DRAM.

`free()` derives the base from the *caller's* uncacheable pointer and, before
15A.1, read the stale DRAM: a leftover VxWorks free-list entry
(`{next, prev, size, 0}`) looked like a destroyed header, and the trailing
guard read as damage too.  Reports produced this way carry `alias=cache` and
`alloc-by`/`len` from the cached view, which is the real header.  Because a
refused free is not returned to Canon, every such report also leaked one block
(10 KB per module config load).

`alias=cache` is therefore a memcheck bug, not memory corruption.  The
diagnostic reports it instead of hiding it.

Applied for the header fields (2026-11-21): `memcheck_live_hdr()` reads the
header through the view that names the live entry, and `free()` uses it for
`allocator`/`flags` as well, so a reused DMA block is neither misidentified
nor freed through the previous block's pool.  The sweep treats the id as a
hint; the `ID Error ... alloc-by rbf_font.c:187` case in 15.2b is the same
class and is no longer reported.

Applied for coherency the same day: the header and both guard zones are
written through the cacheable alias, and their 32-byte lines are cleaned and
invalidated at allocation; `memcheck_remove()` does the same after writing
`JUST_FREED`.  No dirty header line survives a free, so it cannot be evicted
over the next allocation (`double free ... hdr=...,f12eeeed,...` in 15.2b).
Keeping all metadata on the caller's alias (the full fix in the investigation
README, section 9) is still staged.

Full write-up, evidence and the diffs of the diagnostic changes:
`platform/450D.110/docs/investigations/memcheck-leak-bug/README.md`.

---

## 16. Intervalometer implementation notes

### 16.1 Trigger modes

`interval_trigger` is one of:

- leave menu (`INTERVAL_TRIGGER_LEAVE_MENU`),
- half-shutter,
- take-picture.

The first auto-starts when the menu closes; the others require a trigger.

### 16.2 Boot auto-start

`shoot_task` starts the intervalometer at boot if `interval.enabled` is set and
the trigger is "leave menu". This is why a finished sequence must persist
`interval.enabled = 0`; otherwise the next boot starts shooting.

### 16.3 `CBR_INTERVALOMETER` is not per picture

It fires once per intervalometer iteration. It misses
`pics_to_take_at_once > 1` and "crazy" mode (`dt == 0`). Modules that need every
file should watch the file number or scan the card after stop.  Adaptive
interval (16.7) and `nightcap` (17.6) run from this callback, so they also see
one call per iteration.

### 16.4 `get_interval_count()` resets at stop

Do not use it from a module after the falling edge. Record the baseline file
number when the intervalometer starts and use file numbers instead.

### 16.5 Stop paths

`intervalometer_stop()` is called for:

- natural finish (`interval.stop.after`),
- a cancelled shot,
- MENU/PLAY stop.

It now also sets `interval.enabled = 0` and calls `config_save()`.

### 16.6 MLU and half-shutter

In photo mode, C.Fn-9 blocks ML releases (see section 5.2). In LiveView, the
mirror is already up, so captures are allowed. Do not add a background
half-shutter/SW1 sequence to "work around" MLU.

### 16.7 Adaptive interval

Configs:

- `interval.adaptive` (default OFF)
- `interval.margin` (default 2 s)

Menu: **Shoot -> Intervalometer -> Adaptive interval / Adaptive margin**.

When **Adaptive interval** is OFF, **Adaptive margin** is grayed out and warns
that the interval must be enabled first.  The config value is left unchanged.

After each interval iteration (after the burst or HDR bracket), when adaptive
is on and `dt > 0`:

```c
intervalometer_next_shot_time = MAX(intervalometer_next_shot_time,
                                    seconds_clock + interval_margin);
```

Like `CBR_INTERVALOMETER` (16.3), this runs once per iteration; it does not
see every frame when `pics_to_take_at_once > 1` or in crazy mode.  Use file
numbers or a card scan if per-frame scheduling is needed.

This only changes the schedule.  It does not cap Canon's exposure; in
Av + Auto ISO a 15 s exposure still produces a 15 s exposure, and the next
shot waits 15 s + margin.  The actual exposure cap is a separate feature.

---

## 17. Module-specific notes and coexistence

### 17.1 `mj_rec`

- Menu: **Movie -> Start recording**.
- FPS choices: 24/25/30/15/20 (config `mj.rec.fps`, default **24**); the hook
  is gated to the selected rate so the AVI duration matches real time.
- Buffer choices: 512 KB/1 MB/1.5 MB/2 MB each (config `mj.rec.buf`, default
  1 MB); applied on the next Start, with a 512 KB fallback if allocation fails.
- Log choices: Off/On (config `mj.rec.log`, default **Off**).  On writes
  `B:/ML/LOGS/MJREC.LOG`; keep it off for normal use (1.6).  `ML_TRACE` is separate and
  still controlled by **Debug -> DebugMsg Log**.
- Records the LV JPEG stream, not full-resolution frames.
- Canon's default LV JPEG quality is a table lookup at `0xFFBFA110`
  (`ldrb r4,[ip,r2]`) using the pointer at `MEM(0x2E030)`.  Canon's table is
  at `0xFFF78534` and holds `17 26 38 50 61 72 79 87 91 95`; the LV path
  hardcodes index 8 (`q8=91`).  The module never reads or writes that pointer.
- **Do not write that table.**  The pointer is published late by Canon's
  property handler: property `0xC0F03070` -> message `0x80030003` ->
  `0xFFBFA994` -> `MEM(0x2E030)`, and `LVJpegEncodePath` (at
  `0xFFBFA0DC`) reads it from there on every call.  It can be rebound, and it
  can be left dangling after Canon frees the old table, so a write through it
  can corrupt a freed block; the table is also shared with the DCF/still
  encoders.  A build that did this (`mj.rec.lvq` writing `table[8]`) was
  removed.
- **The safe way is the instruction patch**: replace `0xFFBFA110`
  (`ldrb r4,[ip,r2]`) with `mov r4,#q`.  It is pointer-independent, affects
  only this LV path, and is restored on Stop.  Menu **JPEG quality** uses
  Canon's own table values (87 79 72 61 50 38 26 17).  Forcing the
  out-of-table value 60 previously stalled the LV encoder (no frames, stale
  165,980-byte buffer, AVI not finalised, later Err99); the 2 s no-frames
  fallback now also restores the qscale before switching to polling.
  The rest of the encoder's arguments are listed in 17.14; the qscale byte is
  the only per-frame compression parameter.
- Hardware-verified on the 450D with the 10-module set and the trampoline
  hook: a **17-minute clip at q=17**, then Stop, then `lvstack`, then
  `lvfocus`, then stills at **L** with no quality loss, then four **M**-size
  frames stacked into an HDR with `stacker`; no crash and no cross-module
  problem.  Canon/87/79/72/50/17 each recorded 20 s clips with the expected
  file-size change, and every Stop logged `lvq: restore err=0`.
- When the TCC relocate block lands in `shoot_malloc` (`0x17xxxxxx`, large
  module sets), the hook function is out of BL range.  `mj_rec` then builds a
  two-instruction trampoline in the small heap and patches the ROM to that; if
  no reachable trampoline can be allocated it does not patch at all and records
  by polling from the first frame.  See 15.5.  The trace logs
  `hook dest=... tramp=... target=... new=...`.
- AVI writer is AVI 1.0 with a real `idx1` index; split before 1.9 GB.  Menu
  **File size cap** selects 1, 2, 3 or 4 GB (decimal, default 2 GB) and the
  writer auto-splits: when the next buffer would make the final AVI (data plus
  `idx1`) exceed the cap, it closes the current file, creates the next
  `MJxxxxxx.AVI`, and continues with the same buffer.  The 4 GB option leaves a
  safe margin below the FAT32 limit.  Use 1-2 GB for normal files; 3-4 GB are
  test options.  At 24 fps the card rate is about 4.5 MB/s at Canon
  quality (~190 KB per frame), 2.2 MB/s at q=50 and 1.0 MB/s at q=17, so a
  1.9 GB file arrives in about 7 minutes at native quality, ~14 minutes at
  q=50 and ~30 minutes at q=17.
- Capture copy: the ROM-hook path uses `edmac_memcpy()` into the uncacheable
  FIO buffers; the polling path uses a CPU `memcpy` and also requires an EOI
  marker (the hook trusts the completed frame).  `src/edmac-memcpy.c` warns
  that Canon uses channels `0xA/0x4` between `[DPATH] LV_JPG START` and
  `LV_JPG STOP`; the hook call site is after the JPEG is complete, and
  17-minute 24 fps recordings show no EDMAC conflict.
- Heap guard: Start refuses only below 384 KB `AllocateMemory` free or when
  the 512 KB malloc reserve is gone (`m < 0`); below 1.5 MB / 256 KB the two
  FIO buffers are forced to 384 KB (one 320 KB JPEG plus EDMAC padding).  The
  poll task stops and finalises the AVI
  below 512 KB `AllocateMemory` free or when the malloc reserve is gone.  The
  FIO buffers usually come from `shoot_malloc`, so `AllocateMemory` free is
  not a hard gate before the allocation is attempted.  The initial AVI index
  is 4 KB and grows on demand, but only in the writer task; the LV hook no
  longer allocates or adds index entries.  Index entries are committed after a
  buffer has been written, so a dropped buffer cannot leave `idx1` pointing at
  data that is not on the card.  This turns a hard Err99 into a short clip; it
  was added after a 9-module run reached `m=-416684/M=107592` and crashed.
  An earlier 10-module run with both 384 KB buffers allocated and
  `m=679948/M=1204224` crashed later in `mj_rec_prepare`, before the first
  frame; that was later identified as the out-of-range hook BL (15.5), not
  memory exhaustion.  The one-shot trace snapshots around the patch remain,
  because a crash in `prepare` cannot be caught by the heap guard.
- `Debug -> DebugMsg Log` traces are snapshotted by the writer task every 2 s
  to `ML/LOGS/ml_trace_live.log` while recording.  The core snapshot task is
  gated by `job_state_ready_to_take_pic()` and can skip LiveView; the writer
  task bypasses that, so `[MJREC]` lines survive a crash.  One-shot snapshots
  also bracket Start, each FIO allocation, `mj_rec_prepare`, AVI create and
  the hook patch.  The ML trace ring is 16 KB on this port instead of 64 KB
  because of the small malloc pool.
- Recording failures set the shared status-bar error line: short write/card
  error, split close/create failure, stop timeout, AVI close failure and start
  failure.  The same text is shown immediately with `bmp_printf`.  The 450D
  status strip is hidden while `lv` is active, so the persistent message
  becomes visible when returning to photo mode.  A successful Start clears the
  MJ-rec-owned error.
- **Hook = Off (polling)** skips `patch_instruction(0xFFAD586C)` and uses
  `MEM(0x8304)/MEM(0x8308)`.  It is slower and may drop frames.  It is no
  longer needed just because many modules are loaded: Hook=On checks the BL
  range and uses the small-heap trampoline (15.5).  Keep Off as the manual
  fallback if a future ROM/cache conflict appears.
- ROM patch and FIO buffers are allocated lazily; buffers are freed on Stop.
- Filename format: `MJ000001.AVI` in `B:/DCIM` (component <= 20 chars; see 7.5).
- Auto-LiveView must close Canon's piggybacked menu first.

### 17.2 `tl_video`

- Menu: **Shoot -> Intervalometer -> Timelapse video**.
- Sources are split: `tl_video.c`, `tl_video_util.c`, `tl_video_scan.c`,
  `tl_video_avi.c`, `tl_video_output.c`, `tl_video_convert.c`,
  `tl_video_after.c`, `tl_video_direct.c`, `tl_video_menu.c`, plus
  `tl_video.h`.
- `MODULE_OBJS` must list every `.o`; adding a `.c` without updating the
  Makefile silently leaves code out.
- Frame-size selection writes `PROP_PIC_QUALITY`, `2` and `3` through
  `lens_set_jpeg_size_450d()`; the JPEG size bits are changed and RAW flags
  preserved.  Verified on hardware (L Fine -> S Fine).
- The original three quality values are saved before the first size change and
  restored when the intervalometer stops (or the module is disabled).
- The size is applied only while the **intervalometer is enabled**.  It is not
  applied while the intervalometer is disabled, because the user may still be
  choosing the Canon quality that must be restored.
- Start intent is opening the menu (with the intervalometer enabled) or
  half-pressing the shutter.  That happens before the trigger and gives Canon
  time to commit.
- `tl_arm_now()` logs `restore target quality[0..2]` so the saved original is
  visible in the run log.
- A restore sets a hold flag so the size is not re-applied immediately after
  the sequence.
- `CBR_PRE_SHOOT` (now invoked by `shoot.c`, 1.5) is a last-resort apply with a
  700 ms settle.
- `TL_VIDEO.LOG` records `saved/applied/restored quality[0..2]` values, the
  `jpeg size choice=N apply ok=...` result, and whether the size was already
  applied before the run.
- File selection must enumerate the real JPEG numbers.  The card can have
  gaps (`IMG_9089` -> `IMG_9285`); the old numeric-range scan queued 196
  nonexistent files, waited for them and produced a zero-frame AVI.
  `tl_collect_jpegs()` is used by direct, after-stop and folder conversion.
- **Auto build** defaults to **OFF**.  It controls only the automatic
  intervalometer conversion; manual **Build video** works with it OFF.
- **Source** defaults to **Intervalometer**.  **Source = Folder** enables the
  **Folders** submenu (it is grayed and blocked otherwise): **Rescan folders**
  (close-menu scan), **Folder** is a combobox of the scanned DCIM folders, and
  **Build video** converts every JPEG in the selected folder.  Folder mode does
  not arm the intervalometer and does not change the JPEG size.
- No S2/S3 on the 450D; L/M/S only.
- Keep stills unless the user explicitly enables deletion after successful AVI
  append.
- **Split size** is 0-4000 MB (default 4000; 0 stops at the 4 GB limit).  The
  split check includes the `idx1` bytes.  Finalization writes `idx1` at the
  current position and patches the header without seeking back, so a part can
  exceed 2 GB; the periodic Direct-mode rewrite stops above 2 GB (7.4).
  On-camera playback still rejects parts above `0x7FFFFFFF`.
- AVI header size fields are written with `tl_put_u32()` (byte-safe).  A plain
  `*(uint32_t*)` store at `ICMT`/`ICRD` is an ARMv5 unaligned store: it
  overwrites the chunk ID and ffmpeg reports `tag se s has size ...` (7.3).
  Keep `MAXSOFTDESC_SZ` and `MAXDATE_SZ` multiples of 4 so every size field
  stays word aligned; verify with `ffprobe -v warning` on a new recording.

### 17.3 `bolt_det` / lightning stills

- Menu: **Shoot -> Lightning stills**.
- Post-sequence classifier; it does not trigger the shutter.
- Default source is the EXIF thumbnail (96 KB read).  `Source = JPEG 1/8`
  optionally reads the whole JPEG and uses picojpeg `reduce=1` (one luma
  sample per 8x8 block; ~534x356 on a 450D).
- Sensitivity runs Low->Medium->High->Faint, from strictest to most sensitive.
  Faint uses `rel_delta=10`, `min_res_pixels=20`, and requires at least 8
  residual pixels in a 16x16 block; it is meant for faint bolts but is the
  most false-positive-prone mode.
- `Confirm = ON` full-decodes only frames already flagged by the screening
  pass.  It streams MCUs into 16x16 counters and deliberately does not keep a
  full-res luma plane; allocating one caused a hard camera error during
  confirmation.  It must yield every few MCUs, update the status strip, check
  cancel/playback and enforce a per-candidate timeout; otherwise the DIGIC III
  looks frozen and Canon can raise error 99.  A confirmation decode failure or
  timeout rejects the candidate; never report/copy unverified frames.  Do not
  full-decode 12 MP JPGs here: cap confirmation at 4 MP and use a matching
  CR2 preview when available.  For a large JPG without a CR2, skip
  confirmation and do **not** count it as a match; log
  `potential candidate, but confirm skipped, large JPEG`.  It is not used for
  the 32-frame median.
- CR2 support uses the embedded JPEG preview: IFD0 tags `0x0111`/`0x0117`
  for the large preview and IFD1 `0x0201`/`0x0202` for the thumbnail.  Do
  not decode the RAW IFD/Bayer data for this feature.
- Only search IFD0/IFD1 for that preview.  IFD3 is a lossless-JPEG RAW stream
  that also starts with `FF D8 FF` and is much larger; "pick the largest
  JPEG marker" chooses the RAW stream and breaks picojpeg.
  `IMG_0940.CR2` is a 450D sample: preview at `0xA298`, length `0x3E750`.
- A JPG+CR2 pair uses the JPG for detection; a CR2-only number uses the CR2
  preview.  `Save RAW` controls the CR2 sidecar, not detection.
- A mixed folder has different 1/8 sizes (JPG 534x356, CR2 preview 282x188).
  Normalise all frames in the median window to the largest plane instead of
  skipping them as "frame size mismatch".
- `Action = Report` is a dry run; it writes accepted paths to
  `B:/DCIM/BOLT_DET.TXT` and match lines to the log even when `Log` is OFF,
  and never creates/copies/moves image files.
- The blue info LED is blinked at 500 ms from the poll task while
  `bolt_worker_active`; turn it off on completion, error, disable and deinit.
- All EXIF, CR2 and whole-file JPEG reads must be bounds-checked.
- Do not trust DCIM helpers; scan `B:/DCIM` and keep per-folder baselines.
- Warnings only on the non-editable Status row; warnings on editable rows
  froze the menu in `timelapse_video`.
- RAW-only sequences are unsupported; RAW+JPEG is fine.
- Does not touch the card or run a full decode while the ML menu or Canon
  playback is active; both can own Canon's image buffers.
- The original sequence is left intact by default; Copy vs Move matters.
- Destination names obey the 20-character CFS component limit (7.5).  A
  folder-qualified name like `100CANON_IMG_1234.JPG` is 21 characters, so it
  falls back to `IMG_1234.JPG`; collision suffixes count toward the limit.
- Scans normally run with the menu closed, so progress is published on the
  bottom strip with `statusbar_message()` (3A.1), not only in the Status row.

### 17.4 Coexistence

- `tl_video` and `bolt_det` can both run after the same intervalometer stop.
- `tl_video` "Delete stills" can remove JPEGs before `bolt_det` scans them.
- `bolt_det` "Move" can remove frames before `tl_video` converts them.
- Keep originals by default and document the order (convert first, then
  classify/move).
- `mlv_rec`, `raw_rec` and similar modules with property handlers have caused
  property-list corruption on this port; see 9.5 for the modules documented
  here and load only what you need.

### 17.5 `stacker` Focus mode

**Hardware JPEG (native build).**  `Hardware JPEG = ON` uses the shared ROM
decoder (`platform/450D.110/jpeg-rom-decode.c`) for `Source = Full JPEG` with
every blend: `Max`, `Min`, `Average`, `Sum`, `Screen`, `Trails`, `Median`,
`Robust`, `Focus`, `Zones`, `Sharpest` or `HDR Fuse`.  It is compiled only
with `ML_JPEG_DECODER=rom`; the picojpeg build shows `Not built`.  Auto scale
with a 4 MB cap gives 1068x712 for L, 1544x1028 for M and 1128x752 for S; the
output is lower resolution but much faster and uses ~1.1 MB packed + ~1.1 MB
YUV12 for L instead of the ~18 MB picojpeg path.
Hardware Zones copies each frame's vertical third in 4-pixel YUV groups; the
first frame is the full-frame fallback background.  Hardware HDR and Focus
convert decoded YUV rows to RGB on the fly; hardware Median and Robust keep
the decoded frame buffers and cap the count by available memory.  The
picojpeg Zones, Sum, Screen, Trails and Min paths also stream directly into
YUV12, so full-resolution L pointwise blends need about 18 MB instead of a
36 MB RGB frame.  The picojpeg Focus and HDR paths remain RGB24 and usually do
not fit L.  Sharpest scores frames on the 1/8-scale luma and then decodes only
the winner, so it needs one output frame.  The `HW quality`
menu maps Fast to scale 4/4 MB, Good to scale 2/8 MB, Better to full S scale
1/16 MB (L/M abort because the output is too large), and Custom to
`stacker.hw_scale` / `stacker.hw_max_kb`.  The native module calls only the
ROM decoder in that run; thumbnail mode remains picojpeg and is refused after
a native decode until reboot.  Do not add a runtime picojpeg fallback: the two
decoders must not share a boot.  The burst test (8x 12 MP scale 4, no menu
between jobs) returned to baseline every time.

- `Blend = Focus` keeps the sharpest pixel at each position (local 3x3 Sobel
  score) and aligns frames by translation.  `Focus margin` (0..16, default 2)
  adds hysteresis so JPEG noise/edge pixels do not switch frames and leave
  speckles.  The picojpeg full path is full resolution; the hardware path is
  at `HW quality` resolution and still applies `Focus crop`.
- Alignment is measured on a 1/8-scale (`pjpeg decode reduce=1`) decode of
  each full JPEG, adapted from the same ROI/SAD/parabolic code as `sharpstk`.
  The hardware Focus path instead decodes at 1/4 and averages 2x2 to the same
  1/8-scale luma before the correlation.  Do not link the two modules; the
  helpers are copied (15.8).
- The shift is applied by mapping decoded source pixels to aligned output
  coordinates. Do not try to re-sample shifted coordinates inside the
  streaming decoder; that would need extra MCU rows and memory.
- `Max`, `Min`, `Average`, `Sum`, `Screen` and `Trails` share one packed
  YUV12 accumulator and the same streaming decode.  `Sum`/`Screen` add luma
  and keep chroma as a running mean; `Sum` saturates at 255.  `Trails`
  multiplies the previous result by `stacker_trail_decay` (0..100%) before
  taking the new maximum and keeps the chroma of the winning group.  Max/Min
  are per-component like the original Max.
- `Sharpest` ranks frames by gradient energy on the same reduced luma used
  for Focus alignment, then decodes only the winner.  It does not align or
  blend, and it needs one output frame.
- `Robust` is a trimmed mean over retained frames (drop lowest and highest,
  average the rest) and shares the hardware Median loader and memory cap.
  The picojpeg path is thumbnail-only, like Median.
- A failed allocation raises ML's persistent red status line
  (`mem_statusbar_warn` -> `statusbar_error_msg`).  That line has priority
  over `statusbar_message()` and has no deadline, so it would otherwise hide
  every later progress/completion notice until reboot.  The worker remembers
  memory failures (`stacker_mem_warned`) and calls `statusbar_error_clear()`
  when a blend finishes successfully, and again at the start of the next run.
  A failed run deliberately leaves the line visible.  Do not clear it on
  every progress update: that would also hide allocator corruption warnings
  and other modules' errors.
- The picojpeg decoder and the shared blend row helpers live in
  `modules/stacker/stacker_jpeg.c`.  Every `FEATURE_ROM_JPEG_DECODER` function
  (hardware pointwise/focus/HDR decode, median/robust combiner and the
  1/4-scale alignment luma decode) lives in `modules/stacker/stacker_jpeg_hw.c`.
  The only cross-file internals are `stacker_focus_update_row()` and
  `stacker_fuse_update_row()`, declared in `stacker_jpeg_int.h`.
- Internal return codes are the `STACKER_*` macros in `stacker.h`
  (`STACKER_ENOMEM`, `STACKER_ECANCEL`, ...).  Keep new error paths on those
  names instead of bare negative literals.
- Full-frame L needs about 49 MB for `best_rgb` + `best_sharp` and can run out
  of memory. `Focus crop = Auto` retries a centered 75% or 50% crop. M and
  smaller normally stay at 100%. `Focus crop` is not used by other blends.
- The 450D sensor is 4272x2848, but real camera L JPEGs have been observed at
  4290x2855/2856 (encoder padding). Keep the module image bounds above that;
  rejecting L files by a few pixels looks like a decode failure, not OOM.
- `Source = Thumbnail` Focus remains a fast unaligned preview; the full-JPEG
  path is the aligned one.
- Translation only: focus breathing, rotation and scale changes are not
  corrected. A central, low-contrast ROI can leave frames unaligned; the log
  records shifts and failures through `Log = ON`.
- Focus breathing is measurable and significant: a six-frame M bracket had
  about 2.7% magnification change from first to last (~42 px radial edge
  displacement).  `Focus margin` only suppresses score switching; it cannot
  correct this.  Split the first/near focus step, use more smaller steps, use
  a focus rail, or stack on a PC with `align_image_stack`/`enfuse`.
- The final `saved ... aligned=N/M` log line has been observed printing an
  implausible denominator (for example `2/655720`).  Trust the per-frame
  `align ...` lines and the first number; the denominator bug is under
  investigation and may be a logging/stack issue.

### 17.6 `nightcap` shutter cap

Experimental module to update shooting speed based on ambient light.

- Menu: **Shoot -> Intervalometer -> Night cap**.  The parent is a
  `menu_open_submenu` entry; **Enabled** toggles the module inside.  Without
  that `.select`, SET toggles the bool and the child settings (including the
  Max shutter pickbox) are unreachable on this port.
- **Log** (default ON) controls the `<card>:/ML/LOGS/NIGHTCAP.LOG` writes.
- Runs from `CBR_INTERVALOMETER` after each interval iteration and prepares
  the next one (16.3).  It sees the iteration, not every frame of a burst.
- In Av it reads the exposure Canon used.  If the shutter exceeds **Max
  shutter**, it switches to M at the cap and computes ISO to keep the same EV.
- `PROP_ISO_AUTO` is only reliable after a half-shutter press on this body;
  the intervalometer's remote release does not always publish it.  When the
  cached Auto ISO is 0 (or the Tv is missing), the module performs a fresh Av
  half-shutter meter.  If that fails too, it still caps the shutter and
  assumes ISO 1600 instead of staying in Av with an over-cap exposure.
- **Max shutter** is a pickbox built from the core 450D Tv table
  (`round_450d_shutter()` fixed points, 1/4000 ... 30"), not a seconds field.
  The raw values come from the core; the labels use Canon's 1/3-stop
  sequence because the core `values_shutter` table repeats/offsets a few
  entries.  The module stores an index (`nightcap.cap_idx`) and migrates the
  old seconds config (`nightcap.cap`) once.
- **Auto aperture** opens the aperture before raising ISO.  Module builds do
  not inherit `CONFIG_450D`, so the Makefile must pass it; otherwise
  `NC_MAX_ISO_RAW` falls back to `MAX_ISO` (128, a generic raw-ISO bound,
  ISO 12800 through `raw2iso()`) and the aperture loop never triggers before
  the ISO clamp.
- **Remeter every** returns briefly to Av to re-read the meter.
- Direct Av/M switching uses `set_shooting_mode()`; on the 450D that helper now
  writes `PROP_SHOOTING_MODE` directly and sets
  `ml_changing_shooting_mode` so the property handler does not stop the
  intervalometer.
- Log: `<card>:/ML/LOGS/NIGHTCAP.LOG`.
- First shot may already be long because it uses the current Av settings.

### 17.7 `lvstack` (LiveView running average)

Prototype A of the live-stacking idea: the LiveView itself becomes a
slowly-improving "long exposure" while framing faint objects.

- Menu: **Movie -> Live stack** (Start, Stop, Status, Frames, Display, Boost,
  Log).
- Deliberately does **not** patch the ROM hook at `0xFFAD586C`.  `mj_rec`
  leaves its own hook installed after Stop, so a second hook owner would fail
  or disable `mj_rec`.  Instead the task polls `MEM(0x8304)` (size) and
  `MEM(0x8308)` (pointer) every 50 ms and **copies the JPEG into a 320 KB
  stable buffer**.  The LiveView JPEG can be ~254 KB on a detailed scene.
  Direct decode from Canon's buffer was unusable: the JPEG changed under the
  decoder, producing `PJPG_DECODE_ERROR` and occasional white/green garbage
  from a torn first frame.
  - The copy uses `srm_malloc()` (stable, not temporary) with a
    `fio_malloc()` fallback, and CPU `memcpy`; no EDMAC (it timed out for
    ~1 s and coincided with the Set freeze).
  - Both source and destination are read/written through **cacheable aliases**
    after `clean_d_cache()`.  The raw Canon buffer is uncacheable; reading it
    directly made a 130 KB copy take 25-140 ms, longer than the frame interval.
    The cacheable path measured about 3 ms.
  - The copy buffer must not overlap Canon's LV buffer.  In one session
    `srm_malloc()` returned `0x15436078` while Canon's LV JPEG was at
    `0x154360c8`: every frame was rejected by the alias check (so the overlay
    never appeared), and Canon's writes later corrupted the allocation's
    memcheck header.  The loop drops frames whose `src` falls inside the copy
    buffer and logs `src aliases jpeg buffer`.
  - The size/pointer are checked after the copy and the SOI/EOI markers are
    checked.  A second full-buffer `memcmp()` against Canon's buffer for the
    **first** frame was removed: it is a cache-coherence race, not a torn-frame
    test.  `clean_d_cache()` is clean+invalidate, but Canon's LV task (or ML's
    GUI/FIO path) invalidates the cache again during the 5-20 ms copy, so the
    compare re-reads bytes that changed in RAM.  Measured on hardware it
    passed only while the LV JPEG was under ~110 KB and rejected **every**
    frame at Canon quality (~190-198 KB), so the overlay never appeared.
    Later frames were never compared anyway; the EMA dilutes a torn sample.
- `CONFIG_DISPLAY_FILTERS` and `CONFIG_CAN_REDIRECT_DISPLAY_BUFFER` are
  disabled on this port, so there is no YUV display-filter path.  The module
  captures the LV JPEG, decodes it with picojpeg, and writes the result into
  the 4-bit BMP overlay.
- picojpeg uses **`reduce=1` (1/8-scale DC)**.  Full decode took about 2 s on
  the DIGIC III; DC decode is still about **1 s** for a detailed 130 KB frame,
  so the heatmap itself updates roughly every 1.5 s.  The draw task keeps the
  last image visible between updates.  DC gives about 106x70 for 848x560; the
  display upscales it to the 720x240 overlay.
- The VxWorks BMP overlay is 16 colours stored as 360x240 bytes (two
  horizontal pixels per byte, two vertical lines per byte).  The effective
  image is therefore 720x240, not a photographic preview.  Gray uses ML's
  seven usable grays (palette 9-F); Heat maps to blue/cyan/green/yellow/white.
- The module is split into a **decode task (0x1c)** and a **draw task
  (0x1b)**.  Decode renders the finished image into one of **two 86 KB image
  caches** (`malloc`, kept across Stop until deinit) and flips the front/back
  pointers; every 20 ms the draw task copies the front cache to the current
  real BMP buffer and calls `set_ml_palette()`; this is the fast-repaint
  pattern from `lvfocus`/`menu_repaint_from_idle`.  Double buffering keeps the
  render out of `bmp_lock`: with a single cache the render held the lock for
  its whole duration and the paint-to-paint gap was 70-95 ms.  There is no
  on-screen status text; use the menu Status row.
- The draw task obeys ML's global draw: the overlay only appears when
  **Global Draw** is **LiveView** (or **ON, all modes**) **and** Canon's LV
  info display is off (press INFO).  `get_global_draw()` returns 0 otherwise,
  which looked exactly like a module failure until the gate was logged.  The
  menu now shows a warning and the log prints `gd`/`gdset`/`lvdisp`.
- The flicker that this module had was **its own render**, not Canon: the
  upscale loop held `bmp_lock` for 336-445 ms per frame because of a constant
  division per pixel at `-Os` (3.21).  After precomputing the maps, the
  longest paint-to-paint gap fell from 334-417 ms to 67-103 ms and the flicker
  disappeared.  Tested along the way, all ineffective because they targeted
  the wrong cause: 10 ms vs 20 ms repaint, writing both alternating real BMP
  buffers, and the cacheable BMP alias.
- **The palette must be forced on every paint** with `set_ml_palette()`.
  `set_ml_palette_if_dirty()` was tried and is worse here: Canon resets the
  palette every LV frame, so the write still happens but through the `BmpDDev`
  semaphore - measured **21-61 ms per paint against 1-27 ms** for the direct
  call - and the slower loop brought the flicker back.  Do not switch to the
  "if dirty" variant for a full-screen LV overlay.
- The image cache is independent of the idle BMP buffer, so Canon's idle/OSD
  use cannot corrupt our image.  Using the idle buffer as the cache caused the
  LV image to show through every 100-500 ms.
- The SOI/EOI markers are checked on the copy.  A 1 Hz log line includes
  `copy=<ms>`, `dec=<ms>`, `shown=` (overlay drawn), `idle=`
  (`bmp_draw_to_idle()` state) and the BMP VRAM pointer, which distinguishes
  capture, decode and display failures.  It also prints the draw-gate state:
  `gd` (`get_global_draw()`), `gdset` (menu setting), `disp`
  (`DISPLAY_IS_ON`), `pm`/`qr` (`PLAY_MODE`/`QR_MODE`), `rdy`
  (`lvstack_image_ready`), `dalive` (draw task alive), `lvdisp`
  (`lv_disp_mode`) and `real` (`bmp_vram_real()`).  The draw task also writes
  one `draw gate blocked <n>` line per Start naming the first false term, so a
  missing overlay is never silent.
- Luma is averaged into an 8-bit exponential moving average at the DC
  resolution (about 7 KB for 848x560).  Frames = 8/16/32/64/128 selects the
  EMA shift.  Boost is 1x/2x/4x.  No star alignment, no colour and no file
  output yet.
- LV exposure is short and fixed (roughly 1/30 s).  Averaging N frames improves
  SNR by about sqrt(N), equivalent to roughly N/30 seconds of integration:
  32 frames ~1 s, 128 frames ~4 s.  Bright nebulae and the Milky Way improve;
  faint galaxies and quasars do not.  For depth, use still-frame stacking.
- **Exiting LiveView stops and frees the stack** and stops the draw task.  Do
  not write the BMP overlay during Canon's LV teardown; doing so was one path
  to the black or frozen screen when Set was pressed.  The JPEG copy buffer
  and accumulator are freed; the 86 KB image cache is kept until deinit.
- **Log** (`lvstack.log`) is **Off by default**.  When enabled it writes
  `B:/ML/LOGS/LVSTACK.LOG`: start/stop and allocation, the first successful frame
  with min/max/avg luma, a 1 Hz `run` line with size, source pointer,
  copy/decode time, `shown`/`idle`/BMP pointer, frame/drop/error counters and
  free memory, and bad-JPEG/torn/decode errors plus the draw-gate state.  The
  `run` line also
  carries the overlay timings that found the flicker cause (3.21): `flush`
  (cache clean before the JPEG copy), `paint` (paints per second), `gap`
  (longest interval without a paint), `lk` (wait for `bmp_lock`), `cp`
  (86 KB overlay copy), `pal` (palette call), `rnd` (render), `flip`
  (`bmp_vram_real()` changes per second).  Card I/O from the worker can itself
  slow the stack, so keep it off for normal use.  `ML_TRACE` still records
  start/stop and errors when Debug -> DebugMsg Log is on.
- The 450D does **not** have a **Kill Canon GUI** menu.  `CONFIG_KILL_FLICKER`
  is not defined on this port (3.8); holding `0x4D9C`/`0x4DA4` or enabling
  kill-flicker can black-screen.  It is not needed: the flicker this module
  had came from a long `bmp_lock` hold in its own render (3.21).
- Build: `make -C modules/lvstack`.

### 17.8 Module diagnostic logs

Each module has its own log option or log action; there is no global switch,
and the files are opened with `FIO_CreateFileOrAppend`, so one line is enough
to create a file that then stays.

| module | option | default | file |
|---|---|---|---|
| `doom` | Games -> Doom -> Log | **Off** | `B:/ML/LOGS/DOOM.LOG` |
| `intprog` | Intervalometer -> Log | **Off** | `B:/ML/LOGS/INTPROG.LOG` |
| `lvstack` | Movie -> Live stack -> Log | **Off** | `B:/ML/LOGS/LVSTACK.LOG` |
| `doomtest` | Games -> Doom test -> Write log (action) | on demand | `B:/ML/LOGS/DOOMTEST.LOG` |

Rules:

- A writer must check its option in the **write path**, not only where a line is
  formatted.  `intprog` buffers lines in RAM and drains them from a 500 ms task
  (and at shutdown); it now drops the buffer when the option is Off, otherwise
  lines buffered before the toggle still created the file afterwards.
- A module that logs at **deinit** creates the file in every session, even if
  the feature was never used.  `doom` did this (`module deinit running=...`);
  its log is now gated, default Off.
- Turning the option Off stops writes but does **not** delete an existing file.
- The option value is only persisted by `config_save()` (module configs are
  written there).  A battery pull after toggling keeps the old value, so a log
  can reappear at the next boot with the menu having shown Off.

### 17.9 ROM hooks need a reachable trampoline

**Symptom:** a module reports `... unreachable` in its log and the hook is
silently inactive.  It may have worked on an earlier build.

**Cause:** a direct ARM `B` from a ROM address to module code has a +/-32 MB
range.  The TCC relocate block is a plain `malloc()` of the module set and can
move between the small heap and `shoot_malloc` from boot to boot (see the
comment in `src/module.c`).  A small code change that crosses a pool boundary
is enough to put the module out of range; the branch word is then truncated
and cannot be used.

**Rule:** branch from ROM to a reachable trampoline, and let the trampoline
do an absolute jump.  The trampoline must live in writable RAM (or in a ROM
cave whose cache line can be written back):

```text
target        B trampoline              ; short, in range
trampoline    ldr pc, [pc, #-4]         ; 0xE51FF004
trampoline+4  .word <module hook>       ; RAM trampoline only
```

`mj_rec` uses the RAM form: it mallocs the two words in the small heap, writes
them and calls `clean_d_cache()`, which writes the line back to DRAM; the block
stays allocated until the ROM is unpatched.  That literal is safe because it
is normal RAM.

A trampoline placed in an **erased-ROM cave** cannot use a data literal: a
clean+invalidate discards the cached word and the erased flash reads back
`0xFFFFFFFF`.  Build that address with MOV/ORR and patch instructions only
(see below).  Apply the trampoline instructions (and the literal, for a RAM
trampoline) and then the target through
`patch_memory()` / `patch_instruction()`, so the cache-patch registry owns
them and re-applies them after cache unlocks.  On removal, restore the target
first; if that fails, leave the trampoline (and its literal, if any) intact so
a call cannot land in erased ROM.  Log the hook, trampoline and patch results.

Known slots: `romjpeg` uses `0xFFEC0000`, `0x20` and `0x40`; `ps_post` uses
`0xFFEC0060`-`0x73`.  `ROM1.BIN` has `0xFFEC0000`-`0xFFEC011F` as `0xFF`, so
there is room, but `ps_probe` at `0x80` hung - re-test before using that area.

Never build a **ROM-cave** trampoline from a data literal (`ldr pc, [pc, #-4]`
plus an absolute word patched with `patch_memory()`).  That word is faked in
the **data** cache; a global `clean_d_cache()` - including the one the capture
pass used to perform - or FIO logging erases it.  The patch list then reports
`capture literal: overwritten (expected ..., got ffffffff)` and the cave
jumps to `0xFFFFFFFF`, hanging the camera.  Build the address with MOV/ORR
and `mov pc, r12`, all patched with `patch_instruction()` (I-cache only).
ARMv5 has no MOVW/MOVT, but a byte shifted by 8/16/24 is a valid rotated
immediate, so four instructions are enough.  The RAM trampoline used by
`mj_rec` is a different case: there the line is written back to DRAM.

The 450D frame at `0x10A14E40` is already the uncached alias of `0x00A14E40`
(`CONFIG_VXWORKS`, bit 28), so a capture pass writing the frame does not need
a cache clean at all.

Reference: `modules/romjpeg/romjpeg.c` (`rj_capture_install`) and
`modules/ps_post/ps_post_capture.c` (`ps_cap_install`).

### 17.10 A `JpegEncodePath` hook is not a JPEG-only hook

**Symptom:** a capture hook works for JPEG but in RAW-only (or mRAW/sRAW) the
image shows artefacts and unrelated functions - for example playback delete -
stop working.  In RAW+JPEG the JPEG can be written but comes out badly
corrupted even though the CR2 itself is fine.

**Cause:** the camera also calls `JpegEncodePath` in RAW-only modes to build
the embedded preview.  A hook that ignores its arguments and writes the fixed
developed-frame map (`0x10A14E40`, 4272x2848, 24.3 MB) corrupts the RAW data
and everything after it.  The five-row image-data guard cannot tell the raw
buffer from a developed frame, so it does not reject it.

In RAW+JPEG the raw and JPEG encodes appear to use separate DMA paths: the
raw group uses e.g. `0x10D315F8`/`0x17EDB830`, the JPEG group uses
`0x10D59E90`/`0x17EDF988`/`0x10A288E0`.  That is not sufficient.  Styling the
JPEG with the correct L/M/S origin (`0x10A00080` for L) still produced a badly
corrupted JPEG - mostly red/black with a bright band at the bottom - while the
CR2 came out intact.  The probe also shows a raw source address
(`0x10D315F8`) inside the L JPEG frame, so the paths are not cleanly separable
by address alone.  Treat RAW+JPEG as a skip until the actual JPEG encode frame
is identified; use the post-shot `Apply to last JPEG` path for a styled copy.

On the 450D the quality check is subtler than `pic_quality & 0x10000`:

```text
2f (pic_quality)   0x03010000  remembered JPEG size / L/M/S bits
30 (quality2)      0x03010000  JPEG only          -> style
30 (quality2)      0x03060000  raw bits, no JPEG  -> RAW only
30 (quality2)      0x03070000  raw bits + JPEG    -> RAW+JPEG
31 (quality3)      0x03010000  remembered JPEG size
```

`2f` and `31` keep the JPEG size setting even in RAW mode; only `30` carries
the actual capture format.  A hook that tests `2f` alone sees "L Fine", writes
the frame, and destroys the raw.

**Rule:** style only when property 30 says **JPEG only**:

```c
if (!(ps_quality2 & 0x10000) || (ps_quality2 & 0x60000))
    return;     /* RAW-only, RAW+JPEG, or unreadable */
```

For a JPEG-only capture, select the frame origin from the 2f size bits (L/M/S)
as described in 17.11 - do not use the M address for every size.  Reset any
per-shot state and report the skip in the menu.

A runtime change such as RAW -> L does **not** always deliver a property
notification to module handlers on this port: the property reads `L Fine`
immediately, but a cached copy can stay at the boot-time `3060000` value and
the hook keeps skipping.  Re-read 30 (and 31) from a `CBR_SECONDS_CLOCK` and
when the module menu opens; do not rely on handler callbacks alone.  Skip the
clock refresh while `ml_shutdown_requested` is set or `lens_info.job_state` is
non-zero - `prop_get_value` can block during shutdown or capture.

### 17.11 The developed frame origin depends on JPEG size

**Symptom:** a capture-hook style leaves a thin unstyled horizontal band at the
top or bottom of the image.  Mono styles make it obvious: the band stays in
colour while the rest is monochrome.

**Cause:** `0x10A14E40` is the **M-size** frame origin.  L and S use different
origins; `pic_quality` bits 8-11 select the JPEG size:

```text
size  ch10 write   frame base    end
L     0x10A00064   0x10A00080    0x12134C80
M     0x10A14E40   0x10A14E40    0x12149A40
S     0x10A1D3D0   0x10A1D400    0x12152000
```

The ch10 write arm is 28 bytes (L) or 48 bytes (S) before the row-aligned
origin.  Using the M base for L left the first 10 rows unstyled; using it for
S leaves the last 4 rows unstyled, and the L pass also wrote 10 rows past the
frame end.

**Rule:** select the frame origin from the JPEG size, not the fixed M address.
Verify the five-row guard at the selected base and keep the 2848-row pass
inside the frame.

### 17.12 A 0..256 mono weight must not live in `uint8_t`

**Symptom:** a monochrome `.PST` with a weight of 256 renders much darker on
the camera than in the PC editor, and `Apply to last JPEG` does not match the
editor preview.

**Cause:** `mono_weights` accepts 0..256, but `ps_style_t` stored the three
weights as `uint8_t`.  A weight of 256 wrapped to 0 when the file was parsed.
For example `mono_weights=80,30,256` became `80,30,0`, so the mono value was
about `(80R + 30G) >> 8`; the missing blue weight darkened midtones before the
tone curve, which then crushed them further.  The PC editor keeps 256 in a
JavaScript number, so its preview was correct.

**Rule:** store any control whose valid range includes 256 in an `int16_t` (or
`uint16_t`), not `uint8_t`, and clamp to the documented range after parsing.
The mono weights are now `int16_t` and clamped to 0..256.  Both the post path
and the capture hook apply them before the curve; gains and saturation are
ignored in mono.

### 17.13 The 450D WB helpers used to be silent no-ops

**Symptom:** `lens_set_kelvin()`, `lens_set_wbs_gm()` and `lens_set_wbs_ba()`
appear to succeed but the camera WB does not change.

**Cause:** those helpers used to call the generic `prop_request_change()`,
which is compiled out on this port (`CONFIG_PROP_REQUEST_CHANGE` is off), so
they were no-ops.  They are now 450D-aware: `lens_set_wb_mode()` writes the
mode properties directly, `lens_set_wbs_gm()/ba()` write the shift directly,
and `lens_set_kelvin()` selects Custom WB because the 450D has no Kelvin mode.
`lens_set_rawiso()` already writes `PROP_ISO` through
`_prop_request_change()` and verifies the read-back.

**Module trap:** module builds do **not** inherit `CONFIG_450D` from the core
build.  Without `MODULE_CFLAGS += -DCONFIG_450D` in the module Makefile, every
`#ifdef CONFIG_450D` block compiles its fallback.  The WB code can look like it
runs (it logs the requested mode from the caller) while the setters are empty
no-ops.  `ps_post` and `pic_view` add the flag.

**Rule:** use `lens_set_wb_mode()` and `lens_set_wbs_gm()/ba()`; they use
`prop_request_change_450d()` on this port.  Do **not** select Kelvin (mode 9):
the property layer accepts it, but the Canon WB menu does not, and the WB
button stops cycling through the normal modes.  Map Kelvin to Custom (6); the
camera's white-object measurement fills the custom slot.  Apply a style's
WB/ISO once when the style is selected, not from a handler or timer; ISO is
deliberately not enforced.  The style's WB/ISO fields are camera settings, not
part of the JPEG maths.

### 17.14 `LVJpegEncodePath` arguments (450D)

`0xFFBFA110` is the qscale load, not a function entry.  It is inside the LV
JPEG encode routine at `0xFFBFA0DC`-`0xFFBFA208`.  The wrappers that call it
are at `0xFFBF9DF8` (single path, context `MEM(0x2E050)`) and `0xFFBF9F44`
(per-path context `MEM(0xD084) + 32*index`).  The name string
`LVJpegEncodePath` is at `0xFFBF9DB8`; that address is text, not code.  The
device calls the wrappers, which select the context and call
`0xFFBFA0DC(ctx, frame)`.  The LVCDEV handler at `0xFFAD556C` builds the frame
descriptor on its stack and hardcodes the table index 8 at `0xFFAD55F8`.

Frame descriptor (`r1`):

| Offset | Meaning |
|---|---|
| `+0x00` | Y plane address |
| `+0x04` | J, the JPEG output buffer (this one gets the EDMAC pop callback) |
| `+0x08` | Y411 plane address, or 0 |
| `+0x0C` | completion/status, written by the JpCore callback |
| `+0x10` | qscale table index (8 = Canon default) |
| `+0x14` | path index, used by the caller before the call |

Context (`r0`):

| Offset | Meaning |
|---|---|
| `+0x04` | engine register-save list, restored by `0xFFCAE464` at the end |
| `+0x14` | width |
| `+0x18` | height |
| `+0x1C` | memory-suite handle (checked by the caller) |

The other context words (`+0x00`, `+0x08`, `+0x0C`, `+0x10`) are not read by
the JPEG encode call; they are used by the surrounding LV path code.  Live RAM
confirms the layout:

```text
0x2E050+0x04 = 0x1021EA58   engine register-save list
0x2E050+0x14 = 0x350        848
0x2E050+0x18 = 0x230        560
0x2E050+0x1C = 0x821CB0     memory-suite handle
```

Path entries 1 and 2 in the `0xD084` table are `848x568` (`0x238`), entry 0 is
`848x560`.

What the function does:

- programs three engine channels with the Y, J and Y411 addresses through
  `0xFFCADCA0`/`0xFFCC1F0C`; the J channel also registers the EDMAC pop
  callback;
- calls `0xFFCB2370(ctx+0x14, ctx+0x18, ...)`, which reaches the JP56 driver
  at `0xFFCB1170`: `width | height<<16` is written to `0xC0E00080`, and the
  qscale byte goes into bits 24-31 of `0xC0E00008`;
- logs `[DPATH] LV_JPG START Y:... J:... Y411:...` and the matching STOP.

The channel IDs are fixed at init: `MEM(0x2E034)` = 10 (Y),
`MEM(0x2E03C)` = 4 (J) and `MEM(0x2E044)` = 5 (Y411); the matching
`0x2E038/0x2E040/0x2E048` values are 3/0/0.  They are not per-frame
parameters.  The qscale sequence is:

```text
FFBFA104  ldrb r2,[r7,#16]    ; q index from the frame descriptor
FFBFA108  ldr  ip,[0x2E030]   ; qtable pointer
FFBFA110  ldrb r4,[ip,r2]     ; q = table[index]
FFBFA128  str  r4,[sp]        ; 5th argument to 0xFFCB2370
```

Implications for tuning:

- The qscale is a byte index into the 10-byte table at `0xFFF78534`
  (`17 26 38 50 61 72 79 87 91 95`).  There is no bounds check; an index past
  9 reads the bytes that follow the table.  The LV path uses index 8 (91).
- This is the **only per-frame compression parameter**.  There is no
  per-frame width/height, subsampling, restart interval or separate chroma
  qtable argument.
- Width and height are fixed per LV path.  Changing them alone desynchronises
  the JPEG from the LV buffer and its header.
- The Y, J and Y411 addresses are supplied by Canon every frame; Y411 may be
  0.
- The qtable pointer at `MEM(0x2E030)` is still late-bound (17.1) and must
  not be written.  Patch `0xFFBFA110` only.

Evidence: ROM1 disassembly at `0xFFBFA0DC` and `0xFFAD556C`; live RAM dump at
`0x2E050` and `0xD084`.

---

## 18. Build system and patch verification

This section is the patch-verification counterpart of section 9.  Keep the two
consistent; the build facts below must not be duplicated with different values.

### 18.1 Compile targets

```sh
cd ml450d
export PATH=$HOME/work/tc/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH

make 450D
make -C modules/mj_rec
make -C modules/timelapse_video
make -C modules/bolt_det
```

### 18.2 GCC 10 needs `-fcommon`

Without `-fcommon`, tentative definitions from 2010-era C fail to link.

### 18.3 Python 3

`PYTHON=python3` and the Python 3 migrations are required, including
`modules/readme2modulestrings.py` (module build fails without it).

### 18.4 Empty `magiclantern.lds`

If a build fails during linker-script generation, an empty
`platform/450D.110/magiclantern.lds` can remain and later builds fail with
`undefined reference to _bss_start`. Run `make clean` before retrying.

### 18.5 Patch scope

`ML450D-fixes.patch` must include:

- firmware sources (`src/`, `platform/450D.110/`)
- `Makefile.setup`, `Makefile.user.default`
- shared module build files (`modules/Makefile.modules`,
  `modules/Makefile.modules.default`)
- `modules/mj_rec`, `modules/timelapse_video`, `modules/bolt_det`
- `modules/3rdparty/picojpeg2` (`picojpeg.c`, `picojpeg.h`, `picojpeg.mk`) -
  required by every module that uses picojpeg
- Python build scripts
- module docs and `platform/450D.110/docs/PITFALLS.md` (not the old root
  `GOTCHAS.md`)

Regenerate the patch after documentation or build-file changes; an older
artifact can still add a root `GOTCHAS.md` and omit the current
`platform/450D.110/docs/PITFALLS.md`.

It must **not** include generated artifacts: `menuindexentries.h`,
`version.c`, `module_strings.h`, `.o`, `.d`, `.dep`, `.mo`, `.sym`,
`autoexec`, `build_tools/xor_chk`, or the stale root
`readme2modulestrings.py`.

### 18.6 Verify the patch on a pristine tree

Apply to a fresh copy of `68d05174d909`, then build `450D`, `mj_rec`,
`tl_video` and `bolt_det`. If `lvfocus`, `pano`, `sharpstk` or `stacker` are in
the patch, build those too; they all resolve picojpeg through
`modules/3rdparty/picojpeg2/picojpeg.mk`, so a missing `3rdparty` directory
fails the build. This catches missing Python scripts, module sources or
Makefile entries before shipping.

### 18.7 `Makefile.user` is local

The build script generates `Makefile.user` with the local toolchain path.
Do not include it in the patch.

---

## 18A. Battery reporting on the 450D: 3 bars, not a percentage

**Symptom:** `Debug -> Battery level` reports something like `3%, 0h05m`
while the Canon battery icon is full and the camera has been running for an
hour.  The remaining-time estimate is obviously nonsense.

**Cause:** `PROP_BATTERY_REPORT` on the 450D carries a charge-bar count
(0..3), not a percentage.  The shared `battery.c` did:

```c
bat_info.level = buf[1] & 0xff;
```

so a full 3-bar battery became `3%`, and `GetBatteryTimeRemaining()` used
`108 s * 3`.

**Rule:** the 450D defines `CONFIG_BATTERY_LEVEL_BARS`.  The property handler
clamps the raw value to 0..3, stores it, and maps it to 0/33/66/100 for the
existing percentage APIs:

- `GetBatteryLevel()` -> 0, 33, 66 or 100
- `GetBatteryLevelBars()` -> raw 0..3 for icons

Use `GetBatteryLevelBars()` when drawing a battery icon.  Do not display a
percentage on this body; the hardware only provides three levels.

The 3-bar scale cannot learn a 1% interval, so the auto-learn step in
`RefreshBatteryLevel_1Hz()` is skipped under `CONFIG_BATTERY_LEVEL_BARS`.
`GetBatteryDrainRate()` also refuses a zero or tiny divisor and falls back to
the 108 s/% (3 h) estimate.  Without that guard a level flip could persist
`battery.drain.rate.rev=0` and print a garbage value such as `10124272%/h`.

**Verified:** 2026-11-23, full Canon icon while the debug menu said `3%`.
If a drain test shows a 4-bar scale, adjust the divisor and the clamp in
`src/battery.c`.

---

## 19. Quick pre-flight checklist

Before testing a new build:

- [ ] `autoexec.bin`, `450D_110.sym` and every `.mo` come from the same build.
- [ ] `ML/modules` contains only the modules you intend to test.
- [ ] `lv` in the `.sym` is a data symbol, not a property value.
- [ ] The camera boots and the ML menu opens without a freeze.
- [x] Expo -> Picture Style opens without freezing (help2 fix).
- [ ] Closing the ML menu returns to the shooting screen, not Canon's menu.
- [x] The intervalometer shows OFF after a completed sequence and after reboot.
- [ ] With C.Fn-9 on in photo mode, ML captures are blocked with a warning.
- [ ] Expo -> Shutter works on the 450D, limited to the 1/4000...30" table.
- [ ] Expo -> ISO works, limited to ISO 100...1600 in 1/3 stops; ISO 50/3200
      fall back to Auto.
- [ ] Verify an ML ISO change with the property readback and the JPEG EXIF,
      not Canon's ISO menu/LCD; the menu can stay stale (for example ISO 250).
- [ ] Expo -> Aperture works within the lens range; the Picture Style itself
      is applied, but its custom settings remain preview-only (4.7).
- [x] Shoot -> Advanced Bracket is present (`FEATURE_HDR_BRACKETING` enabled).
- [x] M-mode exposure bracket works with and without ISO shifting; DOF/Aperture
      bracket changes FNumber and compensates shutter.
- [x] Each HDR frame is checked in EXIF; the base ISO/shutter/aperture are
      restored afterwards.
- [ ] Flash bracket using the direct flash-AE helper (needs a flash).
- [?] HDR bracketing with bulb frames.
- [ ] Debug -> Bulb probe -> Read bulb state shows `0x8002000E`, `0x8002000F`
      and `0x8003000A` with a 4-byte length.
- [ ] Write Tv=12 reports Tv readback 12 and `is_bulb=1` in M mode.
- [ ] The 300 ms bulb test creates one file; check its EXIF exposure time.
- [ ] With the `+1 s pre` actions, 1 s / 2 s / 5 s bulb requests produce the
      expected EXIF exposure times.
- [x] The `Bulb N s count` actions wait for `0x80030025` to reach N and
      produce the expected on-screen timer/EXIF value.
- [x] Shoot -> Bulb Timer is present; hold the shutter halfway for one second
      and confirm a 2 s / 5 s / 10 s / 30 s exposure.
- [x] Bulb exposures work in M + bulb (the 450D has no separate B dial).
- [x] The intervalometer can take repeated bulb exposures and restores the
      shutter speed afterwards.
- [ ] `nightcap` loads; Shoot -> Intervalometer -> Night cap is present.
- [ ] `Debug -> Prop probe` loads; Read picture props logs a style, nine
      24-byte settings structures and `PROP_PIC_QUALITY`/2/3.
- [x] A/B picture style changes the Canon menu and the readback follows.
- [x] Quality all 3 + shot changes the JPEG size; check one captured file.
- [x] Quality 2f + shot: the primary property alone is not enough; all three
      must be written.
- [ ] `tl_video` Frame size L/M/S changes the captured stills size on start,
      including the first frame.
- [ ] After the sequence stops, the three original quality values are restored.
- [ ] A second sequence without a reboot changes the size again.
- [ ] Direct/after conversion with a file-number gap (for example 9089 -> 9285)
      uses only the real files and produces a non-empty AVI.
- [ ] Source = Folder: Folders submenu is enabled; Rescan folders, select a
      folder in the combobox, Build video builds an AVI from its JPEGs.
      Build video works with Auto build OFF; Folders is blocked when Source =
      Intervalometer.
- [ ] In Av + Auto ISO, a dark scene produces a capped M exposure after the
      first long Av shot; `NIGHTCAP.LOG` records the switch and the fresh
      Av meter (`meter: props ...`, `meter: ta=... ia=...`) when Auto ISO was
      not cached.
- [ ] `Remeter every` returns to Av when the light comes back.
- [ ] Night cap -> Max shutter opens the Tv pickbox (1/4000 ... 30"); the
      selection survives a reboot and the parent shows the selected value.
- [ ] In LiveView, the ML menu stays visible and stable while Canon is
      running (idle-buffer repaint, not `CONFIG_KILL_FLICKER`).
- [ ] The ML menu colors match the photo-mode menu (`set_ml_palette()` is
      re-applied on every LV repaint).
- [ ] `junkie_mode` is off (`menu_mode` bit 16 is clear, tabs/layout normal).
- [ ] The ML menu does not flicker over Canon's menu after opening it.
- [ ] For AVI output, split before 4 GB (4000 MB) and keep path components
      <= 20 chars (see 7.5); parts above 2 GB are PC-only for playback.
- [ ] Module `.mo` files were rebuilt after the last header change.
- [ ] Each module that uses picojpeg has no local `picojpeg.c` and its
      `picojpeg.d` points at `../3rdparty/picojpeg2/picojpeg.c`.
- [ ] Patch was applied to a pristine tree and firmware + modules built.

