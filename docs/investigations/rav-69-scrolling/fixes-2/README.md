# RAV-69 Fixes Batch 2 — Per-Screen Refresh Rate (165 Hz) & Safe `qt-dmabuf` Fence Release

- **NullBee:** [RAV-69](https://nullbee.com/f/RAV-69)
- **Date:** 2026-12-17
- **Branch:** `TheAirick/rav-69-scroll-fixes-2` (rebased onto `main` `912b431`; benchmarks measured against Batch 1 `main` `9392f82`, pinned Ladybird `58189a555caa`)
- **Harness:** Test-only `ravel-scroll-bench` (`shell/tests/scroll_bench_main.cpp`, NOT compiled into shipping `ravel-shell`) driven by [`scripts/bench/rav69_scroll_bench.py`](../../../../scripts/bench/rav69_scroll_bench.py)
- **Raw data:** [`raw.json`](raw.json) (reproduce the summary table directly with `python3 scripts/bench/rav69_scroll_bench.py --summarize docs/investigations/rav-69-scrolling/fixes-2/raw.json`)

## Methodology

- **What changed between `before` (`main` `9392f82`, Batch 1) and `after` (Batch 2):**
  1. **Per-screen `set_display_metadata` (`shell/src/engine/DisplayMetadata.h`, `RavelWebViewItem`):** every live visible `RavelWebViewItem` (main tabs, Split View, popups, Peek / Little Arc windows, and PiP windows) reports its window's `QScreen` grouping `display_id`, sanitized refresh rate (preserving fractional rates like `164.9 Hz` and `59.94 Hz`), and effective scale (`devicePixelRatio`), updating on `ItemSceneChange` (e.g. PiP reparenting), `QWindow::screenChanged`, `QWindow::visibleChanged`, `QScreen::refreshRateChanged`, `QScreen::logicalDotsPerInchChanged`, and `ItemDevicePixelRatioHasChanged`. Hidden/sleeping/frozen tabs and unloaded deferred tabs receive **zero** display-metadata/screen-change IPC while hidden and immediately catch up when shown.
  2. **Safe `frameSwapped` draw-fence release for `qt-dmabuf` (`DmaBufTextureImporter`, `RavelWebViewItem`):** `QQuickWindow::frameSwapped` (which runs strictly *after* `QRhiGles2::endFrame()` executes the frame's recorded GL commands) records a GL draw fence for the bound backing store. On the next `updatePaintNode()` switch, if that post-swap draw fence has already signaled, the previous backing store is released immediately before the new frame renders; if the fence has not yet signaled (or if fences are unsupported), any unsignaled draw fence is destroyed and the importer falls back to inserting a fresh in-flight sync fence (`create_gpu_fence()`), matching the previous safe path. **No Ladybird engine patch was needed.**
- **Isolation & fairness:**
  - `before` was built from exact `main` (`9392f82`), `after` from `TheAirick/rav-69-scroll-fixes-2` (including the `frameSwapped` draw-fence fix), both against the identical pinned 2026-12-17 Ladybird SDK.
  - Every run executed inside a fresh throwaway `HOME`/`XDG_*` sandbox on a private headless Weston 16.0.0 GL compositor (`--backend=headless --renderer=gl --width=1280 --height=800 --shell=kiosk --refresh-rate=60000|165000`). No user session, monitors, `~/.config/ravel`, cgroups, or logins were touched.
  - **5 interleaved rounds** per `(Hz, scenario)` alternating `(before, after)` and `(after, before)`.
  - **Refresh-relative metric:** missed when inter-frame gap exceeds `1.5 × refresh_period` (`> 25.0 ms` at 60 Hz; `> 9.091 ms` at 165 Hz). Inter-frame gaps `> 120 ms` are never dropped.

---

## Results Table (5 Interleaved Rounds per Configuration — Mouse Wheel First)

Headline (synthetic Qt wheel events, private headless Weston at 165 Hz): signed-out YouTube (`yt_public_channel_wheel`) jumped from **60.0 → 140.3 FPS** (missed refreshes **91.5% → 11.5%**, `dt p50` **16.6 → 6.1 ms**), and local wheel pages jumped from **60.0 → 164.0–165.1 FPS** (missed **100.0% → 0.0–0.7%**). At 60 Hz, all scenarios stayed within noise (local pages flat at 60.0 FPS / 0.0% missed; live YouTube 57.0 → 56.0 FPS median with overlapping 55.0–58.2 ranges).

| Hz | Input | Scenario | Config | Runs (ok) | Eff FPS med (min–max) | Missed (>1.5×T) med (min–max) | dt p50 / p95 / max med (ms) | Hold p50 / max med (ms) | GPU crashes (total) | Load1 med | Extra |
| ---: | --- | --- | --- | :---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 165 | wheel | `yt_public_channel_wheel` | before | 5/5 | 60.0 (59.0–64.0) | 91.5% (85.9–93.2%) | 16.6 / 23.2 / 51.2 | 0.3 / 5.1 | 0 | 1.1 | — |
| 165 | wheel | `yt_public_channel_wheel` | after | 5/5 | **140.3** (135.9–149.9) | **11.5%** (5.4–14.2%) | **6.1 / 12.2** / 46.5 | 2.3 / 5.4 | 0 | 1.4 | — |
| 165 | wheel | `yt_watch_media_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0%) | 16.7 / 17.2 / 19.4 | 0.2 / 1.2 | 0 | 1.5 | probe med 1.30 ms (max 3.60) |
| 165 | wheel | `yt_watch_media_wheel` | after | 5/5 | **165.0** (164.3–165.0) | **0.4%** (0.0–0.4%) | **6.1 / 6.1 / 10.2** | 4.1 / 4.5 | 0 | 1.5 | probe med 1.10 ms (max 3.10) |
| 165 | wheel | `yt_grid_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0%) | 16.7 / 17.1 / 18.7 | 0.2 / 1.4 | 0 | 1.7 | — |
| 165 | wheel | `yt_grid_wheel` | after | 5/5 | **164.1** (163.9–165.1) | **0.7%** (0.0–0.7%) | **6.1 / 6.1 / 12.1** | **0.1** / 3.0 | 0 | 1.8 | — |
| 165 | wheel | `yt_grid_subsurface_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0%) | 16.7 / 17.1 / 18.6 | 1.2 / 1.5 | 0 | 1.5 | — |
| 165 | wheel | `yt_grid_subsurface_wheel` | after | 5/5 | **164.0** (164.0–165.1) | **0.7%** (0.0–0.7%) | **6.1 / 6.1 / 12.1** | 3.1 / 3.5 | 0 | 1.5 | — |
| 165 | wheel | `article_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0%) | 16.7 / 16.9 / 17.5 | 0.2 / 1.9 | 0 | 1.6 | — |
| 165 | wheel | `article_wheel` | after | 5/5 | **165.1** (163.9–165.1) | **0.0%** (0.0–0.7%) | **6.1 / 6.1 / 6.5** | **0.1** / 3.0 | 0 | 1.6 | — |
| 165 | touchpad *(secondary)* | `yt_grid_touchpad` | before | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0%) | 16.7 / 16.7 / 18.7 | 0.2 / 1.5 | 0 | 1.8 | coast 243.2 px (233.6–243.3) |
| 165 | touchpad *(secondary)* | `yt_grid_touchpad` | after | 5/5 | **144.7** (144.7–145.8) | **13.3%** (13.2–14.1%) | **6.1 / 12.1 / 14.1** | **0.1 / 0.3** | 0 | 1.7 | coast 233.0 px (231.6–233.7) |
| 165 | touchpad *(secondary)* | `article_touchpad` | before | 5/5 | 60.0 (60.0–60.1) | 100.0% (100.0–100.0%) | 16.7 / 16.7 / 17.4 | 0.2 / 1.2 | 0 | 1.4 | coast 243.7 px (242.2–244.2) |
| 165 | touchpad *(secondary)* | `article_touchpad` | after | 5/5 | **144.6** (144.6–145.5) | **14.2%** (13.4–14.2%) | **6.1 / 12.1 / 12.4** | **0.1 / 0.3** | 0 | 1.4 | coast 234.2 px (234.0–234.3) |
| 60 | wheel | `yt_public_channel_wheel` | before | 5/5 | 57.0 (56.9–58.0) | 5.4% (5.2–7.1%) | 16.7 / 25.8 / 50.4 | 11.6 / 13.8 | 0 | 1.7 | — |
| 60 | wheel | `yt_public_channel_wheel` | after | 5/5 | 56.0 (55.0–58.2) | 7.3% (5.3–14.3%) | 16.7 / 31.7 / 53.1 | 10.4 / 13.7 | 0 | 1.8 | — |
| 60 | wheel | `yt_watch_media_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 17.2 / 19.5 | 10.4 / 11.1 | 0 | 1.6 | probe med 1.20 ms (max 3.30) |
| 60 | wheel | `yt_watch_media_wheel` | after | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 17.2 / 19.3 | 10.2 / 10.6 | 0 | 1.6 | probe med 1.30 ms (max 3.50) |
| 60 | wheel | `yt_grid_wheel` | before | 5/5 | 60.0 (60.0–60.1) | 0.0% (0.0–0.0%) | 16.7 / 17.6 / 18.6 | 0.8 / 12.9 | 0 | 1.3 | — |
| 60 | wheel | `yt_grid_wheel` | after | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 17.2 / 18.6 | **0.1** / 11.7 | 0 | 1.3 | — |
| 60 | wheel | `yt_grid_subsurface_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 17.1 / 18.6 | 10.5 / 10.5 | 0 | 1.2 | — |
| 60 | wheel | `yt_grid_subsurface_wheel` | after | 5/5 | 60.0 (60.0–60.1) | 0.0% (0.0–0.0%) | 16.7 / 17.2 / 18.7 | 10.5 / 10.6 | 0 | 1.2 | — |
| 60 | wheel | `article_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 16.9 / 17.4 | 0.6 / 12.0 | 0 | 1.3 | — |
| 60 | wheel | `article_wheel` | after | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 16.9 / 17.4 | **0.1** / 11.7 | 0 | 1.3 | — |
| 60 | touchpad *(secondary)* | `yt_grid_touchpad` | before | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 16.7 / 18.7 | 0.2 / 1.4 | 0 | 1.3 | coast 233.8 px (232.3–234.4) |
| 60 | touchpad *(secondary)* | `yt_grid_touchpad` | after | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 16.8 / 18.6 | **0.1 / 0.3** | 0 | 1.3 | coast 243.2 px (233.5–244.4) |
| 60 | touchpad *(secondary)* | `article_touchpad` | before | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 16.7 / 17.4 | 0.2 / 1.2 | 0 | 1.6 | coast 234.1 px (231.7–243.0) |
| 60 | touchpad *(secondary)* | `article_touchpad` | after | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 16.7 / 17.4 | **0.1 / 0.3** | 0 | 1.6 | coast 233.4 px (232.3–233.5) |

*Note on `yt_grid_touchpad` / `article_touchpad` at 165 Hz:* the harness injects touchpad swipe steps every `8 ms` (`touchpad_interval_ms = 8`), slower than a `6.06 ms` 165 Hz refresh, so ~1 in 4 active-swipe refreshes has no new scroll delta (`dt p95 = 12.1 ms`, `hold max = 0.3 ms`).

---

## Wayland Fractional / Variable Refresh Rates

Verified directly on private headless Weston (`wl_output::mode` in millihertz):

| Weston `--refresh-rate` | Qt `QScreen::refreshRate()` | Measured Eff FPS (`/article` wheel) | `dt p50 / p95 / max` | Missed |
| ---: | ---: | ---: | ---: | ---: |
| `164900` mHz (164.9 Hz, matching DP-1) | `164.89999389648438` | 162.7 FPS | 6.06 / 6.33 / 12.40 ms | 1.4% |
| `165000` mHz (165.0 Hz) | `165.0` | 164.0 FPS | 6.05 / 6.31 / 12.22 ms | 0.7% |
| `59940` mHz (59.94 Hz) | `59.939998626708984` | 60.0 FPS | 16.67 / 17.02 / 17.44 ms | 0.0% |

Qt Wayland preserves millihertz precision as `qreal` (`refresh_mhz / 1000.0`), and Ladybird's `TimerVSyncScheduler` converts `double` Hz directly to nanosecond intervals (`(1e9 / hz) + 0.5`). On VRR monitors, `wl_output::mode` reports the mode's maximum refresh rate and emits `QScreen::refreshRateChanged` on mode switches.

---

## Was the 3rd-Store / `qt-dmabuf` Hold Fix Needed?

1. **With `set_display_metadata` alone (`fdbe122`):**
   - Local pages jumped to 163–164 FPS (`0.7–1.8%` missed), while real signed-out YouTube (`yt_public_channel_wheel`) dropped from `74.6–91.5%` missed to `7.0–13.3%` missed (`136.8–143.9 FPS`).
   - Trace analysis of 165 Hz YouTube showed **18 of 22 missed frames** had `qt-dmabuf` deferring release of the previous backing store while waiting for Qt Quick's next Wayland swap (`5.8–6.2 ms` at 165 Hz; up to `30.6 ms` at 60 Hz when `eglSwapBuffers()` blocked on the Wayland frame callback).
2. **Why `backing_stores.rs:483` cannot be triggered shell-side on Linux:**
   - Ladybird's 3rd-store growth path (`add_store_if_window_server_still_reads_every_released_store`) relies on `shared_image_buffer_is_in_use()`, which is macOS `IOSurface`-only (`Services/Compositor/BackingStoreFactory.cpp:189`), and `kind_of_added_stores()` allocates `StoreKind::SharedBitmap`, not `StoreKind::SharedGpuImage`.
3. **Safe shell-side `frameSwapped` draw-fence release (no Ladybird patch):**
   - Recording the draw fence strictly on `frameSwapped` (after `QRhiGles2::endFrame()` executes GL commands, with full fallback to a fresh sync-time fence if unsignaled or unsupported) cuts `qt-dmabuf` median hold times on local wheel/touchpad pages from `0.6–0.8 ms` to `0.1 ms` at 60 Hz (`0.2 → 0.1 ms` at 165 Hz) and avoids holding the previous store across a blocking `eglSwapBuffers()` call.
   - In a direct 5-round interleaved YouTube A/B (`fdbe122` alone vs `frameSwapped` draw-fence fix):
     - **165 Hz YouTube:** `143.9 FPS` / `7.0%` missed (`4.7–13.4%`) vs `138.4 FPS` / `11.7%` missed (`4.8–12.5%`) — statistically within run-to-run phase noise of free-running `TimerVSyncScheduler`, because the dominant 2–5 ms hold is waiting for Qt Quick's Wayland swap cadence rather than the ~0.15 ms between `updatePaintNode()` and `frameSwapped()`.
     - **60 Hz YouTube:** `56.9 FPS` / `6.9%` missed (`dt p95 31.1 ms`) → `58.0 FPS` / `5.2%` missed (`dt p95 26.2 ms`).
   - **Conclusion:** no Ladybird patch is needed; the remaining `~5–14%` misses on live YouTube at 165 Hz are YouTube's own `42–51 ms` JS/image-decode bursts plus 2-store phase-beat against `TimerVSyncScheduler` (next lever: `wp_presentation` phase-lock).

---

## Idle CPU, Animated-Page Cost, & Background-Tab Power Check

Measured across the full process tree (`ravel-scroll-bench`, `ladybird-gpu`, `ladybird-render`, `ladybird-net`, `ladybird-image`) on private headless Weston:

| Workload | Window | Refresh Rate | Reported `QScreen::refreshRate()` | Total CPU | % of 1 Core | Frames Painted | Qt Swaps | Notes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Static page (no rAF, no timers) | 15.02 s | 60 Hz | 60.0 Hz | 20 ms | 0.13% | 0 | 0 | Identical idle cost |
| Static page (no rAF, no timers) | 15.02 s | 165 Hz | 165.0 Hz | 20 ms | 0.13% | 0 | 0 | Zero 165 Hz idle ticking |
| `requestAnimationFrame` box animation | 8.02 s | 60 Hz | 60.0 Hz | 340 ms | 4.24% | 311 | 311 | ~39 FPS eff.; `ladybird-render`: 140 ms, `ladybird-gpu`: 90 ms |
| `requestAnimationFrame` box animation | 8.02 s | 165 Hz | 165.0 Hz | 480 ms | 5.98% | 405 | 407 | ~50 FPS eff. (cost likely understated); `ladybird-render`: 340 ms (2.43×), `ladybird-gpu`: 110 ms |

- **Idle static pages:** Ladybird's `TimerVSyncScheduler` is single-shot and does not tick when nothing animates; over a 15 s window, 165 Hz idle CPU (`20 ms`, `0.13%` of 1 core, `0` frames, `0` swaps) is identical to 60 Hz.
- **Actively animating pages:** `requestAnimationFrame` callbacks and animations run up to the monitor's refresh rate (here 2.43× renderer CPU time on a continuous `rAF` animation), matching upstream Ladybird, Chrome, and Firefox. Because this headless Weston `rAF` row only sustained ~39 FPS at 60 Hz (311 frames / 8.02 s) and ~50 FPS at 165 Hz (405 frames / 8.02 s), the 165 Hz animated-page CPU cost at full refresh rate is likely understated here. An optional 60 fps cap on battery (similar to Safari's Low Power Mode) is a sensible future backlog item.
- **Background / sleeping / frozen tabs:** Hidden tabs receive `VisibilityState::Hidden` and **zero** display-metadata/screen-change IPC while hidden (verified in `ravel-display-metadata-tests` and `--verify-lifecycle`), keeping background tabs at 0% CPU.

---

## Verification Results

### Local Verification (NixOS x86_64)

| Check | Result | Notes |
| --- | --- | --- |
| `nix flake check --no-build` | PASS | All flake packages, devShell, checks evaluated cleanly |
| `python3 scripts/changelog.py --check` & `test_changelog.py` | PASS | 43 unreleased fragments, 61/61 unit tests |
| `cargo fmt --all -- --check` | PASS | — |
| `cargo clippy --workspace --all-targets -- -D warnings` | PASS | 0 warnings |
| `cargo test --workspace` | PASS | All Rust unit & e2e tests passed |
| `./scripts/verify-ladybird-pin.sh` | PASS | Pinned `58189a555caa` verified |
| `ctest --test-dir build/shell --output-on-failure` | PASS | 26/26 CTests (incl. 46-check `ravel-display-metadata-tests` and 4 new fence-ordering checks in `ravel-presentation-tests`) |
| Sandboxed offscreen `ravel-shell --smoke-test` + 24 `--verify-*` gates | PASS | 25/25 passed (`--verify-lifecycle` covered in cloud-test below to avoid touching host user D-Bus) |

### Cloud Test (`scripts/cloud-test.sh` on AMD Zen 3)

Run on commit `bb0649e` (the final code + measurement commit before adding this table) on `runic-builder` (AMD EPYC 7B13, 16 CPUs, kernel `6.1.0-59-cloud-amd64`, CPU has AVX-512: **no**), 2026-12-18T11:49Z:

- **Result:** **0 step(s) failed, 0 skipped, 0 retried once for timing**
- **Built closures:** `/nix/store/x9x5c9iqx9qx2fd44dz57yayfl2jgsj2-ravel-0.1.0`, `/nix/store/rvr5ial1qg9pszb3afbrhdida3svpxsl-ravel-tests-0.1.0`
- **Logs:** `/home/builder/ravel-cloud-test/runs/bb0649e-20261218-024337-1214508/logs` on `runic-builder`

| Step | Result | Time | Detail |
| --- | --- | ---: | --- |
| host has swap or zram (lifecycle 4b) | PASS | 0s | `/dev/zram0 8025 MB` |
| `nix build .#ravel .#ravel-tests` | PASS | 2950s | `x9x5c9iqx9qx2fd44dz57yayfl2jgsj2-ravel-0.1.0` |
| engine has no AVX-512 (zmm) | PASS | 41s | 67 ELF files; zmm only in CPUID-dispatched code (imagedecoders 15918, gpu 26, gfx 26, web 26) |
| `ravel-actions-tests` | PASS | 3s | `ravel-actions-tests: ALL PASSED` |
| `ravel-app-icon-tests` | PASS | 0s | `All ravel-app-icon-tests passed!` |
| `ravel-auth-read-tests` | PASS | 1s | `All ravel-auth-read-tests passed!` |
| `ravel-boosts-vim-tests` | PASS | 0s | `ravel-boosts-vim-tests OK` |
| `ravel-browser-discovery-tests` | PASS | 0s | `All ravel-browser-discovery-tests passed!` |
| `ravel-config-parity-tests` | PASS | 1s | `ravel-config-parity-tests: all 1030 checks passed` |
| `ravel-config-writer-tests` | PASS | 1s | `All ravel-config-writer-tests passed!` |
| `ravel-credentials-tests` | PASS | 1s | `OK: all credentials matcher, backend parser, Secret Service, and security tests passed` |
| `ravel-display-metadata-tests` | PASS | 0s | `OK: all per-screen display metadata checks passed` |
| `ravel-download-gate-tests` | PASS | 1s | `OK: all RAV-57 download gate tests passed` |
| `ravel-essentials-tests` | PASS | 0s | `OK: all RAV-35 essentials unit tests passed` |
| `ravel-importer-tests` | PASS | 0s | `ravel-importer-tests OK` |
| `ravel-known-bugs-tests` | PASS | 0s | `ravel-known-bugs-tests: 0 known bug(s) still reproduce, 0 look fixed` |
| `ravel-lifecycle-tests` | PASS | 2s | `All ravel-lifecycle-tests passed!` |
| `ravel-media-probe-tests` | PASS | 0s | `ravel-media-probe-tests: PASS` |
| `ravel-palette-tests` | PASS | 0s | `All ravel-palette-tests passed!` |
| `ravel-presentation-tests` | PASS | 17s | `OK: all Wayland presentation & zero-telemetry checks passed` |
| `ravel-reader-tests` | PASS | 0s | `All ravel-reader-tests passed!` |
| `ravel-rules-tests` | PASS | 4s | `All ravel-rules-tests passed (164 checks)!` |
| `ravel-tabmodel-tests` | PASS | 2s | `OK: all TabManager, RavelConfig, and GlassBridge tests passed` |
| `ravel-update-watcher-tests` | PASS | 0s | `UpdateWatcher tests complete: 78 passed, 0 failed.` |
| `ravel-url-tests` | PASS | 0s | `OK: all URL parsing checks passed` |
| `ravel-wheel-input-tests` | PASS | 1s | `ravel-wheel-input-tests: PASS` |
| `ravel-wonder-icons-tests` | PASS | 0s | `OK: all Lucide Icons parity & integrity checks passed (68 single-centerline 24x24 glyphs)` |
| gates listed in AGENTS.md section 4 | PASS | 0s | 24 gates discovered |
| `ravel-shell --smoke-test` | PASS | 0s | `ravel-shell: open file limit raised from 1024 to 1048576` |
| `--verify-settings` | PASS | 39s | `verify-settings OK (22/22 checks passed)` |
| `--verify-lifecycle` | PASS | 28s | `verify-lifecycle OK (all steps passed, sysfsThawMs=0.082)` |
| `--verify-sleep-ui` | PASS | 27s | `verify-sleep-ui OK (all steps passed)` |
| `--verify-media-spaces` | PASS | 17s | `verify-media-spaces: all checks passed` |
| `--verify-palette` | PASS | 1s | `verify-palette OK (6/6 checks passed, median=0.809ms, p95=7.701ms, warnings=0)` |
| `--verify-icons` | PASS | 2s | `verify-icons OK (7/7 checks passed, warnings=0)` |
| `--verify-context-actions` | PASS | 1s | `verify-context-actions OK (6/6 checks passed, warnings=0)` |
| `--verify-autofill` | PASS | 2s | `verify-autofill OK (9/9 checks passed, warnings=0)` |
| `--verify-essentials` | PASS | 2s | `verify-essentials OK (6/6 checks passed, warnings=0)` |
| `--verify-clipboard` | PASS | 3s | `verify-clipboard OK (6/6 checks passed, warnings=0)` |
| `--verify-auth-read` | PASS | 8s | `verify-auth-read OK (7/7 checks passed, warnings=0)` |
| `--verify-private-session` | PASS | 5s | `verify-private-session OK (6/6 checks passed)` |
| `--verify-agent-bridge` | PASS | 15s | `verify-agent-bridge OK (13/13 checks passed, warnings=0)` |
| `--verify-ricing-onboarding` | PASS | 2s | `verify-ricing-onboarding OK (6/6 checks passed, warnings=0)` |
| `--verify-popouts` | PASS | 10s | `verify-popouts OK (23/23 checks passed, warnings=0)` |
| `--verify-tile-folders` | PASS | 2s | `verify-tile-folders OK (8/8 checks passed, warnings=0)` |
| `--verify-import` | PASS | 2s | `verify-import OK (17/17 checks passed, warnings=0)` |
| `--verify-reader` | PASS | 7s | `verify-reader OK (20/20 checks passed, warnings=0)` |
| `--verify-space-organizer` | PASS | 6s | `verify-space-organizer OK (20/20 checks passed, warnings=0)` |
| `--verify-theme-sync` | PASS | 2s | `verify-theme-sync OK (darkMatched=true, liveLightSwitch=true, liveDarkRestore=true)` |
| `--verify-crash` | PASS | 127s | `verify-crash OK (crash card, memory card, reload, hang notice, wait, reload)` |
| `--verify-select` | PASS | 39s | `verify-select OK (opens at the select at scale 1.0 and 1.33, mouse and keyboard)` |
| `--verify-download-flood` | PASS | 18s | `verify-download-flood OK (first file saved, burst held and asked once)` |
| `--verify-motion` | PASS | 490s | `verify-motion: all checks passed` |
| `--verify-resume` (tests-on shell) | PASS | 39s | `--verify-resume: all smart resume checks passed` |
| `python3 scripts/changelog.py --check` | PASS | 4s | `changelog: OK (43 unreleased fragments)` |
| `python3 scripts/test_changelog.py` | PASS | 2s | `OK` |
| cloud-test rules (sent = commit's) | PASS | 4s | `cloud-test-steps: all checks passed (race reproduced and fixed, cargo 1.99.0)` |
| `cargo test --workspace` | PASS | 23s | `197 passed, 0 failed; 3 workspace crate(s)` |

---

## Out-of-Scope Notes

- **`wp_presentation` phase-lock:** would eliminate the remaining phase-beat misses on 2-store `qt-dmabuf` at 165 Hz (and 60 Hz YouTube) by aligning `TimerVSyncScheduler` to real scanout timestamps via `notify_compositor_display_refreshed`.
- **Battery 60 fps cap, reduced-motion policy, & Smooth scrolling setting:** independent product/UX items for follow-up backlog issues.
