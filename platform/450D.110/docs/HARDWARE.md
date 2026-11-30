# 450D hardware

What this port actually runs on: only facts that are **in this tree**
(file cited) or **measured on this body** (doc cited).  Anything commonly
quoted but not verifiable here is marked *not verified*.  The feature matrix
(what the port enables) is PITFALLS section 10; this file is about the machine.

## 1. SoC, CPU and firmware

| Item | Value | Source |
|---|---|---|
| Image processor | Canon DIGIC III generation | PITFALLS 3.16b, 15.5 |
| CPU core | ARMv5TE, ARM926EJ-S class | `-march=armv5te` (`Makefile.setup`), `-mtune=arm926ej-s` (`platform/450D.110/Makefile`) |
| Data width / endianness | 32-bit, little-endian | `.mo` files are validated as ELF32 LSB (`src/module.c`) |
| FPU | none; builds are soft-float | no `-mfpu`/`-mfloat-abi`; `-fsingle-precision-constant`, `-ffast-math` (`Makefile.setup`) |
| Hardware divide | none (ARM9) | PITFALLS 3.21 |
| Cache control | CP15 (`c7` clean/flush, `c6` regions, `c2` cacheable regions) | `src/arm-mcr.h`, `src/cache_hacks.h` |
| Clock | DIGIC III class, about 400 MHz | **not verified** (see below) |
| Firmware | 1.1.0, `e5kr4109.fir`, firmware base `0xFF810000` | `platform/450D.110/Makefile.platform.default` |
| OS | VxWorks | `CONFIG_VXWORKS` (`platform/450D.110/internals.h`) |

### The CPU clock is not read by ML

Nothing in this tree reads a PLL, clock-control register or cycle counter, so
the clock cannot be quoted from the source.  The "about 400 MHz" above is the
DIGIC III class figure; treat it as *not verified* until measured on the body.

How to measure it without a datasheet: run a fixed-count ALU loop (avoid
memory and function calls so the count is the loop body only), time it with
the 1 MHz system timer (`TIMER_GET_VALUE()`, `src/shoot.c`), and compute
`cycles = time_us * clock_mhz`.  Repeat with two different loop counts to
cancel the timer's 1 us granularity.

### What "VxWorks" changes for code

- RAM is mapped twice: cacheable at `0x0xxxxxxx`, uncached at
  `| 0x10000000` (bit 28).  The DryOS bit-30 alias (`| 0x40000000`) does not
  apply here (`UNCACHEABLE()`/`CACHEABLE()` in `src/mem.h`).
- Allocators are Canon's (`AllocateMemory`/`FreeMemory`, `alloc_dma_memory`,
  the shooting-buffer suites), not a libc heap.  `malloc()`, `fio_malloc()`,
  `shoot_malloc()` and `srm_malloc()` are policy wrappers over them
  (`src/mem.h`, `src/mem.c`, `src/exmem.c`).

## 2. Memory map

| Range | Use | Source |
|---|---|---|
| `0x00000000`..`0x07FFFFFF` (at least) | SDRAM seen by the ARM; Canon heaps, ML, shoot buffers | boot trace addresses (below) |
| `0x00800000` | `AUTOEXEC.BIN` load address; accessed uncached as `0x10800000`, FIR at `0x10800120` | `Makefile.platform.default` |
| `0x00980000`..`0x00A00000` | ML image and data (512 KB window); `RESTARTSTART` = `0x00980000` | `Makefile.platform.default`, `platform/450D.110/init.c` (reserve 512 KB) |
| `0x00A00080`, `0x00A14E40`, `0x00A1D400` | Canon L/M/S frame origins (read as `0x10A...` uncached) | `docs/investigations/picture-style/README.md` |
| `0x0DCEFC64` (physical) | LiveView YUV buffers, see section 4 | PITFALLS 3.16b |
| `0x05xxxxxx` | SRM / shooting-job buffer (`srm_malloc`) | `src/mem.c` region labels, PITFALLS 15A.1 |
| `0x07xxxxxx` | `shoot_malloc` and the TCC relocate block; top of the first bank | PITFALLS 15.5, 15.8a |
| `0xFF800000`..`0xFFFFFFFF` | ROM1/flash (8 MB); Canon's firmware base (`ROMBASEADDR`) is `0xFF810000` | PITFALLS 3.7 |
| `0xC0000000`.. | memory-mapped registers (timer, LEDs, EDMAC) | `consts.h`, sections 4 and 5 |

Notes:

- RAM is not probed.  The highest physical address ML has allocated in a boot
  trace is the end of the 12-module relocate block, `0x07D8F064` (about
  126 MB), so the first bank is at least 128 MB.  The LiveView YUV buffers live at about
  `0x0DCEFC64`, which implies a second bank and a 256 MB total - *not
  verified*, ML never asks Canon for the size.  `Debug -> Free Memory` with
  SET on the shoot item (`src/mem.c`, `guess_free_mem_task`) is the supported
  way to measure what the shooting-buffer allocator really has.
- The ML window is hard-limited to `0xA00000`: `_bss_end` must stay below it
  and is printed in every boot trace (`core init: bss_end=...`).  It was
  `0x9ED480` when this file was written.
- Boot-time free space for the two small Canon pools is in the same line:
  `mfree` (Canon `malloc`, about 766 KB) and, per `add start` line, `afree`
  (`AllocateMemory`, about 1.2 MB).  Both are tiny compared with the shoot
  buffers, which is why module/relocate budgets are enforced (PITFALLS 15.8a).
- Access through `MEM(x)` is Canon's low-memory convention (`src/mem.h`); a
  pointer with `0x10000000` set is the uncached view of the same DRAM.

## 3. Caches

| Item | Value | Source |
|---|---|---|
| Cache line | 32 bytes (8 words / 8 instructions) | `src/cache_hacks.h` |
| Size assumed by ML | 8 KB I/D, 4-way set associative | `CACHE_SIZE_BITS 13` in `src/cache_hacks.h` (the CP15 comment lists 8 KB for the 550D) |
| Whole-D clean+invalidate | 4 address segments x 32 lines, plus a write-buffer drain | `clean_d_cache()`, `src/arm-mcr.h` |
| Measured cost of `clean_d_cache()` | 0-1 ms | PITFALLS 3.20 |

Measured cache/alias behaviour on this body (PITFALLS 3.20):

- reading a 130 KB DMA-written LiveView JPEG through the **uncached** alias
  and copying it took 25-140 ms; `clean_d_cache()` plus a **cacheable** alias
  and a cacheable destination took about 3 ms;
- the 86 KB BMP overlay is the exception: writing it through the cacheable
  alias cost 19-33 ms plus a flush, versus 8-29 ms uncached - use the plain
  uncached copy for the BMP;
- `ml_dma_snapshot()` / `ml_dma_commit()` (`src/mem.h`) are the helpers for a
  DMA boundary: snapshot after a DMA read, commit before a DMA consumes CPU
  writes.  They are global cache maintenance, so call them once per boundary,
  never per pixel or per JPEG MCU.

FIO and DMA may write up to a sector past the requested size, so buffers that
are read into must carry slack (PITFALLS 15.2b).  The cache patches used for
ROM patching assume the 8 KB / 4-way geometry above (`src/cache_hacks.h`,
PITFALLS 3.5); if a body measured differently, those patches need the real
`CACHE_SIZE_BITS`.

## 4. Display and imaging path

| Item | Value | Source |
|---|---|---|
| Sensor | 12.2 MP, 4272x2848, APS-C | PITFALLS 10; `internals.h` (`CONFIG_FULLFRAME` not defined) |
| Movie mode / H.264 | none | PITFALLS 10 |
| LiveView stream | 848x560 JPEG, the only live image source | PITFALLS 10, 3.18 |
| LV JPEG registers | `MEM(0x8304)` = size, `MEM(0x8308)` = buffer (observed `0x174040C8`) | PITFALLS 3.18 |
| LV YUV buffers | 1024x680 UYVY, pitch 2048, 1,392,640 B each, two buffers `0x154000` apart | PITFALLS 3.16b (`YUV422_LV_BUFFER_1 = 0x1DCEFC64` in `consts.h`; the base was borrowed from another port but reads there produce the image) |
| BMP overlay | 720x480, 4 bits per pixel, 86,400 B (360x240 bytes, 2x2 pixels packed) | `BMP_VRAM_SIZE` in `src/bmp.h`, `docs/PHOTO_MODE_WINDOWS.md` |
| BMP pointer | `MEM(0x30970)` (`bmp_vram_real()`); it alternates, re-read it | `src/bmp.c`, PITFALLS 3.7 |
| Winsys redraw gate | `MEM(0x4D9C)` (`WINSYS_BMP_DIRTY_BIT_NEG`) | PITFALLS 3.7 |
| EDMAC registers | `0xC0F0400C + channel * 0x100` (`SetEDmac` programs eight words) | `docs/investigations/capture-yuv-hook/README.md` |
| Touchscreen | none | PITFALLS 10 |

Consequences:

- The LV YUV buffers are written by DMA: read them through the uncached
  alias, or snapshot the cache first (PITFALLS 3.16b and section 3 above).
- The BMP is a shared 4-bit drawing surface, not a hardware plane; Canon
  repaints it and can erase ML's overlay between frames (PITFALLS 3.20).
- A direct ARM `B` reaches only +-32 MB, so a module at `0x17xxxxxx` cannot
  branch into a `0xFFxxxxxx` ROM address; use a trampoline (PITFALLS 15.5).
- The hardware JPEG encoder is a DIGIC block reached through ROM wrappers,
  not a CPU library; see `docs/ROM_JPEG_OPTIMIZATIONS.md`.

## 5. Card, timers, LEDs

| Item | Value | Source |
|---|---|---|
| Card | one SD/SDHC slot, mounted as `B:` | PITFALLS 10 |
| File I/O | Canon's FIO/FSFAT wrappers; paths are `B:/...` | `src/fio-ml.h` |
| System timer | `0xC0242014`, 20-bit, about 1 MHz (rollover every ~1.05 s) | `TIMER_GET_VALUE()`/`TIMER_MAX` in `src/shoot.c` |
| Blue LED | `0xC02200E8` | `platform/450D.110/consts.h` (`CONFIG_BLUE_LED`) |
| Red LED | `0xC02200E0` | `platform/450D.110/consts.h` |
| Power save | `DisablePowerSave` is called during init | `platform/450D.110/init.c` |

- ML's milliseconds/seconds clocks are derived from the 1 MHz timer, not from
  a Canon clock API (`milliseconds_clock` in `src/shoot.c`).
- `[SD] sdTrySendCommand1: Timeout` and `[CFS] Mini Info. (0x1000000e)`
  appear in Canon logs without a card fault; do not replace the card on those
  lines alone (PITFALLS 2.4).
- The PTP init hijack is disabled (`// #define CONFIG_PTP` in
  `platform/450D.110/init.c`).

## 6. What this means for ML code

- No hardware divide: never divide inside a per-pixel/per-sample/per-MCU
  loop.  Precompute maps (`ml_scale_map_1d()`/`ml_scale_edges_1d()`,
  `src/imath.h`) or use fixed-point.  Check with
  `arm-none-eabi-objdump -d foo.o | grep __aeabi_idiv` (PITFALLS 3.21).
- No FPU: single-precision soft-float.  Keep floating point out of hot loops
  and out of code that runs in Canon tasks.
- Uncached memory is slow: snapshot DMA-written images into a cacheable
  buffer once per frame, not per pixel, and measure with the 1 MHz timer.
- 32-byte cache lines and DMA overruns: leave slack on every FIO read buffer
  and keep DMA buffers 32-byte aligned (PITFALLS 15.2b).
- Only 512 KB of address space: `_bss_end` is checked at boot and the module
  relocate block is budgeted (`MODULE_RELOCATE_MAX_KB`, PITFALLS 15.8a).
- The VxWorks alias bit is 28; a `| 0x40000000` test or store does not mean
  "uncached" here (PITFALLS 15A.4).

## 7. Not verified in this tree

- CPU clock frequency (see section 1).
- Total SDRAM (at least 128 MB observed; the LV YUV address suggests 256 MB).
- Real I/D cache size (ML assumes 8 KB / 4-way).
- Sensor ADC bit depth and the panel's physical size; nothing in the port
  depends on either yet.
