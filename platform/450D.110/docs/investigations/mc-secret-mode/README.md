# 450D `[MC] Enter Secret mode !!!`

Investigation of the string at `0xFF817320` in `ROM1.BIN` (450D 1.1.0).

Status: **statically resolved; never observed at runtime.**  The string is
Canon code, not Magic Lantern.  It is a dormant/hidden branch in the
MainCtrl event handler, reachable from the MPU event stream.

## Where it is

- String: `"\n\n\n[MC] Enter Secret mode !!!\n\n\n"`
- Virtual address: `0xFF817320`
- File offset in `ROM1.BIN`: `0x17320`
- Length: 32 characters + NUL

It is a data island between the end of one MainCtrl function and the start
of the next (`0xFF817344`), so it is easy to miss in a string dump.

The string is referenced by a literal at `0xFF817494` and printed at
`0xFF8173F0`:

```asm
ff8173e4  mov   r0, #0
ff8173e8  mov   r1, #6
ff8173ec  ldr   r2, [pc, #160]   ; 0xff817494 -> 0xff817320
ff8173f0  bl    0xffd07654       ; DryosDebugMsg(0, 6, string)
```

## The function

`0xFF817344` is the MainCtrl type-1 event handler.  It receives
`r0 = event code` and `r1 = value`.  The module name comes from the
assertion string `../MainFirmware/MainCtrl.c` at `0xFF8135BC`:

```text
0xFF817344  push {r4,r5,r6,lr}
            r6 = event code
            r4 = value
```

It reacts to six codes:

| Code | Action |
|---|---|
| `0x1E` (30) | sets `[0x1CAC] = 1` |
| `0x1C` (28) | sets `[0x1C9C] = value` |
| `0x05` (5)  | sets `[0x1CA0] = value` |
| `0x11` (17) | updates `[0x1CA4]`, calls `ForceDisableDisplay` |
| `0x12` (18) | updates `[0x1CA8]`, calls `ForceDisableDisplay` |
| `0x13` (19) | with value 1, calls `ForceDisableDisplay(1)` |

After every event it re-checks the secret condition:

```c
if (id == 0x1E) armed = 1;
if (id == 0x1C) gate_value = value;
if (id == 0x05) gate_confirm = value;

if (armed && gate_value == 15 && gate_confirm == 1)
{
    ((void (*)(void))0xFFAB5BC4)();          // [0x56E8] = 1
    ((void (*)(int))0xFFBE0498)(0xB2);       // [0x2D7B0] = 0xB2
    ((void (*)(void))0xFFBE04A8)();          // [0xA2D8] = 1
    ((void (*)(int,int,int,int))0xFFC3AEA4)(4, 6, 1, 2);
    DryosDebugMsg(0, 6, "\n\n\n[MC] Enter Secret mode !!!\n\n\n");
}
```

The three gate variables are referenced only by this function.  There are no
other literal references to `0x1C9C`, `0x1CA0` or `0x1CAC` in the ROM.

Consequences:

- The order of the three events is flexible.  `0x1E` must have been seen at
  least once; the last event that completes `0x1C == 15` and `0x05 == 1`
  triggers the branch.
- It stays armed afterwards.  While `[0x1C9C] == 15` and `[0x1CA0] == 1`,
  **every** later MainCtrl type-1 event re-runs the capture setup and the
  intercom send.  A normal `0x05` release (value 0) disarms it.
- This is not a one-shot menu entry; it is a level-triggered debug branch.

## How the events arrive

The path is:

```text
MPU / SIO3 packet
    packet[1] == 6
        -> 0xFFC3ACE0  (SIO RX packet dispatcher)
        -> [0xD9F0] = 0xFF813B4C  (post MainCtrl type-1 message)
        -> MainCtrl queue 0x12170, type 1
        -> 0xFF813444  (MainCtrl dispatcher)
        -> 0xFF8172AC  (pre-hook)
        -> 0xFF817344  (this handler)
```

Details:

- The MainCtrl queue is `MainMessQueue`, a ring at `0x12170` with 16-byte
  entries (the index at `0x1C24` wraps modulo 33).  The dispatcher logs
  `[MC] M:%d,ID:%X(%d)` at `0xFF813430`.
- Type 1 is posted by `0xFF813B4C` with `(event, 0, value)`.
- `0xFF813B4C` is registered at `[0xD9F0]` by `0xFF813A20`, called during
  startup at `0xFF811DA4`.
- The intercom itself is initialised at `0xFF811B08` via `InitializeIntercom`
  (`0xFFC3AE8C`), MPU control base `0xC0220098`, IRQ `0x52`, driver buffer
  `0xC0203034`, RX handler `0xFFC3ACE0`.  The SIO3 data port used by the
  QEMU model is `0xC0820300`.
- For a type-6 packet, the dispatcher calls
  `[0xD9F0](packet[2], packet[3])`.  So the secret gate is fed by the same
  two bytes as the normal MPU event stream.

### These are MPU event/button codes

The type-1 pre-hook `0xFF8172AC` loads `[0x1C84]` and calls it.  The BIND
module sets `[0x1C84] = 0xFF81594C` at `0xFF815764`, i.e. it installs
`bindReceiveSwitch` as that hook.  Therefore every MainCtrl type-1 message
is also passed to `bindReceiveSwitch`.

`bindReceiveSwitch` switches on the same 0..30 code space and maps codes to
GUI events.  For the 450D:

- `0x05` maps to GUI event 14/15, i.e. **Q / DIRECT PRINT** press/release
  (`BGMT_PRESS_DIRECT_PRINT`, `0x0E` in `platform/450D.110/gui.h`).
- `0x1E` maps to GUI event 60.  It is a valid 450D MPU event, but the ML
  port does not give event 60 a `BGMT_*` name.
- `0x1C` falls through to `bindReceiveSwitch`'s default path
  (`[BIND] bindReceiveSwitch : Ignore`); it is not a normal 450D BIND
  button.  It may be a reserved model-specific event or a non-button status
  event.

So the trigger is a hidden **MPU event/button sequence**, not an ML command
and not part of the JPEG/playback pipeline.  The exact physical controls for
`0x1C` and `0x1E` remain unidentified; on the 450D `0x1C` is not in the
normal BIND table.

## What the branch does

- `0xFFAB5BC4` sets `[0x56E8] = 1`.  This is in the Capture/CaptureImage
  code; the paired `0xFFAB5BD8` clears it, and `0xFFAB5F70` returns 0/2
  based on it.  It is a capture-mode/release-path flag.
- `0xFFBE0498(0xB2)` stores the halfword `0xB2` at `0x2D7B0`, a
  CaptureImagePass parameter.
- `0xFFBE04A8` sets the capture-pass flag at `0xA2D8`.
- `0xFFC3AEA4(4, 6, 1, 2)` builds and sends the intercom frame
  `05 04 06 02 00` through the SIO driver (`0xFFC3B988`).

The same intercom command (`type 4, id 6, payload 2`) is also sent during
the startup event handler at `0xFF81222C`, so that part is not unique to
this branch.

The overall effect is a capture/electronic-shutter setup plus a message to
the MPU, with a debug print.  It is consistent with a development or
factory test path, not with a user-visible menu.

## Is it reachable in normal use?

- The MainCtrl type-1 handler is installed unconditionally at startup.
- The only producer is the MPU/SIO3 event stream.  There is **no in-ROM
  caller** that sends `0x1E`, `0x1C = 15` and `0x05 = 1`; those bytes must
  come from the MPU.
- No `Secret mode` line appears in any captured 450D log
  (`work/log000.log`, `work/ROMJPEG.LOG`), so it did not fire during the
  tests done so far.
- It is not linked to the JPEG probe, playback, or the `picojpeg2` modules.

It is best classified as a **hidden development/factory button sequence**
that survives in the retail ROM.  A service tool or a deliberate button
combination reported by the MPU could trigger it; ordinary shooting and
playback do not.

### A likely reading: Q at power-on

The gate has the shape of a boot handshake:

- `0x1E` arms the branch (any value).
- `0x1C` supplies a fixed code; `15` is the only accepted value.
- `0x05` is the Q / DIRECT PRINT button on the 450D, and `1` is its press
  state.

If the MPU sends `0x1E` and `0x1C = 15` during startup, the branch would be
armed before the user touches anything, and the first Q press would enter it.
That would make it a "hold Q (or press Q at the right moment) while powering
on" service/debug entry.  This is a hypothesis: there is no 450D MPU startup
trace in the tree, and `0x1C`/`0x1E` are not named in the 450D BIND table.
It is also possible that `0x1C` is a non-button status event and the combo
is not physically reachable.

## Testing it deliberately

The branch can be exercised without the MPU by calling the handler directly:

```c
((void (*)(int, int))0xFF817344)(0x1E, 1);
((void (*)(int, int))0xFF817344)(0x1C, 15);
((void (*)(int, int))0xFF817344)(0x05, 1);
```

or by feeding synthetic packets to `0xFFC3ACE0`:

```text
04 06 1E 01
04 06 1C 0F
04 06 05 01
```

Note: this executes the capture setup, sends an intercom command and leaves
the branch armed.  It has not been tried on hardware.  If it is ever tried,
it should be a hidden probe action with a log line written before the call,
and the camera should be power-cycled afterwards.  Do not add it to a
production module.

## Reproduce the analysis

```sh
cd /home/$HOME/work
python3 - <<'EOF'
import re
d = open('ROM1.BIN','rb').read(8*1024*1024)
for m in re.finditer(rb'Enter Secret mode', d):
    print(hex(0xFF800000 + m.start() - 3))   # 3 leading newlines
EOF
```

Then disassemble the region:

```sh
arm-none-eabi-objdump -D -b binary -m arm \
  --adjust-vma=0xFF800000 \
  --start-address=0xFF817344 --stop-address=0xFF8173F4 ROM1.BIN
```
