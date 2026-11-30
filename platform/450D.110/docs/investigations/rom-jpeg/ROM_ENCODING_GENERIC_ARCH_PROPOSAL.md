# Generic ML JPEG encoding architecture — proposal

Status: **proposal only; current code is unchanged.**

This document records a possible ML-core architecture for hardware JPEG
encoding.  The 450D type-7 encoder is already in core as a 450D-specific API
(`src/jpeg-rom.h`, `platform/450D.110/jpeg-rom.c`,
`FEATURE_ROM_JPEG_ENCODER`).  This proposal separates the portable parts from
the platform backend so other ports can add JPEG encoding without changing
modules.

## Why

The 450D implementation currently exposes platform-specific functions
directly to modules:

```c
jpeg_rom_encode_yuv(...);
jpeg_rom_rgb_to_yuv_inplace(...);
jpeg_rom_encode_rgb_inplace(...);
```

That works, but:

- modules reference 450D-specific symbols;
- `checkdep.py` therefore marks them as 450D-only;
- the RGB→YUV converter is duplicated conceptually with any future port;
- there is no runtime way for a module to ask “does this port have an
  encoder?”;
- a port with a different encoder (capture encoder, JpCore variant, software
  encoder) would have to expose the same 450D names or modules would need
  port-specific code.

The goal is a generic ML API with a platform backend.

## Non-goals

- Do not change the current 450D implementation in this proposal.
- Do not add hardware JPEG **decoding** to this API.  The production decoder
  remains picojpeg; the hardware decoder path is a separate, less stable
  project.
- Do not assume another port’s `ENCODE_StartEncodeJpeg` is a generic
  YUV→JPEG API.  It may be capture-only.  Each port must verify its own
  backend.
- Do not promise 4:2:0 output.  The 450D hardware output is 4:2:2 in the
  tested paths.

## Two layers

```text
modules (stacker, sharpstk, future modules)
        |
        v
generic core API          src/jpeg-encode.c / .h
  - backend registry
  - RGB24 -> packed 12bpp YUV converter
  - in-place buffer/tail handling
  - runtime availability
        |
        v  backend->encode_yuv()
platform backend          platform/<CAMERA>/jpeg-backend.c
  - ROM / hardware / capture encoder calls
  - platform safety checks
  - timeout and buffer constraints
```

### Layer 1: generic core API

Always compiled into ML core, on every port.

Proposed header: `src/jpeg-encode.h`

```c
#ifndef _jpeg_encode_h_
#define _jpeg_encode_h_

#include <stdint.h>

#define JPEG_ENCODE_OK          0
#define JPEG_ENCODE_EINVAL     -1
#define JPEG_ENCODE_EBUSY      -2
#define JPEG_ENCODE_EUNSAFE    -3
#define JPEG_ENCODE_ENODRIVER  -4
#define JPEG_ENCODE_EPOST      -5
#define JPEG_ENCODE_ETIMEOUT   -6
#define JPEG_ENCODE_EFAIL      -7
#define JPEG_ENCODE_EALIGN     -8
#define JPEG_ENCODE_ENOSYS     -9

typedef struct
{
    const char *name;

    /* Encode the canonical packed 12bpp YUV buffer. */
    int (*encode_yuv)(const uint8_t *yuv, int w, int h,
                      uint8_t *jpg, uint32_t max_bytes,
                      uint32_t *out_size);
} jpeg_encoder_backend_t;

void jpeg_encoder_register(const jpeg_encoder_backend_t *backend);
const jpeg_encoder_backend_t *jpeg_encoder_active(void);
int jpeg_encode_available(void);

int jpeg_encode_yuv(const uint8_t *yuv, int w, int h,
                    uint8_t *jpg, uint32_t max_bytes,
                    uint32_t *out_size);

int jpeg_rgb_to_yuv_inplace(uint8_t *rgb, int w, int h);

int jpeg_encode_rgb_inplace(uint8_t *rgb, int w, int h,
                            uint32_t alloc_bytes, uint32_t max_bytes,
                            int *out_w, uint8_t **jpg_out,
                            uint32_t *out_size);

#endif
```

The generic layer owns:

- the canonical input format:

  ```text
  one 6-byte group per 4 horizontal pixels in a row:
      U, Y0, V, Y1, Y2, Y3
  row stride = width * 3 / 2
  signed U/V, 0 = neutral
  ```

- the RGB→YUV converter (optimized unrolled loop + 16-bit stores);
- padding the width to a multiple of 4;
- using the free tail of an RGB allocation as the JPEG output;
- 32-byte alignment checks and `JPEG_ENCODE_EALIGN`;
- backend dispatch and `JPEG_ENCODE_ENOSYS` when no backend is registered.

It does **not** know about Canon globals, IMPD queues, JpCore registers or
playback state.

### Layer 2: platform backend

A port provides a `jpeg_encoder_backend_t` and registers it during init.

450D example:

```c
static int jpeg_rom_encode_yuv(const uint8_t *yuv, int w, int h,
                               uint8_t *jpg, uint32_t max_bytes,
                               uint32_t *out_size)
{
    /* type-7 queue, driver handle, safety checks, timeout handling */
}

const jpeg_encoder_backend_t jpeg_rom_backend =
{
    .name = "450D-IMPD",
    .encode_yuv = jpeg_rom_encode_yuv,
};

static void jpeg_rom_register_backend(void)
{
    jpeg_encoder_register(&jpeg_rom_backend);
}
INIT_FUNC(__FILE__, jpeg_rom_register_backend);
```

The backend keeps the platform-specific behavior:

- 450D: `IMPD_ExecuteJpegEncoding` type-7 job, PackMemory-free YUV input,
  `Dp_GetImagePlayDriverResource`, `PostMessageQueue`, callback wait.
- 450D safety: refuse when `PLAY_MODE`, `RECORDING`, menu shown, or
  `job_state_ready_to_take_pic()` is false; permanent stuck flag on timeout.
- Other ports: whatever their encoder needs.

Registration uses ML’s existing `INIT_FUNC` mechanism, which is already used
throughout the core.  If no backend registers itself,
`jpeg_encode_available()` returns false.

## Feature gating

Use one generic per-port feature macro:

```c
#define FEATURE_JPEG_ENCODER
```

in `platform/<CAMERA>/features.h`.

- The 450D defines it.
- Other ports define it only after a verified backend exists.
- The generic API still exists when the macro is not defined; it simply has
  no backend and returns `JPEG_ENCODE_ENOSYS`.
- Modules can therefore be built for every port without port-specific
  encoder symbols.

The existing 450D macro `FEATURE_ROM_JPEG_ENCODER` can be renamed to
`FEATURE_JPEG_ENCODER`, or kept as a 450D alias during migration.

## Module behavior

`stacker` and `sharpstk` should use only the generic API:

```c
if (!jpeg_encode_available())
    return 0;                       /* keep BMP-only output */

int jpg_w = w;
uint8_t *jpg = 0;
uint32_t size = 0;

int r = jpeg_encode_rgb_inplace(rgb, w, h, alloc_bytes, 0,
                                &jpg_w, &jpg, &size);
if (r != JPEG_ENCODE_OK)
    return 0;
```

The BMP fallback remains:

- if no backend is available, write BMP;
- if the backend returns an error before consuming RGB, write BMP;
- if the in-place conversion has already consumed RGB, do not attempt BMP.

The Output menu can:

- show `BMP / JPEG / BMP+JPEG` when `FEATURE_JPEG_ENCODER` is defined, or
- show BMP-only when it is not, or
- always show the choices and warn “JPEG unavailable” at runtime.

`checkdep.py` would then see only `jpeg_encode_*` symbols, which are present
in every port’s `magiclantern.sym`.  Modules would no longer be marked
450D-only because of the encoder.

## Other ports

Hints already present in the tree:

| Port | Hint | Interpretation |
|---|---|---|
| 5D3, 6D, 700D, EOSM | commented `ENCODE_StartEncodeJpeg` | Canon encode routine exists, likely capture path; needs format/context verification |
| 1100D, 600D, 7D | `GetJpegBufForLV`, `GetJpegSizeForLV` | LiveView JPEG buffer APIs, not a generic YUV encoder |
| 40D | no JPEG stubs; no ROM dump in workspace | Likely has an encoder, but type-7/Dp/JpCore path unconfirmed |
| 450D | full mapping validated | `FEATURE_JPEG_ENCODER` |

A port can implement a backend only after confirming:

1. the encoder accepts the canonical packed 12bpp YUV buffer, or can be
   adapted to it;
2. the call is safe outside playback/capture;
3. buffer ownership and completion are understood;
4. the output is a valid JPEG and the sampling/dimensions are correct.

If a port’s encoder only works inside the capture pipeline, it should not
register a generic backend.  The module remains BMP-only.

For the 40D specifically, the next step is to obtain a 40D 1.1.1 ROM dump and
repeat the 450D string/xref mapping (`[PBJEN]`, `ExecuteJpegEncoding`,
`JpCore`, `jp56_jpeg`, `Dp_YuvToJpeg`).  Do not reuse 450D addresses.

## Decode is separate

Picojpeg remains the production decoder.  A future symmetric design could
add a `jpeg_decode_*` backend with a picojpeg fallback, but that is not part
of this proposal.  In particular, the 450D hardware decode path is not
production-ready.

## Implementation order

1. Add `src/jpeg-encode.c/h` with the generic API and backend registry.
2. Move the RGB→YUV converter from `platform/450D.110/jpeg-rom.c` into the
   generic layer.
3. Reduce `platform/450D.110/jpeg-rom.c` to the backend and register it with
   `INIT_FUNC`.
4. Add `jpeg-encode.o` to generic `ML_SRC_OBJS`; keep the 450D backend in
   `ML_SRC_EXTRA_OBJS`.
5. Rename `FEATURE_ROM_JPEG_ENCODER` to `FEATURE_JPEG_ENCODER` (or alias it).
6. Update `stacker`, `sharpstk`, and the `romjpeg` probe to call the generic
   API.
7. Rebuild core and modules; verify `checkdep.py` shows the modules as
   portable across ports with no encoder dependency.
8. Document the backend interface for future ports.

## Testing

- 450D: same RGB size probe, roundtrip probe, and real stacker JPEG output.
- 450D: verify `jpeg_encode_available() == 1`, backend name in logs.
- A port without a backend: build core/modules and confirm BMP-only output,
  no undefined symbols, and `checkdep.py` portability.
- If a second port gets a backend: repeat the encoder correctness tests with
  a known image before enabling JPEG output in modules.

## Open questions

1. Should the backend advertise capabilities (max width/height, input
   formats, output subsampling, EXIF support)?
2. Should `jpeg_encode_rgb_inplace` allocate an aligned scratch buffer when
   the caller's RGB buffer is not 32-byte aligned, or should modules allocate
   aligned accumulators?
3. Is a capture-only encoder on another port usable for module buffers, or
   does it require Canon capture task context?
4. Should the feature macro be `FEATURE_JPEG_ENCODER` or
   `FEATURE_HW_JPEG_ENCODER` to distinguish a hypothetical software backend?
