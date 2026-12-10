# Picture Style resources

These `.PST` files are independent card resources.  The module no longer
compiles a built-in table; it scans `B:/ML/PSTYLES/*.PST` at runtime.

The source filenames are descriptive and define the order in the card package.
On the card they are copied as `CODE.PST` using the `code=` value (4 characters
A-Z/0-9).  The module's Style menu order follows the card directory order; the
persisted selection uses the 4-character code, not the index.

```sh
# From the ml450d tree root; adjust the dist path to your package
python3 modules/ps_post/styles/build_styles.py --dist ../dist/ML450D/ML/PSTYLES

# Regenerate the PC editor preset array from the same files
python3 modules/ps_post/styles/build_styles.py --html

# Validate only
python3 modules/ps_post/styles/build_styles.py
```

The build script rejects duplicate codes, empty/invalid codes and out-of-range
values before copying.

`pst_editor.html` in this directory is the single-file PC editor for the same
`.PST` files.  After changing any `.PST`, run `build_styles.py --html` to
regenerate its preset array.

An optional progress-page icon can sit next to a style source as
`<stem>.bmp`.  `build_styles.py --dist` copies it to `CODE.BMP`; the module
decodes uncompressed 4/8/24/32-bit BMPs directly and maps their colours to
the ML 16-colour palette.  Without an icon, the progress page draws a
generated film strip from the style's own colours.

`PS_MAX_USER_STYLES` is 32; the 14 distributed styles leave room for user
styles.  The module loads only the first `*.PST` files it finds in the folder
and stops at 32.

## Current tuning

The reference styles stay conservative:

- Standard: neutral colour, sharpness 3.
- Neutral / Faithful: neutral and sharpness 0, so the capture hook can use the
  `ON no-op` fast path.
- Monochrome: neutral mono, sharpness 3.

The film looks use the newer fields:

| Style | Vibrance | Split shadow | Split highlight | Mono tone | Sharp threshold |
|---|---:|---|---|---|---:|
| Portrait | +20 | 1,0,0 | 5,2,-2 | - | 4 |
| Landscape | +64 | -2,0,3 | 3,1,-2 | - | 4 |
| Kodak Gold 200 | +64 | 2,0,-2 | 10,4,-6 | - | 5 |
| Classic Chrome | -38 | -4,0,6 | 3,1,-3 | - | 5 |
| Vision3 250D | +26 | -2,0,4 | 4,2,-2 | - | 4 |
| Kodak 2383 | +51 | -4,0,8 | 10,3,-6 | - | 5 |
| Kodak Tri-X 400 | 0 | - | - | 6,3,-4 | 6 |
| CineStill 800T | +38 | -6,-2,10 | 8,4,-6 | - | 4 |
| Kodak Portra 800 | -26 | 1,0,-1 | 6,3,-4 | - | 5 |
| Newspaper | 0 | - | - | 0,0,0 | 8 |

Vibrance is Q8 (256 = +1.0).  Split offsets and mono tone are signed RGB
values, -64..64.  These are first-pass film interpretations, not measured
profiles; use the PC editor on a Neutral shot to refine them.
