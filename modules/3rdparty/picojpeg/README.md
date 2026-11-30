# picojpeg (archive)

This is the older shared picojpeg tree from before the decoder optimisations.
No Makefile references it.

The production decoder is `../picojpeg2/`, which every module that needs
picojpeg (`bolt_det`, `lvfocus`, `pano`, `sharpstk`, `stacker`) includes via
`picojpeg.mk`.  Keep this directory only as the pre-optimisation baseline for
comparison; do not point new code at it.
