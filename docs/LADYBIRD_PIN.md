# Upstream Ladybird Pin & `RAV-2` Embedding Guide

Ravel **pins upstream `LadybirdBrowser/ladybird` — never forks `LibWeb` or `LibJS`**. Keeping our Rust core daemon (`raveld`) and Qt Quick / QML shell (`ravel-shell`) cleanly decoupled from Ladybird internals ensures upstream engine improvements land smoothly on a regular cadence.

---

## 1. Current Pinned Engine

The canonical pin metadata lives in [`pins/ladybird.json`](../pins/ladybird.json) and is enforced at evaluation time in [`flake.nix`](../flake.nix) (`packages.<system>.ladybird-engine`).

| Field | Value |
| --- | --- |
| Upstream repository | `https://github.com/LadybirdBrowser/ladybird` |
| Pin strategy | `nixpkgs-cached` (`cache.nixos.org` binary cache — zero local C++ rebuilds) |
| Pinned commit SHA | `7ec8a4e31c2690dbede396ca5abee52c5050d895` |
| Commit date | `2026-11-01T12:10:04Z` (`0-unstable-2026-11-01`) |
| `nixpkgs` locked rev | `aa994752b26810444f71141fd14eb427c0748824` |
| Latest upstream `master` observed | `2509d71ddfa433c9352abdb22b65075132bb4e99` (`2026-12-12T07:31:22Z`) |

### Why `nixpkgs-cached` as the Default Pin Strategy?

1. **Instant reproducible builds:** `nixpkgs-unstable` ships a complete, up-to-date `ladybird` derivation (`0-unstable-2026-11-01`) prebuilt on `cache.nixos.org` with all Rust + C++ dependencies (`skia`, `icu78`, `mimalloc 2.2.7`, `angle`, `ffmpeg`, `qt6` 6.12, `adblock-rust`, `pdf.js`, HSTS preload list) resolved hermetically without vcpkg network fetches.
2. **Full runtime + SDK payload:** The cached store output includes `lib/liblagom-webview.so` (and all transitive `liblagom-*.so` libraries), all multi-process helper executables (`libexec/WebContent`, `libexec/RequestServer`, `libexec/Compositor`, `libexec/ImageDecoder`, `libexec/AudioServer`, `libexec/MediaServer`, `libexec/VideoDecoderServer`, `libexec/WebWorker`), CMake target exports (`share/Ladybird/LadybirdConfig.cmake`), and 507 of the 526 transitive headers referenced by `LibWebView/*.h`.
3. **Drift protection:** `flake.nix` asserts `pkgs.ladybird.src.rev == ladybirdPin.rev` whenever `strategy == "nixpkgs-cached"`, so `flake.lock` and `pins/ladybird.json` cannot silently diverge.

---

## 2. How to Bump the Pin Cleanly

### Path A — Standard Weekly Bump (Cached `nixpkgs` Update, Recommended)

1. Update `nixpkgs`:
   ```sh
   nix flake update nixpkgs
   ```
2. Read the new `ladybird` revision, version, and hashes from `nixpkgs`:
   ```sh
   nix eval --raw --inputs-from . nixpkgs#ladybird.src.rev
   nix eval --raw --inputs-from . nixpkgs#ladybird.version
   ```
3. Update `rev`, `version`, `commit_date`, `src_hash`, `cargo_deps_hash`, and `nixpkgs_rev` in `pins/ladybird.json` (keeping `"strategy": "nixpkgs-cached"`).
4. Verify in one step:
   ```sh
   nix flake check --no-build
   nix develop --command ./scripts/verify-ladybird-pin.sh
   ```

### Path B — Testing a Bleeding-Edge Upstream Commit (`strategy = "override"`)

When testing an upstream fix ahead of `nixpkgs`:
1. Set `"strategy": "override"` in `pins/ladybird.json` and update `rev`, `version`, `commit_date`, `src_hash`, and `cargo_deps_hash`.
2. `flake.nix` automatically invokes `pkgs.ladybird.overrideAttrs (...)` with the exact upstream source and vendored Rust crates.
3. Run `nix build .#ladybird-engine` and `./scripts/verify-ladybird-pin.sh`.

---

## 3. Verified Artifacts & Packaging Gaps Found

Running `./scripts/verify-ladybird-pin.sh` and an automated header/link audit inside `nix develop` confirmed:

### Verified Working Today
- **Shared libraries (`$LADYBIRD_LIB_DIR`):** `liblagom-webview.so`, `liblagom-core.so`, `liblagom-ipc.so`, `liblagom-gfx.so`, `liblagom-url.so`, `liblagom-compositing.so`, `liblagom-requests.so`, `liblagom-web.so`, plus all transitive `liblagom-*.so` libraries.
- **Multi-process helper binaries (`$LADYBIRD_LIBEXEC_DIR`):**
  - `WebContent` (verified `--help` exits 0; supports `--headless`, `--disable-sandbox`, `--proxy-autoconfig-url`, `--stats-log-dir`)
  - `RequestServer` (verified `--help` exits 0; supports `--site`, `--sites-have-their-own`, `--cache-path`, `--http-disk-cache-mode`)
  - `Compositor`, `ImageDecoder`, `AudioServer`, `MediaServer`, `VideoDecoderServer`, `WebWorker`
- **Dev shell environment:** `nix develop` exports `LADYBIRD_PREFIX`, `LADYBIRD_INCLUDE_DIR`, `LADYBIRD_LIB_DIR`, `LADYBIRD_LIBEXEC_DIR`, `LADYBIRD_PIN_REV`, and `CMAKE_PREFIX_PATH`.

### Exact Nix Packaging Gaps Discovered for `RAV-2` (Zero-Recompile Fix)

When compiling a C++23 probe against `<LibWebView/ViewImplementation.h>` and `<LibWebView/Application.h>`, we audited all **526** transitive headers referenced by `LibWebView/*.h` and identified two exact upstream CMake install quirks in `nixpkgs#ladybird`:

1. **19 missing header paths out of 526 transitive includes:**
   - **8 IPC endpoint headers already present under `include/Libraries/`** (installed under library subdirs rather than service subdirs):
     - `Compositor/Compositor{Control,Presentation}{Client,Server}Endpoint.h` → present in `include/Libraries/LibCompositing/`
     - `MediaServer/Media{Client,Server}Endpoint.h` → present in `include/Libraries/LibMediaClient/`
     - `RequestServer/RequestServerControl{Client,Server}Endpoint.h` → present in `include/Libraries/LibRequests/`
   - **6 CMake-generated `Export.h` headers** omitted from install:
     - `LibCore/Export.h`, `LibDatabase/Export.h`, `LibDevTools/Export.h`, `LibGC/Export.h`, `LibRequests/Export.h`, `LibWeb/Export.h`
     - Each is a standard CMake `generate_export_header` shim defining `<LIB>_API __attribute__((visibility("default")))` (matching the installed `LibWebView/Export.h`).
   - **5 source headers** present verbatim in `pkgs.ladybird.src` but not copied into `$out/include`:
     - `Services/RequestServer/{CacheLevel.h,IsPrivate.h,RequestType.h,SiteBinding.h}`
     - `Libraries/LibURL/RustFFI.h`
2. **`share/Ladybird/ladybirdTargets.cmake` internal target references:**
   - `ladybird::WebView` lists `Lagom::GenericClangPlugin` (a build-time compiler plugin target) in `INTERFACE_LINK_LIBRARIES`, and `ladybird::Compositing` references `PkgConfig::angle`.
   - **Recommended `RAV-2` fix (no Ladybird rebuild required):** Create a lightweight Nix `ladybird-sdk` overlay derivation (via `symlinkJoin` / `runCommand`, ~1s build) that symlinks `$LADYBIRD_PREFIX`, overlays the 19 header paths from `pkgs.ladybird.src` + `include/Libraries/...` + the 6 `Export.h` shims, and links `ravel-shell` directly against `-llagom-webview -llagom-core -llagom-gfx -llagom-ipc -llagom-url -llagom-compositing -llagom-requests` (or a clean `RavelLadybird.cmake` imported target) with `-Wl,-rpath,$LADYBIRD_LIB_DIR`.

---

## 4. Concrete `RAV-2` Embedding Seam (Qt Quick / QML + Rust Core)

Inspecting upstream `LibWebView` headers (`ViewImplementation.h`, `Application.h`, `HeadlessWebView.h`, `Profile.h`, `CompositorPresentationClient.h`) and upstream `UI/Qt/{WebContentView.h,WaylandPageSurface.h,EventLoopImplementationQt.h}` reveals a remarkably clean, fork-free embedding seam:

1. **Event Loop Bridge (`LibCore` ↔ Qt 6):**
   - Implement a small `EventLoopManagerQt` (`Core::EventLoopManager` subclass in `shell/src/engine/`) mirroring upstream `UI/Qt/EventLoopImplementationQt` so `LibCore` timers, Unix socket notifiers, and `LibIPC` messages run natively on Qt's main event loop without a separate thread or fork.
2. **Application & Helper Process Host (`WebView::Application`):**
   - Subclass `WebView::Application` in `ravel-shell` and point helper discovery to `$LADYBIRD_LIBEXEC_DIR` (`WebContent`, `RequestServer`, `Compositor`, `ImageDecoder`, etc.) so `LibWebView` spawns upstream's unmodified multi-process sandboxed services.
3. **Visible Tab Embedding in Qt Quick / QML (`WebView::ViewImplementation`):**
   - Subclass `WebView::ViewImplementation` inside a custom Qt Quick item (`RavelWebViewItem : public QQuickItem`) exposed to QML (`Ravel.Shell`).
   - Frame presentation path on Wayland:
     - **Fast zero-copy path:** Mirror upstream `UI/Qt/WaylandPageSurface` by attaching the `Compositor` process's `Gfx::LinuxDmaBufHandle` frames onto a synchronized `wl_subsurface` positioned to the `QQuickItem`'s window geometry (`wp_viewporter` + `zwp_linux_dmabuf_v1`).
     - **Fallback / software & offscreen path:** Upload `Gfx::SharedImageBuffer` bitmaps into a `QSGTexture` inside `QQuickItem::updatePaintNode()` so `QT_QPA_PLATFORM=offscreen` and non-dmabuf compositors work seamlessly too.
   - Forward Qt Quick pointer, wheel, keyboard, focus, and resize events directly into `ViewImplementation`'s input/viewport APIs.
4. **Offscreen / Headless Tabs (`WebView::HeadlessWebView`):**
   - Upstream already ships `WebView::HeadlessWebView::create(theme, viewport_size, is_private)` as a public `WEBVIEW_API` class! `RAV-2` and Phase 3 automation workers can instantiate offscreen `WebContent` tabs directly without creating any Wayland window or stealing focus.
5. **Per-Workspace Isolation (`WebView::Profile` + `RequestServerManager`):**
   - `WebView::Profile` already encapsulates per-profile `config`, `data`, `cache`, `runtime`, and `identity` paths, and `RequestServer` supports `--site` / `--cache-path` isolation—mapping cleanly onto Ravel Workspaces without patching upstream.
6. **Decoupling from Rust Core (`raveld`):**
   - `raveld` owns persistent workspace/tab state, `~/.config/ravel/config.toml`, `cgroup.freeze` / PSI lifecycle decisions, and the opt-in `$XDG_RUNTIME_DIR/ravel/socket` server.
   - `ravel-shell` hosts the QML UI and `LibWebView` process handles, communicating with `raveld` over the versioned `ravel-ipc` protocol so `chrome = "none"` (Zero-Chrome) and swappable custom QML shells remain first-class.
