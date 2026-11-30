#!/usr/bin/env python3
"""Measure ML-style dynamic range from 16-bit raw frames.

This reproduces the number Magic Lantern stores in `raw.dr.<iso>`:

    DR(EV x100) = round((log2(white - black) - log2(sigma)) * 100)

where `black` is the mean optical-black/dark level, `sigma` is the temporal
read noise (standard deviation of a dark frame, in raw DN), and `white` is the
saturation level of the sensor.

Input is a 16-bit binary PGM (P5), the format written by:

    dcraw -E -4 DSC_0001.CR2        # -> DSC_0001.pgm

or exported by RawDigger.  No Python packages are needed.

Typical use (Canon EOS 450D, 13 supported ISOs):

    # one ISO
    python3 lv_raw_dr_measure.py --iso 100 --dark dark_iso100.pgm \
        --white white_iso100.pgm

    # all ISOs, names such as dark_iso100.pgm / white_iso100.pgm
    python3 lv_raw_dr_measure.py --dark 'dark_iso*.pgm' --white 'white_iso*.pgm'

    # dark frame only, sensor white level from the CR2 / RawDigger
    python3 lv_raw_dr_measure.py --iso 100 --dark dark_iso100.pgm \
        --white-level 15500

Output can be pasted into ML/SETTINGS/magic.cfg with --cfg.

See LV_RAW_CAPTURE.md for the capture procedure.
"""

import argparse
import array
import glob
import math
import os
import re
import sys


def read_pgm(path):
    """Read a binary P5 PGM.  Returns (width, height, maxval, array('H'))."""
    with open(path, "rb") as f:
        data = f.read()

    if not data.startswith(b"P5"):
        raise ValueError("%s: not a binary PGM (P5)" % path)

    # Parse the header, allowing comments between tokens.
    pos = 2
    fields = []
    while len(fields) < 3:
        while pos < len(data) and data[pos:pos + 1].isspace():
            pos += 1
        if pos < len(data) and data[pos:pos + 1] == b"#":
            while pos < len(data) and data[pos:pos + 1] != b"\n":
                pos += 1
            continue
        start = pos
        while pos < len(data) and not data[pos:pos + 1].isspace():
            pos += 1
        if start == pos:
            raise ValueError("%s: truncated PGM header" % path)
        fields.append(int(data[start:pos]))

    # Exactly one whitespace byte follows maxval.
    pos += 1
    width, height, maxval = fields
    if maxval > 65535:
        raise ValueError("%s: maxval %d is not 16-bit" % (path, maxval))
    if maxval <= 255:
        raise ValueError("%s: 8-bit PGM; use 16-bit output (dcraw -4)"
                         % path)
    count = width * height
    raw = data[pos:pos + count * 2]
    if len(raw) < count * 2:
        raise ValueError("%s: truncated pixel data (%d of %d bytes)"
                         % (path, len(raw), count * 2))

    pixels = array.array("H")
    pixels.frombytes(raw[:count * 2])
    if sys.byteorder == "little":
        pixels.byteswap()          # PGM netpbm data is big-endian

    return width, height, maxval, pixels


def select_region(width, height, pixels, black_cols, step):
    """Yield raw values from the requested region, skipping zero (bad) pixels."""
    if black_cols > 0:
        # Mirror ML: use the left optical-black bar, away from the corners.
        x0, x1 = 0, min(black_cols, width)
        y0, y1 = min(20, height), max(height - 20, 0)
    else:
        x0, x1 = 0, width
        y0, y1 = 0, height

    for y in range(y0, y1, step):
        row = y * width
        for x in range(x0, x1, step):
            p = pixels[row + x]
            if p:
                yield p


def stats(values):
    n = 0
    s = 0.0
    ss = 0.0
    for v in values:
        n += 1
        s += v
        ss += float(v) * v
    if not n:
        raise ValueError("no valid pixels in region")
    mean = s / n
    var = ss / n - mean * mean
    if var < 0:
        var = 0.0
    return n, mean, math.sqrt(var)


def robust_dark_stats(path, black_cols, step):
    """Mean and read noise with iterative outlier (hot pixel) rejection."""
    width, height, maxval, pixels = read_pgm(path)
    vals = list(select_region(width, height, pixels, black_cols, step))
    n, mean, sigma = stats(vals)

    # Hot/stuck pixels inflate the variance badly on a 12 MP dark frame.
    for limit in (6.0, 4.0, 4.0):
        if sigma <= 0:
            break
        lo = mean - limit * sigma
        hi = mean + limit * sigma
        kept = [v for v in vals if lo <= v <= hi]
        if len(kept) == len(vals):
            break
        vals = kept
        n, mean, sigma = stats(vals)

    return width, height, maxval, n, mean, sigma


def white_level(path, clip_fraction, step):
    """Saturation level: highest value that still holds a large pixel count.

    A clipped bright frame has a large plateau at the sensor white level.
    Values above it are only hot pixels, so requiring a minimum population
    keeps them out.
    """
    width, height, maxval, pixels = read_pgm(path)
    hist = [0] * (maxval + 1)
    n = 0
    for y in range(0, height, step):
        row = y * width
        for x in range(0, width, step):
            v = pixels[row + x]
            if v:
                hist[v] += 1
                n += 1
    if not n:
        raise ValueError("no valid pixels in %s" % path)

    need = max(1, int(n * clip_fraction))
    for v in range(maxval, -1, -1):
        if hist[v] >= need:
            return v
    return maxval


ISO_RE = re.compile(r"iso[ _-]?(\d{2,5})", re.IGNORECASE)


def iso_from_name(path):
    m = ISO_RE.search(os.path.basename(path))
    if not m:
        raise ValueError("%s: cannot find 'isoNNN' in the name; pass --iso"
                         % os.path.basename(path))
    return int(m.group(1))


def measure(iso, dark_path, white_path, white_level_value, black_cols,
            clip_fraction, step):
    width, height, maxval, n, black, sigma = robust_dark_stats(
        dark_path, black_cols, step)

    if white_path:
        white = white_level(white_path, clip_fraction, step)
        source = os.path.basename(white_path)
    elif white_level_value:
        white = white_level_value
        source = "command line"
    else:
        raise ValueError("pass --white PGM or --white-level N")

    if white <= black:
        raise ValueError("white level %d <= black level %.2f" % (white, black))
    if sigma <= 0:
        raise ValueError("read noise is zero; is the dark frame valid?")

    dr = int(round((math.log2(white - black) - math.log2(sigma)) * 100))
    return {
        "iso": iso,
        "dr": dr,
        "black": black,
        "sigma": sigma,
        "white": white,
        "pixels": n,
        "size": (width, height),
        "white_source": source,
    }


def main():
    ap = argparse.ArgumentParser(
        description="Measure ML-style dynamic range from 16-bit raw PGMs.")
    ap.add_argument("--iso", type=int,
                    help="ISO for a single pair; default: parse 'isoNNN' "
                         "from the dark file name")
    ap.add_argument("--dark", required=True, help="dark frame PGM (or glob)")
    ap.add_argument("--white", help="clipped bright frame PGM (or glob)")
    ap.add_argument("--white-level", type=int,
                    help="sensor white level in DN, if no bright frame")
    ap.add_argument("--black-cols", type=int, default=0,
                    help="use only the first N columns (optical black); "
                         "0 = whole frame (default)")
    ap.add_argument("--clip-fraction", type=float, default=0.01,
                    help="fraction of pixels required at the white plateau "
                         "(default 0.01)")
    ap.add_argument("--step", type=int, default=1,
                    help="sample every Nth pixel/row (default 1)")
    ap.add_argument("--cfg", action="store_true",
                    help="print magic.cfg raw.dr.<iso> lines only")
    args = ap.parse_args()

    darks = sorted(glob.glob(args.dark))
    if not darks:
        ap.error("no files match %s" % args.dark)

    whites = {}
    white_paths = []
    if args.white:
        white_paths = sorted(glob.glob(args.white))
        for path in white_paths:
            try:
                whites[iso_from_name(path)] = path
            except ValueError:
                pass

    results = []
    for dark in darks:
        iso = args.iso if args.iso else iso_from_name(dark)
        white_path = whites.get(iso)
        if white_path is None and args.iso and len(white_paths) == 1:
            # single --iso with a white file whose name has no isoNNN
            white_path = white_paths[0]
        if not white_path and not args.white_level:
            sys.stderr.write("skip ISO %d: no bright frame for it and no "
                             "--white-level\n" % iso)
            continue
        r = measure(iso, dark, white_path, args.white_level, args.black_cols,
                    args.clip_fraction, args.step)
        results.append(r)

    if not results:
        ap.error("nothing measured")

    if args.cfg:
        for r in results:
            print("raw.dr.%d = %d" % (r["iso"], r["dr"]))
        return

    for r in results:
        print("ISO %-5d %5d.%02d EV  black=%.2f sigma=%.3f white=%d  "
              "(%dx%d, %d px, white from %s)"
              % (r["iso"], r["dr"] // 100, r["dr"] % 100, r["black"],
                 r["sigma"], r["white"], r["size"][0], r["size"][1],
                 r["pixels"], r["white_source"]))


if __name__ == "__main__":
    main()
