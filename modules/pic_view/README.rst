Picture Viewer
==============

Simple image viewer that integrates with ML file manager (file_man.mo).

Usage: browse the file system with the file manager, select an image file and choose View.

Supported file types:

* PPM (ML screenshots)
* DNG (silent pictures, raw video frames)
* BMP (bitmap images with DryOS palette, uncompressed or RLE)
* BMH (ML help files, same as BMP)
* 422 (YUV422 images, e.g. dumps from LiveView buffer)
* JPG / JPEG (embedded EXIF thumbnail, with a 1/8-scale fallback)
* CR2 (largest embedded preview, with the IFD1 thumbnail as fallback)

The JPEG viewer uses the camera's embedded EXIF thumbnail (normally
160x120 or 256x192) when present.  If the file has no usable thumbnail,
it falls back to a baseline 1/8-scale decode of the full JPEG, which is
slower but still shows the image.  The fallback runs in a background
task so the menu stays responsive; "Loading JPEG, wait..." is shown just
above the file name until the image is ready.  Progressive JPEGs are not
supported.

CR2 files use the 2256x1504 JPEG preview stored in IFD0, decoded at
1/8 scale (about 282x188) in the same background task, with
"Loading CR2, wait..." shown above the file name.  If no preview exists,
the small 160x120 IFD1 thumbnail is decoded instead.  The RAW payload is
never decoded.

The EXIF/CR2 candidate scanner is core (`src/exif-thumb.c`) and shared
with stacker, sharpstk, bolt_det and pano.  It is built into `autoexec`,
not into each module.

The 450D playback display path uses a packed YUV surface at 0x30528
descriptor 1.  The module writes one 6-byte group per four horizontal
pixels (U, Y0, V, Y1, Y2, Y3) with row stride width*3/2.

Debug information is appended to B:/PICVIEW.LOG.

:Author: a1ex
:License: GPL
:Summary: Image viewer that integrates with the file manager.
