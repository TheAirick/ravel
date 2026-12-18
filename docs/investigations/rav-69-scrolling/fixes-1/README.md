# RAV-69 Fixes Batch 1 — Fair Interleaved Re-Measure (60 Hz & 165 Hz)

- **NullBee:** [RAV-69](https://nullbee.com/f/RAV-69)
- **Date:** 2026-12-17
- **Branch:** `TheAirick/rav-69-scroll-fixes-1` (rebased onto `main` `9aa5d2f`, pinned Ladybird `58189a555caa`)
- **Harness:** On-demand test-only `ravel-scroll-bench` (`shell/tests/scroll_bench_main.cpp`, `EXCLUDE_FROM_ALL`, NOT compiled into shipping `ravel-shell` or default `ravel-tests` builds; build via `cmake --build build/shell --target ravel-scroll-bench`) driven by [`scripts/bench/rav69_scroll_bench.py`](../../../../scripts/bench/rav69_scroll_bench.py)
- **Raw data:** [`raw.json`](raw.json) (reproduce the summary table directly with `python3 scripts/bench/rav69_scroll_bench.py --summarize docs/investigations/rav-69-scrolling/fixes-1/raw.json`)

## Methodology

- **What changed between `before` and `after` (Batch 1 only):**
  1. `pins/ladybird-patches/0002-allow-gpu-mincore.patch`: allow `mincore` in Ladybird's Linux GPU seccomp policy (`SeccompPolicy::allow_gpu_device_operations()`).
  2. `WheelInput` (`shell/src/engine/WheelInput.{h,cpp}`) matches upstream `UI/Qt/WheelInput.cpp` (horizontal sign fix, `QApplication::wheelScrollLines()`, Alt/Shift on discrete and precise deltas), and `RavelWebApplication::platform_reports_scroll_momentum()` returns `false` everywhere except macOS `cocoa` (restoring compositor touchpad fling on Wayland).
  3. `MediaController` (`__ravelCollectMedia` in `shell/src/media/MediaProbeScript.h`): query light DOM (`video, audio`) first and skip the whole-document `*` walk when light DOM already holds an actionable element (audible playing media, a PiP-tagged video, or `window.__ravelProbedMedia`); otherwise also walk shadow roots up to depth 2 and append them.
- **Not in this batch:** `set_display_metadata`, `qt-dmabuf` backing-store hold / 3rd store, `wp_presentation`, reduced-motion policy, and the Smooth scrolling setting.
- **Isolation, reproducibility & caveats:**
  - `before` was built from exact `main` (`142b4cf`) against the unpatched 2026-12-17 Ladybird SDK, adding only the test-only `ravel-scroll-bench` target.
  - `after` was built from `TheAirick/rav-69-scroll-fixes-1` against the patched Ladybird SDK.
  - **Weston provenance:** every run launched a private headless Weston 16.0.0 GL compositor (`--backend=headless --renderer=gl --width=1280 --height=800 --shell=kiosk --refresh-rate=60000|165000`) inside a fresh throwaway `HOME`/`XDG_*` sandbox. Obtain Weston via `nix build nixpkgs#weston -o ~/.cache/ravel/bench/weston` (the harness default) or pass `--weston /path/to/weston`. No user session, monitors, `~/.config/ravel`, cgroups, or logins were touched.
  - **Synthetic-input caveat:** `ravel-scroll-bench` dispatches synthetic `QWheelEvent`s in-process via `QCoreApplication::sendEvent` directly to `RavelWebViewItem`. That exercises Ravel's `WheelInput`, `RavelWebApplication`, and Ladybird's compositor/presentation stack identically across before/after runs, but bypasses Qt Wayland's real `wl_pointer` protocol path (`axis_value120`, `axis_stop`).
  - **Touchpad glide on X11 caveat:** Ladybird's compositor starts a fling on `ScrollGesturePhase::Ended` (`Qt::ScrollEnd`). Qt Wayland delivers `Qt::ScrollEnd` on finger lift (Erik's setup), whereas Qt's `xcb` backend generally does not emit `Qt::ScrollEnd` for touchpad scrolls, so touchpad glide likely applies on Wayland sessions and not X11 sessions.
  - **5 interleaved rounds** per `(Hz, scenario)` alternating `(before, after)` on odd rounds and `(after, before)` on even rounds, with identical input scripts.
  - Load average (1/5/15 min start and end), `ladybird-gpu` crashes (`Compositor process died`), seccomp violations (`Sandbox violation`), and environment variables are recorded for every single run in [`raw.json`](raw.json).
  - **Refresh-relative metric:** the `>1.5×T` column counts inter-frame gaps exceeding `1.5 × refresh_period` (`> 25.0 ms` at 60 Hz; `> 9.091 ms` at 165 Hz). Inter-frame gaps `> 120 ms` are **never dropped** — mid-scroll compositor restarts and long stalls remain in `max`, `>1.5×T`, and `>120ms stalls`. At **165 Hz**, `> 9.091 ms` is **100% by definition** while Ladybird ticks at 60 Hz (`16.7 ms` gaps); at 165 Hz this column measures the **content-rate gap against 165 Hz**, not dropped 60 Hz frames.

---

## Results Table (5 Interleaved Rounds per Configuration — Mouse Wheel First)

Erik scrolls with a **mouse wheel** (touchpad glide is kept as a secondary fix). Rows are ordered with mouse-wheel scenarios first (starting with signed-out public YouTube and heavy YouTube-like stand-ins), followed by secondary touchpad scenarios.

| Hz | Input | Scenario | Config | Runs (active/total) | Eff FPS med (min–max) | >1.5×T *(60 Hz: missed; 165 Hz: content-rate gap)* med (min–max) | dt p50 / p95 / max med (ms) | Hold p50 / max med (ms) | GPU crashes (total) | Load1 med | Extra |
| ---: | --- | --- | --- | :---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 60 | wheel | `yt_public_channel_wheel` | before | **3/5** *(2 crashed out with 0 active frames)* | 43.2 (40.6–54.9) | 13.6% (9.3–18.0) | 16.7 / 38.7 / **258.9** | 4.2 / 13.0 | **7** | 7.9 | >120ms stalls: 2; SIGSYS: 7 |
| 60 | wheel | `yt_public_channel_wheel` | after | **5/5** | **56.0** (55.4–56.0) | **9.1%** (7.1–13.0) | 16.7 / 33.3 / **55.8** | 10.9 / 18.6 | **0** | 8.1 | 0 stalls >120ms |
| 60 | wheel | `yt_watch_media_wheel` | before | 5/5 | 60.0 (58.6–60.0) | 0.0% (0.0–2.5) | 16.7 / 18.0 / 20.4 | 11.8 / 13.8 | **5** | 9.3 | probe med 1.90 ms (max 8.30); SIGSYS: 5 |
| 60 | wheel | `yt_watch_media_wheel` | after | 5/5 | 59.3 (58.5–60.0) | 1.2% (0.0–3.8) | 16.7 / 19.1 / 33.4 | 0.5 / 16.0 | **0** | 10.5 | probe med **0.20 ms** (max 1.70) |
| 60 | wheel | `yt_grid_wheel` | before | 5/5 | 60.0 (58.9–60.1) | 0.0% (0.0–2.0) | 16.7 / 17.9 / 21.2 | 1.1 / 14.6 | 0 | 9.7 | — |
| 60 | wheel | `yt_grid_wheel` | after | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0) | 16.7 / 17.4 / 19.1 | 0.7 / 13.2 | 0 | 9.4 | — |
| 60 | wheel | `yt_grid_subsurface_wheel` | before | 5/5 | 60.0 (60.0–60.1) | 0.0% (0.0–0.0) | 16.7 / 17.8 / 19.1 | 10.8 / 10.9 | 0 | 9.2 | — |
| 60 | wheel | `yt_grid_subsurface_wheel` | after | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0) | 16.7 / 17.2 / 18.6 | 10.5 / 10.6 | 0 | 9.2 | — |
| 60 | wheel | `article_wheel` | before | 5/5 | 60.0 (60.0–60.1) | 0.0% (0.0–0.0) | 16.7 / 17.0 / 17.5 | 1.1 / 12.8 | 0 | 7.5 | — |
| 60 | wheel | `article_wheel` | after | 5/5 | 60.0 (60.0–60.1) | 0.0% (0.0–0.0) | 16.7 / 16.9 / 17.4 | 1.0 / 13.0 | 0 | 6.9 | — |
| 60 | touchpad *(secondary)* | `yt_grid_touchpad` | before | 5/5 | 60.1 (59.7–60.2) | 0.0% (0.0–0.0) | 16.7 / 18.2 / 19.1 | 0.3 / 1.7 | 0 | 8.7 | coast 0.0 px (0.0–0.0) |
| 60 | touchpad *(secondary)* | `yt_grid_touchpad` | after | 5/5 | 60.0 (60.0–60.0) | 0.0% (0.0–0.0) | 16.6 / 17.8 / 20.0 | 0.4 / 2.4 | 0 | 8.8 | coast **242.6 px** (233.5–253.5) |
| 60 | touchpad *(secondary)* | `article_touchpad` | before | 5/5 | 60.1 (60.0–60.2) | 0.0% (0.0–0.0) | 16.7 / 17.1 / 17.5 | 0.4 / 1.8 | 0 | 9.0 | coast 0.0 px (0.0–10.0) |
| 60 | touchpad *(secondary)* | `article_touchpad` | after | 5/5 | 60.0 (60.0–60.1) | 0.0% (0.0–0.0) | 16.7 / 17.2 / 18.7 | 0.3 / 2.2 | 0 | 10.6 | coast **243.8 px** (232.1–253.2) |
| 165 | wheel | `yt_public_channel_wheel` | before | **3/5** *(2 crashed out with 0 active frames)* | 64.3 (47.8–69.2) | 81.7% (76.9–84.9) | 16.6 / 25.1 / **72.7** *(r1 max 293.5)* | 0.3 / 3.6 | **7** | 7.6 | >120ms stalls: 1; SIGSYS: 7 |
| 165 | wheel | `yt_public_channel_wheel` | after | **5/5** | **69.0** (65.2–75.0) | 79.1% (73.3–84.6) | 16.6 / 22.5 / **55.3** | 0.3 / 6.1 | **0** | 7.6 | 0 stalls >120ms |
| 165 | wheel | `yt_watch_media_wheel` | before | 5/5 | 60.0 (59.3–60.7) | 100.0% (98.8–100.0) | 16.7 / 17.8 / 20.1 | 0.3 / 4.0 | **5** | 7.0 | probe med 1.85 ms (max 5.50); SIGSYS: 5 |
| 165 | wheel | `yt_watch_media_wheel` | after | 5/5 | 60.0 (60.0–60.0) | 100.0% (98.8–100.0) | 16.7 / 17.9 / 20.0 | 0.3 / 2.1 | **0** | 6.9 | probe med **0.20 ms** (max 1.80) |
| 165 | wheel | `yt_grid_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0) | 16.7 / 17.3 / 19.0 | 0.3 / 1.4 | 0 | 7.1 | — |
| 165 | wheel | `yt_grid_wheel` | after | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0) | 16.7 / 17.8 / 18.9 | 0.3 / 1.6 | 0 | 7.2 | — |
| 165 | wheel | `yt_grid_subsurface_wheel` | before | 5/5 | 60.0 (58.9–60.2) | 100.0% (98.1–100.0) | 16.7 / 17.7 / 20.5 | 1.3 / 3.8 | 0 | 8.3 | — |
| 165 | wheel | `yt_grid_subsurface_wheel` | after | 5/5 | 60.0 (58.9–60.0) | 100.0% (98.1–100.0) | 16.7 / 18.0 / 20.0 | 1.3 / 2.5 | 0 | 8.2 | — |
| 165 | wheel | `article_wheel` | before | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0) | 16.7 / 17.0 / 17.6 | 0.3 / 1.9 | 0 | 7.6 | — |
| 165 | wheel | `article_wheel` | after | 5/5 | 60.0 (60.0–60.1) | 100.0% (100.0–100.0) | 16.7 / 17.1 / 17.7 | 0.3 / 1.6 | 0 | 7.5 | — |
| 165 | touchpad *(secondary)* | `yt_grid_touchpad` | before | 5/5 | 60.1 (60.1–60.9) | 100.0% (100.0–100.0) | 16.7 / 18.9 / 19.5 | 0.4 / 1.9 | 0 | 6.7 | coast 0.0 px (0.0–20.0) |
| 165 | touchpad *(secondary)* | `yt_grid_touchpad` | after | 5/5 | 60.0 (57.8–60.1) | 100.0% (98.1–100.0) | 16.7 / 16.9 / 19.3 | 0.3 / 2.3 | 0 | 6.8 | coast **241.1 px** (232.5–253.7) |
| 165 | touchpad *(secondary)* | `article_touchpad` | before | 5/5 | 60.1 (60.1–60.2) | 100.0% (100.0–100.0) | 16.6 / 17.0 / 17.4 | 0.3 / 1.5 | 0 | 7.5 | coast 10.0 px (0.0–10.0) |
| 165 | touchpad *(secondary)* | `article_touchpad` | after | 5/5 | 60.0 (60.0–60.0) | 100.0% (100.0–100.0) | 16.7 / 16.8 / 17.6 | 0.3 / 1.8 | 0 | 7.3 | coast **244.4 px** (232.0–252.6) |

*Note on `yt_public_channel_wheel` `before` counts:* On signed-out YouTube (`https://www.youtube.com/@LadybirdBrowser/videos`), **10 out of 10 `before` runs** crashed `ladybird-gpu` with `SIGSYS` (`mincore`, 14 total crashes across 60 Hz and 165 Hz). In 4 of those 10 runs (`60 Hz r1, r4`; `165 Hz r2, r5`), double crashes during the load/scroll transition left **0 active scroll frames** in the measurement window; the FPS/missed medians for `before` are computed over the 3/5 surviving runs at each rate (and 3 of those 6 surviving runs still suffered 259–293 ms mid-scroll restart stalls). Across all **10 out of 10 `after` runs**, there were **0 crashes, 0 SIGSYS violations, 0 stalls >120 ms, and 5/5 active scroll runs** at both refresh rates.

---

## Summary of Batch 1 Effects

1. **Mouse-wheel YouTube scrolling & GPU seccomp `mincore` patch (`0002-allow-gpu-mincore.patch`):** Eliminated **24/24 `ladybird-gpu` SIGSYS crashes** across signed-out public YouTube (14 → 0) and the WebGL watch stand-in (10 → 0), and dropped crash-induced 0-frame dropouts from **4/10 runs to 0/10**. Across the surviving runs on 60 Hz public YouTube (`3/5` before vs. `5/5` after), effective FPS rose from **43.2 (40.6–54.9) to 56.0 (55.4–56.0)** (surviving runs), missed refreshes dropped from **13.6% to 9.1%**, and median worst-frame gap dropped **4.6×** (**258.9 ms → 55.8 ms**). Wheel input now also matches upstream `UI/Qt/WheelInput.cpp` (horizontal sign fix, `QApplication::wheelScrollLines()`, Alt/Shift on every delta).
2. **`MediaController` light-DOM early-out (wheel watch stand-in):** Measured through Ravel's actual `evaluateJavaScript` injection path (`maxCount = 64`) on the 7,200-node + 30-shadow-root watch stand-in, probe duration dropped **~9.5×** (**1.90 ms → 0.20 ms** median at 60 Hz; **1.85 ms → 0.20 ms** at 165 Hz; max **8.30 ms → 1.70 ms**). After review, the early-out is gated on actionable light-DOM media (audible playing, PiP-tagged, or currently probed) so a paused decoy or muted ad never hides a shadow-DOM player while playing YouTube watch pages keep the same ~9.5× speedup. Steady-state scroll FPS was already 60.0 FPS, so this is clean main-thread hygiene rather than a primary scrolling bottleneck.
3. **Touchpad glide (`platform_reports_scroll_momentum = false` except macOS `cocoa`, secondary):** On Wayland, post-lift touchpad coast jumped from **0.0–10.0 px** (dead stop) to **241–244 px** (spread 232–254 px) across all 20 interleaved `yt_grid_touchpad` and `article_touchpad` runs at both 60 Hz and 165 Hz (synthetic Qt wheel events; likely Wayland-only, as Qt `xcb` generally omits `Qt::ScrollEnd`).

---

## What This Re-Measure Says About the Deferred Items

1. **`set_display_metadata` per screen (expected next step):**
   - On a 165 Hz output (`weston --refresh-rate=165000`, matching Erik's DP-1 at 164.9 Hz), Ravel leaves Ladybird locked at **60.0 FPS (`dt p50 = 16.6–16.7 ms`)**, giving a 100.0% content-rate gap against `> 9.091 ms` on every local page and 79.1% (73.3–84.6%) on real YouTube. Every scroll frame sits on screen for 2 or 3 refreshes (2.75:1 pulldown judder). Wiring `set_display_metadata` per screen is therefore the expected highest-impact next step (to be verified directly at 165 Hz in Batch 2).
2. **`qt-dmabuf` backing-store hold / 3rd store (pair with or validate immediately after `set_display_metadata`):**
   - **Good news at 165 Hz:** Because a 165 Hz compositor swaps every 6.06 ms instead of 16.67 ms, `qt-dmabuf` median backing-store hold drops from **10.9 ms** (at 60 Hz YouTube) to **0.3 ms** (at 165 Hz across all pages), and max hold drops to **1.6–2.3 ms** on local pages.
   - **Remaining risk at 165 Hz & 60 Hz:** On real YouTube at 165 Hz, `qt-dmabuf` max hold still reaches **6.1 ms** (1.0 full 165 Hz period), and at 60 Hz real YouTube still shows **9.1% (7.1–13.0%)** missed refreshes (`dt p95 = 33.3 ms`, hold median `10.9 ms`, max `18.6–27.7 ms`) even with zero GPU crashes. Once `set_display_metadata` unlocks 165 Hz ticks (`6.06 ms`), holding a 2-store pool for 3–6 ms can skip ticks on real YouTube. Batch 2 should wire `set_display_metadata`, re-measure at 165 Hz with this harness, and pair it with shortening the `qt-dmabuf` release path or enabling Ladybird's 3rd-store growth path (`backing_stores.rs:483`) if 165 Hz missed-frame rate stays elevated.
3. **`wp_presentation` phase-lock (after `set_display_metadata` + 3rd store):**
   - At 60 Hz, hold times still swing between `0.5 ms` and `11.8 ms` across runs (`yt_watch_media_wheel`, `yt_public_channel_wheel`) because Ladybird's `TimerVSyncScheduler` free-runs at arbitrary phase relative to scanout. A 3rd backing store absorbs phase drift more directly; `wp_presentation` should follow after 165 Hz pacing and store release are measured.
4. **Reduced-motion policy & Smooth scrolling setting:**
   - Neither is a performance blocker (plain article and `yt_grid` hit 0.0% missed at 60 Hz). Keep both as separate product/UX decisions once high-refresh pacing is settled.

---

## Verification Test-Pass Table

Local builds ran under `runic-build-slot` (cloud builder `runic-builder` was unavailable due to GCP capacity); all tests ran headless (`QT_QPA_PLATFORM=offscreen`) in fresh throwaway `HOME`/`XDG_*` sandboxes.

| Step | Result | Detail |
| --- | :---: | --- |
| `nix flake check --no-build` | PASS | All flake outputs and checks evaluated cleanly |
| `python3 scripts/changelog.py --check` | PASS | 42 unreleased fragments valid (re-run after review wording update) |
| `python3 scripts/test_changelog.py` | PASS | 61/61 tests OK |
| `scripts/ladybird-nightly.sh --check-patches` | PASS | `0001` & `0002` both `applies / keep` cleanly on pinned `58189a555caa` |
| `scripts/verify-ladybird-pin.sh` | PASS | Pin verified cleanly |
| `cargo fmt --all -- --check` | PASS | Clean |
| `cargo clippy --workspace --all-targets -- -D warnings` | PASS | 0 warnings |
| `cargo test --workspace` | PASS | All Rust workspace tests passed |
| `shipping-binary-clean` (`.#ravel/bin/.ravel-shell-wrapped`) | PASS | 0 `SCROLL_TRACE` / `ScrollBench` / `SmoothScrollAnimator` / bench env strings |
| `ravel-wheel-input-tests` | PASS | 26/26 checks (re-run after rebase onto `main` `9aa5d2f`) |
| `ravel-media-probe-tests` | PASS | 23/23 checks including paused light-DOM decoy + playing shadow video & muted light-DOM ad + PiP shadow video (re-run after review fix) |
| `ravel-tabmodel-tests` | PASS | All checks including RAV-62 played-only `MediaController` suite (re-run after review fix) |
| `ravel-presentation-tests` (packaged `.#ravel-tests`) | PASS | `OK: all Wayland presentation & zero-telemetry checks passed` |
| Remaining 19 packaged `ravel-*-tests` + `ravel-known-bugs-tests --fuzz 3000 --steps 200` | PASS | All 19 binaries + 3000×200 fuzz passed |
| `--smoke-test` + all 25 headless `--verify-*` gates | PASS | All 26 passed (`--verify-media-spaces` incl. RAV-62 11a–11c and `--verify-resume` incl. 18a–18o re-run after review fix; `--verify-autofill` 9/9; `--verify-motion` all curves & 200-tab budgets) |
| `tests/ladybird-regressions/gpu-seccomp-mincore/run.sh` (unpatched engine) | PASS (fails as expected) | Exit 1 (`Sandbox violation ... syscall unknown (27)`, `Compositor process died`) |
| `tests/ladybird-regressions/gpu-seccomp-mincore/run.sh` (patched engine) | PASS | Exit 0 (`WEBGL_DONE:WEBGL_OK:WebKit WebGL, 0 compositor crashes`); exits 77 if WebGL context is unavailable |
| `tests/ladybird-regressions/download-attribution/run.sh` (`.#ravel`) | PASS | `held blob: files never reach the disk` |
