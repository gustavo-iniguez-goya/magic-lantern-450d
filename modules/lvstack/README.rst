Live stack
==========

LiveView running-average prototype for the Canon EOS 450D.

The module polls the LiveView JPEG buffer (``MEM(0x8304)`` size,
``MEM(0x8308)`` pointer) about every 50 ms and copies it into a **320 KB
stable buffer**.  The LiveView JPEG can be ~254 KB on a detailed scene.
picojpeg then decodes the copy with ``reduce=1`` (1/8-scale DC, about
106x70 for 848x560).  Full IDCT took about 2 s on this camera; DC decode is
still about **1 s** on a detailed 130 KB frame, so the heatmap itself updates
roughly every 1.5 s.  Direct decode from Canon's buffer was unusable: the JPEG
changed under the decoder and produced ``PJPG_DECODE_ERROR`` and, occasionally,
white/green garbage.

The first accepted frame must pass the size/pointer re-read, the SOI/EOI check
and a full JPEG decode.  A second full-buffer comparison against Canon's buffer
was removed: it is a cache-coherence race, not a torn-frame check.
``clean_d_cache()`` is clean+invalidate, but Canon invalidates the cache again
during the 5-20 ms copy, so the comparison re-reads changed bytes.  Measured on
hardware it passed only under about 110 KB and rejected **every** frame at
Canon quality (190-198 KB), so the overlay never appeared.  Later frames were
never compared anyway; the EMA dilutes an occasional torn sample.

The copy reads both sides through **cacheable aliases** after
``clean_d_cache()``.  Reading the raw uncacheable Canon buffer made the copy
take 25-140 ms, longer than the LV frame interval; the cacheable path is about
3 ms.

The finished image is rendered into one of **two 86 KB image caches**; the
decode task flips the front/back pointers when the render is complete, so the
render never takes the BMP lock.  A separate **draw task repaints the front
cache into the current real BMP buffer every 20 ms**, the same pattern used by
the LiveView ML menu and by ``lvfocus``.  Using the idle
BMP buffer as the cache was worse: Canon overwrote it and the LV showed
through every 100-500 ms.  There is no on-screen status text; use the menu
``Status`` row.  The live view becomes a slowly-improving "long exposure"
while you frame faint objects.

The draw task respects ML's global draw.  The overlay only appears when
**Global Draw** is set to **LiveView** (or **ON, all modes**) and Canon's
LiveView info display is off (press **INFO**); ``get_global_draw()`` returns 0
otherwise and nothing is painted.  The menu shows a warning in that case, and
the log prints ``gd=``/``gdset=``/``lvdisp=`` plus a one-shot
``draw gate blocked <n>`` line naming the first false term.

The overlay used to show Canon's LiveView image for about 350 ms once per
second.  That was not Canon: the upscale loop held the BMP lock for that long
because it divided per pixel, and at ``-Os`` each division is a call to
``__aeabi_idiv`` (172,800 per frame).  Precomputing the index maps removed
every division from the loop; the longest paint-to-paint gap fell from
334-417 ms to 67-103 ms and the flicker disappeared.  Do not reintroduce a
division inside a per-pixel loop; see PITFALLS 3.21.

It deliberately does not patch the ROM JPEG hook, so it can coexist with
``mj_rec``; running both at once is still CPU-heavy and not recommended.

Menu: **Movie -> Live stack**

* ``Status`` - running state, frame count and decode rate.
* ``Start`` - start the average.  Close the ML menu to begin.
* ``Stop`` - restore the normal LiveView.
* ``Frames`` - averaging window: 8, 16, 32 (default), 64 or 128.
* ``Display`` - ``Gray`` (7 levels) or ``Heat`` (false colour).
* ``Boost`` - 1x, 2x or 4x brightness for faint nebulae.
* ``Log`` - ``Off`` / ``On``.  Default **Off**.  When enabled writes
  ``B:/LVSTACK.LOG`` with start/stop/allocation, a 1 Hz status line (size,
  source pointer, copy/decode time, frames, drops, errors,
  `shown`/`idle`/BMP pointer, memory, and the draw-gate state ``gd``,
  ``gdset``, ``disp``, ``pm``, ``qr``, ``rdy``, ``dalive``, ``lvdisp``,
  ``real``), the first successful frame with min/max/avg luma, and
  bad-JPEG/torn/decode errors plus one ``draw gate blocked`` line per Start.
  Card I/O in the worker can itself slow the
  stack, so keep it off for normal use.

What to expect
--------------

The LiveView exposure is short (roughly 1/30 s) and is not changed by this
module.  Averaging N frames improves the signal-to-noise ratio by about
sqrt(N), which is roughly equivalent to N/30 seconds of integration:

* 32 frames (~1 s equivalent) cleans up the Milky Way and bright nebulae;
* 128 frames (~4 s) shows more, but faint galaxies and quasars remain out of
  reach.

The display is posterized: the 450D's BMP overlay is 4-bit (16 colours) and
effectively 720x240.  ``Heat`` is often easier to read than ``Gray`` for very
faint structure.

Use **M mode with a fixed exposure and manual white balance**.  If Canon
changes the LiveView exposure or gain while the average is running, the stack
will drift or ghost.

Limitations
-----------

* No star alignment yet.  Use a tripod; field rotation limits long stacks.
* No colour and no saved output.  This is a framing aid.
* The DC image is coarse (about 106x70, upscaled) and updates about every
  1.5 s on detailed scenes because the DC decode still takes ~1 s.
* The camera's LV exposure/gain still determines how much light is collected;
  stacking only removes noise.
* The JPEG copy buffer is 320 KB (`srm_malloc`, falling back to
  `fio_malloc`) and the two image caches are 86 KB each (`malloc`); the
  accumulator is about 20 KB.  The copy and accumulator are freed on Stop/LV
  exit; the image caches are kept until deinit.
* The 450D does **not** provide a **Kill Canon GUI** menu: `CONFIG_KILL_FLICKER`
  is not defined on this port (PITFALLS 3.8).  Do not hold `0x4D9C`/`0x4DA4`.
  It is not needed - see the flicker note above.  Tested and ineffective
  before the real cause was found:
  - 10 ms vs 20 ms repaint made no visible difference;
  - writing the image to **both** real BMP buffers made no improvement and
    sometimes looked worse, so only the current buffer is painted;
  - writing the overlay through the cacheable alias of the BMP buffer was no
    faster than the plain uncacheable copy.
* Polling reads the same LV JPEG buffer as ``mj_rec``.  Do not run both at the
  same time unless you accept the extra CPU load; the stack will still work.
* Exiting LiveView stops and frees the stack automatically.  This is
  deliberate: writing the BMP overlay during Canon's LV teardown could leave a
  black/frozen screen.
* The log performs card I/O from the worker task.  Keep it off for normal use;
  a slow card write can visibly reduce the update rate.

:Author: Gustavo Iñiguez Goya
:License: GPL
:Summary: LiveView running average for framing faint objects.
