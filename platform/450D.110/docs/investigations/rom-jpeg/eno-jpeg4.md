# EnoJPEG4 as a standalone memory-buffer JPEG decoder (450D 1.1.0)

Status: static reverse engineering was validated on hardware for the **full
decode path** on 2026-11-11: `jpgROpenMemory` → `jpgRGetSize` →
`jpgRGetNComp` → `jpgRDecode` → `jpgRClose` returned 0 and produced a
160×120 BGR frame with correct grayscale/red/green/blue/white samples.  The
scaled path is still untested.  Nothing else here was executed on a camera.
All addresses are virtual addresses in `ROM1.BIN` (base `0xFF800000`).
Every statement is either **verified** (disassembly shows it directly) or
marked **inferred**.

ROM facts used: `ROM1.BIN` (first 8 MiB real, upper half mirrors), base
`0xFF800000`, toolchain `gcc-arm-none-eabi-10.3-2021.10`.

tl;dr: picojpeg is faster than EnoJPEG4

---

## 1. Executive summary

**Verdict: feasible as a memory-buffer decoder — yes, but untested and with
caveats. Confidence: medium-high on the API shape, medium on pixel details,
low on whether the decode path is actually bug-free in this build.**

Findings:

1. There **is** a clean memory-buffer open API. `0xFFBCB50C` is
   `jpgROpenMemory(const void *buf, int size, int flags, void **ctx)`.
   It takes a plain pointer + length, checks for `FF D8` (SOI) at offset 0,
   parses the headers (DQT/DHT/DRI/APPn/SOF/SOS) and returns a 7 132-byte
   context allocated with Canon's `malloc` (`0xFFD12088`). **No file handle,
   no FM object, no EXIF structure is required** for this path (verified).
2. There **is** a pixel-decode API. `0xFFBCB940` is
   `jpgRDecode(ctx, desc, lines)` where `desc` is a 32-byte descriptor holding
   width, stride, bpp, component count, bit depth and the output pointer
   (verified). It decodes MCU-row by MCU-row and writes pixels through a
   function pointer stored in the context.
3. There is also `0xFFBCE8B0`, `jpgRDecodeImage(ctx, desc, lines, scale)` with
   `scale` = 0/1/2/3 for 1/8, 1/4, 1/2, 1/1 (verified for the dispatch;
   scaled path is a separate driver).
4. Cleanup is `0xFFBCD694` `jpgRClose(ctx)`; it frees every allocation
   (verified).
5. **Key negative finding:** the pixel-decode entry points have **no static
   reference from anywhere else in this ROM** (all BL/BLX/B and literal-pool
   references were scanned). The only call into `jpgRDecode` comes from an
   Exif wrapper (`0xFFBAC8BC`), and that wrapper itself is only called from
   `0xFFBAC31C` (thumbnail decode), which has **no callers**. The whole
   colour/VLC/IDCT half of the library is linked but effectively dead in
   1.1.0. Canon only uses the *header/metadata* API (`open`, `get size`,
   `APP1`, `close`) from the `fmRead*` layer. So we would be the first caller
   of this decoder on this firmware; there is no in-ROM validation of it, and
   any latent bug (or malformed-table crash) is ours.
6. **Output is not what picojpeg users typically want:** for a 3-component
   JPEG the codec always emits **3 bytes per pixel** (BGR order, inferred from
   the colour lookup chains plus Canon's own post-pass that swaps bytes 0↔2).
   There is no luma-only / RGB565 / 8-bit mode for colour JPEGs. For
   grayscale JPEGs (1 component) it emits 1 byte per pixel.
7. Limits visible in code: **baseline / extended-sequential only** (SOF0/SOF1;
   SOF2/3 rejected with `0xC00000FE`), **≤ 4 components**, **sampling factors
   ≤ 2×2** (4:1:1 and 4×1 rejected), 8-bit samples, 16-bit dimensions.
   Arithmetic coding is not implemented (only Huffman tables are parsed).
8. Practical memory: ~10–12 KiB of Context/working memory plus the caller's
   output buffer (`w*h*3`, or scaled). For a 4272×2848 frame that is 36 MB at
   full size; 570 KiB at 1/8 scale (534×356). Decode speed is unknown.

So: usable as a "decode whole JPEG into an RGB buffer" replacement for
picojpeg's full-decode mode, at reduced scale for big images; **not** a
drop-in for picojpeg's streaming/8-bit-luma use in `bolt_det`, `lvfocus`,
`pano`, `stacker`, `sharpstk`.

---

## 2. Library layout in ROM1

The library is split into five code blocks (banners are the only names):

| Range | Banner | Contents |
|---|---|---|
| `0xFFBAB000`–`0xFFBAD400` | — | higher-level "Exif object + JPEG handle" wrapper (tag `BAB0ACBB`/`Exif`), `fmRead` helpers |
| `0xFFBCA3F0`–`0xFFBCAE78` | `jpgShare.c` | allocator, memcpy/strcpy helpers, integer tables |
| `0xFFBCAE78`–`0xFFBD0E00` | `jpgRCore.c` at `0xFFBCAE40` | open/parse/decode/close; DQT/DHT/DRI/APP/SOF/SOS parsers; output dispatch |
| `0xFFBCE878`–`0xFFBCFB64` | `jpgRScal.c` at `0xFFBCE878` | IDCT / scaled IDCT, `jpgRDecodeImage` wrapper |
| `0xFFBCFB64`–`0xFFBD0E00` | `jpgRVLC.c` at `0xFFBCFB64` | Huffman/bit reader, MCU decode, scaled row driver |
| `0xFFBDCA64`–`0xFFBDE8C8` | `jpgRClr.c` at `0xFFBDCA64` | YCbCr→BGR colour conversion tables/routines, line writers |

Note: the `jpgRVLC` and `jpgRCore` ranges overlap because the two object
modules were laid out contiguously; the table at `0xFFBCCFA8` binds functions
from both blocks into the per-component function-pointer slots.

---

## 3. Entry points / API (address, signature, confidence)

`int` return values are Canon HRESULT-style (`0xC0000000`-based). “verified”
means the register usage was read directly in the disassembly.

| Address | Proposed name | Signature (ARM EABI) | Conf. | Notes |
|---|---|---|---|---|
| `0xFFBCA448` | `jpgRAllocCtx` | `ctx *f(const char *owner)` | high | mallocs 0x1BDC, writes `GEPJ` magic, copies owner string to `+0xAD0` |
| `0xFFBCA528` | `jpgRFreeCtx` | `void f(ctx *)` | high | frees per-component arrays, stream, ctx |
| `0xFFBCA7FC` | `jpgRValidate` | `ctx *f(void *h)` | high | checks magic `GEPJ` and size `0x1BDC`; NULL if invalid |
| `0xFFBCAE78` | `jpgROpenFile` | `int f(const char *path, int win_off, int win_len, int flags, void **out)` | med-high | file variant; `r0` = filename (copied into ctx+0xAD0); flags bit2 = don't search prolog, bit3 = don't parse |
| `0xFFBCB028` | `jpgROpenFileEx` | `int f(const char*, int, int, int, int *out1, void **out2)` | low | 6-arg variant, second out gets an offset |
| `0xFFBCB25C` | `jpgRGetAPP1OffsetMemory` | `int f(const void *buf, int z1, int z2, int *offset)` | med | memory variant; finds APP1 (0xFFE1) and returns offset in `*r3`; closes ctx |
| `0xFFBCB3EC` | `jpgRReadPrologFile` | `int f(const char *path, int, int, int *offset, void *scratch)` | low | opens file, checks SOI, reads 6 bytes, returns APP1 offset |
| **`0xFFBCB50C`** | **`jpgROpenMemory`** | **`int f(const void *buf, int size, int flags, void **out)`** | **high** | **the entry we want.** Read-only on `buf` (no copy, no write). flags: bit1 is the only one used (sets `0x2` in ctx flags); pass `0` |
| `0xFFBCB6DC` | `jpgRReadMarker` | `int f(ctx*, int mode, u16 *marker, int *len)` | high | reads a marker + 16-bit segment length; `mode` 0/1 |
| **`0xFFBCB940`** | **`jpgRDecode`** | **`int f(ctx*, const jdesc*, int lines)`** | **high** | row-oriented full decode; `lines` = image height (or remaining) |
| `0xFFBCBAAC` | `jpgRScanToSOI`/reset | `int f(ctx*)` | med | skips markers to next SOS/EOI, handles restart markers |
| `0xFFBCBB90` | `jpgRPrepareAfterSOF` | `int f(ctx*)` | high | continues marker parse to SOS, wires component tables |
| `0xFFBCC718` | `jpgRDequantIDCT` | `void f(s16 *blocks)` | med | dequant + IDCT for one MCU |
| `0xFFBCCFE0` | `jpgRDecodeMCU` | `int f(ctx*)` | high | one MCU: VLC decode + dequant/IDCT + arrange |
| `0xFFBCD178` | `jpgRParseDHT` | `int f(ctx*, int len)` | high | Huffman tables |
| `0xFFBCD2D4` | `jpgRParseSOF` | `int f(ctx*, int len)` | high | writes w/h/ncomp/component records |
| `0xFFBCD57C` | `jpgRParseSOS` | `int f(ctx*, u8 *list, int len)` | high | scan component list + Td/Ta bytes |
| `0xFFBCDA2C` | `jpgRReadBytesBlock` | `int f(ctx*, void *buf, int len, int *done)` | high | raw segment read; logs `jpgReadGetBytesBlock Err!` |
| `0xFFBCDBB4` | `jpgRDecodeRow` | `int f(ctx*, jdesc*, int mcus)` | high | one MCU row → `funcptr(ctx+0x10)` |
| `0xFFBCDCD4` | `jpgRSetOutput` | `int f(ctx*, void *buf, int size)` | med | sets ctx stream memory window; **no callers**, probably superseded by the descriptor |
| **`0xFFBCD694`** | **`jpgRClose`** | **`void/int f(ctx*)`** | **high** | frees coeff buffers, block arrays, extra buffer, stream, ctx |
| **`0xFFBCD898`** | **`jpgRGetSize`** | **`int f(ctx*, u32 *w, u32 *h)`** | **high** | returns `[+0x48]` and `[+0x44]`; fails if ctx flags bit3 set |
| `0xFFBCD8FC` | `jpgRGetMCUInfo` | `int f(ctx*, u32*, u32*)` | med | `[+0x998]`, `[+0x99C]` (MCU w/h in px) |
| `0xFFBCD960` | `jpgRGetNComp` | `int f(ctx*, u32*)` | high | `[+0x50]` |
| `0xFFBCD9A4` | `jpgRGetRestartInterval` | `int f(ctx*, u32*)` | high | `[+0x28]` = DRI restart interval |
| `0xFFBCD9E8` | `jpgRGetPrecision` | `int f(ctx*, u32*)` | med | `[+0x4C]` = 8 |
| **`0xFFBCE8B0`** | **`jpgRDecodeImage`** | **`int f(ctx*, jdesc*, int lines, int scale)`** | **high** | scale 3 = full (calls `0xFFBCB940`); 0..2 = 1/8,1/4,1/2 |
| `0xFFBCF74C` | `jpgRDecodeScaledRow` | `int f(ctx*, jdesc*, int mcus)` | high | scaled row driver (uses ctx+0x14/0x18/0x1C) |
| `0xFFBCF838` | `jpgRSetScale` | `int f(ctx*, int scale)` | high | stores scale in ctx+0x58, picks scaled IDCT pointer |

### 3.1 What the file-based path adds

`jpgROpenFile` (`0xFFBCAE78`) does **not** add EXIF handling. It copies the
filename into the context, opens it with `fopen` (`0xFFCCD038`), checks SOI and
parses exactly like the memory path. The EXIF parsing is a **separate optional
layer** (`0xFFBAC980` `ExifCreateFromJpeg(handle,&exif)`, `0xFFBAC6B8`
`ExifGetIFD`, tag getters) that a decoder user can ignore entirely.
`fmReadJPGFromFile/Memory` only use open + EXIF + get-size + close; they never
decode pixels.

### 3.2 The Exif wrapper (why decode is reachable at all)

`0xFFBAC31C(exif, out_buf, ?)` builds the descriptor `{w,h,w*3,24,3,8,out}`
and calls `0xFFBAC8BC(exif, &desc)`; that function calls
`jpgRDecode(exif->[0x0C], desc, desc->height)` on a tail branch when
`exif->[0x2E] == 6` (JPEG), then `0xFFBAC31C` swaps byte 0 and byte 2 of every
pixel (verified at `0xFFBAC410`–`0xFFBAC43C`). This is the only in-ROM proof
that the descriptor layout above is what Canon itself passes.

---

## 4. Context / object layout (7 132 bytes, `0x1BDC`)

Magic `GEPJ` (`0x4A504547`) at `+0x00`, size `0x1BDC` at `+0x04`.
Offsets below are from the context base; confidence high unless noted.

| Off | Type | Meaning | Evidence |
|---|---|---|---|
| `0x00` | u32 | magic `GEPJ` | `0xFFBCA474`, checked `0xFFBCA810` |
| `0x04` | u32 | 0x1BDC | `0xFFBCA480` |
| `0x08` | u16 | 4 (version?) | `0xFFBCA48C` |
| `0x0A`/`0x0B` | u8 | 1 / 32 | `0xFFBCA484/88` |
| `0x0C` | fn | stage-1 MCU decode (dequant/IDCT/arrange) | set `0xFFBCCF44` |
| `0x10` | fn | colour-convert + output to descriptor | set `0xFFBCCF90` |
| `0x14` | fn | stage-2 (IDCT for scaled path) | set `0xFFBCCF48` |
| `0x18` | fn | output fn for scaled path | set `0xFFBCCF94` |
| `0x1C` | fn | scaled IDCT | set `0xFFBCCF9C` |
| `0x20` | u32 | current/next marker; `0xFFD9` = EOI seen | `0xFFBCD11C`, `0xFFBCCFE4` |
| `0x24` | u32 | SOF marker `0xFFC0..0xFFC3` | `0xFFBCDDF0` |
| `0x28` | u32 | DRI restart interval (MCUs) | `0xFFBCE1F0` |
| `0x2C` | u32 | packed component IDs, normalised | `0xFFBCD4FC` |
| `0x30` | u32 | status/flags (see below) | many |
| `0x38` | u32 | lines already decoded | `0xFFBCB9AC`, updated `0xFFBCBA4C` |
| `0x3C` | u32 | current segment length | `0xFFBCDA68` |
| `0x40` | u32 | current segment bytes consumed | `0xFFBCDA6C` |
| `0x44` | u32 | image **height** | `0xFFBCD304`, getter `0xFFBCD898` |
| `0x48` | u32 | image **width** | `0xFFBCD314` |
| `0x4C` | u32 | sample precision (8) | `0xFFBCD2F4` |
| `0x50` | u32 | number of components | `0xFFBCD328` |
| `0x54` | u32 | ? | — |
| `0x58` | u32 | current scale (0..3) | `0xFFBCF89C` |
| `0x5C` | ptr | extra buffer (`h*ncomp*2`, progressive only) | `0xFFBCCE48` |
| `0x60` | ptr | DC/restart table pointer | `0xFFBCCCAC` |
| `0x554` | array | 4 × 256 B quantization tables (`DQT` writes 64 8/16-bit entries per slot) | `0xFFBCE178` |
| `0x974` | u32 | coeff/block index used by DHT/restart | `0xFFBCD0F8` |
| `0x978` | u32 | total MCUs | `0xFFBCD564` |
| `0x97C` | u32 | MCUs remaining | `0xFFBCD118` |
| `0x980` | u32 | max H sampling | `0xFFBCD528` |
| `0x984` | u32 | max V sampling | `0xFFBCD52C` |
| `0x988` | u32 | maxH*maxV | `0xFFBCD520` |
| `0x98C` | u32 | ncomp*maxH*maxV | `0xFFBCD4F4` |
| `0x990` | u32 | Σ(H*V) over components | SOF parser |
| `0x994` | u32 | maxH*maxV*4 | `0xFFBCD4F8` |
| `0x998` | u32 | MCU width in pixels (maxH*8) | `0xFFBCD530` |
| `0x99C` | u32 | MCU height in pixels (maxV*8) | `0xFFBCD518` |
| `0x9A0` | u32 | ? | — |
| `0x9A4` | u32 | MCU columns | `0xFFBCD568` |
| `0x9A8` | u32 | MCU rows | `0xFFBCD54C` |
| `0x9B0` | ptr | DCT coefficient buffer (`malloc((0x994+2*0x990)<<7)`) | `0xFFBCCD28` |
| `0x9B4`,`0x9B8` | ptr | secondary coefficient areas | `0xFFBCCD54` |
| `0x9BC` | ptr | coeff buffer + `0x990*128` | `0xFFBCCD48` |
| `0x9C0` | ptr | block-pointer array (`0x994*4`) | `0xFFBCCD6C` |
| `0x9C4` | ptr | block-pointer array 2 | `0xFFBCCD80` |
| `0x9C8` | ptr | selected dequant/IDCT entry | `0xFFBCBDD0` |
| `0x9CC`/`0x9EC` | array | per-component records, 44 bytes each (up to 4) | see below |
| `0xA80` | struct | entropy stream/bit-reader (0x12C bytes) | `0xFFBC9878` etc. |
| `0xAD0` | char[] | owner/filename string | `0xFFBCA498` |

Component record (44 bytes, base `0x9EC + i*44`; some routines use aliased
bases `0x9CC+0x24`, `0x9D8+4`):

| Rec off | Meaning | Evidence |
|---|---|---|
| `+0x00` | pointer to this component's quantization table (`ctx+0x554+qsel*256`) | `0xFFBCCCD8` |
| `+0x04` | component ID (from SOF) | `0xFFBCD374` |
| `+0x05` | sampling byte `H<<4 \| V` | `0xFFBCD380` |
| `+0x06` | quant-table selector | `0xFFBCD48C` |
| `+0x08..0x23` | Huffman/dequant table pointers and per-component state (inferred) | `0xFFBCBB90` |

### 4.1 Flags at `+0x30`

| Bit | Meaning | Evidence |
|---|---|---|
| `0x00000002` | caller flag bit 1 (copied by `jpgROpenMemory`) | `0xFFBCB6B8` |
| `0x00000008` | header parse disabled (open flag bit 3) — handle unusable | `0xFFBCAFE4`, checked `0xFFBCB978` |
| `0x00200000` | component IDs are **not** R,G,B (i.e. YCbCr) | `0xFFBCCE9C`–`0xFFBCCEF8` |
| `0x00400000` | Adobe APP14 transform seen | `0xFFBCE0DC` |
| `0x04000000` | output/row state initialised | `0xFFBCDCD4`, `0xFFBCB930` |
| `0x20000000` | opened from memory | `0xFFBCB6C0` |
| `0x20000002` | memory + caller flag bit 1 | `0xFFBCB6B8` |
| `0x40000000` | raw segment read happened / needs DC reset | `0xFFBCB9BC`, `0xFFBCDA80` |
| `0x80000000` | set just before returning unsupported-format | `0xFFBCDB30` (semantics unclear) |

(The stream object has its own flags word at `stream+0x40`: `0x10` = memory mode,
`0x02` = open; do not confuse it with `ctx+0x30`.)

### 4.2 Entropy stream object at `ctx+0xA80` (`0xFFBCA80`)

Confirmed by `0xFFBC9878`–`0xFFBCA24C` and `0xFFBD0CE0`:

| Off | Meaning |
|---|---|
| `+0x00` | 4 KiB file read buffer (file mode) |
| `+0x08` | current read pointer (memory mode: `base+pos`) |
| `+0x0C` | total length (memory mode) |
| `+0x10` | 32-bit bit accumulator |
| `+0x18` | buffer base |
| `+0x1C` | consumed byte count |
| `+0x20` | read-ahead end |
| `+0x2C` | total bytes consumed (restart accounting) |
| `+0x30` | file handle (0 in memory mode) |
| `+0x38` | bytes available in read-ahead |
| `+0x3C` | valid bits in accumulator |
| `+0x40` | flags: `0x10` = memory mode, `0x02` = open |
| `+0x48` | read-ahead index |
| `+0x4C` | error/EOF state |
| `+0x50` | filename (file mode) |
| `+0x150` | 4 KiB read-ahead buffer |

Memory-mode read is implemented at `0xFFBC9ED4` (clamped to `+0x08/+0x0C/+0x1C`),
seek at `0xFFBC9F54`, refill at `0xFFBD0CE0`. Therefore **no over-read past the
supplied buffer** (verified clamp).

---

## 5. Output descriptor (`jdesc`) and pixel format

`jpgRDecode(ctx, desc, lines)` copies 32 bytes of `desc` to its stack. Layout
(confirmed by `0xFFBAC3B8`–`0xFFBAC3E0` building it and by the readers in
`0xFFBDCA9C`/`0xFFBDE70C`):

| Off | Field | Used as |
|---|---|---|
| `+0x00` | `u32 width` | total pixels per line (right-edge clip) |
| `+0x04` | `u32 height` | lines (also overwritten per MCU row by `jpgRDecode`) |
| `+0x08` | `u32 stride` | **bytes per output line** |
| `+0x0C` | `u32 bpp` | 24 for colour (checked only against `ncomp<<3`) |
| `+0x10` | `u32 ncomp` | 3 |
| `+0x14` | `u32 depth` | 8 |
| `+0x18` | `u8 *out` | output buffer, advanced by `mcus*stride` |
| `+0x1C` | `u32` | unused by the codec (Canon leaves it uninitialised) |

Pixel format:

| Components | Bytes/pixel | Layout | Confidence |
|---|---|---|---|
| 3 (YCbCr) | 3 | interleaved **B,G,R** | medium-high |
| 1 (grayscale) | 1 | 8-bit, writer subtracts 128 (`0xFFBDE7C8`) — effectively signed/level-shifted, verify | medium-low |
| 4 (CMYK/YCCK) | 4 (inferred) | by the same family of writers | low |

**Why BGR:** the 3-component converter `0xFFBDCA9C` builds each pixel from
three table lookups: byte 0 = `f(Y,Cb)`, bytes 1/2 = `f(Y,Cr)` (offsets
`+0x15,+0x16,+0x17` etc.). That is the classic B,G,R order. Independently,
Canon's own `0xFFBAC31C` post-processes the decoded buffer with
`swap(byte0, byte2)` before using it, which only makes sense if the codec's
native order is the reverse of what that caller wants. Marked inferred because
the exact table coefficients were not decoded.

The converter uses `desc+0x08` as byte stride and `desc+0x04` as line count
(verified: `ldr r3,[desc,#8]` / `add r4,r4,r3` per row at `0xFFBDD034`).

**Scaling:** `jpgRDecodeImage` (`0xFFBCE8B0`) with scale 3 calls
`jpgRDecode`; scales 0/1/2 call `jpgRSetScale` and then
`jpgRDecodeScaledRow` (`0xFFBCF74C`), which uses `ctx+0x1C/0x14/0x18` and
emits `desc+0x00` pixels per row at `desc+0x18 + x*3`. The scaled entry
expects the caller's descriptor to already describe the **scaled** target
(width/stride); that is inferred from `0xFFBCE98C`–`0xFFBCE9C4` and needs
validation.

---

## 6. Proposed call sequence

```c
/* All addresses are ROM addresses; call with normal ARM EABI. */

typedef struct {
    unsigned int width;    /* +0x00 image width  (scaled width if scaling) */
    unsigned int height;   /* +0x04 image height */
    unsigned int stride;   /* +0x08 bytes per line = width * 3 (or *1) */
    unsigned int bpp;      /* +0x0C 24 for colour, 8 for grayscale */
    unsigned int ncomp;    /* +0x10 3 (or 1) */
    unsigned int depth;    /* +0x14 8 */
    unsigned char *out;    /* +0x18 caller buffer, w*h*3 bytes */
    unsigned int reserved; /* +0x1C 0 */
} eno_desc;

int eno_jpeg_decode(const void *jpg, int len, unsigned char *out,
                    int out_capacity, int *out_w, int *out_h)
{
    void *ctx = 0;
    int r;

    r = ((int (*)(const void*, int, int, void**))0xFFBCB50C)(jpg, len, 0, &ctx);
    if (r) return r;                       /* 0xC0000108 = not a JPEG */

    unsigned int w = 0, h = 0;
    r = ((int (*)(void*, unsigned*, unsigned*))0xFFBCD898)(ctx, &w, &h);
    if (r) { ((void (*)(void*))0xFFBCD694)(ctx); return r; }
    if ((long)w * h * 3 > out_capacity) {
        ((void (*)(void*))0xFFBCD694)(ctx);
        return -ENOSPC;
    }

    eno_desc d = { w, h, w*3, 24, 3, 8, out, 0 };

    r = ((int (*)(void*, const eno_desc*, int))0xFFBCB940)(ctx, &d, (int)h);

    ((void (*)(void*))0xFFBCD694)(ctx);
    *out_w = (int)w; *out_h = (int)h;
    return r;                              /* 0 ok; 0xC0000002 = EOI early */
}
```

Scaled variant (1/8, 1/4, 1/2):

```c
int s = 0;                 /* 0 = 1/8, 1 = 1/4, 2 = 1/2 */
int sw = (w + (1<<(3-s)) - 1) >> (3-s);
int sh = (h + (1<<(3-s)) - 1) >> (3-s);
eno_desc d = { sw, sh, sw*3, 24, 3, 8, out, 0 };
r = ((int (*)(void*, const eno_desc*, int, int))0xFFBCE8B0)(ctx, &d, sh, s);
```

### 6.1 Confidence per step

| Step | Call | Confidence | Why |
|---|---|---|---|
| open RAM buffer | `0xFFBCB50C` | **high** | 5 in-ROM callers, memory mode handled explicitly, SOI check, no file/EXIF use |
| get size | `0xFFBCD898` | **high** | 3 in-ROM callers; fields confirmed in SOF parser |
| descriptor | own struct | **high** | Canon's own `0xFFBAC31C` builds exactly this layout |
| full decode | `0xFFBCB940` | **medium-high** | code path is complete and self-consistent, but has no in-ROM caller; descriptor/row math verified |
| pixel order | BGR888 | **medium** | inferred from lookup chains + Canon's byte swap; not bit-exact decoded |
| scaled decode | `0xFFBCE8B0` scale 0..2 | **medium-low** | separate driver `0xFFBCF74C`; descriptor expects pre-scaled width/stride |
| close | `0xFFBCD694` | **high** | 27 in-ROM callers, frees all pointers |
| error codes | table in §6.2 | **high** for values, **inferred** for names |

### 6.2 Error codes observed

| Value | Meaning (inferred names) | Where |
|---|---|---|
| `0x00000000` | success | — |
| `0xC0000001` | invalid state (e.g. handle was opened with "don't parse") | `0xFFBCB97C` |
| `0xC0000002` | end of image reached (EOI) — **not fatal** | `0xFFBCDC8C`, `0xFFBCF828` |
| `0xC0000008` | out of memory | `0xFFBCAED0` |
| `0xC0000009` | invalid argument / NULL | `0xFFBCAEA8` |
| `0xC0000019` | seek/tell failed | `0xFFBC9924` |
| `0xC000001E` | read failed | `0xFFBCB470` |
| `0xC0000057` | invalid parameter (87) | `0xFFBCAF14` |
| `0xC00000FE` | unsupported JPEG (SOF2/3, sampling >2) | `0xFFBCB9FC` |
| `0xC0000101` | open failed | `0xFFBC98A0` |
| `0xC0000108` | not a JPEG / no SOI | `0xFFBCAFC4` |

`0x80001881` also appears in VLC bit paths (unexpected end of entropy data) —
treat as a decode error.

### 6.3 Call-order requirements (verified)

1. `jpgROpenMemory` must succeed; it parses everything through SOS. The
   stream is left positioned at the first entropy-coded byte.
2. `jpgRGetSize` must be called **before** decoding (it rejects a handle whose
   "parse disabled" flag `0x8` is set; do not pass bit 3 to `jpgROpenMemory`).
3. `jpgRDecode` must be called with `desc+0x18 != NULL`, `desc+0x00 = width`,
   `desc+0x08 = stride`, and `lines = height` (or remaining lines).
   `ctx+0x38` tracks progress, so repeated calls can continue a decode, but
   the caller must advance `desc+0x18` itself for each call. `0xC0000002`
   means "no more data".
4. `jpgRClose` frees the context and all buffers; do not use the pointer after.

---

## 7. Limitations (from code/tables)

* **Baseline / extended sequential only.** `0xFFBCB960` rejects any SOF marker
  above `0xFFC1` with `0xC00000FE`. SOF2 (progressive) and SOF3 (lossless)
  therefore fail, even though the marker parser can read them.
* **Max sampling 2×2.** `0xFFBCDDF4` rejects `maxH > 2` or `maxV > 2`.
  4:1:1 and 4×1 subsampling are unsupported.
* **≤ 4 components**, `0xFFBCDDF4`. 3-component YCbCr is the normal path;
  4-component CMYK/YCCK uses a different stage-1 routine.
* **8-bit samples only** (`0x4C` is stored but not checked; 12-bit would
  produce wrong IDCT scaling).
* **Huffman only.** No arithmetic-decoding (DAC) support was found; the
  `0xFFBCE104` parser is DQT, not DAC.
* **No luma-only output for colour JPEGs.** 3 components ⇒ 3 bytes/pixel.
  To get a small grayscale image, decode a grayscale JPEG or scale down.
* **Full-frame output buffer required.** The codec writes `w*h*3` bytes
  (or the scaled size) with `desc+0x08` stride; there is no bounds check
  beyond width/height clamping.
* **Output is BGR** (inferred), so a byte swap is needed for RGB consumers.
* **No in-ROM caller / no in-ROM test coverage.** Anything that goes wrong is
  a new failure mode, not a Canon-validated one.
* **Uses Canon `malloc`/`free`** (`0xFFD12088` / `0xFFD120B4`) for ~10–12 KiB.
  In an ML module this must not race with or exhaust Canon's heap.
* **Not proven re-entrant across tasks.** It looks context-only (no globals
  were found in the decode path), but a single context is obviously not safe
  to share between tasks.

---

## 8. Risks / effort

**Risks**

1. **Dead-code risk.** The decode half is unreferenced in 1.1.0. It may
   contain bugs that Canon never hit, or have been compiled with options that
   assume a different allocator/ABI. Static analysis cannot rule this out.
2. **Crash blast radius.** A bad descriptor or a JPEG with a legal-but-unusual
   feature (huge dimensions, missing DHT, 4:1:1, progressive) can make the
   codec write through a bad function pointer or overflow the caller's buffer.
   Start with a small (160×120) embedded JPEG and a generous buffer.
3. **Memory.** 3 bytes/pixel is 3× picojpeg's grayscale output. Full-size
   450D frames (4272×2848 → 36 MB) are not practical; 1/8 (570 KiB) is.
4. **Cache.** The decoder writes with the CPU; if the consumer later DMAs the
   buffer, `clean_d_cache()` is required (as the existing romjpeg probe does).
5. **ABI.** All calls are plain ARM (no Thumb), `r0-r3` + stack arguments,
   `lr` return; the ROM is compiled for ARMv5TE. Calling from an ML module is
   the same as the existing `Dp_*` probes.

**Effort estimate**

* Probe module that opens a small embedded JPEG from RAM, decodes to a
  `fio_malloc` buffer, checks dimensions/first pixels and dumps a PPM:
  **~0.5–1 day**, reusing the existing `modules/romjpeg` harness.
* If the probe works: wrap it behind a `ml_jpeg_decode()` API, add fallback to
  picojpeg, benchmark and validate on real 450D JPEGs (4:2:2, 4:2:0, EXIF,
  restart markers): **+2–3 days**.
* If the probe fails (hang/crash/wrong pixels): debugging a dead obfuscated
  codec statically is expensive; budget **3–5 days** before abandoning it in
  favour of picojpeg.

**Recommendation:** try it. The API is unusually clean for a ROM codec
(memory buffer in, RGB buffer out, explicit close), and the risk can be
contained in a probe module. But keep picojpeg as the default path until the
ROM decoder has been validated on real images, and use it mainly for
*downscaled* colour previews (1/8 or 1/4), not for full-resolution or
luma-only work.

---

## 9. Hardware benchmark (2026-11-11)

The embedded 160×120 baseline JPEG was decoded on the 450D with the
`romjpeg` probe.  Times are wall-clock around the decode call only, not file
I/O or menu transitions.

| Decoder | Output | Time |
|---|---|---|
| EnoJPEG4 `jpgRDecode` | 160×120 BGR, 57 600 B | **96 ms** |
| EnoJPEG4 `jpgRDecodeImage` scale 2 | 80×60 BGR, 14 400 B | 29 ms |
| EnoJPEG4 `jpgRDecodeImage` scale 1 | 40×30 BGR, 3 600 B | 12 ms |
| EnoJPEG4 `jpgRDecodeImage` scale 0 | 20×15 BGR, 900 B | 15 ms |
| picojpeg2 RGB | 160×120 RGB, 57 600 B | **35 ms** |
| picojpeg2 luma-only | 160×120 luma, 19 200 B | **18 ms** |

The 1/8 EnoJPEG4 result is noise-dominated; per-call overhead is significant
at that size.

Implications for the current ML modules:

- `pano` needs luma; picojpeg luma-only is ~5× faster than EnoJPEG4.
- `stacker` alignment uses picojpeg `reduce=1` (DC-only, 1/8-scale luma), which
  is faster still because it skips the IDCT.
- `stacker` RGB thumbnails are faster with picojpeg full RGB (35 ms) than with
  EnoJPEG4 full BGR (96 ms).
- EnoJPEG4's only advantage is **scaled colour** output, which picojpeg cannot
  produce in its reduced modes.  That is a niche, not a general replacement.

Conclusion: keep picojpeg2 as the production decoder.  EnoJPEG4 is validated
as a working ROM fallback/experiment, but it is not a performance win for the
current stacker/pano workloads.



## 10. Evidence list

Disassembly saved under `disasm/` (objdump `-D -b binary -m armv5te
--adjust-vma=0xFF800000`):

| File | Range | Purpose |
|---|---|---|
| `eno_stream.txt` | `0xFFBC9440`–`0xFFBCA050` | file wrappers, memory-mode read/seek, bit-reader reset |
| `eno_ctx_alloc.txt` | `0xFFBCA3E0`–`0xFFBCA5C0` | `jpgRAllocCtx`/`jpgRFreeCtx`, magic `GEPJ` |
| `eno_open.txt` | `0xFFBCAE30`–`0xFFBCB720` | `jpgROpenFile`, `jpgROpenMemory`, APP1 helpers |
| `eno_helpers.txt` | `0xFFBCB720`–`0xFFBCBB90` | marker/segment helpers, `jpgReadGetBytesBlock` |
| `eno_prepare.txt` | `0xFFBCBB90`–`0xFFBCBE08` | post-SOF setup, per-component wiring |
| `eno_decode_entry.txt` | `0xFFBCB940`–`0xFFBCBB90` | `jpgRDecode` main loop + descriptor copy |
| `eno_parse_ctx.txt` | `0xFFBCCB80`–`0xFFBCD6F4` | parse entry, DQT/DHT functions, MCU decode, size getters, close |
| `eno_decode_row.txt` | `0xFFBCDBB4`–`0xFFBCDD8C` | `jpgRDecodeRow` + its descriptor use |
| `eno_markers.txt` | `0xFFBCDE20`–`0xFFBCE220` | marker loop and APP0/APP14/DQT/DRI dispatch |
| `eno_decode_image.txt` | `0xFFBCE8B0`–`0xFFBCEA30` | `jpgRDecodeImage` (scale dispatcher) |
| `eno_scaled_row.txt` | `0xFFBCF74C`–`0xFFBCF8F0` | scaled row driver, `jpgRSetScale` |
| `eno_vlc_color_dispatch.txt` | `0xFFBD0000`–`0xFFBD0E00` | VLC block decode, bit reader |
| `eno_color_ycbcr.txt` | `0xFFBDCA9C`–`0xFFBDD0C0` | 3-component YCbCr→BGR converter |
| `eno_color_gray.txt` | `0xFFBDE70C`–`0xFFBDE860` | 1-component writer |
| `eno_exif_decode.txt` | `0xFFBAC31C`–`0xFFBAC450` | Canon's own descriptor build + BGR→RGB swap |
| `eno_exif_api.txt` | `0xFFBAC980`–`0xFFBAD0D0` | Exif create/parse/accessors |
| `eno_core_full.txt` | `0xFFBCA3E0`–`0xFFBD0E00` | full core block (searchable) |

Other evidence:

* `0xFFBCCFA8`–`0xFFBCCFDC`: the function-pointer table that selects
  stage-1/stage-2/colour/scaled routines (`0xFFBCBE08`, `0xFFBCC498`,
  `0xFFBCC5D8`, `0xFFBCDD64`, `0xFFBCEA30`, `0xFFBCF034`, `0xFFBCF164`,
  `0xFFBDCA9C`, `0xFFBDD0B0`, `0xFFBDDF00`, `0xFFBDE14C`, `0xFFBDE70C`,
  `0xFFBDD620`, `0xFFBCF8EC`).
* `0xFFBCA840`–`0xFFBCAE30`: 16-bit clamp/lookup tables used by the IDCT
  (`0xFF80FF80` …).
* `0xFFBDB964` (Cb offset table), `0xFFBDC164` (Cr offset table),
  `0xFFBDC7E4` (Y base/clamp table): colour-conversion lookup tables.
* `BL`/branch scan of the whole ROM: only the following external references
  into `0xFFBCA000`–`0xFFBD0E00` exist: `0xFFBCAE78` (8×), `0xFFBCB25C` (2×),
  `0xFFBCB3EC` (1×), `0xFFBCB50C` (5×), `0xFFBCB6DC` (1×), `0xFFBCD694` (27×),
  `0xFFBCD898` (3×), `0xFFBCDA2C` (2×), plus internal helpers
  `0xFFBCA1AC/24C/3C0/3F0/7FC`. No external branch or literal pointer to
  `0xFFBCB940` or `0xFFBCE8B0` exists; they are reached only from
  `0xFFBAC920` / `0xFFBCE8CC` (in-block) — hence the "dead decode path"
  finding.
* `0xFFBCB940` callers: `0xFFBAC920` (tail branch, Exif wrapper) and
  `0xFFBCE8CC` (call in the scale==3 branch). `0xFFBAC8BC` caller:
  `0xFFBAC3E4`. `0xFFBAC31C` callers: none.

Toolchain: `/home/$HOME/work/tc/gcc-arm-none-eabi-10.3-2021.10/bin/arm-none-eabi-objdump`.
ROM: `/home/$HOME/work/ROM1.BIN` (`md5 e7d8eb6e1ef7cf606e057edf928afb8e`).
