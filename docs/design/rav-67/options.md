# RAV-67 — A calm start page for New Tab and for closing the last tab

Part of RAV-35. Lane `TheAirick/rav-67-start-page`. Fixes the open bug *"Closing the last ordinary tab wakes the lowest pinned tab"*.

---

## For Erik (one screen)

**What changes**

- Close a tab and Ravel goes back to the tab you used just before, **only if it's still awake**. It never wakes a sleeping pinned tab or Essential by itself.
- If nothing awake is left, you see **Ravel's own start page** in the Space's colour. It isn't a tab: no sidebar row, no web memory. Typing or clicking something opens a real tab.
- **New Tab** shows the same page as a **draft**: one faint row in the sidebar shows where the tab will land. It becomes a real tab only when you type an address or pick something. Press Esc or click away and it folds up, so empty "New Tab" rows never pile up.
- One setting, **Settings → Tabs → New Tabs Open**: *Start Page* (default), *A Website* (e.g. Kagi), or *Search Box* (just the search pop-up). Closing your last tab follows the same setting.

**Three looks for the page** (they all show the Space colour and a search box)

| | Look | Good | Not so good |
|---|---|---|---|
| **A** | Search and labelled Essentials. Recently closed tabs sit behind a small "Recently closed (3)" button. | Feels like a home screen. | The labels repeat the sidebar; recently closed tabs take an extra click. |
| **B** | Search, a row of Essentials icons, and a short **Recently closed** list (up to 4). | Everything you asked for, in one quiet column. Undoing a close takes one click. | A little busier than C. |
| **C** | Nearly empty: Space name and search. Essentials and closed tabs appear only when you click into the box. | The calmest look. | After closing your last tab you don't see any of it until you click. |

**Recommendation: B**, with the **faint draft row** for New Tab. It's the only look that shows all four things you asked for (Space colour, search, Essentials, recently closed) without a click, and it still stays calm: no news, no top sites, nothing agent-related. If a Space has no Essentials and nothing closed yet, B shrinks to C on its own.

**Three small questions** (each has a default, so building can start now):

1. **Switching to a Space whose last tab is asleep.** Today Ravel wakes it, or its first tab. *Default:* show that Space's start page instead, the same rule as closing a tab.
2. **Going back to an awake pinned tab or Essential after a close.** *Default:* yes, if it's the tab you used just before. That wakes nothing.
3. **"A Website" mode.** *Default:* that tab is also a draft. It disappears if you leave it without clicking, typing or going anywhere in it, so Kagi rows don't pile up either.

House rules: this worker had no NullBee tools, so the RAV-4 brand references couldn't be fetched and no asset ids are cited. The mockups follow the written rules instead: Mac-Ardia density, Lucide icons (taken from the shell's own `shell/qml/icons/wonder/lucide`), Theme.qml colours and sizes, Motion.qml timings, plain words, the shared (i) button, and no AI chrome.

---

## Pictures

All PNGs are 2× renders of the HTML next to them, made with headless Chromium inside this worktree (`tools/shoot.sh PAGE#scene OUT.png`, one page at a time).

| Shot | File | Source |
|---|---|---|
| Option A | `option-a-labelled-essentials.png` | `start-page.html#optA` |
| **a. Closing the last ordinary tab (Option B, recommended)** | `a-close-last-tab.png` | `start-page.html#optB` |
| Option C | `option-c-nearly-empty.png` | `start-page.html#optC` |
| **b. New Tab: the draft, faint row, focus in search** | `b-new-tab-draft.png` | `start-page.html#b` |
| b. alternative: no draft row | `b-alt-new-tab-no-row.png` | `start-page.html#b-norow` |
| **c1. Typing a few letters: suggestions** | `c1-typing.png` | `start-page.html#c1` |
| **c2. The moment it becomes a real tab** | `c2-becomes-a-tab.png` | `start-page.html#c2` |
| c3. Draft row, start to finish (with motion tokens) | `c3-draft-row-lifecycle.png` | `draft-row.html` |
| **d. "Just the search box" after closing the last tab** | `d-search-box-only.png` | `start-page.html#d` |
| **e. Settings row "New Tabs Open", (i) open** | `e-settings-new-tabs-open.png` | `settings.html` |
| **f1. Light mode** | `f1-light.png` | `start-page.html#f1` |
| **f2. A Space with a strong colour (focused)** | `f2-strong-colour.png` | `start-page.html#f2` |

The yellow numbered notes in the mockups are design callouts. They are not part of the UI.

---

## Builder notes

### 1. What the shell does today (as of `main` 14d30db)

**The start page is a web page.** `RavelWebViewItem::startPageHtml()` (`shell/src/engine/RavelWebViewItem.cpp:6488`) is a static HTML card: "Ravel / Composed for Linux. Powered by pinned upstream Ladybird." with four link cards (example.com, ladybird.org, Hacker News, nixos.org). Its title is "Ravel — Start", and it shows as a tab row of that name (see `docs/screenshots/settings-appearance.png`). `loadStartPage()` (`:2666`) loads it with `load_html` and sets `m_showingStartPage` (`.h:641`). That flag turns off find, reader, autofill, site controls and so on (`:1024, :1237, :3088, :3138, :3552, :3993, :4191, :4523, :4576`). When a view gets its page (`:2590–2602`), the order is: discard restore, then `m_initialUrl`, then `m_url`, then `loadStartPage()` unless `m_skipInitialStartPage`. QML sets that flag from `TabEntry::skipStartPage` (`TabManager.h:144`, role `skipStartPage`, bound in `WebCanvasFrame.qml:750`). Other callers: `TabManager::loadStartPageActive()` (`TabManager.cpp:2303`), and `PeekWindow.qml:320` for an empty Peek.

**So every empty tab costs a WebContent process.**

**New Tab creates a real tab at once.** `NewTabRow.qml` emits `newTabRequested`, which goes through `SidebarList.qml` and `Sidebar.qml` to `ChromeHost.openNewTabAndFocusUrl()` (`ChromeHost.qml:684`). That calls `tabManager.createTab("", true)` and then `focusUrlBarAndReveal()`: the sidebar `UrlPill.focusAndSelect()`, the Zero-Chrome command bar, or a sidebar peek when the sidebar is collapsed. Ctrl+T (`CoreShortcuts.qml:21`) and a double-click on empty sidebar space (`SidebarList.qml:1985`) take the same path. `UrlPill` has no suggestion list today. Suggestions exist in `PaletteProvider::search()` (`shell/src/palette/PaletteProvider.h:105`) and `HistoryStore::search()` (`shell/src/model/HistoryStore.h:90`).

**Where "pick the next tab" lives (this is the bug).** `TabManager::closeTab` (`TabManager.cpp:1876`):

1. If `m_tabs` is empty, it calls `createTab(QString(), true)`. That's a fresh HTML start-page tab.
2. If the closed tab was active, it tries, in order:
   - the surviving split pane;
   - the next row **in model order** after the removed index in the current Space that is `!isEssential`;
   - the previous such row;
   - `pickFallbackTabIdForWorkspace()` (`:1801`: `ws.lastActiveTabId`, else the first non-Essential tab in the Space, else **any Essential**);
   - `createTab("")`.

   It then calls `activateTab()`, which wakes whatever it picked.

The adjacent-row scan only skips Essentials. Pinned tabs live in the same `m_tabs` list and the same Space, so when Today is empty it lands on the pinned row next to the closed one, the lowest pinned tab, and wakes it. Nothing checks `isLoaded` or `lifecycleState`.

The same fallback is used by `activateFallbackOnScreen()` (`:1821`). That is called from `setTabGroup` (`:2527`), `reorderTabRelative` (`:4079`), `undoLastWorkspaceMove` (`:5169`) and `deleteWorkspace` (`:6157`). `pickFallbackTabIdForWorkspace` is also called directly from `closeStack` (`:3736`), `applyWorkspaceMove` (`:4565`), `closeSplitGroup` (`:5710`) and `closeGroup` (`:6841`). `switchWorkspace` (`:6183`) has its own copy: `lastActiveTabId`, else the first non-Essential tab, else `createTab("")`. Startup (`Main.qml:963–965`) calls `createTab(initialUrl, true)` even when `initialUrl` is empty and no session was restored.

**What we already have for the fix.** `TabEntry::lastActivatedMs` is a monotonic activation stamp, so an MRU order needs no new list. `TabEntry::isLoaded` and `lifecycleState` (`Active | Awake | Frozen | Discarded | Dozing`, `TabManager.h:104`) tell us whether a tab is awake. `m_closedTabs` (`ClosedTabRecord`, capped at `kMaxClosedTabs`) already skips agent-opened tabs, internal pages, `about:` and `data:`. `reopenLastClosedTab()` scopes to the current Space plus Essentials plus orphans.

### 2. Architecture: a QML overlay, no WebContent

- **`StartPage.qml`** (new, `shell/qml/components/`): one instance per `WebCanvasFrame`, stacked above the pane `Repeater` and below find, toasts and popovers. It's visible when `tabManager.startPageState !== "none"`. There's no `RavelWebViewItem` behind it, so no process and no web memory.
  - `SpaceWash`: canvas colour (`Theme.canvasBackdrop`) plus two radial washes of `Theme.workspaceAccent`. The top one is 110 % × 72 % centred at (50 %, −12 %) and fades by 68 %. A softer one sits bottom-left at 0.45× strength. Alpha is **0.22 dark, 0.12 light**. Use `RadialGradient` from QtQuick.Shapes, or one small `ShaderEffect`. If Spaces later get a background image, draw it first with a 55 % `canvasBackdrop` veil over it.
  - Column: 520 px wide (`min(520, width − 48)`), starting at about 25 % of the canvas height. It holds:
    - **Space name**: 8 px Space dot plus name, `fontBody`, `textSecondary`.
    - **`StartSearchField`**: 48 px tall, radius `radiusControl + 2` (12), fill `inkA(0.06)`, hairline `inkA(0.10)`. Focused: 1 px `focusRing` plus a 3 px outer ring of the accent at 0.18. Lucide `search` 18 px. Placeholder "Search or enter address", 15 px, `textTertiary`. The caret uses the Space colour.
    - **`StartEssentialsRow`**: 44 px tiles, radius 10, 20 px favicons, gap 8, at most 2 rows of 8. `RavelToolTip` shows the title. No sleep markers.
    - **`StartRecentList`**: label "Recently closed" (11 px/600, `textTertiary`), up to 4 rows at `rowH`, `radiusRow`. Each row shows a favicon, title, "· domain" and a relative time. On hover the time swaps for a `rotate-ccw` icon. The section is hidden when empty: no empty-state text.
- **Suggestions**: a list hanging from the search field, the same width, with the `PopoverCard` look and 40 px rows. Pull the result row out of `CommandPalette.qml` into a shared `PaletteResultRow.qml` and feed it from `PaletteProvider.search()` and `HistoryStore.search()`. Order: best match (Enter), your open tabs (tagged "Pinned tab" or "Today tab"; picking one **switches** to it), then searches ("Search with Kagi", using `[search] engine`).
- **One input.** While the start page shows, `UrlPill` shows a quiet "Search or enter address" placeholder (`fillMuted` at half strength). Clicking it, or Ctrl+L, focuses the start page field. The Zero-Chrome command bar does not open on New Tab in Start Page mode.
- **TabManager state** (per window; see multiple windows below):
  - `startPageState: "none" | "resting" | "draft"`;
  - `draftReturnTabId`;
  - `Q_INVOKABLE beginDraft()`, `commitDraft(url)`, `cancelDraft()`;
  - `closedTabsForWorkspace(id, limit)` for the list;
  - `reopenClosedTab(recordIndex)` for clicking a specific row.

  While the page shows, `activeTabId == -1` and the previous web view stays alive and hidden, under the normal lifecycle. Every `activeTabId` consumer must null-check: find bar, reader, site controls, zoom shortcuts.
- **Retire the HTML page for tabs.** `createTab("")` from New Tab becomes `beginDraft()`. Empty Peek uses `StartPage` in a compact form (search only). Once nothing calls `loadStartPage()`/`startPageHtml()`, delete them in a follow-up. **Migration:** on session load, drop restored tabs whose URL is empty or that were showing the old start page, so old "Ravel — Start" rows disappear.

### 3. The next-tab rule

One function replaces the adjacent-row scan and `pickFallbackTabIdForWorkspace`, and every call site listed in §1 uses it:

```text
showNextAfterLeaving(leavingIds, spaceId):
  1. If a split pane survives in the split the closed tab was in, show it (it's already on screen).
  2. candidates = tabs t where
       t.id ∉ leavingIds
       and (t.workspaceId == spaceId or t.isEssential)
       and t.lastActivatedMs > 0              // you actually used it (agent background tabs never qualify)
       and isAwake(t)                         // isLoaded && lifecycleState ∈ {Active, Awake, Dozing}
                                              // Frozen and Discarded count as asleep: showing them would wake them
     sorted by lastActivatedMs, newest first.
  3. If there are any candidates, activateTab(first).   // an awake pinned tab or Essential is fine: it wakes nothing
  4. Otherwise: startPageState = "resting" (or follow the setting, §5). Never createTab, never wake anything.
```

`switchWorkspace` uses the same rule for the incoming Space, with `ws.lastActiveTabId` tried first only if it's awake. Without the default in question 1, it would wake that tab. **Regression test** for the bug: a Space with sleeping pinned tabs plus one Today tab. Close the Today tab and assert that no `activateTab`, no `notifyBeforeTabWake` and no `createTab` happen, and that `startPageState == "resting"`. This step alone fixes the bug. It can land first, with the old "create a tab" fallback kept until the overlay is ready.

### 4. Draft lifecycle

| From | Event | To | What happens |
|---|---|---|---|
| none / resting | New Tab, Ctrl+T, + row, sidebar double-click | **draft** | `draftReturnTabId = activeTabId` (may be −1); faint row grows in; field focused and text selected. No `TabEntry`. |
| resting | first keystroke in the field | **draft** | Same, with `draftReturnTabId = −1`. The resting page has focus but no draft row until you type. |
| draft | Enter on text, or pick a URL or search suggestion | none | `createTab(url, activate, insertIndex = draft position, skipStartPage = true)`. The faint row becomes that tab's row (c2). |
| draft / resting | pick one of your tabs, an Essential, or click a sidebar tab | none | `activateTab(id)`. This wakes it, which is fine because it's your explicit choice. The draft row folds. |
| draft / resting | pick a Recently closed row, or Ctrl+Shift+T | none | `reopenClosedTab(i)` / `reopenLastClosedTab()`. The draft row folds (the reopened tab goes to its old place). |
| draft | Esc (clears text first; a second Esc leaves), Ctrl+W, Space switch | resting / none | Go back to `draftReturnTabId` if it still exists and is awake, else resting. Ctrl+W on a draft cancels it and never closes a real tab. |
| any | window loses focus, click on empty canvas | unchanged | Drafts survive alt-tab. |
| resting | Ctrl+W | unchanged | No-op; it never closes the window. |

- At most **one draft per window**. Ctrl+T again just reselects the field text.
- The draft row is a QML-only row type in `SidebarList` (alongside the existing `"newTab"` delegate). It uses the displacement machinery `displacementForRowIndex` so rows below glide. It's placed by `[sidebar] new_tab_position`: above the + row for "bottom", first in Today for "top". Draft rows are never saved, never archived, and never create a closed-tab record.
- **Hand-off on commit:** keep the start page up until the new view's `hasFrame` turns true (`RavelWebViewItem.h:92`), then fade it out. That avoids a white flash. Cap the wait at 1500 ms.

### 5. The setting

```toml
[tabs]
new_tab_page = "start-page"   # "start-page" (default) | "website" | "search-box"
new_tab_url  = ""             # used when new_tab_page = "website"
```

- **Rust**: add `NewTabPage` (kebab-case enum) and `new_tab_url: String` to `TabsConfig` (`crates/ravel-ipc/src/config.rs:1489`), with defaults and tests in the existing style.
- **Validation**: `new_tab_url` must parse as `http(s)://` once a scheme is added. Reject `javascript:`, `file:` and `data:`. If it's empty or invalid, Website mode behaves like Start Page, and Settings shows a caption ("That doesn't look like a web address").
- **Shell**: `RavelConfig.newTabPage` / `newTabUrl` with setters. Add a row in `SettingsTabs.qml` under "Opening" after New Tab Position (`settingsRow_tabs_new_tab_page`, with a `SettingsSegmented`: Start Page · A Website · Search Box), plus an indented child row `settingsRow_tabs_new_tab_url` ("Website Address", text field, live check) that grows open only in Website mode. Add entries to `SettingsIndex.js`, and cover the row in `--verify-settings`.
- **Website mode**: New Tab, and closing the last tab, create a real tab for `new_tab_url` with an in-memory `isDraftTab` flag. The first user input in it (key or mouse press seen by `RavelWebViewItem`) or a user navigation clears the flag. Leaving it while the flag is set closes it silently, with no closed-tab record.
- **Search Box mode**:
  - New Tab opens the palette in address mode (CommandPalette chrome, 580 px, placeholder "Search or enter address") over the current page, with the same faint draft row.
  - Closing the last tab shows a bare `SpaceWash` with the palette open and focused (d).
  - Esc closes the palette and leaves one `textTertiary` hint line: "Type to search, or press Ctrl+T". Typing anywhere reopens it.
- **Shared (i) button**: it doesn't exist on `main` yet. Build `SettingsInfoButton.qml`:
  - an 18 px hit circle with Lucide `info` at 14 px, `iconSecondary`, turning `iconPrimary` with an `inkA(0.10)` fill on hover or while open;
  - click, Enter or Space opens a `PopoverCard` (max 372 px, placed above or below by free space, arrow toward the button); Esc or clicking outside closes it;
  - accessible name "About New Tabs Open";
  - an `infoText` property on `SettingsRow` so other rows can reuse it.

  Copy is in `e-settings-new-tabs-open.png`.

### 6. Motion

All values come from `shell/qml/Motion.qml`. Reduced motion drops movement and keeps fades (`Motion.fade()`). Off is instant.

| What | Spec |
|---|---|
| Start page in, after a close | Closing pane fades as today. `StartPage` opacity 0→1 over `Motion.base` (200), `easeOutCurve`. Column `y` +6→0, the same 6 px rise as `SettingsPage.startPageTransition(0, 6, …)`. Field, Essentials and list stagger by `Motion.staggerStep` (14), capped at `staggerMax`. |
| Space colour on Space switch | The wash cross-fades `workspaceAccent` over `Motion.space` (300). The column rides the Space pager like the sidebar does. |
| Start page out, on commit | Hold until `hasFrame`, then opacity 1→0 over `Motion.loadHandoff` (180), `easeInCurve`. `LoadingLine` starts at once, as on any load. |
| Draft row appears | Height 0→`rowH` over `Motion.rowGrow` (180), `easeOutCurve`. Opacity 0→0.5 over `Motion.rowFadeIn` (140) after `Motion.rowFadeDelay` (50). The active pill glides to it in `Motion.pillGlide` (165). Rows below move with `Motion.listMove` (220, `snappyCurve`). |
| Draft row becomes a tab | Opacity 0.5→1 over `Motion.pillFade` (120). Title cross-fades "New Tab" → page title with `Motion.iconFadeOut`/`iconFadeIn` (120/160). Favicon pops 0.6→1 on `Motion.springPop` / `springPopCurve`. |
| Draft row disappears | Height to 0 over `Motion.rowFold` (200) after `Motion.rowFoldDelay` (60). Opacity over `Motion.rowFadeOut` (120). Slides `Motion.rowSlideOutPx` (8) left. The pill glides back over `Motion.pillGlide`. |
| Search field focus | Ring and fill colours over `Motion.quick` (140), `easeOutCurve`. |
| Suggestions list | Opens with height and opacity over `Motion.popoutIn` (180, `drawerCurve`); closes over `Motion.popoutOut` (120, `leaveCurve`). The selection glides over `Motion.selectionGlide` (120). |
| Search pop-up (Search Box mode) | Reuse `CommandPalette`'s own enter and exit unchanged: opacity over `Motion.quick`, `easeOutCurve` in; `Motion.fast`, `easeInCurve` out. |
| Recently closed row hover | Fill `fillRowHover` over `Motion.hoverIn`/`hoverOut` (50/200). Time ↔ reopen icon over `Motion.iconFadeOut`/`iconFadeIn`. |
| Essentials tile | Hover fill over `Motion.hoverIn`/`hoverOut`. Press uses `PressSpring` at `Motion.pressScaleControl` (0.97). |
| Settings child row | "Website Address" grows and folds with `Motion.rowGrow` / `rowFold`, like folder children. |

### 7. Edge cases

- **Split View.**
  - Closing one pane shows the surviving pane (rule step 1).
  - Closing a whole split (`closeSplitGroup`) goes through the MRU rule.
  - Ctrl+T while a split is on screen makes an ordinary draft over the whole canvas; committing creates a normal, unsplit tab.
  - "Split with new tab" (`createSplitWithNewTab`, `CoreShortcuts.qml:183`) should become a **draft pane**: `StartPage` instantiated inside that pane, in a compact form with no Space name. Committing loads into that pane; Esc removes the pane.
- **Peek windows (Arc's "Little Arc").** An empty Peek uses the compact `StartPage` (search and suggestions only), not `loadStartPage()`. Closing or emptying a Peek never runs the main window's next-tab rule. "Open in main window" creates a normal tab.
- **A Space with zero tabs at startup, or when switching into it.** Show the resting start page. Don't call `createTab` (`Main.qml:963–965` when `initialUrl` is empty; `switchWorkspace`; `deleteWorkspace`). The tab that was on screen at quit is still restored as today; that's where you left off, and this feature doesn't change it.
- **Automation Space.** It shows the same page: Space name, search, and Essentials (only if that Space uses the normal profile; hide them for sandboxed Spaces). Recently closed has nothing in it, because agent-opened tabs never make records. **Nothing agent-related** appears on the page. Agent background tabs have `lastActivatedMs == 0`, so they're never auto-picked.
- **Private windows / private sessions** (`m_privateSession`). Show no Recently closed list and no history suggestions (only open tabs in that private context, plus search). Hide Essentials, which belong to the normal profile. Show "Private" in place of the Space name. Nothing about the draft is saved.
- **The last tab closed by an agent** (`AgentBridgeService` `close_tab` goes through `closeTab`). The same rule applies, but it's quiet: show the resting page **without** taking keyboard focus if the window isn't focused, and **never** open the Search Box pop-up because of an agent action. Show the bare wash plus the hint instead.
- **Ctrl+Shift+T.** From the resting page or a draft, it reopens the most recent record in this Space (existing scoping) and cancels the draft. Neither the start page nor drafts ever make records. Clicking a Recently closed row reopens **that** record, not just the newest.
- **Multiple windows.** Ravel has one main window today, plus Peek and PiP. Keep `startPageState`, the draft and `draftReturnTabId` **per window** (`ChromeHost` / `WebCanvasFrame`), not global. If several windows ever share one `TabManager`, the MRU must be filtered per window, so a close in window A never shows a tab that's on screen in window B.
- **Other ways a Space empties** (archive via `setTabGroup`, move to another Space, `closeGroup`, `closeStack`, `deleteWorkspace`, undo of a move): all go through `showNextAfterLeaving`. None of them may create or wake a tab.
- **Sidebar collapsed or Zero-Chrome.** New Tab doesn't need to reveal the sidebar any more, because the input is on the canvas. The draft row shows only when the sidebar is visible.
- **Narrow canvas (< 560 px).** The column is `width − 48`, Essentials wrap, and the times hide in Recently closed.
- **Shortcuts aimed at a page** (find, reader, zoom, reload) do nothing while the start page shows. Reload is greyed out, as in mockup a.

### 8. Suggested build order

1. `showNextAfterLeaving` plus all call sites plus the regression test. This fixes the bug on its own.
2. `StartPage.qml` resting state, and no more `createTab("")` on an empty Space or at startup.
3. Draft lifecycle and the draft row; New Tab and Ctrl+T switch over to it.
4. The `[tabs] new_tab_page` / `new_tab_url` config, the Settings row and `SettingsInfoButton`.
5. Website and Search Box modes.
6. Peek and split-pane drafts; delete `startPageHtml()`.

Each step should get a headless check, for example a new `--verify-start-page`: close the last tab with sleeping pinned tabs (nothing wakes, no `TabEntry` created); New Tab (no `TabEntry`); commit (exactly one); cancel (zero, back to the previous tab); Ctrl+T twice (still one draft).
