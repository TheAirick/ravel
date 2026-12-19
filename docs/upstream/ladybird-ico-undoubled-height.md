# Upstream draft: BMP-in-ICO with undoubled `biHeight` decodes only the bottom half (RAV-46)

**Status:** Filed upstream as https://github.com/LadybirdBrowser/ladybird/issues/19196 (2026-12-18). Ravel does **not** carry a temporary
patch in `pins/ladybird-patches/` for this bug because it affects icon rendering rather than causing
a crash, security issue, or broken page.

## Duplicate check (2026-12-18)

Searched `LadybirdBrowser/ladybird` with `gh search issues --repo LadybirdBrowser/ladybird`:

- `"ico height"` — no matches
- `"ICOLoader OR BMPImageDecoder OR included_in_ico"` — no matches
- `"favicon ico"` — 27 matches; nearest closed ICO favicon issue is
  [#4435](https://github.com/LadybirdBrowser/ladybird/issues/4435) (*Inverted Favicon Colours On
  Some Websites Using "image/x-icon" Favicons*, closed — unrelated color channel inversion)
- `"linear.app favicon"` — no matches
- `"bmp ico"` — no matches
- `"biHeight OR AND mask ico"` — no matches

No open or closed issue reports undoubled `biHeight` in BMP-in-ICO decoding.

---

## Issue to post

**Title:** LibImageDecoders: BMP-in-ICO with undoubled `biHeight` (equal to ICO directory height, no AND mask) decodes only the bottom half

### Summary

When an `.ico` file embeds a 32-bpp BMP whose `BITMAPINFOHEADER.biHeight` equals the ICO
directory entry height (instead of being doubled to `2 * height` to account for an XOR + AND mask)
and whose pixel payload contains only `width * height * 4` bytes with no AND mask, Ladybird
unconditionally divides `dib.height` by 2 whenever `included_in_ico` is `true`
(`Libraries/LibImageDecoders/Rust/src/bmp.rs:505`). Because `ICOImageDecoderPlugin::decode_image()`
(`Libraries/LibGfx/ImageFormats/ICOLoader.cpp:63`) does not pass the directory entry height or
image byte length into the BMP decoder for comparison, Ladybird decodes only the first `height / 2`
scanlines of the bottom-up DIB and emits a `W × (H/2)` bitmap containing only the bottom half of the
image.

This also causes a subtle favicon selection issue in `Libraries/LibWeb/DOM/Document.cpp:5541`
(`select_favicon`): on `https://linear.app/login`, the page advertises both an undoubled 64×64
`.ico` and a valid `.svg` (rasterized at 32×32). The half-decoded 64×32 `.ico` has area 2048,
beating the 32×32 `.svg` (area 1024), so the tab displays a half-cut icon even though a valid SVG
favicon is available.

### Operating system

Linux

### Distro/package (if Linux)

NixOS (x86_64)

### Architecture

x86_64

### Commit hash

`58189a555caa16a1e4999ff916a672d006400c1d` (2026-12-17; verified unfixed on `master` as of
2026-12-18)

### Steps to reproduce

Run this self-contained Python 3 script to generate a minimal 1086-byte `repro.ico` (16×16
directory entry, `BITMAPINFOHEADER` with `biWidth=16, biHeight=16`, top 8 rows solid red `#FF0000`,
bottom 8 rows solid blue `#0000FF`, no AND mask) and `repro.html`:

```python
import struct

w, h = 16, 16
# Bottom-up 32-bpp BGRA: bottom 8 rows blue, top 8 rows red.
blue = bytes([255, 0, 0, 255]) * w
red = bytes([0, 0, 255, 255]) * w
pixels = blue * (h // 2) + red * (h // 2)

# BITMAPINFOHEADER with undoubled biHeight == h (16, not 32).
dib = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 32, 0, len(pixels), 0, 0, 0, 0)
image = dib + pixels
icondir = struct.pack("<HHH", 0, 1, 1)
entry = struct.pack("<BBBBHHII", w, h, 0, 0, 1, 32, len(image), 6 + 16)

with open("repro.ico", "wb") as f:
    f.write(icondir + entry + image)

with open("repro.html", "w") as f:
    f.write('<!doctype html><link rel="icon" href="repro.ico"><img src="repro.ico" width="64" height="64">\n')
```

Open `repro.html` in Ladybird (or compare with Chromium / Firefox). Public real-world example:
`https://linear.app/login` (its `favicon-Dri1lbbK.ico` is a 16446-byte 64×64 32-bpp BMP-in-ICO with
`biWidth=64, biHeight=64` and `64*64*4=16384` pixel bytes with no AND mask).

### Expected behavior

Consistent with Chromium and Firefox, when `dib.height` equals the ICO directory entry's height and
the embedded BMP contains `width * height * 4` bytes (no AND mask), the decoder treats the height as
undoubled and decodes the full 16×16 image (red top half and blue bottom half).

### Actual behavior

Ladybird unconditionally halves `dib.height` (`16 / 2 = 8`), emitting a 16×8 image containing only
the blue bottom half. In the `<img>` element and as the page favicon, only the bottom half appears.

### Relevant source pointers

- `Libraries/LibGfx/ImageFormats/ICOLoader.cpp:57-65` — calls
  `BMPImageDecoderPlugin::create_as_included_in_ico({}, image)` without passing `m_context->info`
  width/height.
- `Libraries/LibImageDecoders/Rust/src/bmp.rs:502-509` — unconditionally sets
  `height = absolute_height / 2` when `included_in_ico` is `true`.
- `Libraries/LibWeb/DOM/Document.cpp:5523-5546` — `select_favicon()` selects the largest pixel area,
  so a half-decoded 64×32 `.ico` (2048 px²) beats a 32×32 `.svg` (1024 px²).
