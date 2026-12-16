# RAV-56: code health and edge-case audit

NullBee: RAV-56. Branch `rav-56-health-audit`, based on local `main` at `491c244` (RAV-48 step 3 merged).
Date: 2026-12-15. This is an audit: a report, an expected-fail test binary for the bugs found, and a
plan. No refactors were made.

**In one paragraph.** Ravel's core behaviour is in better shape than its file layout. Saving, config
reload, sleep and the automation kill switch are careful: atomic writes, rollback on bad files,
re-checks before every teardown. The weak spots are structural. One file, `main.cpp` (17.5k lines, 116
commits in 30 days), holds startup and twenty end-to-end test gates. Four C++ classes and six QML files
each do 5 to 15 jobs. The shell reads `config.toml` with a hand-written TOML subset, while the Home
Manager build check uses the Rust parser, so the two disagree on valid files. And there are two
user-visible gaps that matter more than any refactor: **launching Ravel a second time starts a second
browser on the same profile**, and **a crashed page shows no crash screen or reload button**.

---

## 1. Health scorecard

| Area | Grade | Why |
|---|---|---|
| File size and focus | **D** | `main.cpp` 17,489 lines (87% of it test gates inside `main()`); `TabManager.cpp` 9,558; `RavelWebViewItem.cpp` 6,154; `RavelConfig.cpp` 5,320. Six QML files over 1,400 lines. |
| Merge friction | **D** | `main.cpp` changed in 116 commits in 30 days, `TabManager.cpp` in 64, `SidebarList.qml` in 30. Every feature branch edits the same few files. |
| Unit tests: model and config | **B** | 18 C++ test binaries; `test_tab_model.cpp` alone is 6k lines. Session restore, config reload, sleep policy and credentials are well covered. |
| Unit tests: automation | **D** | `AgentBridgeService` (3,976 lines) and `AuthReadService` (1,810) have no unit tests; they are only covered by end-to-end `--verify-agent-bridge` / `--verify-auth-read`. |
| Unit tests: QML | **F** | No QML unit tests (`TestCase`/`qmltestrunner`) at all. Drag-and-drop hit testing and menu building live in untested JS. |
| End-to-end gates | **A-** | 20 `--verify-*` gates plus `--smoke-test`, all headless and sandboxed. Weakness: all of them live in `main.cpp`. |
| Persistence safety | **B+** | `QSaveFile` everywhere, 0600/0700 permissions, corrupt `session.json` is moved to `.bak` instead of deleted. Gap: no protection against a second instance overwriting the file (bug 1). |
| Config robustness | **B** | Reload keeps the previous settings on a bad file, size and FIFO guards, include-depth cap. Gap: the shell's TOML reader disagrees with raveld's on valid TOML (bugs 4-7). |
| Sleep and lifecycle | **B+** | Three review rounds in RAV-48. Discards are re-checked before teardown, thaw happens before close, crashed-shell scopes are cleaned. |
| Crash and hang handling | **D** | WebContent crash: Ravel only refreshes the PID; upstream's crash screen is never shown. No hang detection for pages. |
| Single instance | **D** | Handoff works for links and `--peek`, but not for a plain second launch (bug 1). |
| Dead code and flags | **B** | Few TODOs, no `#if 0`. 111 `*ForTesting` hooks in production headers; ~30 invokables unused by QML or C++; `chrome.mode = "compact" / "top-bar"` accepted but ignored. |
| Lint | **see §2.6** | |

---

## 2. Part A: code health

### 2.1 Largest files

| Lines | File | Jobs (count) |
|---:|---|---|
| 17,489 | `shell/src/main.cpp` | CLI, engine boot, QML boot, 3 servers, session wiring, shutdown, **20 verify gates (15.2k lines)** |
| 9,558 + 1,003 | `shell/src/model/TabManager.{cpp,h}` | 15 (see §2.2) — 203 invokables, 48 properties, 39 signals |
| 6,154 + 684 | `shell/src/engine/RavelWebViewItem.{cpp,h}` | 12 |
| 5,320 + 732 | `shell/src/config/RavelConfig.{cpp,h}` | 7 — 114 properties, 70 setters |
| 3,976 | `shell/src/automation/AgentBridgeService.cpp` | 20+ commands in one class |
| 3,972 | `crates/ravel-ipc/src/config.rs` | half of it is tests (from line 2049) |
| 3,475 | `crates/ravel-cli/src/lib.rs` | every CLI command |
| 2,364 | `crates/raveld/src/server.rs` | no unit tests (e2e only) |
| 2,242 | `shell/src/media/MediaController.cpp` | media probe, MPRIS, PiP, mini player |
| 2,070 | `shell/src/lifecycle/CgroupFreezer.cpp` | systemd D-Bus, cgroup fs, crashed-shell sweep |
| 2,021 | `shell/qml/components/SidebarList.qml` | 49 functions, ~1,250 lines of JS |
| 1,810 | `shell/src/automation/AuthReadService.cpp` | `startAuthRead` alone is 445 lines |
| 1,682 | `shell/qml/components/WebCanvasFrame.qml` | ~1,440 lines of JS |
| 1,608 | `shell/qml/components/PeekWindow.qml` | ~1,030 lines of JS |
| 1,551 | `shell/qml/components/ChromeHost.qml` | 52 functions |
| 1,494 | `shell/qml/components/Sidebar.qml` | the drag state machine |
| 1,477 | `shell/qml/Main.qml` | 69 functions |

### 2.2 Split plans for the top 8

Every step below is meant to be one behaviour-preserving commit: move code, keep the public QML/C++
API, run the listed guards, nothing else.

#### 1. `main.cpp` (17,489 lines) — do first, highest return

**Jobs today:** command-line parsing (~40 options); headless modes; XDG sandboxing for verify runs and
snapshots of live paths; single-instance handoff fast path; Ladybird engine boot; QML engine and root
wiring; three socket servers (handoff, palette, automation) plus AuthRead/AgentBridge; session and
update-watcher wiring; GlassBridge; **twenty `--verify-*` gates and `--smoke-test` inline in `main()`,
lines 2217–17440**; an 870-line loopback HTTP test server; the shutdown sequence.

**Precedent:** `--verify-resume` was already moved out to `lifecycle/SmartResumeVerify.cpp` and is
called as `runSmartResumeVerify(engine, …)`. Do the same for the rest.

**Proposed files:**
- `src/verify/VerifyContext.h`: one struct with what the gates capture today by reference (engine,
  root window, TabManager, config, QML-warning list, fixture servers, `reportStep`/`waitUntil`/`waitMs`).
- `src/verify/LoopbackHttpServer.{h,cpp}`: `LoopbackVerifyHttpServer` (pure move).
- `src/verify/Verify<Gate>.cpp`, one per gate: Peek, ThemeSync, Settings, Lifecycle, Icons, Palette,
  ContextActions, Autofill, Essentials, AuthRead, AgentBridge, Clipboard, RicingOnboarding, Popouts,
  TileFolders, Import, Reader, SpaceOrganizer, RenderCheck, Smoke. Each exports `void runVerifyX(VerifyContext&)`.
- `src/app/CommandLine.{h,cpp}`: `ShellOptions` struct and its parser (unit-testable).
- `src/app/ShellServices.{h,cpp}`: owns and wires the socket servers, AuthRead, AgentBridge; one `stopAll()`.
- `src/app/Shutdown.cpp`: the post-`exec()` teardown in one function with the order documented.

**Order:** (1) move the HTTP server; (2) add `VerifyContext` and turn the shared lambdas into methods;
(3) move one gate per commit, smallest first (theme-sync, icons, palette, …, agent-bridge last);
(4) `CommandLine` with a small parse test; (5) `ShellServices` + `Shutdown`.
Later, optional: a `ravel-shell-core` static library so the gates can live in a separate
`ravel-shell-verify` binary and the shipped browser drops 15k lines of test code.

**Guards:** each moved gate must still pass on its own (`--verify-<gate>`), plus `--smoke-test` and the
full AGENTS.md list. **Risk:** low per step (pure moves); the trap is lambdas capturing locals by
reference whose lifetime changes. Do it right after RAV-48 steps 4/5 merge, because they edit `main.cpp`.

#### 2. `TabManager` (10,561 lines with header)

**Jobs today (method clusters):** list model and roles; ~40 `active*` proxy getters; tab create/close/
activate; Essentials slots; stacks; split view (ratios, swap, focus); folders; Spaces (create, delete,
switch, attention, sandbox jars, Automation Space); **cross-Space moves and undo** (`applyWorkspaceMove`
500 lines, `undoLastWorkspaceMove` 336, `collectMoveUnit` 131, `validateMoveToWorkspace` 110); Today
(clear, sort, tidy, undo, auto-archive, archive store); closed-tab history; navigation/zoom/find
pass-through; reader-mode state machine; Settings pages and per-tab Settings history; agent tab
flags; sleep-level storage; **session encode/decode** (`restoreSessionFromJson` 477 lines,
`serializeSessionToJson` 157); browser-import apply/undo (`applyImportPlan` 218); web-view attach and
sync (`attachWebView` 267).

**Proposed split** (TabManager stays the QML-facing façade and list model; the pieces work on one shared
store):
- `model/TabStore.h`: the plain data (`tabs, groups, stacks, splitGroups, essentialSlots, workspaces`)
  plus a small mutator that emits the model signals. No behaviour.
- `model/SessionCodec.{h,cpp}`: `encode(TabStore const&)` and `decode(QJsonObject) -> std::optional<DecodedSession>`.
  Pure; today's 477-line restore parse becomes testable without a model.
- `model/WorkspaceMoves.{h,cpp}`: collect/validate/apply/undo (~1,200 lines).
- `model/SplitViews.{h,cpp}` (~700), `model/Stacks.{h,cpp}` with Essentials slots (~600).
- `model/TodaySection.{h,cpp}`: clear/sort/tidy/archive (~600).
- `model/SettingsTabs.{h,cpp}` (~400) and `model/ReaderModeState.{h,cpp}` (~400).
- `model/ImportApplier.{h,cpp}`, `model/WebViewBinding.{h,cpp}`.

**Order:** SessionCodec first (pure, guarded by the session tests and the new round-trip fuzzer) →
TabStore (mechanical) → ReaderModeState and SettingsTabs (least coupled) → TodaySection →
WorkspaceMoves → SplitViews/Stacks → WebViewBinding. Leave the `active*` properties on TabManager.

**Guards:** `ravel-tabmodel-tests`, `ravel-essentials-tests`, `--verify-space-organizer`,
`--verify-tile-folders`, `--verify-resume`, and `ravel-known-bugs-tests --fuzz 400`.
**Risk:** medium-high. QML depends on the *order* of `structureChanged`/`workspacesChanged`/
`activeTabChanged`; keep emissions in the façade.

#### 3. `RavelWebViewItem` (6,838 lines with header)

**Jobs today:** scene-graph paint node and frame presentation (`updatePaintNode` 255, `presentCurrentFrame`
254); DMA-BUF import and cross-thread release (`postQtDmaBufReleasesToGui` 446); Wayland subsurface;
input, IME and wheel; engine view boot with ~60 callbacks (`ensurePageView` 566); clipboard and paste
confirmation; find and zoom; console capture for agents; autofill probe and fill-script builder (~420);
reader extraction (~200); favicon decoding (~160); discard snapshot and resume; PiP hosting; process-set
tracking; context menu, file picker, download context.

**Proposed split:** `engine/AutofillScripts.{h,cpp}`, `engine/ReaderExtraction.{h,cpp}`,
`engine/FaviconDecode.{h,cpp}` (all pure, all unit-testable); `engine/PageViewCallbacks.cpp` (the
`ensurePageView` wiring as one function); `engine/FramePresenter.{h,cpp}` (paint node, present, DMA-BUF
release, kept together because of thread affinity); `engine/WebInputRouter.{h,cpp}`.

**Order:** the three pure pieces first, each with new unit tests → PageViewCallbacks → FramePresenter →
input. **Guards:** `ravel-presentation-tests`, `--smoke-test`, `--render-check`, `--verify-autofill`,
`--verify-reader`, `--verify-clipboard`. **Risk:** high for FramePresenter (render thread vs GUI thread);
low for the pure pieces.

#### 4. `RavelConfig` (6,052 lines with header)

**Jobs today:** a hand-written TOML subset (`parse_simple_toml`, quoted strings, arrays); validation of
~100 keys in one 1,150-line visitor (`applyConfigToml`); theme files and includes; file watching and
reload with rollback; edits overlay, debounce and save states; 114 properties and 70 setters;
automation policy queries.

**Proposed split:** `config/ConfigSchema.{h,cpp}`: one table of (section, key, type, range, field) used
by the validator and by a generated key list for Rust (or a shared `config/schema.json` read by both
at build time); `config/TomlReader`: replace the subset with a real TOML parser (toml++ is header-only)
so it matches raveld; `config/ThemeLoader`; `config/ConfigReloader`; `config/ConfigPersistence`.

**Order:** (1) a shared config corpus `tests/fixtures/config-corpus/*.toml` with expected results,
checked by both `cargo test` and a C++ test (stops drift now); (2) table-driven schema, no behaviour
change; (3) swap the parser (fixes bugs 4-7); (4) split reload and persistence.
**Guards:** `ravel-config-writer-tests`, the RavelConfig part of `ravel-tabmodel-tests`,
`--verify-settings`, `cargo test -p ravel-ipc`. **Risk:** medium; it is the user's own file, which
is exactly why the corpus comes first.

#### 5. `AgentBridgeService.cpp` (3,976 lines)

**Jobs today:** command routing; target resolution (`resolveTargetTab` 244 lines: Space, trust,
domain); op queue, deadlines and cancellation; wake-before-op (`ensureTabReadyForOp` 194); and the
handlers: read 260, wait 239, screenshot 200, close-tab 164, split 153, click 132, fill/type/key,
console, switch-space, sleep-tab.

**Proposed split:** `automation/agent/TargetResolver`, `automation/agent/OpQueue`, and one file per
handler group (`ReadCommands`, `InputCommands`, `TabCommands`, `SpaceCommands`).
**Order:** add unit tests first. `TargetResolver` can be tested with a plain TabManager and RavelConfig
(no engine); do that before moving anything. **Guards:** `--verify-agent-bridge`, `--verify-auth-read`,
the new TargetResolver tests. **Risk:** high (security decisions); do not split before the tests exist.

#### 6. Sidebar QML: `SidebarList.qml` (2,021) + `Sidebar.qml` (1,494)

**Jobs today:** row delegates; drag hit testing (`hitTestLocal` 123 lines, `hitTestExpandedFolderAt`
135); folder-span geometry and caches; hover state; four context menus (tab, split, folder, Today,
~350 lines); auto-scroll; rename; and in `Sidebar.qml` the drag state machine (`beginDrag*`,
`_evaluateListHit`, `_buildCrossSpacePlacement`, `finishDrag`).

**Proposed split:** C++ `SidebarDropResolver` (pure: row geometry + pointer → `{kind, id, insertAfter,
crossSpace}`), unit-tested with the odd cases in §3.3; `SidebarContextMenus.qml`; `SidebarDragController.qml`.
**Order:** menus first (pure move), then the drop resolver behind the same JS function names.
**Guards:** `--verify-tile-folders`, `--verify-space-organizer`, `--verify-popouts`, SidebarListModel tests.
**Risk:** medium. RAV-48 steps 4/5 are editing these menus now, so wait for their merge.

#### 7. Window QML: `WebCanvasFrame` (1,682), `PeekWindow` (1,608), `ChromeHost` (1,551), `Main` (1,477)

**Findings:** `Main.qml` keeps thin wrappers that only forward to `ChromeHost` (`setSidebarCollapsedAnimated`,
`openSidebarPeek`, `dismissSidebarPeek`, `openNewTabAndFocusUrl`, `focusUrlBarAndReveal`). The web
context menu is built twice (`WebCanvasFrame.buildWebContextMenuItems`, `PeekWindow.openPeekContextMenu`).
URL helpers call TabManager when it exists and otherwise fall back to a JS copy (`PeekWindow.isInternalSettingsUrl`,
`sectionForSettingsUrl`, `_isHttpUrl`, `WebCanvasFrame.isHttpUrl`); the fallbacks never run in the app
and will drift.

**Proposed split:** one `WebContextMenu.js` (or a C++ model) used by both windows; `FindBarController`;
split-pane layout math (`paneLayoutForIndex`, `activePaneX`, …) into C++ next to the split model;
delete the JS URL fallbacks. **Guards:** `--verify-popouts`, `--verify-peek`, `--verify-context-actions`,
`--verify-clipboard`. **Risk:** low-medium.

#### 8. `MediaController` (2,242), `CgroupFreezer` (2,070), `AuthReadService` (1,810)

- `MediaController`: split `MediaProbe` (probe scripts and result parsing, `applyProbeResult` 178),
  `PipCoordinator`, and keep MPRIS in `MprisService`. Guards: media tests in `ravel-tabmodel-tests`,
  `--smoke-test` media exercise.
- `CgroupFreezer` (84 methods): `SystemdScopeClient` (D-Bus), `CgroupFs` (file operations; testable
  against a temp dir), `CrashedShellSweeper`. Guards: `ravel-lifecycle-tests`, `--verify-lifecycle`
  on the builder. Risk: high (it can stop another running browser's scopes, see RAV-48 rereview), so move code
  only, and keep the PID-namespace checks together.
- `AuthReadService`: break `startAuthRead` (445 lines) into a job state machine
  (navigate → readiness probe → extract → captions → finish). Add unit tests for the state
  transitions with a fake view first.

### 2.3 Duplicated logic

| What | Where | Risk |
|---|---|---|
| **Config parsing** | C++ `RavelConfig.cpp` (hand-written TOML subset + validator) vs Rust `crates/ravel-ipc/src/config.rs` (`toml` crate + serde). Key names and numeric ranges match today (checked: width 220–420, inset/radius ≤ 32, psi_stall_ms 20–500, reader ranges). They differ on TOML syntax: quoted keys, inline tables, dotted keys, `\u` escapes (bugs 4-7). | High: the Home Manager module validates with raveld but the shell is what reads the file. |
| Known-key lists | `KNOWN_SECTION_FIELDS` in Rust vs the `if (section == …)` chain in C++. Same today; nothing checks that they stay the same. | Medium |
| Public-web / IP guards | `crates/ravel-ipc/src/public_web.rs` and its C++ mirror (RAV-49 review already noted Teredo drift). | Medium |
| Automation-domain normalisation | `normalize_automation_domain` (Rust) vs `RavelConfig::normalizeAutomationDomain` (C++). | Medium |
| URL helpers | `TabManager::internalPageForUrl/isWebNavigableUrl` vs JS fallbacks in `PeekWindow.qml`, `WebCanvasFrame.qml`. | Low |
| Web context menu | `WebCanvasFrame.qml` vs `PeekWindow.qml`. | Low |
| Main → ChromeHost forwards | five forwarding functions in `Main.qml`. | Low |

### 2.4 Dead code and stale flags

- `chrome.mode = "compact"` and `"top-bar"` are accepted by both parsers and silently mapped to
  `"sidebar"` (`RavelConfig.cpp:4209`). Either drop them with a warning or document them as aliases.
- Invokables with no caller in QML or production C++ (only tests or nothing): in `TabManager`:
  `activateTabAt`, `archiveThresholdMsForSetting`, `clearAllAgentStates`, `isTabAgentBusy/Opened/TakenOver`,
  `isTabInSandboxedSpace`, `isUrlInsecure`, `loadStartPageActive`, `normalizeInternalUrl`,
  `setInternalPageSection`, `setSplitPaneRatios`, `setZoomActive`, `spaceAttentionReason`,
  `visibleWorkspaceCount`; in `RavelConfig`: `setAutomationDefaultTrust`, `setLifecyclePsiLevel`,
  `setLifecyclePsiStallMs`, `setPaletteShortcut`, `setSpaceAutomationAllowedDomains`,
  `spaceAutomationEffectiveAuthAllowed`; in `RavelWebViewItem`: `loadHtml`; in `MediaController`:
  `normalizeArtworkUrl`, `youtubeThumbnailUrlForUrl`, `youtubeVideoIdForUrl`. (The sleep-level ones
  — `setGroupSleepLevel`, `groupSleepLevel`, `tabSleepUnloadAfter`, `tabSleepSource`,
  `tabUnloadAfterMs`, `wakeTabNow` — are about to be wired by RAV-48 step 4; leave them.)
- 111 distinct `*ForTesting` methods live in production headers. Fine as a pattern, but they are
  `Q_INVOKABLE`, so any QML (and, through `--verify-*` builds, the shipped binary) can call them.
  Move them behind a `RAVEL_TEST_HOOKS` define or a friend test class over time.
- 15 environment flags, all test or debug: `RAVEL_TEST_SANDBOX`, `RAVEL_SETTINGS_SHOT_DIR`,
  `RAVEL_ICON_SHEET_DIR`, `RAVEL_FORCE_WAYLAND_SUBSURFACE`, `RAVEL_DISABLE_HYPRLAND_PIP_IPC`,
  `RAVEL_DISABLE_MPRIS`, `RAVEL_DEBUG_GRAPHICS`, … None is stale, but there is no list of them; add one
  to `docs/`.
- Only 6 TODO/FIXME-style matches in the tree, and all of them are `XXXXXX` temp-file templates.

### 2.5 QML with business logic that belongs in C++

1. Drop-target resolution and folder-span geometry (`SidebarList.qml` `hitTestLocal`,
   `hitTestExpandedFolderAt`, `expandedFolderSpan`, `dropGapY`; `Sidebar.qml` `_evaluateListHit`,
   `_buildCrossSpacePlacement`). It decides where a drop lands, which is model logic, and it is untested.
2. Context-menu contents (`SidebarList.qml` `openTabContextMenuFor`, `openGroupContextMenu`,
   `openSplitContextMenu`, `buildTodayMenuItems`; `WebCanvasFrame.buildWebContextMenuItems`). Which
   actions apply to which tab is policy.
3. Split-pane layout maths in `WebCanvasFrame.qml` (`paneLayoutForIndex`, `activePaneX/Width`, …),
   while the ratios themselves live in TabManager.
4. `ChromeHost.qml` sidebar peek/slam-exit timing (`isOuterEdgeSlamExit`, `scheduleSidebarPeekDismiss`)
   — fine in QML, but it is 52 functions in one file.
5. Organizer default-space choice (`ChromeHost.pickDefaultOrganizerWorkspace`).

### 2.6 Lint and static analysis (summary, not a dump)

Numbers are for `main` at `491c244`. Full outputs were not committed; rerun the commands to get them.

**qmllint** (`all_qmllint`): 1,066 warnings in 60 files.
- 824 `unqualified` (reading parent ids/properties without `parent.` or a required property). Noise
  for now; worth fixing only in files being split.
- 120 `missing-property`, the useful ones: `popoverBackdropSource` read on a plain `QQuickWindow`
  (14, works at runtime because the window is a `Main.qml` instance, but untyped), and
  `Theme.darkMode` (7, **bug 8**, real).
- 85 `block-scope-var-declaration`, 22 `id-shadows-member`, 8 `unused-imports`, 1 `incompatible-type`
  (`FrostedBackdrop.qml:86`).
- Hot files: `SidebarList.qml` 156, `ReaderOverlay.qml` 128, `Main.qml` 98, `SplitTabRow.qml` 60,
  `Sidebar.qml` 55, `FolderTileGrid.qml` 55, `PeekWindow.qml` 39.
- Module registration: every QML file under `shell/qml` is listed in `qt_add_qml_module`; the
  singletons `Theme`, `Motion` and `RavelToolTipStyle` are declared. Nothing missing.

**clang-tidy** (`main.cpp` fully; `TabManager.cpp` not finished, the analyzer pass took over 8 minutes
and was stopped; other files not run in this pass):
- `readability-function-cognitive-complexity`: `main()` scores **7,885** (threshold 60). The 20 gate
  lambdas inside it score 73 to 1,039 each; `runLoop` 124. This is the split plan in §2.2, not a
  separate task.
- 7 `performance-implicit-conversion-in-loop`, 4 `performance-unnecessary-copy-initialization`, 4
  `bugprone-implicit-widening-of-multiplication-result`. All in test gates; none are bugs.
- 0 `clang-analyzer-*` findings in `main.cpp`.

**clippy pedantic** (`cargo clippy --workspace -- -W clippy::pedantic`; normal clippy is clean):
136 warnings: `ravel-ipc` 47, `raveld` 47, `ravel-cli` 42.
- Mostly docs and style: missing `# Errors` sections (56), `len_zero`/`is_empty` (10), backticks in
  docs (10), needless raw-string hashes (9), needless pass-by-value (9), `too_many_lines` (6).
- 5 `cast_possible_truncation`; each was checked, all are guarded by range checks (e.g.
  `public_web.rs:145` `port as u16` after a 1–65535 check). No bugs.
- Hot files: `ravel-ipc/src/config.rs` 36, `ravel-cli/src/lib.rs` 30, `raveld/src/server.rs` 21,
  `raveld/src/engine.rs` 18.
- Suggestion: don't turn pedantic on wholesale; allow-list `missing_errors_doc` and fix the rest when
  touching the file.

### 2.7 Test layout: what has no tests

| Area | Unit tests | End-to-end |
|---|---|---|
| `automation/AgentBridgeService` (3,976) | **none** | `--verify-agent-bridge` |
| `automation/AuthReadService` (1,810) | **none** (only `AuthReadPolicy` is unit-tested) | `--verify-auth-read` |
| `engine/HeadlessRunner` (663) | **none** | headless CLI modes |
| `main.cpp` startup and shutdown | **none** | `--smoke-test` |
| All QML (45k lines) | **none** | the 20 gates |
| `raveld/src/server.rs` (2,364) | **none** | `raveld/tests/e2e_daemon_cli.rs` |
| Single-instance launch | **none** | none (bug 1) |
| WebContent crash/hang | **none** | none (bug 2) |
| Model invariants across random operations | **none before this audit** | `ravel-known-bugs-tests --fuzz` (new) |

---

## 3. Part B: edge cases per flow

Legend: ✅ handled, ⚠️ partly, ❌ not handled (bug), ❓ not verified in this pass.

### 3.1 Session save and restore

| Edge case | Status | Where / note |
|---|---|---|
| Crash or power loss mid-write | ✅ | `SessionStore::saveJsonToFile` uses `QSaveFile` (temp file, fsync, rename); 0600 file, 0700 dir. |
| Corrupt or truncated `session.json` | ✅ | `TabManager::loadSession` moves it to `session.json.bak` and starts fresh, with a stderr line. |
| Empty file | ✅ | Same path ("session file is empty"). |
| Session from a newer Ravel (schema version ≠ 1) | ⚠️ | Treated like a corrupt file: moved to `.bak`, fresh start. No message in the UI, and a second bad start overwrites the earlier `.bak`. |
| Session with only agent-opened tabs | ❌ | **Bug 3.** Agent tabs are left out on purpose; an empty `tabs` array then fails restore, so all Spaces, folders and the archive are dropped. `RAV56-SES-1`. |
| Two Ravel processes writing the same file | ❌ | **Bug 1.** A plain second launch is a second browser; whichever saves last wins. `RAV56-INST-1`. |
| Killed (SIGKILL) between a change and the save | ⚠️ | Up to 300 ms of changes lost (`kSessionAutoSaveDebounceMs`). Acceptable. |
| SIGTERM / logout | ✅ | SIGTERM → `QCoreApplication::exit` → `aboutToQuit` saves session, history, config edits, PiP and Peek geometry. |
| Disk full / read-only state dir | ⚠️ | Save fails with a stderr line only; retried on the next change; nothing in the UI. |
| Huge session (thousands of tabs) | ⚠️ | Save is synchronous on the GUI thread (indented JSON) every 300 ms of activity; restore does linear `findIndexById` lookups per stack/split member (O(n²) worst case). Fine at hundreds of tabs; not measured at 5k. No size cap on read. |
| Unknown fields from a newer version | ✅ | Ignored per field; ids, folders and stacks with missing references are dropped. |
| Round trip keeps structure (folders, stacks, splits, Essentials, Spaces) | ✅ | The new fuzzer saves and restores every 10 random steps; 3,000 sessions × 200 steps found no case where a restored session differs from the saved one. |

### 3.2 Sleep levels, smart resume, and tabs moved/closed/reopened while asleep

| Edge case | Status | Where / note |
|---|---|---|
| Close a frozen tab | ✅ | `closeTab` calls `notifyBeforeTabWake` (synchronous thaw) before `webView->shutdown()`. |
| Close a tab while its discard is being prepared | ✅ | The discard callback sees the tab gone (`m_discardInFlightTabs`) and declines. |
| Wake/show a tab while its discard is in flight | ✅ | `finishDiscard` re-checks exemptions (visible, audio, PiP, agent) and declines. |
| Discard request that never calls back | ✅ | `kDiscardInFlightStaleMs` lets a later request replace it. |
| Move a frozen tab to another Space (same session jar) | ✅ | Stays frozen; the Space only changes the row. |
| Move a tab across a session-jar boundary (sandboxed Space) | ✅ | `unloadForSessionBoundary` unloads it first; a pending discard then declines (`!isLoaded`). |
| Reopen a closed tab (Ctrl+Shift+T) whose old tab was asleep | ✅ | Reopen creates a fresh tab from the URL; no stale snapshot. |
| Shell crashes with tabs frozen | ✅ | `cleanUpCrashedShellScopesOnce` thaws and stops scopes of dead shells only (RAV-48 rereview). |
| Typed text / file inputs / POST results | ✅ | Blockers `UserEdits`, `FileSelected`, `PostResult` keep the tab loaded for automatic unloads. |
| Agent op on a frozen tab | ✅ | `AgentBridgeService` thaws (`thawTabNow`) before the op; discarded agent tabs are woken in the background. |
| Tab drag-reordered while thawing | ❓ | Not tested; thaw is synchronous, so likely fine. |

### 3.3 Spaces, folders, stacks and Essentials (drag and drop at model level)

| Edge case | Status | Where / note |
|---|---|---|
| Folder dropped into its own child | ✅ | `createGroup` with a parent; cycle check in the fuzzer; no cycle in 3,000 × 200 steps. |
| Essential dragged into a folder | ✅ | `setTabGroup` clears `isEssential`, removes the slot or stack membership, unloads across jars. |
| Stack member dragged to Today | ✅ | Leaves the stack (`removeTabFromStackInternal`); stacks are Pinned-only. |
| Silent cross-Space moves | ✅ | "One-door rule": `sameSpaceOrEssentialSource` refuses; moves go through `moveTabToWorkspace` with undo. |
| Delete the last user Space | ✅ | Refused (`deleteWorkspace`). |
| Close the last tab | ✅ | A fresh tab is created. |
| Close the active tab when the Space has no other tab | ✅ | Falls back to Essentials, else creates a tab; never jumps to another Space. |
| Ctrl+Shift+T into a folder that has since moved between Pinned and Today | ❌ | **Bug 9.** The tab comes back with its old Pinned flag inside a folder of the other kind. `RAV56-DND-1`. |
| Undo a Space move after the tab's old folder changed between Pinned and Today | ❌ | **Bug 9** (second path). Undo checks the folder still exists, not its kind. Fuzz seed 1161. |
| Undo a move into the Space on screen while that tab is active | ❌ | **Bug 10.** The active tab is moved off screen and nothing picks a new one; deleting that Space afterwards leaves no valid active tab. API-only today. `RAV56-DND-2`. |
| Re-folder one member of a stack (`setTabGroup` on a stacked tab) | ⚠️ | **Note 11.** The stack ends up across two folders; Essential stack members can lose their slot. The sidebar has no folder menu on stack rows, so this is API-only. Fuzz seeds 1281, 3652. |
| Duplicate a tab from a Space that is not on screen | ⚠️ | **Note 11.** The copy becomes active in its own Space without a Space switch. API-only (the UI duplicates visible tabs). Fuzz seeds 1000, 1007. |
| Random mixes of all of the above | ⚠️ | `ravel-known-bugs-tests --fuzz N --steps S [--seed K] [--trace]` runs about 35 invariant checks after every step and a session round trip every 10 steps. 3,000 × 200 steps (3 s): 3 kinds of break, all listed above. |
| Drop-target hit testing (pixel → target) | ❓ | Lives in QML JS (`SidebarList.hitTestLocal`), no unit tests; covered only by `--verify-tile-folders` / `--verify-space-organizer`. |

### 3.4 Multiple windows, Peek and Mini Ravel

| Edge case | Status | Where / note |
|---|---|---|
| Second launch with a URL (xdg-open) | ✅ | Handoff socket delivers the URL to the running shell. |
| Second launch with `--peek` | ✅ | Same. |
| Second launch with no URL (dock icon, `Exec=ravel-shell %u`) | ❌ | **Bug 1.** Starts a second browser on the same profile. Engine coordination is `Isolated` and the handoff is only tried when there is a URL. |
| Stale handoff socket after a crash | ✅ | Connect-test, then unlink and re-bind (`ShellHandoff::startListening`). |
| Socket owned by another user / not a socket | ✅ | Refused. |
| Standalone Peek (`--peek` with no main window) closes | ✅ | `Qt.quit()` from `PeekWindow`. |
| Close the main window while Peek/PiP is open | ✅ | `onClosing` tears down Peek's view, exits PiP, saves geometry. |
| Promote Peek to a Space tab | ✅ | Covered by `--verify-peek` and `test_peek_promote_to_workspace_and_signal`. |

### 3.5 Downloads during sleep or close

| Edge case | Status | Where / note |
|---|---|---|
| Download while its tab freezes or unloads | ✅ | Downloads run in upstream `FileDownloader` (browser process + RequestServer), not in the tab's WebContent, so freezing or discarding the tab does not stop them. |
| Download in flight when the window closes | ⚠️ | No "downloads in progress" prompt. Upstream keeps the `.part`-style temp file and a `DownloadStore` record; whether Ravel shows it again after restart was not verified. |
| Same file name twice at once | ✅ | `resolveDestinationForFilename` reserves paths until the download settles. |
| Hostile file names (`../`, NUL, very long) | ✅ | `sanitizeFilename`, `isPathInsideDirectory`, 235-byte cap; unit-tested. |
| Downloads folder missing or read-only | ❓ | Not verified. |

### 3.6 Automation socket and reads during sleep, Space switch and shutdown

| Edge case | Status | Where / note |
|---|---|---|
| `automation.enabled = false` | ✅ | Socket never bound; turning it off live cancels all ops (`AgentBridgeService::setConfig`). |
| Automation Space turned off mid-op | ✅ | Ops in that Space are cancelled with `automation_space_disabled`. |
| Tab closed or unloaded mid-op | ✅ | `tab_not_found` / `tab_not_loaded`. |
| Read on a frozen or discarded tab | ✅ | Thawed first; discarded agent tabs woken without activation; deadline kept. |
| Tab moved to another Space mid-op | ⚠️ | The op keeps the Space and trust it was started with; there is no re-check when `tabsMovedToWorkspace` fires. Worth a test before calling it a bug. |
| Space switch by the user mid-op | ✅ | Ops target tab ids, not the visible Space; agent tabs never steal focus. |
| Shutdown with ops in flight | ✅ | After `exec()`: `automationServer.stop()`, `agentBridgeService.cancelAll()`, `authReadService.cancelAll()` before views shut down. |
| Two shells, one socket | ❌ | Bug 1: the second shell finds the socket taken and runs without it. |

### 3.7 Config and rules hot-reload with bad files

| Edge case | Status | Where / note |
|---|---|---|
| Syntax error after a good load | ✅ | "keeping previous settings", warning toast (`configReloadWarning`). |
| Bad file at first start | ✅ | Safe defaults; automation stays off. |
| FIFO, device, huge file | ✅ | `readRegularFileUtf8` with 1 MB / 256 KB caps. |
| Theme include loops / depth | ✅ | Visited set + depth 4. |
| Editor writes by rename (vim, sed -i) | ✅ | Watchers re-armed after each reload (config, chrome, actions, boosts). |
| Settings edits pending at quit | ✅ | `aboutToQuit` → `flushPendingWrites`. |
| **Valid TOML that raveld accepts** | ❌ | **Bugs 3-6.** Quoted keys fail the whole file; inline tables and dotted keys are ignored; `\uXXXX` is mangled. The Home Manager module checks with raveld, so the check passes and the shell still drops the settings. |
| Sleep rules file | — | Not on `main` yet (branch `rav-48-rules-file`); out of scope for this pass. |

### 3.8 Fullscreen, PiP and media

| Edge case | Status | Where / note |
|---|---|---|
| Switch tab or Space while a page is fullscreen | ✅ | `exitTabHtmlFullscreen` on activate, switch, move and close. |
| Close the tab that is in PiP | ✅ | `MediaController::handleTabClosed` → `exitPip`. |
| Unload/sleep the PiP tab | ✅ | PiP and audio are exemptions; an explicit unload exits PiP. |
| PiP tab's renderer crashes | ⚠️ | PiP keeps the last frame; media state is cleared upstream, but Ravel only refreshes the PID (see bug 2). |
| Dark-mode popovers over video | ❌ | **Bug 8** (cosmetic): `Theme.darkMode` is undefined, so dark mode uses the light opacity. |

### 3.9 WebContent crash or hang

| Edge case | Status | Where / note |
|---|---|---|
| Renderer crashes | ❌ | **Bug 2.** Upstream respawns the process and sets a crash state, but Ravel never connects `on_crash_overlay_state_change`, so there is no crash screen, no reload button, and the last frame stays on screen. The only reaction is `updateWebContentPid()`. |
| Renderer killed for memory | ❌ | Same; upstream's "ended for its memory use" state is never shown. |
| Renderer hangs (infinite loop) | ❌ | No hang detection or "page not responding" UI in Ravel. Tab switches still work (the shell does not block on WebContent), but the page is dead with no explanation. |
| Crash while an agent op runs | ✅ | `AuthReadService` hooks `on_web_content_crashed` and fails the job. |
| Crash while asleep | ✅ | `Crashed` is a discard blocker; the tab is not unloaded under a crash. |

### 3.10 Shutdown with things in flight

| Edge case | Status | Where / note |
|---|---|---|
| Frozen tabs at quit | ✅ | `thawAllAndShutdown` in `onClosing`, `aboutToQuit` and after `exec()`. |
| Pending session / config / history saves | ✅ | All flushed on `aboutToQuit`. |
| Automation, palette and handoff sockets | ✅ | Stopped on `aboutToQuit` and again after `exec()`; socket files unlinked. |
| Downloads in flight | ⚠️ | Detached without asking (see 3.5). |
| SIGTERM during startup (before QML loads) | ❓ | Not verified. |
| Update restart (`UpdateWatcher`) | ✅ | Saves the session and stops sockets before re-exec. |

---

## 4. Bug list

NullBee filing: the NullBee MCP tool was not connected in this worker's session, so these are **not
filed yet**. Each entry below is written so it can be pasted into `report_bug` as is (filed under RAV-56;
the Area column names the feature that added the code). Test ids are the checks in `shell/tests/test_known_bugs.cpp` and
`shell/tests/known-bugs/`.

| # | Severity | Area (feature that added it) | Title | Test |
|---|---|---|---|---|
| 1 | **High** | Launch handoff (RAV-31) | Opening Ravel again from the dock starts a second browser on the same profile | `RAV56-INST-1` (script) |
| 2 | **High** | Engine glue (`RavelWebViewItem`) | A crashed or hung page shows no crash screen and no reload button | none yet (needs a gate) |
| 3 | Medium | Agent tabs (RAV-42) / session | Closing your last tab while looking at an agent tab loses every Space on restart | `RAV56-SES-1` |
| 4 | Medium | Config reader (RAV-25) | A config file with a quoted table name is rejected by the browser but accepted by raveld | `RAV56-CFG-1` |
| 5 | Low | Config reader (RAV-25) | Inline tables in config.toml are ignored by the browser | `RAV56-CFG-2` |
| 6 | Low | Config reader (RAV-25) | Dotted keys in config.toml are ignored by the browser | `RAV56-CFG-4` |
| 7 | Low | Config reader (RAV-25) | `\u` escapes in config.toml strings are read as plain letters | `RAV56-CFG-3` |
| 8 | Low | Theme tokens (RAV-25) | Dark mode uses light-mode opacity for the command palette, find bar, history and onboarding | `RAV56-QML-1` |
| 9 | Medium | Reopen (RAV-35) / Space-move undo (RAV-47) | Ctrl+Shift+T or Undo puts a Pinned tab into a Today folder (or the reverse) | `RAV56-DND-1`, fuzz seed 1161 |
| 10 | Low | Space-move undo (RAV-47) | Undoing a move into the Space on screen leaves the active tab in another Space | `RAV56-DND-2`, fuzz seed 2569 |
| 11 | Low (hardening) | Stacks / tab model | TabManager API lets a stack span two folders and duplicates off-screen tabs into the active slot | fuzz seeds 1281, 3652, 1000 |

**1. Opening Ravel again from the dock starts a second browser on the same profile.**
Repro: start Ravel; then run `ravel-shell` with no URL (what the dock icon and `Exec=ravel-shell %u`
do when no link is passed). Expected: the running window comes forward (or opens a new tab).
Actual: a second full browser starts with the same Ladybird profile, cookies, `session.json` and
history file. Both write `session.json`; whichever quits last overwrites the other's tabs. The second
one also runs without the automation, palette and handoff sockets.
Why: `main.cpp:1687` only tries the handoff socket when there is a URL or `--peek`; the engine is
created with `ProcessCoordination::Isolated` (`main.cpp:1787`), which turns off upstream's own
one-browser-per-profile check; and when `ShellHandoff::startListening` reports `alreadyRunning`,
`main.cpp:2059` just carries on.
Fix direction: if the handoff socket has a live peer, send a new `raise` (or `new-tab`) action with an
empty URL and exit 0. Reproduced in the sandbox: the second process was still running after 25 s.

**2. A crashed or hung page shows no crash screen and no reload button.**
Repro: kill a tab's WebContent process (or open a page that crashes it). Expected: a "This page
crashed" screen with Reload, like upstream Ladybird. Actual: the last frame stays on screen and input
does nothing until the user reloads by hand. The memory-limit case ("ended for its memory use") is
the same. A page stuck in an infinite loop gets no "not responding" notice either.
Why: upstream sets a crash state and calls `on_crash_overlay_state_change`
(`LibWebView/ViewImplementation.cpp:5624`); Ravel never sets that callback. Its
`on_web_content_crashed` handler (`RavelWebViewItem.cpp:2264`) only refreshes the PID.
Fix direction: expose `crashed`/`crashedForMemory`/`failedUrl` properties on `RavelWebViewItem` from
`on_crash_overlay_state_change`, draw a small crash card in `WebCanvasFrame.qml` with Reload, add a
`--verify-crash` gate that kills the sandboxed WebContent pid.

**3. Closing your last tab while looking at an agent tab loses every Space on restart.**
Repro: automation on; an agent tab is open; click into it; close your own last tab elsewhere (Space
Organizer, or the agent closes it); quit; start again. Expected: Spaces, folders and the archive
come back. Actual: `session.json` is moved to `.bak` ("saved session contained no restorable tabs")
and Ravel starts fresh.
Why: agent tabs are skipped when saving (`TabManager::serializeSessionToJson`), and
`restoreSessionFromJson` returns false for an empty `tabs` array (`TabManager.cpp:8689`). The
"never leave zero tabs" rule in `closeTab` counts agent tabs.
Fix direction: let restore accept zero tabs (create the welcome tab after restoring Spaces), or make
`closeTab` create a welcome tab when no non-agent tab is left.

**4–7. The browser's TOML reader disagrees with raveld's on valid files.**
The shell parses `config.toml` with its own line-based subset (`RavelConfig.cpp:213`,
`parse_simple_toml`); raveld and `raveld --check-config` use the `toml` crate. The Home Manager module
validates the generated file with `raveld --check-config` (`packaging/nix/home-manager-module.nix:28`),
so a file can pass that check and still be dropped by the browser.
- 4: `[automation.spaces."work"]` (a quoted table name, same as `[automation.spaces.work]` in TOML):
  the shell keeps the quotes in the key, fails the **whole** file, and falls back to defaults or to the
  previous settings.
- 5: `pinned = { sleep = "unload" }` under `[lifecycle]`: reported as an unknown key and ignored.
- 6: `pinned.sleep = "unload"` under `[lifecycle]`: ignored.
- 7: `font_family = "Café"`: read as `Cafu00e9`.
Fix direction: replace the subset with a real TOML parser (toml++), and add a shared corpus that both
`cargo test` and a C++ test run (task T6).

**8. Dark mode uses light-mode opacity in five popovers.**
`Theme.darkMode` does not exist (Theme defines `dark`), so `Theme.darkMode ? a : b` is always `b`:
`CommandPalette.qml:186`, `FindBar.qml:156`, `HistoryPopover.qml:200`, `OnboardingWizard.qml:179,229`,
`VimHintOverlay.qml:41,83`. qmllint reports it as `missing-property`. Fix: rename to `Theme.dark`
(7 lines). Not fixed here because it changes how dark mode looks (more see-through popovers, darker
onboarding scrim), which is a design call.

**9. Ctrl+Shift+T or Undo puts a Pinned tab into a Today folder (or the reverse).**
Repro (reopen): make a Pinned folder, open a tab in it, close the tab, move the folder to Today,
press Ctrl+Shift+T. Expected: the tab comes back as a Today tab in the folder (or outside it).
Actual: it comes back with `isPinned = true` inside a Today folder, so the sidebar shows it in the
Pinned section while its folder is in Today. Repro (undo): move a tab out of a Pinned folder to
another Space; while the Undo toast is up, move that folder to Today; press Undo (this second path was found by the fuzzer at model level, seed 1161).
Why: `reopenLastClosedTab` sets `opts.isPinned = rec.isPinned` regardless of the folder it puts the
tab back in; `undoLastWorkspaceMove` checks that the old folder exists, not that it is still the
same kind.
Fix direction: on reopen and on undo, take the Pinned flag from the target folder when there is one
(two lines each).

**10. Undoing a move into the Space on screen leaves the active tab in another Space.**
Repro (model): in Space Work, move a tab from Space "default" into Work, make it the active tab, press
Undo. Expected: the tab goes back and Work picks another active tab. Actual: the active tab is now in
"default" while Work is on screen; deleting "default" next leaves an active id that points nowhere.
Any Space switch dismisses the Undo toast, and the sidebar only moves tabs out of the Space on screen,
so today this needs the API (automation or a future second window). Found by the fuzzer.
Fix direction: at the end of `undoLastWorkspaceMove`, if the active tab left the current Space, run
the same fallback `moveTabToWorkspace` uses (`pickFallbackTabIdForWorkspace`). Also make
`deleteWorkspace` repair the active tab whenever it lived in the deleted Space, not only when the
deleted Space is the current one.

**11. API hardening (not user-visible today).** `setTabGroup` on one member of a stack moves only that
member, so a stack can span two folders, and an Essential stack member can end up with no Essential
slot. `duplicateTab` on a tab in another Space makes the copy active without switching Space. The
sidebar can't do either, but automation and future callers can. Fix direction: have `setTabGroup`
move the whole stack (or refuse), and have `duplicateTab` activate only when the source is on screen.

---

## 5. Proposed builder tasks

Each task is small, behaviour-preserving unless it says "fix", and has its own Done-when. Bugs first,
then the safety net, then the splits. Run the AGENTS.md command list for every task; the "Done when"
lines are on top of that.

**Fixes (do first)**

| # | Task | Done when |
|---|---|---|
| T1 | **Fix bug 1**: a second launch with no URL hands off to the running shell (new `raise` action; the running shell raises its window, or opens a new tab if configured) and exits 0. | `shell/tests/known-bugs/second-launch-starts-second-browser.sh build/shell/ravel-shell` prints XPASS; the check is moved into a normal test; manual: clicking the dock icon twice leaves one process. |
| T2 | **Fix bug 2**: crash card. Expose upstream's crash state on `RavelWebViewItem`, show "This page crashed" / "This page used too much memory" with Reload in `WebCanvasFrame`; add `--verify-crash` (kill the sandboxed WebContent pid, expect the card, click Reload, expect the page back). | `--verify-crash` passes; no QML warnings; the PiP window also shows the card or closes. |
| T3 | **Fix bug 3**: restore accepts a session with zero saved tabs (keeps Spaces, folders, archive, then opens the welcome tab). | `RAV56-SES-1` XPASSes and moves into `test_session_persistence_and_lazy_restore`. |
| T4 | **Fix bug 8**: `Theme.darkMode` → `Theme.dark` (7 lines), after a design look at dark-mode popovers. | `RAV56-QML-1` XPASSes and moves into `ravel-tabmodel-tests` as a general "every Theme/Motion member used exists" check; qmllint `missing-property` count for Theme drops to 0. |
| T5a | **Fix bugs 9 and 10**: reopen and undo take the Pinned flag from the target folder; undo and `deleteWorkspace` repair the active tab (see bug list for the exact spots). | `RAV56-DND-1` and `RAV56-DND-2` XPASS and move into `ravel-tabmodel-tests`; fuzz no longer reports `tab-folder-pinned-mismatch` or `active-tab-outside-current-space` from undo. |
| T5 | Page-hang notice: if a visible page doesn't answer for N seconds, show "This page isn't responding" with Wait / Reload. | A `--verify-crash` step with a `while(true){}` page shows the notice within N+1 s. |

**Safety net (before any split)**

| # | Task | Done when |
|---|---|---|
| T6 | Shared config corpus: `tests/fixtures/config-corpus/*.toml` + `expected.json` (valid/invalid + key values), read by a Rust test and a C++ test. | Both suites run the same corpus; CFG-1..4 show up as known failures in the C++ side until T7. |
| T7 | Replace `parse_simple_toml` with toml++ (header-only) behind the same visitor. | Corpus green on both sides; `RAV56-CFG-1..4` XPASS and move; `ravel-config-writer-tests` and `--verify-settings` green. |
| T8 | Fix note 11 (stack re-folder, off-screen duplicate), then run `ravel-known-bugs-tests --fuzz 3000 --steps 200` in the AGENTS.md list (it takes ~3 s). | The fuzz prints no invariant breaks; a failing seed is replayable with `--seed K --trace`. |
| T9 | Unit tests for `AgentBridgeService` target resolution (Space, trust, domain, agent-tab rules) with a plain TabManager + RavelConfig, no engine. Include "tab moved to another Space mid-op". | ≥ 20 cases; the mid-op Space move is either proven safe or filed. |
| T10 | qmllint gate: fail the build on new `missing-property` / `incompatible-type` / `unused-imports` (baseline the current 824 `unqualified`). | `cmake --build build/shell --target all_qmllint` is in the AGENTS.md list with a baseline file. |

**Splits (each step one commit, no behaviour change)**

| # | Task | Done when |
|---|---|---|
| T11 | `main.cpp`: move `LoopbackVerifyHttpServer` to `src/verify/LoopbackHttpServer.{h,cpp}`; add `VerifyContext`. | Same 20 gates pass; `main.cpp` shrinks by ~900 lines. |
| T12 | `main.cpp`: move the gates out one per commit, smallest first (theme-sync → … → agent-bridge), following `SmartResumeVerify.cpp`. | Each commit: the moved gate passes on its own; after the last, `main.cpp` < 2,500 lines. |
| T13 | `main.cpp`: `app/CommandLine` (+ parse test) and `app/ShellServices` + `app/Shutdown`. | `main()` < 400 lines; startup/shutdown order documented in one place. |
| T14 | `TabManager`: extract `SessionCodec` (pure encode/decode). | Session tests + fuzz round trip green; `restoreSessionFromJson` < 80 lines. |
| T15 | `TabManager`: introduce `TabStore`; extract `ReaderModeState` and `SettingsTabs`. | tabmodel, reader and settings gates green. |
| T16 | `TabManager`: extract `TodaySection`, then `WorkspaceMoves`, then `SplitViews`/`Stacks`. | One commit each; `--verify-space-organizer`, `--verify-tile-folders`, fuzz green; `TabManager.cpp` < 4,000 lines. |
| T17 | `RavelWebViewItem`: extract `AutofillScripts`, `ReaderExtraction`, `FaviconDecode` with new unit tests. | New tests cover each; `--verify-autofill`/`--verify-reader` green. |
| T18 | Sidebar: `SidebarContextMenus.qml` (pure move), then C++ `SidebarDropResolver` with unit tests for the §3.3 cases. | `--verify-tile-folders` and `--verify-space-organizer` green; resolver has ≥ 15 cases. Wait for RAV-48 steps 4/5 to merge. |
| T19 | Window QML: shared `WebContextMenu.js`, drop the JS URL fallbacks, drop `Main.qml` forwards. | `--verify-popouts`, `--verify-peek`, `--verify-context-actions` green; ~300 fewer QML lines. |
| T20 | Rust: move `config.rs` tests (2k lines) into `config/tests.rs`; split `ravel-cli/src/lib.rs` by command. | `cargo test --workspace` green; no file over 2,000 lines in `crates/`. |
