# Converting tl_video MJPEG AVI to 4K / 2K / 1080p

Commands to run on a PC after copying the AVI files off the card.

The module writes `TL_<base>.AVI`, then `TL_<base>_2.AVI`, `TL_<base>_3.AVI`, ...
when the file is split.

## Source properties

- Container: AVI
- Video codec: `mjpeg` (the JPEG stills are copied unchanged)
- Audio: none
- Frame rate: 24 / 25 / 30 fps, depending on the module setting
- Typical frame sizes:
  - `2256x1504` for `S Fine`
  - `4272x2848` for `L Fine`
- Aspect ratio: **3:2**, while 4K/2K/1080p are **16:9**

Because the aspect ratios differ, choose one of these approaches:

- **Pad** (letterbox/pillarbox): keeps the full frame, adds black bars.
- **Crop**: fills the 16:9 frame, loses the top and/or bottom.

## Inspect a file first

```bash
ffprobe -v error -select_streams v:0 \
  -show_entries stream=codec_name,width,height,r_frame_rate \
  -of default=nw=1 TL_1234.AVI
```

## 1080p (1920x1080)

Full frame, padded:

```bash
ffmpeg -i TL_1234.AVI \
  -vf "scale=1920:1080:force_original_aspect_ratio=decrease:flags=lanczos,pad=1920:1080:(ow-iw)/2:(oh-ih)/2:color=black,setsar=1" \
  -c:v libx264 -preset slow -crf 18 -pix_fmt yuv420p -movflags +faststart -an \
  TL_1234_1080p.mp4
```

Fill the frame, cropped:

```bash
ffmpeg -i TL_1234.AVI \
  -vf "scale=1920:1080:force_original_aspect_ratio=increase:flags=lanczos,crop=1920:1080,setsar=1" \
  -c:v libx264 -preset slow -crf 18 -pix_fmt yuv420p -movflags +faststart -an \
  TL_1234_1080p_crop.mp4
```

## 2K

"2K" is ambiguous. Two common targets:

### 2560x1440 (QHD)

```bash
ffmpeg -i TL_1234.AVI \
  -vf "scale=2560:1440:force_original_aspect_ratio=decrease:flags=lanczos,pad=2560:1440:(ow-iw)/2:(oh-ih)/2:color=black,setsar=1" \
  -c:v libx264 -preset slow -crf 18 -pix_fmt yuv420p -movflags +faststart -an \
  TL_1234_2k.mp4
```

### 2048x1080 (DCI 2K)

```bash
ffmpeg -i TL_1234.AVI \
  -vf "scale=2048:1080:force_original_aspect_ratio=decrease:flags=lanczos,pad=2048:1080:(ow-iw)/2:(oh-ih)/2:color=black,setsar=1" \
  -c:v libx264 -preset slow -crf 18 -pix_fmt yuv420p -movflags +faststart -an \
  TL_1234_dci2k.mp4
```

## 4K (3840x2160)

H.264:

```bash
ffmpeg -i TL_1234.AVI \
  -vf "scale=3840:2160:force_original_aspect_ratio=decrease:flags=lanczos,pad=3840:2160:(ow-iw)/2:(oh-ih)/2:color=black,setsar=1" \
  -c:v libx264 -preset slow -crf 18 -pix_fmt yuv420p -movflags +faststart -an \
  TL_1234_4k.mp4
```

HEVC (smaller file, slower, less compatible):

```bash
ffmpeg -i TL_1234.AVI \
  -vf "scale=3840:2160:force_original_aspect_ratio=decrease:flags=lanczos,pad=3840:2160:(ow-iw)/2:(oh-ih)/2:color=black,setsar=1" \
  -c:v libx265 -preset slow -crf 20 -pix_fmt yuv420p -tag:v hvc1 -movflags +faststart -an \
  TL_1234_4k.mp4
```

### Reality check on 4K

- From `S Fine` (2256x1504), 4K is a ~1.7x upscale. It will look soft, not
  true 4K.
- From `L Fine` (4272x2848), 4K is essentially a slight downscale after the
  16:9 crop. This is the right source for 4K.

For real 4K detail, set **L Fine** in Canon's image-quality menu before the
sequence. The module uses whatever JPEG size Canon writes; it has no Frame size
row of its own.

## If playback speed is wrong

The module writes the AVI at 24/25/30 fps, but if the container timestamps
confuse ffmpeg, force them:

```bash
ffmpeg -i TL_1234.AVI \
  -vf "setpts=N/(24*TB),scale=1920:1080:force_original_aspect_ratio=decrease:flags=lanczos,pad=1920:1080:(ow-iw)/2:(oh-ih)/2:color=black,setsar=1" \
  -r 24 -fps_mode cfr \
  -c:v libx264 -preset slow -crf 18 -pix_fmt yuv420p -movflags +faststart -an \
  TL_1234_1080p.mp4
```

Replace `24` with the module's fps. `-fps_mode cfr` is ffmpeg 5+; older builds
use `-vsync cfr`.

## Split parts

Single pass with the concat demuxer:

```bash
printf "file 'TL_1234.AVI'\nfile 'TL_1234_2.AVI'\n" > parts.txt

ffmpeg -f concat -safe 0 -i parts.txt \
  -vf "scale=1920:1080:force_original_aspect_ratio=decrease:flags=lanczos,pad=1920:1080:(ow-iw)/2:(oh-ih)/2:color=black,setsar=1" \
  -c:v libx264 -preset slow -crf 18 -pix_fmt yuv420p -movflags +faststart -an \
  TL_1234_1080p.mp4
```

If AVI timestamps cause trouble, encode each part identically, then
concatenate the MP4s:

```bash
for f in TL_1234.AVI TL_1234_2.AVI; do
  ffmpeg -y -i "$f" \
    -vf "scale=1920:1080:force_original_aspect_ratio=decrease:flags=lanczos,pad=1920:1080:(ow-iw)/2:(oh-ih)/2:color=black,setsar=1" \
    -c:v libx264 -preset slow -crf 18 -pix_fmt yuv420p -an \
    "out/$(basename "${f%.AVI}").mp4"
done

printf "file 'out/TL_1234.mp4'\nfile 'out/TL_1234_2.mp4'\n" > out/list.txt
ffmpeg -f concat -safe 0 -i out/list.txt -c copy TL_1234_1080p.mp4
```

## Quick guidance

| Target | Encoder | CRF | Notes |
|---|---|---|---|
| 1080p | `libx264` | 18 | best compatibility |
| 2K | `libx264` | 18 | 2560x1440 if "2K" means QHD |
| 4K | `libx264` | 18 | larger file, universal |
| 4K | `libx265` | 20 | smaller, slower, needs HEVC support |

Because the input is already JPEG-compressed, going below CRF 16 mostly
increases size without adding detail.
