#!/usr/bin/env python3
"""Validate the .PST style resources and copy them into the card package.

The module no longer compiles a built-in table.  Styles are independent
resources under ML/PSTYLES; on the card they use the 4-character CODE.PST
convention.  The source filenames here are descriptive and only define the
order of the card package and the PC editor presets.

Usage:
  build_styles.py --dist ../dist/ML450D/ML/PSTYLES
  build_styles.py --html
  build_styles.py --dist ... --html
"""

import argparse
import glob
import json
import os
import re
import shutil
import sys

WB_SHIFT_MIN = -9
WB_SHIFT_MAX = 9


def fail(msg):
    sys.stderr.write("build_styles.py: %s\n" % msg)
    raise SystemExit(1)


DEFAULTS = {
    "name": "Custom",
    "code": "CST",
    "curve": [0, 64, 128, 192, 255],
    "r": 256, "g": 256, "b": 256,
    "sat": 256,
    "vibrance": 0,
    "split_balance": 128,
    "split_shadow": [0, 0, 0],
    "split_high": [0, 0, 0],
    "sharp": 3,
    "sharp_threshold": 0,
    "mono": 0,
    "mr": 77, "mg": 150, "mb": 29,
    "mono_tone": [0, 0, 0],
    "wb_mode": -1, "wb_kelvin": 5200, "wb_gm": 0, "wb_ba": 0,
    "wb_gain_r": 0, "wb_gain_g": 0, "wb_gain_b": 0,
    "iso": -1,
}

RANGES = {
    "sat": (0, 512),
    "vibrance": (-256, 256),
    "split_balance": (0, 255),
    "sharp": (0, 7),
    "sharp_threshold": (0, 255),
    "mono": (0, 1),
    "wb_mode": (-1, 9),
    "wb_kelvin": (0, 15000),
    "wb_gm": (WB_SHIFT_MIN, WB_SHIFT_MAX),
    "wb_ba": (WB_SHIFT_MIN, WB_SHIFT_MAX),
    "wb_gain_r": (0, 8192),
    "wb_gain_g": (0, 8192),
    "wb_gain_b": (0, 8192),
    "iso": (-1, 1600),
}


def parse_list(value, count, low, high, field, path):
    parts = [p.strip() for p in value.split(",")]
    if len(parts) < count:
        fail("%s: %s needs %d values" % (path, field, count))
    out = []
    for p in parts[:count]:
        try:
            v = int(p, 10)
        except ValueError:
            fail("%s: %s has a non-integer value: %r" % (path, field, p))
        if v < low or v > high:
            fail("%s: %s out of range: %d" % (path, field, v))
        out.append(v)
    return out


def parse_one(value, low, high, field, path):
    try:
        v = int(value.strip(), 10)
    except ValueError:
        fail("%s: %s has a non-integer value: %r" % (path, field, value))
    if v < low or v > high:
        fail("%s: %s out of range: %d" % (path, field, v))
    return v


def parse_pst(path):
    st = {key: (value[:] if isinstance(value, list) else value)
          for key, value in DEFAULTS.items()}

    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or line == "PST1":
                continue
            if "=" not in line:
                continue

            key, value = line.split("=", 1)
            key = key.strip().lower()
            value = value.strip()

            if key == "name":
                st["name"] = value
            elif key == "code":
                st["code"] = value
            elif key == "curve":
                st["curve"] = parse_list(value, 5, 0, 255, key, path)
            elif key == "gains":
                vals = parse_list(value, 3, 64, 512, key, path)
                st["r"], st["g"], st["b"] = vals
            elif key == "saturation":
                st["sat"] = parse_one(value, *RANGES["sat"], "saturation", path)
            elif key == "vibrance":
                st["vibrance"] = parse_one(value, *RANGES["vibrance"], key, path)
            elif key == "split_balance":
                st["split_balance"] = parse_one(value, *RANGES["split_balance"], key, path)
            elif key == "split_shadow":
                st["split_shadow"] = parse_list(value, 3, -64, 64, key, path)
            elif key == "split_highlight":
                st["split_high"] = parse_list(value, 3, -64, 64, key, path)
            elif key == "sharpness":
                st["sharp"] = parse_one(value, *RANGES["sharp"], key, path)
            elif key == "sharp_threshold":
                st["sharp_threshold"] = parse_one(value, *RANGES["sharp_threshold"], key, path)
            elif key == "mono":
                st["mono"] = parse_one(value, *RANGES["mono"], key, path)
            elif key == "mono_weights":
                vals = parse_list(value, 3, 0, 256, key, path)
                st["mr"], st["mg"], st["mb"] = vals
            elif key == "mono_tone":
                st["mono_tone"] = parse_list(value, 3, -64, 64, key, path)
            elif key == "wb_mode":
                st["wb_mode"] = parse_one(value, *RANGES["wb_mode"], key, path)
            elif key == "wb_kelvin":
                st["wb_kelvin"] = parse_one(value, *RANGES["wb_kelvin"], key, path)
            elif key == "wb_gm":
                st["wb_gm"] = parse_one(value, *RANGES["wb_gm"], key, path)
            elif key == "wb_ba":
                st["wb_ba"] = parse_one(value, *RANGES["wb_ba"], key, path)
            elif key == "wb_gain_r":
                st["wb_gain_r"] = parse_one(value, *RANGES["wb_gain_r"], key, path)
            elif key == "wb_gain_g":
                st["wb_gain_g"] = parse_one(value, *RANGES["wb_gain_g"], key, path)
            elif key == "wb_gain_b":
                st["wb_gain_b"] = parse_one(value, *RANGES["wb_gain_b"], key, path)
            elif key == "iso":
                st["iso"] = parse_one(value, *RANGES["iso"], key, path)

    if not st["name"]:
        fail("%s: empty name" % path)
    if not re.fullmatch(r"[A-Za-z0-9]{1,4}", st["code"]):
        fail("%s: code must be 1-4 characters A-Z/0-9" % path)
    if st["wb_mode"] == 7:
        fail("%s: wb_mode 7 is undefined" % path)
    st["code"] = st["code"].upper()
    return st


def gen_js(styles):
    lines = ["const BUILTINS = ["]
    for st in styles:
        item = {
            "name": st["name"],
            "code": st["code"],
            "curve": st["curve"],
            "r": st["r"], "g": st["g"], "b": st["b"],
            "sat": st["sat"],
            "vibrance": st["vibrance"],
            "split_balance": st["split_balance"],
            "split_shadow": st["split_shadow"],
            "split_high": st["split_high"],
            "sharp": st["sharp"],
            "sharp_threshold": st["sharp_threshold"],
            "mono": st["mono"],
            "mr": st["mr"], "mg": st["mg"], "mb": st["mb"],
            "mono_tone": st["mono_tone"],
            "wb_mode": st["wb_mode"],
            "wb_kelvin": st["wb_kelvin"],
            "wb_gm": st["wb_gm"],
            "wb_ba": st["wb_ba"],
            "wb_gain_r": st["wb_gain_r"],
            "wb_gain_g": st["wb_gain_g"],
            "wb_gain_b": st["wb_gain_b"],
            "iso": st["iso"],
        }
        lines.append("  " + json.dumps(item, separators=(", ", ": ")) + ",")
    lines.append("];")
    return "\n".join(lines)


def patch_html(path, styles):
    with open(path, "r", encoding="utf-8") as f:
        text = f.read()

    start = "/* BEGIN GENERATED BUILTINS"
    end = "/* END GENERATED BUILTINS */"
    a = text.find(start)
    b = text.find(end)
    if a < 0 or b < 0 or b < a:
        fail("%s: generated BUILTINS markers not found" % path)

    head = text[:a]
    tail = text[b + len(end):]
    new = (start + " - edit the styles directory and run build_styles.py */\n"
           + gen_js(styles) + "\n" + end)
    with open(path, "w", encoding="utf-8") as f:
        f.write(head + new + tail)


def check_codes(styles, files):
    seen = {}
    for st, path in zip(styles, files):
        code = st["code"]
        if code in seen:
            fail("duplicate code %s in %s and %s"
                 % (code, os.path.basename(seen[code]), os.path.basename(path)))
        seen[code] = path


def copy_dist(styles, files, dist_dir):
    os.makedirs(dist_dir, exist_ok=True)
    for st, path in zip(styles, files):
        out = os.path.join(dist_dir, st["code"] + ".PST")
        shutil.copyfile(path, out)

        # Optional progress-page icon, named after the style code.  The module
        # draws it with the ML palette, so it must be an 8-bit BMP whose pixel
        # values are palette indices 0..15.
        icon = os.path.splitext(path)[0] + ".bmp"
        if os.path.exists(icon):
            with open(icon, "rb") as f:
                hdr = f.read(54)
            if len(hdr) < 54 or hdr[0:2] != b"BM":
                fail("%s: not a BMP" % icon)
            bpp = int.from_bytes(hdr[28:30], "little")
            comp = int.from_bytes(hdr[30:34], "little")
            if bpp not in (4, 8, 24, 32) or comp != 0:
                fail("%s: icon must be an uncompressed 4/8/24/32-bit BMP"
                     % icon)
            shutil.copyfile(icon, os.path.join(dist_dir, st["code"] + ".BMP"))


def main():
    here = os.path.dirname(os.path.abspath(__file__))

    ap = argparse.ArgumentParser()
    ap.add_argument("--pst-dir", default=here)
    ap.add_argument("--dist", help="copy CODE.PST files into this directory")
    ap.add_argument("--html", action="store_true",
                    help="regenerate the PC editor BUILTINS array")
    ap.add_argument("--html-path", default=os.path.join(here, "pst_editor.html"))
    args = ap.parse_args()

    files = []
    for pattern in ("*.pst", "*.PST"):
        files.extend(glob.glob(os.path.join(args.pst_dir, pattern)))
    files = sorted(set(files))
    if not files:
        fail("no .pst files in %s" % args.pst_dir)

    styles = [parse_pst(path) for path in files]
    check_codes(styles, files)

    if args.dist:
        copy_dist(styles, files, args.dist)
        print("wrote %d styles to %s" % (len(styles), args.dist))
    if args.html:
        patch_html(args.html_path, styles)
        print("patched %s" % args.html_path)
    if not args.dist and not args.html:
        print("validated %d styles" % len(styles))


if __name__ == "__main__":
    main()
