#!/usr/bin/env python3
"""Baseline JPEG statistics for the 450D Picture Style investigation.

No third-party Python modules are required.  JPEG decoding is delegated to
djpeg (libjpeg-turbo) and EXIF reading to exiv2, both present on the build
host.  The script is intentionally simple: it is a starting point for the
tone-curve / colour / sharpness measurements described in README.md.

Usage:
    python3 analyze_jpeg.py image.jpg
    python3 analyze_jpeg.py image.jpg --patch 100,100,32,32 --patch 200,100,32,32
    python3 analyze_jpeg.py image.jpg --exif --json out.json

Patch coordinates are top-left based, in pixels.  Output is JSON on stdout.
"""

import argparse
import json
import shutil
import subprocess
import sys


def decode_ppm(path):
    """Decode a JPEG to binary PPM (P6) using djpeg."""
    djpeg = shutil.which("djpeg")
    if not djpeg:
        raise RuntimeError("djpeg not found")
    proc = subprocess.run(
        [djpeg, "-ppm", path],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError("djpeg failed: %s" % proc.stderr.decode("ascii", "replace"))
    return parse_ppm(proc.stdout)


def parse_ppm(data):
    """Parse a binary P6 PPM.  Returns (width, height, rgb bytes)."""
    if not data.startswith(b"P6"):
        raise RuntimeError("not a P6 PPM")
    fields = []
    i = 2
    n = len(data)
    while len(fields) < 3 and i < n:
        while i < n and data[i] in b" \t\r\n":
            i += 1
        if i < n and data[i:i + 1] == b"#":
            while i < n and data[i] not in b"\r\n":
                i += 1
            continue
        start = i
        while i < n and data[i] not in b" \t\r\n":
            i += 1
        fields.append(int(data[start:i]))
    while i < n and data[i] in b" \t\r\n":
        i += 1
    w, h, maxval = fields
    if maxval != 255:
        raise RuntimeError("only 8-bit PPM is supported")
    pixels = data[i:]
    if len(pixels) < w * h * 3:
        raise RuntimeError("short PPM payload")
    return w, h, pixels


def y_of(r, g, b):
    return (299 * r + 587 * g + 114 * b) // 1000


def image_stats(w, h, pixels):
    hist = [0] * 256
    rs = gs = bs = 0
    ymin = 255
    ymax = 0
    count = w * h
    for i in range(0, count * 3, 3):
        r = pixels[i]
        g = pixels[i + 1]
        b = pixels[i + 2]
        y = y_of(r, g, b)
        hist[y] += 1
        rs += r
        gs += g
        bs += b
        if y < ymin:
            ymin = y
        if y > ymax:
            ymax = y
    # 0.1%, 1%, 50%, 99%, 99.9% luma percentiles
    targets = [0.001, 0.01, 0.5, 0.99, 0.999]
    out = []
    acc = 0
    ti = 0
    for y in range(256):
        acc += hist[y]
        while ti < len(targets) and acc >= targets[ti] * count:
            out.append(y)
            ti += 1
    while len(out) < len(targets):
        out.append(255)
    return {
        "width": w,
        "height": h,
        "pixels": count,
        "mean_rgb": [round(rs / count, 3), round(gs / count, 3), round(bs / count, 3)],
        "luma_min": ymin,
        "luma_max": ymax,
        "luma_percentiles": {
            "0.1": out[0], "1": out[1], "50": out[2], "99": out[3], "99.9": out[4]
        },
        "luma_histogram": hist,
    }


def patch_stats(w, h, pixels, x, y, pw, ph):
    if x < 0 or y < 0 or pw <= 0 or ph <= 0 or x + pw > w or y + ph > h:
        raise ValueError("patch out of bounds: %d,%d %dx%d" % (x, y, pw, ph))
    rs = gs = bs = 0
    count = 0
    for yy in range(y, y + ph):
        base = (yy * w + x) * 3
        for i in range(base, base + pw * 3, 3):
            rs += pixels[i]
            gs += pixels[i + 1]
            bs += pixels[i + 2]
            count += 1
    return {
        "x": x, "y": y, "w": pw, "h": ph,
        "mean_rgb": [round(rs / count, 3), round(gs / count, 3), round(bs / count, 3)],
        "mean_luma": round(y_of(rs / count, gs / count, bs / count), 3),
    }


def read_exif(path):
    exiv2 = shutil.which("exiv2")
    if not exiv2:
        return {}
    proc = subprocess.run(
        [exiv2, "-pa", path],
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    wanted = (
        "PictureStyle", "Sharpness", "Contrast", "Saturation", "ColorTone",
        "ToneCurve", "FilterEffect", "ToningEffect", "Quality", "Model",
        "LensModel",
    )
    tags = {}
    for line in proc.stdout.decode("ascii", "replace").splitlines():
        line = line.strip()
        if not line or " " not in line:
            continue
        key = line.split(None, 1)[0]
        if not key.startswith("Exif.Canon"):
            continue
        if not any(w in key for w in wanted):
            continue
        value = line[len(key):].strip()
        if len(value) > 96:
            value = value[:93] + "..."
        tags[key] = value
    return tags


def parse_patch(text):
    parts = text.split(",")
    if len(parts) != 4:
        raise argparse.ArgumentTypeError("patch must be x,y,w,h")
    return tuple(int(p) for p in parts)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("jpeg")
    ap.add_argument("--patch", action="append", type=parse_patch, default=[])
    ap.add_argument("--exif", action="store_true")
    ap.add_argument("--json")
    args = ap.parse_args()

    w, h, pixels = decode_ppm(args.jpeg)
    result = {
        "file": args.jpeg,
        "stats": image_stats(w, h, pixels),
        "patches": [patch_stats(w, h, pixels, *p) for p in args.patch],
    }
    if args.exif:
        result["exif"] = read_exif(args.jpeg)

    text = json.dumps(result, indent=2, sort_keys=True)
    if args.json:
        with open(args.json, "w", encoding="ascii") as f:
            f.write(text + "\n")
    else:
        print(text)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        sys.stderr.write("error: %s\n" % exc)
        sys.exit(1)
