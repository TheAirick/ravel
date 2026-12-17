# RAV-62 design: the sidebar media player across Spaces and for sleeping videos

NullBee: [RAV-62](https://nullbee.com/f/RAV-62), under RAV-30 (bottom-tray Mini Media Player). Date: 2026-12-16.
Status: **round 2, the revised design after Erik's answers.** No product code. The Play / PiP bug
on a sleeping video is a separate builder lane (`TheAirick/rav-30-media-wake`); this doc only
decides what the player shows and how it looks. Round 1 (options A, B and C) is kept in
[`round-1/`](../round-1/) for the record.

## For Erik (one screen)

**The look: the player funnels into its Space (your B + C).** When the player shows something from
another Space, the card's own glass bottom edge narrows into a soft neck that runs down to that
Space's dot in the bottom strip. It's one shape, not a separate droplet: same glass, same rounded
corners, with a faint wash of the Space's colour along the neck.
- **Only for other Spaces.** Media from the Space you're in looks exactly like today's player. No funnel.
- **At rest** the neck stops just above the dot, and the dot itself doesn't change, so the strip stays clean.
- **On hover** the card opens, the neck reaches down and plugs into the dot, and the dot lights up in
  that Space's colour with a soft glow. The card's second line also names the Space ("● Test · Web Engines Weekly").
- **Far-away dots:** the neck leans. Its mouth slides along the card's bottom edge toward the dot and the
  neck bends the rest of the way, so it still lands on the 9th Space's dot.

**Pick a funnel strength** in [`funnel-variations.png`](funnel-variations.png) (the three side by side):
- **Subtle:** a narrow hairline neck. The quietest, but easy to miss.
- **Medium (my pick):** a clear glass neck with soft shoulders and a faint tint. Calm at rest, obvious on hover.
- **Bold:** the mouth spans half the card and the card's rim takes the colour. The most "funnel",
  but it touches the strip even at rest.

**Two or more at once: C's stack.** The newest is the front card, the others peek out behind it, and a
count shows when there are three or more. Hover fans the stack into cards, each naming its Space. The
funnel always serves the card you point at; every other card from another Space gets a thin strand to
its own dot. Music from the Space you're in gets none.

**Sleeping or paused media** waits in its own Space by default, dimmed (no sleep marker), with its
spot saved. Play wakes the tab and carries on from the same second, even if the tab was unloaded.

**Settings → Media → "Sidebar player"** (defaults in bold):
- **Hide while you're watching it**: **on**. The player tucks away while its tab is on screen, like
  Ardia. (Today it stays visible; switch this off to keep that.)
- **Playing media**, when you switch Spaces: **Follows me** · Stays in its Space · Pauses.
- **Paused media**: **Stays in its Space** · Follows me.
- **Keep paused media**: **Until dismissed** · For 1 hour · For 1 day · Don't keep.

That's your two toggles merged into one Playing media dropdown, plus the two new options you asked
for. Nothing else.

**The × on the player:** on something **playing**, × pauses it and hides it. On something **paused or
asleep**, × just hides it. It comes back only if that media plays again. (Today × only hides the
player, and the audio keeps playing out of sight.)

**Private media stays private.** Media in a Sandboxed Space never shows in another Space and never
appears in your desktop's media controls (the system media widget or Dynamic Island). The same goes
for private windows, the Automation Space and anything an assistant opened.

**Look at:** [`funnel-variations.png`](funnel-variations.png) to pick a strength, then
[`design.png`](design.png) (every state, dark and light) and [`settings.png`](settings.png).

**Two questions:** which funnel strength (I'd pick medium), and is hiding the player while you watch
its tab the right default?

---

## Mockups

Static HTML/CSS, rendered headless at 2× by `tools/render.sh` (a throwaway browser profile in `/tmp`,
nothing on the desktop). Real default-density sizes: sidebar 308 px, 8 px padding, 34 px rows, the
40 / 124 px player with radius 12, the 28 px strip, 6 px dots and the 16 × 6 active pill. Lucide icons.

| Sheet | PNG | What's in it |
|---|---|---|
| **Funnel strengths, side by side** | [`funnel-variations.png`](funnel-variations.png) | Subtle / medium ★ / bold: dark rest, dark hover, dark hover leaning to a far dot, light rest, light hover |
| **The design, every state** | [`design.png`](design.png) | Dark and light, 9 panels each: 1 rest (this Space, no funnel) · 2 other Space at rest · 3 other Space on hover · 4 leaning to a far dot · 5 two or more: the stack · 6 the stack fanned on hover · 7 sleeping, back home · 8 sleeping with "Paused media: Follows me" · 9 Picture-in-Picture. Funnel motion notes at the bottom. |
| **Settings → Media** | [`settings.png`](settings.png) | Dark and light, closed and with the Playing media dropdown open |
| Round 1 (archived) | [`round-1/compare.png`](../round-1/compare.png) and the rest of `round-1/` | Options A, B and C, as first shown |

`tools/gen.py` writes the HTML (`VARIANTS` holds the funnel numbers). Change it and run
`tools/render.sh` to regenerate the three sheets.

## 1. House rules this respects

From NullBee `resume(ravel)` (Project Book §4 "Look & design", Drift Guard) and the locked RAV-4 /
RAV-30 references:

| Asset | What it fixes for this design |
|---|---|
| `01a26c13-a294-731f-8620-ec5ea118a677` Ardia Bottom Sidebar Media Player & Tray Reference | The card stays the Ardia card: 28 px art, title / channel, scrub, −15 / play / +15, PiP, volume, × in the header. Only its bottom edge changes. |
| `01a26956-7e27-7296-b8e7-2e916d326fee` Sidebar Layout Reference | Player sits in the SidebarTray slot directly above the strip; the funnel lives in the 12 px between them. |
| `01a2695a-9b34-7195-bdb3-a840a0bb9afa` Gold-Standard Craft & Density (Mac Ardia) | Tight density: the stack's fanned cards are 34 px rows; the only extra height is the 6 px the card lifts while a funnel shows. |
| `01a26c9e-53dd-7d26-a77e-a4b26b206337` Ardia Active Tab Ambient Glow & Hover-Only Action | The neck's glow and "hover reveals, rest stays quiet" come from here. |

Memory rules:
- **The bottom strip stays ultra-clean.** At rest nothing in the strip changes: the neck stops above
  the dot (subtle 7 px, medium 3 px). Only on hover does a dot grow and light, the way RAV-42's
  tooltips and drop states already change it. **Bold** touches the dot at rest, which bends this rule;
  that's the main reason it isn't the pick.
- **Sleeping tabs carry no markers.** Sleeping media is only dimmed (art α0.55 and desaturated, title in
  `textSecondary`), and its funnel dims with it. No snowflake, no "asleep" word.
- **Lucide icons, Motion.qml tokens, Ardia-grade micro-animation:** see §6.
- **Plain words:** "Space", "follows me", "stays in its Space", "paused", "dismissed".

## 2. What happens today (code read on `main` at 177efcb)

- `MediaController::recomputePrimaryMedia()` (`shell/src/media/MediaController.cpp:1470`) picks **one**
  tab from **every** Space: playing beats paused, then the most recent. There is no Space filter.
- A tab is skipped only when it's unloaded (`!isLoaded`) or an assistant opened or drives it
  (`agentOpened` / `agentActive`). A **frozen** tab is still loaded, so a frozen video from another
  Space can be the player's pick. That is what Erik saw.
- When a tab unloads, `handleTabUnloaded()` (`:1035`) drops its media state, so an unloaded video
  disappears with its title, artwork and position (smart resume keeps the position in
  `DiscardSnapshot::media`, but the player never reads it).
- Dismiss is one global flag (`m_dismissed`, `visibleInTray()` `:1596`): × hides the player, audio keeps
  playing, and the player comes back when any media starts or resumes.
- The player stays visible while its own tab is on screen.
- `MprisService` publishes whatever `MediaController` picked, so a Sandboxed Space's video title shows
  in the desktop's media widget.
- `MiniMediaPlayer.qml` shows exactly one card; `SidebarTray.qml` hosts it above `BottomStrip.qml`.

## 3. References

- **Ardia** (`crates/ardia-ui/src/media/sidebar_player.rs`, `session.rs`): media is scoped to its
  profile by default (`playingNowAcrossProfiles = false`); a tab that was already paused when you left
  doesn't get a player ("left paused"); asleep, frozen or discarded tabs never report media; the player
  hides while the media tab is shown; private windows never share. Several media: up to two 40 px chips
  and three 34 px stack rows. Card swap 160 ms, expand 220, collapse 180 after a 160 ms delay.
- **Zen** (from memory; no assets copied): several sources stack as cards, one in front, the rest
  behind; hover fans them out. Erik likes this; it's the stack here.
- **Arc**: playing media follows you across Spaces in the sidebar footer; clicking it jumps to the tab.
  No "where is this from" cue, which is Erik's problem.

## 4. The design

### 4.1 The funnel

One glass shape: the card's rounded rectangle with a neck inserted into its bottom edge. The neck is
two cubic curves from the mouth's shoulders down to a round tip (the tip is a half circle of the neck's
width), so there's no seam between card and neck.

| | Subtle | **Medium ★** | Bold |
|---|---|---|---|
| Mouth width (along the card edge) | 30 px | **58 px** | 150 px |
| Shoulder radius (where the edge turns down) | 8 | **13** | 18 |
| Neck width at the tip | 2.5 | **5** | 7 |
| Gap above the dot at rest | 7 px | **3 px** | 0 (touches) |
| Accent tint at the tip (fill) | α0.28 | **α0.36** | α0.50 |
| Accent rim (stroke) | α0.40 | **α0.70** | α0.90, from 55 % of the card's height down |
| Hover glow | none | **α0.42** | α0.60 |

- **Fill:** a vertical gradient from the card's normal glass fill (dark white α0.095, light black
  α0.065) at the mouth to the Space accent × tint at the tip. **Stroke:** the card's stroke (α0.13,
  hover α0.16) blending into the accent rim along the neck. **Glow:** a blurred copy of the neck only,
  in the accent, on hover only. At rest tint and rim run at 70–75 % and there's no glow.
- **When it shows:** only when the front card's media isn't from the current Space (and isn't an
  Essential, which has no Space). While it shows, the card lifts 6 px: the tray-to-strip gap goes from 6
  to 12 so the neck has room.
- **Rest:** the tip stops the variant's gap above the dot's top edge. The dot is unchanged (6 px, normal ink).
- **Hover:** the card opens as today; the tip goes down to the dot's centre; the dot grows 6 → 8 px and
  takes the Space's accent with a soft halo. Second line of the open card: `● Space · Artist`.
- **Lean:** the mouth's centre follows the dot's x, clamped so the mouth never enters the card's rounded
  corners (`R + mouth/2 + shoulder + 2` from each side). Past that, the neck bends: its curves run from
  the clamped mouth to the dot, so a far dot gets a smooth diagonal neck.
- **Icon Spaces:** if a Space shows an icon instead of a dot, the tip lands on the icon pill's centre and
  the pill takes the accent α0.18 fill it already uses for drag-accept.
- **The dot isn't on screen** (many Spaces, strip scrolled): no funnel; the open card still names the Space.

### 4.2 Two or more media: the stack

- **Rest:** the front card as above; up to two 4 px card edges peek above it; with three or more, a small
  count ("3") sits before the time. Only the front card funnels.
- **Hover:** the stack fans upward into 34 px cards (22 px art, title, `● Space` at the right), with the
  front card opening into the full player at the bottom. At most three fanned cards, then "N more".
  Click a card to swap it into the front.
- **Funnels in a fanned stack:** the one funnel stays on the bottom (open) card, because a neck can't
  start from a card in the middle without crossing the cards below it. It serves the card you're
  pointing at: point at a fanned card and the funnel glides to that card's dot. Every other card from
  another Space gets a **strand**: a hairline neck (1.6 px, mouth 6 px) from the bottom card's edge to its
  dot, fading in from under the card, with its dot tinted (accent α0.85, not lit). Pointing at a card
  thickens its strand to the full neck. Media from the current Space and Essentials get no strand.
- **Later, "Up next":** see §8.4; the stack has room for a queue card without a redesign.

### 4.3 Sleeping media

- Look: card and funnel dim together (art α0.55, title `textSecondary`), the time stays (`-24:08`), play
  glyph. No marker.
- With **Paused media: Stays in its Space** (default) it shows only back in its own Space, so it has no
  funnel. With **Follows me** it shows everywhere and its funnel is dimmed too.
- **Play** wakes (frozen) or reloads (unloaded) the tab in the background without switching tabs, seeks
  to the saved position and plays. **PiP** does the same, then PiP; the PiP button lights only once the
  video is really in PiP. Scrub / ±15 on an unloaded item sets the resume position. (The wake itself is
  the RAV-30 wake lane's job; this design needs the item to survive sleep.)

### 4.4 Picture-in-Picture

A PiP'd video counts as playing. In another Space it follows (with its funnel) unless Playing media is
"Stays in its Space"; "Pauses" never pauses it, since you popped it out on purpose. The PiP button is lit.

## 5. Behaviour, exactly

### 5.1 Which media the player knows about

A **media item** is a tab with a controllable media element and a title or artwork (today's rule),
**except** (never listed, never in MPRIS): tabs an assistant opened or drives (`agentOpened`,
`agentActive`), every tab in the **Automation Space** (`TabManager::isAutomationWorkspace`), and
muted / ad-only suppressed media, as today.

Items survive sleep: a frozen or unloaded tab keeps its item (title, artist, artwork, favicon, duration,
last position). Closing the tab removes it at once. A live stream is dropped once its tab unloads (no
position to go back to); while frozen it shows `LIVE` dimmed and Play rejoins live.

### 5.2 Which items show in the current Space

Always: items whose tab is in the **current Space** (any state), and **Essentials** (no Space, RAV-54;
shown everywhere, never a funnel).

Items from **other Spaces**:

| | Playing | Paused or sleeping |
|---|---|---|
| **Playing media: Follows me** (default) | shown, with funnel | per Paused media |
| **Playing media: Stays in its Space** | not shown (still audible; media keys reach it) | per Paused media |
| **Playing media: Pauses** | leaving the Space paused it, so it's now paused | per Paused media |
| **Paused media: Stays in its Space** (default) | — | not shown ("left paused", like Ardia) |
| **Paused media: Follows me** | — | shown, dimmed, with a dimmed funnel |

- "Paused here": if you pause other-Space media **from the player** while you're elsewhere, it stays in
  the Space you're in until you leave it, so you can resume it.
- **Pauses** pauses audible media in the Space you leave, except PiP and the Peek window. Coming back
  doesn't auto-resume.
- **Never** in another Space, whatever the settings: items from a **Sandboxed Space**, and items from
  another window (a private window has its own player and never shares).
- **Keep paused media:** a paused or sleeping item stays listed until dismissed (default), for 1 hour /
  1 day after it last played, or not at all (Don't keep: it leaves the list the moment it pauses).

### 5.3 Hide while you're watching it

With `hide_when_watching` on (default), an item is skipped while its tab is the tab on screen (the
focused pane in Split View counts; a background pane doesn't). If it was the front card, the next item
takes the front; if none, the player folds away (`rowFold`). It returns the moment you switch away. A
video in PiP isn't "on screen", so the player shows it.

### 5.4 Which item is the front card

Playing in the current Space → playing elsewhere (newest start first) → paused here → paused or
sleeping (most recently played first). The first is the front card, the next three fan out, the rest
are "N more". Nothing reorders while you hover or drag the scrubber; it waits until the stack folds.

### 5.5 Dismiss (×)

Per item, not global. Playing → pause, then hide. Paused or asleep → hide. A dismissed item comes back
only if it starts playing again (from the page, media keys or MPRIS). Hidden items are forgotten on restart.

## 6. Motion (Motion.qml tokens)

### 6.1 The funnel

| What | Token (duration, curve) | Detail |
|---|---|---|
| **Grows**: lift | `Motion.rowGrow` (180, `snappyCurve`) | Tray-to-strip gap 6 → 12 when the front card becomes other-Space media. |
| **Grows**: pour | delay `Motion.rowFadeDelay` (50), then `Motion.peekGrow` (205, `drawerCurve`) | Mouth widens 0 → its width and the tip pours down to its rest point, the same curve as Peek's growth. |
| **Grows**: tint | `Motion.rowFadeIn` (140) | Accent tint and rim fade in. |
| **Reaches** (hover) | card opens on `Motion.ms(220)` `emilEaseOut`; tip `Motion.quick` (140, `emilEaseOut`) | The tip travels the last few px into the dot's centre. |
| Dot lights | `Motion.quick` | 6 → 8 px and ink → accent; halo and neck glow on `Motion.fade(140)`. |
| **Retracts** (leave) | after the 160 ms collapse delay: `Motion.hoverOut` (200, `leaveCurve`) | Tip back to rest, dot back on `Motion.quick`, glow out. A quick pass never flickers. |
| **Retracts** (gone) | `Motion.rowFold` (200, `hideCurve`), then the lift reverses | When the media goes home, stops or is dismissed, the neck draws up into the card, then the gap closes. |
| **Leans** (live) | bound, no animation of its own | The tip's x is bound to the live dot centre, so when the pager slides or the active pill changes width (`Motion.quick`), the tip simply follows. |
| **Leans** (new target) | `Motion.hoverGlide` (95, `emilEaseOut`); mouth trails by `Motion.staggerStep` (14) | A new dot (pointing at another stack card, a tab moved to another Space): the tip glides, the mouth follows a beat later, so the neck bends, then straightens. |
| Sleeping dim | `Motion.fade(240)` | Card and funnel together, the same length as `loadingFade`. |

### 6.2 The stack and the card

| What | Token | Detail |
|---|---|---|
| Fan out | `Motion.listMove` (220, `snappyCurve`) + `Motion.staggerStep` (14) per card | Cards rise from behind the front card. |
| Strands | `Motion.rowGrow` + `staggerStep` per strand, after the cards land | Pointed-at strand thickens 1.6 → 5 px on `Motion.quick`. |
| Fold back | `Motion.rowFold` (200) | Strands first, then cards. |
| Peek edge | 4 px slide on `Motion.quick` | When a second item arrives. |
| Swap a card into the front | cross-fade `Motion.ms(160)` | Ardia SWITCH_MS 160. |
| Card open / close | `Motion.ms(220)` `emilEaseOut` / `Motion.ms(180)` `easeInOutCurve` | Unchanged. |
| Hide while watching | `Motion.rowFold` out, `Motion.rowGrow` back | Same as any item leaving or arriving. |
| Press | `pressScaleControl` 0.97 / `pressScaleIcon` 0.92 with `springPress` | As today. |

**Reduced motion:** the funnel and strands fade in and out at full length (`fade()`, ≤ 150 ms): no
growth, no lean glide, no fan; the dot only changes colour. **Off:** instant.

New named tokens (all built from existing ones): `mediaFunnelLift: rowGrow`, `mediaFunnelDelay:
rowFadeDelay`, `mediaFunnelPour: peekGrow`, `mediaFunnelReach: quick`, `mediaFunnelRetract: hoverOut`,
`mediaFunnelFold: rowFold`, `mediaFunnelLean: hoverGlide`, `mediaSwitch: ms(160)`, `mediaSleepDim: fade(240)`.

## 7. Settings, exact wording

Settings → Media. Two cards:

**Media**

| Row | Description | Control | Default | Config |
|---|---|---|---|---|
| Auto picture-in-picture | Pop playing video out when you switch tabs. | toggle | on | `media.auto_pip` (exists) |
| System media controls | Use media keys and your desktop's player controls. | toggle | on | `media.mpris` (exists) |

**Sidebar player**

| Row | Description | Control | Default | Config |
|---|---|---|---|---|
| Mini player in sidebar | Show what's playing at the bottom of the sidebar. | toggle | on | `media.mini_player` (exists) |
| ↳ **Hide while you're watching it** | Tuck the player away while its tab is on screen. | toggle | **on** | `media.hide_when_watching = true` |
| ↳ **Playing media** | When you switch to another Space. | dropdown | **Follows me** | `media.playing_elsewhere = "follow"` |
| ↳ **Paused media** | Videos you paused, even after their tab goes to sleep. | two-way segmented | **Stays in its Space** | `media.paused_elsewhere = "stay"` |
| ↳ **Keep paused media** | So you can pick up where you left off. | dropdown | **Until dismissed** | `media.keep_paused = "dismissed"` |

Dropdown items:
- Playing media: **Follows me** *(Keeps playing. The player shows it everywhere and funnels to its
  Space.)* · **Stays in its Space** *(Keeps playing. The player shows it only in its own Space.)* ·
  **Pauses** *(Leaving the Space pauses it. Picture-in-Picture keeps playing.)*
- Keep paused media: **Until dismissed** · **For 1 hour** · **For 1 day** · **Don't keep**.

Rules:
- The four child rows are indented and dim when the mini player is off (`rowEnabled:
  RavelConfig.mediaMiniPlayer`), **except Playing media**, because Pauses matters with or without the player.
- **Paused media** dims when Keep paused media is Don't keep (nothing paused stays to place).
- All four show `NEW` for the first release (RAV-51 badges), are in the Settings search index, and Reset
  Media resets them.
- What was merged: Erik's "Show media from other Spaces" + "Pause media when you switch Spaces" toggles
  are the one **Playing media** dropdown (on = Follows me; off + unchecked = Stays in its Space; off +
  checked = Pauses), so no toggle ever does nothing because another is off. "Paused media" is a
  two-way segmented control rather than a dropdown, so both choices are visible.
- Not a setting: the ×, and the funnel strength (Erik picks one; it ships as the only look).

## 8. Builder notes

### 8.1 Data

A per-item record in `MediaController`, kept across freeze and unload (today's `TabMediaState` plus):

| Field | Source |
|---|---|
| `tabId` | as today |
| `workspaceId` | `TabEntry::workspaceId`, read live (a tab moved to another Space moves its funnel) |
| `isEssential` | `TabEntry::isEssential` (no Space; never a funnel; shown everywhere) |
| `spaceSandboxed`, `spaceAutomation` | `TabManager::isWorkspaceSandboxed()` / `isAutomationWorkspace()` |
| `lifecycle` | `TabEntry::lifecycleState` (Awake / Dozing / Frozen / Discarded): drives the dim, and "wake first" on Play |
| `isPlaying`, `isInPip`, `pausedHereSpaceId` | for §5.2 (left paused, paused here, PiP never paused by a switch) |
| `isOnScreen` | the tab is the focused tab (or focused Split View pane) of this window: for `hide_when_watching` |
| `positionSec`, `durationSec`, `isLive` | live while loaded; on unload from `DiscardSnapshot::media` (smart resume, RAV-48) |
| `title`, `artist`, `artworkUrl`, `faviconSource` | cached at the last good probe, so an unloaded item still looks right |
| `lastPlayedMs` | for "For 1 hour / 1 day" and ordering |
| `dismissed` | per item (replaces the global `m_dismissed`) |

Expose a `QAbstractListModel` (`MediaItemsModel`: the roles above plus `spaceName`, `spaceAccent`,
`spaceIcon` from `TabManager::workspaceNameForId` / `workspaceAccentForId`, and a computed
`fromOtherSpace`) and a filtered, ordered view for the window's current Space (`visibleItems`, §5.2–5.4).
Keep today's single-item properties (`title`, `isPlaying`, …) bound to `visibleItems[0]` so existing
tests keep working.

### 8.2 System media controls (MPRIS / Dynamic Island): private media stays out

`MprisService` must read its own pick, `mprisItem`, not the sidebar's front card:
- the most relevant **audible** item across all Spaces of normal windows (so media keys reach what you
  hear even under "Stays in its Space"), then the most recent paused one;
- **never** an item from a **Sandboxed Space**, a **private window**, the **Automation Space** or an
  assistant's tab. Their title, artist, artwork and URL must never reach D-Bus. If the only media
  playing is sandboxed, MPRIS shows nothing (unregister, or publish `Stopped` with no metadata, as when
  nothing plays today); media keys then don't reach it, and it's controlled from the player inside its
  own Space.
- This is independent of the "System media controls" toggle, which stays on/off for everything else.
- RunicOS's Dynamic Island reads MPRIS, so it follows automatically; nothing Ravel-side is RunicOS-specific.
- Add the rule to the Sandboxed Spaces docs: "Media in a Sandboxed Space stays in that Space: it never
  appears in another Space's player or in your desktop's media controls."

### 8.3 QML

| File | Change |
|---|---|
| `components/MiniMediaPlayer.qml` | Becomes the stack: the front card (today's card, plus sleeping dim, `● Space · Artist` second line when `fromOtherSpace`, per-item ×, count), peek edges, fanned 34 px cards, swap cross-fade. Exposes `funnelTargetWorkspaceId` (front card, or the pointed-at fanned card) and the list of strand targets. |
| new `components/MediaStackCard.qml` | Fanned 34 px card: art 22, title 11.5/500, `● Space` 10/`textTertiary` at the right, state glyph (Lucide `audio-lines` / `pause`). |
| new `components/MediaFunnelShape.qml` | The card's glass as one `QtQuick.Shapes` `Shape` (`preferredRendererType: Shape.CurveRenderer`): a `ShapePath` of the rounded rect with the neck inserted in the bottom edge (two `PathCubic`s + `PathArc` tip, as in `tools/gen.py` `card_outline` / `funnel_curves`), `LinearGradient` fill and stroke (§4.1). Properties: `tipX` (bound to the dot), `reach` (0 rest → 1 hover), `grow` (0 → 1), `variant` numbers, `accent`, `dimmed`. Glow: a second neck-only `ShapePath` under a `MultiEffect` blur, opacity = `reach × glow`. Strands: the same component with the strand numbers and no card body. Replaces round 1's `MediaSpaceThread`. Drawn in an overlay item spanning the tray's bottom edge and the strip, so the neck can cross into the strip without clipping. Draws nothing if the dot isn't visible. |
| `components/SpaceSwitcher.qml` | `function dotCenterX(workspaceId)` (mapped to the overlay, `NaN` if off screen); `property string mediaLitWorkspaceId` → that dot 8 px accent with halo; `property var mediaTintedWorkspaceIds` → accent α0.85 (strands). Icon Spaces: accent α0.18 pill fill. Tooltip unchanged. |
| `components/SidebarTray.qml`, `Sidebar.qml` | Host the funnel overlay between tray and strip (both in `sidebarColumn`); animate the tray-to-strip gap 6 ↔ 12 (`mediaFunnelLift`). |
| `components/SettingsMedia.qml` | "Sidebar player" card with the four child rows (§7); search index and Reset Media. |
| `Theme.qml` / `Motion.qml` | Theme: `mediaFunnelMouth 58`, `mediaFunnelShoulder 13`, `mediaFunnelNeck 5`, `mediaFunnelRestGap 3`, `mediaFunnelTint 0.36`, `mediaFunnelRim 0.70`, `mediaFunnelGlow 0.42` (medium; swap for Erik's pick from §4.1), `mediaStrandNeck 1.6`, `mediaFunnelLift 6`, `mediaRowH 34`, `mediaRowArt 22`, `mediaPeekH 4`, `mediaSleepDimOpacity 0.55`. Motion: §6. |
| `RavelConfig` | `media.hide_when_watching` (bool), `media.playing_elsewhere` ("follow" / "stay" / "pause"), `media.paused_elsewhere` ("stay" / "follow"), `media.keep_paused` ("dismissed" / "1h" / "1d" / "off"); hot-reloaded; invalid values warn and fall back to the defaults. |

### 8.4 Room for "Up next" later

Don't build it now, but keep the stack a plain list of cards fed by `visibleItems`, so a later "Up next"
card (Erik's "Play this folder as a queue") can be one more item with `kind: queued` behind the front
card, with no funnel and no redesign.

### 8.5 Edge cases

- **Private windows:** their own player; never shown in a normal window or vice versa; never in MPRIS.
- **Sandboxed Space:** never shown outside it, under any setting; never in MPRIS (§8.2); still paused by
  a switch under "Pauses".
- **Automation Space / assistant tabs:** never listed, never in MPRIS, never paused by a Space switch
  (an assistant may be mid-task).
- **Tab closed:** item removed now. If it was the front card, the next one swaps in; if none, the funnel
  folds (`rowFold`), then the card.
- **Tab moved to another Space:** `workspaceId` is live; the funnel leans to the new dot
  (`mediaFunnelLean`), or folds if it's now the current Space.
- **You switch to the media's Space:** it's no longer "other Space", so the funnel folds while the
  pager slides; switching away grows it again.
- **Space deleted or renamed:** deleted → its tabs and items go; renamed → the name updates live.
- **Essentials:** no Space, so no funnel or strand; shown everywhere.
- **Dot not on screen** (strip scrolled): no funnel or strand; the open card names the Space.
- **Sidebar collapsed / hover-peek / Zero-Chrome:** no player, as today; the funnel only draws while the
  strip is visible.
- **Hide while watching + Split View:** only the focused pane hides its media; the other pane's media shows.
- **Two items in one tab** (rare): one item per tab, as today.
- **Compact / comfortable density:** the funnel's numbers are in px of the default density; scale them
  with the row height token, and keep the tip on the dot centre at every density.

### 8.6 Tests to add

`test_media_controller`: Space filter for every Playing × Paused combination; left paused vs paused here;
PiP never paused by "Pauses"; Essentials everywhere; Sandboxed and Automation exclusions;
`hide_when_watching` with Split View focus; frozen and unloaded items keep metadata and position (from a
`DiscardSnapshot`); `keep_paused` 1h expiry with an injected clock; per-item dismiss and reappear on play;
ordering §5.4. `test_mpris_service`: a sandboxed or private item is never published (metadata empty, not
just hidden), and media keys go to the audible non-sandboxed item. QML: a `--verify-media-spaces`
offscreen gate: the funnel tip x equals `dotCenterX` ±1 px at every density and for a far dot; the tip
stops `restGap` above the dot at rest; nothing in BottomStrip changes at rest; no funnel for current-Space
media or Essentials.

### 8.7 Suggested build steps

1. Item model that survives sleep, Space filter, per-item dismiss and the × rule (fixes Erik's bug with
   no visual change), plus the MPRIS private-media rule.
2. Settings rows and config keys, including `hide_when_watching`.
3. `MediaFunnelShape` and the SpaceSwitcher hook.
4. The stack: peek edges, fan-out, strands, swap.

## 9. Questions for Erik

1. **Funnel strength:** subtle, medium (recommended) or bold? See `funnel-variations.png`.
2. **Hide while you're watching it** defaults to on (Ardia's way, a change from today). OK?
