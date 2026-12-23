# RAV-53 design: motion and micro-interaction audit

NullBee: RAV-53 "Motion & micro-interaction pass (Arc-grade animations everywhere)".
Design and audit only: no product code changes in this branch.

**Goal.** Make Ravel feel as good to use as the best Arc-style browsers. This audit lists every
animation Ravel has today and compares each one with three open-source references. It then ranks
the 18 changes that would most improve how Ravel feels for what they cost, and gives exact specs,
new `Motion.qml` tokens, a four-batch build plan and a way to check motion without a screen.

**How this was made.** I read code, not marketing:

| Source | Licence | Commit read | What it is good for |
|---|---|---|---|
| Ravel `main` | — | `b674fd9` (RAV-51 merged) | `shell/qml/Motion.qml`, `Theme.qml`, all 106 files in `shell/qml/components/` |
| Cra (`VictorKildahl/cra`) | MIT | `31faf09` | Arc's motion **measured frame by frame** (60–120 fps captures), in `Packages/CraCore/Sources/CraCore/*.swift` and `docs/arc-reverse-engineering.md` |
| Ardia (`ardia-browser/ardia`) | Apache-2.0 | `4498a76` | A Rust/gpui Arc-style browser with a spring table and per-feature timings (`crates/ardia-theme/src/motion.rs`, `crates/ardia-ui/src/**`) |
| Wren (`MultiboxLabs/wren-browser`) | MPL-2.0 | `af97125` | A carefully reasoned motion system with written rationale (`src/renderer/utils/motion.ts`, `components/**`, `state/space-slide.ts`) |

Ideas and numbers are borrowed; no code or assets are copied. Paths below are relative to each
repository's root. "Arc" numbers come from Cra's measurements of Arc 1.170–1.177.

**Verdicts** compare Ravel with the best of the three:
**Missing** (no motion at all), **Weaker** (motion exists but is slower, flatter or jumpier),
**On par**, **Better** (Ravel already does more).

**Mockups and clips.** The top 10 changes are animated HTML mockups inside the real Ravel frame
(default dark "Carbon" look, window buttons hidden), at real timings, in
`docs/design/rav-53/NN-*.html` (open `docs/design/rav-53/index.html`). Each has three headless
renders in `docs/design/rav-53/clips/`: `NN-*.gif` (real speed, loops), `NN-*.mp4` (real speed)
and `NN-*-slow.mp4` (quarter speed, to see a 165 ms glide). Press `R` in a mockup to see its
reduced-motion version and Space to pause.

**Decisions (Erik, 15 Dec 2026).** Q1, Q2, Q3, Q5, Q6 and Q8 are settled as recommended. Q4 became
an adjustable **Bounce** setting (None / Subtle / Playful, default Subtle; §4.1). **Q7: after
comparing both, Erik picked B, Arc's full-width pager**, for switching Spaces (item 4, §4.2). The
clipping artifact he spotted in the first B clip is explained and fixed in item 4. See §7.

---

## 0. The top 10 in one line each

| # | Change | One line | Clip |
|---|---|---|---|
| 1 | Active tab pill glides | The highlight slides to the tab you picked in 165 ms instead of jumping. | `clips/01-active-pill-glide.gif` |
| 2 | Rows and tiles press on a spring | Rows sink slightly when pressed and spring back; the tab opens on the release (RAV-263). | `clips/02-press-spring.gif` |
| 3 | Sidebar hides and comes back quickly | Docked hide/show drops from 220/260 ms to 160 ms; the hover sidebar springs out and slips away in 110 ms. | `clips/03-sidebar-hide-show.gif` |
| 4 | Spaces page like Arc's | Switching Space slides whole sidebar-wide pages on Arc's spring and blends the colour; Essentials stay still (Q7: B). | `clips/04b-space-full-pager.gif` |
| 5 | Folders open with a cascade | Rows below glide out of the way and the folder's tabs drop in one after another. | `clips/05-folder-open.gif` |
| 6 | Tabs grow in and fold away | New tabs open a gap and fade in; closed tabs slide out and the gap folds shut. | `clips/06-row-grow-fold.gif` |
| 7 | Command palette arrives, selection glides | The palette eases in, results cascade, the highlight glides, and Tab gives a little dip. | `clips/07-command-palette.gif` |
| 8 | Tabs travel to their new home | Pinning or adding to Essentials flies the tab to its new spot instead of vanishing. | `clips/08-travel-home.gif` |
| 9 | Loading you can feel | A breathing dot while waiting, a line with a glowing head while loading, a neat collapse when done. | `clips/09-loading.gif` |
| 10 | Peek grows out of the link | The Peek card grows from the link you clicked and shrinks back into it. | `clips/10-peek-grow.gif` |

---

## 1. Ravel's motion today

### 1.1 The motion system

`shell/qml/Motion.qml` is a singleton. Every duration goes through `ms(d) = round(d × scale)`.
`scale` is 1 when `motion.mode = "full"` and **0 for both `"reduced"` and `"off"`**, so today
"Reduced" means "everything instant". Ravel does not read the desktop's "reduce animations"
setting (no portal or KDE lookup in `shell/src/config/RavelConfig.cpp`).

Tokens in use: `fast 90`, `quick 140`, `base 200`, `slow 260`, `space 300`; hover `50 in / 200 out`
(Ardia's); press `70 down / 120 up`, `0.97` controls, `0.92` icons; sidebar `220 collapse /
260 expand`; hover-peek `200 in / 160 out`; pop-outs `180 / 120`; URL tray stagger `28`; folder
grid morph `200` with `14 ms` stagger (cap `84`); RAV-51 Settings tokens (`settingsPageIn`,
`settingsHistorySlide`, `settingsHit*`). Curves: `emilEaseOut [0.22, 1, 0.36, 1]`,
`easeInOut [0.4, 0, 0.2, 1]`, `easeIn [0.55, 0, 1, 0.45]`, `pop [0.34, 1.56, 0.64, 1]` (peaks at
1.098) and `springCurve [0.3, 1.35, 0.55, 1]` (peaks at 1.041, unused). There are no real springs.

The RAV-4 spec (§5.3) rules still hold and the code follows them: Animators first, no layers on
moving things, 9-slice shadows, resize-once for the web view, no Timer-driven animation, ≤ 2 ms
of GUI-thread work per frame.

### 1.2 The 14 native icon micro-animations (RAV-34)

All in `shell/qml/components/`, all gated by `reducedMotion`:

| Icon | Motion |
|---|---|
| `AnimatedCloseIcon` | × ↔ – (Close ↔ Unload) rotation morph |
| `AnimatedCopyIcon` | copy → check, left-to-right clip reveal, `popCurve` |
| `AnimatedDownloadIcon` | hover bounce, `pulse()` hook |
| `AnimatedDropArrow` | Clear Today arrow drop bounce |
| `AnimatedFolderIcon` | hinged lid tilt, y-squash on open (`folderOpen 260 / folderClose 180`) |
| `AnimatedGearIcon` | 30° hover pose, 60° click spin |
| `AnimatedMediaPlayIcon` | play ↔ pause morph |
| `AnimatedNavArrow` | Back/Forward nudge and impulse |
| `AnimatedPlusIcon` | 90° click spin |
| `AnimatedReloadIcon` | click spin, render-thread load loop, hover-to-stop cross-fade, coast to upright |
| `AnimatedSidebarIcon` | divider bar slides in sync with the sidebar |
| `AnimatedSoundIcon` | waves ↔ cross |
| `AnimatedSparkleIcon` | 90° sweep, scale pop, accent flash |
| `AnimatedThemeIcon` | sun rays bloom / moon swing / half-disc flip |

These are already richer than any of the three references (Cra's nearest are its copy check
and refresh spin). **Verdict: Better.**

### 1.3 Surfaces

- **PopoverCard** (`PopoverCard.qml:415-454`): in `quick 140` opacity + scale 0.96 → 1; out
  `fast 90` to 0.98; submenus `fast`; the check mark pops with `popCurve`. Menu rows change colour
  in place (no gliding highlight).
- **Settings (RAV-51)**: rail selection pill glides `200` (`SettingsRail.qml:285`); pages come in
  `140` (+6 px) or slide ±16/24 px over `200` for back/forward/sub-pages; jump-to-setting scrolls
  `260` and lights the row `140 / hold 700 / 800`. **Better** than Arc's instant Settings tab switch.
- **Sleep (RAV-48)**: a frozen or unloaded tab's favicon dims over `quick 140`
  (`TabRow.qml:455-472`) and a frost dot appears. The **hover memory meter** motion is designed in
  `docs/design/rav-48-sleep-levels.md` §2.5 (meter fades in 140 ms after a 40 ms pause, numbers
  cross-fade 90 ms, the glyph pops on a state change) but is **not built on `main`**: the
  `meterIn/meterDelay/meterSwap/chipSelect` tokens are not in `Motion.qml`.
- **Tab hover card (RAV-40)**: 420 ms dwell, 95 ms y-glide when retargeting, 180 ms grace and a
  bridge triangle, in 180 (fade, scale 0.97, x ±6), out 120. **Better** than all three.

---

## 2. Inventory

Ravel file references are under `shell/qml/components/` unless shown otherwise.

### 2.1 Sidebar rows and tabs

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| Row hover | Per-row "wake" pill, 50 in / 200 out OutCubic, leaves a trail as you sweep (`TabRow.qml:270`) | ~150 ms, ease-out or slow-start per control (`CraCore/SidebarHoverTiming.swift`) | 50 in / 200 out (`ardia-theme/src/motion.rs:10-11`) | CSS 100 ms | On par |
| Row press | **None** on tab, split, folder or New Tab rows | Rows scale to 0.992, favourites 0.99, spring response 0.2 s, ζ 0.5, held while pressed; a plain press switches the tab on press (`CraCore/SidebarRowPress.swift`) | Press spring 0.12 s ζ 1.0, release 0.28 s ζ 0.55; controls 0.97, icons 0.9; shortest press 90 ms (`ardia-ui/src/primitives/hover_fill.rs:43-47`) | Close-by-press "strike": 0.95 then back over 360 ms (`components/sidebar/row-motion.ts`) | **Missing** |
| Active tab changes | Each row draws its own active fill, so it jumps (`TabRow.qml:320`). RAV-4 §5.2 planned a 200 ms glide; never built | Fill drawn per row, tab switch instant | Shared indicator glides 165 ms `EMIL_EASE_OUT` (`ardia-ui/src/sidebar/active_indicator.rs:9-10`) | No glide found | **Missing** |
| New tab appears | ListView `add`: opacity 140 (`SidebarList.qml:1381`); background spawn gets a 600 ms accent glow (`TabRow.qml:345`) | New rows fade in place while others slide 0.22 s `(0.2, 0.9, 0.25, 1)` (`Sources/Cra/UI/Sidebar/List/SpaceListView.swift` `placeViews`) | Appear 140 ms, at most 4 at once (`sidebar/list_motion.rs:22-23`) | Room opens 180 ms, fades in 140 ms from +50 ms (`row-motion.ts:18-21`) | Weaker |
| Tab closes | `remove`: opacity → 0 in 90 ms easeIn; rows below `displaced` 140 easeInOut (`SidebarList.qml:1392-1410`) | Row fades while the list slides 0.22 s snappy | Close fade 100, slide 140 (`list_motion.rs:20-21`) | Fades 160 ms, room folds 200 ms from +60 ms (`row-motion.ts:22-25`) | Weaker |
| Archive (auto or Clear Today) | Same as close | Rows go to the Library; no special motion | — | — | Weaker |
| Drag to reorder | `displaced` 140; 2 px insertion line jumps (`SidebarList.qml` `reorderDropLine`); drop-target pop 1.0 → 1.03 → 1.0 (`TabRow.qml:144`); `DragGhost` morphs 140 | Gap slides 125 ms ease-out; rows either side of the line nudge 3 pt apart (`SpaceListView.swift` `SidebarListMetrics`) | Critically damped springs, ω 90 rad/s (≈70 ms) for the gap (`sidebar/drag_motion.rs:15-16`) | Dropped item slides from where it was, 220 ms (`components/sidebar/arrival.ts`) | Weaker |
| Pin, unpin, to Essentials, into folder | Row disappears in one list and fades into the other | Same row view slides to its new place | Morph spring ω 2π/0.1 | **Shared-element "arrival"**: 220 ms from old place to new (`arrival.ts`) | **Missing** |
| Scroll to show the active row | No animated reveal | Scrolls as little as shows the row, 0.22 s snappy, most of the way in the first frame (`docs/arc-reverse-engineering.md` "The sidebar follows the active row") | — | — | **Missing** |
| Audio badge | Close-button margin glides 90; `AnimatedSoundIcon` | — | Badge 170 ms emil, mute swap 170 (`sidebar/tab_badge_motion.rs`) | Sound mark fades with delay (`components/icons.tsx`) | On par |
| Falls asleep / wakes | Favicon dims 140; frost dot appears (`TabRow.qml:455-520`) | Slept tabs show remembered toolbar colour | Asleep letter at 45 % (`pinned_grid.rs:139`) | Inactive emoji greyed, not just faded (`components/faint.tsx`) | Weaker (no wake moment) |

### 2.2 Essentials and stacks

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| Tile press | 0.97, 70 down / 120 up, bezier (`EssentialTile.qml:58`) | 0.99 on the spring above | 0.97 on springs | — | Weaker (no spring) |
| Tile becomes active | Fill/ring mix 160 ms (`TileSurface.qml:49`) | Badge dot fades 0.3 s (`CraCore/FavoriteBadge.swift:88`) | Glass ring | Tile fades/scales 160 (`row-motion.ts` `TILE_IN`) | On par |
| Drop onto a tile (stack) | Ring + 1.03 pop, 70 + 70 ms (`EssentialTile.qml:73`) | Ring springs open (`Sidebar/SidebarListDrop.swift`) | Folder ring from 0.92 (`pinned_grid.rs:1323`) | — | On par |
| Stack picker opens | 180 in (fade, 0.96 → 1) / 120 out (`StackPopover.qml:222-253`) | Folder preview in ~90 ms from 0.85 after 0.45 s hover (arc doc "Folder previews") | Panel from 0.92 (`sidebar/folders.rs:33`) | — | On par |
| Tiles reflow | x/y 140 (`EssentialsGrid.qml:165`) | — | — | Reorder 220 ms (`row-motion.ts:43`) | On par |

### 2.3 Folders

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| Open / close | Chevron 0 → 90° in 200 easeInOut (`TabGroupSection.qml:289`); folder lid; children only fade (list `add` 140); rows below `displaced` 140 | Children drop in from 6 pt above and fade; rows slide 0.22 s snappy; folder cards move with them (`SpaceListView.swift`) | Fold 150 ms `(0.33, 1, 0.68, 1)` (`sidebar/group_list/motion.rs:8-9`); folder art 200 (`folder_art.rs:404`) | Fold 260 ms `EASE_DRAWER [0.32, 0.72, 0, 1]` (`components/sidebar/folding.tsx:30`) | Weaker |
| List ↔ Tile Grid | Height morph 200 + 14 ms stagger, cap 84 (`FolderTileGrid.qml`) | — | — | — | Better |
| Drag into folder | Whole-folder halo, 50 / 200, gap indicator glides 150 (`SidebarList.qml:1255-1350`) | Hold 0.4 s | Hold 400 ms (`sidebar/drag.rs:594`) | — | On par |

### 2.4 Spaces

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| Pick a Space (dot, shortcut) | List swaps at once; tint `ColorAnimation` 200 easeInOut (`Theme.qml:69`); dot → pill 140 + pop 1.5 → 1 (`SpaceSwitcher.qml:343-378`). RAV-4 §5.2 planned a 300 ms cross-slide; never built | Pages on a strip, critically damped spring, response 0.205 s; Arc ≈ 0.17 s of visible motion; shared favourites held still (`Sources/Cra/UI/Sidebar/List/SpacePagerView.swift`, `CraCore/LibrarySwipe.swift:22`) | Settle response 0.25 (`ardia-ui/src/swipe_pager.rs:7`); dock pill spring 0.27, ζ 0.9 | Critically damped 0.23 s; the chosen Space comes **47.5 %** of the way and each fades by distance; window colour blends along (`state/space-slide.ts:45-72`, `state/space-blend.ts`) | **Missing** |
| Swipe between Spaces | List follows the fingers (rubber band 0.3 at the ends), settles 220 easeOut; no neighbour drawn, so the new list pops in on commit (`Sidebar.qml:1010-1060, 1229`) | 1:1, then a spring that keeps the release speed | Rubber band 0.15, release-velocity threshold (`swipe_pager.rs:3-6`) | Neighbours drawn; glide 0.255 s with finger speed | Weaker |
| Space dot hover | 90 fade | 0.25 s `(0.25, 0.1, 0.25, 1)` (`SidebarHoverTiming.swift:11-14`) | — | 100 ms | On par |
| Assistant busy pulse | 0.15 ↔ 0.55 over 900 ms InOutSine (`SpaceSwitcher.qml:258`) | — | — | — | On par |

### 2.5 URL pill

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| Hover tray | Copy / Site Controls / contextual fan out right-to-left, 28 ms apart, x 4 → 0, scale 0.92 → 1 (`UrlPill.qml:524-808`) | Buttons slide 110 ms (`CraCore/SidebarAddressField.swift:37`) | — | — | Better |
| Focus (host ↔ full URL) | Cross-fade 90 (`UrlPill.qml:898`) | — | — | — | On par |
| Copy link | `AnimatedCopyIcon` reveal + pop | Link shrinks to 0.3 in 110 ms, check draws 150 ms, holds to 1.1 s, link springs back (peak 1.15) (`CraCore/CopyCheck.swift`) | Copied circle 160, dots 220, check 190 (`popovers/toast_motion.rs:14-18`) | — | On par |
| Page loading | 2 px line in the pill: simulated 3 s ease to 80 %, 120 to 100 %, 240 fade (`LoadingLine.qml`) | **Waiting**: 48 pt pill breathes, 1.6 s; **loading**: 130 pt track with a segment sweeping every 1.12 s; **done**: lights up, shrinks to the middle, fades 0.3 s (`CraCore/LoadingIndicator.swift`) | Tail-fade fill (`content/load_fill.rs`) | Waiting pill blinks then sweeps; thin line with a glowing head (`components/loading-bar.tsx`, `loading-line.tsx`) | Weaker |
| Reload ↔ Stop | Spin, load loop, cross-fade (`AnimatedReloadIcon`) | ↻ turns to ✕ only if still loading after **0.5 s**; spin on a spring (`CraCore/RefreshButton.swift:21, 87-92`) | — | — | On par |

### 2.6 Command palette

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| Open / close | Opacity only, 140 / 90 (`CommandPalette.qml:135-151`) | Arc appears in one frame; Cra fades over ~7 frames (arc doc "Animation timing") | — | — | Weaker |
| Selection moves | Each row recolours; highlight jumps (`CommandPalette.qml:354-375`) | — | — | — | **Missing** |
| Tab into a scope / keyword | Nothing | Card dips to 0.95 over 0.1 s and back, plus a 1.2 s glow of the site's colour (`Sources/Cra/UI/CommandBar/CommandBarView.swift:655-745`) | Pulse: rise 100, settle 400 (`omnibox/pulse.rs:11-12`) | Panel dips, lowest at 0.06 s of 150 ms (`components/omnibox/omnibox.tsx:105`) | **Missing** |
| Zero-Chrome command bar | y + opacity 140 / 90 (`ZeroChromeCommandBar.qml:56-67`) | — | — | — | On par |

### 2.7 Peek and Mini Ravel

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| Peek opens | A separate Wayland window maps at once (`PeekWindow.qml:259, 299`); no entrance | Card **grows out of the link**: centre and width on outCubic 205 ms, height lags (210 ms, +12 ms); link picture fades in 75 ms; page behind dims 180 ms; buttons fade in after 75 ms (`CraCore/PeekLayout.swift:78-95`) | In 150, out 150; inset 5.5 % (min 16); scrim 0.45 dark / 0.25 light (`ardia-theme/src/motion.rs:4-5`, `content/peek_overlay.rs:32-35`) | "Genie": sides bend toward the link, 170 ms `EASE_DRAWER`; buttons pop from 0.4 on a spring (0.32 s, ζ 0.7), 50 ms apart (`components/peek/motion.ts:65-70`) | **Missing** |
| Peek closes | Window unmaps | Back into the link, 160 ms near-linear `(0.25, 0.25, 0.5, 1)`; link fades back from +70 ms | 150 | Fades only over the last 25 % of the way back | **Missing** |
| Promote Peek to a tab | Instant | Zero reload | — | Frame grows to the tab's box | Missing |
| Little window | Same window as Peek | Opens 120 ms (`Sources/Cra/UI/Windows/LittleWindowController.swift:96`); card fades out 190 ms (`CraCore/LittleCard.swift:28`) | — | — | Missing |

### 2.8 Sidebar show/hide and window

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| Docked collapse / expand | 220 easeInOut / 260 easeOut, canvas follows, resize-once (`Main.qml:1093-1140`, `ChromeHost.qml`) | **85 ms** `(0.3, 0.7, 0.5, 1)`: 43/72/89/97 % after frames 1–4 (`CraCore/SidebarMotion.swift:3-10`) | 200 ms `(0.42, 0, 0.58, 1)` (`window/motion.rs:17`) | 150 ms `[0.25, 1, 0.5, 1]`, "not a spring, whose long tail keeps the page reflowing" (`components/sidebar/motion.ts:41-44`) | Weaker |
| Hover-peek sidebar | In 200 easeOut / out 160 easeIn | Reveal **spring**: lands in ~115 ms, swings ~4 pt past, settled by ~250 ms; hide 102 ms `(0.14, 0, 0.53, 1)` (`Sources/Cra/UI/Windows/FloatingSidebar.swift:94-96, 788`) | Show spring 0.215 s, ζ 0.79 (defined in `motion.rs:137`) | Same 150 ms slide | Weaker |
| Resize grip, fullscreen | Grip fades 90; fullscreen insets/radius 220 emil (`Main.qml:1051`) | — | — | — | On par |
| Space Organizer | Opens with the sidebar transition; content fades in after 90 (`SpaceOrganizerColumn.qml:129`) | Library: sidebar 140, list 260, rail 280, staggered (Wren `components/library/motion.ts:43-50`) | — | (see Cra column) | On par |

### 2.9 Split view

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| Add / remove a pane | Instant layout | Arc lays a new pane out in a single frame; Cra matches (`Sources/Cra/UI/SplitView/SplitPaneTransition.swift:5-8`) | Pane sizes on a spring (0.2 s, ζ 0.9) | — | On par with Arc |
| Drop zones while dragging a tab | Sidebar dwell only; no canvas drop preview | — | Preview inset 6, radius 20, fades 100 (`content/split_view.rs:523-525`) | Edge preview 180 ms (`components/split-drop.tsx:262`) | Missing |
| Divider | Grip fades 90 (`WebCanvasFrame.qml:1315`) | — | Handle 0.32 / 0.55 opacity | — | On par |

### 2.10 Menus, popovers, toasts

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| Menus and popovers | 140 in (fade, 0.96 → 1) / 90 out; scales about the card's own origin; row highlight jumps | Native menus; Settings window scales in ~100 ms (arc doc "Arc Settings window") | Dialogs rest at 0.96 (`primitives/sheets.rs:20`) | Tooltip scale on a 0.1 s spring, 40 ms fade (`components/ui/tooltip-surface.tsx:24-27`) | On par (small gaps) |
| Tab hover card | See §1.3 | Shows after 0.25 s, opens 75 ms, closes 70 ms (`CraCore/FavoritePreviewMetrics.swift:34-39`) | 800 ms delay, 100 fade (`motion.rs:7-8`) | — | Better |
| Toasts | Fade 140 / 90 (`ToastBanner.qml:61`), fullscreen toast 140 / 260 | — | Arrive 240, fade 100, leave 100 (`popovers/toast_motion.rs:7-10`) | Scale on a spring (0.35 s, bounce 0.3); repeat toast "jumps" (bounce 0.4) (`components/ui/toast.tsx:28-29`) | Weaker |
| Find bar | Opacity + scale 140 / 90 (`FindBar.qml:113-125`) | — | — | Slides 120 ms ease-out-quad (`components/find-bar.tsx:25`) | On par |
| Site Controls, Autofill, Reader, Onboarding | 140–200 fades and slides | Theme editor reveal 200 ms ζ 0.78 (`CraCore/ThemeEditorReveal.swift`) | Side panel 150 (`popovers/side_panel.rs:53`) | — | On par |

### 2.11 Downloads, archive, media

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| A download starts | `AnimatedDownloadIcon` bounce; no flight | Glyph flies from the pointer to the Library button on a parabola (apex 90 pt, 1.1 s); a thumbnail "bin" drops and bounces, settled by 0.4 s (arc doc "Arc's download animation") | Flight 400 ms (`popovers/downloads.rs:601`) | Badge pops past its size (220 ms, back-out), arcs to the button, shrinks in 160 ms, ripple 450 ms; skipped with Reduced Motion (`components/downloads/flight.tsx:21-31`) | **Missing** |
| Downloads list opens | PopoverCard upward | Rows rise 5 pt, 25 ms apart, bottom first, after 0.2 s hover (arc doc "Arc's downloads list") | Open 150 / close 100 | Shelf 200 | On par (no stagger) |
| Archive drawer | y + opacity 200/140 in, 140/90 out (`ArchiveDrawer.qml:122-133`) | Library pages | — | — | On par |
| Mini media player | Height 220 / 180; controls 150 (`MiniMediaPlayer.qml:143, 400`) | Now-playing island `(0.15, 0.85, 0.3, 1)` (`NowPlayingIsland.swift:334`) | Reveal 220 / conceal 180 (`media/compact.rs:33-34`); track switch 160 from 0.4 (`media/sidebar_player.rs:48-49`) | — | On par (no track-change fade) |
| Picture in Picture | Window card in 180 (fade + scale) / out 130 to 0.94 (`PipWindow.qml:325-365`) | Fade 0.2 s (`CraCore/PictureInPictureLayout.swift:12`); throw to a corner, ζ 1 | Throw spring 0.9 / 0.9 | — | On par (a throw is not possible on Wayland: the compositor owns window position) |

### 2.12 Loading, errors, empty states, accessibility

| Interaction | Ravel today | Cra (Arc) | Ardia | Wren | Verdict |
|---|---|---|---|---|---|
| Page area before first paint | Static backdrop `#111318` | Black or white by appearance; toolbar colour fades 0.18 s to the page's (arc doc "The page area before a page paints") | — | — | Missing (low value) |
| Engine error pages | Engine-drawn, no shell motion | — | — | — | N/A |
| Empty Today / empty Space | Static | Favourites empty state (static) | — | — | On par |
| Reduced motion | `reduced` = `off` = everything instant; desktop setting ignored (`Motion.qml:7-13`) | Follows macOS Reduce Motion in ~50 places (`Sources/Cra/UI/ReduceMotion.swift`) | Follows macOS (`crates/ardia-app/src/system_contrast.rs`) | **Fades only**: transforms are skipped, fades kept at 0.15 s (`utils/motion.ts:22-29`, `components/peek/motion.ts:71-72`) | Weaker |

---

## 3. Ranked changes

Ranked by how much each changes the feel, divided by its cost. Every duration is a `Motion.qml`
token (new ones in §4). "Frame risk" is about the 2 ms GUI-thread budget per frame (RAV-4 §5.3);
"render thread" means a Qt Quick Animator, which keeps moving even when the GUI thread stalls.

### 1. Active tab pill glides · S · mockup 01

- **What changes:** the highlight slides to the tab you picked instead of blinking from one row
  to another. You see where you went.
- **What moves:** one shared `activePill` Rectangle in `SidebarList`'s `contentItem`, under the
  rows. Its `y` and `height` follow the active row. Per-row `pillSurface` stays only for split
  capsules and the pressed state.
- **Spec:** `Motion.pillGlide` **165 ms**, `emilEaseOut [0.22, 1, 0.36, 1]` (Ardia's numbers).
  Implement as `y = targetRow.y + glideOffset`, with `glideOffset` animated from
  `oldY − newY` to 0. Because the offset is relative, a list that moves during the glide (folder
  opening, tab closing) never fights it. This is the additive trick Cra uses for its pager.
  If the active item moves to or from an Essential tile or another list, the pill fades out at the
  source and in at the target over 120 ms (RAV-4 §5.2) instead of flying across.
- **Reduced motion:** jumps; no fade.
- **Frame risk:** very low. One `NumberAnimation` on one item (~0.02 ms a frame).

### 2. Rows and tiles press on a spring · S · mockup 02

- **What changes:** rows sink slightly under the pointer and spring back on release. The row
  answers on the press; the tab opens on the release (RAV-263; it opened on the press before, as
  Arc does, but then a tab could not be dragged without switching to it).
- **What moves:** `scale` of `TabRow`, `SplitTabRow`, `NewTabRow` (folder headers don't press,
  as in Arc), `EssentialTile`, `FolderTile`, and the active pill with its row.
- **Spec:** down to `Motion.pressScaleRow` **0.985** (Arc 0.992, Ardia 0.97) or the existing
  `pressScaleControl` **0.97** for tiles, on `Motion.springPress` (0.12 s, ζ 1.0 → 162 ms
  critically damped curve), held while pressed. Release on `Motion.springRelease` (0.28 s,
  ζ 0.55 → 518 ms; the swing past 1.0 is 0.2 % of a row, felt more than seen). If a press becomes
  a drag, spring back at once. A press must not move a popover's anchor (Wren's rule): popovers
  anchor to the unscaled geometry.
- **Reduced motion:** no scale; the pressed fill still shows.
- **Frame risk:** none on tiles (`ScaleAnimator`, render thread). Rows use a `NumberAnimation`: see
  "Press springs" below.

### 3. Sidebar hides and comes back quickly · S · mockup 03

- **What changes:** Ctrl+Shift+S feels snappy, and the hover sidebar pops out with a tiny
  landing instead of drifting.
- **Spec:** docked collapse **and** expand: `Motion.sidebarDock` **160 ms** on
  `Motion.slideCurve [0.25, 1, 0.5, 1]` (Wren). Arc's 85 ms is faster still; 160 ms was
  decided (Q2). Hover reveal: `Motion.springReveal` (Subtle: 0.2 s, ζ 0.8 → **268 ms**, lands
  about 4 px past and settles, like Arc's floating sidebar; None and Playful in §4.1). Hover hide: `Motion.sidebarHide` **110 ms** on
  `Motion.hideCurve [0.14, 0, 0.53, 1]` after the existing 250 ms grace. The canvas edge and
  `AnimatedSidebarIcon` follow the same timing.
- **Reduced motion:** the sidebar and page edge jump; the floating card fades 120 ms.
- **Frame risk:** medium, as today: the canvas frame animates on the GUI thread. The resize-once
  policy (RAV-4 §1.6) stays. The reveal swing overshoots, so the floating card draws 8 px of
  extra glass off its left edge (14 px when Bounce is Playful) to hide the gap during the swing (Cra hit this, `FloatingSidebarGeometry.margin`).

### 4. Spaces page like Arc's · M · mockup 04b · decided: B (Q7)

- **What changes:** changing Space moves whole pages, as in Arc, with the colour following along.
  Today the list just swaps.
- **What moves:** every Space's list is a **page as wide as the sidebar**: 308 px here, the 292 px
  content column plus its two 8 px insets, so neighbouring pages' rows are 16 px apart. The pages
  sit on one horizontal strip inside a fixed clip viewport (the content column). A pick moves the
  strip one page per Space; a jump passes through the pages in between. The window tint and the dot
  pill (already animated) follow. **Not moving:** Essentials, the URL pill and the bottom strip
  (Space dots, Downloads, +). Exception, as in Arc: if the next Space is on another profile, the
  Essentials grid slides with the page on the same spring.
- **Spec (pick):** `Motion.springPager`, Arc's critically damped spring (response 0.205 s,
  ω ≈ 30.6 rad/s) → **277 ms** on `criticalCurve`: 81 % there at 100 ms, ≈97 % at 170 ms, 99 % at
  220 ms. No fade. `workspaceAccent`'s `ColorAnimation` uses the same 277 ms and curve instead of
  200 easeInOut.
- **Spec (swipe):** the neighbour page is drawn live one page away while the fingers move; 1:1
  tracking, rubber band 0.15 past the ends (Ardia); on release the strip settles on the same
  spring starting from the finger speed (a `SpringAnimation` tuned to ω ≈ 30.6 rad/s, ζ 1, which
  the curve check verifies). Past half a page or a flick over 0.8 pages/s changes Space (Cra). The
  tint blends with swipe progress (Wren `space-blend.ts`).
- **Reduced motion:** 120 ms cross-fade, no slide.

**The artifact Erik saw in the first B clip, and the fix.** In that clip the active tab pill was
cut flat by the sidebar's right edge, and a small rounded stub of the neighbouring page's pill
showed at the left edge beside "GitHub · ravel pull requests". **Cause, in the mockup:** each page
sat 8 px to the right of the clip (the list kept its 8 px offset inside a clip that had lost the
matching −8 px margin). So the right 8 px of every page, the pill's rounded end included, was cut
off, and the last 8 px of the previous page showed at the left. Because of that offset it happened
even at rest, not only mid-slide. Mid-slide a second cause added to it: any pill crossing the clip's
hard edge is cut flat.
**Fixed in the mockup** (`lib/space-switch.js`, clips re-rendered):
1. Each page sits exactly on the content column at rest, and page pitch is the full sidebar width
   (308 px), so there's a 16 px gap between neighbours' content.
2. While moving, the viewport's left and right edges feather: content fades over the last 16 px
   before the edge instead of being cut flat. The feather width is `min(16 px, distance the arriving
   page still has to go)`, so it is 0 at rest and nothing at rest is ever faded.
3. Slivers are hidden: a page with less than 24 px inside the viewport is invisible, and it ramps
   to full over the next 56 px (full from 80 px). Leaving and arriving pages never show a stub.
4. The strip moves in whole pixels.

Before/after at the frame Erik flagged: `docs/design/rav-53/clips/04b-artifact-before-after.png`
(left: the old clip, pill cut flat and stub at the left; right: the fixed clip at the same moment).

**How the real QML avoids it** (batch 3):
1. **Clip on the list container, inside the glass.** `SpaceStrip.qml`: a viewport `Item` at the
   content column (`x: Theme.sidebarInset`, `width: sidebar width − 2 × inset`), between the
   Essentials and the bottom strip, `clip: true`. The viewport never moves; the strip moves inside
   it. A page's rect equals the viewport's rect at rest, which `--verify-motion` asserts:
   `page.x === 0` and the active pill's mapped rect lies inside the viewport.
2. **Feather and rounded corners in one cheap pass, only while moving.** `layer.enabled:
   strip.moving` on the *viewport* (which does not move, so this is not a layer on a moving item)
   with a tiny `ShaderEffect` (`shaders/spaceviewport.frag`, built with qsb): an 8 px corner radius
   and the edge feather (uniform `featherPx = min(16, |arriving page offset|)`). That is one
   292 × 610 texture per frame on the render thread and no GUI-thread work. At rest the layer is
   off and plain `clip: true` is exact, because no content reaches the corners.
3. **Pixel-snapped translation.** One `NumberAnimation` drives `strip.offset` on the GUI thread (a
   single property, ≈0.01 ms a frame) and `strip.x: Math.round(offset * dpr) / dpr`. Text and
   hairlines then never land on half pixels. This is the one place a `NumberAnimation` is chosen
   over an `XAnimator`: an Animator can't snap, and one binding is cheap.
4. **Blur source held still.** The glass blur (compositor `ext-background-effect` or the in-app
   backdrop) samples only what is behind the sidebar panel. The strip is a child of the glass's
   content layer, above the blur, never its source. The tint change animates the glass fill
   colour, not the blur.
5. **Essentials, URL pill and bottom strip outside the moving layer.** They are siblings of the
   viewport, not children of the strip, so they can't jitter. For the other-profile case the
   Essentials grid gets its own `XAnimator` on the same spring.
6. **Layers, and never both or neither.** The leaving page (and any page passed through on a jump)
   is a `ShaderEffectSource { live: false }` snapshot, captured once. The arriving page is live,
   and its delegates are created and its first frame drawn *before* the strip starts moving (Cra's
   `beginSpaceSettle`). The leaving snapshot is released when the settle ends. Per-page opacity
   follows the sliver rule (at most 3 small bindings).
7. **Checks.** `--record-motion` scenarios `space-pick`, `space-jump` and `space-swipe`, each
   frame traced. Fail if: a page's `x` isn't whole device pixels; a page with under 24 px visible has
   opacity > 0; the active pill crosses a viewport edge while `featherPx < min(16, lead)`; any frame
   has neither a fully visible page nor two pages whose visible widths add up to the viewport's
   (±1 px); or the Essentials, URL pill or bottom strip move by any amount in a same-profile
   switch. `--verify-motion`: p95 ≤ 2 ms GUI-thread time with 200 tabs after the first frame (the
   delegate-creation frame is reported separately and must stay under 8 ms).

- **Frame risk:** medium, as before. The snapshot is one 292 × 610 render pass, and the feather
  layer is render-thread only. The real cost is creating the arriving page's delegates, which
  happens before the slide starts.

### 5. Folders open with a cascade · S–M · mockup 05

- **What changes:** opening a folder looks like it unfolds; closing tucks the tabs away.
- **Spec:** rows below (`displaced`) move `Motion.listMove` **220 ms** on
  `Motion.snappyCurve [0.2, 0.9, 0.25, 1]` (Cra's `.snappy`). Children (`add`): `y` from −6 px to 0
  and opacity 0 → 1 (160 ms emil), each delayed `min(index × 14, 84)` ms
  (`staggerStep`/`staggerMax`, the existing folder-grid values) via `ViewTransition.index`.
  Close (`remove`): children fade 90 ms easeIn and rise 4 px; rows below come up 220 ms snappy.
  Chevron and folder lid unchanged.
- **Reduced motion:** rows jump; children fade 120 ms together.
- **Frame risk:** low to medium. `displaced` animates `y` on the GUI thread for each visible row
  (~0.01 ms each). Check with 200 tabs; the stagger cap keeps long folders from trickling.

### 6. Tabs grow in and fold away · M · mockup 06

- **What changes:** a new tab makes room before it appears; a closed tab slides away and its gap
  folds shut. Nothing jumps.
- **Spec (add):** the new row's room opens over `Motion.rowGrow` **180 ms** emil while it fades in
  over `rowFadeIn` **140 ms** from `rowFadeDelay` **+50 ms** (Wren `ROW_IN`). Rows below:
  `displaced`, same 180 ms. The pill glides in (item 1). The background-spawn glow stays.
- **Spec (close / middle-click / archive):** the row fades over `rowFadeOut` **120 ms** on
  `Motion.leaveCurve [0, 0, 0.58, 1]` and slides 8 px left; its room folds over `rowFold`
  **200 ms** emil from `rowFoldDelay` **+60 ms** (`ListView.delayRemove`). If it was active, the
  pill glides to the next tab.
- **Cheaper variant:** if animating row heights costs too much, keep heights fixed and animate only
  `displaced` y (rows below slide up). It looks nearly the same.
- **Reduced motion:** at once; 120 ms fade.
- **Frame risk:** medium. A changing delegate height relayouts the ListView every frame. Measure
  with 200 tabs and use the cheaper variant if it goes over budget.

### 7. Command palette arrives; selection glides · S · mockup 07

- **What changes:** the palette eases in like every other card, results arrive in a quick
  cascade, the highlight glides as you arrow, and Tab into a scope gives a small physical dip.
- **Spec:** open: opacity 0 → 1, scale 0.98 → 1 (`transformOrigin: Item.Top`), y −4 → 0,
  **140 ms** emil. On open only, the first 6 rows fade in and rise 4 px, 12 ms apart. While
  typing, rows follow RAV-51's search rules (kept rows still, new rows fade 90, `displaced` 140).
  Selection: one highlight glides **120 ms** `snappyCurve` (`highlightFollowsCurrentItem: false`
  + `Behavior on y`). Tab into a scope: the card dips to **0.97 and back over 120 ms** (40 % down,
  60 % up, emil; Arc 0.95 over 100 ms), and the scope chip slides 6 px in over 140. Close: 90 ms
  easeIn to 0.98.
- **Reduced motion:** card and rows fade 120; highlight jumps; no dip.
- **Frame risk:** none.

### 8. Tabs travel to their new home · M · mockup 08

- **What changes:** pin, unpin, add to Essentials, move into a folder, drop after a drag, or pull a
  tab out of a split, and the tab visibly flies to its new place. Today it vanishes and reappears.
- **What moves:** a lightweight `TravelGhost` (favicon + title, not an FBO), from the old scene
  rect to the new one. The destination stays hidden until the ghost lands. Source and destination
  gaps open and close with the same `displaced` timing.
- **Spec:** `Motion.travel` **220 ms** `snappyCurve` (Wren `arrival.ts` 220). Mid-flight lift:
  scale +1.5 % and a soft shadow, peaking halfway. Row → tile: x, y, width, height and radius
  (8 → 10) morph together; the title fades out in the first 80 ms; the favicon moves to the tile's
  centre. Tile → row is the reverse.
- **Reduced motion:** no flight; the destination fades in over 120 ms.
- **Frame risk:** low. One ghost item; `x/y` via Animators, `width/height` via `NumberAnimation`.
  Needs a "where is tab N drawn now?" lookup across `SidebarList`, `EssentialsGrid` and
  `FolderTileGrid` (`rowItemForKey` already exists for rows).

### 9. Loading you can feel · S–M · mockup 09

- **What changes:** you can tell "waiting for the server" from "loading", and the line never sits
  frozen at 80 %.
- **Spec:** **Waiting** (navigation started, no response yet): a 28 px segment in the middle of the
  2 px line breathes 0.25 ↔ 0.8 opacity over `Motion.loadPulsePeriod` **1600 ms** InOutSine
  (Arc's waiting pill). **Loading** (first response): the segment's left edge runs to 0 in 180 ms
  emil while its right edge eases to the real progress, 250 ms emil per update (simulated progress
  as today until `loadProgress` exists); a 26 × 12 px soft glow (an `Image`, not a shader) rides
  the head. **Done:** fill to 100 % in 120 ms, then shrink to the centre and fade over 240 ms emil
  (Arc's finish). Reload turns to Stop only after **500 ms** (Arc's `stopDelay`), so quick loads
  never flash ✕.
- **Reduced motion:** no breathing or glow; the line steps to progress and fades.
- **Frame risk:** low if the line is a fixed-width bar moved by `x` and `scale` (Animators) rather
  than a `width` animation. The breathing loop runs only while the window is focused and visible,
  never under reduced motion, and isn't motion-scaled (Cra #1068: idle loops cost power).

### 10. Peek grows out of the link · A: S now, B: L later (decided, Q5) · mockup 10

- **What changes:** a Peek visibly comes from the link you clicked and goes back into it, so you
  always know what it is and where it came from.
- **Step A (now):** the existing Peek is its own Wayland window. A Wayland client can't move its
  own window or know where it sits on screen, so animate inside it: map the window transparent,
  then the card goes from scale 0.94 and opacity 0 to 1 in **180 ms** emil; the side buttons pop
  on `Motion.springPop` (0.32 s, ζ 0.7) from 0.4, **50 ms** apart. Close: 130 ms easeIn to 0.96
  and fade, then unmap.
- **Step B (with an in-window Peek for Shift-click and pinned-tab links; to be filed as its own
  NullBee issue, not part of RAV-53):** Arc's
  numbers via Cra. Frame from the link's rect to the card (inset 5.5 % per side, min 16 px, plus
  48 px on the right for the buttons): centre and width **205 ms** outCubic from +16 ms; height
  **210 ms** outCubic from +28 ms. A picture of the link fills the frame and fades over 75 ms.
  The page behind dims to 45 % black (25 % light) in 180 ms. The page inside is laid out once at
  the card's final size and only scaled while growing (no relayout per frame). Buttons pop as in
  step A from +120 ms. Close: back to the link's current rect in **160 ms** on
  `[0.25, 0.25, 0.5, 1]`, the link picture fading back from +70 ms over 90 ms, buttons gone in
  50 ms, page behind back over 200 ms. With no link rect (closed shadow root, busy page), grow from
  a 20 px square at the click, as Cra does.
- **Reduced motion:** card fades in and out over 150 ms, no growth.
- **Frame risk:** low. The web view texture is scaled by the scene graph.

### 11. Download flight and landing ripple · M

- **Spec:** on a download started by a click, a 22 px accent badge with the download glyph pops at
  the pointer (0.6 → 1.1 → 1, 220 ms `popCurve`), then flies to the Downloads button on a parabola
  (x linear; y peaks 90 px above the start; `PathAnimation` on a `PathQuad`), **400 ms** total
  (decided, Q6; Ardia's 400; Arc's 1.1 s is too long for every day). Over the last 160 ms it shrinks to 0.45 on
  `[0.3, 0, 1, 1]` (Wren's "taken in"). On landing, a ring around the button grows 1 → 1.8× and
  fades over 450 ms emil, and `AnimatedDownloadIcon.pulse()` fires. With the sidebar hidden, fly
  to the collapsed edge pill.
- **Reduced motion:** no flight; only the ring.
- **Frame risk:** low (two items; the path animation is a cheap GUI-thread tick).

### 12. Drag reorder feels physical · S

- **Spec:** the insertion line glides to its new place in 90 ms emil (today it jumps); rows either
  side nudge 3 px apart (Arc); the drag gap opens and closes in `Motion.gapSlide` **125 ms**
  ease-out (Dia via Cra) instead of 140 easeInOut; on drop the row lands from where you let go
  (item 8's ghost, 220 snappy) instead of popping; lifting a row scales the ghost to 1.02 with a
  shadow over 120 ms.
- **Reduced motion:** no nudge or glide; the line jumps.
- **Frame risk:** low.

### 13. Toasts arrive on a spring · S

- **Spec:** `ToastBanner`/`FullscreenToast`: y +8 → 0 and scale 0.96 → 1 on `springPop`
  (Subtle: 477 ms), opacity 100 ms emil; leave 120 ms `leaveCurve` to 0.98. A repeated toast
  "jumps" to `Motion.jumpScale` and back (Wren's `JUMP`): 1.04 on `springPop` for Subtle, 1.07 for
  Playful; for None, 1.03 up and back as two 90 ms emil tweens, which never overshoot.
- **Reduced motion:** fade only. **Frame risk:** none.

### 14. Reveal the active row · S

- **Spec:** when the active tab changes to a row outside the viewport (Ctrl+Tab, a palette pick, a
  background tab Ravel reveals), scroll just enough to show the whole row over 220 ms
  `snappyCurve`; never scroll if it's already in view (Arc). For jumps over two viewports, jump to
  one viewport away first, then animate.
- **Reduced motion:** instant. **Frame risk:** medium (newly visible delegates are created while
  scrolling); the distance cap bounds it.

### 15. Split view: panes settle in, drop zones preview · S

- **Spec:** keep the layout instant (Arc does). After a new pane's first frame, its content fades in
  over 120 ms while scaling 0.985 → 1 about its centre (texture only). When tab-to-canvas split
  drops arrive (Wren's idea), the preview is 6 px inset, radius 20, and fades in 100 ms (Ardia).
- **Reduced motion:** none. **Frame risk:** none (texture scale).

### 16. Menus and popovers open from where you clicked · S

- **Spec:** `PopoverCard.transformOrigin` follows the anchor point (the pointer for context menus,
  the anchor edge for button menus) instead of the card's own top. The row highlight is one
  Rectangle gliding 90 ms emil between rows. Submenus slide in from x ±4. The Downloads list rows
  rise 5 px, 25 ms apart, bottom first (Arc).
- **Reduced motion:** fades only. **Frame risk:** none.

### 17. Sleep and wake feedback · S

- **Spec:** a tab falling asleep: its favicon cross-fades to a greyscale copy at 60 % over 600 ms
  `leaveCurve` (Wren greys rather than just fades); the frost dot pops in (`iconPop`). Waking
  (clicking a frozen tab): the favicon "thaws" 0.9 → 1 on `springPop` while colour returns over
  200 ms. Build the grey favicon in C++ when the favicon is cached, so no shader or layer is
  needed. The RAV-48 hover meter ships with the motion already designed for it.
- **Reduced motion:** colour change only. **Frame risk:** none.

### 18. Media card track change · S

- **Spec:** artwork and title cross-fade over 160 ms, the incoming artwork rising from 0.4 opacity
  and scale 0.96 → 1 (Ardia `SWITCH_MS`/`SWITCH_FROM`).
- **Reduced motion:** 120 ms cross-fade. **Frame risk:** none.

---

## 4. Token proposal (`shell/qml/Motion.qml`)

Additions only; every existing token keeps its name and value except where noted.

```qml
// ---- RAV-53 motion modes (Q1, decided) ----
// config.toml motion.mode: "system" (new default: follow the desktop), "full", "reduced", or "off" (file only).
// RavelConfig resolves "system" to "full" or "reduced" from the desktop setting (notes below) and
// exposes the result as effectiveMotionMode; it updates live when the desktop setting changes.
// "full": everything. "reduced": fades and colour changes only (≤ 150 ms), no movement, scale or
// springs. "off": everything instant.
readonly property string mode: RavelConfig.effectiveMotionMode    // "full" | "reduced" | "off"
readonly property bool reducedMotion: mode !== "full"        // unchanged meaning: no movement
readonly property bool fadesAllowed: mode !== "off"
function ms(d)   { return mode === "full" ? Math.round(d) : 0 }                       // movement (unchanged behaviour)
function fade(d) { return mode === "full" ? Math.round(d) : (mode === "reduced" ? Math.min(Math.round(d), 150) : 0) }

// ---- RAV-53 curves (Easing.BezierSpline) ----
readonly property var snappyCurve: [0.2, 0.9, 0.25, 1.0, 1.0, 1.0]    // list moves, travel, reveal scroll (Cra .snappy)
readonly property var slideCurve:  [0.25, 1.0, 0.5, 1.0, 1.0, 1.0]    // docked sidebar (Wren EASE_SLIDE)
readonly property var hideCurve:   [0.14, 0.0, 0.53, 1.0, 1.0, 1.0]   // hover sidebar leaving (Arc)
readonly property var drawerCurve: [0.32, 0.72, 0.0, 1.0, 1.0, 1.0]   // drawers, Peek growth (Wren EASE_DRAWER)
readonly property var leaveCurve:  [0.0, 0.0, 0.58, 1.0, 1.0, 1.0]    // fades that must be seen going (Wren EASE_LEAVE)
readonly property var outCubicCurve: [0.215, 0.61, 0.355, 1.0, 1.0, 1.0]
readonly property var peekCloseCurve: [0.25, 0.25, 0.5, 1.0, 1.0, 1.0] // Arc's near-linear way back

// ---- RAV-53 spring shapes, as exact multi-segment BezierSpline curves ----
// Generated by docs/design/rav-53/tools/spring-bezier.mjs (error ≤ 0.4 % of travel), so springs run on
// Animators (render thread) instead of QML's GUI-thread SpringAnimation. A spring's normalized shape
// depends only on its damping ratio ζ; its response only sets the duration. So six shapes cover
// every spring below, and each spring token is a (duration, shape) pair.
readonly property var criticalCurve: [0.012,0,0.0239,0.0151,0.0359,0.0379,0.0602,0.0842,0.0845,0.1603,0.1088,0.236,0.1419,0.339,0.1751,0.4421,0.2082,0.5269,0.2487,0.6309,0.2893,0.7099,0.3299,0.7686,0.3771,0.8368,0.4242,0.879,0.4714,0.9083,0.5246,0.9414,0.5779,0.9585,0.6311,0.9699,0.6899,0.9826,0.7488,0.9881,0.8076,0.9917,0.8718,0.9956,0.9359,1,1,1]   // ζ 1.0: no overshoot
readonly property var zeta080Curve: [0.012,0,0.0239,0.015,0.0359,0.0387,0.0602,0.0869,0.0845,0.1695,0.1088,0.255,0.1419,0.3715,0.1751,0.4929,0.2082,0.5922,0.2487,0.7137,0.2893,0.8042,0.3299,0.8657,0.3771,0.9373,0.4242,0.9724,0.4714,0.9916,0.5246,1.0133,0.5779,1.0156,0.6311,1.0151,0.6899,1.0146,0.7488,1.0102,0.8076,1.0073,0.8718,1.0041,0.9359,1,1,1]    // 1.5 % past
readonly property var zeta072Curve: [0.012,0,0.0239,0.0178,0.0359,0.0458,0.0602,0.1029,0.0845,0.2008,0.1088,0.3003,0.1419,0.4361,0.1751,0.5742,0.2082,0.6816,0.2487,0.8131,0.2893,0.9013,0.3299,0.9542,0.3771,1.0156,0.4242,1.0332,0.4714,1.0374,0.5246,1.0422,0.5779,1.031,0.6311,1.0226,0.6899,1.0134,0.7488,1.0062,0.8076,1.0027,0.8718,0.9989,0.9359,1,1,1]    // 3.8 % past
readonly property var zeta070Curve: [0.012,0,0.0239,0.0186,0.0359,0.0481,0.0602,0.1079,0.0845,0.2105,0.1088,0.3143,0.1419,0.4558,0.1751,0.5986,0.2082,0.7078,0.2487,0.8415,0.2893,0.9279,0.3299,0.9773,0.3771,1.0347,0.4242,1.0462,0.4714,1.046,0.5246,1.0457,0.5779,1.0312,0.6311,1.0214,0.6899,1.0105,0.7488,1.0036,0.8076,1.0006,0.8718,0.9974,0.9359,1,1,1]    // 4.6 % past
readonly property var zeta055Curve: [0.012,0,0.0239,0.0289,0.0359,0.0741,0.0602,0.166,0.0845,0.3219,0.1088,0.4688,0.1419,0.6691,0.1751,0.8489,0.2082,0.9585,0.2487,1.0928,0.2893,1.1302,0.3299,1.126,0.3771,1.1211,0.4242,1.0705,0.4714,1.0386,0.5246,1.0026,0.5779,0.9864,0.6311,0.9843,0.6899,0.9821,0.7488,0.9915,0.8076,0.9962,0.8718,1.0013,0.9359,1,1,1]    // 12.6 % past
readonly property var zeta045Curve: [0.012,0,0.0239,0.0425,0.0359,0.1079,0.0602,0.2407,0.0845,0.462,0.1088,0.6502,0.1419,0.9068,0.1751,1.0932,0.2082,1.1635,0.2487,1.2496,0.2893,1.1862,0.3299,1.1195,0.3771,1.042,0.4242,0.9751,0.4714,0.9617,0.5246,0.9467,0.5779,0.9766,0.6311,0.992,0.6899,1.0091,0.7488,1.0102,0.8076,1.0065,0.8718,1.0025,0.9359,1,1,1]    // 20.5 % past

// Springs that never bounce, at every Bounce level (a press, a page move or a list move that
// overshoots reads as a wobble, not as life):
readonly property int springPress:  ms(162)   // response 0.12 s, ζ 1.0, on criticalCurve (Ardia PRESS)
readonly property int springPager:  ms(277)   // response 0.205 s, ζ 1.0, on criticalCurve (Arc's pager; Q7: B, item 4)

// ---- RAV-53 Bounce (Q4, decided: adjustable; §4.1) ----
// config.toml motion.bounce: "none" | "subtle" (default) | "playful". Every token below is a binding,
// so changing the setting takes effect on the next animation that starts, with no restart.
// Reduced/Off motion ignore it (no springs at all there).
readonly property string bounce: RavelConfig.motionBounce
readonly property var bounceSets: ({
    //            release (ms, shape)            pop (ms, shape)              reveal (ms, shape)            icon pop curve                    jump  reveal margin
    none:    { release: 297, releaseCurve: criticalCurve, pop: 378, popShape: criticalCurve, reveal: 243, revealCurve: criticalCurve, iconPop: [0.22, 1.0, 0.36, 1.0, 1.0, 1.0], jumpScale: 1.03, revealMarginPx: 0 },
    subtle:  { release: 518, releaseCurve: zeta055Curve,  pop: 477, popShape: zeta070Curve,  reveal: 268, revealCurve: zeta080Curve,  iconPop: [0.34, 1.56, 0.64, 1.0, 1.0, 1.0], jumpScale: 1.04, revealMarginPx: 8 },
    playful: { release: 716, releaseCurve: zeta045Curve,  pop: 666, popShape: zeta055Curve,  reveal: 320, revealCurve: zeta072Curve,  iconPop: [0.34, 1.75, 0.64, 1.0, 1.0, 1.0], jumpScale: 1.07, revealMarginPx: 14 }
})
readonly property var _bounce: bounceSets[bounce] || bounceSets.subtle
readonly property int springRelease: ms(_bounce.release)          // release after a press
readonly property var springReleaseCurve: _bounce.releaseCurve
readonly property int springPop: ms(_bounce.pop)                  // toasts, Peek buttons, frost dot, wake
readonly property var springPopCurve: _bounce.popShape
readonly property int springReveal: ms(_bounce.reveal)            // hover sidebar reveal
readonly property var springRevealCurve: _bounce.revealCurve
readonly property var popCurve: _bounce.iconPop                   // EXISTING token (icons, drop pops, Space dot, copy check), now follows Bounce
readonly property real jumpScale: _bounce.jumpScale               // repeated toast
readonly property int revealMarginPx: _bounce.revealMarginPx      // extra glass behind the reveal's swing

// ---- RAV-53 durations ----
readonly property int pillGlide: ms(165)        // active tab pill (Ardia GLIDE_MS)
readonly property int listMove: ms(220)         // rows displaced, folder children, travel (Cra 0.22)
readonly property int travel: listMove
readonly property int gapSlide: ms(125)         // drag gap and insertion nudge (Dia via Cra)
readonly property real gapNudgePx: 3
readonly property int rowGrow: ms(180)          // Wren ROW_IN height
readonly property int rowFadeIn: fade(140)
readonly property int rowFadeDelay: ms(50)
readonly property int rowFadeOut: fade(120)
readonly property int rowFold: ms(200)          // Wren ROW_OUT height
readonly property int rowFoldDelay: ms(60)
readonly property int staggerStep: folderTileStagger      // 14
readonly property int staggerMax: folderTileStaggerMax    // 84
readonly property real pressScaleRow: 0.985
readonly property int sidebarDock: ms(160)      // replaces sidebarCollapse 220 / sidebarExpand 260
readonly property int sidebarHide: ms(110)      // hover sidebar leaving
readonly property int pagerFeatherPx: 16        // Space pager: soft viewport edge while moving (item 4)
readonly property int pagerSliverHidePx: 24     // a page with less than this inside the viewport is hidden
readonly property int pagerSliverFullPx: 80     // ... and fully shown from this much
readonly property int selectionGlide: ms(120)   // palette and list highlights
readonly property int menuGlide: ms(90)
readonly property int scopeDip: ms(120)
readonly property real scopeDipScale: 0.97
readonly property int loadPulsePeriod: 1600     // NOT scaled: loops are gated, never 0 ms
readonly property int loadStep: ms(250)
readonly property int loadHandoff: ms(180)
readonly property int peekGrow: ms(205)
readonly property int peekGrowHeight: ms(210)
readonly property int peekHeightLag: ms(12)
readonly property int peekVeil: ms(180)
readonly property int peekShrink: ms(160)
readonly property int flight: ms(400)          // Q6, decided
readonly property int flightTakenIn: ms(160)
readonly property int ripple: ms(450)
readonly property int reducedFade: 120          // what reduced mode uses instead of a movement

// ---- RAV-48 hover meter (designed there, not yet in this file) ----
readonly property int meterIn: fade(140)
readonly property int meterDelay: ms(40)
readonly property int meterSwap: fade(90)
readonly property int chipSelect: fade(140)
```

Notes:

- `sidebarCollapse` and `sidebarExpand` become aliases of `sidebarDock` so `ChromeHost.qml` and
  `Main.qml` need no structural change.
- Existing fade-type tokens (`hoverIn/Out`, `iconFadeIn/Out`, `popoutIn/Out` opacity parts) can
  move to `fade()` one component at a time; nothing changes until a component opts in.
- **Desktop setting (Q1, decided):** with `motion.mode = "system"` (the new default), read
  `org.gnome.desktop.interface enable-animations` through the XDG Settings portal
  (`org.freedesktop.portal.Settings`, live via `SettingChanged`) and `[KDE] AnimationDurationFactor`
  from `kdeglobals` (live via the file watcher). `false` or `0` gives `"reduced"`, anything else
  `"full"`; with neither available, `"full"`. An explicit `"full"`, `"reduced"` or `"off"` in
  `config.toml` wins. Existing configs that say `mode = "full"` keep Full, because the user (or the
  old default writer) chose it; only a missing key means System. This is plain XDG/KDE plumbing,
  no distro coupling.
- QML's `SpringAnimation` (GUI thread) stays only for things a finger is driving (swipe release),
  where the start velocity matters.

### 4.1 Bounce setting (Q4, decided: adjustable)

Erik's decision: bounce is a setting with three levels, **None / Subtle / Playful**, default
**Subtle**. It is driven by the `Motion.qml` spring tokens above, so it changes live with no restart.
Reduced motion still means fades only, whatever Bounce says.

**Config.** `config.toml`:

```toml
[motion]
mode = "system"     # "system" | "full" | "reduced" ("off" is accepted in the file only)
bounce = "subtle"   # "none" | "subtle" | "playful"
```

An invalid value fails config validation like `motion.mode` does today
(`invalid motion.bounce 'x'`, `RavelConfig.cpp` next to the `motion.mode` check) and the shell keeps
`"subtle"`. `RavelConfig` gets `motionBounce` (property + `motionBounceChanged`) and
`setMotionBounce(QString)`, written through `ConfigTomlEditor` like `setMotionMode`, plus
`effectiveMotionMode` for Q1. The Rust schema must change in the same batch, because
`MotionConfig` is `deny_unknown_fields` and raveld/ravel-cli would otherwise reject a config with
`bounce` in it: in `crates/ravel-ipc/src/config.rs`, `MotionMode` gains `System` as the new
`#[default]`, a new `MotionBounce { None, Subtle (default), Playful }` field joins `MotionConfig`,
and the known-keys table becomes `("motion", &["mode", "bounce"])`, with parse tests for both.

**Settings (RAV-51 layout).** Settings › Appearance › **Motion** card, which today holds one row.
It becomes two rows; Bounce sits directly under Motion:

| Row | Control | Copy | TOML |
|---|---|---|---|
| Motion | `SettingsSegmented`: **System · Full · Reduced** | Title "Motion". Subtitle "Turn animations down." When System is selected the subtitle reads "Following your desktop: Full." or "Following your desktop: Reduced." | `motion.mode` |
| Bounce | `SettingsSegmented`: **None · Subtle · Playful** | Title "Bounce". Subtitle "How much things spring as they settle." When motion is reduced (picked, or from the desktop): the row is disabled (`rowEnabled: false`), keeps showing the saved choice, and the subtitle reads "Off while motion is reduced." | `motion.bounce` |

- The Motion row's segmented control gains **System** first, the same pattern as Theme
  (System / Dark / Light). A file value of `"off"` still displays as Reduced and is never
  overwritten unless clicked (RAV-51 §2.6 A).
- The Motion row loses `showDivider: false`; the Bounce row gets it (last row in the card).
- Object names: `settingsRow_motion_bounce`, `settingsControl_motion_bounce`.
- Search index (`SettingsIndex.js`), next to `motion_mode`:
  `{ id: "motion_bounce", page: "appearance", card: "Motion", title: "Bounce",
  desc: "How much things spring as they settle.", keywords: ["spring", "overshoot", "wobble",
  "playful", "animation"], key: "motion.bounce", kind: "segmented" }`, with
  `case "motion_bounce": return labelFor(cfg.motionBounce, [])`.
- Picking a level gives instant feedback on the control itself: the segmented thumb slides on
  `Motion.quick` as today, then gives one `popCurve` pop (1 → 1.04 → 1), which uses the level just
  picked, so you feel the difference immediately. (None: no pop.)

**What each level does.** Only the bounce-driven tokens change; durations of glides, list moves,
the sidebar dock, Space switches and fades are the same at every level.

| Token | None | Subtle (default) | Playful |
|---|---|---|---|
| `springRelease` (rows and tiles let go) | response 0.22 s, ζ 1.0 → 297 ms, no swing | 0.28 s, ζ 0.55 → 518 ms, swings 12.6 % of the 1.5 % press (≈0.2 % of a row) | 0.32 s, ζ 0.45 → 716 ms, swings 20.5 % (≈0.3 %) |
| `springPop` (toasts, Peek buttons, frost dot, tab wake) | 0.28 s, ζ 1.0 → 378 ms | 0.32 s, ζ 0.7 → 477 ms, 4.6 % past (Peek buttons from 0.4 peak at 1.028) | 0.36 s, ζ 0.55 → 666 ms, 12.6 % past (peak 1.076) |
| `springReveal` (hover sidebar) | 0.18 s, ζ 1.0 → 243 ms, lands exactly | 0.2 s, ζ 0.8 → 268 ms, ≈4 px past (Arc) | 0.22 s, ζ 0.72 → 320 ms, ≈11 px past |
| `popCurve` (icons, drop pops, Space dot, copy check) | `[0.22, 1, 0.36, 1]`, no overshoot | `[0.34, 1.56, 0.64, 1]` (today's), peak 1.098 | `[0.34, 1.75, 0.64, 1]`, peak 1.16 |
| `jumpScale` (repeated toast) | 1.03 as two 90 ms tweens | 1.04 on `springPop` | 1.07 on `springPop` |
| `revealMarginPx` (glass behind the reveal's swing) | 0 | 8 | 14 |
| Never bounce, any level | `springPress`, `springPager`, `pillGlide`, `listMove`, `travel`, `sidebarDock`, `selectionGlide`, all fades | same | same |

None is "everything settles exactly where it lands", not "everything is slower": its springs are a
little shorter than Subtle's because they have no swing to wait out. Playful stays within the
2 ms budget: it changes curves and durations, not the number of animated items.

**Live switching.** Every bounce token is a QML binding on `RavelConfig.motionBounce`.
`Behavior`/`Transition` animations read `duration` and `easing.bezierCurve` when they start, so the
next animation uses the new level, and one already running finishes on the old one. The Animators
keep running on the render thread either way. No component needs to listen for the change.

**Checks (batch 1).** `--verify-settings` gains: picking each Bounce segment writes
`motion.bounce`, and `Motion.springPop`, `Motion.springPopCurve` and `Motion.popCurve` change
without a restart; with motion Reduced the row is disabled and shows "Off while motion is reduced.";
an invalid file value keeps Subtle and reports the error. `--verify-motion` runs the `row-press`,
`sidebar-reveal` and `toast` scenarios at all three levels, and their curve checks use the level's
tokens.

### 4.2 Space switch: B, Arc's full-width pager (Q7, decided)

Erik compared both styles from **one scenario** (`docs/design/rav-53/lib/space-switch.js`): the same
three Spaces, the same picks at the same times (Space 1 → 2 at 0.65 s, 2 → 3 at 1.7 s, then a jump
3 → 1 at 2.75 s), Essentials still, and the tint, dot and page following the same spring as the
lists. He **picked B**. Item 4 is the build spec; A stays here for the record.

| | A. Short page slide (not chosen) | **B. Arc-style full-width pager (chosen)** |
|---|---|---|
| Layout | Lists on a strip, 292 + 24 px apart | Every Space is a page the sidebar's full width (308 px: the 292 px column plus 8 px insets), edge to edge, in a fixed viewport at the content column |
| Travel per pick | The new Space starts 47.5 % of a page away (≈150 px) | One whole page per Space: 308 px to a neighbour, 616 px for a jump across one |
| Jump 3 → 1 | Same short slide; Space 2 never shows | Slides through Space 2 |
| Fade | Lists fade by distance (old gone by 87 % of the way) | None, apart from the 16 px edge feather while moving and hidden slivers (item 4) |
| Spring | Critically damped, response 0.23 s → 310 ms | Arc's: critically damped, response 0.205 s (ω ≈ 30.6 rad/s) → 277 ms (`springPager`) |
| Feel | ≈95 % there at 170 ms, short trip | 81 % at 100 ms, ≈97 % at 170 ms, 99 % at 220 ms: a long trip that's mostly over in 4–5 frames at 60 Hz |
| Essentials | Still | Still (same profile). In Arc they slide with the page only when the next Space is on another profile; Ravel's Essentials belong to the profile too, so the same rule applies |
| Tint, dot | Same spring as the lists | Same spring as the strip (Arc's tint settles on the strip's spring) |
| Reduced motion | 120 ms cross-fade | 120 ms cross-fade |
| Swipe | Neighbour shown at the short offset, then the same glide | Neighbour shown a full page away, 1:1, rubber band at the ends, settle on `springPager` from the finger speed (this is exactly what Arc does) |

**How B was measured** (from Cra, `docs/arc-reverse-engineering.md` and its code, read at
`69e7793`): Arc's pager is one horizontal group of sidebar-wide pages ("3 × 347 pt pager",
"568pt-wide pager group" for two Spaces). Arc's settle is a critically damped spring at
ω ≈ 30.6 rad/s, i.e. SwiftUI response 0.205 s, "within 1 % of its travel in about 0.2 s"
(`Packages/CraCore/Sources/CraCore/LibrarySwipe.swift:13-22`); Cra's test requires within 1 % by
0.22 s and not before 0.15 s (`Packages/CraCore/Tests/CraCoreTests/LibrarySwipeTests.swift:174`).
Screen recordings show ≈0.17 s of visible motion in 4 distinct frames ("Animation timing, Arc vs
Cra"). "Personal → Side (same profile): header and list slide, the tiles stay still in every
frame. Side → Work (other profile): the tiles slide out with the page" ("Favorites per profile",
Arc 1.171). The window tint settles on the same spring (`LibrarySwipeTests.swift:272-276`).
A jump passes through the pages in between (Cra's `SpacePagerView.settle` starts from
`(shown − index) × width`).

**Clips** (`docs/design/rav-53/clips/`):

| What | Real speed | Quarter speed |
|---|---|---|
| **B, the chosen pager** (artifact fixed) | `04b-space-full-pager.gif`, `04b-space-full-pager.mp4` | `04b-space-full-pager-slow.gif`, `04b-space-full-pager-slow.mp4` |
| A and B side by side, labelled | `04ab-space-compare.gif`, `04ab-space-compare.mp4` | `04ab-space-compare-slow.mp4` (full frames), `04ab-space-compare-slow.gif` (sidebar halves) |
| A alone (not chosen) | `04a-space-short-slide.gif`, `.mp4` | `04a-space-short-slide-slow.mp4` |

Mockups: `04b-space-full-pager.html`, `04a-space-short-slide.html` (`R` shows reduced motion).
`04-space-slide.html` and its clips are the original style-A mockup, kept for the record. Both
styles now use the fixed viewport (content column, no 8 px offset) and the moving-only edge
feather, so the comparison is fair. A's style-specific tokens (`springSpace`, `spaceSlideTravel`,
`spaceSlideGap`) are not built.

---

## 5. Frame budget and headless verification

### 5.1 Rules (in addition to RAV-4 §5.3)

1. **Relative glides.** Anything that follows a moving target (active pill, insertion line, hover
   card) animates an offset to 0, never an absolute position, so concurrent list moves never fight.
2. **Animate geometry of web views only by texture.** Grow/scale the scene-graph node; resize the
   real viewport once (start for growing, end for shrinking).
3. **Snapshots once.** `ShaderEffectSource { live: false }` is captured once per transition and
   released when it ends.
4. **Loops are gated.** Breathing, spinning and pulsing loops run only while their window is focused
   and visible, never under reduced/off, and aren't motion-scaled.
5. **No new layers or `MultiEffect` on moving items.** Glows are pre-rendered `Image`s; greyscale
   favicons are baked in C++.

### 5.2 `ravel-shell --record-motion <scenario> --out <dir>` (deterministic clips)

Headless, same as the existing `--verify-*` modes (`QT_QPA_PLATFORM=offscreen`):

1. Force `QSG_RENDER_LOOP=basic`, so Animators tick on the same clock as everything else.
2. Install a `FixedStepAnimationDriver` (a `QAnimationDriver` subclass) whose `advance()` moves the
   clock exactly `1000 / 120` ms per frame, so every run produces identical frames.
3. A scenario is a small QML/JS script that drives the real shell (set the active tab at frame 30,
   toggle a folder at frame 90 …) through the same objects the `--verify-*` modes use.
4. After each step, `QQuickWindow::grabWindow()` writes `NNNNN.png`. A `trace.json` records the
   watched properties per frame (e.g. `activePill.y`).
5. `ffmpeg` turns the frames into `mp4`/`gif` exactly as `docs/design/rav-53/tools/render.mjs`
   does for the mockups, so real-app clips and mockups can be compared side by side.

**Curve check:** for each scenario, compare the traced property with the analytic curve from the
tokens (same math as `lib/motion.js`). Fail if any frame is off by more than 0.5 px or 2 % of travel.

### 5.3 `ravel-shell --verify-motion` (the 2 ms budget)

Real clock, offscreen, each scenario played 5 times:

- GUI-thread work per frame = time from `QQuickWindow::beforeFrameBegin` to `afterAnimating`
  (animation ticks), plus polish (the gap up to `beforeSynchronizing`), plus `beforeSynchronizing`
  → `afterSynchronizing` (sync blocks the GUI thread in the threaded loop too). Measured with
  `QElapsedTimer`.
- Prints p50 / p95 / max per scenario. **Fails if p95 > 2.0 ms or any frame > 4.0 ms.**
- Runs with a 200-tab Space fixture as well as the default session.
- Exits non-zero on failure and joins the AGENTS.md verification list.

On real hardware (optional, by hand): `QSG_RENDER_TIMING=1` and
`QT_LOGGING_RULES="qt.scenegraph.time.renderloop=true"` on a 120 Hz output.

---

## 6. Build plan

Each batch is one branch (`rav-53-<slug>`), built and checked with the full AGENTS.md suite, then
reviewed by someone else.

### Batch 1: foundations and quick wins (items 1, 2, 3, 13, the Bounce setting)

- **Files:** `shell/qml/Motion.qml` (tokens, `fade()`, modes, bounce sets); `shell/src/config/RavelConfig.{h,cpp}`
  and `ConfigTomlEditor.cpp` (`motion.mode = "system"`, desktop reduce-animations lookup,
  `motion.bounce`); `crates/ravel-ipc/src/config.rs` (`MotionMode::System`, `MotionBounce`);
  `SettingsAppearance.qml` and `SettingsIndex.js` (System segment, Bounce row, §4.1); new `shell/src/motion/MotionHarness.{h,cpp}` and
  `FixedStepAnimationDriver.{h,cpp}`; `shell/src/main.cpp` (`--record-motion`, `--verify-motion`);
  `shell/CMakeLists.txt`; `SidebarList.qml` (shared active pill); `TabRow.qml`, `SplitTabRow.qml`,
  `NewTabRow.qml`, `EssentialTile.qml`, `FolderTile.qml` (press springs; switch on press until RAV-263);
  `ChromeHost.qml`, `Main.qml`, `AnimatedSidebarIcon.qml` (sidebar timings, reveal spring);
  `ToastBanner.qml`, `FullscreenToast.qml`; `AGENTS.md` (add `--verify-motion`).
- **Done when:** all AGENTS.md checks pass; `--verify-motion` passes for scenarios `pill-glide`,
  `row-press`, `sidebar-dock`, `sidebar-reveal`, `toast` (p95 ≤ 2 ms, max ≤ 4 ms, also with 200
  tabs); curve checks pass; `--record-motion` clips of the four items are attached to RAV-53;
  with `motion.mode = "reduced"` only fades remain and with `"off"` nothing moves; the Bounce
  checks in §4.1 pass at all three levels and switching level needs no restart;
  `cargo test --workspace` passes with the new `[motion]` keys; Erik signs off.

#### Built in batch 1b (items 1 and 2): what was decided while building

- **One pill per list.** `ActiveRowPill.qml` sits in `SidebarList`'s `contentItem` under the rows
  and replaces the fill, rim, top highlight and accent halo each `TabRow` drew for itself. It glides
  as specified: `y = row.y + glideK × ΔY` (likewise height, x and width), only `glideK` animates
  (1 → 0, `pillGlide` 165 ms emil), so a list that moves mid-glide moves the destination too.
  `--verify-motion` proves this with `pill-glide-move` (a tab opens above the rows during the glide).
- **What the pill glides between:** tab rows, stacked-pinned rows and collapsed-folder peek rows of
  the same list. **Split rows keep their own active capsule** (as item 1 says), so a switch to or from
  a split row, an Essential, a folder tile or another list fades the pill out at the source and in at
  the target (`Motion.pillFade`, 120 ms emil), exactly as mockup 02 does for the Essential. A Space
  switch or model reset starts fresh (no glide: the pill lays the list out, looks up the active
  tab's row, checks it really holds that tab, and snaps to it); a row whose delegate scrolled away and came back
  snaps.
- **Reduced and Off:** the pill jumps and appears or goes at once (item 1: "jumps; no fade"; mockups
  01 and 02 in reduced mode do the same), so `pillFade` is a movement-class token (`ms(120)`), not
  `fade()`. Nothing scales; rows and tiles show a pressed fill instead.
- **Press springs.** `PressSpring.qml` drives `scale` on a `ScaleAnimator` (render thread; not for
  sidebar rows, see below): down on
  `springPress` + `criticalCurve`, back on `springRelease` + `springReleaseCurve` (Bounce, live).
  Rows (`TabRow`, `SplitTabRow`, `NewTabRow`) go to `pressScaleRow` 0.985, tiles (`EssentialTile`,
  `FolderTile`) to `pressScaleControl` 0.97, and the pill presses with its row. Animators only write
  their value back when they stop, so `--verify-motion`'s curve checks and `--record-motion` set
  `Motion.traceAnimators`, which plays the identical move on a NumberAnimation twin; the budget runs
  and a separate "lands" check use the real Animators.
- **No Animator moves or scales a sidebar row itself (RAV-263).** Rows are shifted by a `transform:`
  (the drag's slot, rows arriving and leaving). An Animator writes the item's whole transform on the
  render thread and doesn't know about that shift, so while one ran the row was drawn at its old
  place, over its neighbour, and its own place was empty. The press spring of rows and the shared pill
  (`PressSpring.targetShifts`), the pop of a drop target and the folder header's scale are therefore
  property animations with the same curves and times. Tiles are placed by `x` and `y`, which an
  Animator does follow.
- **The row reacts on the press, the tab opens on the release (Q3 as changed by RAV-263).** Batch 1b
  opened the tab on the press. That made it impossible to drag a tab without switching to it: a
  press can't know yet whether it will become a drag, so the page you were looking at was gone
  before the drag began, and dropping a tab on it to make a split was not possible. Now the press only
  shows (the row sinks and fills at once), and every action waits for the release: tab rows, stacked
  rows, Essentials, folder tiles, split panes, the Space organizer, modifier clicks, menus.
  - *No timer.* Opening after a short hold would still switch the page under a slow press-then-drag,
    and an ordinary click is let go before any delay long enough to tell the two apart.
  - *Not "switch on press, then go back" either:* it flashes the wrong page, wakes a sleeping tab and
    marks it as used.
  - Tabs opened with the keyboard are not affected.
- **A press that becomes a drag** opens nothing: the page in front stays for the whole drag and after
  it, and a sleeping tab stays asleep. Only a drop that makes a split shows something new, the split.
  Escape, or letting go where nothing can take the tab, changes nothing.
- **The click belongs to the tab that was pressed (`HeldClick.qml`).** The list can change while the
  button is down: a tab arrives or closes above and the row slides away under a still hand, or the row
  is made again (every Essential tile whenever one arrives, a split's panes whenever a title changes).
  So each list keeps one record of what was pressed and where on the screen, and the hand's movement
  is measured on the screen, never against the row. When the row itself is gone, the record sees the
  release and opens the tab. Nothing opens if the tab was closed or the Space changed meanwhile.
- **A click with an unsteady hand is still a click.** Moving less than the drag distance opens the tab,
  also when that ends just off the row. So does a slip long enough to start a drag, or a swap inside a
  split row, when it is let go within 250 ms and the hand is still where the row or pane was pressed.
- **Letting go further away** than that cancels the click.
- **The page's focus comes with the tab, on the release.** In the hover sidebar that dismisses the
  card. `ChromeHost.dismissSidebarPeek` refuses
  while a row, tile or split pane is held down (`HeldClick.holding`; `Sidebar.pointerHeld` feeds `ChromeHost.sidebarPointerHeld`) or a drag is running; a dismissal asked for under a held press runs on its release (not if it became a
  drag). After a drag ends, the card leaves only if the pointer is no longer over it.
- **Popover anchors.** `StackPopover` anchors to the unscaled geometry of the row or tile it opens
  from, so a press never moves it.
- **Checks.** `--verify-motion` adds `pill-glide` (mockup 01's timeline), `pill-glide-move` and
  `row-press` (mockup 02's timeline):
  - curve checks: pill y on emil 165 ms, pill opacity on 120 ms, and row/tile/pill scale on the
    press and release springs at all three Bounce levels. Scale is measured in % of the press
    travel (2 % limit), not px: a row moves ~2 px, too little to tell the levels apart, while their
    release shapes differ by 7–17 %. To prove it, every level's traced release is also held to the
    other two levels' curves and must be rejected (e.g. Bounce Subtle expected, None's spring played);
  - `pill-glide-move` has no curve check of its own (the pill's offset is `glideK × ΔY` by
    construction); it proves the relative glide with "rows move during the glide" plus "pill lands
    on the active row";
  - "opens on the release, not before", "lands on the row", pressed fill, Reduced/Off, and the pointer rules: the real
    Animator lands, release outside, a press that becomes a drag, Ctrl press, middle and
    right presses, the close button, inactive/active pinned and Essential stacks (the picker and a
    second click that closes it), split panes on release, Space organizer rows on release, the pill
    snapping on a Space switch (also when both Spaces' active rows share a list index, one of them
    in a folder), and the hover sidebar (a press keeps the card, a press-and-drag
    completes the reorder with the card up, a plain click dismisses it on the release);
  - the 2 ms budget with the default session and 200 tabs.
  The row scenarios use a fixture of real `data:` pages (the harness waits for their titles); the
  sidebar and toast scenarios switch back to the session's own tab first, so their budgets measure
  what batch 1a measured. (With a fixture page left active, the dock budget at 200 tabs showed a
  single ~5 ms frame: the docked canvas resizes the live page on every frame. That is web view cost,
  not motion, and worth a look when batch 3 touches the canvas.)
  Clips: `rav-53/built/01-*` and `02-*`, side by side with mockups 01 and 02.

### Batch 2: lists that move (items 5, 6, 8, 12, 14)

- **Files:** `SidebarList.qml` (`add`/`remove`/`displaced`, stagger, reveal scroll, insertion line);
  `TabRow.qml`, `TabGroupSection.qml`; `Sidebar.qml` and `DragGhost.qml` (drag gap, landing); new
  `components/TravelGhost.qml`; `EssentialsGrid.qml`, `FolderTileGrid.qml` (travel targets).
- **Done when:** scenarios `folder-open`, `folder-close`, `tab-new`, `tab-close`, `pin`,
  `to-essentials`, `drag-drop`, `reveal-row` pass the budget with 200 tabs; the cheaper `displaced`
  variant of item 6 is used if the height variant fails; clips attached; existing
  `--verify-tile-folders` and `--verify-essentials` still pass.

#### Built in batch 2 (items 5, 6, 8, 12, 14): what was decided while building

- **Step 0: the sidebar reuses its rows** (RAV-55 finding 3). `SidebarList`'s view has
  `reuseItems: true`. Every row delegate (`TabRow`, `SplitTabRow`, `TabGroupSection`,
  `FolderTileGrid` and its tiles, the divider and New Tab rows) resets on `ListView.onPooled` /
  `onReused` whatever isn't bound to model data: the held press and its spring, hover, the hover
  card (`TabHoverPopover.forgetRow`), drag displacement, list-motion values, landing glow, a running
  rename; then it reports its state again and looks the active pill up afresh. Behaviors and mouse
  areas are off while a row sits in the pool, and the click handlers ignore a press the row held
  when it went there (a pooled row stays in the scene and keeps its grab); without that, letting go
  after a Space switch under the pointer clicked the old Space's tab from the new Space's list. A
  drag already under way keeps going.
  **What reuse buys on a Space switch** (`scripts/bench/shell_audit.py spaces --tabs 200
  --switches 20`, medians of 20): first frame after the switch 28.7 → 5.4 ms, longest GUI polish
  25 → 2 ms, settled 205 → 182 ms. The same batch-2 build with `reuseItems: false` measures like
  the old one (28.7 ms, 25 ms), so the gain is the reuse setting. It is not rows being reused:
  Qt builds the new Space's rows before it releases the old ones, so the new rows are still made
  fresh; what's gone is destroying every old row inside the switch frame (they go to the pool and
  are let go later, outside it). Rows scrolled out of view are reused as usual.
  `--verify-motion` checks it ("reuse"): with a row hovered, held down and a folder being renamed,
  a switch to a 30-tab Space and back leaves no row pressed, hovered or renaming, the hover card
  closed, the pill on the active row, and the held press clicks nothing when let go.
- **Item 6 uses the `displaced` variant.** Rows keep their height; the room opens and closes by
  moving the rows below (`addDisplaced` / `removeDisplaced`), and the ListView footer (the "+ New
  Tab" row when tabs open at the bottom) glides the same way. The height variant was not
  budget-tested: animating a row's height in a ListView moves its vertically centred content and
  leaves a `rowGap` jump when the fold ends, so it looks worse before it costs anything.
- **One classifier per model burst.** `SidebarListModel` changes arrive as one synchronous burst
  (removes, header `dataChanged`, inserts). `SidebarList` classifies each row in the burst:
  children of a folder that opened (**cascade in**, staggered `min(i × 14, 84)` ms), of one that
  closed (**cascade out**), a tab that a `TravelGhost` claims (**travel**, hidden at once), and any
  other single row (**grow** / **fold**). Model resets and Space switches are **bulk**: no list
  motion at all, as before.
- **Item 8, travel.** `TravelGhost.qml` (one item over the sidebar, no FBO, no `MultiEffect`) pairs a
  departure and an arrival of the same tab in one burst: pin and unpin (a row move across the
  divider), add to and take out of Essentials (`EssentialsGrid` diffs its model reset), and a drop
  after a drag (`Sidebar.noteDropDeparture`, which lands from where the pointer let go, also when
  the drop changed nothing). Tabs moving in or out of a **tile-grid folder** don't travel (the grid
  rebuilds its tiles); nor do stacks, splits and folders when dragged. The destination is looked up
  again on every frame, so a list that moves under the flight moves the landing spot.
- **Item 12, drag.** The ghost lifts to `dragLiftScale` with its shadow over `dragLift` (120 ms
  emil). The drag gap and the nudges slide on `gapSlide` (125 ms outCubic). A same-Space reorder
  first showed the insertion line; Erik's additions below replace it with the drop slot. The line
  stays for cross-Space drops and for folder drags, and glides there (it remembers where it was
  drawn across the instant every pointer move clears and sets the drop target).
- **Item 14, reveal.** When the active tab changes to a row outside the view, the list scrolls just
  enough to show it (`listMove` 220 ms snappy); farther than two viewports it jumps to one viewport
  away first; a row already in view never scrolls; a flick or drag stops it. Not during bulk
  changes, drags or the Space organizer.
- **Erik's additions (16 Dec), built in the same batch.**
  - **One drop slot for every list drag.** Loose tabs drag like tabs in a folder: a row-sized slot
    (`DropSlot.qml`, accent at 10–12 % with a 1 px rim) opens where the tab will land, the rows below
    it slide down one row on `gapSlide` (125 ms outCubic), and the drop settles into the slot. The
    folder code path does it all (`dragFolderInsertIndex` with no folder means the loose list), so
    there is one copy: into a folder, out of one into the loose list, and across the divider into
    Pinned. Over a row, its top 30 % puts the slot before it and its bottom 30 % after it; the
    middle stays the split (or pinned stack) target. (RAV-263: the middle is now the middle half of
    the row, as on tiles, not 40 %, and a split is ready after 180 ms there, `splitDwellDelay`, not 220.) While the slot is open, hit tests read rows
    where they are drawn, so the row a slot pushed down is still the row under the pointer, and
    over the middle of that row the slot waits there, dimmed, instead of closing (closing it would
    slide the row back out from under the pointer). On drop, the rows the slot already pushed to
    their final place don't move again: `beginSlotSettle` marks them just before the model change,
    so their slot offset drops to 0 in the same frame as their list move (no dip); the rest glide.
    Escape (or a drop outside) closes the slot and everything glides back.
  - **Essentials and tile-grid folders reflow.** While a tab or tile is dragged over a grid, the
    tiles slide aside and reflow across rows (3 columns) around a ghost slot the size and corner
    radius of a tile (`TileReflow.js` lays out the cells with the slot in them; the tiles move on
    `gapSlide` outCubic). The middle of a tile stacks onto it (the ghost dims; the tile shows its
    stack outline); its left or right edge moves the slot before or after it. The dropped tile lands
    from the drag's lift (1.02) on the release spring, so it follows Bounce. The blue insertion line
    in the grid is gone.
  - **An open folder's header has no hover fill.** A closed one keeps it; the fill fades on the
    hover tokens as the folder opens or closes under the pointer. A 2 px focus ring shows for
    keyboard focus (Tab / Backtab) only.
  - **The active pill is never cut at the sides.** The list's view clipped at its own edges, and
    the active pill's glow (and, in the inset layout, its rim's antialiasing) reaches past them,
    so it was cut flat at left and right. The view now sits in a clip host that clips only above
    and below and reaches the sidebar's own edges at the sides; the glow's reach is capped to the
    sidebar's side padding (`Theme.sidebarPadX`), so nothing is drawn past the sidebar either.
    Essentials and folder tiles are not clipped; the hover sidebar is the same sidebar; Peek has
    no pill.
- **Reduced and Off.** Reduced: arriving and leaving rows only fade (120 ms), rows below jump (after
  the fade when something leaves), travel is a 120 ms fade-in at the destination, no lift, nudge or
  line glide, the reveal jumps, the drop slot and the grid ghost appear and go in place and the
  rows and tiles beside them jump. Off: everything is instant.
- **Checks.** `--verify-motion` adds the eight scenarios `folder-open`, `folder-close`, `tab-new`,
  `tab-close`, `pin`, `to-essentials`, `drag-drop` and `reveal-row` on a fixture (a pinned folder
  with five tabs, a "travelling" tab, six rows): curve checks at all three Bounce levels, each also
  held to a curve it must reject (the old 140 ms easeInOut, a fold without its delay, a cascade
  without its stagger, emil instead of snappy for travel), the travel lift peak, the drop's place,
  the reveal rules, Reduced and Off, the reuse check, and the budget (the list scenarios on the
  200-tab Space, the heavier of the two fixtures, so the gate fits a cloud-test step's 600 s; the
  batch 1 scenarios on both). Two harness changes: list scenarios read their watches after the frame is rendered
  (ListView transitions start in that frame's layout), and their curves may start up to 3 frames
  late (`startSlackMs`: the transition starts in the layout after the model change and ticks from
  the frame after).
  For Erik's additions: `drag-drop` now checks the slot (it opens flush, the rows below move one
  row, the rows above stay, the pushed rows stay still on drop); new scenarios `folder-header`,
  `drag-into-folder`, `essentials-reflow` and `tab-into-essentials` with curve checks at all three
  Bounce levels (the landing spring is held to its spring and tells the levels apart); drag paths
  (folder to loose list, across the divider, Escape, a tile-grid folder); the keyboard-only focus
  ring; and a clip check: the active pill with its rim and glow lies inside every clipping ancestor
  and the sidebar, at every density and several widths, for loose and folder rows, in the hover
  sidebar, and for tiles. The presentation tests check the header fill and a loose-tab slot drag.
  Clips: `rav-53/built/05-*`, `06-*`, `08-*`, `12-*` and `14-*`; before/after captures of the
  additions, light and dark, in `rav-53/additions/`.

### Batch 3: Spaces and the palette (items 4, 7, 16)

Item 4 is built as **B, Arc's full-width pager** (Q7, decided), with the artifact rules in item 4.

- **Files:** new `components/SpaceStrip.qml` (fixed viewport at the content column, strip of pages,
  pixel-snapped offset, sliver opacity, snapshots); new `shaders/spaceviewport.frag` (edge feather
  + corner radius, built with qsb in `shell/CMakeLists.txt`); `Sidebar.qml` (hosts the strip,
  swipe with neighbour, velocity, other-profile Essentials slide); `SidebarList.qml` (one page);
  `SpaceSwitcher.qml`; `Theme.qml` (tint on `springPager`); `CommandPalette.qml`,
  `ZeroChromeCommandBar.qml`; `PopoverCard.qml` (anchor origin, gliding highlight); `BottomStrip.qml`
  (downloads list stagger).
- **Done when:** scenarios `space-pick`, `space-jump`, `space-swipe`, `palette-open`,
  `palette-arrow`, `palette-scope`, `menu-open` pass; the pager trace checks in item 4 (whole-pixel
  `x`, no slivers, feather whenever the pill crosses an edge, never both-or-neither, Essentials, URL
  pill and bottom strip still) pass; a recorded `space-pick` frame taken where the arriving page is
  ≈30 px from rest shows the pill whole or feathered and no stub on the left (the frame Erik flagged);
  a Space switch with 200 tabs keeps p95 ≤ 2 ms after the first
  frame (the delegate-creation frame is reported separately and must stay under 8 ms);
  `--verify-space-organizer` and `--verify-palette` still pass.

### Batch 4: signals and surfaces (items 9, 10A, 11, 15, 17, 18)

- **Files:** `LoadingLine.qml`, `UrlPill.qml`, `AnimatedReloadIcon.qml`; new
  `components/DownloadFlight.qml`, `BottomStrip.qml`; `PeekWindow.qml`; `WebCanvasFrame.qml`;
  `TabRow.qml` and the favicon cache (grey copy, C++); `MiniMediaPlayer.qml`.
- **Done when:** scenarios `load-waiting`, `load-progress`, `load-done`, `download-flight`,
  `peek-open`, `peek-close`, `split-add`, `tab-sleep`, `tab-wake`, `track-change` pass; loading
  loops stop when the window loses focus (checked in `--verify-motion`); `--verify-lifecycle` still
  passes. Item 10B (in-window Peek that grows from the link) is not part of RAV-53; it needs its own
  NullBee issue (Q5).

---

## 7. Decisions

Erik answered on 15 Dec 2026; Q7 followed after he compared the A/B clips.

| Q | Decision | Where it lands |
|---|---|---|
| Q1 Reduced motion | **Fades only, and follow the desktop setting.** Reduced = no sliding, scaling or springs; fades ≤ 150 ms stay. Off stays instant. New `motion.mode = "system"` default follows GNOME `enable-animations` / KDE `AnimationDurationFactor`. | §4 (modes, `fade()`, desktop note), §4.1 (System segment), batch 1 |
| Q2 Sidebar speed | **160 ms** docked hide/show on `slideCurve`; hover reveal spring, hover hide 110 ms. | Item 3, `sidebarDock`, batch 1 |
| Q3 Open on press | ~~Yes, for a plain single click.~~ **Changed 22 Dec 2026 (RAV-263): the row reacts on the press, the tab opens on the release.** Opening on the press meant a tab could not be dragged, for example onto another tab to make a split, without switching to it first. | Item 2, batch 1; changed in RAV-263 |
| Q4 Bounce | **Adjustable: Bounce = None / Subtle / Playful, default Subtle**, next to Motion in Settings › Appearance › Motion. Driven by the `Motion.qml` spring tokens, switches live. Reduced motion still forces fades only. | §4 (bounce sets), **§4.1 (full spec, tokens and copy)**, batch 1 |
| Q5 Peek | **Step A now** (animate inside the existing Peek window); **step B** (in-window card that grows from the link) goes to its own NullBee issue. | Item 10, batch 4 |
| Q6 Download flight | **On, 400 ms**, skipped under reduced motion. | Item 11, `flight`, batch 4 |
| Q7 Space switch | **B, Arc's full-width pager**: sidebar-wide pages (308 px), one page per Space, a jump passes through the Spaces between, Arc's critically damped 0.205 s spring (277 ms), no fade, Essentials still within a profile. | **Item 4** (spec, the clipping artifact and its prevention), §4.2 (Arc measurements, A vs B), batch 3 |
| Q8 Palette entrance | **140 ms ease-in**, like every popover. | Item 7, batch 3 |

**On Q7:** I had recommended A. Erik compared both and chose B, Arc's literal "pages" model. It is
just as cheap to build, and its one visual risk (pages clipped at a hard edge) is now handled by
the viewport rules in item 4.

---

## Appendix: mockup and clip index

| # | Mockup | Clips |
|---|---|---|
| 01 | `docs/design/rav-53/01-active-pill-glide.html` | `clips/01-active-pill-glide.gif`, `.mp4`, `-slow.mp4` |
| 02 | `docs/design/rav-53/02-press-spring.html` | `clips/02-press-spring.gif`, `.mp4`, `-slow.mp4` |
| 03 | `docs/design/rav-53/03-sidebar-hide-show.html` | `clips/03-sidebar-hide-show.gif`, `.mp4`, `-slow.mp4` |
| 04 | `docs/design/rav-53/04-space-slide.html` (original style A) | `clips/04-space-slide.gif`, `.mp4`, `-slow.mp4` |
| 04a | `docs/design/rav-53/04a-space-short-slide.html` (Q7 A, not chosen) | `clips/04a-space-short-slide.gif`, `.mp4`, `-slow.mp4` |
| 04b | `docs/design/rav-53/04b-space-full-pager.html` (Q7 B, **chosen**; item 4) | `clips/04b-space-full-pager.gif`, `.mp4`, `-slow.mp4`, `-slow.gif` |
| 04ab | A and B side by side | `clips/04ab-space-compare.gif`, `.mp4`, `-slow.mp4`, `-slow.gif` |
| 05 | `docs/design/rav-53/05-folder-open.html` | `clips/05-folder-open.gif`, `.mp4`, `-slow.mp4` |
| 06 | `docs/design/rav-53/06-row-grow-fold.html` | `clips/06-row-grow-fold.gif`, `.mp4`, `-slow.mp4` |
| 07 | `docs/design/rav-53/07-command-palette.html` | `clips/07-command-palette.gif`, `.mp4`, `-slow.mp4` |
| 08 | `docs/design/rav-53/08-travel-home.html` | `clips/08-travel-home.gif`, `.mp4`, `-slow.mp4` |
| 09 | `docs/design/rav-53/09-loading.html` | `clips/09-loading.gif`, `.mp4`, `-slow.mp4` |
| 10 | `docs/design/rav-53/10-peek-grow.html` | `clips/10-peek-grow.gif`, `.mp4`, `-slow.mp4` |

Re-render all clips (headless; nothing is shown on screen and no input is sent):

```sh
cd docs/design/rav-53
nix shell nixpkgs#chromium nixpkgs#ffmpeg --command node tools/render.mjs        # all
nix shell nixpkgs#chromium nixpkgs#ffmpeg --command node tools/render.mjs 04 07  # some
# Q7 side by side: keep the frames, then pair them (the frames dir is scratch; delete it after)
K=$(mktemp -d); nix shell nixpkgs#chromium nixpkgs#ffmpeg --command sh -c \
  "node tools/render.mjs 04a 04b --keep $K && node tools/compare.mjs $K 04a-space-short-slide 04b-space-full-pager 04ab-space-compare"; rm -rf "$K"
node tools/spring-bezier.mjs 0.28 0.55                                            # a spring → BezierSpline
```
