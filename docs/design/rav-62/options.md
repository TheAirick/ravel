# RAV-62 design: the sidebar media player across Spaces and for sleeping videos

NullBee: [RAV-62](https://nullbee.com/f/RAV-62), under RAV-30 (bottom-tray Mini Media Player). Date: 2026-12-16.
Status: **round 3, with Erik's picks.** No product code. The Play / PiP bug on a sleeping video is a
separate builder lane (`TheAirick/rav-30-media-wake`); this doc decides what the player shows and how
it looks and moves. Earlier rounds are kept for the record: [`round-1/`](round-1/) (options A, B, C)
and [`round-2/`](round-2/) (the funnel in three strengths, with strands on the stack).

## For Erik (one screen)

**Your picks are in:** the **subtle** funnel, and **Hide while you're watching it** on by default.

**The funnel, refined.** When the player shows something **playing** in another Space, the card's bottom
edge curves down into a thin glass neck that points at that Space's dot in the bottom strip.
- **The shoulders are the card's own corner turned inside out:** the same 12 px radius the card's corners
  use, curving the other way. The neck below them stays thin (4 px, narrowing to 2.5 px at the tip),
  so the whole funnel is only 28 px wide where it leaves the card.
- **At rest** it stops just above the dot. **On hover** it reaches into the dot, which lights up in the
  Space's colour.

**Only while it plays.** A paused video from another Space has **no funnel**. A small Space chip
("● Test") on the card says where it's from instead.
- **Press play:** the funnel grows out of the card. The mouth opens first, then the neck pours down
  toward the dot. It takes a quarter of a second.
- **Pause:** it draws back up, neck first, then the chip returns. It waits 300 ms first, so a seek or
  a track change never makes it flicker.

**Two or more at once: no more strands.**
- **Only the front card** gets a funnel, and only when it's playing media from another Space.
- **The cards above it** each carry a **Space chip** (the Space's colour dot and its name).
- **In the strip**, a Space's dot wears its colour while something is playing there. The chip and the
  dot together show where each thing comes from. At rest it's still just dots, so the strip stays
  clean: no new controls, no rings, no motion.
- **Pointing at a card above** highlights it and lights its Space's dot. **Clicking it** swaps it to the
  front: the two cards trade places in a quick cross-fade and the funnel glides over to the new dot.
- **The front card's chip:** it shows when its media is from another Space but paused (no funnel to
  show the way). It doesn't show when the media is from the Space you're in, because that's home.

**Unchanged from round 2:**
- The stack's look.
- Sleeping media waits in its own Space, dimmed, and carries on from the same second.
- The × pauses and hides something that's playing, and only hides something paused.
- Sandboxed Space media never shows elsewhere or in your desktop's media controls.
- The settings.

**Settings → Media → "Sidebar player"** (defaults in bold): **Hide while you're watching it: on** ·
Playing media: **Follows me** · Paused media: **Stays in its Space** · Keep paused media: **Until dismissed**.

**Look at:** [`design.png`](design.png) (every state, dark and light), [`stacked.png`](stacked.png) (the
stack, side by side in dark and light, the swap, and the strip's dot states) and
[`funnel-motion.png`](funnel-motion.png) (grow and retract, frame by frame).

**One small question:** should the cards above the front one show a chip even when they're from the
Space you're in? I've shown it (it keeps the column even); it could be left off.

---

## Mockups

Static HTML/CSS. `tools/render-cloud.sh` renders them at 2× on the shared cloud builder, under the
shared cloud lock, so nothing heavy runs on the desktop. `tools/render.sh` is the same render on the
local machine. Real default-density sizes: sidebar 308 px, 8 px padding, 34 px rows, the 40 / 124 px
player with radius 12, the 28 px strip, 6 px dots and the 16 × 6 active pill. Lucide icons.

| Sheet | PNG | What's in it |
|---|---|---|
| **The design** | [`design.png`](design.png) | Dark and light, 9 panels each: 1 rest (this Space) · 2 other Space, playing · 3 other Space, hover · 4 other Space, paused (chip, no funnel) · 5 a dot far to the side · 6 the stack · 7 sleeping, back home · 8 sleeping with "Paused media: Follows me" · 9 Picture-in-Picture. Motion in short at the bottom. |
| **The stack** | [`stacked.png`](stacked.png) | Six states, each dark and light side by side: A rest · B hover · C pointing at an upper card · D after the click · E front card paused · F front card from this Space. Then the swap frame by frame (dark and light) and the strip's dot states at 3×. |
| **Funnel motion** | [`funnel-motion.png`](funnel-motion.png) | Grow and retract frames in dark and light, a timing chart, and the reduced-motion fade |
| Settings → Media | [`settings.png`](settings.png) | Unchanged from round 2: dark and light, closed and with the Playing media dropdown open |
| Earlier rounds | [`round-2/`](round-2/), [`round-1/`](round-1/) | Round 2: funnel strengths and strands. Round 1: options A, B and C. |

`tools/gen.py` writes the HTML. `FUNNEL` holds the funnel's numbers; `grow_state` / `retract_state`
hold the motion timings. Run `tools/render-cloud.sh` (or `tools/render.sh`) to regenerate.

## 1. House rules this respects

From NullBee `resume(ravel)` (Project Book §4 "Look & design", Drift Guard) and the locked RAV-4 /
RAV-30 references:

| Asset | What it fixes for this design |
|---|---|
| `01a26c13-a294-731f-8620-ec5ea118a677` Ardia Bottom Sidebar Media Player & Tray Reference | The card stays the Ardia card: 28 px art, title / channel, scrub, −15 / play / +15, PiP, volume, × in the header. Only its bottom edge changes, and only while it plays. |
| `01a26956-7e27-7296-b8e7-2e916d326fee` Sidebar Layout Reference | Player sits in the SidebarTray slot directly above the strip; the funnel lives in the 12 px between them. |
| `01a2695a-9b34-7195-bdb3-a840a0bb9afa` Gold-Standard Craft & Density (Mac Ardia) | Tight density: upper stack cards are 34 px rows, the chip is 18 px, the funnel 28 px wide at the card. |
| `01a26c9e-53dd-7d26-a77e-a4b26b206337` Ardia Active Tab Ambient Glow & Hover-Only Action | "Hover reveals, rest stays quiet": the dot only lights on hover. |

Memory rules:
- **The bottom strip stays ultra-clean.** At rest the strip is still only dots. The one new state is
  colour on a plain 6 px dot while media plays in that Space: no ring, no pulse, no new control, same
  size. The funnel stops 7 px above the dot at rest. Lighting (8 px with a glow) happens on hover only.
- **Sleeping tabs carry no markers.** Sleeping media is only dimmed (art α0.55 and desaturated, title in
  `textSecondary`). Sleeping means paused, so it never has a funnel, and its Space's dot isn't coloured.
- **Lucide icons** (`x`, `play`, `pause`, `picture-in-picture-2`, `volume`, `audio-lines`, `check`,
  `chevron-down`), **Motion.qml tokens** (§6), **Ardia-grade micro-animation**.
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
- `MiniMediaPlayer.qml` shows exactly one card with a literal `radius: 12`; `SidebarTray.qml` hosts it
  above `BottomStrip.qml`. `SpaceSwitcher.qml` colours a dot today only for the current Space (the
  accent pill), drag-and-drop states and the assistant indicator (`agentTint(accent)` plus a pulsing
  12 px ring).

## 3. References

- **Ardia** (`crates/ardia-ui/src/media/sidebar_player.rs`, `session.rs`):
  - Media is scoped to its profile by default (`playingNowAcrossProfiles = false`).
  - A tab that was already paused when you left it doesn't get a player ("left paused").
  - Asleep, frozen or discarded tabs never report media.
  - The player hides while the media tab is shown.
  - Private windows never share.
  - Card swap 160 ms, expand 220, collapse 180 after a 160 ms delay.
- **Zen** (from memory; no assets copied): several sources stack as cards, one in front and the rest
  behind; hover fans them out. Erik likes this, and it's the stack here.
- **Arc**: playing media follows you across Spaces in the sidebar footer, with no "where is this from" cue.

## 4. The design

### 4.1 The funnel (subtle, with card-radius fillets)

One glass shape: the card's rounded rectangle with a neck inserted into its bottom edge.

| Part | Value |
|---|---|
| Fillets (shoulders) | Concave quarter circles, radius **= the card's corner radius** (12 at every density today; `Theme.radiusMediaCard`, §8.3). Each turns the bottom edge from horizontal to straight down. |
| Stem | 4 px wide where the fillets end. The fillets need no wider mouth: the funnel is **28 px** wide at the card (4 + 2 × 12), narrower than round 2's subtle (46 px with its 8 px shoulders). |
| Neck | Two cubic curves from the stem down to a round tip 2.5 px wide (a half circle). Control points at half the neck's length, so the stem leaves the fillets vertically and lands on the tip vertically. |
| Rest | Tip 7 px above the dot's top edge (the dot itself unchanged except for its media colour, §4.3). |
| Hover | Tip at the dot's centre; the dot grows 6 → 8 px with a soft glow in the Space's colour. |
| Fill | Vertical gradient from the card's glass fill (dark white α0.095, light black α0.065) at the card edge to the Space colour α0.28 at the tip (α0.20 at rest). |
| Rim | The card's 1 px stroke (α0.13, hover α0.16) blending into the Space colour α0.40 at the tip (α0.30 at rest). No glow. |
| Position | The mouth's centre follows the dot's x, clamped so the fillets never reach into the card's rounded corners (`radius + 2 + 12 + 2` from each side). Within that range the funnel stands straight under the dot. A dot beyond it (only with very many Spaces) makes the neck **lean**: the cubic curves run from the clamped mouth to the dot. |
| Lift | While the **front card is from another Space** (playing or not), the tray-to-strip gap is 12 px instead of 6 so the neck has room. The lift depends on the Space only, never on play / pause, so the tab list above never moves when you pause. |

**When it shows:** front card + from another Space + **playing** (buffering counts as playing) + its
dot visible in the strip. Never for media from the current Space, Essentials (no Space), paused or
sleeping media, upper stack cards, or when the strip is scrolled so the dot is out of view.

### 4.2 The Space chip

`● Test`: 18 px tall pill, ink α0.07 fill, 6 px dot in the Space's colour, name 10.5 px / 600 in
`textSecondary`, 6 px left / 7 px right padding, at most 96 px wide (the name elides). **Compact form**
is the dot alone in an 18 px circle. It's used when the card is narrower than 240 px, and on the front
card when the stack's count is also shown.

| Card | Chip |
|---|---|
| Front card, other Space, **playing** | none (the funnel shows the way) |
| Front card, other Space, **paused or asleep** | chip before the time (compact if the count shows) |
| Front card, current Space or Essential | none |
| Front card, expanded (hover) | none; the second line already reads `● Test · Artist` |
| Upper cards (fanned stack) | always, including the current Space's media (keeps the column even; see the question for Erik) |

On play, the chip fades out as the funnel grows. On pause, it fades back in after the funnel has
retracted (§6.1).

### 4.3 The strip: a dot wears its Space's colour while media plays there

| State | Look | When |
|---|---|---|
| Idle | 6 px, ink α0.35 (today) | — |
| **Media playing** (new) | 6 px, the Space's colour at α0.75 (dark) / α0.80 (light). No ring, no pulse, no size change | Something **playing** in that Space (not paused, not asleep). Not for the current Space (its pill already has the colour), Sandboxed Spaces or the Automation Space. |
| Pointed at | 8 px, full colour, soft glow (round 2's "lit") | Hover only: the funnel's front card while expanded, or an upper card you point at |
| Current Space | the 16 × 6 accent pill (today) | unchanged |
| Assistant working / needs you | `agentTint(accent)` dot + pulsing 12 px ring (today) | **Wins over the media colour.** The ring keeps the two apart. |

Precedence in `SpaceSwitcher`'s colour chain: drop states → blocked → current → assistant → **pointed
at** → **media playing** → drag / hover / idle. The colour changes on `Motion.fade(240)`. Icon Spaces
(a Space with an icon instead of a dot) take the media colour as the icon's tint at α0.75 / 0.80, and
"pointed at" as the accent α0.18 pill fill they already use for drag-accept.

### 4.4 The stack (two or more media)

- **Rest:** the front card. Up to two 4 px card edges peek above it, plus a count with three or more.
  Only the front card can funnel.
- **Hover:** the stack fans upward into 34 px cards: 22 px art, title, a 12 px Lucide `audio-lines`
  glyph if it's playing (paused ones are dimmed), and the Space chip at the right. The front card opens
  into the full player. At most three upper cards, then "N more".
- **Pointing at an upper card:** the card takes the hover fill and its Space's dot lights (8 px, glow),
  so the chip and the dot pair up without any line. The front card's funnel steps back to its rest
  length and its dot un-lights, so only one dot is lit at a time. Hover alone never reorders anything.
- **Clicking an upper card swaps it with the front card.** Neither card slot moves; the contents trade
  places:
  - The two contents cross-fade and slide 5 px past each other (stacked.png, "Swap").
  - If both have a funnel, it glides from the old dot to the new one.
  - If only the new one has a funnel, it grows. If only the old one had one, it retracts.
  - After the swap, nothing lights until the pointer moves, so the card now under it doesn't flash its dot.
- A card you bring forward stays in front until you pick another, dismiss it, or close its tab.

### 4.5 Sleeping media

- Look: card dimmed (art α0.55, title `textSecondary`), time stays (`-24:08`), play glyph. No marker.
- Paused, so no funnel and no coloured dot. From another Space (with **Paused media: Follows me**, or
  paused from the player), it carries the chip.
- **Play** wakes (frozen) or reloads (unloaded) the tab in the background without switching tabs, seeks
  to the saved position and plays; then the funnel grows. **PiP** does the same, then PiP. Scrub / ±15 on
  an unloaded item sets the resume position. (The wake itself is the RAV-30 wake lane's job.)

### 4.6 Picture-in-Picture

A PiP'd video counts as playing, so in another Space it follows with its funnel unless Playing media is
"Stays in its Space". "Pauses" never pauses it. The PiP button is lit while it's out.

## 5. Behaviour, exactly

### 5.1 Which media the player knows about

A **media item** is a tab with a controllable media element and a title or artwork (today's rule),
**except** (never listed, never in MPRIS, never colours a dot):
- tabs an assistant opened or drives (`agentOpened`, `agentActive`);
- every tab in the **Automation Space** (`TabManager::isAutomationWorkspace`);
- muted / ad-only suppressed media, as today.

Items survive sleep: a frozen or unloaded tab keeps its item (title, artist, artwork, favicon, duration,
last position). Closing the tab removes it at once. A live stream is dropped once its tab unloads (no
position to go back to); while frozen it shows `LIVE` dimmed and Play rejoins live.

### 5.2 Which items show in the current Space

Always: items whose tab is in the **current Space** (any state), and **Essentials** (no Space, RAV-54;
shown everywhere, never a funnel or chip).

Items from **other Spaces**:

| | Playing | Paused or sleeping |
|---|---|---|
| **Playing media: Follows me** (default) | shown; funnel when it's the front card | per Paused media |
| **Playing media: Stays in its Space** | not shown (still audible, its dot is coloured, media keys reach it) | per Paused media |
| **Playing media: Pauses** | leaving the Space paused it, so it's now paused | per Paused media |
| **Paused media: Stays in its Space** (default) | — | not shown ("left paused", like Ardia) |
| **Paused media: Follows me** | — | shown, dimmed, with a chip |

- "Paused here": if you pause other-Space media **from the player** while you're elsewhere, it stays in
  the Space you're in until you leave it, with a chip, so you can resume it.
- **Pauses** pauses audible media in the Space you leave, except PiP and the Peek window. Coming back
  doesn't auto-resume.
- **Never** in another Space, whatever the settings: items from a **Sandboxed Space**, and items from
  another window (a private window has its own player and never shares).
- **Keep paused media:** a paused or sleeping item stays listed until dismissed (default), for 1 hour /
  1 day after it last played, or not at all (Don't keep: it leaves the list the moment it pauses).

### 5.3 Hide while you're watching it (default on)

An item is skipped while its tab is the tab on screen (the focused pane in Split View counts; a
background pane doesn't). If it was the front card, the next item takes the front. If there's none, the
player folds away (`rowFold`). It returns the moment you switch away. A video in PiP isn't "on screen",
so the player shows it. A Peek over the media tab doesn't change this: the tab under it still counts as
on screen.

### 5.4 Which item is the front card

The order is: a card you brought forward (§4.4) → playing in the current Space → playing elsewhere
(newest start first) → paused here → paused or sleeping (most recently played first). The first is the
front card, the next three fan out, and the rest are "N more". Nothing reorders while you hover or drag
the scrubber; it waits until the stack folds. "Playing" here is the held play state (§6.1's 300 ms): a
seek or a track change never moves a card or the MPRIS pick, and a real pause hands the front over when
the hold ends. A pause made by a Space switch under "Playing media: Pauses" gets no hold.

### 5.5 Dismiss (×)

Per item, not global. Playing → pause, then hide. Paused or asleep → hide. A dismissed item comes back
only if it starts playing again (from the page, media keys or MPRIS). Hidden items are forgotten on restart.
Media keys and MPRIS skip a dismissed paused item (× means "go away"), so in practice it comes back when
you play it in its page.

## 6. Motion (Motion.qml tokens)

### 6.1 The funnel grows and retracts

Two progress values drive the shape: **mouth** (0 → 1: the fillets turn from 0° to 90° of their 12 px
radius, so the mouth widens from 4 to 28 px) and **neck** (0 → 1: the tip travels from the fillets'
ends to its rest point while it narrows from 4 to 2.5 px, and the tint comes in with it).

| Step | Token (duration, curve) | Detail |
|---|---|---|
| **Grow** (play, or playing other-Space media becomes the front card) | | **Mouth first, then neck.** |
| chip out | `Motion.rowFadeOut` (120) | When the front card had a chip. |
| mouth 0 → 1 | `Motion.quick` (140, `emilEaseOut`) | Starts at 0. The edge visibly dips at once, so the press gets feedback. |
| neck 0 → 1 | `Motion.rowFadeDelay` (50), then `Motion.peekGrow` (205, `drawerCurve`) | The same curve as Peek's growth. Done at 255 ms. |
| tint and rim | `Motion.rowFadeIn` (140), with the neck | |
| dot colour | `Motion.fade(240)` | Starts with the play. |
| **Retract** (paused for `mediaFunnelPauseHold` = 300 ms) | | **Neck first, then mouth.** |
| neck and tint 1 → 0 | `Motion.rowFold` (200, `hideCurve`) | |
| mouth 1 → 0 | from 120 ms, `Motion.quick` (140, `easeInOutCurve`) | Done at 260 ms. |
| chip in | from 260 ms, `Motion.rowFadeIn` (140) | |
| dot colour off | `Motion.fade(240)` | |
| **Reverse mid-way** | — | Each progress value is animated from where it is, never restarted. Playing again during a retract grows back from the current shape. |
| **Reach** (hover while playing) | `Motion.quick` (140, `emilEaseOut`) | Tip from rest to the dot's centre; dot 6 → 8 px on `Motion.quick`, glow on `Motion.fade(140)`. |
| **Leave** | after the 160 ms collapse delay: `Motion.hoverOut` (200, `leaveCurve`) | Tip back to rest, dot back on `Motion.quick`. |
| **Lift** | `Motion.rowGrow` (180, `snappyCurve`) | The 6 → 12 px gap, only when the front card becomes / stops being other-Space media; the funnel grows after it lands. |
| **Glide** (swap, tab moved to another Space, pager slides) | `Motion.tabHoverGlide` (95, `emilEaseOut`); mouth one `Motion.staggerStep` (14) behind | While the dot moves with the pager, the tip is simply bound to the live dot centre. |

`mediaFunnelPauseHold` is a new delay, not scaled by motion mode, like `dwellDelay` and the other dwell
timers. Buffering and seeking count as playing, so they never start it.

### 6.2 The stack

| What | Token | Detail |
|---|---|---|
| Fan out | `Motion.listMove` (220, `snappyCurve`) + `Motion.staggerStep` (14) per card | Cards rise from behind the front card. |
| Fold back | `Motion.rowFold` (200) | |
| Peek edge | 4 px slide on `Motion.quick` | When a second item arrives. |
| Pointed card | fill on `Motion.quick`; its dot lights on `Motion.quick` | The front funnel steps back to rest on `Motion.hoverOut`. |
| Swap | content cross-fade + 5 px slide on `Motion.ms(160)` `emilEaseOut` (Ardia SWITCH_MS 160; name it `mediaSwitch`) | Funnel per §4.4: glide, grow or retract. |
| Chip in / out | `Motion.rowFadeIn` / `Motion.rowFadeOut` | |
| Card open / close | `Motion.ms(220)` `emilEaseOut` / `Motion.ms(180)` `easeInOutCurve` | Unchanged. |
| Sleeping dim | `Motion.fade(240)` | |
| Press | `pressScaleControl` 0.97 / `pressScaleIcon` 0.92 with `springPress` | As today. |

**Reduced motion:** no growth, glide or slide.
- The funnel appears and disappears at full length with an opacity fade (`Motion.fade(150)`, ≤ 150 ms),
  cross-fading with the chip.
- A swap is a plain cross-fade.
- Dots only change colour.

**Off:** everything is instant.

New named tokens (built from existing ones, except the hold):

| Token | Built from |
|---|---|
| `mediaFunnelMouth` | `quick` |
| `mediaFunnelNeckDelay` | `rowFadeDelay` |
| `mediaFunnelNeck` | `peekGrow` |
| `mediaFunnelRetract` | `rowFold` |
| `mediaFunnelMouthClose` | `quick`, delayed 120 |
| `mediaFunnelPauseHold` | 300 (new, not scaled) |
| `mediaFunnelReach` | `quick` |
| `mediaFunnelGlide` | `tabHoverGlide` |
| `mediaSwitch` | `ms(160)` |
| `mediaSleepDim` | `fade(240)` |
| `mediaDotTint` | `fade(240)` |

## 7. Settings, exact wording (unchanged from round 2)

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
| ↳ **Hide while you're watching it** | Tuck the player away while its tab is on screen. | toggle | **on** (Erik confirmed) | `media.hide_when_watching = true` |
| ↳ **Playing media** | When you switch to another Space. | dropdown | **Follows me** | `media.playing_elsewhere = "follow"` |
| ↳ **Paused media** | Videos you paused, even after their tab goes to sleep. | two-way segmented | **Stays in its Space** | `media.paused_elsewhere = "stay"` |
| ↳ **Keep paused media** | So you can pick up where you left off. | dropdown | **Until dismissed** | `media.keep_paused = "dismissed"` |

Dropdown items:
- Playing media:
  - **Follows me** *(Keeps playing. The player shows it everywhere and funnels to its Space.)*
  - **Stays in its Space** *(Keeps playing. The player shows it only in its own Space.)*
  - **Pauses** *(Leaving the Space pauses it. Picture-in-Picture keeps playing.)*
- Keep paused media: **Until dismissed** · **For 1 hour** · **For 1 day** · **Don't keep**.

Rules:
- The four child rows are indented and dim when the mini player is off, **except Playing media**,
  because Pauses matters with or without the player.
- **Paused media** dims when Keep paused media is Don't keep.
- All four show `NEW` for the first release, are in the Settings search index, and Reset Media resets them.
- Not settings: the ×, the funnel, the chip and the dot colour.

## 8. Builder notes

### 8.1 Data

A per-item record in `MediaController`, kept across freeze and unload (today's `TabMediaState` plus):

| Field | Source |
|---|---|
| `tabId` | as today |
| `workspaceId` | `TabEntry::workspaceId`, read live (a tab moved to another Space moves its funnel / chip / dot colour) |
| `isEssential` | `TabEntry::isEssential` (no Space; never a funnel, chip or dot colour; shown everywhere) |
| `spaceSandboxed`, `spaceAutomation` | `TabManager::isWorkspaceSandboxed()` / `isAutomationWorkspace()` |
| `lifecycle` | `TabEntry::lifecycleState` (Awake / Dozing / Frozen / Discarded): drives the dim, and "wake first" on Play |
| `isPlaying` | playing or buffering; drives the funnel, the dot colour and the upper cards' glyph |
| `isInPip`, `pausedHereSpaceId`, `broughtForward` | §5.2 and §4.4 |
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

Also expose **`playingWorkspaceIds`**: the set of Space ids with a playing item, for the strip.
- It is built from **all** items of this window, whatever the Playing media setting, so it still works
  under "Stays in its Space".
- It leaves out Sandboxed Spaces, the Automation Space, assistant tabs and Essentials.
- It changes only on play-state edges, after the same `mediaFunnelPauseHold` for pauses, so a seek
  never blinks the dot.

### 8.2 System media controls (MPRIS / Dynamic Island): private media stays out

`MprisService` must read its own pick, `mprisItem`, not the sidebar's front card:
- the most relevant **audible** item across all Spaces of normal windows (so media keys reach what you
  hear even under "Stays in its Space"), then the most recent paused one;
- **never** an item from a **Sandboxed Space**, a **private window**, the **Automation Space** or an
  assistant's tab. Their title, artist, artwork and URL must never reach D-Bus. If the only media
  playing is sandboxed, MPRIS shows nothing (unregister, or publish `Stopped` with no metadata, as when
  nothing plays today). Media keys then don't reach it; it's controlled from the player inside its own Space.
- This is independent of the "System media controls" toggle, which stays on/off for everything else.
- RunicOS's Dynamic Island reads MPRIS, so it follows automatically; nothing Ravel-side is RunicOS-specific.
- Add to the Sandboxed Spaces docs: "Media in a Sandboxed Space stays in that Space: it never appears in
  another Space's player or in your desktop's media controls."

### 8.3 QML

| File | Change |
|---|---|
| `Theme.qml` | **`radiusMediaCard: 12`** (new; today the card's `radius: 12` is a literal). The card and both fillets bind to it, so they can never drift apart. (`radiusControl`, used by the other tray items, is 10 at default density; if Erik wants the card to match them, change this one token and the fillets follow.) Also `mediaFunnelStem 4`, `mediaFunnelNeck 2.5`, `mediaFunnelRestGap 7`, `mediaFunnelTint 0.28`, `mediaFunnelRim 0.40`, `mediaFunnelLift 6`, `mediaDotTint` = dark 0.75 / light 0.80, `mediaChipH 18`, `mediaChipMaxW 96`, `mediaRowH 34`, `mediaRowArt 22`, `mediaPeekH 4`, `mediaSleepDimOpacity 0.55`. |
| `Motion.qml` | The tokens in §6. |
| `components/MiniMediaPlayer.qml` | Becomes the stack. The front card is today's card plus: sleeping dim, `● Space · Artist` second line when `fromOtherSpace`, per-item ×, count, and the chip per §4.2. Also peek edges, fanned upper cards and the swap. Exposes `funnelWorkspaceId`, `funnelVisible` (front + other Space + playing), `pointedWorkspaceId`. |
| new `components/MediaStackCard.qml` | Upper card, 34 px: art 22, title 11.5/500, Lucide `audio-lines` 12 px when playing, `MediaSpaceChip`; dimmed when paused. |
| new `components/MediaSpaceChip.qml` | The chip; `compact` property (dot only); elides the name at `mediaChipMaxW`. |
| new `components/MediaFunnelShape.qml` | The card's glass as one `QtQuick.Shapes` `Shape` (`preferredRendererType: Shape.CurveRenderer`). Path: rounded rect with the funnel in its bottom edge. Each fillet is a `PathArc` of radius `Theme.radiusMediaCard` whose end angle is `90° × mouth`. Then two `PathCubic`s and a `PathArc` tip (as `funnel_geom` / `funnel_curves` in `tools/gen.py`). `LinearGradient` fill and stroke (§4.1). Properties: `mouth`, `neck`, `reach` (0 rest → 1 hover), `tipX` (bound to the dot), `mouthX` (follows `tipX` one stagger behind), `accent`, `dimmed`. When `mouth` is 0 it draws the plain rounded rect, so it can replace the card's `Rectangle` outright. Drawn in an overlay spanning the tray's bottom edge and the strip, so the neck crosses into the strip without clipping. Replaces round 2's strands (dropped). |
| `components/SpaceSwitcher.qml` | `function dotCenterX(workspaceId)` (mapped to the overlay, `NaN` if off screen); `property string mediaLitWorkspaceId` → that dot 8 px, full accent, halo; `property var mediaPlayingWorkspaceIds` (from `playingWorkspaceIds`) → `Theme.withA(accent, Theme.mediaDotTint)`, placed in the colour chain per §4.3 (below the assistant indicator). Tooltip unchanged. |
| `components/SidebarTray.qml`, `Sidebar.qml` | Host the funnel overlay between tray and strip; animate the tray-to-strip gap 6 ↔ 12 (`mediaFunnelLift`) on "front card is from another Space" only. |
| `components/SettingsMedia.qml` | "Sidebar player" card with the four child rows (§7); search index and Reset Media. |
| `RavelConfig` | `media.hide_when_watching` (bool, default true), `media.playing_elsewhere` ("follow" / "stay" / "pause"), `media.paused_elsewhere` ("stay" / "follow"), `media.keep_paused` ("dismissed" / "1h" / "1d" / "off"); hot-reloaded; invalid values warn and fall back to the defaults. |

### 8.4 Room for "Up next" later

Don't build it now, but keep the stack a plain list of cards fed by `visibleItems`. Then a later "Up
next" card (Erik's "Play this folder as a queue") can be one more item with `kind: queued` behind the
front card, with no funnel and no chip, and no redesign.

### 8.5 Edge cases

- **Private windows:** their own player; never shown in a normal window or vice versa; never in MPRIS.
- **Sandboxed Space:** never shown outside it, under any setting; never in MPRIS (§8.2); never colours
  its dot (that would say "something plays here" to anyone watching the strip); still paused by a
  switch under "Pauses".
- **Automation Space / assistant tabs:** never listed, never in MPRIS, never colour a dot, never paused
  by a Space switch.
- **Assistant busy and media playing in the same Space:** the assistant indicator wins (§4.3).
- **Tab closed:** item removed now. If it was the front card, its funnel retracts (§6.1), then the next
  one swaps in; if there's none, the card folds.
- **Tab moved to another Space:** `workspaceId` is live; the funnel glides to the new dot, or retracts
  if it's now the current Space; the dot colour moves with it.
- **You switch to the media's Space:** it's no longer "other Space", so the funnel retracts and the lift
  reverses while the pager slides; switching away lifts, then grows it again.
- **Space deleted or renamed:** deleted → its tabs and items go; renamed → the chip and second line update live.
- **Essentials:** no Space: no funnel, chip or dot colour; shown everywhere.
- **Dot not on screen** (strip scrolled): no funnel; the chip shows instead, as if paused.
- **Sidebar collapsed / hover-peek / Zero-Chrome:** no player, as today; the dot colour still shows
  wherever the strip is visible.
- **Hide while watching + Split View:** only the focused pane hides its media.
- **Two items in one tab** (rare): one item per tab, as today.
- **Compact / comfortable density:** the fillets follow `Theme.radiusMediaCard`; stem, neck and gaps
  scale with the row height; the tip always lands on the dot's centre.

### 8.6 Tests to add

- **`test_media_controller`:**
  - the Space filter for every Playing × Paused combination;
  - left paused vs paused here;
  - PiP never paused by "Pauses";
  - Essentials everywhere;
  - Sandboxed and Automation exclusions (including `playingWorkspaceIds`);
  - `hide_when_watching` with Split View focus;
  - frozen and unloaded items keep metadata and position (from a `DiscardSnapshot`);
  - `keep_paused` 1 h expiry with an injected clock;
  - per-item dismiss, and reappearing on play;
  - ordering §5.4, including a brought-forward card;
  - `playingWorkspaceIds` ignores a pause shorter than the hold.
- **`test_mpris_service`:**
  - a sandboxed or private item is never published (metadata empty, not just hidden);
  - media keys go to the audible non-sandboxed item.
- **QML: a `--verify-media-spaces` offscreen gate:**
  - the funnel's tip x equals `dotCenterX` ±1 px at every density;
  - the fillet radius equals the card radius;
  - the tip stops 7 px above the dot at rest;
  - `funnelVisible` is false for paused, current-Space, Essential and upper-card media, and the chip
    shows exactly per §4.2;
  - a pause shorter than 300 ms doesn't retract the funnel;
  - nothing in BottomStrip changes at rest except the media colour;
  - the media colour never shows on a Sandboxed or Automation Space dot.

### 8.7 Suggested build steps

1. **No visual change yet:** the item model that survives sleep, the Space filter, per-item dismiss, the
   × rule and the MPRIS private-media rule. This alone fixes Erik's bug.
2. The settings rows and config keys, including `hide_when_watching`.
3. The chip, `playingWorkspaceIds` and the strip's media colour.
4. `MediaFunnelShape`: grow, retract and reach, with the SpaceSwitcher hook.
5. The stack: peek edges, fan-out, pointing and swap.

## 9. Open points

1. **Chips on upper cards from the current Space:** shown in the mockups for an even column; they could
   be left off.
2. **Card radius token:** the mockups keep today's 12 px card. `Theme.radiusMediaCard` is a new token;
   the alternative is moving the card to `Theme.radiusControl` (10 at default) to match the other tray
   items, with the fillets following.
