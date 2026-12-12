# Upstream Ladybird Pin & `RAV-2` Embedding Guide

Ravel **pins upstream `LadybirdBrowser/ladybird` — never forks `LibWeb` or `LibJS`**. Keeping our Rust core daemon (`raveld`) and Qt Quick / QML shell (`ravel-shell`) cleanly decoupled from Ladybird internals ensures upstream engine improvements land smoothly on a regular cadence.

---

## 1. Current Pinned Engine

The canonical pin metadata lives in [`pins/ladybird.json`](../pins/ladybird.json) and is enforced at evaluation time in [`flake.nix`](../flake.nix) (`packages.<system>.ladybird-engine` and `packages.<system>.ladybird-sdk`).

| Field | Value |
| --- | --- |
| Upstream repository | `https://github.com/LadybirdBrowser/ladybird` |
| Pin strategy | `override` (post-Public-Alpha upstream `master`, built hermetically in Nix sandbox) |
| Pinned commit SHA | `518646bc0c1478e015cda0a8218e570f20b9a789` |
| Commit date | `2026-12-12T08:24:04Z` (`0-unstable-2026-12-12`) |
| `nixpkgs` locked rev | `aa994752b26810444f71141fd14eb427c0748824` (`nixpkgs-unstable` still ships Nov 1, 2026 `7ec8a4e3`) |

### Why `strategy = "override"` Right Now (and Switching Back to `nixpkgs-cached`)

1. **Post-Public-Alpha upstream improvements:** `nixpkgs-unstable` is still pinned to `0-unstable-2026-11-01` (`7ec8a4e3`), 6 weeks behind upstream `master`. Pinning `518646bc0c14` (`2026-12-12`) gives Ravel upstream's post-Public-Alpha engine, `PageBackingStores`, `WaylandGpu` / `WaylandPageSurface` zero-copy Wayland dma-buf infrastructure, and `VA-API` + Vulkan Video hardware decoding in `ladybird-video`.
2. **100% hermetic Nix build (`flake.nix`):** The `strategy == "override"` branch layers only the minimal post-Nov-1 dependencies on top of `pkgs.ladybird.overrideAttrs`:
   - Header-only `llvm-libc` math headers (`llvm/llvm-project` commit `e54169423e7ee5d8b41c2f1b6f7a59000c901ee0`, sparse checkout of `libc/`, passed via `-DLLVM_LIBC_INCLUDE_DIR`)
   - Linux hardware video & desktop deps: `libva` (enables `USE_VAAPI=1` with `USE_VULKAN_DMABUF_IMAGES=1`), `dbus`, `libyuv`, `pipewire`, `libxcb-wm`, `wayland`, `wayland-scanner`, `brotli`
   - Patched `pdf.js` (`pkgs.pdfjs` 6.5.438) passed cleanly via `-DPDFJS_DIR=$PWD/pdfjs` (matching upstream's new `FindPDFJS.cmake`)
   - Lightweight `makeBinaryWrapper` wrapper around `bin/*` and `libexec/*` injecting `LD_LIBRARY_PATH` for `pkgs.ffmpeg.lib` (`libavcodec.so.63`, `libswresample.so.7`) and `pkgs.libva` (`libva.so.2`, `libva-drm.so.2`), because upstream `dlopen()`s them at runtime (so Nix's `patchelf --shrink-rpath` strips their store paths from `RUNPATH`) and `Process::helper_process_environment()` strips parent `LD_LIBRARY_PATH`.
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
Auditing all **756** transitive headers referenced by `LibWebView/*.h` on `518646bc0c14` showed upstream fixed 5 of the earlier 6 missing `Export.h` headers (`LibCore`, `LibDatabase`, `LibDevTools`, `LibGC`, `LibWeb` are now installed upstream), leaving 17 header paths resolved by `ladybird-sdk` (~1s overlay derivation with a built-in broken-symlink check):

1. **4 omitted `Export.h` headers** (generated only if not already installed by upstream):
   - `LibRequests/Export.h` (`REQUESTS_API`), `LibCamera/Export.h` (`CAMERA_API`), `LibImageDecoderClient/Export.h` (`IMAGEDECODERCLIENT_API`), `LibMediaClient/Export.h` (`MEDIACLIENT_API`)
2. **8 IPC endpoint headers installed under `include/Libraries/`** rather than service subdirs (guarded by existence checks so zero stale/broken symlinks can be created):
   - `Compositor/Compositor{Control,Presentation}{Client,Server}Endpoint.h` → `include/Libraries/LibCompositing/`
   - `MediaServer/Media{Client,Server}Endpoint.h` → `include/Libraries/LibMediaClient/`
   - `RequestServer/RequestServerControl{Client,Server}Endpoint.h` → `include/Libraries/LibRequests/`
   - Plus additional service IPC endpoints (`AudioServer`, `CameraServer`, `ImageDecoder`, `VideoDecoderServer`, `WebContent`)
3. **4 source headers** copied from `ladybirdEngine.src`:
   - `Services/RequestServer/{CacheLevel.h,IsPrivate.h,RequestType.h,SiteBinding.h}`
4. **1 generated FFI header:**
   - `LibURL/RustFFI.h` generated hermetically via `cbindgen` from `Libraries/LibURL/Rust/`.
5. **Clean CMake target ([`shell/cmake/RavelLadybird.cmake`](../shell/cmake/RavelLadybird.cmake)):**
   - Links directly against prebuilt `liblagom-*.so` in `$LADYBIRD_SDK_DIR/lib` with `-Wl,-rpath,$LADYBIRD_LIB_DIR` and `USE_VULKAN_DMABUF_IMAGES`, bypassing `Lagom::GenericClangPlugin` in upstream `ladybirdTargets.cmake`.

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

## 5. Concrete `RAV-22` Notes — Zero-Copy Wayland `dma-buf` Presentation & Hardware Video

Inspecting `518646bc0c14`'s `UI/Qt/WaylandPageSurface.{h,cpp}`, `UI/Qt/WaylandGpu.{h,cpp}`, `UI/Qt/WebContentViewLinux.cpp`, `Libraries/LibWebView/{Application.h,CompositorPresentationClient.h,PageBackingStores.h,ViewImplementation.h}`, and `Services/VideoDecoderServer/main.cpp` gives exact API pointers for implementing `RAV-22` (fixing YouTube Theater mode CPU-copy 10–15 fps lag):

1. **Advertise the Wayland Compositor's Presentation GPU & DRM Modifiers (`WebView::Application`):**
   - Mirror `UI/Qt/WaylandGpu.{h,cpp}` (`wayland_compositor_main_device()`): bind `zwp_linux_dmabuf_v1` v4 and call `zwp_linux_dmabuf_v1_get_default_feedback()` in a single Wayland roundtrip to collect `main_device` (`dev_t`) and the `DRM_FORMAT_XRGB8888` format modifiers in the matching tranche.
   - Mirror `UI/Qt/WebContentViewLinux.cpp` (`presentation_gpu()`): match that `dev_t` against Vulkan physical devices via `VK_EXT_physical_device_drm` (`VkPhysicalDeviceDrmPropertiesEXT` primary/render major:minor) and convert with `Gfx::gpu_device_identity_of(physical_device)`.
   - Override `RavelWebApplication::platform_presentation_gpu_device()` and `RavelWebApplication::platform_presentation_drm_format_modifiers()` so `ladybird-gpu` (`Compositor`) renders on the exact same GPU and with DRM modifiers the Wayland compositor can import zero-copy (or direct scan-out).
   - Remove the unconditional `webApp->notify_compositor_gpu_presentation_unavailable()` call in `shell/src/main.cpp` (and `set_presents_from_cpu_memory(true)` in `RavelPageView`) when Wayland dma-buf presentation is active; only call them on non-Wayland / `QT_QPA_PLATFORM=offscreen` / fallback paths.
2. **Present `Gfx::LinuxDmaBufHandle` Frames on a Synchronized `wl_subsurface` (`WaylandPageSurface` pattern):**
   - `CompositorPresentationClient` delivers `did_allocate_backing_stores`, `did_add_backing_stores`, `did_retire_backing_stores`, and `did_present_frame` into `ViewImplementation::backing_stores()` (`PageBackingStores`).
   - On `on_ready_to_paint` / `ViewImplementation::did_accept_presented_backing_store(i32 bitmap_id, Gfx::IntRect)`, fetch `backing_stores().displayed_frame()`. When `frame->shared_image_buffer->linux_dmabuf_handle()` is non-null:
     - `Gfx::LinuxDmaBufHandle` (`LibGfx/LinuxDmaBufHandle.h`) exposes `size`, `drm_format`, `modifier`, `objects` (`Vector<IPC::File, 4>`), and `planes` (`object_index`, `offset`, `pitch`).
     - Map `DRM_FORMAT_ARGB8888` → `DRM_FORMAT_XRGB8888` (opaque) so the Wayland compositor can skip blending and enable direct scan-out.
     - Import via `zwp_linux_dmabuf_v1` v3 (`zwp_linux_buffer_params_v1_add` + `create`) and cache the resulting `wl_buffer*` per backing store (`shared_image_buffer` / `dev_t`+`ino_t`).
     - Attach to a `wl_subsurface` parented to the `QQuickWindow`'s `wl_surface` (via `QNativeInterface::QWaylandApplication` / `QPlatformNativeInterface`), position it to `RavelWebViewItem::mapToScene({0, 0})`, scale/crop with `wp_viewport_set_source` + `wp_viewport_set_destination`, and set an empty `wl_surface_set_input_region` so Qt Quick keeps receiving all mouse/wheel/keyboard input underneath.
   - **Buffer Release Synchronization:** Override `ViewImplementation::release_backing_store(i32 bitmap_id)` so backing stores currently attached/held by the Wayland compositor wait for `wl_buffer.release` before calling `ViewImplementation::release_backing_store(bitmap_id)` (which sends `notify_compositor_presented_bitmap_ready_to_paint` back to `ladybird-gpu`).
   - **Overlay / Fallback Coexistence:** Keep the existing `QSGSimpleTextureNode` CPU-memory path for `QT_QPA_PLATFORM=offscreen`, X11, and whenever floating QML chrome (command palette, dialogs, menus) overlaps the page (`set_presents_from_cpu_memory(true)` while covered, hiding the subsurface).
3. **Hardware Video Decoding (`libexec/ladybird-video` / `VideoDecoderServer`):**
   - `ladybird-video` is now built with both `USE_VULKAN_DMABUF_IMAGES=1` and `USE_VAAPI=1` (`libva` 2.24.1).
   - Once `ladybird-gpu` runs in GPU presentation mode, `WebView::Application::when_compositor_gpu_device_is_known()` automatically propagates `CompositorGpuDevice { identity, render_node }` via `--gpu-device` and `--gpu-render-node` to `ladybird-video`, which opens `Media::VAAPIDisplay::create_for_process(*vaapi_render_node)` and/or `Media::VulkanVideoDevice::create_for_process(*gpu_device_identity)` to hand decoded video frames directly to `ladybird-gpu` as dma-bufs — giving an end-to-end zero-copy pipeline from hardware video decode → Vulkan compositor → Wayland subsurface scan-out!
   - **NixOS Vulkan ICD / VA-API driver note:** During offscreen testing on NixOS, `ladybird-gpu` logged `vkCreateInstance returned -9` (`VK_ERROR_INCOMPATIBLE_DRIVER`) when `Process::helper_process_environment()` omitted Vulkan ICD search paths; in `RAV-22`, verify `XDG_DATA_DIRS` / `VK_DRIVER_FILES` (e.g. `/run/opengl-driver/share/vulkan/icd.d` on NixOS) and `LIBVA_DRIVERS_PATH` reach `ladybird-gpu` and `ladybird-video` under a live Wayland session.
