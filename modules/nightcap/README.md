# nightcap

Cap the shutter time of an **Av + Auto ISO** timelapse on the 450D.

The 450D has no usable AE meter property in M mode, but Av + Auto ISO meters
normally. `nightcap` watches the Av exposure and, when the shutter would become
too long, switches to M at the configured cap and computes the ISO needed to
keep the same exposure. It can optionally open the aperture before raising ISO.

## Menu

**Shoot -> Intervalometer -> Night cap**

- **Night cap** - SET opens the submenu
  - **Enabled** - enable/disable
  - **Max shutter** - longest allowed shutter; SET opens a dialog with the
    Canon 450D Tv list (1/4000 ... 30"), default 5"
  - **Auto aperture** - open the aperture at night before raising ISO
  - **Remeter every** - in M, check Av metering every N shots (0 = off)
  - **Log** - write NIGHTCAP.LOG on the card (default ON)

## How it works

It runs from `CBR_INTERVALOMETER`, after each interval shot:

1. In **Av**, read the exposure Canon used (`PROP_SHUTTER_AUTO`,
   `PROP_ISO_AUTO`, `raw_aperture`). If Auto ISO is not cached yet, press the
   fake half-shutter and read the meter fresh.
2. If the shutter is at or below the cap, leave the camera in Av.
3. If it is above the cap:
   - compute the scene EV from the Av exposure;
   - switch to **M**;
   - set the shutter to the cap;
   - choose ISO to keep the same EV (up to ISO 1600);
   - if **Auto aperture** is on, open the aperture first.
4. In **M**, keep the settings for the next shots. Every **Remeter every**
   shots, switch briefly to Av, half-press, read the new meter values, and
   either stay in M or return to Av.

If the Auto ISO value cannot be read even after the half-shutter press, the
module still caps the shutter and assumes ISO 1600, because a dark Av shot
that exceeded the cap has almost certainly maxed Auto ISO already.

The actual next shot is taken by the normal intervalometer after the module
returns.

## Log

`<card>:/ML/LOGS/NIGHTCAP.LOG`

Useful lines:

```text
Av shot: tv=... av=... iso=... cap=...
meter: props tv=... iso=... iso_auto=... lens tv=... iso=... auto=...
meter: ta=... ia=...
decide: over cap (... > ...); switching to M
set M: target tv=... av=... iso=... ev=...
decide: below cap (... <= ...); back to Av
decide: ISO unknown; capping with assumed ISO 1600
```

## Caveats

- The first shot is taken with the current Av settings. If it is already very
  dark, that first exposure can be long; the adaptive interval handles it.
- The module changes the shooting mode. `set_shooting_mode()` was fixed to use
  the direct 450D property path and to keep the intervalometer running.
- If the meter does not update after the fake half-shutter (`hs=0` in the log),
  the module falls back to capping at ISO 1600. The remeter step stays in M.
- The **Max shutter** dialog lists the core 450D Tv values using Canon's
  1/3-stop labels (30"...1/4000). The raw values still come from the core
  table; the labels are module-local because the core formatter repeats a few
  entries.
- `Auto aperture` changes the depth of field. Leave it off if you need a fixed
  aperture.
- The 450D maximum ISO is 1600. Beyond that the image will underexpose.
- This is an investigation module; test with a short interval and watch the
  log before leaving it unattended.
