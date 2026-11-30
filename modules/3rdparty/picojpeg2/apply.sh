#!/bin/sh
# Apply the picojpeg2 experiment patches cumulatively.
#
#   ./apply.sh A      # 0001 only
#   ./apply.sh B      # 0001 + 0002
#   ./apply.sh C      # 0001 + 0002 + 0003
#   ./apply.sh D      # 0001 + 0002 + 0003 + 0004 (1/4 confirm + strong skip)
#   ./apply.sh all    # same as D
#
# The patches are cumulative; applying B without A will fail.

set -e

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../../.." && pwd)
dir="$here/patches"

level=${1:-all}

case "$level" in
    A|a|1)  list="0001-A-inline-fast-extend.patch" ;;
    B|b|2)  list="0001-A-inline-fast-extend.patch
                 0002-B-luma-only.patch" ;;
    C|c|3)  list="0001-A-inline-fast-extend.patch
                 0002-B-luma-only.patch
                 0003-C-fast-huffman.patch" ;;
    D|d|4|all) list="0001-A-inline-fast-extend.patch
                     0002-B-luma-only.patch
                     0003-C-fast-huffman.patch
                     0004-DE-reduced-confirm-strong-skip.patch" ;;
    *)
        echo "usage: $0 A|B|C|D|all" >&2
        exit 1
        ;;
esac

apply_one()
{
    p="$dir/$1"

    case "$1" in
        0001-*)
            if grep -q 'define PJPG_INLINE __attribute__' \
                    "$root/modules/3rdparty/picojpeg2/picojpeg.c"; then
                echo "Already applied: $1"
                return
            fi
            ;;
        0002-*)
            if grep -q 'pjpeg_set_luma_only' \
                    "$root/modules/3rdparty/picojpeg2/picojpeg.h"; then
                echo "Already applied: $1"
                return
            fi
            ;;
        0003-*)
            if grep -q 'PJPG_FAST_BITS' \
                    "$root/modules/3rdparty/picojpeg2/picojpeg.c"; then
                echo "Already applied: $1"
                return
            fi
            ;;
        0004-*)
            if grep -q 'BOLT_CONFIRM_REDUCE' \
                    "$root/modules/bolt_det/bolt_det.h"; then
                echo "Already applied: $1"
                return
            fi
            ;;
    esac

    echo "Applying $1"
    patch -p1 -d "$root" < "$p"
}

echo "Repository root: $root"
for p in $list; do
    apply_one "$p"
done

echo "Done.  Rebuild every module that uses the decoder (bolt_det, lvfocus,"
echo "pano, sharpstk, stacker) with 'make clean && make'."
