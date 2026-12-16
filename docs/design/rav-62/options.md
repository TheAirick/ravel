# RAV-62 design: the sidebar media player across Spaces and for sleeping videos

NullBee: [RAV-62](https://nullbee.com/f/RAV-62), under RAV-30 (bottom-tray Mini Media Player). Date: 2026-12-16.
Status: **design options for Erik, with one recommendation.** No product code. The Play / PiP bug on
a sleeping video is a separate builder lane (`TheAirick/rav-30-media-wake`); this doc only decides
what the player shows and how it looks.

## For Erik (one screen)

**What happened:** you were in Personal and the player showed a sleeping video from Test, with
nothing to say where it came from. Today the player picks one video from *any* Space, and a
sleeping tab still counts.

**Three ways to fix it:**

| | Other Spaces' media | How you see which Space | Several at once | Sleeping media |
|---|---|---|---|---|
| **A. Space chip** | Always shown | A small "● Test" chip on the player | Round artwork bubbles beside the player | Shown everywhere, dimmed, until you close it |
| **B. Thread to the dot** ★ | Shown **while playing**; paused media stays in its own Space | A tiny droplet above that Space's dot; on hover it runs down into the dot and lights it | A thin card edge at rest; rows open on hover | Waits **in its own Space**, dimmed, so you can pick up where you left off |
| **C. Stack (Zen-style)** | Always shown, as a stack of cards | A colour stripe on every card | Cards pile up, newest in front, with a count; hover fans them out | Falls to the back of the stack, clears after an hour |

**My pick: B.** It's your droplet idea, made quiet: nothing new in the bottom strip, and the
player points at the dot you already use to switch Spaces. It also fixes your exact case without
a setting. Music you're **playing** follows you everywhere (like Arc), but something you **paused**
before you left stays in its own Space. So your sleeping Test video wouldn't have shown in
Personal. When you go back to Test it's waiting there, dimmed, and Play picks it up at the same
second, even if the tab was unloaded. From C it borrows the hover rows for when two things play at once.

**Settings (Settings → Media), two new dropdowns, smart defaults:**
- **When you switch Spaces**: *Keep playing, follow me* (default) · *Keep playing, stay in its Space* · *Pause*.
  This one dropdown covers both of your toggles ("show other Spaces' media" and "pause when you switch").
- **Keep paused media in the player**: *Until dismissed* (default) · *For 1 hour* · *For 1 day* · *Don't keep*.
- The **×** on the player needs no setting. On something playing it pauses it and hides it; on
  something paused or asleep it just hides it. It comes back if that media plays again.

**Never shown in another Space:** private windows, Sandboxed Spaces and anything in the
Automation Space or opened by an assistant.

**Look first:** `compare.png` (the same moment in A, B and C, plus your exact case under B), then
`option-b.png` and `settings.png`.

**Questions for you:** see [§9](#9-questions-for-erik). The main one is: B, A or C?

---

## Mockups

All static HTML/CSS, rendered headless at 2× (`tools/render.sh`, throwaway browser profile in
`/tmp`, nothing on the desktop). Each option sheet has six states in **dark and light**: rest, hover,
two at once, two at once on hover, sleeping, and Picture-in-Picture. Sizes are the real default-density
sidebar: 308 px wide, 8 px padding, 34 px rows, the 40 / 124 px player, the 28 px strip, 6 px dots with a 16 × 6
active pill. Lucide icons. Motion notes are at the bottom of each sheet and in §6.

| Sheet | PNG | Source |
|---|---|---|
| At a glance: A, B, C and Erik's exact case under B | [`compare.png`](compare.png) | `compare.html` |
| Option A: Space chip | [`option-a.png`](option-a.png) | `option-a.html` |
| **Option B: thread to the dot (recommended)** | [`option-b.png`](option-b.png) | `option-b.html` |
| Option C: Zen-style stack | [`option-c.png`](option-c.png) | `option-c.html` |
| Settings → Media, both themes, closed and open | [`settings.png`](settings.png) | `settings.html` |

`tools/gen.py` writes the HTML. Change it and run `tools/render.sh` to regenerate everything.

## 1. House rules this respects

From NullBee `resume(ravel)` (Project Book §4 "Look & design", Drift Guard) and the locked RAV-4 /
RAV-30 references:

| Asset | What it fixes for this design |
|---|---|
| `01a26c13-a294-731f-8620-ec5ea118a677` Ardia Bottom Sidebar Media Player & Tray Reference | The card stays the Ardia card: 28 px art, title / channel, scrub, −15 / play / +15, PiP, volume, and a × in the header. Nothing is redrawn. |
| `01a26956-7e27-7296-b8e7-2e916d326fee` Sidebar Layout Reference | Player sits in the SidebarTray slot directly above the strip. |
| `01a2695a-9b34-7195-bdb3-a840a0bb9afa` Gold-Standard Craft & Density (Mac Ardia) | Tight density: no new row taller than the existing 34 px rows, no new chrome in the strip. |
| `01a26c9e-53dd-7d26-a77e-a4b26b206337` Ardia Active Tab Ambient Glow & Hover-Only Action | The thread's glow and the "hover reveals, rest stays quiet" pattern come from here. |

Memory rules:
- **The bottom strip stays ultra-clean.** Nothing is added to it at rest in A or B. B's droplet hangs from the *card*. Only on hover does a dot light up, the way RAV-42's tooltips and the drop states already change it.
- **Sleeping tabs carry no markers.** Sleeping media is only dimmed (art α0.55, title in `textSecondary`), the same dimming RAV-48 uses for unloaded rows. No snowflake, no "asleep" word.
- **Lucide icons, Motion.qml tokens, Ardia-grade micro-animation:** see §6.
- **Plain words:** "Space", "follow me", "paused", "dismissed". No new jargon.

## 2. What happens today (code read on `main` at 177efcb)

- `MediaController::recomputePrimaryMedia()` (`shell/src/media/MediaController.cpp:1470`) picks **one**
  tab from **every** Space: playing beats paused, then the most recent. There is no Space filter.
- A tab is skipped only when it's unloaded (`!isLoaded`) or an assistant opened or drives it
  (`agentOpened` / `agentActive`). A **frozen** tab is still loaded, so a frozen video from another
  Space can be the player's pick. That is what Erik saw.
- When a tab unloads, `handleTabUnloaded()` (`:1035`) drops its media state, so an unloaded video
  disappears and its title, artwork and position are lost to the player (smart resume keeps the
  position in `DiscardSnapshot::media`, in memory, but the player never reads it).
- Dismiss is one global flag (`m_dismissed`), reset only when no media is left at all.
- `MiniMediaPlayer.qml` shows exactly one card; `SidebarTray.qml` hosts it above `BottomStrip.qml`.

## 3. References

- **Ardia** (`crates/ardia-ui/src/media/sidebar_player.rs`, `session.rs`): media is **scoped to its
  profile by default** (`playingNowAcrossProfiles = false`). When that's on, the card stays still while
  the Space pages slide underneath it. Two details are worth copying. (1) **"Left paused":** a media tab
  that was already paused when you left it doesn't get a player. (2) Asleep, frozen or discarded tabs
  never report media. Several media show as up to two 40 px round **chips** beside the card (then `+N`)
  and up to three 34 px **stack rows** on hover. Private windows never share. The card swaps over 160 ms.
- **Zen** (from memory; no assets copied): the sidebar's media controls stack several sources (video,
  Spotify) as cards, one in front and the rest behind it, and hovering fans them out. Clear for 3+
  sources, but each card costs a full row and the stack reads as busy in a calm sidebar.
- **Arc**: the playing media follows you across Spaces in the sidebar's footer controls; clicking
  them jumps to the tab and its Space. Simple, but Arc has no "where is this from" cue beyond the
  favicon, the exact problem Erik hit.

## 4. The three options in detail

### A. Follow me, with a Space chip (Arc + label)

- **Other Spaces:** always shown, whatever the state.
- **Which Space:** a chip (`● Test`, 18 px, ink α0.08 fill, 10.5/600, the Space's accent dot or its
  icon) before the time, only when the media isn't from the current Space. Expanded: the chip moves
  next to the ×. Clicking it switches to that Space and tab.
- **Several:** Ardia's round chips (40 px, art 28 px, Space dot at the corner), max two, then `+N`. On
  hover the card needs the full width, so the chips move up into a row above it.
- **Sleeping:** shown everywhere, dimmed, until dismissed.
- **Setting:** one toggle, *Show media from other Spaces* (on).
- **For:** says it in words; no learning. **Against:** a text label in the resting row is new clutter
  and squeezes the title (at 220 px the title gets about 70 px). Erik's sleeping Test video would
  still show in Personal, just labelled.

### B. A thread to the Space's dot (recommended)

- **Other Spaces:** playing media follows you. Paused media stays home (the Ardia "left paused" rule).
  If you pause it *from the player* while you're elsewhere, it stays where you are, so you can resume it.
- **Which Space:** at rest a droplet (8 px, Space accent α0.92) hangs under the card's bottom edge
  right above the Space's dot, with a 28 px hairline glow along the card edge. Only for media from
  another Space. On hover the droplet runs down as a 2 px thread into the dot, which grows 6 → 8 px
  and lights in the Space's accent with a soft halo. The open card's second line reads
  `● Test · Web Engines Weekly`. If the Space has an icon instead of a dot, the thread lands on the icon
  pill and it takes the accent α0.18 fill it already uses for drag-accept.
- **Several:** at rest, a 4 px card edge peeks above the card (two edges for 3+). On hover, compact
  34 px rows open above the card (22 px art, title, `● Space · Playing/Paused`, state glyph), max three,
  then "N more". The thread follows the row you're pointing at. Click a row to swap it into the card.
- **Sleeping:** stays in its own Space, dimmed, with its spot saved. Play wakes or reloads the tab and
  seeks to the saved position. Kept until dismissed (setting).
- **For:** zero new chrome at rest except one 8 px droplet; uses the strip you already read; fixes
  Erik's case by default. **Against:** the droplet needs one look to learn; if you have so many Spaces
  that the strip scrolls and the dot is out of view, there is nothing to point at (the open card still
  names the Space).

### C. A Zen-style stack

- **Other Spaces:** everything, as one stack, newest in front.
- **Which Space:** a 3 px accent stripe on each card's left edge; the Space name on the second line
  when open, and as `● Space` when fanned.
- **Several:** cards peek 4 px behind the front card, with a count; hover fans them into full cards and
  the hovered one opens.
- **Sleeping:** drops to the back, dimmed, and clears itself after an hour.
- **For:** best for three or more sources at once; mirrors Zen. **Against:** every card costs a 40 px row
  when fanned; the stripe is colour-only (not a name, and not friendly to colour blindness); a stripe on
  media from your own Space is noise.

## 5. Recommended behaviour, exactly (option B)

### 5.1 Which media the player knows about

A **media item** is a tab with a controllable media element and a title or artwork (today's rule),
**except** (never listed, never in MPRIS):
- tabs an assistant opened or drives (`agentOpened`, `agentActive`), as today;
- **every tab in the Automation Space** (`TabManager::isAutomationWorkspace`), even ones you opened there;
- muted/ad-only suppressed media, as today.

Items survive sleep: a frozen or unloaded tab keeps its item (title, artist, artwork, favicon, duration,
last position), so the player can offer to pick it up. Closing the tab removes the item at once.

### 5.2 Which items show in the current Space

With **When you switch Spaces = Keep playing, follow me** (default):
1. Items whose tab is in the **current Space**, any state (playing, paused, asleep).
2. Items in **Essentials** (they belong to no Space, RAV-54): shown everywhere, no droplet.
3. Items from **other Spaces that are playing**, or that you paused from the player while you were
   somewhere else ("paused here").
4. Never: items from a **Sandboxed Space** outside that Space (its tab titles must not leak; they also
   never follow), and items from another window. A private window has its own player and never shares
   either way.

With **Keep playing, stay in its Space**: only 1, 2 (and 4 still applies). Audio keeps playing;
media keys and MPRIS still control it.

With **Pause**: leaving a Space pauses its audible media (not media in Picture-in-Picture or in the
Peek window: you popped those out on purpose). Then the same list as "stay". Coming back doesn't
auto-resume.

**Keep paused media in the player:** a paused or sleeping item stays listed until you dismiss it
(default), for 1 hour / 1 day after it last played, or not at all (*Don't keep*: it leaves the list the
moment it pauses, like today minus the frozen bug). Live streams are dropped once their tab
unloads, because there's no position to go back to.

### 5.3 Which item is the card

Order: playing in the current Space → playing elsewhere (newest start first) → paused here (most
recently played first). The first is the card; the next three are hover rows; the rest are counted as
"N more" (clicking it swaps the next one in). The card doesn't jump while you're hovering or dragging the
scrubber: re-ordering waits until the card collapses.

### 5.4 Dismiss (×)

Per item, not global. Playing → pause, then hide. Paused or asleep → hide. A dismissed item comes back
only if it starts playing again (from the page, media keys, or MPRIS). Hidden items are forgotten on
restart.

### 5.5 Sleeping media in the card

- Look: art α0.55 and desaturated, title in `textSecondary`, time stays (`-24:08`), play glyph. No marker.
- **Play**: wake (frozen) or reload (unloaded) in the background without switching tabs, seek to the saved
  position, play. This is the RAV-30 wake builder's job; this design only needs the item to survive.
- **PiP**: same wake, then PiP. The PiP button doesn't light until the video is really in PiP.
- **Scrub / ±15** on an unloaded item: stored as the new resume position, applied when it reloads.

## 6. Motion (Motion.qml tokens)

| What | Duration / curve | Notes |
|---|---|---|
| Card open / close | `Motion.ms(220)` `emilEaseOut` / `Motion.ms(180)` `easeInOutCurve`, rows `Motion.ms(150)` | Unchanged from today and Ardia (EXPAND 220 / COLLAPSE 180). |
| Droplet in | scale 0.4 → 1 on `Motion.springPop` + `springPopCurve`; opacity `Motion.rowFadeIn` | When other-Space media becomes the card. Out: `Motion.rowFadeOut`. |
| Thread grow | delay `Motion.rowFadeDelay` (50), then height 0 → 20 px over `Motion.base` (200) `snappyCurve` | Starts from the droplet, so it reads as one shape flowing down. |
| Dot light-up | width 6 → 8 and ink → accent over `Motion.quick` (140); halo `Motion.fade(140)` | Lands as the thread arrives. |
| Thread leave | fade over `Motion.hoverOut` (200) `leaveCurve`; dot back over `Motion.quick` | Starts with the 160 ms collapse delay, so a quick pass doesn't flicker. |
| Thread retarget (rows) | x slide over `Motion.hoverGlide` (95) `emilEaseOut` | Same glide as the tab hover pill. |
| Hover rows | height on `Motion.rowGrow` (180) + `Motion.staggerStep` (14) per row, cap `staggerMax`; fade `rowFadeIn` after `rowFadeDelay`; fold `Motion.rowFold` (200) | RAV-53 row grammar. |
| Card-edge peek | 4 px slide on `Motion.quick` | Appears when a second item arrives. |
| Swap a row into the card | cross-fade `Motion.ms(160)` | Ardia SWITCH_MS 160. Suggest a named token `mediaSwitch`. |
| Sleeping dim | opacity 1 → 0.55 on `Motion.fade(240)` | Same length as `loadingFade`, so it never blinks. |
| Press | `pressScaleControl` 0.97 / `pressScaleIcon` 0.92 with `springPress` | As today. |

**Reduced motion:** nothing grows or scales. The droplet, thread and rows fade in place (`fade()`, ≤ 150 ms)
and the dot changes colour only. **Off:** everything is instant. New tokens to add (all built from existing ones):
`mediaDropIn: springPop`, `mediaThreadGrow: base`, `mediaThreadDelay: rowFadeDelay`, `mediaSwitch: ms(160)`,
`mediaSleepDim: fade(240)`.

## 7. Settings, exact wording

Settings → Media, card "Media", order:

| Row | Description | Control | Default | Config |
|---|---|---|---|---|
| Auto picture-in-picture | Pop playing video out when you switch tabs. | toggle | on | `media.auto_pip` (exists) |
| Mini player in sidebar | Show what's playing at the bottom of the sidebar. | toggle | on | `media.mini_player` (exists) |
| ↳ **When you switch Spaces** | What a playing video or song does when you leave its Space. | dropdown | Keep playing, follow me | `media.other_spaces = "follow"` |
| ↳ **Keep paused media in the player** | So you can pick up where you left off, even after its tab goes to sleep. It waits in its own Space. | dropdown | Until dismissed | `media.keep_paused = "dismissed"` |
| System media controls | Use media keys and your desktop's player controls. | toggle | on | `media.mpris` (exists) |

Dropdown items:
- When you switch Spaces: **Keep playing, follow me** *(The player shows it in every Space, pointing at
  its home.)* · **Keep playing, stay in its Space** *(You hear it everywhere; the player shows it only at
  home.)* · **Pause** *(Leaving the Space pauses it. Picture-in-Picture keeps playing.)*
- Keep paused media in the player: **Until dismissed** · **For 1 hour** · **For 1 day** · **Don't keep**.

"Keep paused media" dims when the mini player is off (`rowEnabled: RavelConfig.mediaMiniPlayer`).
"When you switch Spaces" stays live, because Pause matters with or without the player. Both rows are
child rows (indented) and show `NEW` for the first release, like RAV-51's badges. Reset Media resets
both. Erik's two-toggle idea maps 1:1: *Show other Spaces' media* on = follow; off + pause unchecked = stay;
off + checked = pause. One dropdown avoids a toggle that does nothing while another is off.

For option A the same two rows work (A's default would be "follow" with paused media following too).
For C, "Keep paused media" would default to "For 1 hour".

## 8. Builder notes (option B)

### 8.1 Data

A new per-item record in `MediaController`, kept across freeze and unload (today's `TabMediaState`
plus):

| Field | Source |
|---|---|
| `tabId` | as today |
| `workspaceId` | `TabEntry::workspaceId`, read live (a tab moved to another Space moves its droplet) |
| `isEssential` | `TabEntry::isEssential` (no Space; never a droplet; shown everywhere) |
| `spaceSandboxed`, `spaceAutomation` | `TabManager::isWorkspaceSandboxed()` / `isAutomationWorkspace()` |
| `lifecycle` | `TabEntry::lifecycleState` (Awake / Dozing / Frozen / Discarded): drives the dim, and "wake first" on Play |
| `isPlaying`, `wasPlayingWhenHidden`, `pausedHereSpaceId` | for the "left paused" and "paused here" rules (§5.2) |
| `positionSec`, `durationSec`, `isLive` | live while loaded; on unload from `DiscardSnapshot::media` (smart resume, RAV-48 step 3) |
| `title`, `artist`, `artworkUrl`, `faviconSource` | cached at the last good probe, so an unloaded item still looks right |
| `lastPlayedMs` | for "For 1 hour / 1 day" and ordering |
| `dismissed` | per item (replaces the global `m_dismissed`) |

Expose a `QAbstractListModel` (`MediaItemsModel`: roles above plus `spaceName`, `spaceAccent`,
`spaceIcon` from `TabManager::workspaceNameForId` / `workspaceAccentForId`) and a filtered view for
the window's current Space (`visibleItems`, ordered per §5.3). Keep today's single-item properties
(`title`, `isPlaying`, …) bound to `visibleItems[0]`, so MPRIS and existing tests keep working.

**MPRIS** publishes the most relevant *audible* item across all Spaces (not just the current one), so
media keys always reach what you hear, except Automation and assistant tabs, as today. Sandboxed Space
media is published with its title (it's on your own desktop); say so in the Sandboxed Spaces docs, or
add a follow-up if Erik wants it hidden there too (§9 Q4).

### 8.2 QML

| File | Change |
|---|---|
| `components/MiniMediaPlayer.qml` | Bind to the primary item; add sleeping dim; second line `● Space · Artist` when the item isn't from this Space; per-item ×; peek edge(s); hover rows above the card; swap cross-fade; expose `homeWorkspaceId` and `hoveredWorkspaceId` for the thread. |
| new `components/MediaStackRow.qml` | 34 px row: art 22, title 11.5/500, `● Space · Playing/Paused` 10/`textTertiary`, state glyph (Lucide `audio-lines` / `pause`). |
| new `components/MediaSpaceThread.qml` | Droplet + edge glow + thread, drawn in a small overlay item spanning SidebarTray's bottom edge and BottomStrip. Reads the dot's centre from SpaceSwitcher. Renders nothing if the dot isn't visible. |
| `components/SpaceSwitcher.qml` | `function dotCenterX(workspaceId)` (mapped to the overlay), and `property string mediaLitWorkspaceId` → that dot goes to 8 px accent with halo (icon Spaces: accent α0.18 pill fill). Tooltip unchanged. |
| `components/SidebarTray.qml`, `Sidebar.qml` | Host the thread overlay between tray and strip (both live in `sidebarColumn`); tray height already follows `implicitHeight`. |
| `components/SettingsMedia.qml` | Two child rows with `SettingsDropdown` (§7); add to the Settings search index and Reset Media. |
| `Theme.qml` / `Motion.qml` | Tokens: `mediaDropSize 8`, `mediaThreadW 2`, `mediaRowH 34`, `mediaRowArt 22`, `mediaPeekH 4`, `mediaSleepDimOpacity 0.55`; motion tokens from §6. |
| `RavelConfig` | `media.other_spaces` ("follow" / "stay" / "pause"), `media.keep_paused` ("dismissed" / "1h" / "1d" / "off"), both hot-reloaded, invalid values warn and fall back. |

### 8.3 Edge cases

- **Private windows:** their own player; never shown in a normal window and vice versa (already per window).
- **Sandboxed Space:** its media never shows outside it, even under "follow"; it still pauses on switch
  under "Pause".
- **Automation Space / assistant tabs:** never listed, never in MPRIS, never paused by a Space switch
  (an assistant may be mid-task).
- **Tab closed:** item removed now. If it was the card, the next item swaps in; if none, the card folds
  (`rowFold`).
- **Tab moved to another Space:** `workspaceId` is live; the droplet glides to the new dot (`hoverGlide`).
- **Space deleted or renamed:** deleted → its tabs go, so do their items; renamed → the name updates live.
- **Essentials:** no Space, so no droplet; shown in every Space.
- **The dot isn't on screen** (many Spaces, strip scrolled): no droplet, no thread; the open card still names the Space.
- **Sidebar collapsed / hover-peek / Zero-Chrome:** no player, as today; the thread only draws while the strip is visible.
- **Media tab is the tab you're looking at:** unchanged (the card still shows). See §9 Q3.
- **Live stream asleep:** dropped once unloaded; while frozen it shows `LIVE` dimmed and Play rejoins live.
- **Two items in the same tab** (rare): one item per tab, as today.
- **Split View:** panes are separate tabs, so separate items.
- **PiP:** a PiP'd item is "playing elsewhere" while you're in another Space, so it follows with its droplet;
  "Pause" on Space switch never pauses it.
- **Reduced / Off motion:** §6.

### 8.4 Tests to add

`test_media_controller` cases: Space filter for follow / stay / pause; left-paused vs paused-here; Essentials
everywhere; Sandboxed and Automation exclusions; frozen and unloaded items keep metadata and position
(from a `DiscardSnapshot`); keep_paused 1h expiry with an injected clock; per-item dismiss and reappear on
play; ordering §5.3; MPRIS picks the audible item across Spaces. QML: `--verify-media-spaces` offscreen
check that the droplet x equals the dot centre ±1 px at default and compact density, and that nothing
changes in BottomStrip at rest.

### 8.5 Suggested build steps

1. Item model that survives sleep + Space filter + per-item dismiss (no visual change except Erik's bug).
2. Droplet / thread + SpaceSwitcher hook.
3. Hover rows, peek edge and swap.
4. Settings rows + config keys.

## 9. Questions for Erik

1. **Which option?** B (recommended), A or C. Mixes work too: B with A's chip instead of the droplet if
   you'd rather read a name than follow a line.
2. **Paused media from other Spaces:** OK that it stays home by default (your Test-video case wouldn't
   have shown in Personal)? Or should paused media follow too?
3. **The tab you're watching:** Ardia hides the player while the playing tab is on screen. Keep showing it
   (today), or hide it like Ardia?
4. **Sandboxed Spaces and your desktop's media widget:** should their titles also stay out of the system
   media controls (MPRIS / Dynamic Island)? Today they show there.
