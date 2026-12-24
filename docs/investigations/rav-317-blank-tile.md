# RAV-317: a blank box covers part of a page

Nightly 13, engine Ladybird `c782d38f29d7`, NVIDIA card, window 3440x1440: a rectangle of exactly
1022x510 on a signed-in page showed only the page's background. It came and went as the mouse moved.

## Cause

The box is one tile of the engine's page drawing (1024x512 with a 1 px border), cell (1,1) of the page.

The compositor draws each tile with Skia. On Vulkan, Skia may merge a render pass that is drawn multisampled
(an outlined shape, a path, some shadows) with one that reads what is already below it (`mix-blend-mode`).
The merged pass can't be bound, so every draw on that surface is dropped and only its clear colour is left:
the page's background.

Ladybird knows this. It turned merging off in `bfe290e1ea9`, and on again in `3f05bdb5c217` (Nov 30 2026)
together with a patch of its own in the vcpkg overlay port,
`Meta/CMake/vcpkg/overlay-ports/skia/015-dont-merge-dmsaa-and-texture-barrier-ops-tasks.patch`.

Our flake builds the engine with nixpkgs' Skia: the same Skia commit, without that patch. So this is a packaging
bug of ours, not one of Ladybird's, and there is nothing to report upstream. The Flatpak engine manifest applies
the patch, and the Arch package builds with Ladybird's own vcpkg ports. Only the Nix build was affected.
RAV-165 was the same trap with curl and nghttp2.

## Fix

`flake.nix` (`ladybirdSkia`) adds that patch from the pinned Ladybird source to the Skia the engine is built with.
The build stops if the port gains a patch we haven't looked at, or loses this one.

`scripts/blended-tile-check.sh` shows a page of 16 green cards with a blended box and an outlined circle each,
drawn through Vulkan, and looks for the cards in a picture of the window. It refuses to pass if the CPU drew the page.
It needs no graphics card, but Mesa's software driver needs `/dev/udmabuf`. The cloud builder's kernel is built without
it (`CONFIG_UDMABUF is not set`), so the cloud test skips this step there and says so. **Until that machine gets a kernel
with it, only a run on a desktop guards against this bug.**

## Evidence

All runs offscreen, throwaway home, local pages only, nightly 13's unmodified engine. The pointer was moved only
inside the test process.

| What | Result |
| --- | --- |
| Page with a blended element and cards whose shadow and position change under the pointer, 3 runs of 12 s | blank tiles in every run |
| The same, Skia told to merge passes (3 runs) | 218 blank tiles |
| The same, Skia told not to merge passes (3 runs) | 0 blank tiles, with the pointer still changing the tile in 89 to 96 of 100 frames |
| The same, page drawn with the CPU (3 runs) | 0 blank tiles |
| **The same, only libskia swapped for the patched one** (3 runs) | 0 blank tiles; 151 without it in the same batch |
| Check page, NVIDIA card (3 runs) | fails, 4 of 16 cards drawn |
| Check page, Mesa's software Vulkan | fails, 4 of 16 cards drawn |
| Check page, NVIDIA card, Skia told not to merge | passes, 16 of 16 |
| **Check page, fixed build, NVIDIA card** (3 runs) | passes, 16 of 16 |
| **Check page, fixed build, Mesa's software Vulkan** (2 runs) | passes, 16 of 16 |

Two render checks on the desktop (one nightly 13, one fixed build) stalled until their 30 s limit while other work ran,
and one of the check script's runs printed its result and then didn't quit. Seven runs right after took 2 to 4 s each.
Not explained; nightly 13 does it too, so it isn't the fix.

The owner's page itself was not opened. That it holds this mix of drawing is concluded from the identical box
(size, place, background colour only, comes and goes under the pointer), not seen.

## Why no test saw it

The engine draws with the CPU on a software Vulkan driver unless it gets `--force-enable-features=gpu_painting`,
and the cloud builder has no graphics card. WebDriver screenshots draw the page again and don't show it either.
`RAVEL_RENDER_CHECK_GPU_PAINTING=1` now passes that option during `--render-check`.

## Ruled out

- Ravel's own drawing of the page in its window: one setting changed in the engine's drawing process alone, and the
  blank tiles are gone.
- Two tiles sharing one key: `LADYBIRD_VERIFY_TILE_KEYS=1` found nothing on 6 pages.
- Opacity fades, layers, clipping, backdrop filters, canvas and media on their own: no blank tiles.
- One nightly bringing it: a first comparison pointed at Dec 18, but repeated runs fail on Dec 16 and 17 too.
- Running out of Skia's cache: a 2000 MiB limit doesn't help.
