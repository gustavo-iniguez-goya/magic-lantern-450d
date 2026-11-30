# 450D TODO/FIXME fix queue (18 live markers)

Status: **15 of 18 fixed (`make 450D` clean); 3 remain open.**  Item 1 now
uses the measured five-stop curve, and the per-ISO `raw.dr.*` overrides remain
available (on-camera LV measurement is impossible on this body, see
`../LV_RAW_CAPTURE.md`).  A ticked box means the code/analysis change is in
place; the hardware verification listed under each item is still pending
unless noted.

Cost scale:

- **S** - under one hour, local change, no hardware measurement needed.
- **M** - about half a day, needs testing or a small design change.
- **L** - more than a day, or needs measurements / a new subsystem.

Context: `README.md` in this directory.  Items are ordered by the suggested
working order, not by file name.

Summary:

| # | Marker | Subject | Cost | Status |
|---|---|---|---|---|
| 1 | `src/raw.c:412` | 450D dynamic-range table | S code / M data | fixed (measured curve in tree) |
| 2 | `src/lens.c:2899` | raw shutter lower bound 13 vs 16 | S | fixed |
| 3 | `src/lens.c:1422` | `PROP_SHUTTER_AUTO` re-sync | S | fixed (analysis) |
| 4 | `src/menu.c:1308` | composite submenu removal on unload | S-M | fixed |
| 5 | `src/ml-cbr.c:229` | CBR unregister loop / empty record | S | fixed |
| 6 | `src/tcc-glue.c:37` | script task never exits | S-M | fixed |
| 7 | `src/imath.c:33` | `log2f` in `log_length` | S | fixed |
| 8 | `src/lens.c:414` | shutter display decimals | S | fixed |
| 9 | `src/menu.c:1160` | placeholder vs menu customization | S-M | fixed (analysis) |
| 10 | `src/lvinfo.c:172` | float spacing in lvinfo layout | S | fixed |
| 11 | `src/raw.c:1448` | black-level consistency check | S | fixed |
| 12 | `src/console.c:245` | Canon drawing over the console | S-M | fixed |
| 13 | `src/patch.c:183` | patch conflict detection | M | fixed (analysis) |
| 14 | `src/patch.c:641` | matrix patch value comparison | S | fixed |
| 15 | `src/menu.c:400` | dynamic module menu entries | M | open (larger refactor) |
| 16 | `src/patch.c:940` | ROM hook long jump / trampoline | M-L | open (larger change) |
| 17 | `src/focus.c:5` | reliable focus-completion signal | M | open (needs hardware) |
| 18 | `src/mem.c:1670` | read free stack memory from DryOS | M-L | fixed (VxWorks TCB) |

## Progress 2026-11-26

Build: `make 450D` clean after the first pass.  No non-ASCII added.

Line numbers in this file are from the initial analysis snapshot; the markers
for fixed items no longer exist in the source.

Raw DR status: after the `MEM` read fix, the 2026-11-26 hardware log shows
`buf=108088ac`, `r4=450003`, `r8=0` at `RAW_LV_EDMAC` (channel 5,
`base=c0f04500`).  Channel 5 has that buffer address but `state=0` and
`size_b=0`, so `raw_lv_get_resolution()` fails with
`size error (r4=450003 r8=0)`.  `lv_save_raw(1)` returns 0.  The quality gate
now reads `PROP_PIC_QUALITY2` (0x30), where the 450D stores the RAW bits
(`0x03060000` RAW, `0x03070000` RAW+JPEG), not `pic_quality` (0x2F, which only
remembers the JPEG size; the earlier `qual=3010000` was 0x2F).  The worker logs
`q2`/`q3`, `sn/sb/sa` per EDMAC channel and retries once after 200 ms.  Root
cause of the earlier all-zero readings: `platform/450D.110/dummy.c` defines
`shamem_read()` as `return 0`, so `src/raw.c`/`src/edmac.c` now use direct
`MEM` on the 450D (`RAW_REG_READ`/`EDMAC_READ`).

Follow-up ROM investigation closed the remaining question: `lv_save_raw` is a
parameter notifier, not a stream switch.  Its setter (`0xFFAC1418`) calls two
`mov pc, lr` stubs and writes two flags (`0x7EE4`/`0x7EE8`) that no code reads;
the event it posts is delivered to an LVState getter only.  No EDMAC channel is
armed.  The stale channel-5 descriptor (`buf=108088ac`, `sn=450003`, `sb=0`,
`state=0`) is the normal result, not a bug in the port.  Details and addresses:
`../LV_RAW_CAPTURE.md`.  Item 1 therefore stays enabled with manual/offline
values; `Measure now` is diagnostic only.

Resolved (source changed):

- 1: compiled five-stop table replaced with the 2026-11-26 CR2 measurement
  (`1064, 1059, 1046, 1019, 974`); kept the 13 exact per-1/3-stop overrides
  (`raw.dr.100`..`raw.dr.1600`) and `Debug -> Raw DR`.  `Measure now` reads
  the fixed ISO directly from `PROP_ISO` (the cached `lens_info` value is not
  reliable in LV), requests raw LV itself (in a worker), scans the EDMAC
  channels and stores a value for the current ISO.  Auto ISO is refused.
  Failures are summarized in the menu and logged as `[RAW]` lines to the ML
  trace (and optionally BOOT.LOG).  On this body the request never arms a raw
  channel, so the menu entries and offline CR2 values are the supported route.
- 2: `shutter > 13` -> `shutter >= SHUTTER_30s`; 30 s is raw 16 in the 450D Tv
  table, and slower requests are clamped by `prop_set_rawshutter_approx()`.
- 3: the TODO was replaced by the reason the mirror is needed in Av/P/auto
  (`PROP_SHUTTER` is not updated there) and why the >3 threshold exists.
- 4: `menu_unlink_submenu()` now recurses into nested submenus before clearing.
- 5: `ml_unregister_cbr()` walks the whole list (saves `next` before
  unlinking) and releases an empty record.
- 7: `log_length()` is integer-only (Q12 approximation; max error 0.01 EV
  against `log2f` over 1..2000000).
- 8: shutter display prints 0, 1 or 2 decimals as needed instead of always
  two.
- 9: TODO replaced by a note: `placeholder_copy()` already preserves
  star/hide/jhide; the hidden stale entry is intentional.
- 10: Bresenham integer spacing; within 1 px of the old float layout in the
  test cases.
- 11: top-bar black samples must now agree within 2 sigma, mirroring the
  left-bar path.
- 13: the TODO was obsolete: `patch_memory_work()` already rejects duplicate
  addresses and an old-value mismatch; the comment now says so.
- 14: matrix patches also reject overlapping element addresses, not only equal
  base addresses.

Still open or awaiting data, and why:

- 15: dynamic module menu entries; larger refactor of the placeholder pool.
- 16: core trampoline for out-of-range ROM hooks; modules already work around
  it, so this is a separate change.
- 17: needs a reliable focus-completion signal; the 450D path is already
  open-loop in `lens.c`.

---

## 1. [x] `src/raw.c:412` - 450D dynamic-range table

Comment: `// TODO: FIXME: correct values` (removed).

The `#ifdef CONFIG_450D` table was a verbatim copy of the 40D table and had
eight entries even though this body accepts ISO 100..1600.  It feeds
`get_dxo_dynamic_range()`, which is called from the `CONFIG_RAW_LIVEVIEW` path
and exported to `ettr`/`dual_iso` through `450D_110.sym`.  On this body those
consumers are inactive: `dual_iso` has no 450D CMOS table, ETTR needs
`FEATURE_RAW_HISTOGRAM` and raw LV, and the raw overlays are disabled.  The
table still matters to any code that calls the exported function.

Fix (measured values in tree):

- the compiled five-stop table is replaced with the 2026-11-26 CR2
  measurement `{1064, 1059, 1046, 1019, 974}` for ISO 100/200/400/800/1600;
- per-ISO overrides still take priority, stored for the 13 values in
  `canon_450d_iso_raw` (lens.c): config `raw.dr.100`, `.125`, `.160`,
  `.200`, `.250`, `.320`, `.400`, `.500`, `.640`, `.800`, `.1000`, `.1250`,
  `.1600` (EV x100, 0 = compiled value);
- `get_dxo_dynamic_range()` uses an exact 1/3-stop value when present,
  otherwise the whole-stop value with the existing correction, otherwise the
  compiled curve;
- the eight 1/3-stop ISOs are approximated by the nearest whole stop and that
  correction; exact values can be entered in their own `raw.dr.*` slots;
- `Debug -> Raw DR` has `Measure now` plus one editable entry per valid ISO.

`Measure now` runs in a worker task (`run_in_separate_task`): it reads the
fixed ISO directly from `PROP_ISO` (`lens_get_raw_iso_450d`; the cached
`lens_info.raw_iso` can be 0 in LiveView when Canon's LV AE owns
`CONTROL_BV`), requests raw LV itself if no module has it, waits 3 frames,
marks the raw parameters dirty, re-reads the black level, and stores a value
for the exact ISO.  Auto ISO is refused.  **On the 450D this cannot succeed**:
the firmware has no LV raw consumer, so no EDMAC channel is armed (see
`../LV_RAW_CAPTURE.md`).  It is kept as a diagnostic; the supported sources are
the editable per-ISO entries and offline CR2 measurement.

Failures appear in the `Measure now` menu line and are written as `[RAW]`
lines to the dedicated ML trace (`Debug -> DebugMsg Log` must be enabled;
save with `Debug -> Dump ML trace` to `ML/LOGS/ml_trace.log`, or read
`ML/LOGS/ml_trace_live.log`) and to `BOOT.LOG` when `Debug -> Boot log` is on.
The failure path logs the `lv_save_raw(1)` return value, the `RAW_LV_EDMAC`
state and a scan of EDMAC channels 0..15.  The named steps are `start
LiveView first`, `set a fixed ISO (Auto ISO)`, `cannot read PROP_ISO`,
`raw LV request failed`, `raw params not ready`, `no ISO slot`; raw-parameter
failures add `buffer null (reg=...)`, `size error (r4=... r8=...)`,
`size WxH (r4=... r8=...)`, `black level failed` or `black stdev 0`.

Verify:

- boot with no `raw.dr.*` overrides and confirm the compiled five-stop table is
  in use (the menu entries show `fallback`);
- enter 1064 for ISO 100 and confirm it overrides the compiled value; set it
  back to 0 and confirm the compiled value returns;
- optional exact values: measure an intermediate ISO with
  `../lv_raw_dr_measure.py` and enter it in its own slot;
- in M with Auto ISO, confirm the clear `set a fixed ISO (Auto ISO)` message;
- `Measure now` should fail with `raw params not ready` / `black stdev 0` and
  must not hang or leak the raw-LV request.

## 2. [x] `src/lens.c:2899` - raw shutter lower bound

Comment: `/* fixme: check why 13 and not 16 */`.

`hdr_set_rawshutter()` tests `shutter > 13` to decide whether a value is in
range.  `FEATURE_HDR_BRACKETING` is enabled here, and the function is also used
by shutter lock.

Impact: the long-exposure limit can be reported three raw units early, so a
bracket may stop before 30 s or report "limit reached" spuriously.

Fix: confirm the slowest raw Tv code for this firmware (the bulb value and the
30 s value) and use the correct bound, or document why 13 is right.

Verify: HDR bracket in M mode with 1/3-stop steps across the long end; the
bracket reaches 30 s and then stops with the expected warning.

## 3. [x] `src/lens.c:1422` - `PROP_SHUTTER_AUTO` re-sync

Comment: `/* todo: double-check if it's still needed */`.

The handler copies `buf[0]` into `lens_info.raw_shutter` when the difference is
greater than 3.  In Av/P/auto this is what keeps the ML display in sync,
because `PROP_SHUTTER` is not updated in those modes.

Fix: test with the branch removed in Av, Tv, P and Auto.  If it is still
needed, replace the TODO with a comment naming the modes it covers; otherwise
delete the block.

Verify: shutter shown in the ML status line tracks Canon in all four modes,
and does not jitter while metering.

## 4. [x] `src/menu.c:1308` - composite submenu removal

Comment: `/* fixme: won't work with composite submenus */`.

`menu_remove_entry()` unlinks one submenu found by name and clears its
`children`.  A module submenu that itself contains a submenu can leave a
dangling child or the wrong submenu.

Impact: unloading a module with nested submenus can leave a dead menu entry
until reboot.

Fix: walk `entry->children` recursively, or key the submenu by pointer
instead of by name.

Verify: load a module with a nested submenu, open it, unload the module, open
the menu again; no dangling entry and no crash.

## 5. [x] `src/ml-cbr.c:229` - CBR unregister loop

Comment: `//TODO: Possibile optimization: remove record if current->next is NULL`.

The code clears `current->next` before reading it, so after a first-node match
the loop stops; a second registration of the same callback on the same event
is not removed.  Empty records are also left allocated.

Impact: this port depends heavily on CBRs (PITFALLS 1.5), so module reloads can
accumulate stale callbacks.

Fix: save `next` before clearing the node, continue the walk, and free or
recycle the record when `record->first` becomes NULL.

Verify: register N callbacks on one event, unregister all N, confirm the count
reported is N and the event record is empty; repeat across module reloads.

## 6. [x] `src/tcc-glue.c:37` - script task exit

Comment: `// fixme: stop the task and exit cleanly` (removed).

`_tcc_exit()` is TCC's `exit()` hook, reached on unrecoverable TCC errors
(memory full, bad relocation, internal error) while `module.c` loads a `.mo`,
not on normal script completion.  The old handler spun in
`while(1) msleep(100)`, parking the module-loader task with the TCC state and
an FIO file handle still open.  It can also run from a menu task when the
script module loads `tcc.mo`.

Fix: guarded longjmp.

- `tcc-glue.c` keeps a jump target (`tcc_exit_jmp`); `_tcc_exit()` logs,
  closes any file TCC was reading, and `longjmp`s to the wrapper that armed
  it.  Without a guard it still parks the task, but every TCC call site is now
  guarded.
- `tcc_guard_new`/`_set_options`/`_add_file`/`_relocate`/`_add_symbol`
  (`tcc-glue.h`) each install a stack-local `jmp_buf` for one TCC call and
  return -1 (or NULL) on abort.  The target is cleared before returning, so a
  later `exit()` cannot jump into a dead frame.
- `module.c` uses them for state creation, symbol loading, `tcc_add_file` and
  both `tcc_relocate` calls.  An abort deletes the state, marks the enabled
  modules failed, releases the lock and returns to the module task instead of
  hanging it.  `module_load()` (used by the script module for `tcc.mo`) also
  returns NULL cleanly, so the script runner reports "Could not load TCC
  compiler." instead of freezing.

Verify: force a TCC abort (a module set that exhausts the heap, or a temporary
`tcc_error("test")` in the loader), boot and confirm `BOOT.LOG` shows
`tcc: exit N` followed by `load aborted: TCC aborted`, the Modules menu marks
the set failed, and the camera keeps running; no task is deleted.  Then load a
valid module set and confirm it still loads normally.

## 7. [x] `src/imath.c:33` - integer `log_length`

Comment: `/* todo: integer-only implementation? */`.

`log_length()` uses `log2f()`; the core has no FPU.  It is called per histogram
bin and per RGB channel (~768 calls/frame) whenever the log histogram is on.

Fix: implement `31 - __builtin_clz(v)` scaled by 100 (with a fractional
interpolation table if the smooth curve matters).

Verify: histogram log mode looks unchanged; `arm-none-eabi-objdump -d
imath.o` shows no soft-float helper and the log histogram has no visible
slowdown.

## 8. [x] `src/lens.c:414` - shutter display decimals

Comment: `/* todo: compute how many digits should be after the decimal point? */`.

The `else` branch always prints two decimals after the integer part.

Fix: derive the number of decimals from `digits`/the rounded value, or accept
two decimals and delete the comment.

Verify: `1/3.5`, `1/1.3`, `1/0.8` and `1/0.3` render as expected in the status
line and LV info.

## 9. [x] `src/menu.c:1160` - placeholder vs customization

Comment: `/* todo: check interference with menu customization */`.

`menu_update_placeholder()` reuses a placeholder entry when a module adds a
menu item.  Starred/hidden state and manual ordering can be attached to a
different entry than the one that ends up being reused.

Fix: preserve the customization flags when a placeholder is replaced, and test
adding a module after a custom order has been saved.

Verify: star/hide a module item, restart, load and unload the module; the
custom state survives and no duplicate entry appears.

## 10. [x] `src/lvinfo.c:172` - float spacing in lvinfo

Comment: `/* todo: use Bresenham algorithm to get rid of these floats */`.

`spacing_per_item` is a float in a status-line layout routine.

Fix: distribute the extra spacing with an integer accumulator (Bresenham).

Verify: status items stay centered and evenly spaced for 1..8 items; no
soft-float helper in `lvinfo.o`.

## 11. [x] `src/raw.c:1448` - black-level consistency check

Comment: `/* todo: consistency check */`.

The left-black-bar path validates both samples; the top-bar path does not.

Fix: compare `mean1`/`mean2` and `stdev1`/`stdev2` with the same tolerance used
on the left path and return failure if they disagree.

Verify: enable LV raw in photo mode, open `Debug -> Free Memory` and the raw
overlay; black level locks normally and no false "raw error" appears.

## 12. [x] `src/console.c:245` - Canon over the console

Comment: `/* fixme: prevent Canon code from drawing over the console (ugly) */`
(removed).

The console is enabled (`CONFIG_CONSOLE`, `console.o` is linked) and is used
by module errors and scripts.  It used to draw directly into the visible BMP
buffer and disable the front buffer, so Canon's own repaints still erased it.

Fix: the full console now follows the photo-mode window recipe
(`docs/PHOTO_MODE_WINDOWS.md`):

- the text page is rendered into the idle buffer and snapshotted into a
  `BMP_VRAM_SIZE` cache (86 KB on the 450D);
- the cache is copied to the current `bmp_vram_real()` every 20 ms, with
  `canon_gui_disable_front_buffer()` around the copy and `set_ml_palette()`
  afterwards;
- it re-renders only when the console text changed (at most every 100 ms) and
  re-reads the real buffer on every paint;
- it is active only in photo mode when Canon is idle (`!lv`, not playback,
  no menu, display on, not drawing to idle), and releases the front buffer
  when it deactivates;
- the 3-line menu console and the playback fallback keep the old direct path;
- the cache is allocated on demand (with a 64 KB malloc headroom check) and
  freed by the console task as soon as the full console deactivates (Canon
  menu, LV, playback, display off) or after `console_hide()`.

LiveView keeps the old direct path; the LV fast-repaint pattern is separate
(PITFALLS 3.20/3.21).  The photo-mode page is the one that was being erased by
Canon's normal-screen blits.

Verify: `../console_paint_test.lua` (the Lua module now builds for 450D;
enable it from `Scripts -> console_paint_test`, which creates
`console_paint_test.en`, then reboot).  Text stays readable for 30 s, Canon's
repaints do not erase it, no palette flicker, and `Debug -> Free Memory` shows
no leak after show/hide.  The temporary built-in repaint action was removed:
it printed every 100 ms and its direct top-line status draw made the page
blink.  Printing now leaves that one-line status to the tiny console only, so
the cached full page stays stable.  On VxWorks, Lua exposes `FOLDER_NUMBER`,
`FILE_NUMBER`, `CLUSTER_SIZE`, `FREE_SPACE` and `CARD_RECORD` instead of the
DryOS `CARD_SELECT`/`_A`/`_B`/`_C` names.

## 13. [x] `src/patch.c:183` - patch conflict detection

Comment: `/* todo: check for conflicts (@g3gg0?) */`.

`do_patch()` checks the cache slot and reads back the value, but does not keep
a registry of installed patches.

Impact: two features patching the same ROM address can silently overwrite each
other; only a read-back mismatch is caught.

Fix: add a small table of (address, original value, patched value, owner) and
refuse a conflicting patch with a clear error code and `last_error` text.

Verify: patch the same address twice from two callers; the second call returns
a conflict error and the first patch is untouched.

## 14. [x] `src/patch.c:641` - matrix patch value comparison

Comment: `/* todo: check matrices too */`.

The duplicate check for matrix patches compares only addresses, not values.

Fix: compare the new patch value with the stored one as well.

Verify: registering the same matrix patch with a different value is rejected;
with the same value it is idempotent.

## 15. [ ] `src/menu.c:400` - dynamic module menu entries

Comment: `/* todo: use dynamic entries, like in file_man */`.

`mod_menu_placeholders[]` is a fixed array of `MY_MENU_ENTRY`.

Impact: the module menu capacity and ordering depend on this static pool; this
port is module-heavy.

Fix: allocate module menu entries on demand as `file_man` does, and release
them in `menu_remove_entry()`.

Verify: load a large module set (20+ items), check ordering, unload and reload;
`_bss_end` does not grow.

## 16. [ ] `src/patch.c:940` - ROM hook long jump

Comment: `/* fixme: use long jumps? */`.

`patch_hook_function()` installs a `B` from the ROM address to a hook in ML
memory.  ML core is reachable through the 32-bit PC wrap from this ROM, but a
module loaded high (`0x17xxxxxx`) is not.  PITFALLS 15.5 documents the crash.

Impact: a module that patches ROM while loaded high jumps into the middle of a
firmware function.  Modules currently work around it with their own trampoline.

Fix: in core, check reachability and, when needed, build the two-instruction
trampoline (`ldr pc, [pc, #-4]` plus the 32-bit address) in reachable memory,
then `clean_d_cache()`.  Free it only after unpatching.

Verify: load a module high, install the hook, run a LiveView session; the trace
shows the trampoline address and no stray execution.  Repeat with a small
module set to confirm the direct path is unchanged.

## 17. [ ] `src/focus.c:5` - reliable focus-completion signal

Comment: `\todo Figure out how to really tell if a focus event is over`.
`PROP_LV_FOCUS_DONE` is not a reliable "safe to send the next command" signal.

The 450D already handles this in `lens.c:604-627`: under `#ifdef CONFIG_450D`
it sends `prop_request_change_lens_drive_450d()` and waits an open-loop settle
delay.

Fix: either (a) find a per-model completion signal and make the generic path
wait on it, or (b) rescope the TODO to "the 450D uses open-loop; do not enable
the generic wait here" and document the delay bounds.

Verify: focus stacking with 10+ steps in LV; no lost steps, no queue overflow,
no freeze on repeat runs.

## 18. [x] `src/mem.c:1670` - free stack memory

Comment: `/* fixme: find a way to read the free stack memory from DryOS */`
(removed).

The old workaround created trial tasks (`stack_size_crit`) and binary-searched
for the largest stack a new task could allocate.  It disturbed the system and
the figure was still an estimate.

Fix (VxWorks/450D):

- the VxWorks TCB already carries the stack-fill high-water mark.
  `meminfo_display()` now calls `get_task_info(0, info)` (the same query
  `src/tasks.c` uses) and reads `info[10]` (stack size) and `info[13]` (free
  bytes left at the 0xEE fill).  The Free Memory entry is now `stack free`
  and shows the current task's free/total stack, with the task name in the
  help line.
- the stack trial (`max_stack_ack`, `stack_size_crit`, the `bin_search` call)
  is compiled out on VxWorks.  The shoot/SRM measurements still use
  `guess_free_mem_task`.
- DryOS keeps the old trial because it has no equivalent TCB query.

Verify: open `Debug -> Free Memory -> stack free`; the value should agree with
the same task's stack percentage in `Debug -> Tasks` (both use
`get_task_info`), and no `stack_try` task should appear in the task list while
the menu is open.  A DryOS build must still show the old `stack space` item.

Note: the menu now reports the current task's free stack, not the largest
stack a new task could allocate.  The latter was only a measurement; the
AllocateMemory pool entry still shows its `Max region` for sizing.

---

## Already handled on this port (do not "fix" these)

- `src/menu.c:2306` - help-line squeezing: the 450D branch truncates instead.
- `src/shoot.c:3238` - `PROP_SHUTTER_AUTO` request: 450D uses
  `lens_set_bulb_shutter_450d()`.
- `src/shoot.c:1790` - guarded by `#ifndef CONFIG_450D`.
- `src/screenshot.c:64,334` - HDMI note: no HDMI on this body.
- `src/debug.c:95` - card LED values: `CONFIG_7D` only.
- `src/flexinfo.c:1963,2025` - `FEATURE_FLEXINFO` is undefined here.
