# RAV-55 investigation: speed audit of Ravel's own code (no Ladybird changes)

NullBee: RAV-55 (a step of RAV-52, "keep working on performance").
Date: 2026-12-15. Branch `TheAirick/rav-55-speed-audit`, measured at `491c244` (main) plus the
one quick win described in [§4](#4-quick-win-landed-on-this-branch) (commit `6139e9b`).

Scope: what we can make faster or lighter **without patching Ladybird source**: the shell (QML and
C++), the Rust crates, how we call LibWebView, process placement, and packaging-level build
options. Anything that needs a Ladybird patch is in [§5 Upstream ideas](#5-upstream-ideas).

---

## TL;DR

Ravel is already fast in most of what we measured. An awake tab switch is **2.2 ms** to the next
frame. Thawing a frozen tab takes **2.5 ms** wall time. Idle with 20 tabs uses **~0% CPU** at
**0.8 wakeups/s**. The shell's memory barely grows with tab count (**~100 KB per tab**). The places
where a user can feel the cost are:

1. **Startup.** On a normal (warm) launch the sidebar takes **838 ms** to appear and the first page
   **898 ms**. About **300 ms** of that is the GUI thread sitting idle, blocked inside upstream
   `launch_services()` while it waits for the GPU/compositor helper to connect. Another **~130 ms** is
   our own Vulkan GPU probe running on the GUI thread, which loads all 14 Vulkan drivers on the
   system. Both can be taken off the critical path from Ravel's side.
2. **Big sidebars.** Rebuilding a 200-tab sidebar (switching Spaces) costs **25 ms of GUI work**.
   That's three dropped frames at 120 Hz. Most of it is creating and destroying delegates
   (`ListView` has no `reuseItems`). A quarter of the QML is still interpreted, because untyped
   helper functions block the ahead-of-time compiler.
3. **Packaging.** The Ladybird engine in our flake is compiled with **`-march=native`** (AVX-512),
   because nixpkgs passes **stale CMake option names**. Neither LTO nor the "portable CPU baseline"
   that nixpkgs asks for actually applies. That makes the Ravel package non-portable, and it is the
   likely cause of the "cloud VM SIGILLs on SDK binaries" problem.

One safe quick win is on this branch. Giving types to six `Theme`/`Motion` helper functions moves
**372 more bindings and functions** onto the compiled path, with no change in behavior. That trims the
200-tab sidebar rebuild by about 1 ms (3–4 %).

---

## 1. Method

- **Build measured:** the Nix release build of `491c244`, `/nix/store/3q5jxybz…-ravel-0.1.0`
  (built on the cloud builder with `runic-cloud-build`, run locally). The shell is built with
  CMake `Release` (`-O3 -DNDEBUG`). The Ladybird engine is the pinned `0-unstable-2026-12-12`.
- **Machine:** Ryzen 7 7800X3D, RTX 4070 SUPER (NVIDIA proprietary driver), NVMe.
- **Display:** headless weston (GL renderer, kiosk shell, 1280×800) on a private socket. The shell
  runs under `taskset -c 4-7,12-15 nice -n 10` with a throwaway HOME/XDG tree,
  `DBUS_SESSION_BUS_ADDRESS=disabled:`, and MPRIS and Hyprland IPC turned off. Erik's running Ravel,
  its cgroups and his config were never touched, and no input was sent to the desktop.
- **Clock sources:**
  - Qt's own render-loop log (`qt.scenegraph.time.renderloop`, forced to stderr). It gives polish,
    sync, render and swap time per frame.
  - `RAVEL_DEBUG_GRAPHICS=1`, which logs every page frame the shell receives and presents.
  - The palette socket, used to drive tab and Space switches with no synthetic input.
  - `perf record -e cycles:u --call-graph dwarf` for attribution.
  - `/proc/<pid>/smaps_rollup` for PSS.
- **Pages:** a local `ThreadingHTTPServer` serving small HTML pages and 32×32 favicons, so network
  time is ~0 and what's left is Ravel plus the engine.
- **Noise:** load average stayed between 0.4 and 1.9. From 12:40, `runic-build-slot` reported
  "Game on" (Erik playing). The Vulkan-filter row was taken while 6 compiler processes were running.
  Those rows are marked *noisy*.
- **Harness:** [`scripts/bench/shell_audit.py`](../../scripts/bench/shell_audit.py) (stdlib only).
  Scenarios are `startup`, `switch`, `idle` and `spaces`. Every run records the load before and
  after. Example:

  ```sh
  python3 scripts/bench/shell_audit.py startup --bin "$(nix eval --raw .#ravel)/bin/ravel-shell" \
      --tabs 50 --runs 7 --warm-cache --out /tmp/startup-warm.json
  python3 scripts/bench/shell_audit.py spaces --bin … --tabs 200 --switches 20
  ```

Not measured, with the reason:

- **Sidebar scroll and drag frame rate.** Headless weston has no input device, and we don't send
  synthetic input to the desktop. The Space switch (a full sidebar rebuild of 100 rows) is used as
  the delegate-churn proxy. A real scroll test needs weston's test plugin or a `--verify-*`
  self-driver.
- **Smart resume of an unloaded tab.** This needs a tests-ON build (`RAVEL_BUILD_TESTS`). The
  cloud VM can't run SDK binaries, and local builds were limited by game mode.
- **Enter → navigation start.** This was code-read rather than timed (see finding 10).

## 2. Baseline

All times are milliseconds from process start (`exec`), as **median (min–max), n** unless noted.

| What | Result | Notes |
| --- | --- | --- |
| **Cold start, 50-tab session** (fresh profile, no caches): first sidebar frame | **628** (593–683), n=7 | first frame: render 59, swap 42, polish 31, blockedForSync 124 (no shader cache yet) |
| Cold start: first page pixels on screen | **1089** (1036–1154), n=7 | |
| **Warm start, 50-tab session** (normal relaunch): first sidebar frame | **838** (829–858), n=7 | render 3 (pipeline cache works); slower than cold, see finding 1 |
| Warm start: first page pixels on screen | **898** (888–951), n=7 | 3–4 page viewport resizes in the first 3 s |
| Warm start with `SystemFacts.json` deleted | sidebar **538** (529–609); page **1101** (1043–1168), n=7 | shows the 300 ms compositor handshake moving off the first frame |
| Warm start, Vulkan loader limited to NVIDIA (`VK_LOADER_DRIVERS_SELECT`) | sidebar 831 (807–889); page 901 (881–949), n=7 | *noisy* (6 compiles running); no change |
| **Awake tab switch** (20 tabs): request → next frame | **2.19** (1.88–3.85), p90 2.77, n=30 | 2 frames per switch, 0 ms GUI polish |
| First visit to a deferred (never-loaded) tab, local page | **17** (4–48), n=6 | |
| Palette socket round trip (activate a tab) | **1.14** (0.97–1.50), n=30 | |
| **Frozen tab thaw** (`--verify-lifecycle`, 3 runs) | sysfs thaw **0.05–0.06**; wall activate **2.4–2.7** | page-ins on a real long-frozen tab add 50–300 ms (RAV-7/RAV-48 docs) |
| **Space switch, 200 tabs in 2 Spaces** (sidebar rebuild): request → first frame | **28.7** (27.3–35.0), p90 34.0, n=20 | max GUI polish **25** (24–31); worst frame gap 16.9; settles in 205 (animation) |
| **Idle, 20 tabs (6 awake), 30 s**: shell CPU | **0.00–0.03 %**, n=2 | 0.8 wakeups/s (GUI 0.73, IPC 0.1); 0 frames rendered |
| Idle: Ladybird processes | 0.03–0.07 % each | GPU, 2 renderers, 2 network |
| **Shell memory** (PSS / RSS / anon), 20 tabs | **247 MB** / 354 MB / 135 MB | 1 tab 232 MB; 50 tabs 250 MB; 200 tabs 253 MB ⇒ ~100 KB per tab |
| Shell memory, Qt offscreen platform (no GPU) | 135 MB PSS / 62 MB anon | so **~100 MB of the shell is the NVIDIA GL driver** |
| Other processes (20 tabs, 6 awake) | GPU process 148 MB; 2 renderers 86 MB; 2 network 16 MB (PSS) | |
| **QML compiled ahead of time** (qmlcachegen `--dump-aot-stats`) | **9332 / 13130 (71.1 %)** | 689 entries blocked by "call to untyped JavaScript function" |

### Where warm-start time goes (perf, main thread)

| Window (ms from exec) | What the GUI thread is doing |
| --- | --- |
| 0–35 | dynamic linking (198 shared libraries) |
| 35–60 | `QApplication`, config load |
| 40–170 | `Ravel::presentation_gpu_info()`: `vkCreateInstance` loads **all 14 Vulkan ICDs** (lavapipe + LLVM included), then enumerates devices (~65 ms on CPU, ~130 ms wall) |
| 170–220 | `WebView::Application` init: ICU, OpenSSL, sqlite profile |
| **220–550** | **idle, blocked** in upstream `launch_services()` → `launch_compositor_process()` → synchronous `try_create_presentation_connection()`, waiting for `ladybird-gpu` to come up |
| 550–760 | `QQmlApplicationEngine::loadFromModule` (QML type loading, AOT lookup validation, delegate creation for the session's rows), Wayland/EGL init |
| ~840 | first sidebar frame swapped |

Upstream only takes the blocking path when `SystemFacts.json` is cached (`Application.cpp:2556`).
That is every launch except the very first, which is why "warm" is slower than "cold" for the
first sidebar frame.

## 3. Findings, ranked by user-visible win ÷ effort

| # | Finding | Win | Effort | Risk |
| --- | --- | --- | --- | --- |
| 1 | GPU probe on the GUI thread, all 14 Vulkan drivers | −100…130 ms every start | S–M | Low |
| 2 | QML untyped helpers keep bindings interpreted | first step −3…4 % of a sidebar rebuild (measured); more with the rest typed | S | Low (**first step landed**, §4) |
| 3 | Sidebar `ListView` recreates every delegate | 200-tab rebuild 25 → ~12 ms | M | Medium |
| 4 | Engine attach blocks the first frame ~300 ms | −250…300 ms to first sidebar frame | M–L | Medium |
| 5 | Ladybird built `-march=native`, stale LTO/CPU flags | portability bug; LTO maybe −5…10 % engine CPU | S | Low/Medium |
| 6 | Session save (JSON + fsync) on the GUI thread on every switch | −1…2 ms per switch, and no fsync stalls under disk load | S–M | Low |
| 7 | One `configChanged` signal for 100 properties | settings/theme changes re-run ~580 bindings | M | Low |
| 8 | Media poll keeps probing paused tabs every 1.5 s | idle wakeups in renderers | S | Low |
| 9 | Fullscreen inset animates before the first frame | 1–2 extra page relayouts at start | S | Low |
| 10 | Enter → navigation start | already clean, no work needed | – | – |
| 11 | Shell build: no LTO, `QApplication` (Widgets) | ≤10 ms start, small CPU | S | Low |
| 12 | NVIDIA GL driver ≈ 100 MB of the shell's PSS | none practical | – | – |

### 1. GPU probe runs on the GUI thread and loads every Vulkan driver

- **Cause:** `shell/src/main.cpp:1722` calls `Ravel::presentation_gpu_info()`
  (`shell/src/engine/WaylandGpu.cpp:301-360`) synchronously before the engine starts. It calls
  `vkCreateInstance`, which dlopens all 14 ICD manifests in `/run/opengl-driver/share/vulkan/icd.d`
  plus the implicit layers, including lavapipe and libLLVM. Then it enumerates every physical device
  just to match the compositor's DRM node. The result is the same on every launch.
- **Fix (pick one or combine):**
  - (a) Cache `PresentationGpuInfo` in `$XDG_CACHE_HOME/ravel/gpu.json`, keyed on the compositor's
    main device `dev_t`, the ICD manifest names and mtimes, and the NVIDIA/Mesa driver versions.
    Probe only on a miss.
  - (b) Start the probe on a `QThread` at the top of `main()` and join it where the result is first
    needed (`RavelWebApplication::platform_presentation_gpu_device()`).
  - (c) For the probe only, set `VK_LOADER_DRIVERS_SELECT` to the driver that owns the compositor's
    render node.
- **Gain:** ~100–130 ms off every warm start (first sidebar frame and first page). It also avoids
  ~65 ms of CPU and keeps lavapipe/LLVM out of the shell's address space. (The PSS change from the
  ICD filter alone was within noise.)
- **Risk:** low, provided the cache is invalidated when drivers or GPUs change. The fallback is
  today's behavior.

### 2. Untyped `Theme`/`Motion` helpers keep a quarter of the QML interpreted

- **Cause:** `shell/qml/Theme.qml:14,20,21,82,161` (`pick`, `inkA`, `withA`, `agentTint`,
  `settingsTileSelGlyph`) and `shell/qml/Motion.qml:11` (`ms`) have no type annotations. Every
  binding that calls them (`Theme.withA` is called 170 times, `Theme.inkA` 121) falls back to the
  interpreter. In the perf profile of a 200-tab sidebar rebuild, 11–12 % of GUI time is
  `QV4::Moth::VME` (interpreted JS) and 26 % is binding setup.
- **Fix:** add the types. **Done on this branch**, see §4. The remaining 306 "untyped call" sites are
  per-component helper functions in `SidebarList.qml`, `WebCanvasFrame.qml`, `Main.qml`,
  `PopoverCard.qml` and `OnboardingWizard.qml`. The next most common blocker is "Could not find
  property X" (388), mostly `var`-typed model data and cross-file id lookups.
- **Gain:** 71.1 % → 73.9 % compiled (+372 entries). `Theme` goes 42→151 of 169, `Motion` 11→55 of
  60, `TabRow` 236→254 of 272, `FolderTile` 177→189, `SplitTabRow` 133→143. Measured effect on the
  sidebar rebuild is in §4.
- **Risk:** low. qmlcachegen reports **zero** entries that compiled before and fail after.

### 3. The sidebar `ListView` recreates every delegate

- **Cause:** `shell/qml/components/SidebarList.qml:1207` (`ListView`, `cacheBuffer: 400`, a
  `DelegateChooser` with 6 kinds of row) has no `reuseItems`. A Space switch, a big folder
  open/close, or a structural rebuild makes `SidebarListModel::applyDiff`
  (`shell/src/model/SidebarListModel.cpp:1013`) remove and insert rows. Each new row is a fresh
  incubation. perf of a 200-tab Space switch (~24 ms GUI) breaks down as:
  - 55 % delegate creation (`QQmlDelegateModel` incubate, `applyInsertionChange`)
  - 14 % destroying the old delegates
  - ~3 % `QQuickToolTip` attached objects created per row (`TabRow.qml:115-117,728`)
  - ~2.5 % destroying `QQuickShape` icons
  - ~4 % text shaping
- **Fix:**
  - `reuseItems: true`, with `ListView.onReused`/`onPooled` handlers in `TabRow`, `FolderTile` and
    `SplitTabRow` to reset hover, drag, rename and animation state.
  - Create the row ToolTips lazily (a `Loader` or one shared ToolTip bound to the hovered row).
  - Check that `cacheBuffer: 400` isn't creating more rows than the viewport needs at startup.
- **Gain:** about half of the rebuild cost: 200-tab Space switch from ~25 ms to an estimated
  ~10–13 ms of GUI work, inside one 120 Hz frame budget at 100 visible rows. Folder expand/collapse
  and scroll get the same benefit.
- **Risk:** medium. Reused delegates carry state; every per-row `property` that isn't bound to model
  roles must be reset. `--verify-tile-folders`, `--verify-essentials` and drag tests must still pass.

### 4. Attaching the engine blocks the first sidebar frame for ~300 ms

- **Cause:** `shell/src/main.cpp:1783` calls `RavelWebApplication::create(...)` before the QML engine
  exists (`main.cpp:1997`, `loadFromModule`). Inside it, upstream `WebView::Application::launch_services()`
  (`Libraries/LibWebView/Application.cpp:2304`) calls `launch_compositor_process()` (`:2700`). That
  waits synchronously in `try_create_presentation_connection()` until `ladybird-gpu` is running.
  Upstream does this whenever `SystemFacts.json` is cached (`:2556`), so on every normal launch the
  GUI thread is idle from ~220 to ~550 ms.
- **Fix (Ravel side, no patch):** start up in two phases. Build the QML engine and show the window
  with the sidebar (session model only, no `RavelWebViewItem` page yet) first. Then, from
  `QQuickWindow::frameSwapped` of the first frame, call `RavelWebApplication::create` and attach the
  page views. The session model, sidebar and URL pill don't need the engine. `RavelWebViewItem`
  already supports deferred pages (`m_pendingUrl`).
- **Gain:** first sidebar frame at about **540 ms instead of 838 ms**. The `SystemFacts`-deleted run
  shows this ordering: sidebar at 538 ms. The first page would land at about the same time as today
  (~900 ms), or slightly later if the handshake can't overlap with QML loading. Combined with
  finding 1, the warm first sidebar frame should drop to ~420 ms.
- **Risk:** medium. Several singletons (`TabLifecycleManager`, `MediaController`, the palette and
  automation servers) assume the web app exists at QML load. Each needs a null-check or a "web app
  ready" signal. The GUI thread still blocks ~300 ms right after the first frame, so the window is
  visible but briefly unresponsive. The real fix is upstream (§5, idea 1).

### 5. The Ladybird engine is built with `-march=native` and no LTO, through stale flag names

- **Cause:** `flake.nix:67-146` overrides nixpkgs' `ladybird`. Its `cmakeFlags` (seen with
  `nix eval .#ladybird-engine.unwrapped.cmakeFlags`) contain `-DENABLE_LTO_FOR_RELEASE=FALSE` and
  `-DENABLE_CI_BASELINE_CPU=TRUE`. The pinned upstream source doesn't know those names any more. The
  options are now `LADYBIRD_ENABLE_LTO` (default OFF, `Meta/CMake/cmake_options.cmake:81`) and
  `LADYBIRD_BASELINE_CPU_TARGET` (default OFF, `:49`). With the baseline off and no cross-compile,
  `Meta/CMake/compile_options.cmake:79-81` adds `-march=native` (and `-Ctarget-cpu=native` for
  Rust). The engine in the store contains **~152,000 AVX-512 (`zmm`) instructions** in
  `liblagom-web.so` alone.
- **Effect:**
  - Today: a **portability bug**. The engine only runs on CPUs at least as new as the machine that
    built it. That is the likely cause of "the cloud VM SIGILLs on SDK binaries". Anyone substituting
    our build from a cache on an older CPU gets SIGILL. It also breaks build reproducibility.
  - LTO is off, which wasn't a decision anyone made.
- **Fix:**
  - In the flake's `overrideAttrs`, pass the real names. Use `LADYBIRD_BASELINE_CPU_TARGET=ON` (or
    an explicit `-march=x86-64-v3`) for the distributed package. A separate opt-in "native"
    variant can be offered if wanted.
  - Then try `LADYBIRD_ENABLE_LTO=ON` as a separate, measured step: Speedometer with
    `scripts/bench/speedometer.sh`, plus engine-process PSS. Expect a much longer engine build.
  - Separately, send nixpkgs a fix for the stale names.
- **Gain:**
  - Correctness first.
  - LTO typically gives single-digit-percent CPU and some binary-size wins. That's unmeasured here;
    measure it before keeping it.
  - Moving from native to v2/v3 may *cost* a few percent on this machine. Measure that too.
- **Risk:** low for the flag fix. Medium for LTO: build time and memory, and possible miscompiles,
  which `--verify-*` and Speedometer would catch.

### 6. Session saves run on the GUI thread on every tab/Space switch

- **Cause:** `TabManager` schedules a save (300 ms debounce, `shell/src/model/TabManager.cpp:49,131`)
  on `activeTabChanged`, `structureChanged`, `workspacesChanged` and others. `saveSessionNow`
  (`:9187`) serializes the whole session, including favicons as base64 data URLs. It writes
  **indented** JSON (`shell/src/model/SessionStore.cpp:61`) and calls `QSaveFile::commit()` (`:69`,
  write + fsync + rename) on the GUI thread. That was 5 % of GUI time per Space switch with 200 tabs
  (~1.2 ms; serialization alone 3.4 %). On an idle NVMe the fsync is cheap. When the disk is busy
  (compiles, game updates, Steam), an fsync on the GUI thread can stall a frame for tens of ms.
- **Fix:**
  - Serialize on the GUI thread (it's cheap), then hand the bytes to a worker thread for
    write + fsync + rename.
  - Skip the write when the bytes hash the same as the last save.
  - Use `QJsonDocument::Compact`.
  - Move favicons out of the session into a content-addressed favicon cache, keeping only a hash in
    the session.
- **Gain:** −1–2 ms per switch at 200 tabs, a smaller session file, and no fsync stalls on the GUI
  thread.
- **Risk:** low. Keep the shutdown path synchronous (`saveSessionNow` at quit must still finish
  before exit).

### 7. One coarse `configChanged` signal for 100 properties

- **Cause:** `shell/src/config/RavelConfig.h` declares 114 `Q_PROPERTY`s, and **100** of them share
  `NOTIFY configChanged`. QML reads `RavelConfig.*` ~580 times, and 13+ C++ listeners connect to it,
  including one per `RavelWebViewItem` (`RavelWebViewItem.cpp:1245`). Any setting change, an OS
  light/dark switch, or a config-file reload re-evaluates every one of those bindings in every live
  delegate. A 200-row sidebar re-runs its whole binding set. `SidebarListModel` also rebuilds its
  rows on `configChanged`.
- **Fix:** split into a few signals by area (`appearanceChanged`, `tabsChanged`,
  `lifecycleChanged`, `mediaChanged`, `chromeChanged`, …), or give the hot properties their own
  notifiers, as `sidebarWidth` and `sidebarCollapsed` already have. Emit only when a value actually
  changed.
- **Gain:** not measured, because the harness can't toggle settings yet. Expect a theme switch with
  200 tabs to go from a full-sidebar re-evaluation to only the bindings that depend on appearance.
- **Risk:** low, but wide. Each QML binding has to keep working, which `qmllint` and `--verify-settings`
  check.

### 8. The media poll keeps probing paused tabs every 1.5 s

- **Cause:** `shell/src/media/MediaController.cpp:1056-1100`. Once a tab has been audible it stays in
  `m_tabStates` until it navigates, unloads or closes. `onPollTimerTick` runs a JS probe in that
  tab's renderer every **1.5 s** (500 ms if playing), as long as the page is live. A paused YouTube
  tab in the background wakes its renderer ~40 times a minute forever. This wasn't measurable in the
  sandbox's idle run because no media played.
- **Fix:**
  - Stop polling a tab once its probe reports paused, silent and no PiP. Resume on
    `isAudibleChanged` (already wired at `:785`) or when the tab is activated.
  - Never probe a tab whose renderer is frozen.
- **Gain:** removes a permanent 0.67 Hz wakeup per paused-media tab, in both the renderer and the
  shell. Small, but this is exactly the "less resources" Erik asked for.
- **Risk:** low.

### 9. The fullscreen inset animates before the first frame

- **Cause:** `shell/qml/Main.qml:1058` (`Behavior on inset`) animates the page inset 6 → 0 when the
  window starts fullscreen or maximized. During startup the page viewport resizes 966 → 971 → 971.7
  → 972 px, which is 2–4 page resizes and relayouts in the first 3 s. Every resize makes the
  renderer relayout and allocate a new buffer.
- **Fix:** turn the Behavior off until the first frame is swapped, e.g.
  `enabled: root.firstFrameShown`.
- **Gain:** 1–3 fewer page relayouts at start. It's largest on pages with heavy layout.
- **Risk:** low.

### 10. Enter → navigation start is already clean

`UrlPill.qml:916` `onAccepted` calls `TabManager::navigateActive` (`TabManager.cpp:2149`), and from
there:

1. `RavelConfig::resolveAddressInput`: pure string work.
2. `FallbackLauncher::tryAutoRedirect`: returns at once unless fallback domains are configured.
3. `RavelWebViewItem::loadUrl` (`RavelWebViewItem.cpp:2457`).
4. `aboutToNavigate` → `TabLifecycleManager::wakeBeforeNavigation`, which only thaws if the tab is
   frozen.
5. `load_from_browser_ui`, an asynchronous IPC.

There is no disk, DNS, D-Bus or blocking work on the path. The palette round trip (1.1 ms) does a
comparable amount of GUI work. No change is proposed.

### 11. Shell build options

- The shell builds `Release` (`-O3`) in the package, but **the dev tree at `build/shell` has an
  empty `CMAKE_BUILD_TYPE` (no optimization)**. Developer timings from that tree aren't
  representative, so measure only Nix builds.
- There is no LTO (`shell/CMakeLists.txt:758` only sets warnings). The shell's hot paths are inside
  Qt (QML engine, scene graph), so LTO on our own code is expected to give little. Try
  `CMAKE_INTERPROCEDURAL_OPTIMIZATION` only after the bigger items.
- `QApplication` (`main.cpp:1116`) pulls in QtWidgets, mainly for the import file picker
  (`BrowserImportService.cpp:438`, `QFileDialog`). A portal or QML `FileDialog` plus
  `QGuiApplication` would save a few ms of linking and a little memory. That's low priority.
- The Rust crates (`raveld`, `ravel-cli`, `ravel-ipc`) have no `[profile.release]` (no LTO,
  16 codegen units). They aren't on any user-visible hot path and the shell doesn't link them, so
  there's nothing worth changing.
- qmlcachegen AOT is on through `qt_add_qml_module` (finding 2 is about coverage, not the switch).
  `qmltc` isn't used and isn't recommended yet.

### 12. The NVIDIA GL driver is ~100 MB of the shell's memory

Under the Qt `offscreen` platform the shell is 135 MB PSS. On Wayland it is 247 MB, and the
difference is `/dev/nvidiactl` mappings, `libnvidia-gpucomp`, and two large anonymous driver
mappings. `QSG_RHI_BACKEND=vulkan` measured 255 MB (no win) and dropped the presentation path to
`wayland-dmabuf`. Nothing practical to do from Ravel's side. It's listed so nobody hunts for it.

## 4. Quick win landed on this branch

**Commit `RAV-55: type Theme and Motion helpers so qmlcachegen compiles their callers`.** It changes
six signatures in `shell/qml/Theme.qml` and `shell/qml/Motion.qml`. No logic changed.

| | before (`491c244`) | after |
| --- | --- | --- |
| AOT-compiled functions/bindings, whole module | 9332 / 13130 (71.1 %) | **9704 / 13130 (73.9 %)** |
| "call to untyped JavaScript function" blockers | 689 | **306** |
| Entries that compiled before and fail after | – | **0** |
| 200-tab Space switch, max GUI polish (ms), 3 rounds × 20 | 26 (round medians 26, 26, 25) | **25** (25, 25, 24.5) |
| 200-tab Space switch, request → first frame (ms) | 29.8 (30.5, 29.8, 29.2) | **29.0** (29.0, 29.0, 28.6) |
| Warm 50-tab start, first sidebar frame (ms), rounds 2–3 | 847, 837 | 838, 826 (within noise) |

Before and after were measured as Nix release builds (`3q5jxybz…` vs `rs3mfhzh…`, cloud-built),
alternating A B A B A B, while game mode was on (load 1.0–3.3, so *noisy*). The gain is small but
the same in every round: about 1 ms, or 3–4 % of the 200-tab rebuild. That matches the share of
interpreted JS this change removes. Delegate creation itself (finding 3) is the bigger lever.

The release build passes `--smoke-test`, `--verify-import`, `--verify-settings`,
`--verify-essentials`, `--verify-tile-folders`, `--verify-space-organizer`,
`--verify-ricing-onboarding` and `--verify-popouts`, with 0 QML warnings at startup.
`--verify-palette` and `--verify-lifecycle` fail *identically on the unchanged build* in this
sandbox. The first needs a cargo-built `target/debug/ravel`. The second needs the systemd user
bus, which the sandbox turns off on purpose. Those two still need running in a normal dev shell
before merge.

## 5. Upstream ideas

These would need Ladybird (or nixpkgs) changes. Ravel shouldn't carry them as patches.

1. **Make the compositor/GPU connection asynchronous in `launch_services()`**
   (`Libraries/LibWebView/Application.cpp:2304,2700`). Return at once and finish
   `try_create_presentation_connection` from the event loop, or give embedders a hook to start
   launching the compositor and join it later. This is the single largest startup cost (~300 ms on
   every warm launch) and would make finding 4 unnecessary.
2. **Let helpers inherit or receive the chosen Vulkan driver.** `ladybird-gpu` loads all 14 ICDs
   (lavapipe + LLVM included) because the helper environment drops `VK_LOADER_DRIVERS_SELECT`.
   Passing the presentation device's driver (the embedder already reports it through
   `platform_presentation_gpu_device()`) would cut GPU-process startup time and memory.
3. **nixpkgs `ladybird` package:** replace the stale `ENABLE_LTO_FOR_RELEASE` and
   `ENABLE_CI_BASELINE_CPU` with `LADYBIRD_ENABLE_LTO` and `LADYBIRD_BASELINE_CPU_TARGET`. Today the
   package silently builds for the build machine's CPU. This is a nixpkgs fix, not a Ladybird patch.
4. **Cache-hit startup ordering:** a cached `SystemFacts.json` makes upstream take the blocking path.
   The opposite would be a better default for embedders.

## 6. Proposed builder tasks (in order)

Each task is its own `rav-<id>-<slug>` branch with before/after numbers from
`scripts/bench/shell_audit.py`, taken on the Nix build, at least 7 runs, with load recorded.

1. **Fix the Ladybird build flags in `flake.nix`** (finding 5).
   - Done when:
     - `nix eval .#ladybird-engine.unwrapped.cmakeFlags` shows `LADYBIRD_BASELINE_CPU_TARGET=ON`
       and no stale names.
     - `objdump -d liblagom-web.so | grep -c zmm` is 0.
     - The engine runs on the cloud VM (the SIGILL is gone).
     - Speedometer before/after is recorded in the PR.
2. **Cache or thread the presentation GPU probe** (finding 1).
   - Done when:
     - On a warm start, `vkCreateInstance` doesn't run on the GUI thread (perf or strace shows no
       ICD dlopen before the first frame).
     - The warm first sidebar frame and first page are each ≥80 ms faster (median of 7).
     - Changing GPU or driver (simulated by touching an ICD manifest) re-probes.
     - `--verify-lifecycle` and `--smoke-test` pass.
3. **Sidebar delegate reuse and lazy row tooltips** (finding 3).
   - Done when:
     - The 200-tab Space switch has max GUI polish ≤13 ms (median of 20).
     - No row shows stale hover, rename, drag or animation state after a Space switch, folder
       toggle or scroll (`--verify-tile-folders`, `--verify-essentials`, a new reuse check in
       `--verify-space-organizer`).
     - The startup first frame is no slower.
4. **Type the remaining untyped QML helpers** (finding 2, continued).
   - Done when module AOT coverage is ≥85 %, with zero AOT regressions (compare `.aotstats`), and
     every `--verify-*` passes.
5. **Session save off the GUI thread** (finding 6).
   - Done when:
     - No `QSaveFile::commit`/fsync happens on the GUI thread during tab or Space switches.
     - Identical payloads aren't rewritten.
     - The session is compact JSON with favicons moved out.
     - `--verify-resume` passes, a kill -9 right after a switch still restores the session, and the
       shutdown save is still synchronous.
6. **Two-phase startup: show the sidebar before attaching the engine** (finding 4).
   - Done when:
     - The warm 50-tab start's first sidebar frame is ≤600 ms (≤450 ms with task 2).
     - The first page is no later than today's 898 ms median.
     - All `--verify-*` modes and the packaged `--smoke-test` pass.
     - The palette, automation and handoff servers handle "engine not ready yet".
7. **Split `RavelConfig::configChanged`** (finding 7).
   - Done when:
     - Toggling dark mode with 200 tabs triggers no `SidebarListModel` rebuild.
     - The GUI polish for the toggle is measured before and after.
     - `--verify-settings` and `--verify-ricing-onboarding` pass.
8. **Small resource fixes:** stop polling paused-media tabs (finding 8), and don't animate the inset
   before the first frame (finding 9).
   - Done when:
     - A paused background media tab gets 0 probes per minute after its last state change.
     - Startup shows ≤1 page viewport resize.
9. **Measurement gaps.** Add a self-driving `--verify-sidebar-perf` mode (scroll, folder toggle,
   drag of a 200-tab sidebar, frame times logged), and a tests-ON fixture for smart-resume timing.
   - Done when both report medians and p90 through `shell_audit.py`.
10. **(Optional, measured) LTO:** `LADYBIRD_ENABLE_LTO=ON` and shell IPO.
    - Keep only if Speedometer or startup improve outside the noise.

### Shared cloud builder changes (2026-12-15)

For the RAV-55 cloud test pass (`scripts/cloud-test.sh`), two approved changes on the shared
`runic-builder` VM (Debian 12, 32 GB RAM). Other projects use the same builder, so note them if
something there starts behaving differently. Nothing else on the VM was changed.

1. **`dbus-user-session`** (1.14.10-1~deb12u1), installed once with `apt-get`. It gives the `builder`
   user a D-Bus session bus, which `--verify-lifecycle` needs to reach the systemd user manager.
2. **8 GB of zram swap**: `systemd-zram-generator` (1.1.2-2+b2) with `/etc/systemd/zram-generator.conf`
   = `[zram0]` `zram-size = min(ram / 4, 8192)`, started once (`systemd-zram-setup@zram0`,
   `dev-zram0.swap`); `swap.target` brings it back on every boot. Before it the VM had no swap, so
   `--verify-lifecycle` check 4b (a frozen tab gives memory back) could not pass there: the kernel had
   nowhere to put the frozen tab's anonymous memory. zram uses no disk and also gives Nix builds some
   headroom.

## 7. Bugs found (NullBee `report_bug` wasn't available to this worker; please file)

- **Engine built for the build machine's CPU** (finding 5). The Ravel package isn't portable, and
  this is the likely cause of the cloud-VM SIGILL.
- **Paused media tabs are polled forever** (finding 8).
- **The dev build tree has no build type** (finding 11). Timings taken from it are misleading.
