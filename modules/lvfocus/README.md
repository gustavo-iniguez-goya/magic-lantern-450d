LV focus peaking
================

LiveView focus peaking for the 450D, using the LiveView JPEG stream.

The 450D's YUV LV buffers and the BMP overlay are not reliable image sources;
the JPEG buffer exposed at `MEM(0x8304)`/`MEM(0x8308)` is the live image.  This
module copies that JPEG, decodes a reduced luma plane and draws sparse edge
blocks into the 4-bit BMP overlay.

Menu: **Focus -> LV Focus Peaking**

Options:

* **Enable** - turn peaking on/off.
* **Status** - decoded size, edges, focus score or last error.
* **Sensitivity** - lower values show more edges.
* **Sharpness** - reject blurred edges; higher shows only sharper edges.
* **Color** - red / green / blue / cyan / magenta / yellow.
* **Rate** - 100 / 200 / 500 ms decode interval.
* **Decode** - `Fast (1/8)` (default) or `Detail (1/4, slow)`.
* **ROI** - full frame or centre 50%.
* **Show status** - draw the status text and focus bar.
* **Beep on focus** - beep and blink the info LED when entering the green zone.

Decode modes:

* `Fast (1/8)` is the production LiveView decoder and the default.
* `Detail (1/4)` uses the picojpeg2 true 1/4 luma path (`reduce=2`) and is
  slower; it falls back to Fast only if a decode exceeds 6 s.

The edge gate rejects blurred edges by comparing the Laplacian `L` with the
slope `G = |right-left| + |down-up|`: `L * 256 >= s_min * (G + 8)`, where
`s_min = 20 + Sharpness * 2`.  A sharp step has a high ratio; a blurred ramp
has a low ratio.  `[LVF]` logs `smin=` and `elig=` for tuning.

The module is picojpeg-only.  The ROM hardware decoder returns success but
writes no output while LiveView is active, and the fixed LV YUV buffers are
static.  Fast decode takes 2.2-4.3 s for the current ~250 KB LV JPEG, so the
overlay updates about every 2.5 s; the draw task keeps the last mask visible.

Requires LiveView.  The core `FEATURE_FOCUS_PEAK` path is not usable on this
port; see `platform/450D.110/docs/PITFALLS.md` section 3.18.
