#!/usr/bin/env python3
"""Static map helper for the 450D ROM1 image.

The ROM1 dump is 16 MiB, but only the first 8 MiB are real; the upper half
mirrors it.  The dump base is 0xFF800000 (PITFALLS.md 3.18); the firmware
entry is at 0xFF810000, i.e. file offset 0x10000.

This tool does not patch or emulate anything.  It only reads the dump and
prints addresses so the disassembly work is reproducible.

Usage:
    ./rommap.py strings [-a] [REGEX]       list strings (default: jpeg/dp/imp)
    ./rommap.py xref ADDR                 literal + BL references to ADDR
    ./rommap.py calls ADDR                BL call sites of ADDR
    ./rommap.py func ADDR                 heuristic function start before ADDR
    ./rommap.py disasm START STOP         objdump a range
    ./rommap.py map                       table of known JPEG-subsystem strings
"""

import argparse
import os
import re
import struct
import subprocess
import sys

ROM = os.environ.get("ROM1", "/home/opencode/work/ROM1.BIN")
BASE = 0xFF800000
REAL = 8 * 1024 * 1024
OBJDUMP = os.environ.get(
    "OBJDUMP", "/home/opencode/work/tc/gcc-arm-none-eabi-10.3-2021.10/bin/arm-none-eabi-objdump"
)


def load():
    with open(ROM, "rb") as f:
        d = f.read(REAL)
    return d


def va_to_off(va):
    return va - BASE


def off_to_va(off):
    return BASE + off


def strings(d):
    out = []
    for m in re.finditer(rb"[ -~]{4,}", d):
        out.append((m.start(), m.group().decode("ascii", "replace")))
    return out


def find_literal_refs(d, va):
    pat = struct.pack("<I", va)
    return [i for i in range(0, len(d) - 4, 4) if d[i : i + 4] == pat]


def bl_target(d, i):
    w = struct.unpack_from("<I", d, i)[0]
    if (w >> 24) != 0xEB:
        return None, None
    imm = w & 0xFFFFFF
    if imm & 0x800000:
        imm -= 0x1000000
    pc = off_to_va(i)
    return pc + 8 + (imm << 2), w


def find_bl_calls(d, target):
    out = []
    for i in range(0, len(d) - 4, 4):
        tgt, w = bl_target(d, i)
        if tgt == target:
            out.append((off_to_va(i), w))
    return out


PROLOGUES = (
    (0xE92D0000, 0xFFFF0000),  # push/stmfd sp!, {...,lr}
    (0xE52DE004, 0xFFFFFFFF),  # push {lr}
)


def looks_like_prologue(w):
    if (w & 0xFFFF0000) == 0xE92D0000 and (w & 0x4000):
        return True
    return w == 0xE52DE004


def find_func_start(d, va, back=0x1000):
    """Heuristic: nearest preceding push-with-lr."""
    off = va_to_off(va)
    for i in range(off - 4, max(0, off - back), -4):
        w = struct.unpack_from("<I", d, i)[0]
        if looks_like_prologue(w):
            return off_to_va(i)
    return None


def ldr_pc_sites(d, literal_va, back=0x2000):
    """Find `ldr rX, [pc, #imm]` instructions whose literal is literal_va.

    ARM encoding: 0xE59F0000 | (Rt << 12) | imm12.  Most compiler pools are
    below the load, so U=1.  We also accept U=0 for completeness.
    """
    off = va_to_off(literal_va)
    out = []
    for i in range(max(0, off - back), off, 4):
        w = struct.unpack_from("<I", d, i)[0]
        if (w & 0x0FFF0000) != 0x059F0000:
            continue
        imm = w & 0xFFF
        pc = off_to_va(i)
        u = (w >> 23) & 1
        target = pc + 8 + imm if u else pc + 8 - imm
        if target == literal_va:
            out.append(pc)
    return out


def func_for_string(d, string_va):
    """Return (ldr_addr, function_start) candidates for a string."""
    res = []
    for pool in find_literal_refs(d, string_va):
        for ldr in ldr_pc_sites(d, off_to_va(pool)):
            res.append((ldr, find_func_start(d, ldr)))
    return res


def objdump(start, stop):
    cmd = [
        OBJDUMP,
        "-D",
        "-b",
        "binary",
        "-m",
        "armv5te",
        "--adjust-vma=%#x" % BASE,
        "--start-address=%#x" % start,
        "--stop-address=%#x" % stop,
        ROM,
    ]
    subprocess.run(cmd)


KNOWN = [
    # DirectPrint
    "Dp_ExecuteJpegDecoding",
    "Dp_ExecuteJpegEncoding",
    "Dp_JpegToYuvNew",
    "Dp_YuvToJpeg",
    "Dp_YuvToYuv",
    "Dp_SetJpegDecodeParameter",
    "Dp_CheckJpegInfo",
    "Dp_ReadExifJpeg",
    "Dp_GetGreatestCommonDivisor",
    "Dp_GetImagePlayDriverResource",
    # ImagePlayer driver
    "ExecuteJpegDecoding",
    "ExecuteJpegAnalysis",
    "ExecuteJpegEncoding",
    "LockImagePlayDriver",
    "UnlockImagePlayDriver",
    "InitializeImagePlayer",
    "StartImagePlayer",
    "StopImagePlayer",
    "GetJpegSize",
    "GetHistgram",
    "SetImageWorkMemory",
    "SetImageWorkMaxPixel",
    "GetWorkImageSize",
    # Playback decode
    "RequestDecodeJpeg",
    "SetParameterDecodeJpeg",
    "UpdateParameterDecodeJpeg",
    "RegisterCBROfCompleteDecodeJpeg",
    "AbortDecodeJpeg",
    "SetDecJpegParam",
    "StartJpegDecoding",
    "StartJpegAnalysis",
    "CompJpCoreDecode",
    "CompJpegRdDmac",
    "CompJpegWdDmac",
    # Codec library
    "EnoJPEG4",
    "jpgRCore",
    "jpgRScal",
    "jpgRVLC",
    "jpgRClr",
    # Capture / LV
    "JpegEncodePath",
    "LVJpegEncodePath",
]


def cmd_strings(d, args):
    pat = re.compile(args.regex or r"(?i)jpeg|jpg|imageplay|dp_")
    for off, s in strings(d):
        if pat.search(s):
            print("%08x  %s" % (off_to_va(off), s))


def cmd_xref(d, args):
    va = args.addr
    print("== literal refs to %#x" % va)
    for off in find_literal_refs(d, va):
        print("  %08x" % off_to_va(off))
    print("== BL call sites to %#x" % va)
    for pc, _ in find_bl_calls(d, va):
        print("  %08x" % pc)


def cmd_calls(d, args):
    for pc, _ in find_bl_calls(d, args.addr):
        print("%08x" % pc)


def cmd_func(d, args):
    refs = find_literal_refs(d, args.addr)
    if not refs:
        print("no literal pool reference")
        return
    for pool in refs:
        print("pool %#x" % off_to_va(pool))
        for ldr in ldr_pc_sites(d, off_to_va(pool)):
            print("  ldr %#x -> func %#x" % (ldr, find_func_start(d, ldr) or 0))


def cmd_disasm(d, args):
    objdump(args.start, args.stop)


def cmd_map(d, args):
    ss = strings(d)
    print("%-36s %-10s %-10s %s" % ("string", "string@", "func?", "xrefs"))
    for name in KNOWN:
        hits = [(o, s) for o, s in ss if name in s]
        for off, s in hits[:2]:
            va = off_to_va(off)
            start = find_func_start(d, va)
            refs = find_literal_refs(d, va)
            calls = find_bl_calls(d, va)
            locs = [off_to_va(r) for r in refs] + [pc for pc, _ in calls]
            print(
                "%-36s %08x  %-10s %s"
                % (
                    s[:36],
                    va,
                    ("%08x" % start) if start else "?",
                    " ".join("%08x" % x for x in locs[:4]),
                )
            )


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("strings")
    p.add_argument("-a", "--all", action="store_true")
    p.add_argument("regex", nargs="?")
    p.set_defaults(fn=cmd_strings)

    p = sub.add_parser("xref")
    p.add_argument("addr", type=lambda x: int(x, 0))
    p.set_defaults(fn=cmd_xref)

    p = sub.add_parser("calls")
    p.add_argument("addr", type=lambda x: int(x, 0))
    p.set_defaults(fn=cmd_calls)

    p = sub.add_parser("func")
    p.add_argument("addr", type=lambda x: int(x, 0))
    p.set_defaults(fn=cmd_func)

    p = sub.add_parser("disasm")
    p.add_argument("start", type=lambda x: int(x, 0))
    p.add_argument("stop", type=lambda x: int(x, 0))
    p.set_defaults(fn=cmd_disasm)

    p = sub.add_parser("map")
    p.set_defaults(fn=cmd_map)

    args = ap.parse_args()
    d = load()
    args.fn(d, args)


if __name__ == "__main__":
    main()
