# Upstream Ladybird Pin & `RAV-2` Embedding Guide

Ravel **pins upstream `LadybirdBrowser/ladybird` — never forks `LibWeb` or `LibJS`**. Keeping our Rust core daemon (`raveld`) and Qt Quick / QML shell (`ravel-shell`) cleanly decoupled from Ladybird internals ensures upstream engine improvements land smoothly on a regular cadence.

---

## 1. Current Pinned Engine

The canonical pin metadata lives in [`pins/ladybird.json`](../pins/ladybird.json) and is enforced at evaluation time in [`flake.nix`](../flake.nix) (`packages.<system>.ladybird-engine` and `packages.<system>.ladybird-sdk`).

| Field | Value |
| --- | --- |
| Upstream repository | `https://github.com/LadybirdBrowser/ladybird` |
| Pin strategy | `override` (post-Public-Alpha upstream `master`, built hermetically in Nix sandbox) |
| Pinned commit SHA | `c782d38f29d7943bede92d3d2aed36dff49ac18d` |
| Commit date | `2026-12-23T07:49:02Z` (`0-unstable-2026-12-23`) |
| `nixpkgs` locked rev | `aa994752b26810444f71141fd14eb427c0748824` (`nixpkgs-unstable` still ships Nov 1, 2026 `7ec8a4e3`) |

### Why `strategy = "override"` Right Now (and Switching Back to `nixpkgs-cached`)

1. **Post-Public-Alpha upstream improvements:** `nixpkgs-unstable` is still pinned to `0-unstable-2026-11-01` (`7ec8a4e3`), 7 weeks behind upstream `master`. Pinning `master` (since `518646bc0c14`, `2026-12-12`) gives Ravel upstream's post-Public-Alpha engine, `PageBackingStores`, `WaylandGpu` / `WaylandPageSurface` zero-copy Wayland dma-buf infrastructure, and `VA-API` + Vulkan Video hardware decoding in `ladybird-video`.
2. **100% hermetic Nix build (`flake.nix`):** The `strategy == "override"` branch layers only the minimal post-Nov-1 dependencies on top of `pkgs.ladybird.overrideAttrs`:
   - Header-only `llvm-libc` math headers (`llvm/llvm-project` commit `e54169423e7ee5d8b41c2f1b6f7a59000c901ee0`, sparse checkout of `libc/`, passed via `-DLLVM_LIBC_INCLUDE_DIR`)
   - Linux hardware video & desktop deps: `libva` (enables `USE_VAAPI=1` with `USE_VULKAN_DMABUF_IMAGES=1`), `dbus`, `libyuv`, `pipewire`, `libxcb-wm`, `wayland`, `wayland-scanner`, `brotli`
   - Patched `pdf.js` (`pkgs.pdfjs` 6.5.438) passed cleanly via `-DPDFJS_DIR=$PWD/pdfjs` (matching upstream's new `FindPDFJS.cmake`)
   - Engine-scoped dependency overlay patches applied directly from the pinned Ladybird source tree (never touching system libraries):
     - `curl` + `nghttp2` (RAV-165): matches the curl version in `Meta/CMake/vcpkg/overlay-ports/curl/vcpkg.json` via `pins/ladybird.json` (`curl`, kept in sync by `scripts/update-ladybird-pin.sh`) and applies every `*.patch` from `Meta/CMake/vcpkg/overlay-ports/{curl,nghttp2}/` (`wake-all-pending-transfers.patch` so `RequestServer` enables `CURLOPT_PIPEWAIT` HTTP/2 connection sharing, `wait-for-http2-stream-limit.patch`, `pass-through-unknown-content-codings.patch`, and `ignore-connection-specific-response-fields.patch`). Fails loudly if the curl version drifts from the overlay port or a patch fails to apply.
   - Lightweight `makeBinaryWrapper` wrapper around `bin/*` and `libexec/*` injecting `LD_LIBRARY_PATH` for `pkgs.ffmpeg.lib` (`libavcodec.so.63`, `libswresample.so.7`) and `pkgs.libva` (`libva.so.2`, `libva-drm.so.2`), because upstream `dlopen()`s them at runtime (so Nix's `patchelf --shrink-rpath` strips their store paths from `RUNPATH`) and `Process::helper_process_environment()` strips parent `LD_LIBRARY_PATH`.
   - Minimal NixOS non-FHS distro packaging patch ([`pins/patches/nixos-landlock-driver-paths.patch`](../pins/patches/nixos-landlock-driver-paths.patch)): allows read-only access to `/nix/store`, `/run/opengl-driver`, and `/run/opengl-driver-32` inside `Sandbox::add_gpu_driver_paths()` (`Libraries/LibSandbox/GpuDriverPaths.cpp`, used only by `ladybird-gpu` and `ladybird-video`). This is purely a NixOS packaging patch (not a `LibWeb`/`LibJS` fork; no-op on FHS distros) so GPU and video helpers keep Linux Landlock + Seccomp enabled while loading Nix-packaged Vulkan/NVIDIA/Mesa/VA-API drivers.
   - Portable CPU target (RAV-55): nixpkgs' `ladybird` still passes `ENABLE_LTO_FOR_RELEASE` and `ENABLE_CI_BASELINE_CPU`, which upstream no longer reads. With no baseline set, upstream's `Meta/CMake/compile_options.cmake` adds `-march=native` (and `-Ctarget-cpu=native` for Rust), so the engine was only safe on CPUs like the build machine's: built on the Zen 4 development PC, `liblagom-web.so` had 152,230 AVX-512 (`zmm`) instructions in 7,146 functions, which CPUs without AVX-512 (such as the Zen 3 cloud builder) can't execute. The override drops both stale flags and turns on `LADYBIRD_BASELINE_CPU_TARGET` (upstream's `x86-64-v2` / `armv8.2-a` baseline; the flake passes `-DLADYBIRD_BASELINE_CPU_TARGET:BOOL=TRUE`) and turns off `LADYBIRD_ENABLE_LTO` (`-DLADYBIRD_ENABLE_LTO:BOOL=FALSE`). The build fails if the pinned source stops declaring either option or if any `*.ninja` file or recorded Rust command (below) still asks for `native`. Until Dec 26, 2026 that last check found the flag but let the Nix build go on (a misplaced `grep` option, hidden by stdenv's `pipefail`), so a green engine build from before then doesn't show that it was portable; only the AVX-512 count below can, for an engine built on a CPU that has AVX-512. After a pin bump, check with `nix eval .#ladybird-engine.unwrapped.cmakeFlags` and look for AVX-512 (`zmm`) in every ELF file of the unwrapped engine (`objdump -d <file> | grep -c zmm`). At this pin it appears only in functions picked after a runtime CPUID check: crc32fast's `calculate_avx512` (26 instructions each in `liblagom-web.so`, `liblagom-gfx.so` and the `ladybird-gpu` helper) and jxl-rs's `avx512` kernels plus the `core::arch` AVX-512 intrinsics they call (16,523 in `liblagom-imagedecoders.so`). `zmm` in any other function means the baseline is broken; `scripts/cloud-test.sh` checks exactly this (the `-march=native` engine fails it with 343,754).
   - Recorded Rust builds (RAV-59): upstream turned `LADYBIRD_CARGO_REPLAY` on by default in `89a3c77f`, after the Dec 24, 2026 pin. While CMake configures, cargo runs `Meta/CargoReplay/recorder.py` directly as its `RUSTC_WRAPPER`, and its `#!/usr/bin/env python3` can't start in the Nix sandbox, which has no `/usr/bin/env`. When the pinned source has `Meta/CargoReplay`, `postPatch` points the scripts there at the build's own `python3` (`patchShebangs --build`) and stops at once if one still needs `/usr/bin/env`. Replay stays on, as upstream ships it. The Rust commands, with their CPU flags, are then in `cargo/replay/commands/*.sh` instead of the ninja files, so the check for `native` reads those too, and stops the build if it can't (`scripts/test_ladybird_cargo_replay.py` runs it with stdenv's shell options). Arch and Flatpak builds have `/usr/bin/env` and need no interpreter change.
3. **1-file return to `nixpkgs-cached`:** Once `nixpkgs-unstable` catches up to a post-Alpha Ladybird build, switching back to zero-recompile cached builds is a single update to [`pins/ladybird.json`](../pins/ladybird.json) (`"strategy": "nixpkgs-cached"` + updated rev/hashes) and `nix flake update nixpkgs`.

---

## 2. How to Bump the Pin Cleanly

### Path A — Standard Weekly Bump (Cached `nixpkgs` Update, When Current)

1. Update `nixpkgs`:
   ```sh
   nix flake update nixpkgs
   ```
2. Read the new `ladybird` revision, version, and hashes from `nixpkgs`:
   ```sh
   nix eval --raw --inputs-from . nixpkgs#ladybird.src.rev
   nix eval --raw --inputs-from . nixpkgs#ladybird.version
   ```
3. Update `rev`, `version`, `commit_date`, `src_hash`, `cargo_deps_hash`, and `nixpkgs_rev` in `pins/ladybird.json` with `"strategy": "nixpkgs-cached"`.
4. Verify:
   ```sh
   nix flake check --no-build
   nix develop --command ./scripts/verify-ladybird-pin.sh
   ```

### Path B — Pinning Upstream `master` Ahead of `nixpkgs` (`strategy = "override"`)

Normally this is done by `scripts/ladybird-nightly.sh` (RAV-59: newest master, cloud build, full cloud
test, report, a commit on `ladybird-nightly/<date>`; see AGENTS.md §5). By hand,
`scripts/update-ladybird-pin.sh --rev <commit>` writes the rev, date and both hashes. The steps it does:

1. Set `"strategy": "override"` in `pins/ladybird.json` and update `rev`, `version`, `commit_date`, `src_hash`, and `cargo_deps_hash`.
2. `flake.nix` builds `pkgs.ladybird.overrideAttrs (...)` hermetically with vendored Cargo crates (`rustPlatform.fetchCargoVendor`) and zero network access in the Nix sandbox.
3. Run:
   ```sh
   nix build --no-link .#ladybird-engine
   nix build --no-link .#ladybird-sdk
   nix develop --command ./scripts/verify-ladybird-pin.sh
   ```

---

## 3. Verified Artifacts & SDK Packaging Gaps

Running `./scripts/verify-ladybird-pin.sh` and an automated transitive header audit on `518646bc0c14` confirmed:

### Verified Working Today
- **Shared libraries (`$LADYBIRD_LIB_DIR`):** `liblagom-webview.so`, `liblagom-webcommon.so`, `liblagom-compositing.so`, `liblagom-requests.so`, `liblagom-gfx.so`, `liblagom-ipc.so`, `liblagom-url.so`, `liblagom-core.so`, `liblagom-web.so`, plus all transitive `liblagom-*.so` libraries (38 shared libraries total).
- **Multi-process helper binaries (`$LADYBIRD_LIBEXEC_DIR`):**
  Upstream renamed the helper executables post-Alpha to a consistent `ladybird-*` naming scheme:
  - `ladybird-render` (formerly `WebContent` — verified `--help` exits 0)
  - `ladybird-net` (formerly `RequestServer` — verified `--help` exits 0)
  - `ladybird-gpu` (formerly `Compositor`)
  - `ladybird-image` (formerly `ImageDecoder`)
  - `ladybird-audio` (formerly `AudioServer`)
  - `ladybird-media` (formerly `MediaServer`)
  - `ladybird-video` (formerly `VideoDecoderServer`, now built with `USE_VAAPI=1` + `USE_VULKAN_DMABUF_IMAGES=1`)
  - `ladybird-camera`, `ladybird-hub`, `ladybird-probe`, `ladybird-webrtc`
- **Dev shell environment:** `nix develop` exports `LADYBIRD_PREFIX`, `LADYBIRD_SDK_DIR`, `LADYBIRD_INCLUDE_DIR`, `LADYBIRD_LIB_DIR`, `LADYBIRD_LIBEXEC_DIR`, `LADYBIRD_PIN_REV`, `LADYBIRD_PIN_VERSION`, and `CMAKE_PREFIX_PATH`.

### Nix SDK Overlay (`packages.<system>.ladybird-sdk`)
Auditing all **756** transitive headers referenced by `LibWebView/*.h` on `518646bc0c14` showed upstream fixed 5 of the earlier 6 missing `Export.h` headers (`LibCore`, `LibDatabase`, `LibDevTools`, `LibGC`, `LibWeb` are now installed upstream), leaving **43** header paths resolved by `ladybird-sdk` (~1s overlay derivation with a built-in broken-symlink check):

1. **4 omitted `Export.h` headers** (generated only if not already installed by upstream):
   - `LibRequests/Export.h` (`REQUESTS_API`), `LibCamera/Export.h` (`CAMERA_API`), `LibImageDecoderClient/Export.h` (`IMAGEDECODERCLIENT_API`), `LibMediaClient/Export.h` (`MEDIACLIENT_API`)
2. **Service IPC endpoint header symlinks** (34 across 8 service directories at that audit) installed under `include/Libraries/` rather than service subdirs (guarded by existence checks so zero stale/broken symlinks can be created):
   - `Compositor` (6), `MediaServer` (2), `RequestServer` (4), `AudioServer` (4), `CameraServer` (4), `ImageDecoder` (4), `VideoDecoderServer` (4), `WebContent` (6)
   - From the 2026-12-22 pin also `LibScreenCapture` (2) and `ScreenCaptureServer` (2), for screen sharing
3. **3 source headers** copied from `ladybirdEngine.src`:
   - `Services/RequestServer/{CacheLevel.h,IsPrivate.h,SiteBinding.h}` (`RequestType.h` too until 2026-12-23, when
     Ladybird removed it). If Ladybird removes another, the Nix engine build stops before it
     compiles anything. The AUR and Flatpak script runs after their engine build, so it stops only then. Both messages
     name both recipes.
4. **1 generated FFI header:**
   - `LibURL/RustFFI.h` generated hermetically via `cbindgen` from `Libraries/LibURL/Rust/`.
5. **Clean CMake target ([`shell/cmake/RavelLadybird.cmake`](../shell/cmake/RavelLadybird.cmake)):**
   - Links directly against prebuilt `liblagom-*.so` in `$LADYBIRD_SDK_DIR/lib` with `-Wl,-rpath,$LADYBIRD_LIB_DIR`, `USE_VULKAN=1`, and `USE_VULKAN_DMABUF_IMAGES=1` (matching `liblagom-gfx.so` ABI layout), propagates ABI-affecting flags such as `LADYBIRD_HAS_UPDATE_CHECK` from `ladybirdTargets.cmake` (tracked via `CMAKE_CONFIGURE_DEPENDS`), and bypasses `Lagom::GenericClangPlugin` in upstream `ladybirdTargets.cmake`.

The AUR and Flatpak builds make the same overlay with
[`packaging/scripts/make-ladybird-sdk.sh`](../packaging/scripts/make-ladybird-sdk.sh). A header added to one
recipe must be added to the other; `scripts/test_ladybird_sdk_scripts.py` (AGENTS.md §4) fails when they differ.

---

## 4. `LibWebView` API Changes Landed in `518646bc0c14`

Ravel's `shell/src/engine/` bridge has been updated cleanly for the post-Alpha `LibWebView` API:
- **Navigation:** `ViewImplementation::load(URL::URL const&)` → `ViewImplementation::load_from_browser_ui(URL::URL const&)`.
- **Back/forward state:** `LibWebView/Menu.h` (`navigate_back_action()` / `navigate_forward_action()`) was removed in favor of `ViewImplementation::can_navigate_back()`, `can_navigate_forward()`, and the `virtual void did_change_state()` hook.
- **Backing stores:** `m_front_bitmap` / `m_backup_shared_image_buffer` were encapsulated in `WebView::PageBackingStores` (`Libraries/LibWebView/PageBackingStores.h`), accessed via `backing_stores().displayed_frame()`.
- **Tab initialization:** `ViewImplementation::initialize_tab(...)` now returns `ErrorOr<void>`.
- **New-tab hook:** `Application::open_url_in_new_tab(...)` now takes an optional 3rd argument `ViewImplementation const* source_view = nullptr`.
- **UTF-16 strings (`AK::Utf16View`):** `Utf16View` added Latin-1 compact storage (`has_latin1_storage()` / `latin1_span()`) and renamed `bytes()` to `ascii_span()` / `ascii_bytes()`.
- **Core event loop (`LibCore`):** `Core::TimerEvent` now requires a `u64 timer_generation` (`object.timer_generation()`), and `Core::System::socketpair()` now returns `ErrorOr<Array<Core::SocketHandle, 2>>`.

---

## 5. `RAV-22` Implementation — Zero-Copy Wayland `dma-buf` Presentation & Hardware Video

Ravel's Qt Quick shell (`shell/src/engine/`) implements zero-copy Wayland `dma-buf` presentation and hardware video plumbing cleanly on top of pinned upstream Ladybird `518646bc0c14` without forking `LibWeb`/`LibJS`:

1. **Wayland GPU Discovery & `RavelWebApplication` Hooks (`shell/src/engine/WaylandGpu.{h,cpp}`, `RavelWebApplication.{h,cpp}`):**
   - Queries `zwp_linux_dmabuf_v1` v4 default feedback on a dedicated Wayland event queue (`WaylandRegistry`) to discover the compositor's main DRM device (`dev_t`) and importable `DRM_FORMAT_XRGB8888` modifiers.
   - Matches that `dev_t` against Vulkan physical devices via `VK_EXT_physical_device_drm` (`VkPhysicalDeviceDrmPropertiesEXT`) and converts with `Gfx::gpu_device_identity_of(physical_device)`, degrading gracefully to `{}` off Wayland, under `QT_QPA_PLATFORM=offscreen`, or when feedback/Vulkan is unavailable.
   - That match needs `vkCreateInstance`, which loads every installed Vulkan driver (~130 ms). Since RAV-55 it never runs on the GUI thread: `start_presentation_gpu_probe()` (called in `main()`) does the Wayland query, then a worker thread either reads `$XDG_CACHE_HOME/ravel/gpu.json` or runs the Vulkan probe and writes that file. The engine joins the worker when it launches its helpers, waiting at most 30 s (a guard against a hung driver; a cold first probe can take seconds); past that the helpers pick their default GPU, the compositor's modifiers are still used, and the source reads `timeout`. The cache key covers the DRM device, its canonical sysfs path (the PCI address, so identical cards whose render nodes swap still re-probe) and identity, the kernel driver and its version, the kernel release (not the boot ID: on a miss the GUI thread waits for nearly the whole probe), the `VK_*`/`XDG_*` variables the loader reads, and every ICD manifest (path, target, size, mtime, inode, contents) plus its driver library when the path is absolute, so a new GPU or driver re-probes. The cache and the manifests are read only when they are small regular files (64 KiB for `gpu.json`), opened non-blocking, so a FIFO or directory there cannot hang startup; `gpu.json` is written owner-only (0600). Modifiers always come live from the compositor. `--print-graphics-info` and `RAVEL_DEBUG_GRAPHICS=1` report whether the GPU came from the cache, a probe, or a timeout (also when there is no device).
   - Overrides `RavelWebApplication::platform_presentation_gpu_device()` and `platform_presentation_drm_format_modifiers()` so `ladybird-gpu` and `ladybird-video` render and decode on the compositor's GPU with compatible modifiers.
   - Explicitly disables upstream `UpdateChecker` (`backgroundNetworking.features.updateChecks`) and crash report uploads (`crashReportSending`: `never`) in `RavelWebApplication`, through `EngineSettings.h`, which works with Ladybird from before and after its settings moved to Rust (Dec 25, 2026), to uphold Ravel's zero-telemetry guardrail.
2. **Zero-Copy Wayland `dma-buf` Subsurface with Seamless Fallback (`shell/src/engine/WaylandPageSurface.{h,cpp}`, `RavelWebViewItemPresentation.cpp`, `RavelPageView.h`):**
   - Generates `linux-dmabuf-v1` and `viewporter` client protocols via `wayland-scanner` in `shell/CMakeLists.txt`.
   - Attaches a `wl_subsurface` to the `QQuickWindow`'s native `wl_surface`, positioned at `RavelWebViewItem::mapToScene({0, 0}) + frameMargins`, sized/cropped via `wp_viewporter`, with an empty `wl_region` input region so Qt Quick keeps 100% of pointer, wheel, hover, and keyboard input.
   - Maps `DRM_FORMAT_ARGB8888` → `DRM_FORMAT_XRGB8888` (opaque) for direct scan-out, caches `wl_buffer` objects keyed by `(shared_image_buffer, st_dev, st_ino)`, and overrides `ViewImplementation::release_backing_store(i32)` to hold buffer release until the compositor delivers `wl_buffer.release` (with `retire_buffers()` preventing leaks or premature reuse on resize/fallback/shutdown).
   - Falls back seamlessly to `QSGSimpleTextureNode` on `QT_QPA_PLATFORM=offscreen`, X11, missing protocols, CPU frames, or incompatible modifiers, and exposes read-only `RavelWebViewItem.presentationMode` (`"wayland-dmabuf"` | `"qsg-texture"` | `"none"`) plus `--print-graphics-info` and `RAVEL_DEBUG_GRAPHICS=1`.
3. **Hardware Video Decoding (`libexec/ladybird-video`) & NixOS Runtime Plumbing (`flake.nix`, `pins/patches/nixos-landlock-driver-paths.patch`, `scripts/run-ravel.sh`):**
   - `ladybird-video` is built with `USE_VULKAN_DMABUF_IMAGES=1` and `USE_VAAPI=1` (`libva`), and `Process::helper_process_environment()` preserves `XDG_DATA_DIRS`, `VK_*`, and `LIBVA_*` for `ladybird-gpu`, `ladybird-video`, and `ladybird-probe`.
   - `pins/patches/nixos-landlock-driver-paths.patch` (NixOS non-FHS distro packaging patch in `flake.nix`) grants read-only Landlock access to `/nix/store` and `/run/opengl-driver{,-32}` inside `Sandbox::add_gpu_driver_paths()` so `ladybird-gpu` and `ladybird-video` load Vulkan/NVIDIA/Mesa/VA-API drivers safely with Landlock + Seccomp fully enabled.
   - `flake.nix` (`devShells.default.shellHook`) and `scripts/run-ravel.sh` ensure `/run/opengl-driver/share` (Vulkan ICDs) and `/run/opengl-driver/lib/dri` (`LIBVA_DRIVERS_PATH`) remain exposed on NixOS hosts when present, without hardcoding any user or distro-specific paths.
