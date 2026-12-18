# RAV-69 Fixes Batch 2 — Per-Screen Refresh Rate (165 Hz) & `qt-dmabuf` Early Release

- **NullBee:** [RAV-69](https://nullbee.com/f/RAV-69)
- **Date:** 2026-12-17
- **Branch:** `TheAirick/rav-69-scroll-fixes-2` (based on `main` `9392f82` after Batch 1 merge, pinned Ladybird `58189a555caa`)
- **Harness:** Test-only `ravel-scroll-bench` (`shell/tests/scroll_bench_main.cpp`, NOT compiled into shipping `ravel-shell`) driven by [`scripts/bench/rav69_scroll_bench.py`](../../../../scripts/bench/rav69_scroll_bench.py)
- **Raw data:** [`raw.json`](raw.json) (reproduce the summary table directly with `python3 scripts/bench/rav69_scroll_bench.py --summarize docs/investigations/rav-69-scrolling/fixes-2/raw.json`)

## Methodology

- **What changed between `before` (`main` `9392f82`, Batch 1) and `after` (Batch 2):**
  1. **Per-screen `set_display_metadata` (`shell/src/engine/DisplayMetadata.h`, `RavelWebViewItem`):** every live visible `RavelWebViewItem` (main tabs, Split View, popups, Peek / Little Arc windows, and PiP windows) reports its window's `QScreen` grouping `display_id`, sanitized refresh rate (preserving fractional rates like `164.9 Hz` and `59.94 Hz`), and effective scale (`devicePixelRatio`), updating on `ItemSceneChange` (e.g. PiP reparenting), `QWindow::screenChanged`, `QWindow::visibleChanged`, `QScreen::refreshRateChanged`, `QScreen::logicalDotsPerInchChanged`, and `ItemDevicePixelRatioHasChanged`. Hidden/sleeping/frozen tabs and unloaded deferred tabs receive **zero** display-metadata/screen-change IPC while hidden and immediately catch up when shown.
  2. **Shortened `qt-dmabuf` release path (`DmaBufTextureImporter`, `RavelWebViewItem`):** `afterRendering` records a GL draw fence for the currently bound backing store and flushes in-flight fence polls before `eglSwapBuffers()` can block on Wayland vsync; when `updatePaintNode()` switches to the next frame's backing store, the already-signaled draw fence lets the previous backing store release immediately inside `updatePaintNode()` instead of waiting through the next frame's render and `eglSwapBuffers()`. **No Ladybird engine patch was needed.**
- **Isolation & fairness:**
  - `before` was built from exact `main` (`9392f82`), `after` from `TheAirick/rav-69-scroll-fixes-2` (`6a8a0dc`), both against the identical pinned 2026-12-17 Ladybird SDK.
  - Every run executed inside a fresh throwaway `HOME`/`XDG_*` sandbox on a private headless Weston 16.0.0 GL compositor (`--backend=headless --renderer=gl --width=1280 --height=800 --shell=kiosk --refresh-rate=60000|165000`). No user session, monitors, `~/.config/ravel`, cgroups, or logins were touched.
  - **5 interleaved rounds** per `(Hz, scenario)` alternating `(before, after)` and `(after, before)`.
  - **Refresh-relative metric:** missed when inter-frame gap exceeds `1.5 × refresh_period` (`> 25.0 ms` at 60 Hz; `> 9.091 ms` at 165 Hz). Inter-frame gaps `> 120 ms` are never dropped.

---

## Results Table (5 Interleaved Rounds per Configuration — Mouse Wheel First)

| Hz | Input | Scenario | Config | Runs (ok) | Eff FPS med (min–max) | Missed (>1.5×T) med (min–max) | dt p50 / p95 / max med (ms) | Hold p50 / max med (ms) | GPU crashes (total) | Load1 med | Extra |
| ---: | --- | --- | --- | :---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 165 | wheel | `yt_public_channel_wheel` | before | 5/5 | 67.0 (63.2–71.0) | 80.6% (77.5–88.7%) | 16.6 / 20.7 / 61.3 | 0.3 / 5.2 | 0 | 5.2 | — |
| 165 | wheel | `yt_public_channel_wheel` | after | 5/5 | **144.7** (131.8–150.6) | **7.6%** (6.1–13.7%) | **6.1 / 12.0** / 54.6 | 1.0 / 5.4 | 0 | 5.0 | — |
| 165 | wheel | `yt_watch_media_wheel` | before | 5/5 | 60.0 (60.0–60.7) | 100.0% (98.8–100.0%) | 16.7 / 17.3 / 20.4 | 0.3 / 1.2 | 0 | 4.4 | probe med 1.60 ms (max 4.40) |
| 165 | wheel | `yt_watch_media_wheel` | after | 5/5 | **163.7** (162.1–165.0) | **0.9%** (0.4–1.8%) | **6.1 / 6.2 / 12.2** | 1.9 / 4.8 | 0 | 4.2 | probe med 1.55 ms (max 3.90) |
| 165 | wheel | `yt_grid_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0%) | 16.7 / 17.5 / 19.0 | 0.2 / 1.3 | 0 | 6.2 | — |
| 165 | wheel | `yt_grid_wheel` | after | 5/5 | **164.0** (163.9–165.1) | **0.7%** (0.0–1.4%) | **6.1 / 6.1 / 12.1** | **0.1** / 4.0 | 0 | 6.0 | — |
| 165 | wheel | `yt_grid_subsurface_wheel` | before | 5/5 | 60.0 (60.0–60.1) | 100.0% (100.0–100.0%) | 16.7 / 17.7 / 18.7 | 1.2 / 1.6 | 0 | 4.7 | — |
| 165 | wheel | `yt_grid_subsurface_wheel` | after | 5/5 | **164.0** (163.9–165.1) | **0.7%** (0.0–0.7%) | **6.1 / 6.1 / 12.1** | 3.2 / 3.5 | 0 | 4.4 | — |
| 165 | wheel | `article_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0%) | 16.7 / 16.9 / 17.3 | 0.2 / 1.4 | 0 | 3.2 | — |
| 165 | wheel | `article_wheel` | after | 5/5 | **163.9** (161.2–164.1) | **0.7%** (0.7–2.8%) | **6.1 / 6.1 / 12.2** | **0.1** / 3.0 | 0 | 3.0 | — |
| 165 | touchpad *(secondary)* | `yt_grid_touchpad` | before | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0%) | 16.7 / 16.7 / 18.8 | 0.2 / 1.4 | 0 | 2.6 | coast 234.4 px (233.1–243.2) |
| 165 | touchpad *(secondary)* | `yt_grid_touchpad` | after | 5/5 | **145.7** (144.7–146.0) | **13.3%** (12.5–14.1%) | **6.1 / 12.1 / 14.1** | **0.1 / 0.3** | 0 | 2.6 | coast 234.1 px (233.3–234.5) |
| 165 | touchpad *(secondary)* | `article_touchpad` | before | 5/5 | 60.0 (60.0–60.1) | 100.0% (100.0–100.0%) | 16.7 / 16.8 / 17.4 | 0.2 / 1.4 | 0 | 2.4 | coast 242.7 px (233.7–253.8) |
| 165 | touchpad *(secondary)* | `article_touchpad` | after | 5/5 | **144.6** (142.4–145.6) | **14.2%** (13.4–14.2%) | **6.1 / 12.1 / 12.5** | **0.1 / 0.3** | 0 | 2.2 | coast 234.2 px (232.8–234.5) |
| 60 | wheel | `yt_public_channel_wheel` | before | 5/5 | 57.1 (51.3–58.0) | 5.3% (5.2–13.7%) | 16.7 / 25.2 / 51.9 | 11.0 / 12.8 | 0 | 2.3 | — |
| 60 | wheel | `yt_public_channel_wheel` | after | 5/5 | 57.9 (54.1–58.2) | 5.3% (5.2–11.3%) | 16.7 / 25.2 / 51.7 | 13.2 / 13.8 | 0 | 2.4 | — |
| 60 | wheel | `yt_watch_media_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 17.3 / 19.2 | 10.4 / 11.1 | 0 | 2.1 | probe med 1.30 ms (max 3.60) |
| 60 | wheel | `yt_watch_media_wheel` | after | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 17.3 / 19.4 | 10.2 / 10.5 | 0 | 1.9 | probe med 1.25 ms (max 3.20) |
| 60 | wheel | `yt_grid_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 17.1 / 18.7 | 0.6 / 12.8 | 0 | 1.6 | — |
| 60 | wheel | `yt_grid_wheel` | after | 5/5 | 60.0 (60.0–60.1) | 0.0% (0.0–0.0%) | 16.7 / 17.2 / 18.8 | **0.1** / 11.8 | 0 | 1.5 | — |
| 60 | wheel | `yt_grid_subsurface_wheel` | before | 5/5 | 60.0 (60.0–60.1) | 0.0% (0.0–0.0%) | 16.7 / 17.1 / 18.9 | 10.5 / 10.6 | 0 | 1.4 | — |
| 60 | wheel | `yt_grid_subsurface_wheel` | after | 5/5 | 60.0 (60.0–60.1) | 0.0% (0.0–0.0%) | 16.7 / 17.1 / 18.9 | 10.5 / 10.6 | 0 | 1.4 | — |
| 60 | wheel | `article_wheel` | before | 5/5 | 60.0 (58.9–60.0) | 0.0% (0.0–1.9%) | 16.7 / 16.9 / 17.5 | 0.9 / 12.5 | 0 | 1.5 | — |
| 60 | wheel | `article_wheel` | after | 5/5 | 60.0 (60.0–60.1) | 0.0% (0.0–0.0%) | 16.7 / 16.9 / 17.3 | **0.1** / 11.8 | 0 | 1.6 | — |
| 60 | touchpad *(secondary)* | `yt_grid_touchpad` | before | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 16.9 / 19.2 | 0.3 / 1.3 | 0 | 9.1 | coast 242.6 px (232.6–243.6) |
| 60 | touchpad *(secondary)* | `yt_grid_touchpad` | after | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 16.8 / 18.7 | **0.1 / 0.3** | 0 | 8.6 | coast 242.8 px (232.8–243.7) |
| 60 | touchpad *(secondary)* | `article_touchpad` | before | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 16.7 / 17.4 | 0.2 / 1.4 | 0 | 6.7 | coast 242.6 px (242.4–243.8) |
| 60 | touchpad *(secondary)* | `article_touchpad` | after | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0%) | 16.7 / 16.8 / 17.4 | **0.1 / 0.3** | 0 | 6.6 | coast 234.0 px (233.7–243.6) |

*Note on `yt_grid_touchpad` / `article_touchpad` at 165 Hz:* the harness injects touchpad swipe steps every `8 ms` (`touchpad_interval_ms = 8`), which is slower than a `6.06 ms` 165 Hz refresh, so ~1 in 4 active-swipe refreshes receives no new scroll delta and naturally waits one extra refresh (`dt p95 = 12.1 ms`, `hold max = 0.3 ms`).

---

## Wayland Fractional / Variable Refresh Rates

Verified directly on private headless Weston (`wl_output::mode` in millihertz):

| Weston `--refresh-rate` | Qt `QScreen::refreshRate()` | Measured Eff FPS (`/article` wheel) | `dt p50 / p95 / max` | Missed |
| ---: | ---: | ---: | ---: | ---: |
| `164900` mHz (164.9 Hz, matching DP-1) | `164.89999389648438` | 162.7 FPS | 6.06 / 6.33 / 12.40 ms | 1.4% |
| `165000` mHz (165.0 Hz) | `165.0` | 164.0 FPS | 6.05 / 6.31 / 12.22 ms | 0.7% |
| `59940` mHz (59.94 Hz) | `59.939998626708984` | 60.0 FPS | 16.67 / 17.02 / 17.44 ms | 0.0% |

Qt Wayland preserves millihertz precision as `qreal` (`refresh_mhz / 1000.0`), and Ladybird's `TimerVSyncScheduler` converts `double` Hz directly to nanosecond frame intervals (`(1e9 / hz) + 0.5`). On VRR monitors, `wl_output::mode` reports the mode's maximum refresh rate and emits `QScreen::refreshRateChanged` on mode switches.

---

## Was the 3rd-Store / `qt-dmabuf` Hold Fix Needed?

**Yes — the shell-side `qt-dmabuf` release-path shortening was needed and sufficient; no Ladybird patch was required.**

1. **With `set_display_metadata` alone (`fdbe122`):**
   - Local pages jumped to 163–164 FPS (`0.7–1.8%` missed), while real signed-out YouTube (`yt_public_channel_wheel`) dropped from `74.6%` missed to `11.1–13.3%` missed (`136.8–140.6 FPS`).
   - Trace analysis of 165 Hz YouTube showed **18 of 22 missed frames** had `qt-dmabuf` deferring release of the previous backing store for `5.8–6.2 ms` (and up to `30.6 ms` at 60 Hz when `eglSwapBuffers()` blocked waiting for Wayland's frame callback).
2. **Why `backing_stores.rs:483` cannot be triggered shell-side on Linux:**
   - Ladybird's 3rd-store growth path (`add_store_if_window_server_still_reads_every_released_store`) relies on `shared_image_buffer_is_in_use()`, which is macOS `IOSurface`-only (`Services/Compositor/BackingStoreFactory.cpp:189`), and `kind_of_added_stores()` allocates `StoreKind::SharedBitmap`, not `StoreKind::SharedGpuImage`.
3. **Shell-side fix (`6a8a0dc`):**
   - Recording a GL draw fence in `afterRendering` and releasing the prior backing store inside `updatePaintNode()` once that draw fence has signaled (plus flushing in-flight fence polls in `afterRendering` before `eglSwapBuffers()`) cut 165 Hz YouTube missed frames nearly in half in a 5-round A/B check (**11.1% → 6.3%**, **136.8 → 143.8 FPS**; **7.6% / 144.7 FPS** in the full 5-round before/after run) and cut local-page median hold times to **0.1 ms** at both 60 Hz and 165 Hz, with zero Ladybird patches.
   - The remaining `~6–8%` misses on live YouTube are mostly YouTube's own 45–55 ms JS/image-decode bursts plus residual 2-store phase overlap when Ladybird's free-running `TimerVSyncScheduler` finishes just after Qt Quick swaps.

---

## Idle CPU & Background-Tab Power Check

Measured across the full process tree (`ravel-scroll-bench`, `ladybird-gpu`, `ladybird-render`, `ladybird-net`, `ladybird-image`) over a 4.03 s quiet window on a static HTML page (no `requestAnimationFrame`, no timers) on private headless Weston:

| Refresh Rate | Reported `QScreen::refreshRate()` | Total CPU (4.03 s window) | % of 1 Core | Idle Frames Painted | Idle Qt Swaps |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 60 Hz | 60.0 Hz | 10 ms (1 kernel tick) | 0.25% | 0 | 0 |
| 165 Hz | 165.0 Hz | 10 ms (1 kernel tick) | 0.25% | 0 | 0 |

- Ladybird's `TimerVSyncScheduler` is single-shot and does not tick when nothing animates; idle CPU at 165 Hz is identical to 60 Hz.
- Hidden/sleeping/frozen tabs receive `VisibilityState::Hidden` and **zero** display-metadata/screen-change IPC while hidden (verified in `ravel-display-metadata-tests` and `--verify-lifecycle`), keeping background tabs at 0% CPU.

---

## Out-of-Scope Notes

- **`wp_presentation` phase-lock:** would eliminate the remaining ~2–4% phase-beat misses on 2-store `qt-dmabuf` at 165 Hz (and 60 Hz YouTube) by aligning `TimerVSyncScheduler` to real scanout timestamps via `notify_compositor_display_refreshed`.
- **Reduced-motion policy & Smooth scrolling setting:** remain independent UX/product decisions; local pages already hit `163.9–164.0 FPS` (`0.7%` missed) at 165 Hz and `60.0 FPS` (`0.0%` missed) at 60 Hz.
