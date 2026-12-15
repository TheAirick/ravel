# RAV-51 design: Settings page redesign (grouped rail, search, inset cards)

**NullBee:** RAV-51, under RAV-33 "Visual Settings Page (`ravel://settings`)".
**Branch:** `rav-51-settings-design`. **Status:** approved by Erik (answers in §10, decided
2026-12-15); built on `rav-51-settings-build`.
**Layout reference:** Wren's new Settings window (MPL-2.0). We borrow the layout ideas only: grouped
rail, search, icon tiles, back/forward next to the title, inset cards, and the About page. No code or
assets are copied.

**Hard constraint (locked 2026-12-12):** Settings stays an **in-tab page** at `ravel://settings`.
It does not become a pop-out or a separate window. The optional **Open in Mini Ravel** pop-out
(`settingsOpenInPeekButton`, `moveToPeekRequested`) stays exactly as it is.

Mockups (rendered headless at 2×, Carbon dark, inside the real window frame: glass sidebar, inset web
canvas, no window buttons):

| # | File | Shows |
|---|---|---|
| 1 | [`rav-51/general.png`](rav-51/general.png) | General page, new rail, option A tiles (recommended) |
| 2 | [`rav-51/appearance.png`](rav-51/appearance.png) | Appearance page in inset cards; Back lit |
| 3 | [`rav-51/search.png`](rav-51/search.png) | Search for "close": live results, then the jump-to-setting highlight |
| 4 | [`rav-51/about.png`](rav-51/about.png) | About page with the C5 Carbon icon |
| 5 | [`rav-51/performance.png`](rav-51/performance.png) | RAV-48 Performance page in the new layout |
| 6 | [`rav-51/icon-tiles.png`](rav-51/icon-tiles.png) | Icon tiles as decided by Erik (Q1): neutral tiles, selected glyph in its page colour |
| 7 | [`rav-51/row-types.png`](rav-51/row-types.png) | Every card row type at default density |

Each PNG has its `.html` source next to it.

---

## 0. The design in plain English

- The left column of Settings becomes a proper **rail**: a **Search Settings…** field at the top,
  then pages in small labelled groups (**General, Appearance, Tabs, Performance**; **Browsing**;
  **Advanced**; **Ravel**), each with a small 22 px icon tile, and a quiet **Open config.toml ↗**
  button at the bottom.
- The page header gets **‹ ›** back/forward buttons beside the title. They walk through the Settings
  pages you visited in this tab, and the sidebar's Back/Forward, Alt+←/→ and mouse back/forward do
  the same.
- Every page is built from **inset cards**: rounded groups of full-width rows with the label on the
  left, the value or control on the right, hairlines between rows, **↗** on rows that leave Settings
  and **›** on rows that open a sub-page.
- **Search** filters live as you type. The rail shows how many matches each page has and dims the
  rest. Results show the current value, and Enter jumps straight to the setting and pulses it.
- Each page and each setting gets a link: `ravel://settings/performance`,
  `ravel://settings/appearance#theme-glass-opacity`.
- A new **About** page shows the Carbon app icon, the version, the release channel and the pinned
  Ladybird engine, with Release Notes, Report a Problem and Star on GitHub links.
- The two new RAV-48 pages (**Performance**, **Rules**), the RAV-49 per-Space toggle and the future
  RAV-50 Vault all have a place.

---

## 1. Information architecture

### 1.1 The rail

```
[ Search Settings…            ]
  ⚙ General
  ◐ Appearance
  ▥ Tabs
  ◔ Performance          NEW     ← RAV-48
Browsing
  ⚷ Passwords & Autofill         ← RAV-50 Vault grows here
  🖌 Site Boosts                 ← moved out of Appearance
  ▶ Media                        ← was "Media & Mini Ravel"
  ↗ Fallback Browser
Advanced
  ⌨ Shortcuts
  ✦ Automation                   ← RAV-49 toggle lives in each Space card
  </> Rules              NEW     ← RAV-48
Ravel
  ⓘ About                        ← new
[        Open config.toml ↗     ]
```

12 pages, 4 groups. The first group has no label, like Wren. Group names are plain words.
"Advanced" holds the pages that need a little Linux knowledge (key bindings, local automation,
hand-edited rules). The "NEW" tag shows until the user has opened that page once
(`settings.seen_pages` in session state, not `config.toml`).

| Page | Slug | Lucide glyph | Title in header |
|---|---|---|---|
| General | `general` | `settings` | General |
| Appearance | `appearance` | `theme-system` | Appearance |
| Tabs | `tabs` | `collapsed-tabs` | Tabs |
| Performance | `performance` | `gauge` (new, from RAV-48) | Performance |
| Passwords & Autofill | `passwords` | `key-round` (was `lightning-bolt`) | Passwords & Autofill |
| Site Boosts | `boosts` | `paintbrush` | Site Boosts |
| Media | `media` | `app-window-play` | Media |
| Fallback Browser | `fallback` | `external-link` | Fallback Browser |
| Shortcuts | `shortcuts` | `keyboard-shortcuts` | Shortcuts |
| Automation | `automation` | `sparkle` | Automation |
| Rules | `rules` | `file-code` (new, from RAV-48) | Rules |
| About | `about` | `info` (new) | About |

Sub-pages (opened by a **›** page row; the rail keeps the parent selected; Back returns):

| Sub-page | Slug | Opened from |
|---|---|---|
| Import from another browser | `general/import` | General → Your Data |
| Vault (RAV-50) | `passwords/vault` | Passwords & Autofill → "Saved passwords ›" |
| Open-source licenses | `about/licenses` | About |

### 1.2 Every existing setting, mapped

"Was" is today's rail category / group. Row IDs are today's `objectName`s without the `settingsRow_`
prefix; they become the `#anchor` in deep links (underscores become hyphens) and the search index ID.

**General** (new page)

| Card | Row | Was | Row ID · TOML key |
|---|---|---|---|
| Search | Search engine | Tabs › Search | `search_engine` · `search.engine` |
| Search | Custom search URL (only when engine = Custom) | Tabs › Search | `search_custom_url` · `search.custom_url` |
| Command Palette | Command palette (Built-in / Desktop launcher) | Shortcuts › Command Palette & Launcher | `palette_provider` · `palette.provider` |
| Command Palette | Let your desktop launcher search Ravel | Shortcuts › same | `palette_enabled` · `palette.enabled` |
| Command Palette | Hide the built-in palette (dims unless provider = launcher) | Shortcuts › same | `palette_disable_builtin_when_external` · `palette.disable_builtin_when_external` |
| Mini Ravel | Use Mini Ravel (key caps Ctrl Shift L + toggle) | Media › Mini Ravel | `peek_enabled` · `peek.enabled` |
| Mini Ravel | Open links from other apps in Mini Ravel | Media › Mini Ravel | `peek_open_external_links_in_peek` · `peek.open_external_links_in_peek` |
| Your Data | Import from another browser **›** (sub-page) | own rail page "Import" | `import` |
| Your Data | Open the config folder **↗** (`~/.config/ravel`) | new | `config_folder` |

**Appearance**

| Card | Row | Was | TOML key |
|---|---|---|---|
| Theme | Theme (System / Dark / Light) | same | `theme.mode` |
| Theme | Accent color | same | `theme.accent` |
| App Icon | Icon picker (full-bleed block) | same | `appearance.app_icon` |
| App Icon | Use in dock and app launcher | same | `appearance.app_icon_desktop` |
| Glass | Glass effect | same | `window.glass` |
| Glass | Glass opacity | same | `theme.glass_opacity` |
| Glass | Glass tint | same | `theme.glass_tint` |
| Layout | Layout (Sidebar / Zero-Chrome) | same | `chrome.mode` |
| Layout | Sidebar side | same | `sidebar.side` |
| Layout | Density | same | `sidebar.density` |
| Layout | Window inset | same | `window.inset` |
| Layout | Corner radius | same | `window.radius` |
| Layout | Window controls | same | `window.controls` |
| Motion | Motion (Full / Reduced) | Layout | `motion.mode` |

**Tabs**

| Card | Row | Was | TOML key |
|---|---|---|---|
| Essentials | Essential tab glow | same | `tabs.essential_glow` |
| Opening | Middle-clicked links open | same | `tabs.link_open_position` |
| Opening | Keep folder links in their folder | same | `tabs.inherit_folder` |
| Opening | New tab position | same | `sidebar.new_tab_position` |
| Closing | Hover close button | same | `tabs.close_button_behavior` |
| Closing | Always show close on the active tab | same | `tabs.show_close_on_active` |
| Closing | Show tab hover cards | same | `tabs.hover_cards` |
| Tidying | Auto-archive idle tabs | same | `tabs.archive_after` |
| Tidying | Stacked tabs open on | same | `sidebar.stack_popover_trigger` |
| Tidying | Collapsed folder shows | same | `tabs.collapsed_group_shows` |
| Sleep & Memory | "Sleep and memory settings moved to Performance **›**" | Memory & Power card | (page row) |

**Performance** (RAV-48 §2.6, content unchanged): Overview stat card with **Sleep hidden tabs now** on
the label row; Defaults (Essentials, Pinned tabs & folders, Today tabs, Doze sites that send
notifications, Start sleeping after, Free memory when the system runs low, Keep tabs playing sound
awake); the Tabs table with its All · Awake · Sleeping filter; footer caption. Today's Memory & Power
rows (`lifecycle.enabled`, `freeze_after`, `discard_after`, `psi_discard`, `exempt_pinned`,
`exempt_audio`) are replaced by RAV-48's level defaults when RAV-48 step 4 lands. Until then they sit
on this page in a **Memory & Power** card, so nothing is lost if RAV-51 ships first.

**Passwords & Autofill**

| Card | Row | TOML key |
|---|---|---|
| Autofill | Enable password autofill | `credentials.enabled` |
| Autofill | Password manager (dropdown + status line) | `credentials.provider` |
| Autofill | Show autofill dropdown on login fields | `credentials.inline_popup` |
| Autofill | Offer one-time codes (2FA) | `credentials.fill_totp` |
| Saved Passwords (RAV-50) | Vault **›** (sub-page `passwords/vault`), shown only once RAV-50 lands | — |

**Site Boosts** (moved from Appearance): Enable Site Boosts (`boosts.enabled`), Allow custom scripts
(`boosts.allow_js`), then a **Sites** card with one row per boosted domain (title = domain, subtitle =
boost kinds, toggle = `boosts.disabled_domains`), plus a link row **Open boosts folder ↗**.

**Media**: Auto picture-in-picture (`media.auto_pip`), Mini player in sidebar (`media.mini_player`),
System media controls (`media.mpris`).

**Fallback Browser**: Browser card (Fallback browser dropdown, Custom command, Open listed sites
automatically: `fallback.browser`, `fallback.auto_redirect`); Sites card (domain chips:
`fallback.domains`). Unchanged.

**Shortcuts**: Vim Link Hints (`vim.enabled`, `vim.hint_chars`); Right-Click Actions
(`actions.enabled`, per-action toggles, `actions.disabled`); then the catalog cards (Navigation,
Tabs & Split View, Spaces, Media & Mini Ravel, Fallback) as **key caps rows**. The Command Palette
card moves to General.

**Automation**: Local Access card (Allow local scripts & assistants = `automation.enabled`, Dedicated
Automation Space); one card per Space with Access, Logins, **Let agents browse public websites**
(RAV-49, a toggle row in each Space card, right after Logins), and Allowed websites (domain chips).
Content unchanged; only the frame and tokens change. The global kill switch stays the first row and
everything under it dims to 45 % while it is off.

**Rules** (RAV-48 §2.7, unchanged content): File card, Problems banner, Rules card, Test a link card,
empty state.

**About**: §7.

Not in Settings today and not added: Reader Mode typography (`reader.*`) stays in the Reader toolbar.
The search index does include it, pointing to "Reader Mode → Aa menu", so a search for "font size"
explains where it lives (Q5).

### 1.3 Global banners

The four existing banners (invalid `config.toml`, read-only config, saving off, invalid `theme.toml`)
keep their logic and `SettingsBanner` look. They sit **above the first card on every page**, under
the header, and never inside a card.

---

## 2. Rail

All values are logical px at the default density; `pick(compact, default, comfortable)` where it
varies.

| Part | Spec |
|---|---|
| Width | `settingsRailW` = pick(200, **216**, 232). 1 px right hairline `ink α0.06`. Same background as the page (`settingsPageBg`); no separate material. |
| Padding | 12 left/right. |
| Search field | Top padding 11, so the 30 px field is centred on the 52 px header line (centre y = 26). 30 tall, fully round (radius 15), fill `ink α0.07`, 1 px inset `ink α0.08`. 14 px `search` glyph at x = 10 in `textTertiary`, 6 px gap, placeholder **"Search Settings…"** 13/400 `textTertiary`. Focused: fill `ink α0.09`, 1 px `accent α0.55` rim plus a 3 px `accent α0.14` outer glow, typed text 13/400 `textPrimary`, a 14 px filled `circle-x` clear button at the right in `ink α0.38` (hover α0.6). 10 px gap below. |
| Group gap | 14 between groups. Items within a group: 2 apart. |
| Group header | 22 tall, text bottom-aligned with 4 px under it, x = 8. 11/600, `textTertiary`, letter-spacing 0.2. Sentence case words: "Browsing", "Advanced", "Ravel". Not focusable. |
| Item | `settingsRailItemH` = pick(30, **32**, 36), radius `radiusRow` 8, padding 0 8. Tile, 9 px gap, label 13/500 `textRow`. Label never wraps; it elides only below the compact width (it fits at 200). |
| Item states | Idle: transparent. Hover: `settingsRailHover` `ink α0.06`. **Selected:** `settingsRailSelFill` `ink α0.10` and label `textActive` (weight stays 500, so the label never shifts). Pressed: `ink α0.10` plus a 0.98 scale on the tile only. Keyboard focus: 2 px `focusRing` inset 1. |
| Selection pill | One `Rectangle` behind the list that glides to the selected item (`y`, `Motion.base` 200 `easeOut`), like the active tab pill. Items themselves only paint hover. |
| NEW tag | Right-aligned, 9.5/700, letter-spacing 0.3, `accent`, fill `accent α0.13`, radius 4, padding 2 5. |
| Search count | While searching: right-aligned match count 11/500 `textTertiary`, tabular. |
| Scroll | The item list scrolls on its own (`Flickable`, 12 px edge fade) when the window is short; the search field and footer stay put. The selected item is kept in view after a jump. |
| Footer | Padding 8 12 12. Button 30 tall, radius 15, fill `ink α0.05`, 1 px inset `ink α0.08`, text **"Open config.toml"** 12/500 `textSecondary`, then a 12 px `arrow-up-right` in `textTertiary`, 5 px gap, centred. Hover fill `ink α0.08`. Click runs the existing `RavelConfig.openConfigFile()`. While a search has no results, the footer gets the accent look (`accent α0.12` fill, `accent α0.35` rim, `textPrimary`), because `config.toml` is where unlisted options live (Wren does the same with its "More Settings" button). |
| Keyboard | Tab enters the rail at the selected item. ↑/↓ move **and select** (same as Wren and most native settings), Home/End, Enter is a no-op. `Ctrl+F` or `/` anywhere in the Settings tab focuses search. |

### 2.1 Icon tiles

**Decision (Erik, Q1, 2026-12-15): his own mix of A and B.** Every unselected page uses the
monochrome tile and glyph from option A. The **selected** page's **glyph only** takes that page's hue
from option B's table ("the focused one gets a pop of colour"). The square tile itself stays the
neutral monochrome tile: **no tinted fill and no tinted rim**, selected or not. The glyph colour
cross-fades with the existing `Motion.quick` (140 ms, `emilEaseOut`); under reduced motion it changes
instantly. In light mode the hue is darkened (`Qt.darker(hue, 1.45)`) so it keeps contrast on the
light tile. Tokens: `settingsTileFill`/`settingsTileRim`/`settingsTileGlyph` (all pages),
`settingsTileHues` + `settingsTileSelGlyph(slug)` (selected glyph). Mockup 6 shows the result on the
right. The two original options are kept below for the record.

#### Original options

Both options use 22 px tiles (pick 20, 22, 24), radius 6, glyph 14 (pick 13, 14, 15), Lucide at
stroke 2. Mockup 6 shows them side by side.

**A. Monochrome tile (recommended)**

| State | Tile fill | Tile rim (1 px inset) | Glyph |
|---|---|---|---|
| Idle | `ink α0.08` | `ink α0.07` | `ink α0.74` |
| Selected page | `workspaceAccent α0.22` | `workspaceAccent α0.38` | `Qt.lighter(workspaceAccent, 1.25)` (#A9C1FA on the default blue) |

The selected page's tile is the only colour in the rail, so "where am I" reads at a glance, and it
follows the Space accent like every other selection in Ravel. Light mode: same alphas with black ink.

**B. Subtle per-category tint**

Each page has a fixed hue from the palette Ravel already uses (accent swatches, Space colours,
RAV-48 state colours): fill hue α0.17, rim hue α0.24, glyph at full hue. Selection is the neutral pill
only.

| General | Appearance | Tabs | Performance | Passwords | Site Boosts | Media | Fallback | Shortcuts | Automation | Rules | About |
|---|---|---|---|---|---|---|---|---|---|---|---|
| #A0A8B8 | #BB9AF7 | #7AA2F7 | #9ECE6A | #E0AF68 | #F7768E | #FF9E64 | #7DCFFF | #A0A8B8 | #73DACA | #E0AF68 | #A0A8B8 |

**Why A:** Ravel's look is Carbon: monochrome chrome where colour means something (Space accent,
favicons, frozen state, warnings). B adds eight unrelated hues next to a sidebar that is already full
of favicon colour. B also makes the blue Tabs tile look "selected" when it isn't, and its hues clash
with whichever Space accent is active. B does scan a little faster, so it is kept as Q1.

---

## 3. Header, back/forward, and deep links

### 3.1 Header

- 52 tall, pinned to the top of the content pane (`settingsHeaderH`). Its contents line up with the
  content column (max 680 wide, centred), not with the pane edge, so the title sits right above
  the cards.
- Left to right: **nav capsule** · 10 px · **title** · spacer · existing **config.toml status pill**
  (`SettingsSaveStatus`, unchanged) · 8 px · existing **Open in Mini Ravel** button (unchanged,
  hidden in Mini Ravel).
- **Nav capsule:** 64 × 28, radius 14, fill `ink α0.06`, 1 px inset `ink α0.08`. Two 32 × 28 hit areas
  with 16 px `chevron-left` / `chevron-right`. Enabled glyph `iconPrimary`, disabled `ink α0.26`.
  Hover: a 32 × 28 round `ink α0.07` pill under the glyph. Press: `ink α0.10` and glyph scale 0.92
  (`pressScaleIcon`). Tooltips "Back to *Appearance*" / "Forward to *Tabs*" (`RavelToolTip`, 600 ms),
  showing the page you would land on. Right-click or a 400 ms long-press opens a `PopoverCard` with
  the history list (same as the sidebar's Back button).
- **Title:** 15/600 (`settingsTitleSize` = pick(14, 15, 16)), `textPrimary`, elides. On a sub-page it
  shows a breadcrumb: "General › Import" with "General ›" in `textTertiary` 500, and clicking that
  part goes to the parent page. While searching, it reads `6 results for "close"`.
- **Scrolled state:** when `contentY > 0`, the header gets a solid `settingsPageBg` fill and a 1 px
  `ink α0.06` bottom hairline (fades in over `Motion.fast`). It is solid rather than blurred: a
  blur would need a live `ShaderEffectSource` of the scrolling column, which costs a full-pane FBO
  pass every frame (RAV-4 §5.3 rule 3).
- **Page intro:** most pages have none, like Wren. Pages that need one sentence of context (Performance,
  Automation, Rules, Fallback Browser) show it as the first line of the content column: 12/400
  `textSecondary`, x = 14, max two lines. Today's subtitles for the other pages are dropped (Q3).

### 3.2 Back/forward behaviour

- Each Settings tab keeps its own history: a list of entries `{ url, scrollY }` and an index. It is
  capped at 50 entries and is not saved across restarts (session restore keeps only the current URL).
- **Pushes an entry:** picking a rail page, opening a sub-page (**›** rows, breadcrumb), jumping from
  a search result, following an in-page link to another page (for example Tabs → "moved to
  Performance ›"), and opening a deep link into an existing Settings tab (`openSettings`).
- **Does not push:** typing in search, changing a setting, scrolling, re-picking the current page.
- Before pushing, the current entry's `scrollY` is saved. Back/Forward restore the page **and** its
  scroll position. A new push drops the forward entries, as in a browser.
- **Search and history:** opening search does not push. Jumping from a result pushes the destination
  and stores the query on the entry you left, so **Back returns to the result list with the same
  query and keyboard highlight**. Esc clears the search and returns to the page you were on before
  searching, without touching history.
- **Inputs that drive it** (only while the Settings tab is active and focused): the header capsule,
  the sidebar's Back/Forward buttons in `TopUtilityRow`, `Alt+←/→`, and mouse buttons 4/5
  (`Qt.BackButton` / `Qt.ForwardButton`). The sidebar buttons are enabled exactly when the header
  buttons are, so there is one history, not two. When there is nothing to go back to, Back is
  disabled; it never closes the tab or leaves Settings.
- **Where it lives:** in `TabManager`, next to `setInternalPageSection`, as
  `settingsNavigate(tabId, url, push)`, `settingsBack(tabId)`, `settingsForward(tabId)` and two
  roles, `settingsCanGoBack` / `settingsCanGoForward`. That way `TopUtilityRow`'s existing
  `canGoBack` binding works for internal pages with no special case. The Mini Ravel host
  (`hostMode: "peek"`) has no TabManager tab, so it keeps the same stack in QML with the same API.

### 3.3 Deep links

Grammar:

```
ravel://settings[/<page>[/<sub-page>]][#<setting>]
```

- `<page>` is one of the 12 slugs in §1.1; `<sub-page>` is one of the three in §1.1.
- `<setting>` is a row ID with `_` → `-`, e.g. `ravel://settings/appearance#theme-glass-opacity`,
  `ravel://settings/automation#automation-enabled`. It must match `[a-z0-9-]{1,48}`. Opening it does
  the same jump and highlight as a search result (§5.4). Unknown anchors open the page at the top,
  silently. Rows made per item (today `space_trust_<id>`, `space_logins_<id>`, `space_domains_<id>`,
  `boost_<domain>`, `action_<id>`) get anchors such as `#space-trust-work`; the index stores them as
  templates and expands them from the live model. IDs with characters outside the pattern
  (domains with dots) are slugged, e.g. `#boost-github-com`.
- `ravel://settings` with no page opens **General**. (Wren reopens the last page. We don't, so a link
  always lands in the same place; the per-tab history covers "where was I".)
- **Legacy links keep working.** Today's `ravel://settings#<section>` form is rewritten on load:
  `#appearance` → `/appearance`, `#tabs` → `/tabs`, `#import` → `/general/import`, `#media` → `/media`,
  `#passwords` → `/passwords`, `#fallback` → `/fallback`, `#automation` → `/automation`,
  `#shortcuts` → `/shortcuts`, `#search` → `/general#search-engine`. Old session files restore through
  the same rewrite. `about:settings`, `about:preferences` and `chrome://settings` stay aliases and
  accept the same `/page` suffix.
- **Safety:** `internalPageForUrl` keeps its allow-list. The path must be a known slug (so
  `ravel://settings/../x` or `ravel://settings/evil` fall back to General, never "not found" pages),
  userinfo (`@`) is still rejected, and web pages still can't navigate to `ravel://` URLs. The URL
  pill shows **Settings / Appearance** (the internal-page badge + page title), never the raw URL.
- **Who uses them:** the onboarding wizard (`/general/import`, `/appearance`), the RAV-48 tab menu
  ("Sleep settings…" → `/performance`), RAV-48 Rules problems (`/rules`), autofill's "Set up a
  password manager" (`/passwords#credentials-provider`), the automation consent toast
  (`/automation#automation-enabled`), the CLI (`ravel open ravel://settings/rules`), and the
  command palette (a "Settings: <page>" entry per page, plus every search-index row as
  "Settings › Glass opacity").

---

## 4. Content cards and row types

### 4.1 Page column and cards

| Token | Value | Was |
|---|---|---|
| Content column | max 680 wide, centred, side padding `settingsPagePadX` 28 (16 in narrow) | same |
| Content top | 60 (8 under the 52 px header) | `settingsPagePadTop` 32 + title block |
| `settingsGroupGap` | pick(16, **20**, 24) | 20 / 24 / 28 |
| Group label | 12/600 `textTertiary`, x = 14, 6 px above the card (`settingsGroupLabelGap` 6). Optional right-side slot on the same line (a button or a segmented filter, as RAV-48 uses). | 11/600, letter-spacing 0.3, 8 px gap |
| `settingsCardRadius` | pick(10, **12**, 14) | same |
| `settingsCardFill` | dark `ink α0.045`, light `ink α0.03` | 0.035 / 0.025 |
| `settingsCardStroke` | 1 px inset `ink α0.07` (dark) / `ink α0.08` (light) | `canvasRim` |
| Card clip | Cards do **not** clip (`clip: false`); first/last-row hover fills use matching top/bottom radii instead. This keeps scene-graph batching (RAV-4 §5.3 rule 4). | `clip: true` |

### 4.2 Row anatomy (`SettingsRow`)

| Token | Value | Was |
|---|---|---|
| Min height | `settingsRowMinH` pick(40, **44**, 48); rows with a description grow to fit (≈ 54 at default) | 44 / 52 split |
| Padding | `settingsRowPadX` pick(12, **14**, 16) left/right, `settingsRowPadY` pick(8, **10**, 12) top/bottom | 16 / 12 |
| Gap label → control | 12 | 16 |
| Label | 13/**400**, `textPrimary`. One line; wraps to two only in narrow mode. | 13/500 |
| Description | 12/400, `textSecondary`, max 2 lines, 2 px under the label | 12/400 |
| Detail line (search results, paths) | 11/400 `textTertiary`; code-like parts (TOML keys, paths) in `fontMono` 11.5 | caption 11 |
| Divider | 1 px `ink α0.07` at the top of every row except the first, **full width** (inset 1 px so it doesn't paint over the card rim) | inset 16 left, α0.06 |
| Hover | `settingsRowHover` `ink α0.035`, only on rows where the whole row is a target (toggle, link, page, action, search result). `Motion.hoverIn` 50 / `hoverOut` 200. | α0.025 |
| Press | `settingsRowPress` `ink α0.06`, `Motion.pressDown` 70 / `pressUp` 120. No scale on full-width rows (scaling a 680 px row looks like a glitch). | none |
| Disabled | label, description and control at opacity 0.45; not hoverable. Rows under an off parent switch use this. | 0.52 |
| Keyboard focus | 2 px `focusRing` inside the row, radius `settingsCardRadius − 2` on first/last rows, 0 elsewhere | — |

### 4.3 Row types

Mockup 7 shows each one.

| Type | Right side | Whole row clickable | Tokens |
|---|---|---|---|
| **Toggle** | `SettingsToggle` 36 × 20, knob 16 white | yes, flips it | Track off `ink α0.14`, on `workspaceAccent`; knob slide `Motion.quick` 140 `easeOut` (unchanged). |
| **Dropdown** | `SettingsDropdown` button: value 13/400 `textPrimary` + 12 px `chevron-down` `textSecondary`, 6 px gap | no | `settingsControlH` pick(24, **26**, 28), radius 7, fill `ink α0.08`, 1 px inset `ink α0.09`, padding 0 8 0 10. Hover fill `ink α0.11`. Menu is the existing `PopoverCard`, opening over the button with the current item under the pointer. Was 30 tall, `radiusControl` 10. |
| **Segmented** | `SettingsSegmented` | no | 26 tall, radius 7, track `ink α0.055` + 1 px inset `ink α0.09`, padding 2, segments radius 5, 12/500, idle `textSecondary`, selected fill `ink α0.14` + 0 1 2 black α0.30 shadow + `textPrimary`. Selection slides (`x`, `Motion.quick`). Was `settingsSegH` 28. |
| **Slider** | `SettingsSlider`: 150 × 4 track, 16 px knob, value chip 40 × 22 | no | Unchanged apart from the value chip: radius 6, `ink α0.06`, 11.5/400 `textSecondary`. |
| **Swatches** | `SettingsSwatches` | no | 20 px swatches, 8 apart; selected gets a 2 px page-colour gap and a 1.5 px `ink α0.85` ring. Unchanged. |
| **Value** | text 13/400 `textSecondary`, optional detail in `fontMono` 11.5 `textTertiary` | no | Hovering shows a 14 px `copy` icon button (24 × 24, radius 6) to the right of the value; click copies and swaps to `check` for 1.2 s (`AnimatedCopyIcon`). Values are selectable with the pointer. |
| **Link** (leaves Settings) | 14 px `arrow-up-right` `textTertiary` | yes | Opens a URL in a new tab next to Settings, a file or folder with `xdg-open`, or the user's editor. The glyph means "this goes somewhere else". |
| **Page** (stays in Settings) | 14 px `chevron-right` `textTertiary` | yes | Opens a sub-page or another Settings page and pushes history. |
| **Action** | 14 px action glyph (`copy`, `refresh`…) `textTertiary`, or a 26 px secondary button (`btn2`: fill `ink α0.08`, rim `ink α0.09`, 12/500) | yes / button only | For "Copy version info", "Scan again", "Sleep hidden tabs now". The primary variant (`accent α0.14` fill, `accent α0.38` rim, #A9C1FA text) is for one main action per page at most ("Open in editor" on Rules, "Import" on Import). |
| **Key caps** | `SettingsKeyCaps`: caps 20 tall, min 20 wide, padding 0 6, radius 5, gap 3 | no (yes on search results) | Fill `ink α0.09`, 1 px inset `ink α0.10`, plus a 1 px `ink α0.06` bottom inner edge so caps read as keys. 11/500 `textSecondary`. "custom" marker unchanged. Unchanged apart from the bottom edge. |
| **Domain chips** | `SettingsDomainChips`: right-aligned wrapping chips; in narrow mode they drop under the label | no | Chip 24 tall (was 26), radius 12, fill `ink α0.07`, 1 px inset `ink α0.09`, 12/400 `textPrimary`, padding 0 6 0 10; remove button 16 px round, 10 px `close` glyph, hover `danger α0.18` fill + `danger` glyph. "Add" chip: transparent with a 1 px dashed `ink α0.22` border, `plus` 11 + "Add" in `textSecondary`; it turns into an inline 24 px text field. |
| **Block** | a full-bleed item inside the card: App Icon picker, Performance stat tiles, Performance tab table, Rules list | — | Uses the card's padding (12 14) and the row divider rules; it is not a `SettingsRow`. |
| **Search hit** | any row type, temporarily | — | §5.4. |

New and changed `Theme.qml` tokens (all other existing names keep working):

```qml
// ---- RAV-51 settings ----
readonly property int   settingsRailW: pick(200, 216, 232)
readonly property int   settingsRailPad: 12
readonly property int   settingsRailItemGap: 2
readonly property int   settingsRailGroupGap: 14
readonly property int   settingsRailHeadH: 22
readonly property int   settingsTile: pick(20, 22, 24)
readonly property int   settingsTileRadius: 6
readonly property int   settingsTileGlyph: pick(13, 14, 15)
readonly property int   settingsSearchH: 30
readonly property int   settingsHeaderH: 52
readonly property int   settingsTitleSize: pick(14, 15, 16)        // replaces settingsPageTitleSize in the header
readonly property int   settingsControlH: pick(24, 26, 28)         // dropdown, segmented, secondary buttons
readonly property int   settingsRowMinH: pick(40, 44, 48)
readonly property int   settingsRowPadX: pick(12, 14, 16)          // was 14/16/18
readonly property int   settingsRowPadY: pick(8, 10, 12)           // was 10/12/14
readonly property int   settingsGroupGap: pick(16, 20, 24)         // was 20/24/28
readonly property int   settingsGroupLabelGap: 6                   // was 8
readonly property color settingsRailHover: inkA(0.06)
readonly property color settingsRailSelFill: inkA(0.10)            // was accent α0.16/0.12
readonly property color settingsTileFill: inkA(0.08)
readonly property color settingsTileRim: inkA(0.07)
readonly property color settingsTileGlyph: inkA(0.74)
readonly property color settingsTileSelFill: withA(workspaceAccent, 0.22)
readonly property color settingsTileSelRim: withA(workspaceAccent, 0.38)
readonly property color settingsTileSelGlyph: Qt.lighter(workspaceAccent, 1.25)
readonly property color settingsSearchFill: inkA(0.07)
readonly property color settingsEdge: inkA(0.08)
readonly property color settingsCardFill: dark ? inkA(0.045) : inkA(0.03)
readonly property color settingsCardStroke: dark ? inkA(0.07) : inkA(0.08)
readonly property color settingsRowDivider: inkA(0.07)
readonly property color settingsRowHover: inkA(0.035)
readonly property color settingsRowPress: inkA(0.06)
readonly property color settingsControlFill: inkA(0.08)
readonly property color settingsControlRim: inkA(0.09)
readonly property color settingsHitFill: withA(workspaceAccent, 0.16)
readonly property color settingsHitRim: withA(workspaceAccent, 0.50)
readonly property color settingsMatchFill: withA(workspaceAccent, 0.26)
```

Two numbers from RAV-48 §2.6 change to match: `perfRowH` stays 40, but RAV-48's dropdowns become
`settingsControlH` (26, not 30) and its group labels become 12/600. Mockup 5 shows the result.

---

## 5. Search

### 5.1 What is searchable

A static index, `shell/qml/components/SettingsIndex.js`, with one entry per row:

```js
{ id: "theme_glass_opacity", page: "appearance", card: "Glass",
  title: "Glass opacity", desc: "How solid the sidebar looks.",
  keywords: ["transparency", "blur", "see-through", "translucent"],
  key: "theme.glass_opacity", kind: "slider" }
```

- Covers every row in §1.2, every shortcut in `SettingsShortcutCatalog.js` (title = action name, value =
  key caps), each page itself (so "rules" finds the Rules page), and a few "where is it" entries
  (Reader Mode typography → "In Reader Mode, use the Aa menu").
- Titles and descriptions use the same `qsTr` strings as the rows, so translations match.
- **Parity check:** `--verify-settings` loads every page, collects every `settingsRow_*` `objectName`,
  and fails if a row has no index entry or an entry has no row. This is the same pattern as the
  existing shortcut catalog parity check, and it stops the index from drifting.
- Current values for result rows come from a small `valueText(id)` map that reads `RavelConfig`
  ("On", "Auto", "78 %", "Ctrl W").

### 5.2 Matching

- Case-, accent- and punctuation-insensitive. The query splits into words; **every word must match**
  as a word prefix somewhere in the entry (title, card, page, description, keywords, TOML key,
  where `window.glass` matches both "window glass" and "window.glass").
- Ranking: title starts with the query > a title word starts with a query word > keyword > card or
  page name > description > TOML key. Ties keep page order, then row order.
- At most 50 results. It runs on every keystroke with no debounce; ~250 entries take well under 1 ms.

### 5.3 What the user sees (mockup 3, top)

- **Rail:** pages with matches show their count; pages without dim to opacity 0.38 (`OpacityAnimator`,
  `Motion.quick`) but stay clickable. Clicking one clears the search and opens that page. Group
  headers stay. The selection pill hides while searching. The rail is dimmed rather than filtered so
  nothing jumps around under the pointer as you type (Q4).
- **Header:** title becomes `6 results for "close"`; Back is enabled and does the same as Esc.
- **Results:** in the content column, grouped by page in rail order. Each group label has a 16 px
  tile (radius 4.5, glyph 11), the page name, and the count on the right. Each result is a row:
  - Title 13/400 with each matched word part wrapped in `settingsMatchFill` (radius 3) and drawn in
    `textActive`.
  - Detail line 11/400 `textTertiary`: `Card · toml.key` (mono). When the match is in the description,
    that phrase is quoted instead: `Layout · "Close and minimize buttons"`.
  - Right side: the current value (13/400 `textSecondary`, or key caps), then a 14 px `chevron-right`.
  - Results are read-only on purpose: you change a setting on its page, in context, where its
    neighbours and warnings are.
- **Keyboard:** typing keeps focus in the field. ↓ / ↑ move a keyboard highlight through results
  (`accent α0.10` fill + 1 px `accent α0.38` rim), wrapping; Enter jumps; Esc clears (a second Esc
  leaves the field). A hint line under the results: `↑ ↓ move · Enter open setting · Esc clear search`
  with key caps.
- **No results:** one muted card: "No settings match "xyz"." with a link row "Search the config
  reference ↗" (docs anchor for `config.toml`), and the rail footer lights up (§2).

### 5.4 Jump to the setting (mockup 3, bottom)

1. Select the page (rail pill glides), push history, and load the page if it hasn't been loaded yet
   (the per-page `Loader`s stay as today).
2. Scroll so the row is centred in the pane (clamped to the ends): `contentY` animates over
   `Motion.slow` 260 `easeInOut`. If the row is already fully visible, don't scroll.
3. Highlight: the row gets `settingsHitFill` + 1 px `settingsHitRim` with radius 10 (inset 0, over the
   dividers either side, which hide for that time). It fades in over `Motion.quick` 140, holds 700 ms,
   then fades out over 800 ms (`easeOut`). Hovering the row cancels the fade-out until the pointer
   leaves.
4. Keyboard focus moves to the row's control, so Space flips a toggle right away. The field keeps the
   query, so Back (or Alt+←) returns to the results.

The same steps run for `#setting` deep links and palette "Settings › …" entries.

---

## 6. Motion

All durations go through `Motion.ms()`, so Reduced/Off motion scales them to 0 (instant) as today.
Only animators or cheap `NumberAnimation`s on `opacity`, `x`, `y` and `contentY`; no layers.

| Interaction | What moves | Duration · curve | Token |
|---|---|---|---|
| Rail pick (new page) | Incoming page `opacity` 0 → 1 and `y` +6 → 0; outgoing page hides at once. Title cross-fades. | 140 · `emilEaseOut` | `Motion.quick` (today's 120 rounds up to it) |
| Back | Incoming page `x` −16 → 0 + fade in; title cross-fade | 200 · `emilEaseOut` | `Motion.base` |
| Forward / sub-page open | Incoming page `x` +16 → 0 + fade in; for sub-pages +24 | 200 · `emilEaseOut` | `Motion.base` |
| Rail selection pill | `y` glide to the new item, `height` follows | 200 · `emilEaseOut` | `Motion.base` |
| Selected tile colour (option A) | fill, rim and glyph `ColorAnimation`, old and new tile together | 140 · `emilEaseOut` | `Motion.quick` |
| Rail hover | fill in / out | 50 / 200 | `hoverInMs` / `hoverOutMs` |
| Row hover | fill in / out | 50 / 200 | `hoverInMs` / `hoverOutMs` |
| Row press | fill to `settingsRowPress` and back | 70 / 120 | `pressDown` / `pressUp` |
| Nav button press | glyph scale 1 → 0.92 → 1 | 70 / 120 | `pressScaleIcon` |
| Nav button enable/disable | glyph colour | 140 | `Motion.quick` |
| Search: field focus | rim and glow fade in | 90 | `Motion.fast` |
| Search: page → results | page fades out (90) while results fade in with `y` +4 → 0 (140) | 90 / 140 | `fast` / `quick` |
| Search: results update | Rows are keyed by `id`. Rows that stay don't move or fade. New rows fade in (90, 12 ms stagger, max 6 rows); removed rows vanish at once; `displaced` y glides 140. | 90 / 140 | `fast`, `folderTileStagger`-style stagger |
| Search: rail dim / count | opacity 1 ↔ 0.38; count text cross-fade | 140 / 90 | `quick` / `fast` |
| Jump scroll | `contentY` | 260 · `easeInOut` | `Motion.slow` |
| Hit highlight | in 140 · hold 700 · out 800 | `emilEaseOut` | new `Motion.settingsHitIn/Hold/Out` (hold not scaled) |
| Header hairline (scrolled) | opacity | 90 | `Motion.fast` |
| Toggle knob, segmented thumb | `x` | 140 · `emilEaseOut` | `Motion.quick` (unchanged) |

Under Reduced motion the jump still scrolls (instantly) and still shows the highlight, static for 1.5 s
then gone, because the highlight tells you where you landed.

New `Motion.qml` tokens:

```qml
// RAV-51 settings
readonly property int settingsPageIn: quick          // 140
readonly property int settingsHistorySlide: base     // 200
readonly property real settingsHistoryShift: 16      // px, back/forward
readonly property real settingsSubpageShift: 24      // px, sub-page push/pop
readonly property int settingsJumpScroll: slow       // 260
readonly property int settingsHitIn: quick           // 140
readonly property int settingsHitHold: 700           // NOT scaled
readonly property int settingsHitOut: ms(800)
```

---

## 7. About page (mockup 4)

Top to bottom, in the 680 column, 18 px between blocks:

1. **Hero** (not a card), centred: the **C5 Carbon** app icon at 76 px
   (`qrc:/…/icons/ravel-256.png`, the locked brand icon, *always* Carbon here even if the user
   picked another app icon, because this is the brand), drop shadow 0 10 22 black α0.55 (9-slice
   `SoftShadow`); 8 px; **Ravel** 22/600; **Composed for Linux** 13/400 `textSecondary`;
   **Version 0.1.0** 12/400 `textTertiary`.
2. **Card: build facts** (value rows, each with hover-to-copy):

   | Row | Value | Source |
   |---|---|---|
   | Release channel | Development / Nightly / Stable | build define `RAVEL_CHANNEL` (dev shell = Development, `nix build .#ravel` from `main` = Nightly, tagged release = Stable) |
   | Web engine | Ladybird `518646b · 2026-12-12` | `pins/ladybird.json` `rev` (first 7) and `commit_date`, baked in at build time |
   | Qt | 6.10.1 | `qVersion()` |
   | Built with | Nix · x86_64-linux | build define (Nix vs other packagers) + `QSysInfo::buildCpuArchitecture()` |

3. **Card: links** (link rows ↗, open in a new tab next to Settings):
   **Release Notes** (GitHub releases), **Report a Problem** (GitHub's new-issue page, with the
   version block from "Copy version info" pre-filled in the issue body; description "Opens a new
   GitHub issue with your version filled in. Nothing is sent until you submit it."), **Star Ravel on
   GitHub**, **ravelbrowser.com**.
4. **Card: extras**: **Copy version info** (action row; copies a plain-text block with version,
   channel, engine rev, Qt, compositor, `XDG_CURRENT_DESKTOP`, GPU renderer; no paths, usernames or
   hostnames), **Open-source licenses ›** (sub-page listing Ladybird BSD-2-Clause, Qt LGPL-3.0, Inter
   OFL-1.1, Lucide ISC, JetBrains Mono OFL-1.1, with each license text in an expandable row).
5. **Footer**, centred 11.5/400 `textTertiary`: "Ravel is free software under the BSD 2-Clause
   License." / "The web engine is Ladybird, by the Ladybird Browser Initiative."

No update checker, no telemetry, no account. "Check for updates" is deliberately absent: Ravel is
updated by the package manager (Q6).

**Update state (Q6 as changed by Bird, built in RAV-51):** between the hero and the build facts, one
card row `settingsRow_about_update` driven by the same local signal as the sidebar's
"Update ready — Restart Ravel" pill (`UpdateWatcher.updateAvailable`, which watches the installed
binary; no network). When an update is installed it shows `UpdateWatcher.updateSummary` and the same
**Restart Ravel** action (`UpdateWatcher.restartToUpdate()`); otherwise it reads **You're up to
date** with "*Channel* channel · Updates come from your package manager." JetBrains Mono is not
listed under licenses because Ravel does not ship it (it uses the system `monospace` font).

---

## 8. Widths: wide, medium, narrow (and Mini Ravel)

Thresholds stay as today (`layoutMode`): wide ≥ 820, medium 600–819, narrow < 600 (down to 280).

- **Wide:** everything above.
- **Medium:** the rail shrinks to 52 px: tiles only (centred), group headers become 12 px gaps with a
  16 px `ink α0.08` hairline, tooltips show page names, NEW becomes a 6 px accent dot on the tile's
  top-right. The search field becomes a 30 × 30 round search button at the top. Clicking it (or
  `Ctrl+F`) opens a 260 px search field over the rail and header (popover look), and results show in
  the content pane as usual. The footer becomes a 30 × 30 round button with a `file-code` glyph and
  the tooltip "Open config.toml".
- **Narrow (Mini Ravel, split view):** two levels, like phone settings. `ravel://settings` (or Back
  from a page) shows the **page list**: search field on top, then the rail groups as inset cards of
  page rows (tile + name + `chevron-right`), then the config.toml button. Picking a page pushes it
  (sub-page slide, `x` +24 → 0, 200 ms); the header shows **‹** and the page title. Rows stack
  label-over-control below 480 px, as `stacked` does today. This replaces today's pill bar.

The Mini Ravel pop-out itself is unchanged: same button, same `moveToPeekRequested`, same
`hostMode: "peek"`; it simply gets the narrow layout above.

---

## 9. Migration plan

What is reused as-is or with token changes only: `SettingsCard`, `SettingsRow`, `SettingsToggle`,
`SettingsDropdown`, `SettingsSegmented`, `SettingsSlider`, `SettingsSwatches`, `SettingsKeyCaps`,
`SettingsDomainChips`, `SettingsBanner`, `SettingsSaveStatus`, `AppIconPicker`, the per-page `Loader`
pattern in `SettingsPage`, and all eight page files' row content. What is new: `SettingsRail`
(rewritten), `SettingsHeader`, `SettingsGeneral`, `SettingsBoosts`, `SettingsAbout`,
`SettingsLicenses`, `SettingsIndex.js`, `SettingsSearchResults`, and later the RAV-48 pages.

Each step is its own branch (`rav-51-<slug>`), builds and passes the full AGENTS.md check list, and
gets an independent review.

### Step 1: rail, header, history and deep links (`rav-51-rail`)

- `SettingsRail.qml`: grouped rail with tiles (option A unless Erik picks B), NEW tags, footer button,
  selection pill, keyboard. The search field is present but inert until step 2 (placeholder only,
  `enabled: false`).
- `SettingsHeader.qml`: nav capsule, title/breadcrumb, existing save pill and Mini Ravel button
  moved in. `SettingsPage.qml` loses its title block and gets a route table of 12 pages + 3 sub-pages
  instead of the 8 hard-coded `Loader`s and `categoryMeta`.
- Content moves: Search + Command Palette + Mini Ravel cards into a new `SettingsGeneral.qml`; Import
  becomes the `general/import` sub-page; Site Boosts cards into `SettingsBoosts.qml`; Media keeps three
  rows; Memory & Power moves into a temporary `SettingsPerformance.qml` (until RAV-48 step 4); new
  `SettingsAbout.qml` + `SettingsLicenses.qml`.
- `TabManager`: `/page[/sub]#anchor` parsing in `internalPageForUrl` / `internalSectionForUrl`,
  `is_valid_settings_section` → slug table, legacy `#section` rewrite (and in session restore),
  per-tab history + `settingsCanGoBack/Forward` roles, `TopUtilityRow` and `Alt+←/→`/mouse buttons
  wired to it. Build defines for About (`RAVEL_CHANNEL`, Ladybird rev and date from
  `pins/ladybird.json`).
- Theme tokens from §4.3 that the rail and header need (`settingsRail*`, `settingsTile*`,
  `settingsHeaderH`, `settingsTitleSize`, `settingsSearch*`).

**Done when:**

- `--verify-settings` gains these checks (all offscreen, no desktop input):
  - all 12 `settingsRailItem_<slug>` items and 3 `settingsRailGroup_<name>` headers exist, in §1.1
    order; `settingsRailFooter` exists and calls `openConfigFile` (stubbed);
  - for each slug, `openSettings("<slug>")` and creating a tab at `ravel://settings/<slug>` select
    that rail item and set `settingsHeaderTitle` to the §1.1 title;
  - each legacy `ravel://settings#<old>` (all 9) normalizes to its new URL; a pre-RAV-51 session file
    restores to the right page;
  - `ravel://settings/evil`, `ravel://settings/../general` and `ravel://settings@evil.com/general`
    land on General or are rejected exactly as today;
  - history: General → Appearance → Tabs, `settingsBack` twice → General (with `contentY` restored),
    `settingsForward` → Appearance, a new pick drops the forward entry; `TopUtilityRow` back/forward
    `enabled` mirror the header capsule; Back is disabled on a fresh tab;
  - About: version equals `CMAKE_PROJECT_VERSION`, the engine row's rev equals the first 7 characters
    of `pins/ladybird.json` `rev`, channel is non-empty;
  - every row `objectName` that existed before still exists on its new page (moved, not lost), and the
    existing dark/light/split/narrow/Peek/Zero-Chrome checks still pass.
- Screenshots: with `RAVEL_SETTINGS_SHOT_DIR=<dir>` set (same pattern as `RAVEL_ICON_SHEET_DIR` in
  `--verify-icons`), `--verify-settings` writes `settings-<slug>.png` for every page at 1600 × 1000,
  dark, offscreen. General, Appearance and About match mockups 1, 2 and 4 by eye (rail, header,
  card shapes; text may differ).

### Step 2: search (`rav-51-search`)

- `SettingsIndex.js` + `valueText()`; `SettingsSearchResults.qml`; rail search states (counts, dim,
  pill hidden, footer highlight); header results title; `Ctrl+F` and `/`; jump-to-setting
  (`scrollToRow`, `highlighted` on `SettingsRow`); `#anchor` deep links use the same jump; palette
  entries "Settings › <row>".

**Done when:**

- `--verify-settings` checks:
  - index parity: every `settingsRow_*` on every page has exactly one index entry and every entry
    resolves to a row (fails with the missing IDs listed);
  - typing "close" gives exactly the result IDs in mockup 3 in that order, rail counts
    `{tabs: 2, appearance: 1, shortcuts: 3}`, all other rail items at opacity 0.38;
  - "glass effect", "window glass" and "window.glass" all return `window_glass` first; "zzzz" shows the
    empty state and highlights the footer;
  - Enter on the first result selects Tabs, the `tabs_close_button_behavior` row ends up fully inside the
    viewport, `highlighted` is true and turns false within 2 s, and the row's control has active focus;
  - Back after the jump shows the results again with the same query; Esc restores the pre-search page
    without changing the history length;
  - `ravel://settings/appearance#theme-glass-opacity` opens with that row highlighted; an unknown anchor
    opens at the top with no warning;
  - with `motion.mode = "reduced"`, the same sequence passes and every animation duration is 0.
- Screenshots: `settings-search-close.png` and `settings-search-jump.png` written by the same
  `RAVEL_SETTINGS_SHOT_DIR` run match mockup 3.

### Step 3: card tokens, row polish, narrow/medium, and the RAV-48 pages (`rav-51-cards`)

- Apply the §4 tokens (row padding, 13/400 labels, full-width dividers, 26 px controls, card fill,
  group labels 12/600, no card clip, row press, value-row copy, key-cap bottom edge, chip sizes).
- Medium icon rail and narrow two-level list (replacing the pill bar).
- Drop subtitles on pages without an intro (§3.1).
- When RAV-48 step 4/5 are ready: Performance and Rules pages follow mockup 5 and RAV-48 §2.6–2.7
  with these tokens; the Tabs page's moved-row link points to `/performance`.

**Done when:**

- `--verify-settings` checks:
  - on every page, at default density: each `SettingsRow` is ≥ 44 tall, control heights are 26,
    dividers span the card width minus 2, labels are weight 400; at compact and comfortable the
    `pick()` values apply;
  - at width 700 the rail is 52 wide with 12 tiles and no labels; at 420 the page list shows, picking
    Tabs pushes it, Back returns to the list; nothing overflows horizontally at 280 (the existing
    zero-overflow check, extended to the new pages);
  - Mini Ravel host: the pop-out button still moves the tab to Peek (existing check), and the peek
    Settings uses the narrow layout with its own back stack;
  - light mode: same structure, card fill uses the light alpha.
- Screenshots: all `settings-<slug>.png` again, plus `settings-performance.png` (matches mockup 5),
  `settings-narrow-list.png` and `settings-narrow-tabs.png` at 420 × 760, and
  `settings-appearance-light.png`. `docs/screenshots/settings-appearance.png` in the README is replaced
  with the new one.

---

## 10. Open questions for Erik

### Erik's answers (2026-12-15)

| Q | Answer |
|---|---|
| Q1 | **Own variant:** monochrome tiles everywhere; only the selected page's glyph gets its option-B hue; tile fill and rim stay neutral; ~140 ms cross-fade (§2.1). |
| Q2 | A: Mini Ravel and Command Palette move into General. |
| Q3 | A: intro line only on Performance, Automation, Rules, Fallback. |
| Q4 | A: search dims non-matching pages and shows counts; nothing moves. |
| Q5 | A: Reader typography stays in the Reader Aa menu; search explains where. |
| Q6 | **Changed (Bird):** no network update check. About reuses the local installed-update signal behind the sidebar's "Update ready — Restart Ravel" pill (`UpdateWatcher.updateAvailable`) and shows the same Restart action; otherwise "You're up to date" with the release channel. |
| Q7 | A: group named "Advanced". |
| Q8 | A: bare `ravel://settings` opens General. |

**Q1. Icon tiles: monochrome or tinted?**
A: Monochrome tiles; only the page you're on lights up in your accent colour. **(Recommended)**
B: A soft colour per page, like Wren but quieter.
*Why A:* it keeps Carbon's "colour means something" rule and follows your Space accent. B scans a bit
faster but adds eight hues next to a favicon-filled sidebar. Mockup 6 shows both.

**Q2. Where do Mini Ravel and the Command Palette live?**
A: In **General**, with Search and Import, so Media is only media and Shortcuts is only keys.
**(Recommended)**
B: Leave them where they are today (Media & Mini Ravel, Shortcuts).
*Why A:* they are everyday browser behaviour, not media or key bindings, and General would otherwise
be thin.

**Q3. Keep a one-line subtitle under every page title?**
A: No. Only pages that need context (Performance, Automation, Rules, Fallback) get one intro line.
**(Recommended)**
B: Keep today's subtitle on every page.
*Why A:* it matches the calm Wren look, and most of today's subtitles repeat the title
("How tabs open, close, and tidy up.").

**Q4. While searching, should the rail hide pages with no matches?**
A: Dim them and show counts on the rest, so nothing moves while you type. **(Recommended)**
B: Hide them, like Wren.
*Why A:* items jumping as you type is the opposite of the 120 fps calm we want, and dimmed pages are
still one click away.

**Q5. Should Reader Mode typography get a Settings page or card?**
A: No; it stays in the Reader toolbar's Aa menu, and search explains where it is. **(Recommended)**
B: Add a "Reading" card to Appearance that mirrors the Aa menu.
*Why A:* one place per setting. Typography is something you tune while reading.

**Q6. Should About show "Check for updates"?**
A: No. Show the release channel; updates come from your package manager or Nix. **(Recommended)**
B: Add a check that fetches the latest GitHub release when you click it (opt-in, no background
checks).
*Why A:* no network calls Ravel doesn't need, and a "you're out of date" message is wrong on NixOS
pins anyway.

**Q7. Rail group name for Shortcuts / Automation / Rules?**
A: **Advanced**. **(Recommended)**
B: **Power Tools**.
C: No label; they just sit in a third group.
*Why A:* plain English and widely understood; "Power Tools" is cute and C makes the group look
accidental.

**Q8. What does a bare `ravel://settings` open?**
A: Always General. **(Recommended)**
B: The page you used last.
*Why A:* links and the palette are predictable, and each tab's Back/Forward already remembers where you
were.

---

## 11. As built (2026-12-15, branch `rav-51-settings-build`)

Built in the three steps of §9, one commit each. Screenshots of the built app (offscreen, 1600 × 1000,
dark, default density, from `--verify-settings` with `RAVEL_SETTINGS_SHOT_DIR`) are in
[`rav-51/built/`](rav-51/built/): every page, the search states, the narrow list and Tabs at 420 px,
and Appearance in light mode.

**Where it differs from the mockups, and why**

- **No Rules page, no NEW tags.** Rules (RAV-48) has no engine on `main`, so it is not in the rail;
  we never ship a placeholder page. Performance is in, with the memory and power settings that
  already exist (moved from Tabs); RAV-48's stat tiles and tab table come with its engine. NEW tags
  have no "seen" tracking yet, so none show. The vault sub-page under Passwords is also left for
  later.
- **Header Back has no history popover.** The sidebar Back button has no history list to mirror on
  `main`, so right-click / long-press does nothing yet.
- **Medium-width search** opens an inline field above the content instead of a 260 px popover over
  the rail. Same keys and results, one less popup layer.
- **Shortcut results** are ordered as the shortcut catalogue lists them ("Close menus or Mini Ravel"
  first); search groups are ordered by their best match, with Shortcuts last.
- **Row labels keep today's wording** ("Accent Color", "Glass Effect"); the mockups' sentence case
  would rename strings that tests and users already know. Window controls stays a segmented control.
- **The narrow page list** shows for a fresh Settings tab (`ravel://settings`, which still lands on
  General per Q8) and after Back from a page opened from the list.
- **Licences:** Ladybird, Qt, Inter and Lucide. JetBrains Mono is not bundled, so it is not listed.

**Adding a page** (for example Rules when RAV-48 lands)

1. Add the slug to `settings_page_slugs()` in `shell/src/model/SettingsRoutes.h`.
2. Add one entry to `pages` in `shell/qml/components/SettingsIndex.js` (slug, title, Lucide glyph,
   group, optional `intro`), and a tile hue in `Theme.settingsTileHues`.
3. Add its component to `pageComponents` in `SettingsPage.qml` (objectName `settingsCategory_<slug>`)
   and the QML file to both lists in `shell/CMakeLists.txt`.
4. Give every row an `objectName: "settingsRow_<id>"` and add one search-index entry per row in
   `SettingsIndex.js`. `--verify-settings` step 19 fails until rows and entries match one to one.
