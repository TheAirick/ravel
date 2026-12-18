# RAV-48 design: sleep levels, smart resume, tab memory meter, and the shared rules file

NullBee: RAV-48 "Sleep levels, smart resume & tab memory meter", under RAV-7 "Two-Stage Kernel Tab
Freezing & PSI 0-RAM Discard". Date: 2026-12-15. Status: **design, ready for Erik's review.**
No product code changes in this branch.

Builds on: [`docs/investigations/rav-7-sleep-ram.md`](../investigations/rav-7-sleep-ram.md) (the RAV-7
investigation; "fix #N" below always means its ranked fix plan, §5). Design language:
`rav-4-design-spec.md` (sidebar, motion), RAV-33 (Settings), RAV-40 (pop-outs), and the live tokens in
`shell/qml/Theme.qml` and `shell/qml/Motion.qml`. Values below are logical px at the `default`
density. Where a value scales with density, it is written as a `Theme.*` token.

Mockups (HTML sources plus headless PNG renders) are in [`docs/design/rav-48/`](rav-48/):

| Surface | PNG | Source |
|---|---|---|
| Tab right-click menu with the **Sleep** submenu | `rav-48/tab-menu.png` | `rav-48/tab-menu.html` |
| Folder menu with **Sleep** for the whole folder | `rav-48/folder-menu.png` | `rav-48/folder-menu.html` |
| Essential tile menu with **Sleep: all Essentials** | `rav-48/essentials-menu.png` | `rav-48/essentials-menu.html` |
| Tab hover pop-out with the memory meter (4 states) | `rav-48/hover-meter.png` | `rav-48/hover-meter.html` |
| Settings → Performance | `rav-48/settings-performance.png` | `rav-48/settings-performance.html` |
| Settings → Rules | `rav-48/settings-rules.png` | `rav-48/settings-rules.html` |
| Sidebar indicator options | `rav-48/sidebar-indicators.png` | `rav-48/sidebar-indicators.html` |

The mockups use the Carbon dark defaults (`glass #1E1D22` α0.78, `popover #262627` α0.94, `elevated #2B2A30`,
canvas `#111318`, accent `#7AA2F7`, Inter), Erik's `[window] inset = 8`, and the `default` density. Favicons are plain
letter tiles, not real site logos. Captions, callouts and the "NEW" tags on the Settings rail are annotations, not UI.
The PNGs were rendered with headless Chromium at 2×; nothing ran on the desktop.

---

## 1. The model, in plain English

Every tab has a **sleep level**. The level says what Ravel may do to the tab while you can't see it.

| Level | What happens while the tab is hidden | Wake-up | Use it for |
|---|---|---|---|
| **Always awake** | Nothing. It runs as if it were on screen. | — | A dashboard you watch from another monitor, a build page |
| **Doze** | Keeps running, so messages and notifications still arrive. Ravel gently squeezes its memory into compressed swap and lowers its CPU priority. | Instant | Gmail, Discord, Slack, calendars |
| **Freeze** | Stops completely (0% CPU) after a short grace period. A minute later its memory is compressed. Never thrown away. | Instant (under 5 ms, plus a moment of page-in) | Things you want back exactly as they were, instantly |
| **Unload after …** (15m, 30m, 1h, 2h, 4h, or your own time) | Freezes first, like Freeze. After the time you chose, Ravel closes the page to free all of its memory, and saves your spot first. | Reloads (1–3 s), then puts you back where you were | Everything else |

**Grace period:** a tab only starts to doze or freeze after it has been hidden for 2 minutes
(`[lifecycle] freeze_after`, unchanged). Switching away for a moment never puts a tab to sleep.

**Smart resume:** before Ravel unloads a tab, it saves your spot: where a video or song was, how far
you'd scrolled, and text you typed into ordinary form fields. When you come back, the tab reloads and
you land in the same place. Unloading a YouTube tab no longer loses your place.

**Where a tab gets its level** (the first one that's set wins, most specific first):

1. **The tab itself** (its right-click menu)
2. **The rules file** (`~/.config/ravel/rules.toml`, §4)
3. **Its folder** (the folder's right-click menu; the nearest folder wins for nested folders)
4. **Sites that can send notifications doze automatically** (see below)
5. **What kind of tab it is:** Essentials, Pinned, or Today (Settings → Performance, or the group menus)
6. **The global default**

**Defaults out of the box** (Erik's decisions):

| Tab kind | Default level |
|---|---|
| Essentials | **Freeze** (never unloads) |
| Sites you've allowed to send notifications | **Doze**, automatically, no setup |
| Pinned tabs and tabs in folders | **Unload after 2 h** |
| Today tabs | **Unload after 30 min** |

"Sites you've allowed to send notifications" uses Ladybird's own signal: the
`MayShowNotifications` discard blocker, which is set when the site's notification permission is
*Granted* (`ViewImplementation.cpp:846-848`). It slots in at position 4, above the tab-kind defaults,
so a Gmail Essential dozes (and keeps notifying) instead of freezing. Anything you set yourself on
the tab, in a rule, or on its folder still wins. (Open question Q2.)

**Some tabs never sleep, whatever their level**, for as long as the reason lasts: the tab you're
looking at, the panes of a visible Split View, a tab in Picture-in-Picture or the Peek window, a tab
playing sound (`exempt_audio`, unchanged), a tab using the camera, microphone or location, a tab that
is still loading, Ravel's own pages, and a tab an assistant is working in. These are "kept awake"
reasons, not levels, and the hover meter says which one applies.

**Unloading waits when it would lose something.** An automatic unload is skipped, and the tab simply
stays frozen, when Ladybird reports a discard blocker for it: text you typed into a rich editor
(`UserEdits`), an unanswered permission prompt, sound in the last minute, and the others in
`DiscardBlockers.h`. Ravel tries again on the next sweep. Choosing "Unload tab" yourself always works.

**Under memory pressure** Ravel may unload *Unload after…* tabs early, oldest first, but only after
they've been hidden for at least 10 minutes and only when the whole system is really short of memory
(§6, step 2). Always awake, Doze and Freeze tabs are never unloaded for pressure (open question Q1).

---

## 2. UI surfaces

### 2.0 Shared vocabulary and glyphs

| State word (what the tab is doing now) | Lucide glyph | Glyph color |
|---|---|---|
| Awake | `sun` (exists) | `Theme.textTertiary` |
| Dozing | `moon` (new) | `Theme.textTertiary` |
| Frozen | `snowflake` (new) | `Theme.tabFrozenDot` (#7DCFFF) at α0.85 |
| Unloaded | `power` (new) | `Theme.textTertiary` |

Level names in menus are the level names from §1: **Always awake, Doze, Freeze, Unload after**. State
words are **Awake, Dozing, Frozen, Unloaded**. The current UI word "Paused" (hover pill, "Pause Tab"
menu item, Settings status line) becomes **Frozen / Freeze** everywhere, so there is one word for one
thing (open question Q7). New glyphs `moon`, `snowflake`, `power`, `gauge`, `file-code` and `bell`
are added to `shell/qml/icons/wonder/` from Lucide (ISC), with entries in `WonderPaths.js` and
`test_wonder_icons.cpp`.

New theme tokens (added to `Theme.qml`):

```qml
// ---- RAV-48 sleep levels ----
readonly property color sleepFrozenTone: withA(tabFrozenDot, 0.85)
readonly property int   sleepGlyph: 10                       // meter glyph
readonly property int   hoverMeterH: 14
readonly property int   hoverMeterGap: 6                     // tiles → meter
readonly property int   menuChipH: 22
readonly property int   menuChipRadius: 6
readonly property int   menuChipGap: 4
readonly property int   menuChipPadX: 8
readonly property color menuChipFill: inkA(0.06)
readonly property color menuChipFillHover: inkA(0.10)
readonly property color menuChipSelFill: withA(workspaceAccent, 0.18)
readonly property color menuChipSelStroke: withA(workspaceAccent, 0.45)
readonly property int   perfRowH: pick(36, 40, 44)
readonly property int   perfStatH: pick(56, 64, 68)
readonly property string fontMono: RavelConfig.monoFontFamily  // "JetBrains Mono" → "monospace"
```

New motion tokens (added to `Motion.qml`, all motion-scaled):

```qml
readonly property int meterIn: ms(140)      // = quick
readonly property int meterDelay: ms(40)    // after the card starts its 180 ms entrance
readonly property int meterSwap: ms(90)     // = fast, number/state cross-fade
readonly property int chipSelect: ms(140)   // chip fill change
```

Selecting a level anywhere closes its menu after `Motion.tileConfirm` (160 ms), long enough to see the
check mark pop (`Motion.iconPop` 280 ms, `popCurve`), exactly like the hover card's quick-action tiles
(`finishTileAction`).

### 2.1 New `PopoverCard` row types

All menus are the existing `PopoverCard` (popover `#262627` α0.94, 1 px `ink α0.12` stroke, radius
`Theme.radiusControl` 10, padding 4, row spacing 2, rows 28 tall with `radiusRow − 2` = 6 hover
pills, labels 12/500 at x = 10 or x = 32 after a 16 px icon). Entry and exit motion is unchanged:
`Motion.quick` 140 ms opacity 0→1 and scale 0.96→1 (`easeOut`), exit `Motion.fast` 90 ms to 0 and
0.98 (`easeIn`). Submenus open after a 120 ms hover dwell and close after 220 ms. This design adds
five small row features to `PopoverCard.qml`:

| Feature | Model field | Look |
|---|---|---|
| **Detail before chevron** | `detail: "Unload 30m"` on a row with `submenu` | 11/400 `textTertiary`, right-aligned, 6 px left of the chevron. Truncates first. |
| **Inherited marker** | `inherited: true` | In the check slot: a 6 px ring, 1.5 px stroke, `textTertiary`. It means "this is what applies, but it comes from somewhere else". It never shows on the same row as a check. |
| **Right-side hint** | existing `shortcut` field | Reused for "Freeze · Essentials" style source hints (11/400 `textTertiary`). |
| **Chips row** | `chips: [{id, label, checked, inherited}]` | 30 tall (like the swatch row). Chips are `menuChipH` 22 tall, radius 6, padding 0 8, 11/500, gap 4, starting at x = 32. Idle `menuChipFill` + `textSecondary`; hover `menuChipFillHover` (50 ms in / 200 ms out); selected `menuChipSelFill`, 1 px `menuChipSelStroke`, text `workspaceAccent`; inherited: 1 px `ink α0.22` stroke, no fill. Fill changes use `Motion.chipSelect` 140 ms `easeOut`. |
| **Inline duration field** | `input: { placeholder, validator }` | Replaces the chips row in place (same 30 px height; the chips cross-fade out and the field in over `Motion.fast` 90 ms). Field 22 tall, radius 6, `menuChipFill`, 1 px `accent α0.55` focus stroke, 12/400 text. Placeholder "e.g. 45m, 3h, 1d". Enter applies, Esc returns to the chips. Invalid input turns the stroke `Theme.danger` and shows "1 min – 7 days" as the right hint. |
| **Caption row** | `caption: "2 tabs have their own level"` | 22 tall, not interactive, 11/400 `textTertiary`, x = 10. |

### 2.2 Tab right-click menu

Mockup: `rav-48/tab-menu.png`. Changes to `SidebarList.qml` `openTabContextMenuFor()`:

- **Remove** the top-level "Pause Tab" / "Resume Tab" items (lines 991–997). They move into the
  submenu as "Sleep now" / "Wake now".
- **Add** one row, just above "Unload tab": icon `moon`, label **Sleep**, `detail` = the effective
  level in short form ("Always awake", "Doze", "Freeze", "Unload 30m"), submenu below.
- Hidden for Ravel's own pages (`ravel://`), stacks, and in Organizer mode, the same as "Unload tab".
- "Unload tab" and "Close tab" stay as they are.

**Sleep submenu (tab)**, about 280 px wide:

```
 Sleep level                                     ← header 22
 Use default                 Unload 30m · Today ✓  ← check = no override on this tab
 ───────────────────────────────────────────────
 ☀ Always awake
 ☾ Doze
 ❄ Freeze
 ⏻ Unload after                               ○  ← inherited marker (the effective level)
    [15m] [30m] [1h] [2h] [4h] [ … ]              ← chips; 30m shown "inherited"
 ───────────────────────────────────────────────
 Sleep now                                         ← "Wake now" when Dozing/Frozen
```

Rules:

- **Exactly one check.** If the tab has no override, "Use default" has the check, its right hint says
  what the default resolves to and *where it comes from* ("Freeze · Essentials", "Doze ·
  notifications", "Unload 2h · Work folder", "Doze · rules.toml line 12", "Unload 30m · Today"), and
  the effective level row and chip carry the inherited marker. If the tab has an override, that level
  has the check and "Use default" is unchecked.
- Clicking **Unload after** itself picks the highlighted chip (the inherited one, else 30m). Clicking
  a chip sets "Unload after <chip>". `…` swaps the chips for the inline duration field.
- **Sleep now** applies the level's deepest state at once: Doze → doze + one memory squeeze;
  Freeze → freeze + compress; Unload → unload (with smart resume). Disabled with the hint "Always
  awake" for that level, and disabled while a "kept awake" reason applies (hint "Playing sound",
  etc.).
- **Wake now** thaws a dozing or frozen tab in the background without switching to it.

### 2.3 Folder menu

Mockup: `rav-48/folder-menu.png`. In `openGroupContextMenu()`, add after "Pin group" / "Unpin group":
icon `moon`, **Sleep**, `detail` = the folder's effective level. Submenu:

```
 Tabs in this folder                               ← header
 Use default                   Unload 2h · Pinned ✓
 ─────
 ☀ Always awake / ☾ Doze / ❄ Freeze / ⏻ Unload after + chips   (same as the tab submenu)
 ─────
 Sleep 6 tabs now                                  ← hidden tabs in this folder, each by its own level
 2 tabs have their own level                       ← caption row, only when > 0
```

The folder level is stored with the folder in `session.json` (not `config.toml`), so it follows the
folder through renames, moves between Spaces and restarts. Folder tile grids (RAV-43) use the same
menu.

### 2.4 Essentials menu (and Essentials as a group)

Mockup: `rav-48/essentials-menu.png`. Essentials have no group surface today, so the Essential tile
menu (`EssentialsGrid.qml` `openTileContextMenu()`) gets **two** submenu rows after "Move to Space":

```
 Remove from Essentials
 Move to Space                                   ›
 ─────
 ☾ Sleep                                Doze     ›   ← this Essential (same submenu as §2.2)
   Sleep: all Essentials                Freeze   ›   ← the Essentials group level
 ─────
 Close tab
```

The **all Essentials** submenu has the header "All Essentials", the same level rows and chips, "Use
default · Ravel default", and a caption that explains the automatic exceptions, for example "Gmail and
Discord doze for notifications". It ends with **Sleep hidden Essentials now**.

A **stacked** Essential (RAV-4 §3) shows only "Sleep: all Essentials"; per-tab levels for tabs
inside a stack are set from the stack picker rows' right-click menu (same as §2.2).

The **Today menu** (the `⌄` on the New Tab row) gets the same treatment for Today tabs as a group:
**Sleep: Today tabs** with `detail` "Unload 30m", placed under "Archive after". Pinned tabs that are
not in a folder have no group menu; their group level is set in Settings → Performance.

### 2.5 Hover pop-out: the memory meter

Mockup: `rav-48/hover-meter.png` (Awake, Dozing, Frozen and Unloaded side by side).

**Layout** (`TabHoverPopover.qml`). The meter is one quiet line under the three quick-action tiles.

```
┌──────────────────────────────── 260 (tabHoverCardW) ┐
│ 8                                                  │
│ [fav16] 7 Title, 13/600, fades                     │  y 8, 18 tall
│          youtube.com · Playing          11/400     │  y 28, 15 tall
│ 8                                                  │
│ [ Pin ] [ Essential ] [ Split ]   hoverTileH 44    │
│ 6  (hoverMeterGap)                                 │
│  ❄  5 MB · Frozen              Unloads in 1 h 12 m │  hoverMeterH 14
│ 8                                                  │
└────────────────────────────────────────────────────┘
```

- Card height: `hoverCardPad × 2 + 35 + 8 + hoverTileH + hoverMeterGap + hoverMeterH` = **123**
  (was 103). The header doesn't move, so `titleCenterOffset` and the row-centred placement in
  `PopoutGeometry.tabHoverRect` stay right.
- The tiles' `anchors.bottomMargin` becomes `hoverCardPad + hoverMeterH + hoverMeterGap`.
- **Glyph:** `sleepGlyph` 10 px, centred on the favicon column (x = 3 inside the content box), state
  color from §2.0.
- **Left text** starts at x = 23 (the title's x): the number in **11/500 `textSecondary`** with
  tabular figures (`font.features: { "tnum": 1 }`), then " · Frozen" in **11/400 `textTertiary`**.
- **Right text**, right-aligned, 11/400 `textTertiary`, `FadeText` if it runs out of room. It says what
  happens next:

| Situation | Left | Right |
|---|---|---|
| Active or visible tab | `186 MB · Awake` | the level: `Unload after 30 min` / `Doze when hidden` / `Never sleeps` |
| Hidden, inside the 2-minute grace | `186 MB · Awake` | `Freezes in 2 min` (or `Dozes in …`) |
| Hidden, kept awake | `186 MB · Awake` | `Kept awake: playing sound` (camera, location, loading, assistant…) |
| Dozing | `38 MB · Dozing` | `Notifications on` (auto-doze) / `Never unloads` |
| Frozen, will unload | `5 MB · Frozen` | `Unloads in 24 min` |
| Frozen, unload is waiting | `5 MB · Frozen` | `Kept loaded: unsaved text` (from the blocker) |
| Frozen, never unloads | `5 MB · Frozen` | `Never unloads` |
| Unloaded | `0 MB · Unloaded` | `Resumes at 12:41` (video saved) / `Your spot is saved` / nothing |

Times round to whole minutes ("in 1 min" below 90 s, then "in 2 min", "in 1 h 12 m"). They never tick
seconds, so the text changes at most once a minute.

- **The status pills lose "Paused" and "Unloaded".** The subtitle keeps the domain, Muted/Playing and
  "Archives in …"; the lifecycle state now lives only in the meter.
- **What the number means:** see §2.8. It is never RSS.

**Motion.**

| Moment | What moves | Duration / curve |
|---|---|---|
| Card opens | The card's existing entrance (opacity, scale 0.97→1, x −6→0), `Motion.popoutIn` 180 ms `emilEaseOut` | unchanged |
| Meter appears | `OpacityAnimator` 0→1 on the meter row after a `PauseAnimation` of `Motion.meterDelay` 40 ms, inside the same enter `Transition` | `Motion.meterIn` 140 ms `emilEaseOut` |
| First sample still loading | The row shows the glyph and state word only; the number fades in when it arrives (usually under 50 ms) | `Motion.meterSwap` 90 ms |
| Number or state changes while open | Old text fades out and new text fades in (two `OpacityAnimator`s); the glyph also scales 0.85→1 with `popCurve` when the *state* changes | `Motion.meterSwap` 90 ms; glyph `Motion.iconPop` 280 ms |
| Card glides to another tab (RAV-40 retarget) | The meter content cross-fades; the row height never changes | `Motion.meterSwap` 90 ms |
| Card closes | Part of the card's exit, no separate animation | `Motion.popoutOut` 120 ms |
| Reduced motion | Everything instant | — |

Everything is an Animator on the render thread. The text uses no layer and no per-frame relayout
(spec §5.3). Samples arrive at most every 2 s while the card is open (§2.8).

### 2.6 Settings → Performance

Mockup: `rav-48/settings-performance.png`. A new rail category, **Performance** (glyph `gauge`),
placed right after "Tabs & Folders". Title **Performance**, subtitle *"How tabs sleep to save memory
and battery. Memory here is what tabs really use, not the inflated total some tools show."*

The **Memory & Power** card moves out of Settings → Tabs & Folders. Its place there becomes one
clickable row: "Sleep and memory settings moved to **Performance** →".

**Card 1: summary (no group label).** Four stat tiles in one row inside one `SettingsCard`, each
`perfStatH` 64 tall, separated by 1 px `settingsRowDivider` lines. Value 18/600 `textPrimary`
tabular, label 11/400 `textTertiary` under it:

| Tile | Value | Label |
|---|---|---|
| 1 | `547 MB` | Tabs in memory |
| 2 | `412 MB` | Compressed (≈ 126 MB of RAM) |
| 3 | `318 MB` | Ravel & shared helpers |
| 4 | `16 of 19` | Tabs sleeping (dozing, frozen or unloaded) |

On the right of the group label row: a small secondary button **Sleep hidden tabs now** (24 tall,
radius 6, `fillMuted`, 11/500 `textSecondary`, hover `fillStrong`), which applies every hidden tab's
own level at once.

**Card 2: "Defaults".** Standard `SettingsRow`s (title 13/500, subtitle 12/400 `textSecondary`) with
`SettingsDropdown`s (30 tall):

| Row | Subtitle | Control |
|---|---|---|
| Essentials | "Your always-there sites." | Freeze ▾ |
| Pinned tabs & folders | "Folders can override this from their menu." | Unload after 2 hours ▾ |
| Today tabs | "Everything else." | Unload after 30 minutes ▾ |
| Doze sites that send notifications | "Gmail, Discord and other sites you allowed to notify you keep running." | toggle (on) |
| Start sleeping after | "How long a tab must be hidden before it dozes or freezes." | 2 minutes ▾ |
| Free memory when the system runs low | "Unloads idle 'Unload after' tabs early, never Doze or Freeze tabs." | toggle (on) |
| Keep tabs playing sound awake | | toggle (on) |

The dropdowns list the four levels; "Unload after" expands to 15 min, 30 min, 1 hour, 2 hours,
4 hours and "Custom…" (opens a 22-tall inline duration field, as in §2.1). These rows write
`config.toml` (§3.2).

**Card 3: "Tabs".** Group label **Tabs**, with a `SettingsSegmented` filter on the right of the label
row: **All · Awake · Sleeping**. Then a table, sorted by memory (largest first):

```
| fav Title (13/500, FadeText)        | Level (12/400)          | State      | Memory  |  [Sleep] |
|                                     | Freeze · Essentials     | ❄ Frozen   |   5 MB  |          |
```

- Row height `perfRowH` 40, 1 px `settingsRowDivider` between rows, row hover `settingsRowHover`.
- Columns at the 680 px content width: title flexible (≥ 220), level 168, state 92, memory 72
  right-aligned tabular, action 64.
- Level text: the level in `textPrimary`, then " · source" in `textTertiary` (same source words as the
  menus). Clicking it opens the same submenu as the tab menu, anchored to the cell.
- Memory: 12/500 tabular; compressed memory, when there is any, shows on hover as a tooltip
  "+ 210 MB compressed (≈ 64 MB of RAM)".
- Action: a 24-tall ghost button, **Sleep** for awake rows, **Wake** for dozing or frozen rows, nothing
  for unloaded rows. Hover `fillButtonHover`. Disabled with a tooltip for "kept awake" rows.
- Rows are grouped by Space with a 22 px Space header (Space dot 8 px in its accent + name 11/600
  `textTertiary`) when there is more than one Space.
- Under the tab rows, three quieter rows (`textSecondary`, no action) account for memory that isn't a
  tab: **Shared helpers** (GPU, network, media, image processes), **Spare page process** (the one
  upstream keeps ready), and **Ravel itself** (the shell). The last line is **Total**, 12/600,
  separated by a 1 px `stroke`.
- The table refreshes every 2 s while the page is visible. Numbers cross-fade (`Motion.meterSwap`);
  rows never re-sort under the pointer. Re-sorting waits until the pointer leaves the table, then
  rows glide to their new places (`displaced` y, `Motion.base` 200 ms `easeOut`).

**Footer caption** (11/400 `textTertiary`): *"Memory is private memory, counted once. Shared
libraries and pages shared by several tabs are split between them. `ravel status` shows the same
numbers."*

### 2.7 Settings → Rules

Mockup: `rav-48/settings-rules.png`. A new rail category, **Rules** (glyph `file-code`), placed after
Automation. Title **Rules**, subtitle *"Site rules live in one file you edit yourself. Ravel reloads
it every time you save."* The page is **read-only**: there is no per-site rules editor, on purpose.

1. **File card.** One row: the path `~/.config/ravel/rules.toml` in `fontMono` 12/400 `textPrimary`,
   and under it "12 rules · reloaded at 14:02" (11/400 `textTertiary`, with a 6 px status dot: green
   `#9ECE6A` when clean, `settingsWarningTone` with problems, `danger` when the file can't be read).
   On the right: **Open in editor** (primary: `settingsInfoFill`, 1 px `settingsInfoStroke`,
   12/500 `workspaceAccent`, 28 tall, radius 7) and a quiet **Copy path** icon button. "Open in editor"
   runs `[rules] editor` if set (with `{file}` and `{line}`), otherwise `xdg-open` on the file. If
   files exist in `rules.d/`, each one gets its own row below.
2. **Problems banner** (only when there are problems): the existing `SettingsBanner` warning variant.
   Title "2 problems. Ravel skipped those lines; everything else works." Then one line per problem in
   11/400: `line 18 · unknown key "sleeep" in rule "Chat apps", skipped. Did you mean "sleep"?` Each
   line is a link that opens the editor at that line. A TOML syntax error uses the **danger** variant:
   "rules.toml can't be read (line 31, column 9: expected `=`). Ravel is still using your last good
   rules from 13:58."
3. **"Rules" card.** One row per rule, in file order:
   - Left: the rule's `name`, or "Rule 4" (13/500), and under it the match summary as small chips
     (`*.slack.com`, `folder: Shopping`, `kind: pinned`; 11/400, `fillMuted`, radius 5, 18 tall).
   - Right: the action summary ("Sleep: Doze", "Sleep: Unload after 15 min") in 12/400 `textSecondary`,
     plus how many open tabs it currently decides, "3 tabs" in `textTertiary`.
   - A rule that uses a *later* action (`open_in_space`, `rewrite`, `download_to`, `run`) shows the
     action with a small **Later** tag (`fillMuted`, 10/600 `textTertiary`, radius 4) and the row at
     α0.6. It is checked now but not applied yet.
   - A rule that can never win (an earlier rule with the same or a wider match sets the same action)
     shows "Never applies: rule 2 wins" in `settingsWarningTone`. This is best-effort detection
     (identical match keys, or a wildcard host that covers it).
   - Clicking a row opens the editor at the rule's line.
4. **"Test a link" card.** One text field ("Paste a link to see which rules apply"), and under it the
   result: `Sleep → Doze (rule "Chat apps", line 7)`, `Open in Space → Work (later)`. It uses the same
   resolver as the browser and the CLI's `ravel rules test`.
5. **Empty state** (no file): a muted card that says "No rules yet." and a button **Create rules.toml**,
   which writes the commented starter template (§4.8) and opens it in the editor.

### 2.8 What the memory number means

The investigation showed that adding up RSS overstates Ravel about 2× (3.3 GB of `RssFile` was really
≤ 0.17 GB of shared library pages). So the meter never shows RSS.

**The number in the meter and the Performance table is a tab's private memory, split fairly:**

```
tab memory = Σ over the tab's processes P of  (Private_Clean + Private_Dirty)(P) / k(P)
```

- The tab's processes are every page process that hosts one of its pages (main renderer plus its
  cross-site iframe renderers, from `for_each_hosting_page`, the same set fix #2 freezes), plus the
  per-renderer helpers they own (audio, camera, media, video, WebRTC).
- `k(P)` is the number of tabs with pages in P (same-site tabs and shared iframe renderers are split,
  so the rows add up to the real total and nothing is counted twice).
- Values come from `/proc/<pid>/smaps_rollup`, which the shell can read because it is the parent
  (the agent sandbox couldn't; the browser can).
- **Compressed** memory is `SwapPss` the same way, shown separately on the Performance page with its
  real RAM cost estimated from the zram ratio (`/sys/block/zram*/mm_stat`: `orig_data_size /
  compr_data_size`). If swap is on disk, the label says "on disk" instead.
- Per-site network and image helpers, the GPU process, the spare renderer and the shell go in the
  non-tab rows on the Performance page, never in a tab's number.
- Unloaded tabs are 0 MB, because their processes are gone.

**Why not `memory.current` of the tab's cgroup?** Scopes belong to renderer processes, not tabs
(§3.1, "Where a tab's memory is charged"), and a process that hosts pages of two tabs can live in only
one cgroup, so it can't be the number for every tab. It also includes page cache and kernel memory charged on first touch, so it jumps around
in ways that don't match what the tab owns. It stays useful as a cross-check: `ravel status
--verbose` prints it next to the private number for scoped tabs.

**Cost.** One `smaps_rollup` read walks a process's memory map (roughly 0.2–2 ms each). Ravel reads
them on a worker thread, only while the hover card or the Performance page is visible, at most every
2 s, and caches results for 2 s. Nothing is sampled when no one is looking.

### 2.9 Sidebar indicators

Mockup: `rav-48/sidebar-indicators.png`. Erik's minimal-chrome rule: **show nothing at rest.**

- **Recommended (A):** nothing new. Unloaded tabs keep today's quiet look (favicon at α0.55 and the
  title in `textSecondary`), because that one matters: clicking reloads. The existing 5 px frost dot
  on frozen rows is **removed by default**. With levels on, almost every hidden tab will be frozen, so
  the dot would sit on nearly every row and mean nothing; waking takes under 5 ms, so the difference
  is invisible anyway. Dozing and Always awake show nothing.
- **(B)** Keep the 5 px frost dot for frozen tabs (today's behaviour), as an option:
  `[sidebar] sleep_indicator = "dot"`.
- **(C)** Show the dot only while the pointer is over the sidebar (fades in over `Motion.quick`).

All three keep the hover meter as the one place that explains a tab's state. (Open question Q3.)

---

## 3. Engine behaviour

### 3.1 States per level

```
               hidden ≥ freeze_after (2m)              hidden ≥ unload_after
  Awake ──────────────────────────────────▶ Frozen ──────────────────────────▶ Unloaded
    │  (Freeze, Unload after)                 │  +60 s & not woken in 5 min:      (smart resume
    │                                         │  memory.reclaim (compress)         saved first)
    │  (Doze)                                 │
    └──────────────────────────────────▶ Dozing: scope + cpu.weight 25 + periodic memory.reclaim
  any state ── shown / activated / kept-awake reason ──▶ Awake (Unloaded → reload + resume)
```

- **Always awake:** never leaves Awake. Not even PSI touches it, nor automation: `ravel sleep-tab`
  on such a tab answers `denied: always_awake`.
- **Doze** (fix #4's tools, used on a running tab):
  - When the tab has been hidden for `freeze_after`, Ravel sets `cpu.weight = 25` (the default is
    100) on the scopes of its renderers (each renderer has its own scope from the moment it starts;
    see "Where a tab's memory is charged" below), **without freezing** them. That's a priority, not a cap: the tab still gets all the
    CPU it wants when nothing else needs it, so calls and sockets keep working.
  - **Memory squeeze:** 2 minutes after dozing starts, and then every 10 minutes, Ravel writes to the
    scope's `memory.reclaim` half of the scope's anonymous memory. It then watches
    `memory.stat: workingset_refault_anon`. If more than 25% of what it pushed out came straight back,
    it doubles the interval (up to 40 min) and halves the next amount. If less than 5% came back, it
    keeps going. This tunes itself to each site's working set.
  - **Why `memory.reclaim` and not periodic thaw:** Ladybird has no Push API service at this pin
    (there is no `PushManager` in LibWeb), so a site's notifications only arrive through its live page:
    WebSockets and polling. A tab that is frozen and thawed in bursts misses heartbeats (Discord's
    gateway expects one about every 41 s), the server drops it, and each thaw turns into a reconnect
    and re-sync that costs *more* CPU and network than just staying awake. Notifications would also
    be late by up to the thaw interval. `memory.reclaim` keeps the page running, pages its small
    working set back on demand, and the kernel already does this slowly on its own (idle renderers in
    the investigation had 0–5 MB private memory and 11–82 MB in zram). Doze just does it on purpose,
    sooner, and for heavy tabs too.
- **Freeze:** at `freeze_after`, freeze every process of the tab (fix #2). 60 s later, if the tab is
  still frozen and wasn't woken in the last 5 minutes, write the scope's `memory.current` to
  `memory.reclaim` (fix #4). Frozen tasks don't need to run for this. While it stays frozen, it
  is compressed again every 10 minutes if at least 4 MB is charged to its scopes again (cloud soak:
  memory swapped back in is charged to the frozen scope, 0 → 170-211 MB within 10-15 minutes). Expected wake cost: under 5 ms
  to thaw, plus 50–300 ms of page-ins spread over the first seconds for a 100–250 MB tab.
- **Where a tab's memory is charged (cloud soak fix):** one scope per renderer process, from the
  moment it starts, never moved. See "What cgroup v2 allows" below for why.
  - Ladybird tells the shell about every process it starts (`ProcessManager::on_process_added`,
    public LibWebView API, called right after the spawn). The shell puts each renderer (WebContent)
    straight into its own transient systemd scope, `ravel-tab-process-<shell>-<n>.scope`, before it
    loads anything, spare renderers included. All the memory the renderer ever allocates is charged
    there.
  - A process is never moved to another scope afterwards. Tabs come and go around it: a renderer
    shared by two same-site tabs stays in its one scope while either tab sleeps or wakes.
  - A tab's sleep acts on the scopes of its processes. A scope freezes only when every tab with
    pages in it is due to freeze; it dozes (`cpu.weight` 25) only when every such tab dozes;
    `memory.reclaim` for a tab goes to the scopes of its sleeping processes, split by their size.
  - A renderer's media decoding process (`.ladybird-media`, one per renderer, 80-100 MB; its
    `owner_child_id` names the renderer) joins the renderer's own scope when it starts, and is in
    the renderer's tabs' process sets. So it is frozen, dozed and compressed exactly when the
    renderer is, counts in the tab's memory, and can never be frozen while its renderer runs (the
    shell asks it things synchronously on the renderer's behalf). Its hardware video decoder
    (`.ladybird-video`, one per media process, also owned by the renderer) does the same: only its
    media process ever asks it anything. Shared helpers (network, image, GPU) stay in the shell's
    cgroup, and so does the per-renderer audio process (`.ladybird-audio`): the shell asks it
    things synchronously at any time (a site's microphone permission changing), which a frozen
    process would never answer.
  - Each scope carries the tabs it serves (comma-separated tab ids) in the extended attribute
    `user.ravel.tabs` on its cgroup directory, for tools such as `scripts/soak/`. It is updated as
    tabs come and go; `?` while unknown.
  - An empty scope (its process exited) is stopped by the next reconcile pass.
  - Every `memory.reclaim` write runs on one worker thread, never the GUI thread, and a sweep starts
    at most one compress or squeeze.
- **What cgroup v2 allows (and why scopes belong to processes):**
  - A page is charged to the memory cgroup of the process that first touched it. Moving the process
    later does not move the charge: cgroup v1 had `memory.move_charge_at_immigrate`, cgroup v2 has
    no equivalent. Charges stay with the old cgroup until the page is freed.
  - `memory.reclaim` (Linux 5.19+) and `memory.current` only reach the pages charged to that cgroup
    (and its children). Pages a process left behind in another cgroup are out of reach.
  - Swapped-out pages that come back in are charged to the cgroup that owned them when they were
    swapped out, if it still exists, not to the process's current one.
  - `cgroup.freeze` freezes whatever processes are in the cgroup now, wherever their memory is
    charged.
  - `process_madvise(MADV_PAGEOUT)` works wherever memory is charged, but needs `CAP_SYS_NICE` over
    the target, so Ravel can't use it.
  - So the only way to have all of a renderer's memory where freezing and compressing reach it is to
    put the renderer in its scope before it allocates, and never move it. The old design (one scope
    per tab, renderers moved in at sleep time or moved between tabs' scopes) left 70-260 MB of a
    frozen tab's renderer charged elsewhere in the cloud soak: the scope that was frozen and
    compressed held almost none of it.
  - Direct placement closes the gap between a renderer's spawn and its scope. Placing through
    systemd (StartTransientUnit) takes a D-Bus round trip, and what the renderer touched meanwhile
    stayed in the shell's cgroup: 1-13 MB per renderer on a desktop, 15-26 MB on the busy cloud
    builder. Now the shell keeps four scopes ready, each held by a placeholder process, and moves a new
    renderer into one by writing its pid to the scope's `cgroup.procs` inside `on_process_added`,
    microseconds after the spawn: 0.3-1 MB is left outside (up to about 6 MB when the shell is
    descheduled right after the spawn). A media helper joins its renderer's scope the same way.
    - The placeholder shares the shell's memory and file table (`clone(CLONE_VM | CLONE_FILES)`), so
      it costs no memory, holds no socket open and causes no copy-on-write. It blocks every signal,
      dies with the shell (`PR_SET_PDEATHSIG`) and is killed once its renderer is inside. It is
      named `ravel-scopehold`, and everything that adds up memory leaves it out: the tab meter
      (`TabMemorySampler`, by the freezer's placeholder pids and, on the real `/proc`, by
      `kcmp(KCMP_VM)` against the shell), `ravel status` and the soak scripts (by name or `kcmp`).
      Counted as a child, each placeholder would add the shell's whole private memory again.
    - The kernel lets us move a process between two cgroups only if we may write `cgroup.procs` of
      their common parent. A shell in a login session's scope (an SSH or TTY login, Hyprland started
      without a session manager) shares only root-owned `user-<uid>.slice` with its tab scopes, so it
      first moves itself into `ravel-shell-<pid>.scope` under the user manager, as
      `systemd-run --user --scope` does. If any step is refused, the shell says so once and places
      through systemd as before.
    - **The helper launcher.** Microseconds were not enough on the cloud builder (Debian 12,
      Linux 6.1, 4 busy vCPUs): a renderer had touched 16-21 MB before the shell's write landed,
      71-79 MB over 4b's five renderers, against 0.4-2 MB per renderer on the desktop (Linux 6.18).
      So the renderer, media and video helpers no longer run their own code before they are placed.
      Ladybird looks for its helpers in the libexec directory the shell hands
      `WebView::Application` (public API, no engine patch). At start the shell makes
      `$XDG_RUNTIME_DIR/ravel/helpers-<pid>/`, a copy of the engine's prefix made of symlinks, whose
      `libexec/ladybird-render`, `ladybird-media` and `ladybird-video` point to
      `ravel-helper-launcher` (`shell/tools/ravel-helper-launcher.c`, plain C, about 250 KB
      resident) and everything else to the real files. The launcher runs as the helper's pid,
      waits until `/proc/self/cgroup` names a `ravel-tab-process-*` scope (at most 250 ms), then
      executes the real helper from `helpers-<pid>/real-libexec/`. Every page the helper ever
      touches is charged to its scope.
      - **The helper always matches the shell.** Ladybird pins its helpers by file descriptor, so
        an in-place upgrade (a distro package or a tarball, not Nix) can't start new helpers for an
        old shell. Executing a path would undo that, so the shell opens each real helper once at
        start (`O_PATH`) and `real-libexec/<name>` points to `/proc/<shell pid>/fd/<n>`: the launcher
        executes the file the shell started with, even after it was replaced on disk
        (`testHelperLauncherPinsWaitsAndCleansUp` swaps it and checks). Only if that fails does it
        fall back to `real-path/<name>`, the real directory, and say so on stderr.
      - **No waiting for nothing.** A process the shell won't place (a worker's media helper, or
        any process whose placement wasn't asked for) gets `go/<pid>`, and the launcher stops
        waiting at once; the file is removed 10 s later.
      - Ladybird gives helpers only an allowlisted environment, so the launcher learns everything
        from its own path: the real helper from `real-libexec`, and whether to wait from
        `wait-for-placement`, a file present only while the shell places processes directly. When
        direct placement is off or given up, the launcher runs the helper at once.
      - The directory is removed at exit; a shell that is gone leaves its directory to the next
        shell, which removes it. A shell holds an `flock` on `helpers-<pid>/lock` while it runs, so
        "gone" means the lock is free (a reused pid can't keep a stale directory). Removal never
        follows a symlink: only directories this user owns are entered, and the symlinks in them
        are removed, not what they point to. `RAVEL_NO_HELPER_LAUNCHER=1` turns the launcher off. The package
        installs it in `lib/ravel/`, out of reach of the Qt wrapper hook, so the helpers never see
        the shell's Qt environment.
      - The AudioServer, the network, image and GPU helpers run directly, as before: they stay in
        the shell's cgroup.
    - The shell records each process's RssAnon when its placement is confirmed
      (`CgroupFreezer::rssAnonAtPlacementKb`; with the launcher about 230 KB). `--verify-lifecycle`
      4b reports the kernel, the total charged outside the renderers' scopes, how many processes
      were placed directly, and whether the launcher is on. It checks each scope: the RssAnon of
      the processes in it (placeholders left out) minus the scope's own `anon` is what they left
      charged elsewhere. A directly placed process may leave at most 1 MB and must have held at most
      1 MB when it was placed; a process placed through systemd may leave nothing. So 4b fails
      without the launcher on any kernel: on the desktop (Linux 6.18) with
      `RAVEL_NO_HELPER_LAUNCHER=1`, renderers held 1148-1460 KB when placed and 4b failed with
      5204 KB outside; with the launcher it reports 0 KB across 5 processes.
  - `memory.reclaim` stops (EAGAIN) after a few passes that make little progress; on a busy machine
    one compress can fall short. The periodic re-compress of a frozen tab that is still big catches
    that; 4b compresses again (at most twice) for the same reason. Re-compress measures what
    reclaim can reach (`memory.stat` anon + file, not `memory.current`, which includes kernel
    memory reclaim can't touch) and stops after three tries in a row that left the same amount
    (within 1 MB); a new freeze starts the count again.
- **Visible guard inputs (review fix):** Ladybird reports nothing when a visible page gains a frame
  after it finished loading, or when the Peek window's page is put in an existing renderer. So the
  process sets of what the user sees (visible tabs, and every web view that isn't a tab: Peek and any
  later one) are collected fresh from upstream right before anything freezes, at every wake, and
  every 1 s while anything is frozen. A process one of them uses is thawed within that poll.
- **After a crash (review #8):** a tab frozen by a shell that crashed (or was killed) can never be
  woken again. At start-up Ravel looks in this user's `app.slice` for `ravel-tab-process-<shell>-<n>.scope`
  (and the older `ravel-tab-<shell>-<tab>.scope`) units whose shell process is gone. It thaws each one first, then stops the unit, so the renderers
  and helpers left inside exit. **Stopping kills what is inside, so the unit name is never enough
  proof:**
  - Nothing runs at all from a nested PID namespace (`/proc/self/status` `NSpid` with more than one
    field, or none). Sandboxes such as `bwrap --unshare-pid` and Flatpak share the cgroup tree and
    the user's systemd, but their PIDs mean something else there. The systemd freeze backend is off
    there too: PIDs handed to systemd would name other processes.
  - A scope with processes is stopped only if its `cgroup.procs` is readable and has no `0` entry (a
    process outside our namespace). Every process in it must also be a Ladybird helper by name
    (`ladybird-*`, `.ladybird-*`, or the older `WebContent` and similar names). Finally, no running
    Ravel shell, and not this one, may be anywhere up its real parent chain. A renderer whose shell
    is alive always has that shell as an ancestor, whatever the scope's name says.
  - Never touched: a scope whose named shell is running, a reused PID, a PID Ravel may not signal
    (EPERM), a symlink, a directory owned by another user, or anything that isn't a readable cgroup.
- **Kill switch:** with `[lifecycle] enabled = false`, nothing is placed in tab scopes, so renderers
  stay in the shell's own cgroup and under any limits set on it. Turning it off at run time
  (hot reload) stops new placements. Processes already placed stay where they are, thawed, at the
  default CPU weight.
- **A woken tab is never compressed:** a `memory.reclaim` still queued for a tab that wakes (it
  becomes visible, is thawed, or leaves its sleep level) is skipped.
- **Unload after X:** behaves like Freeze, then at X hidden (measured from when it was hidden, not from
  when it froze) it asks Ladybird to discard it (§5). If a discard blocker says no, it stays frozen
  and the meter says why. The sweep retries every 15 s.
  - **"Loading" alone never keeps a due tab loaded (cloud soak fix):** a tab frozen while its page
    was still loading would otherwise never unload (a frozen page never finishes loading; the soak's
    1.9 GB Stack Overflow tab stayed frozen for the whole hour). Ravel thaws it, stops the load and
    asks again. If it still says loading, it is frozen again and left alone for 60 s
    (`kStuckLoadingRetryMs`); if it is still loading then, and stayed hidden all along, it unloads
    anyway. Both steps are logged. Any other blocker is logged once each time the reasons change
    (`tab N is due to unload but stays loaded (...)`).
  - **Under memory pressure (PSI) the biggest tab goes first:** within each PSI tier (frozen tabs due
    to unload, then other unload-level tabs, then freeze-level tabs; in each, tabs whose unload lets
    a renderer exit before the rest), the tab whose renderers hold the most memory (RssAnon + swap)
    goes first, then the one hidden longest.
  - **Form results under memory pressure (Erik's rule):** a tab held only by `post-result` (§5.2)
    may be unloaded by memory pressure, never by the Unload-after timer. In each tier it comes after
    the other tabs of that level (unload level: after every other unload-level tab; freeze level,
    critical pressure only: after the other freeze-level tabs), biggest first. It comes back by a
    plain GET of its address, typed text comes back through smart resume, and the unload says why
    (`unloadedReason`, the palette's `unloaded_reason`, `ravel status --verbose`).

### 3.2 Config keys (`config.toml`)

Kind defaults live in `config.toml`, because Settings → Performance edits them. They use the same
`sleep` / `unload_after` keys as the rules file, so there is one vocabulary:

```toml
[lifecycle]
enabled = true
freeze_after = "2m"            # grace period before Doze or Freeze starts (unchanged)
notifications_doze = true      # sites allowed to notify you doze automatically
psi_discard = true             # free memory under pressure (only "unload" tabs, §6 step 2)
exempt_audio = true            # unchanged

[lifecycle.essentials]
sleep = "freeze"

[lifecycle.pinned]             # pinned tabs and tabs in folders
sleep = "unload"
unload_after = "2h"

[lifecycle.today]
sleep = "unload"
unload_after = "30m"
```

- `sleep` is one of `"always-awake"`, `"doze"`, `"freeze"`, `"unload"`. `unload_after` is a duration
  `<n>m|h|d`, from 1 minute to 7 days.
- **Migration:** `exempt_pinned` and `discard_after` keep being read. If `exempt_pinned = true` was
  set *explicitly*, Ravel treats it as `[lifecycle.pinned] sleep = "freeze"` and
  `[lifecycle.essentials] sleep = "freeze"` and shows a one-time Settings banner. An explicit
  `discard_after` becomes `[lifecycle.today] unload_after`. Erik's file sets neither, so he gets the
  new defaults.
- **Per-tab and per-folder levels are not in `config.toml`.** They live in `session.json` with the tab
  or folder (`"sleep": "doze"`, `"unloadAfter": "45m"`), because tabs and folders are session objects
  with session IDs.
- **Compatibility:** every reader uses the forward-compatible parser
  (`RavelConfig::from_toml_str_compat`), so a new key or table produces a warning and is skipped,
  never a failure (this is the `unknown field 'reader'` bug from the investigation's §6). Step 2 makes
  sure the CLI uses the compat parser at runtime before any new `[lifecycle.*]` table ships.

---

## 4. The rules file

One declarative file for every "when this site / folder / Space, do that" setting. It starts with
sleep levels and is designed now for link routing, URL rewrites, download folders and hooks, so we
never build two systems.

### 4.1 Location and why

- **`$XDG_CONFIG_HOME/ravel/rules.toml`** (normally `~/.config/ravel/rules.toml`), plus any
  `$XDG_CONFIG_HOME/ravel/rules.d/*.toml`, read after it in file-name order.
- **Not `[[rule]]` blocks in `config.toml`**, because:
  1. **Settings writes `config.toml`** (`ConfigTomlEditor` keeps comments and order). Rules are written
     only by the user. Keeping them in their own file means Settings never rewrites a hand-written rule
     list, and the Rules page can stay honestly read-only.
  2. **A broken rule can't break settings.** If `rules.toml` has a syntax error, only rules fall back
     to the last good copy. `config.toml` keeps loading, and the other way round.
  3. **Dotfiles and packs.** Rules are the thing people share and generate. A Nix home-manager module,
     an Omarchy or RunicOS integration pack (AGENTS.md rule 2: integrations live outside core), or a
     team can drop a file into `rules.d/` without touching the user's own file.
  4. **Hot reload stays cheap and obvious.** One watcher, one file, one "reloaded at 14:02".
- Ravel never writes `rules.toml`, except once to create the starter template when you click
  **Create rules.toml**. Symlinks are followed (home-manager links into `/nix/store`).
- `--temporary-profile`, `--smoke-test` and `RAVEL_NO_SESSION=1` runs don't read the user's rules
  unless `--rules <file>` is passed.

### 4.2 Shape

```toml
version = 1                      # optional; files without it are read as version 1

[[rule]]
name = "Chat stays reachable"    # optional; shown in Settings and in messages
host = ["slack.com", "discord.com"]
sleep = "doze"
```

A rule is a `[[rule]]` table with **match keys** (which tabs or links) and **action keys** (what to
do). Keys are flat; there are no nested match/action tables, so a rule reads in one glance.

### 4.3 Match keys

All match keys in a rule must match (AND). When a key has a list, any item may match (OR).

| Key | Value | Matches |
|---|---|---|
| `host` | string or list | The page's host. `slack.com` and `*.slack.com` both match `slack.com` and every subdomain, the same as `[fallback] domains` and context actions (`FallbackLauncher::domainMatchesPattern`). `host = "*"` matches every site. |
| `url` | string or list of globs | The full URL, normalized (lowercase scheme and host, default port removed, fragment removed). `*` matches any run of characters, including `/`. Nothing else is special (`?` is literal). Example: `"https://www.youtube.com/watch*"`. |
| `folder` | string or list | The tab's folder name, case-insensitive, or any folder above it (nested folders). `"*"` means "in any folder". |
| `space` | string or list | The tab's Space, by name (case-insensitive) or Space id. |
| `kind` | `"essential"`, `"pinned"`, `"today"`, or a list | The tab's kind. Folder tabs are `"pinned"`. |
| `download` | list of extensions or MIME types | *(later; for `download_to` and `on = "download-finished"`)* `["pdf", "application/epub+zip"]` |

A rule must have at least one match key. A rule with none is skipped with an error ("matches every
tab; add host, url, folder, space or kind, or write `host = \"*\"` if you mean everything"), so a
typo can't silently apply to every page.

Not in version 1, on purpose: regular expressions (hard to read, easy to make slow), negation
(`not_host`; ordering covers most cases, and it's the first thing to add if needed).

### 4.4 Action keys

| Key | Status | Value | What it does |
|---|---|---|---|
| `sleep` | **now** | `"always-awake"`, `"doze"`, `"freeze"`, `"unload"` | The tab's sleep level, at position 2 in the order from §1. |
| `unload_after` | **now** | duration, 1m–7d | Used with `sleep = "unload"`. If it's missing, the tab kind's time is used. With any other `sleep`, it is ignored with a warning. |
| `open_in_space` | later | Space name or id | Links matching the rule that open from outside Ravel (`xdg-open`, the Peek window, "Open in new tab" from another Space) open in that Space. |
| `rewrite` | later | URL template | Rewrites top-level navigations before the request is sent. Placeholders: `{scheme}`, `{host}`, `{path}` (with leading `/`), `{query}` (with `?` when not empty), `{fragment}`, `{url}`. |
| `download_to` | later | folder path, `~` allowed | Downloads matching `download` (or the rule's site) are saved there. |
| `run` | later | argv list | A hook command, run on the event in `on`. |
| `on` | later | `"page-loaded"`, `"tab-opened"`, `"tab-slept"`, `"tab-woke"`, `"download-finished"` | Which event fires `run`. Required with `run`. |

"Later" keys are **parsed and validated now**, shown in Settings with a **Later** tag, and not
applied. When each one ships, existing files start working without edits.

### 4.5 Order and conflicts

- **For each action key separately, the first matching rule that sets it wins**, reading
  `rules.toml` top to bottom and then each `rules.d/` file in name order. Put specific rules above
  general ones. (This is how `ssh_config` works, and it is easy to predict.)
- Different keys combine: one rule can set `sleep` and another can set `open_in_space` for the same
  tab, and both apply.
- **Why first-match and not "most specific wins":** specificity between different keys (is a `url`
  glob more specific than `folder` plus `host`?) has no answer people can guess. First-match does,
  and Settings → Rules plus `ravel rules test` show the winner and its line.
- Relative to everything else, rules sit at position 2: a level set on the tab itself beats any rule,
  and any rule beats folder, notification, kind and global defaults.

### 4.6 Validation and error reporting

The parser is forgiving by design: **unknown things warn and are skipped; nothing crashes, and
nothing blocks the rest of the file.**

| Problem | What Ravel does | Example message |
|---|---|---|
| TOML syntax error | Keeps the last good rules (in memory). At startup with no last-good copy: no rules. Danger banner, one toast. | `rules.toml line 31, column 9: expected "=". Using your last good rules from 13:58.` |
| Unknown key in a rule | Skips that key; the rest of the rule works. Suggests a close known key (edit distance ≤ 2). | `line 18: unknown key "sleeep" in rule "Chat apps", skipped. Did you mean "sleep"?` |
| Unknown top-level key or table | Skipped with a warning. | `line 2: unknown setting "verison", skipped.` |
| Bad value for an action | Skips that action key only. | `line 22: sleep = "hibernate" isn't a level. Use always-awake, doze, freeze or unload.` |
| Bad value for a match key | Skips the **whole rule** (a half-matching rule could apply too widely). | `line 9: url "https://[bad" isn't a valid pattern. Rule "Docs" skipped.` |
| No match keys | Skips the rule. | see §4.3 |
| `version` newer than Ravel knows | Reads what it understands, warns once. | `rules.toml says version 2; this Ravel knows version 1. Unknown parts are skipped.` |
| Later action | Not an error. Shown as **Later**. | — |
| Limits | Files over 256 KiB, more than 1000 rules in total, more than 64 patterns per key, or patterns over 2048 characters: the extra parts are skipped with a warning. | |

Messages are plain sentences with the line number. The same messages appear in Settings → Rules, in
`ravel rules check`, and in the journal.

### 4.7 Hot reload

- A `QFileSystemWatcher` on the file **and** its directory (editors save by writing a new file and
  renaming it), plus `rules.d/`. Changes are debounced by 250 ms, then the file is parsed and swapped
  in atomically.
- Rule results are cached per (host, folder, Space, kind) and the cache is cleared on reload.
- **Looser applies now, stricter waits.** If a reload makes a sleeping tab's level looser (for example,
  a frozen tab becomes Always awake), it wakes at once. If it makes a level stricter, the tab follows
  its normal timers. Saving the file never unloads a batch of tabs at once.
- Toasts appear only when something is wrong ("rules.toml has a problem on line 12") or newly fixed
  ("rules.toml fixed · 12 rules"). A clean save is silent; the Rules page shows "reloaded at 14:02".

### 4.8 Full example (also the starter template, with everything commented out)

```toml
# ~/.config/ravel/rules.toml
# One rule = which tabs (host, url, folder, space, kind) + what to do (sleep, …).
# For each setting, the FIRST rule that matches wins, so put specific rules first.
# Save the file and Ravel reloads it. Check it any time with:  ravel rules check
version = 1

# Chat and mail keep running so messages and notifications arrive.
[[rule]]
name = "Chat stays reachable"
host = ["slack.com", "discord.com", "app.element.io", "mail.proton.me"]
sleep = "doze"

# A video page should never lose its place, and should wake instantly.
[[rule]]
name = "YouTube watch pages"
url = "https://www.youtube.com/watch*"
sleep = "freeze"

# Shopping tabs are cheap to reload.
[[rule]]
name = "Shopping goes quickly"
folder = "Shopping"
sleep = "unload"
unload_after = "15m"

# The Grafana board on my second monitor must stay live.
[[rule]]
name = "Wall dashboard"
space = "Work"
host = "grafana.example.internal"
sleep = "always-awake"

# ---------- Later: checked now, applied when each feature ships ----------

# Slack links from other apps open in the Work Space.
[[rule]]
name = "Slack links open in Work"
host = "*.slack.com"
open_in_space = "Work"

# Prefer old Reddit.
[[rule]]
name = "Old Reddit"
url = ["https://reddit.com/*", "https://www.reddit.com/*"]
rewrite = "https://old.reddit.com{path}{query}"

# Papers go to one folder.
[[rule]]
name = "Papers"
host = "*"
download = ["pdf"]
download_to = "~/Documents/Papers"

# Tell me when a paper lands (needs [rules] allow_run = true; see Security).
[[rule]]
name = "Paper notification"
host = "*"
download = ["pdf"]
on = "download-finished"
run = ["notify-send", "Saved paper", "{file}"]
```

### 4.9 Config switches for rules (`config.toml`)

```toml
[rules]
enabled = true        # false = ignore rules.toml and rules.d entirely (a kill switch)
allow_run = false     # run hooks; ALSO needs [automation] enabled = true
editor = []           # e.g. ["code", "--goto", "{file}:{line}"]; empty = xdg-open
```

These switches live in `config.toml`, not in the rules file, so a rules file can never turn on its own
powers.

### 4.10 Security

The rules file is user configuration, but it can be dropped in by a pack and can later run commands
and move links between Spaces. So:

1. **Rules can't grant trust.** Automation trust (`Off` / `Read-Only` / `Full Control`,
   `allow_agent_auth`, `logins`) lives only in `config.toml [automation]` and is never readable or
   writable from rules. A rule can only make Ravel do *less* for a site, or route it.
2. **`run` hooks** need **all** of: `[automation] enabled = true` (the existing hard kill switch),
   `[rules] allow_run = true`, and the tab's Space trust not being `Off`. They also need:
   - **argv only, never a shell**, with placeholders expanded per argument and sanitized, reusing
     `ContextActionParser::expandArgvTemplate` (no control characters; URL placeholders must be
     http(s)).
   - **One-time approval per command**: the first time a new or changed `run` command would fire,
     Ravel asks: "rules.toml wants to run `notify-send` when downloads finish. Allow?" The approval is
     a hash of the argv, stored in `$XDG_STATE_HOME/ravel/rule-approvals.json`, never in the rules
     file, so a dropped-in file can't pre-approve itself. (Open question Q8.)
   - **Payload:** JSON on stdin with `event`, `url`, `title`, `space`, and `file` for downloads only.
     Never page content, cookies, form data or credentials.
   - **Limits:** at most 4 hooks at once, 1 per rule per 2 s, killed after 30 s, output to the journal.
   - **File ownership:** `run` rules are ignored, with a warning, from any rules file that is writable
     by group or others or owned by anyone but you or root (root covers `/nix/store`).
3. **`open_in_space`** follows the existing Move-to-Space rules: never into the Automation Space
   (an assistant's signed-in Space), and the same one-time confirmation that "Move to Space" shows for
   Sandboxed or Shared Spaces, remembered per (rule, Space) in state, not in the file.
4. **`rewrite`** is http(s) to http(s) only (never `file:`, `ravel:`, `javascript:`, `data:`), only
   for top-level GET navigations, at most once per navigation (a rewrite to the same URL does
   nothing), and never for navigations started by an assistant over the automation socket.
5. **`download_to`** must resolve, after `~` and symlinks, inside your home folder and outside hidden
   folders (no `~/.config`, `~/.local`, `~/.ssh`). It never overwrites (existing name de-duplication)
   and never marks files executable.
6. **`sleep`** has no security impact except via levels; "Always awake" on a hostile site only costs
   memory. Hard exemptions and the PSI rules still apply.

### 4.11 CLI

Both commands read files directly (no socket, so they work with automation off):

```sh
ravel rules check             # problems with line numbers; exit 0 = OK or warnings only, 1 = unreadable
ravel rules test https://app.slack.com/client --space Work --kind pinned
#   sleep          doze         rule "Chat stays reachable" (rules.toml:7)
#   open_in_space  Work         rule "Slack links open in Work" (rules.toml:37)  [later]
```

**One spec, two parsers, one test suite.** The shell (C++) parses the rules at runtime with the
existing `TomlLite` helpers extended for `[[rule]]` (the same approach as `[[action]]` files). The CLI
uses `crates/ravel-ipc/src/rules.rs`, walking a `toml::Value` by hand (not `serde` with
`deny_unknown_fields`). Both must produce identical JSON for every fixture in `tests/fixtures/rules/`
(`*.toml` → `*.expected.json`, including warnings). `TomlLite` supports a documented subset: basic and
literal strings, integers, booleans, arrays and `[[rule]]` tables. Anything else (multi-line strings,
inline tables, dotted keys) gives a clear "not supported in rules.toml" error at that line.

---

## 5. Smart resume

### 5.1 How an unload works (new flow, upstream API first)

Today Ravel discards on its own (`TabManager.cpp:2823-2873`): thaw, take a ≤250 ms JS snapshot, drop
the view. Upstream now has a full discard flow, and Ravel adopts it:

1. Thaw the tab's scope (pages must run to save their state).
2. Call `ViewImplementation::request_discard(reason)` (`Inactivity`, `MemoryPressure` or
   `UserRequest`). Each hosting page saves its session-history entry states (up to 1 s, upstream's
   `time_to_save_session_history_entry_states`).
3. Upstream calls Ravel's `did_request_discard()` (Ravel overrides `supports_discarding()` to return
   true). Ravel then:
   - runs its own capture script (`DiscardSnapshot::buildCaptureScript`, extended with media, §5.2);
   - takes `session_history_snapshot()` (back/forward list, `history.state`, Navigation API state,
     viewport scroll per entry);
   - calls `keep_state_for_discarding()`, which keeps the tab's `sessionStorage` and mute state in the
     UI process and returns an id. **If it returns nothing**, the tab became visible or a blocker
     appeared while saving: Ravel calls `did_decline_discard()`, refreezes, and the unload is skipped.
4. Drop the view, which ends the renderer (and its helpers) if nothing else uses it.

On wake: create the view, `restore_session_history_from_snapshot()`, `restore_state_of_discarded_tab(id)`,
load, then apply Ravel's form and media restore once the document is ready. When an unloaded tab is
closed, `forget_state_of_discarded_tab(id)`.

Ravel never calls the upstream `set_pinned()` (it doesn't today), so upstream's `Pinned` blocker never
overrides the user's levels.

### 5.2 What comes back and what doesn't

| Thing | Restored? | How |
|---|---|---|
| URL, back/forward history, `history.state`, Navigation API state | **Yes** | Upstream session history snapshot |
| Page scroll position (the main viewport), per history entry | **Yes** | Upstream (`viewport_scroll_position`), plus Ravel's own snapshot as a fallback |
| `sessionStorage` | **Yes** | `keep_state_for_discarding()` |
| Tab muted state | **Yes** | `keep_state_for_discarding()` |
| Text in ordinary `<input>`, `<textarea>`, `<select>`, checkboxes, radios (top document) | **Yes** | Ravel `DiscardSnapshot` (existing, ≤ 16 KiB, matched by form/field index plus id/name) |
| Passwords, card and bank numbers (`cvc`, `csc`, `iban`), one-time and verification codes (`otp`, `totp`, `mfa`, `2fa`, `verification_code`), PINs, captcha answers, short numeric code boxes (`inputmode=numeric`, `maxlength` ≤ 8), anything `autocomplete` marks sensitive | **Never saved** | `DiscardSnapshot::isSensitiveField`; one pattern shared by C++ and both page scripts |
| Video and audio position in the top document (`<video>`, `<audio>`, including YouTube's player) | **Yes** | New: capture `currentTime`, `paused`, `playbackRate`, `volume`, `muted` per element, by index and `currentSrc`. Restore sets `currentTime` once `readyState ≥ HAVE_METADATA`, and **never autoplays** (the tab wasn't playing, or it wouldn't have been unloaded). |
| YouTube, Vimeo and Twitch VOD position when the player script ignores `currentTime` before it's ready | **Yes** | Fallback: the restore URL gets the site's own time parameter (`&t=123s`, `#t=123`, `?t=1h2m3s`). This works even when the script restore fails. |
| Scroll position inside scrolling panels (Gmail's message list, Discord or Slack channels, code viewers) | **No** | Upstream saves only the viewport for now (its own FIXME). Most of these apps restore their own position on reload. |
| Anything inside **cross-origin iframes**: an embedded YouTube player on a blog, a payment form, a comments widget | **No** | Ravel's script can only read the top document and same-origin frames. Embedded players start from the beginning. |
| Text in rich editors (`contenteditable`: Gmail compose, Google Docs, Notion, Discord's message box) | **No** | Not a form field. This is why Ladybird's `UserEdits` blocker stops automatic unloads of such tabs: they stay frozen until you're done. |
| In-memory app state (an open dialog, a draft only in JS memory, an infinite-scroll feed past its first page, a player queue) | **No** | Gone with the process. Single-page apps that keep state in the URL, `history.state` or `sessionStorage` come back; others reload to their start screen. |
| Pages reached by submitting a form (POST) | **Not unloaded by the Unload-after timer; unloaded under memory pressure** | Reloading could submit the form again, or GET a different page. Ravel sees the POST in the tab's current history entry (blocker `post-result`); such tabs stay frozen. Under real memory pressure (Erik's rule) a tab held only by this blocker unloads after the other tabs, biggest first, and comes back by a plain GET of its address: its history isn't kept, so the POST body is never sent again. Typed text comes back as on any page. A manual unload still works (asks first, Step 4). |
| Earlier back/forward entries reached by a form POST | Come back, **loaded by address** | Upstream keeps the form body in each entry, so Back after a restore would send it again. Ravel drops those bodies from the kept history (`DiscardBridge`); Back loads the page by its address instead. |
| Files chosen in a file input (an upload not sent yet) | **Not unloaded automatically** | Chosen files can't be restored. Ravel notes the choice when the file picker returns files (blocker `file-selected`) until the page is left; the tab stays frozen. |
| `file://` pages with granted permissions | Reloaded, permissions not kept | Upstream behaviour. |

**Restart (Q4, answered (b)):** the video position and scroll position of an unloaded tab are saved
in `session.json` (an additive `"resume"` object on the tab: `{"v":2, "scrollX", "scrollY",
"media":[{"tag","index","time"}]}`; the session schema stays 1, so older builds still read the file).
Form text, `sessionStorage` and media URLs stay in memory only. Tabs in a sandboxed Space save no
resume point at all. After a restart the tab comes back from its URL (with the site's time parameter
for YouTube, Vimeo and Twitch) and Ravel's restore script puts the video and scroll back.

### 5.3 As built (Step 3)

- Every upstream discard call lives in `shell/src/lifecycle/DiscardBridge.{h,cpp}`. Ravel claims
  `supports_discarding()` only while it asks about blockers or runs its own `request_discard`, so
  upstream's own `TabDiscarder` never unloads a Ravel tab by itself.
- The flow is two-phase: `RavelWebViewItem::beginDiscard` runs the request and capture, then
  `TabLifecycleManager` checks exemptions and blockers again before `keep_state_for_discarding()`.
  A 2.5 s watchdog covers the case where upstream never calls back (the tab became visible).
  The view reports how the save went (`DiscardPreparation`): a tab with nothing to save (no page,
  the start page, an empty address) unloads as it is without asking upstream; an automatic unload
  whose page never answered (upstream never said go, or Ravel's 1 s capture timed out, so typed text
  and files waiting to upload are unknown) is declined as `state-not-kept`.
- Restore order follows upstream's own Qt UI: `restore_state_of_discarded_tab` (`sessionStorage`)
  first, then the history snapshot. The time URL replaces the current history entry's URL when only
  its query or fragment differs.
- A declined automatic unload (a blocker, files waiting, or `keep_state_for_discarding()` returning
  nothing, logged as blocker `state-not-kept`) refreezes the tab and waits 5 minutes before trying
  again. A manual "Unload tab" always unloads; if upstream keeps nothing, it falls back to Ravel's own
  snapshot. A manually unloaded POST result comes back by URL without its history, so it can never
  resubmit.
- Restoring form fields writes and announces (`input`, `change`) only values that really change,
  and for 1 s holds form submission unless the user acts, so a `<select onchange=submit()>` can't
  send its form again.
- What upstream keeps for an unloaded tab is forgotten when the tab is closed, reloaded with a new
  page, or moved across a Space boundary (so `sessionStorage` never leaks between Spaces).
- The only `set_pinned()` call is the test-only `setRefuseNextKeepStateForTesting`, which makes
  `keep_state_for_discarding()` return nothing for one request.
- **Files waiting to be uploaded (dropped or chosen):** Ravel doesn't forward desktop drops into
  pages itself, so the guard is page-side. At unload time the capture script reports any
  `<input type=file>` holding files (top document and same-origin frames), and the automatic unload
  is declined with `file-selected`. **Limit:** an upload already in flight through `fetch`/XHR, or
  files a page keeps only in JavaScript memory (no file input), can't be seen; such a tab can still
  be unloaded automatically once it's past its Unload-after time.
- Self-test: `ravel-shell --verify-resume` (local fixture sites, a sandboxed two-process restart
  check; builds with tests on only, as the fixture video is built in there). `--verify-resume-live=<url> [--verify-resume-seconds=761]` runs the same check on a real
  video page when the network allows.

---

## 6. Engineering plan

Five buildable steps, one feature branch each (`rav-48-<slug>`), each reviewed independently
(AGENTS.md §3). Steps 1 and 2 land together, as the investigation recommends (#2 + #3 + #1 together):
freeing pinned tabs without whole-tab freezing would freeze iframes of the visible tab.

| Fix from the investigation | Step |
|---|---|
| #1 Let pinned, folder and Essentials tabs sleep | 2 |
| #2 Freeze the whole tab, not one PID | 1 |
| #3 Use upstream's discard signals | 1 (blockers, victim choice) and 3 (`keep_state_for_discarding`) |
| #4 Proactive `memory.reclaim` | 2 (Freeze and Doze) |
| #5 Calmer PSI discard | 2 |
| #6 Shorter `discard_after` for plain tabs | 2. Superseded by Erik's default (Today = 30 min); 15 min is one chip away. |
| #7 Honest memory reporting | 4 |
| #8 Shared audio/camera servers | Not planned (upstream change, little gain) |

### Step 1: whole-tab freezing and upstream signals (fix #2, #3a)

**Files:** `shell/src/lifecycle/CgroupFreezer.{h,cpp}` (tab → PID set; PID → tabs refcount; a
"hosts part of a visible tab" guard; open PIDs as pidfds to avoid PID reuse; `placeInScope(tab, pids,
mode)` where mode is `scoped` or `frozen`), `shell/src/engine/RavelWebViewItem.{h,cpp}`
(`hostingPids()` via `traversable().for_each_hosting_page(page → page.client().pid())`,
`discardBlockers(reason)`, `discardingEndsAProcess()`, a `processSetChanged` signal on process swaps
and new iframe processes), `shell/src/lifecycle/TabLifecycleManager.{h,cpp}` (unload eligibility asks
`discard_blockers(Inactivity|MemoryPressure)`; PSI victims prefer `discarding_ends_a_process()`),
`shell/tests/test_lifecycle.cpp`, the `--verify-lifecycle` self-test.

**Done when:**
- Unit: two tabs share one renderer, one visible and one hidden → the shared PID is never frozen.
- Unit: a hidden tab with two cross-site iframe renderers → all three PIDs are in its scope's
  `cgroup.procs` (fake cgroup tree in a temp dir).
- Unit: tabs with `UserEdits`, `AwaitingPermissionPrompt` or `RecentlyPlayedAudio` are never unloaded
  by the sweep; a manual unload still works.
- Activating a tab thaws every PID it hosts before its first frame.
- All AGENTS.md §4 checks pass.
- Read-only live check on Erik's session: `find /sys/fs/cgroup -name 'ravel-tab-*'` shows scopes with
  more than one PID for iframe-heavy tabs.

**Risks:** process swaps on cross-site navigation while a tab is frozen (re-collect the PID set on
every `processSetChanged`, and thaw before navigating); the spare renderer briefly hosting a page;
refcount bugs freezing a visible iframe (mitigation: re-check the visible guard on every activation,
and a "thaw everything" safety path on `activateTab`).

### Step 2: sleep levels engine, defaults, Doze, compression, calmer PSI (fix #1, #4, #5, #6)

**Files:** new `shell/src/lifecycle/SleepPolicy.{h,cpp}` (a pure resolver: tab facts + tab override +
rule result + folder chain + notification flag + kind defaults → `{level, unloadAfter, source}`; no
Qt Quick, fully unit-tested); `TabLifecycleManager.{h,cpp}` (remove the `exempt_pinned` branch at
`:320-321`; state machine Awake → Dozing / Frozen → Unloaded; reclaim scheduler with the refault
back-off from §3.1; `cpu.weight` for Doze); `CgroupFreezer` (`writeReclaim(bytes)`,
`setCpuWeight`, read `memory.current` and `memory.stat`); `PsiMemoryMonitor.cpp` and
`TabLifecycleManager.cpp:488-537` (pressure discards only for `unload` tabs hidden ≥ 10 min, 30 s
cooldown, and only when `full avg10 > 5` or `MemAvailable < 10%`); `shell/src/model/TabManager.{h,cpp}`
and `SessionStore.cpp` (per-tab and per-folder `sleep` / `unloadAfter`); `shell/src/config/RavelConfig.{h,cpp}`
and `crates/ravel-ipc/src/config.rs` (the `[lifecycle.*]` tables and `notifications_doze`, migration of
`exempt_pinned` / `discard_after`, compat warnings); `crates/ravel-cli` (use the compat parser at
runtime).

**Done when:**
- A resolver test table covers every row of the precedence order and every default in §1.
- Simulated-clock tests: a Today tab unloads at 30 min, a pinned or folder tab at 2 h, an Essential
  never; a site with notifications granted dozes; a frozen tab is compressed 60 s after freezing and
  not if it was woken in the last 5 min.
- Doze: a fake cgroup tree receives `memory.reclaim` writes on schedule, and the interval doubles when
  the fake refault counter jumps.
- PSI storm: 20 synthetic triggers in 60 s unload at most 2 tabs, and none hidden under 10 min.
- `ravel status` with an old-style `config.toml` and with a new one both work, as do older CLI builds
  reading the new file (warnings only).
- Live (read-only), 2 h after a restart: at least 15 of Erik's 19 tabs are dozing, frozen or unloaded;
  `ravel-tab-*` scopes exist; hidden tabs use about 0% CPU.

**Risks:** Gmail or Discord won't auto-doze if their notification permission isn't granted in
Ladybird (then, as Essentials, they freeze and notifications stop; mitigation: a one-time hint in the
meter, "Allow notifications or choose Doze to keep messages coming", and Erik can pick Doze in one
click); reclaim thrashing on sites with big working sets (the back-off handles it); the
`unknown field` bug if any reader still uses the strict parser (ship the CLI change first).

### Step 3: smart resume (fix #3b)

**Files:** `shell/src/lifecycle/DiscardSnapshot.{h,cpp}` (media entries, schema v2, time-URL fallback
for YouTube, Vimeo and Twitch), `shell/src/model/TabManager.cpp:2823-2873` (switch to the
`request_discard` flow in §5.1), `shell/src/engine/RavelWebViewItem.{h,cpp}` (`supports_discarding`,
`did_request_discard`, snapshot and restore calls, POST-entry guard), a small adapter
`shell/src/lifecycle/DiscardBridge.{h,cpp}` that holds every upstream discard call in one place, and
`SessionStore.cpp` only if Erik picks persisted resume points (Q4).

**Done when:**
- A local fixture page (served by the test) with a video at 83 s, scrolled 2400 px, text in a
  `<textarea>` and a chosen `<select>`, unloads and comes back with all four within 1 s of load.
- A password field on the same page is never in the snapshot.
- A `sessionStorage` value survives the unload.
- A POST result page is never unloaded automatically.
- Manual check with YouTube: unload at 12:41, come back, it's at 12:41 and paused.
- If `keep_state_for_discarding()` returns nothing, the tab stays loaded and frozen.

**Risks:** the upstream discard API is new at pin `518646bc` and may change on pin bumps (keep it all
in `DiscardBridge`; a pin bump shows up as a compile error in that one file when the shell is
built, as `scripts/verify-ladybird-pin.sh` checks only the SDK's libraries, headers and helpers); players that ignore
`currentTime` before they're ready (the URL fallback covers the big ones); sites that autoplay on load.

### Step 4: menus, hover meter, Settings → Performance, honest memory (fix #7)

**Files:** `shell/qml/components/PopoverCard.qml` (the five row features in §2.1),
`SidebarList.qml` (tab, folder and Today menus), `EssentialsGrid.qml` (tile menu), `StackPopover.qml`
(stacked-tab rows), `TabHoverPopover.qml` (meter, card height, pills), `TabRow.qml`, `FolderTile.qml`
and `SplitTabRow.qml` (frost dot behind `[sidebar] sleep_indicator`), new
`SettingsPerformance.qml`, `SettingsRail.qml`, `SettingsPage.qml`, `SettingsTabs.qml` (card moves
out), `Theme.qml` and `Motion.qml` tokens (§2.0), new Lucide glyphs plus `test_wonder_icons.cpp`, new
`shell/src/lifecycle/TabMemorySampler.{h,cpp}` (worker thread, visibility-gated, §2.8), and
`crates/ravel-cli` (`ravel status` memory columns). "Paused" becomes "Frozen" in copy.

**Done when:**
- A new `--verify-sleep-ui` headless check: the menus contain the Sleep rows with the right checks and
  inherited markers for a scripted set of tabs; the meter text for each state matches §2.5; the
  Performance rows add up to the Total row.
- The sampler, run on a fixture process tree, matches `/proc/<pid>/smaps_rollup` sums within 1%, and
  splits a shared renderer evenly.
- Opening the hover card stays under 2 ms of GUI-thread work per frame (`QSG_RENDER_TIMING=1`, RAV-4
  §5.3 rule 7).
- Nothing is sampled while neither the card nor the Performance page is visible.
- All AGENTS.md §4 checks pass.

**Risks:** `smaps_rollup` on about 60 processes takes 10–40 ms (worker thread, 2 s cache, visibility
gating); `PopoverCard` gaining complexity (keep the new row types small, with their own tests); the
taller hover card overlapping the window bottom for the last rows (`PopoutGeometry` already clamps;
add a test).

**As built (Step 4).**

- Menu rows live in one shared delegate, `PopoverMenuRow.qml`, used by both the menu and its submenu
  (separators, headers, captions, swatches, chips with the inline duration field, icons, the
  check/inherited slot and the right-hand hint). The Sleep submenu is built in one place,
  `SleepMenu.js`, for the tab, folder, Essentials, Today and stacked-tab menus and for the level cell
  on the Performance page. Its actions are `sleep|<tab|group|kind>|<id>|<op>|<arg>`.
- Menu words come from `TabLifecycleManager::tabSleepInfo` / `groupSleepInfo` / `kindSleepInfo`,
  which use the same resolver as the engine, so the "Use default" hint always says what really applies
  and where it comes from. The hover meter's right-hand text is `SleepPolicy::meterNextStep`.
- **Sidebar indicators:** option A (Erik's Q3). The frost dot is gone from `TabRow`, `FolderTile` and
  `SplitTabRow`, and frozen rows are no longer dimmed; unloaded rows keep their quiet look. There is
  no `[sidebar] sleep_indicator` key.
- **Settings → Performance:** the Defaults card writes `[lifecycle.essentials|pinned|today]`. The
  first change to any default rewrites old `exempt_pinned` / `discard_after` keys into those tables
  (a small banner on the page says so and offers "Update now"). The card keeps one row the mockup
  doesn't show, **Let hidden tabs sleep** (`lifecycle.enabled`), so the kill switch stays one click
  away. "Unload after" dropdowns offer 15 min to 4 hours and Custom… (an inline field).
- **`ravel status`** reads `/proc` itself and prints private memory per process kind (page
  processes, shared helpers, Ravel itself) and the compressed amount; `--verbose` lists every process
  and the sleeping tabs' scopes with `memory.current`. Only the shell knows which tab lives in which
  page process, so the per-tab split stays on the Performance page; the CLI's Total is the same.
- The palette command "Pause Idle Background Tabs" is now **Sleep Hidden Tabs Now** and applies each
  tab's own level, like the Performance button. The palette badge says "Frozen".
- The overview tile reads "Compressed (≈ 126 MB RAM)" (the Total row's wording) so it fits on one
  line, and plain "Compressed" when nothing is compressed. Group headers in the Tabs table show
  whenever Essentials are listed, so tabs below them never look like Essentials.
- Without cgroup freezing (no systemd user session, or inside a sandbox) tabs can't freeze, so the
  hover meter says "Unloads in …" for a hidden tab instead of "Freezes in …". Memory per tab still
  works: the sampler gets each tab's processes from its web view, not from the cgroup.
- **Unload tab** on a page that came from a form opens a small submenu instead of unloading at once:
  "This page came from a form. Coming back reloads it without sending the form again." with
  **Unload anyway**. Other pages unload straight away, as before.
- After review: the "Sleep … now" buttons (folder, Today, Pinned, Essentials, Performance and the
  palette) skip a tab whose unload would lose something (a form result, chosen files, a permission
  prompt, unsaved text), and their "N tabs" counts leave it out; the tab's own menu still offers
  **Unload anyway**. With the kill switch off, "Sleep Hidden Tabs Now" does nothing.
- After review: choosing the already-checked **Use default** for Pinned or Essentials, or
  Today, is a no-op. If the config still holds the old `exempt_pinned` or `discard_after` keys, they
  are migrated with their meaning kept, so pinned tabs stay at Freeze.
  Known nit, left as is: a hand-written kind table with only `unload_after` (no `sleep`) already
  shows "Use default" checked, so clicking it is a no-op and the stray `unload_after` stays in the
  file. It has no effect without `sleep = "unload"`.
- After review: every Performance page and hover card asks the memory sampler for its own viewer
  name, so closing one Settings window (or Peek) doesn't stop the sampling another one still shows.
- Known gap, not from this step: the popover menus (`PopoverCard`) have no arrow-key navigation
  yet; that was already the case on `main`.

### Step 5: the rules file and Settings → Rules

**Files:** new `shell/src/rules/RulesFile.{h,cpp}` (parser on `TomlLite`, the §4.6 messages),
`shell/src/rules/RulesManager.{h,cpp}` (watch, debounce, last-good copy, per-key first-match
evaluation with a cache), the `SleepPolicy` hook, new `SettingsRules.qml`, new
`crates/ravel-ipc/src/rules.rs` and `ravel rules check|test` in `crates/ravel-cli`, shared fixtures in
`tests/fixtures/rules/`, user docs in `docs/rules.md`, and the starter template as a Qt resource.

**Done when:**
- The C++ and Rust parsers produce identical JSON, warnings included, for every fixture (CTest and
  `cargo test`).
- A fuzz-style CTest feeds 10,000 mutated fixtures to the C++ parser: no crash, and every result is
  either rules plus warnings or a syntax error.
- Unknown keys and sections warn and are skipped; a bad match value skips only its rule; a syntax
  error keeps the last good rules.
- A saved change is live within 300 ms; a stricter level never unloads a tab at once.
- Later actions show as **Later** and do nothing.
- `ravel rules test https://app.slack.com/client` names the winning rule and its line.
- `[rules] enabled = false` ignores every rules file.

**Risks:** the two parsers drifting (the shared fixtures are the guard); people expecting full TOML
or regexes (a documented subset and clear errors); rules that match too much (the "no match keys"
error, the tester, and the "never applies" hint).

**As built (Step 5):**
- Both parsers are hand-written line-for-line ports of each other (`shell/src/rules/RulesFile.cpp`,
  `crates/ravel-ipc/src/rules.rs`), not `TomlLite` and not a walk over `toml::Value`: neither gives
  line numbers, and both accept more than the subset. Columns count characters (code points).
  `cargo test -p ravel-ipc rules` and `ravel-rules-tests` read the same `tests/fixtures/rules/*.toml`
  and `*.expected.json` (regenerate with `RAVEL_UPDATE_RULE_FIXTURES=1 cargo test -p ravel-ipc rules`,
  then review the diff), plus `evaluate.json` for the winner per action.
- A key set twice in one rule is a warning (the first one is used), not a TOML syntax error, so one
  slip doesn't throw away the whole file.
- Hot reload debounces 200 ms (not 250 ms) to keep the 300 ms promise with room to spare. A change
  in an unrelated file in `~/.config/ravel/` (config.toml, theme.toml) doesn't reload anything:
  the watcher compares each rules file's inode, size, time and mode first.
- One toast per new problem ("rules.toml has a problem on line 12", or "can't be read (line 31)"
  for a syntax error) and one when everything is clean again ("Rules fixed · 12 rules"), with a
  **Show** button that opens Settings → Rules.
- Rule levels reach the engine through `TabLifecycleManager::setSleepRuleProvider()`; `main.cpp`
  connects it to `RulesManager::sleepRuleForTab()` and calls `TabLifecycleManager::rulesChanged()`
  after each reload. Internal pages (`ravel://…`) are never matched.
- The Q8 `run` model is `shell/src/rules/RuleApprovals.{h,cpp}`: the gate (automation, allow_run,
  file ownership, Space trust, one-time approval, in that order), the approval id
  (SHA-256 of the file's display name, the event and argv, so a drop-in that copies an approved
  command is asked again) and the 0600 `rule-approvals.json` store. Nothing calls a runner;
  `run` stays Later.
- `ravel rules check` exits 1 only when a file can't be read; warnings exit 0. `ravel rules test`
  also takes `--folder` (repeatable), `--download` and `--file`; both honor `[rules] enabled`.
- After the independent review (differential run of both parsers on 148 hand cases and 20,000
  mutated files):
  - Only a BOM at the very start is dropped. The C++ side decodes with `ConvertInitialBom` and
    builds strings from UTF-32 by hand, because `QString::fromUtf8`/`fromUcs4` silently drop a
    leading U+FEFF that Rust keeps.
  - Case-insensitive matches (`folder`, `space`, the never-applies check) fold one character at a
    time in both: Rust uses `chars().flat_map(char::to_lowercase)` to match Qt's `toLower`, which
    has no Greek final-sigma rule.
  - Comments may not contain control characters other than tab (a lone CR included), as in TOML.
  - One file keeps 200 problems, then one "...and N more problems in this file" line; Settings →
    Rules lists the first 50. Messages escape control characters (`\u001b`).
  - The shell parses on a worker thread when the files total more than 8 KiB, so a pathological
    256 KiB drop-in costs the GUI thread a few ms; reads use `O_NONBLOCK` and `fstat`, so a FIFO
    named `rules.toml` is reported as "this isn't a regular file" in the shell and the CLI alike.
    `rules.d` is listed case-sensitively in both (`*.TOML` is not read). The debounce waits at
    most 1 s for a file that is rewritten non-stop.
  - After merging Step 4: `TabLifecycleManager::tabSleepInfo` (Sleep menus, hover meter,
    Performance table) asks the same rule provider as the engine, and a second provider names the
    rule (`rule "Chat apps" (rules.toml:12)`) as the source and in "Use default". A `run` rule
    also needs its folder (and the real file's folder) not writable by others unless sticky.
  - Known gap, left for RAV-56: `rules = { enabled = false }` and `rules.enabled = false` are read
    by the CLI (real TOML) but not by the browser's config reader.
- **RAV-70 updates (2026-12-17, memory budget & swap guard):**
  - Default Today tab unload time shortened from `30m` to `15m` (`[lifecycle.today] unload_after`; existing user configs keep their value).
  - Soft memory limit (`[lifecycle] memory_budget = "auto"`, default 15% of RAM clamped to 2–4 GB, configurable in Settings → Performance with an info tooltip) plus swap guard (`SwapFree < 20%` of `SwapTotal` while Ravel holds `> 1 GB` of swap). Footprint is read from Ravel's own cgroups (`memory.current - active_file - inactive_file` + `memory.swap.current`) so disk cache from downloads never triggers false unloads; a no-progress backoff pauses budget-only unloads if unloads stop lowering the footprint.
  - Pressure unloading now uses a 2.5 min hidden floor and a 2.5 s precise burst timer, unloading largest eligible tabs first, prioritizing ordinary Today/Global tabs ahead of Pinned/Folder/Rule Unload-level tabs under soft budget/swap pressure. When systemd cgroup freezing is unavailable, hidden Unload-level tabs older than 2.5 min are eligible even while awake so non-systemd setups still honor the memory budget.
  - Already-frozen tabs that still report `Loading` (e.g. stuck ad trackers) may be stopped and unloaded under budget/swap/pressure; awake loading tabs keep their 10 min exemption.
  - Stale form-result tabs (`PostResult`) may unload on inactivity as well as memory pressure and reopen by plain GET (never re-submitting the form); typed-but-unsent form text (`UserEdits`) stays protected.
  - Faster squeeze queue: compress delay shortened `60s -> 20s`, next frozen tab chains immediately on reclaim finish, `kReadyScopes` raised `4 -> 16`, and launcher scope wait raised `250ms -> 500ms`.

---

## 7. Open questions for Erik

Each has a recommendation; the design above already assumes it.

**Q1. May Freeze tabs be unloaded when memory is critically low?**
- (a) Never. Freeze means never unload, full stop.
- (b) **Recommended:** only as a last resort, when *full* memory pressure is high **and** less than 5%
  of RAM is available, oldest first, after every Unload-after tab is gone, with smart resume. Doze and
  Always awake: never.
- (c) Treat Freeze as "Unload after 4 h" under any pressure.

**Q2. Where does "sites that send notifications doze automatically" sit?**
- (a) **Recommended:** above the tab-kind defaults, below tab, rule and folder settings. A Gmail
  Essential dozes, but anything you set yourself wins.
- (b) Only for tabs whose level would otherwise be "Unload after". Essentials stay frozen, so
  Gmail-as-an-Essential stops notifying.
- (c) Off by default; you set Doze yourself.

**Q3. Sidebar sleep indicator?**
- (a) **Recommended:** nothing at rest. Unloaded tabs stay dimmed as today; remove the frost dot.
- (b) Keep the 5 px frost dot on frozen tabs.
- (c) Show the dot only while the pointer is over the sidebar.

**Q4. Should your spot survive a browser restart?** *Answered (b), built in Step 3 (§5.2).*
- (a) Memory only, as today: a restart reloads unloaded tabs from the top.
- (b) **Recommended:** save the video position and scroll position of unloaded tabs in `session.json`,
  but never form text (it can be personal).
- (c) Save everything, including form text.

**Q5. What number does the hover meter show?**
- (a) **Recommended:** RAM only (private memory, split fairly), for example "142 MB · Frozen". The
  compressed part is on the Performance page.
- (b) RAM plus the RAM cost of its compressed memory, as one number.
- (c) Both: "142 MB + 60 MB compressed" (longer, busier).

**Q6. How hard should Doze limit CPU?**
- (a) **Recommended:** low priority only (`cpu.weight` 25). Full speed when nothing else needs the CPU.
- (b) A hard cap (for example 10% of one core). Saves battery, but can break calls and heavy sites.
- (c) No CPU change; memory squeeze only.

**Q7. Rename "Paused" to "Frozen" everywhere?**
- (a) **Recommended:** yes. One level name ("Freeze"), one state word ("Frozen"), and "Sleep now" /
  "Wake now" in menus.
- (b) Keep "Paused" as the state word and call the level "Pause".

**Q8. How do `run` hooks get approved (when hooks ship)?**
- (a) **Recommended:** both `[rules] allow_run = true` and a one-time "Allow?" prompt for each new or
  changed command.
- (b) `allow_run = true` alone (simpler; anything in `rules.d/` can then run commands).
- (c) An explicit allow-list of programs in `config.toml`, with no prompt.
