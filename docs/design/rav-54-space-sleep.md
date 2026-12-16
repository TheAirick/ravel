# RAV-54 design: sleep a whole Space, and let the Automation Space fully sleep

NullBee: RAV-54, a step of RAV-48 "Sleep levels, smart resume & tab memory meter". Date: 2026-12-15.
Status: **design, decided.** Erik answered all five questions in §11 on 2026-12-15 (D1–D5 (a), D2 adjustable
with 1 hour as the default). No shell or crate code changes in this branch.

Erik's ask (2026-12-15): *"Get the sleep performance dialed in as much as we can. The less resources the
better, especially with our automation workspace plans. Maybe we allow the automation space to fully
sleep, or add an option to sleep or freeze entire workspaces."*

Builds on [`rav-48-sleep-levels.md`](rav-48-sleep-levels.md) (levels, precedence chain, rules file,
Step 4 menus and Settings → Performance, Step 5 rules) and
[`docs/investigations/rav-7-sleep-ram.md`](../investigations/rav-7-sleep-ram.md). "RAV-48 §N" below
means that design doc. Steps 4 (`rav-48-sleep-ui`) and 5 (`rav-48-rules-file`) are being built in
parallel; this design adds to them and changes none of their UI: it reuses the Step 4 sleep submenu
(`SleepMenu.js`), Performance page and memory sampler, and the Step 5 `space` match key.

Mockups (HTML sources plus headless PNG renders at 2×, Carbon dark, same CSS and icons as the RAV-48
and RAV-51 mockups) are in [`rav-54/`](rav-54/):

| Surface | PNG | Source |
|---|---|---|
| Space dot right-click menu with **Sleep**, **Sleep Space now** and **Wake Space** | `rav-54/space-menu.png` | `rav-54/space-menu.html` |
| Space dots: asleep (dimmed), and the Automation Space's quiet states with tooltips | `rav-54/space-states.png` | `rav-54/space-states.html` |
| Settings → Performance with the new **Spaces** and **Automation Space** cards (RAV-51 layout) | `rav-54/settings-performance.png` | `rav-54/settings-performance.html` |

The measurement scripts and raw results are in [`rav-54/measure/`](rav-54/measure/).

---

## TL;DR

1. **Measured today:** an Automation Space that only does signed-in reads already idles at **zero**.
   There are no extra processes and 0 CPU ticks over 30 s. Each read opens an offscreen view, uses
   Ladybird's spare page process, and closes it. All a read leaves behind is a per-site network
   helper (+7 MB PSS) that exits by itself within about 70 s, plus about 8 MB of growth in the shared
   GPU process. A read takes **56–139 ms** for a plain page.
2. **The real cost is agent tabs.** Three tabs an assistant opened with `open-tab` (one site, a
   JS-heavy page) cost **+247 MB PSS / +239 MB private** and two extra processes after the assistant
   went idle. Today they are ordinary Today tabs: they stay awake 2 min, stay frozen until 30 min, and
   only then unload. Unloading them brought the browser back to within **+22 MB** of a browser that
   never used automation. A command sent to an unloaded agent tab still worked; it took **0.67 s**,
   about one page load.
3. **Design for the Automation Space at zero:** when an assistant is done, its tabs freeze straight
   away, **stay frozen 2 minutes** (so follow-up commands are instant), then **unload**. Reads keep
   their per-read, nothing-left design. Every agent command on a sleeping tab **wakes it first** and
   reports it (`"woke": "reloaded"`), so Rune never sees a failure, only a slower answer. Ravel
   **holds the Sandboxed login session open itself**, because Ladybird only owns it through the
   pages and helpers that use it. On the current pin a helper happens to keep it alive (§1), but a pin
   bump that stops that would make fully unloading a Sandboxed Automation Space sign the assistant out.
4. **Design for people:** every Space gets a **sleep level** ("Tabs in this Space"), one step below
   folders in the precedence chain. A **Sleep Space now** / **Wake Space** pair sits on a new small
   right-click menu on the Space dots (**decided: D4 (a)**). A sleeping Space's dot is **dimmed, nothing more**. A
   **"Spaces you're not in"** option unloads idle tabs there sooner (adjustable, default 1 hour; also a
   config key and a rules-file key). All of it is also in Settings → Performance. **Essentials belong to
   no Space**, so a Space level never touches them.
5. **Erik decided all five questions** (§11): D1 (a), D2 adjustable with a 1 hour default, D3 (a),
   D4 (a), D5 (a). **The Sandboxed-login fix (§10, Step A) ships first**, on its own, so the logout it
   prevents can never happen once Steps B and C unload more Sandboxed tabs.

---

## 1. What exists today (from the code, at `main` 491c244)

| Piece | Where | What it does for this design |
|---|---|---|
| Signed-in reads | `shell/src/automation/AuthReadService.cpp:632-660, 1569-1612` | Each read creates an offscreen `WebView::HeadlessWebView` bound to the live session (`IsPrivate::Yes` for Sandboxed Spaces), at most 4 at once, and destroys it on the next tick after the result (`close_child_web_views()`, `force_close()`). **There is no read-worker pool to put to sleep.** |
| Public reads | `crates/raveld/src/engine.rs` (`run_headless_json_inner`, `headless_public_read`) | One `ravel-shell --headless-public-read` process per read, behind a per-read egress proxy (RAV-49), killed by process group after a 25 s timeout. Nothing stays between reads. |
| Agent tabs | `shell/src/automation/AgentBridgeService.cpp:993-1028` | `open-tab` and later commands create **real tabs** in the Space. `markTabAgentDriven` keeps up to 4 of them forced *Visible* (`kMaxAgentLiveViews`) and marks them agent-active. An idle timer (`kDefaultAgentIdleMs` = 30 s) clears both. After that they are ordinary hidden tabs and follow RAV-48 levels: agent tabs are Today tabs, so **Unload after 30 min**. |
| Lifecycle exemption | `shell/src/lifecycle/TabLifecycleManager.cpp:621` | `agentActive` and `agentBusy` tabs never sleep (RAV-48's "an assistant is working in it" reason). |
| Automation Space | `shell/src/model/TabManager.cpp:206-273, 5836-5870` | Fixed id `automation`. Created when `automation_space_enabled` turns on, with `trust = "read-only"` and `allow_agent_auth = true` written to `config.toml`. When the Space is turned off, its tabs are unloaded. |
| Space dot right-click | `shell/qml/components/SpaceSwitcher.qml:385-402` → `BottomStrip.qml` editor popup | Opens the **Edit Space** popup (name, icon, color, Delete Space). There is no Space menu yet. Inactive dots are ink α0.35 (`:330-341`). |
| Sandboxed login session | upstream `LibWebView/Application.cpp:1572-1585` (`session_for_new_view`), `Application.h:836` | All Sandboxed Spaces share one private `BrowsingSession` (cookie jar, storage, HSTS). `Application` holds it only as a **`WeakPtr`**; its views and helper processes own it. **On pin 518646bc it does not die with its last view:** every private renderer connects through a no-site `RequestServerInstance` (`RequestServerManager.h:70`, a strong `NonnullRefPtr<BrowsingSession>`) that is only retired when its process is lost, so once a Sandboxed view has existed the jar lives until Ravel quits. Nothing in the API promises that; a pin that retires that helper would destroy the session, and every cookie, when the last user goes (measured in Step A: 3 references while every Sandboxed tab was unloaded, the keeper's plus 2 upstream). |

---

## 2. Today's measured cost

### 2.1 Method

- **Build:** the RAV-49 package `/nix/store/mhm6rxkb…-ravel-0.1.0` (`ravel-shell`, `ravel`; GC root
  `~/.cache/ravel/gc-roots/ravel-rav49`), run straight from the Nix store. Nothing was built.
- **Sandbox:** `bwrap` ([`measure/sandbox.sh`](rav-54/measure/sandbox.sh)) with a tmpfs over `$HOME`,
  `/run/user` and `/tmp`, its own PID, network and IPC namespaces, no D-Bus and no Wayland. Erik's
  running Ravel, its sockets, cgroups, config and session were never visible to it, and nothing outside
  `/tmp/rav54-*` was written. `QT_QPA_PLATFORM=offscreen`.
- **Pages:** two local fixtures served on loopback inside the sandbox
  ([`make-fixtures.py`](rav-54/measure/make-fixtures.py)). *article* is 59 KB of static text.
  *app* builds 3,000 DOM rows, keeps a 400k-object array alive, and changes its title every second.
  It stands in for a heavy single-page app.
- **Memory:** `/proc/<pid>/smaps_rollup` for every process under the shell, summed as **PSS** and
  **private** (`Private_Clean + Private_Dirty`), never RSS ([`procmem.py`](rav-54/measure/procmem.py)).
  **CPU:** `utime + stime` ticks (1 tick = 10 ms) of the same processes.
- **Load:** Erik was gaming (the build center said "Game on: 1 build at a time"), and another worker
  was running startup benchmarks. Runs went through `runic-build-slot` at `nice 19`, `ionice -c3`.
  **Timings are noisy (±20%); memory numbers are stable.**
- **Limit:** inside a nested PID namespace, Ravel's freezer is off by design (RAV-48 §3.1, crash
  rule). So the *Frozen* state could not be measured here; frozen numbers come from the RAV-7
  investigation. Every state below is either awake or unloaded.
- Raw logs and snapshots: [`measure/results/`](rav-54/measure/results/). Scripts:
  [`reads.sh`](rav-54/measure/reads.sh) (runs 1–2) and [`agent-tabs.sh`](rav-54/measure/agent-tabs.sh) (run 3).

### 2.2 Results

**Baseline: idle browser, fresh profile, one start tab, automation on (run 1).** 5 processes:
`ravel-shell` 126 MB PSS, `ladybird-gpu` 43, two `ladybird-render` (the start tab and upstream's spare
page process) 76, `ladybird-net` 11. **Total 245–256 MB PSS, 175–187 MB private, 0 CPU ticks in 30 s.**

**The Automation Space with reads only (run 2).**

| Moment | Processes | PSS | Private | CPU in window |
|---|---:|---:|---:|---|
| Automation Space created, never used | 5 | 245 MB | 175 MB | 0 ticks / 30 s |
| 2 s after the first signed-in read | 6 (+1 `ladybird-net` for the site) | 256 MB | 183 MB | — |
| 2 s after 11 reads | 6 | 263 MB | 190 MB | — |
| ~70 s after the last read | **5** (site helper exited by itself) | 259 MB | 189 MB | 0 ticks |

What stays: the GPU process grows about 8 MB on the first read and keeps it (it's shared by the
whole browser). Renderer count never changes: each read takes the spare page process, and upstream
starts a new spare.

| Read (in the live shell, `ravel read --auth --space automation`) | Wall time |
|---|---|
| First read after the Space was created (article) | **139 ms** |
| Later article reads | 56–106 ms |
| app (heavy JS) reads | 691–725 ms (the page's own load and script time) |
| Article read with three agent tabs unloaded (run 3) | 70 ms |

**One process per read (the raveld public-read path, `ravel-shell --headless-read`, run 1).**

| Page | Wall time (3 runs) | Peak PSS | Peak private | After |
|---|---|---|---|---|
| article | 256–327 ms | 193–245 MB | 131–180 MB | 0 (process gone) |
| app | 816–881 ms | 320–330 MB | 255–265 MB | 0 |

**Agent tabs left open in the Automation Space (run 3).** Three `ravel open-tab` calls to the app
fixture (same site, so upstream put all three in one renderer):

| Moment | Processes | PSS (Δ vs empty Space) | Private (Δ) | CPU |
|---|---:|---|---|---|
| Empty Automation Space | 5 | 246 MB | 175 MB | |
| +10 s (agent-live, forced Visible) | 7 | 542 MB (**+296**) | 464 MB (+289) | |
| +40 s (agent idle cleared at 30 s, tabs hidden) | 7 | 490 MB (**+244**) | 412 MB (+237) | 51 ticks in the 30 s before: **1.7% of a core** |
| +70 s | 7 | 493 MB (+247) | 414 MB (+239) | 2 ticks / 30 s |
| +150 s | 7 | 495 MB (+249) | 416 MB (+241) | 20 ticks / 80 s (the 1 Hz timer; not frozen in the sandbox) |
| 10 s and 30 s after `ravel sleep-tab` on all three (unloaded) | 6 | 268 MB (**+22**) | 194 MB (+19) | 0 ticks / 20 s |
| After `ravel read --tab 2` on an unloaded tab | 7 | 430 MB | 346 MB | |

`open-tab` returned in 4–41 ms (loading continues in the background), and `sleep-tab` (unload) in
3–4 ms. `read --tab` on an unloaded tab worked and took **672 ms**: Ravel reloaded the page, then
read it. The tab stayed loaded afterwards.

The leftover +22 MB is the site's network helper (+7.6 MB, which exits on its own about a minute
later, as in run 2) and GPU growth from rendering the agent-live views (+13 MB, shared).

### 2.3 What this means

- **There is nothing to put to sleep for reads.** A sleeping Automation Space makes reads no slower
  (70 ms versus 56–106 ms). Keeping a "warm read worker" would cost a renderer (about 35–75 MB) to save
  nothing measurable. Upstream's spare page process already does that job for the whole browser.
- **Agent tabs are the whole cost.** In a real session, with RAV-48's defaults and the freezer on,
  three such tabs sit awake for 2 minutes, then frozen. After 60 s more their memory is compressed
  (about 1/3 of it stays in RAM at the investigation's 3.28:1 zram ratio, so roughly 80 MB). They
  unload at **30 minutes**. Different sites mean one renderer each, so the cost grows with every site
  an assistant touches. **Today an agent session leaves about 250 MB (compressed to about 80 MB) for
  half an hour.**
- **Unloading is safe for commands today.** The command waited for the reload; nothing failed. What
  is missing is (a) a faster route to unloaded, (b) a guaranteed wake for every command type (not
  only `read --tab`), and (c) keeping Sandboxed logins alive (§4.4).

---

## 3. The model, in plain English

### 3.1 Every Space has a sleep level

Right-click a Space dot → **Sleep** → *Tabs in this Space*: **Use default**, **Always awake**,
**Doze**, **Freeze**, **Unload after …** (the RAV-48 submenu, unchanged). The level applies to every
tab in that Space that doesn't get a level from somewhere more specific.

**What a Space level never overrides** (decided with D5):

- **Essentials.** They belong to no Space, so a Space level never touches them, in any Space. They
  follow their own level: the Essentials default (Settings → Performance → Defaults → Essentials,
  `[lifecycle.essentials]`), the "Sleep: all Essentials" group menu, or a per-tile **Sleep** menu
  (RAV-48 §2.4). The Space's sleep submenu says so: **"Essentials keep their own setting"**.
- **A tab's own level and a folder's level** inside the Space. Both sit above the Space in the chain
  below, so "Work: Freeze" plus a "Chat" folder set to Doze keeps the Chat folder dozing, and a tab set
  to Always awake stays awake.
- **Rules** (`rules.toml`), including `space = "Work"` rules.

**Precedence, updated** (first one that is set wins):

1. The tab itself (its menu)
2. The rules file (`rules.toml`, including `space = "Work"` rules)
3. Its folder
4. **Its Space** *(new)*
5. Sites that can send notifications doze automatically
6. What kind of tab it is (Essentials, Pinned, Today)
7. The global default

A Space level sits below folders, because a folder is the more specific thing you set. It sits above
notifications, by the same rule RAV-48 used for folders (Erik's Q2 answer: anything you set yourself
wins). So "Work: Freeze" also freezes a Gmail tab in Work. If you want Gmail to keep notifying, set
Doze on that tab, its folder, or in a rule, or make Gmail an Essential. (**Decided: D5 (a).**)

Source labels in menus and the Performance table: "Freeze · Work Space". For the Automation Space
the label is "Unload after 2m · Automation".

### 3.2 Sleep Space now / Wake Space

**Sleep Space now** puts a Space **to sleep**: *nothing in it runs until you go back or wake it*.

| Tab's level | What Sleep Space now does |
|---|---|
| Unload after … | Unloads now (smart resume saves your spot first, RAV-48 §5) |
| Freeze | Freezes now and compresses at once |
| Doze | **Freezes** now and compresses. Messages pause until the Space wakes. (**Decided: D1 (a).**) |
| Always awake | Nothing. You chose it. |
| Kept awake (playing sound, call, camera/mic, Picture-in-Picture, Peek, downloading, an assistant working) | Nothing for now. As soon as the reason ends, the tab follows the sleep (after a 15 s grace). |

- The Space stays **asleep** until you **enter it** (it wakes by itself) or choose **Wake Space**. While
  asleep, a tab that wakes for any reason other than you (a rule reload, an assistant command)
  returns to its deepest state 15 s after the reason ends.
- **Wake Space** takes the Space back to normal. Doze tabs thaw and keep dozing; frozen and unloaded
  tabs stay as they are until you look at them, because waking a frozen tab takes under 5 ms anyway.
  **Nothing reloads.**
- **The Space you are in can't be put to sleep.** Its menu shows only the level row.
- The asleep state is saved with the Space in `session.json`, so it survives restarts and crashes.

### 3.3 Spaces you're not in

**Decided (D2): adjustable, default 1 hour.** It can be set in three places, from broadest to most
specific:

| Where | What | Default |
|---|---|---|
| Settings → Performance → Spaces | **Spaces you're not in → Unload after [Never / 30 minutes / 1 hour / 2 hours / 4 hours]** | 1 hour |
| `config.toml` | `[lifecycle] away_spaces_unload_after = "1h"` (`"never"` or 1m–7d, so any time, not only the dropdown's) | `"1h"` |
| `rules.toml` | the `away_unload_after` action key (§6), per Space, site, folder or kind, e.g. 4 hours for Work, 15 minutes for Shopping | — |

A matching rule beats `config.toml`, as for every other rule action. Once you have been out of a Space
that long, its **Unload after** tabs unload, even if their own timer is longer (a pinned tab's 2 h, say).
Essentials (they are in no Space), Freeze, Doze and Always-awake tabs are not touched, and it never
puts the Space to sleep or dims its dot. When the dropdown shows a value that `config.toml` doesn't
offer (say `"45m"`), it reads "Unload after 45 minutes (from config.toml)", like other RAV-51 rows.

Why not "Spaces I'm not in **freeze** after N minutes": with RAV-48 every hidden Freeze or Unload tab
is already frozen 2 minutes after it's hidden, so a Space freeze timer would change almost nothing. The
memory is in the unload step.

### 3.4 The Automation Space

The Automation Space has its own level, set in Settings → Performance (it's a system Space with no
editor): **"When an assistant is done: Stay frozen 2 minutes, then unload"** (**Decided: D3 (a).**) In
lifecycle terms it is the Space level `Unload after 2m`, with two changes for agent tabs:

1. **No 2-minute grace.** When the assistant's 30 s idle timer ends (the existing
   `kDefaultAgentIdleMs`), its hidden tabs freeze straight away and are compressed 30 s later.
2. **The unload timer counts from when the assistant was done,** not from when the tab was hidden.

It is **asleep** (dimmed dot, "Asleep · 0 MB" tooltip) when every tab in it is unloaded and no read
or command is running. That happens on its own; you never put it to sleep by hand (though Sleep Space
now works on it too).

---

## 4. The Automation Space at zero: details

### 4.1 Target

When no assistant session or read is active, and `keep_frozen_for` + 30 s after the last command
(about 2 m 30 s with the defaults):

| Measure | Target | Today (§2) |
|---|---|---|
| Renderers and helpers attributable to the Automation Space | **0** | 1 renderer + 1 net helper per site, for 30 min |
| Private memory versus a browser that never used automation | **≤ +15 MB** (only shared GPU growth) | +239 MB for 3 tabs |
| CPU | **0 ticks over 60 s** | 0.07–1.7% of a core |
| Signed-in read wake cost | **≤ 150 ms p50** for a plain page, asleep or not | 56–139 ms, already met |
| Command on a frozen agent tab | **≤ +10 ms** | — (freezer off in sandbox; RAV-48 says < 5 ms) |
| Command on an unloaded agent tab | **≤ one page load + 300 ms** (smart resume) | 672 ms total for app, met |

### 4.2 Warm-but-frozen versus fully unloaded

| | Frozen (warm) | Unloaded |
|---|---|---|
| Memory | Compressed. For the measured tabs, about 80 MB of RAM instead of 247 MB | 0 MB, 0 processes |
| Wake | < 5 ms thaw, plus 50–300 ms of page-ins | One page load (0.7 s here, 1–3 s for real sites) |
| Page state | Everything, including in-memory app state | Smart resume (URL, history, scroll, form text, `sessionStorage`); in-memory state is lost |

Assistants usually send follow-up commands within seconds of each other, then go quiet for minutes
or hours. So: **freeze at once, stay frozen for `keep_frozen_for` (2 min), then unload.** Choosing
"Unload right away" saves the 80 MB for those 2 minutes and pays a reload on every follow-up after a
30 s pause. Choosing "Stay frozen" never pays a reload but keeps tens of MB per site for good.

### 4.3 Never fail because something was asleep

- **Reads** (`read --auth`, public reads) use their own views or processes. They never wait on, wake
  or touch agent tabs. Nothing changes.
- **Every live-tab command** (`read --tab`, `snapshot`, `click`, `fill`, `type`, `key`, `wait`,
  `screenshot`, `console`, `navigate`, `split`) goes through one new step in `AgentBridgeService`,
  `ensureAwakeForAgent(tabId)`, before it runs:
  - Frozen → thaw synchronously, cancel any queued compression, then run.
  - Unloaded → wake it with smart resume (`activate` without switching Space, like `open-tab`),
    wait for load-finish or DOM-ready, bounded by the command's own timeout plus a 10 s wake budget,
    then run.
  - **Unloading in progress** (the two-phase discard with its 2.5 s watchdog, RAV-48 §5.3) → wait for
    the discard to finish or be declined, then do the above. Never act on a half-discarded view.
  - Every response gets `"woke": "none" | "thawed" | "reloaded"` and `"wake_ms"`, so Rune and scripts
    can see what happened. The CLI prints nothing extra unless `--json` is set.
- Every command and every read **resets the Automation Space's clock** (agent idle and
  `keep_frozen_for`).
- `ravel sleep-tab` keeps working. The tab simply wakes again on the next command.

### 4.4 Signed-in reads survive full unload

- **Shared Spaces** (the default, `logins = "shared"`): cookies live in the default session's
  persistent cookie jar in the browser process. Unloading pages never touches it. Nothing to do.
- **Sandboxed Spaces** (`logins = "sandboxed"`): the shared private session is a `WeakPtr` upstream
  (§1). On pin 518646bc a private RequestServer happens to keep it alive after every Sandboxed tab is
  unloaded, so the logout doesn't reproduce today. That is an upstream implementation detail (and a
  leak), not a promise: a pin that stops it would make unloading every Sandboxed tab, with no read
  running, **destroy the session and its cookies**, and the next read would be signed out. RAV-54 adds a small **`PrivateSessionKeeper`**: while
  any Sandboxed Space exists and automation or a Sandboxed tab could use it, Ravel holds a strong
  `RefPtr` from the public `WebView::Application::session_for_new_view(IsPrivate::Yes)`. Holding it
  costs only the in-memory jars (kilobytes to a few MB, no process). It is released when no Sandboxed
  Space remains, or when automation is turned off and no Sandboxed tab is open. That matches today's
  "private jar lives until its views close or Ravel quits" promise, minus the accidental logouts.
  **It uses public LibWebView API only and needs no fork.** It is a guarantee for pin bumps, not a fix
  for a logout seen on 518646bc; `--verify-private-session` reports whether its cookie check is live
  (upstream holds no reference of its own) and then also proves the login is lost without the keeper.
- Unloaded agent tabs keep `sessionStorage` through upstream's `keep_state_for_discarding()`
  (RAV-48 §5), which already works for unloads.
- Restart: Sandboxed sessions don't persist across restarts today (they are temporary jars), and
  this design keeps that.

### 4.5 Helpers and the rest

- Per-site network helpers exit by themselves within about 70 s of their last user (measured: gone between 42 s and 72 s). Nothing
  to do.
- The GPU process growth (8–13 MB) is shared by the whole browser and is not the Automation Space's.
  The Performance page counts it under "Ravel & shared helpers" (RAV-48 §2.8).
- `raveld` public reads: one process per read, gone afterwards (measured). The daemon itself is
  opt-in and was not measured here.
- Agent-live views (`kMaxAgentLiveViews = 4`, forced Visible while the agent works) are the biggest
  short-term cost (+52 MB PSS more than the same tabs hidden, mostly GPU and paint). They already
  drop when the 30 s idle ends. No change, but they count as "kept awake: an assistant is working".

---

## 5. Config keys

`config.toml` (Settings writes it; read by the shell and by `crates/ravel-ipc/src/config.rs`, through the
forward-compatible parser):

```toml
[lifecycle]
away_spaces_unload_after = "1h"   # default "1h"; "never" or 1m–7d. Spaces you're not in: "Unload after"
                                  # tabs unload once you've been away this long (D2). Rules can override
                                  # it per Space with away_unload_after (§6).

[lifecycle.automation]            # the Automation Space's level (D3)
keep_frozen_for = "2m"            # "0" = unload as soon as the assistant is done,
                                  # "never" = stay frozen, otherwise 1m–7d
```

- `keep_frozen_for` maps to the Automation Space's Space level: `"never"` → Freeze, anything else →
  Unload after that time, counted from "assistant done". The Settings dropdown offers: **Unload right
  away**, **Stay frozen 2 minutes, then unload** (default), **Stay frozen 10 minutes, then unload**,
  **Stay frozen**.
- No other Automation settings move. Trust, logins, `allowed_domains` and `web` stay in
  `[automation.spaces.automation]`.

**Space levels and the asleep state live in `session.json`**, on the workspace entry, like folder
levels (Spaces are session objects with ids; renames keep them):

```json
{ "id": "space-3", "name": "Work", "sleep": "freeze", "unloadAfter": "",
  "asleep": true, "asleepSince": 1797366355785 }
```

Additive keys; the session schema stays 1, so older builds ignore them. The Automation Space never
stores `sleep` here; its level comes from `[lifecycle.automation]`.

**Dotfile users** who want Space levels in a file use the rules file (§6), which already has a
`space` match key.

---

## 6. Rules file

Nothing new is needed for Space levels. `space` is already a match key (RAV-48 §4.3), and a rule
sits at position 2, above the Space's own level:

```toml
[[rule]]
name = "Work freezes"
space = "Work"
sleep = "freeze"
```

**One new action key**, so the "Spaces you're not in" time (D2) can differ per Space, site or folder:

| Key | Status | Value | What it does |
|---|---|---|---|
| `away_unload_after` | **now** (with RAV-54) | duration 1m–7d, or `"never"` | For matching tabs whose level is **Unload after**: once you've been out of the tab's Space this long, it unloads, even if its own timer is longer. Overrides `[lifecycle] away_spaces_unload_after` for those tabs. On tabs whose level isn't Unload after (Essentials, Freeze, Doze, Always awake) it does nothing; if the same rule sets such a `sleep`, Ravel warns: `line 12: away_unload_after only affects "unload" tabs; this rule sets sleep = "freeze".` |

```toml
# Work tabs stay loaded through a long meeting in another Space.
[[rule]]
name = "Work waits longer"
space = "Work"
away_unload_after = "4h"

# Shopping goes quickly once I leave.
[[rule]]
name = "Shopping leaves quickly"
space = "Shopping"
away_unload_after = "15m"
```

It follows the usual order rule (first matching rule that sets the key wins) and lives in the same
`[[rule]]` tables, so `space`, `host`, `folder`, `kind` and `opened_by` all work as match keys.

**One new match key**, so assistants' tabs can be handled in any Space, not only the Automation Space:

| Key | Value | Matches |
|---|---|---|
| `opened_by` | `"assistant"` or `"you"` | Who opened the tab. `"assistant"` = opened with `open-tab` (the existing `agentOpened` flag, saved in `session.json` as `"openedBy": "assistant"`). Tabs opened by people, and tabs from older sessions, are `"you"`. |

```toml
# Pages an assistant opens in my Personal Space unload soon after it's done.
[[rule]]
name = "Assistant tabs go quickly"
opened_by = "assistant"
sleep = "unload"
unload_after = "5m"
```

`unload_after` in a rule matching `opened_by = "assistant"` counts from "assistant done", like
`keep_frozen_for`. Both parsers (`shell/src/rules/RulesFile`, `crates/ravel-ipc/src/rules.rs`) add the
key with shared fixtures. An unknown value skips the rule, with the usual §4.6 message:
`line 4: opened_by = "robot" isn't valid. Use assistant or you. Rule "…" skipped.` The new action key
uses the existing duration messages (`line 9: away_unload_after = "3x" isn't a time. Use 1m–7d or
"never".`, action skipped, rule kept). A Space-level
`[[space]]` table is **not** added: rules stay about tabs, and Space state is a UI and session thing.

---

## 7. UI

All new UI follows Erik's minimal-chrome rule: **no new sidebar elements, no badges.** A sleeping
Space is at most dimmed.

### 7.1 Space dot right-click menu (mockup 1)

**Decided: D4 (a).** Right-clicking a Space dot opens a `PopoverCard` menu (same component, motion and
row types as the RAV-48 menus) instead of the editor:

```
 ● Work                                ← header 22: 8 px accent dot + name 11/600; "· Asleep since 14:02" when asleep
 Edit Space…                           ← opens today's editor popup (name, icon, color, Delete Space)
 ─────
 ☾ Sleep                   Freeze  ›   ← detail = the Space's effective level; submenu = SleepMenu.js, header "Tabs in this Space"
 ❄ Sleep Space now        11 tabs      ← hidden for the Space you're in. Swaps to ☀ Wake Space "0 MB now" when asleep
```

- The submenu is the Step 4 sleep submenu with `header: "Tabs in this Space"`, "Use default" with the
  detail "Each tab's own level", and two caption rows: **"Essentials keep their own setting"** and
  "Folders and tabs with their own level keep it" (D5: a Space level never touches Essentials, and a
  tab or folder level inside the Space beats it).
- **Sleep Space now** detail: the number of hidden tabs it will act on. Disabled with the detail
  "Nothing to sleep" when that is 0. When some tabs are kept awake, a caption row is added:
  "1 tab kept awake: playing sound".
- **Wake Space** detail: the Space's memory right now ("0 MB now", from the Step 4 sampler, sampled
  only while the menu is open).
- **Automation Space:** the same menu. Its Sleep row reads "Stay frozen 2m" and opens Settings →
  Performance at the Automation Space card instead of a submenu (the level lives in `config.toml`).
- The tooltip changes from "Work · Right-click to edit" to **"Work · Right-click for options"**, and
  for a sleeping Space **"Shopping · Asleep · Right-click to wake"**.
- Motion: menu entry and exit as RAV-48 §2.1. Choosing Sleep Space now closes the menu after
  `Motion.tileConfirm` (160 ms), then the dot dims.

### 7.2 Space dots (mockup 2)

| State | Dot | Tooltip |
|---|---|---|
| Awake (today) | ink α0.35, hover α0.60 | "Work · Right-click for options" |
| **Asleep** (you chose it) | **ink α0.16** (new token `Theme.spaceDotAsleep`), hover α0.60; the change animates over `Motion.quick` 140 ms `easeOut` | "Shopping · Asleep · Right-click to wake" |
| Automation, asleep (all unloaded, nothing running) | ink α0.16 | "Automation · Asleep · 0 MB" |
| Automation, working (a read or command in flight) | RAV-42 busy halo, unchanged | "Automation · Working" |
| Automation, frozen (within `keep_frozen_for`) | ink α0.35 | "Automation · Frozen · unloads in 2 min" |

- A Space with an icon (24 px pill) dims its glyph to the same α instead.
- Reduced motion: no animation.
- The memory number in the Automation tooltip is sampled once when the tooltip opens (the Step 4
  sampler, cached 2 s), never in the background.
- There is no separate "waking" look. A read that wakes the Space shows the existing busy halo.

### 7.3 Settings → Performance (mockup 3)

Two new cards between **Defaults** and **Tabs**, in the RAV-51 style (12/600 group labels, `SettingsRow`,
26-tall dropdowns, ghost buttons):

**Spaces**, one row per Space except the Automation Space, in Space order. The group label row carries
the hint **"Essentials keep their own setting"** on the right (11/400 `textTertiary`), because the
Essentials default sits one card up:

| Row | Subtitle (12/400 `textSecondary`) | Controls |
|---|---|---|
| ● Personal | "You are here · 9 tabs · 412 MB" | level dropdown ("Use defaults", the four levels, "Unload after" expands as in RAV-48 §2.6) |
| ● Work | "11 tabs · 38 MB · frozen" | level dropdown + ghost **Sleep** |
| ● Shopping (dot at α0.45) | "Asleep since 14:02 · 6 tabs · 0 MB" | level dropdown + ghost **Wake** |
| Spaces you're not in | "Tabs set to "Unload after" unload sooner there. Essentials, Freeze and Doze tabs are not affected." | dropdown: Never / 30 minutes / 1 hour / 2 hours / 4 hours |

The Sleep / Wake button is absent for the Space you're in. Memory numbers are the Step 4 sampler
(visible-page gating, 2 s refresh).

**Automation Space** (only when `automation.enabled` and `automation_space_enabled`): the group label
row carries the state on the right ("● Asleep · 0 MB · last used 14:41", 11/400 `textTertiary`), then:

| Row | Subtitle | Control |
|---|---|---|
| When an assistant is done | "Its tabs freeze right away, then unload. Signed-in reads never keep anything running." | dropdown: Unload right away / **Stay frozen 2 minutes, then unload** / Stay frozen 10 minutes, then unload / Stay frozen |
| Wake-up time | "Signed-in reads: under 0.15 s, asleep or not. A tab the assistant returns to reloads in about 0.7 s." | "measured" (11/400 `textTertiary`) |

The wake-up row shows live numbers once the builder's p50s exist (§8): the median of the last 20
reads and wakes, kept in memory only. Until then it shows the static text above.

**Tabs table:** Space header rows (RAV-48 §2.6) gain " · Freeze · 11 tabs · 38 MB" or " · Asleep · 6
tabs · 0 MB". An asleep Space's rows are collapsed until you click its header.

### 7.4 Settings → Automation

One quiet line under the Automation Space card's title, the same text as the Performance label row
("Asleep · 0 MB · last used 14:41"), linking to Performance with "Sleep settings ›". No new controls.

### 7.5 CLI and agent API

- `ravel status` gains a **Spaces** block: one line per Space, `Work  freeze  awake  11 tabs  38 MB`,
  with Automation showing `asleep 0 MB` or `frozen, unloads in 1m 40s`.
- New automation commands `sleep-space --space <s>` and `wake-space --space <s>` (MCP tools
  `sleep_space` and `wake_space`). They need **Full Control** on that Space and are refused for the
  Space the user is in (`user_active_space`). Rune can put the Automation Space to sleep when it ends a
  session, without waiting for the timer.
- Live-tab responses gain `woke` and `wake_ms` (§4.3).

### 7.6 Copy (all user-facing strings)

| Where | Text |
|---|---|
| Space menu header (asleep) | "Shopping · Asleep since 14:02" |
| Space menu | "Edit Space…", "Sleep", "Sleep Space now", "Wake Space", "Nothing to sleep", "1 tab kept awake: playing sound" |
| Sleep submenu header / captions | "Tabs in this Space" / "Essentials keep their own setting" / "Folders and tabs with their own level keep it" |
| Performance → Spaces label hint | "Essentials keep their own setting" |
| Performance → Spaces you're not in, from config.toml | "Unload after 45 minutes (from config.toml)" |
| Source label | "Freeze · Work Space", "Unload after 2m · Automation" |
| Dot tooltips | "Work · Right-click for options", "Shopping · Asleep · Right-click to wake", "Automation · Asleep · 0 MB", "Automation · Working", "Automation · Frozen · unloads in 2 min" |
| Hover meter for a tab in an asleep Space (RAV-48 §2.5 right text) | "Space is asleep" |
| Performance | "Spaces", "You are here", "Asleep since 14:02", "Spaces you're not in", "Automation Space", "When an assistant is done", "Wake-up time", "measured" |
| Doze tab frozen by Sleep Space (meter right text) | "Messages paused while Work sleeps" |
| CLI | `asleep`, `frozen, unloads in 1m 40s`, `"woke": "reloaded"` |

---

## 8. Measurement plan (before and after)

Both scenarios report PSS, private and `SwapPss` from `smaps_rollup` (plus a zram-ratio RAM estimate
for SwapPss, as RAV-48 §2.8), CPU ticks, and process counts. **Never RSS.** Results go to
`~/.local/share/ravel/bench/<date>-space-sleep-<commit>.json` with the RAV-52 harness conventions. The
script is `scripts/bench/space_sleep.py` (Python standard library only, like `speedometer.py`), built
from `rav-54/measure/`.

**A. Idle Automation Space with N recent reads** (bwrap, as in §2; the freezer is off there, so this
measures the unload path and reads):

| Variable | Values |
|---|---|
| Recent signed-in reads | 0, 10, 50 (mixed article and app) |
| Agent tabs left open | 0, 3 on one site, 6 on three sites |
| Samples | +10 s, +60 s, +3 min, +10 min after the last command; CPU over each 60 s window |

Pass (after RAV-54): at +3 min, processes equal the baseline; private ≤ baseline + 15 MB; 0 CPU ticks
over 60 s; signed-in read p50 ≤ 150 ms over 20 reads, asleep and awake; `read --tab` on an unloaded tab
≤ page load + 300 ms. Report the before (`main`) and after numbers side by side.

**B. Three Spaces × 30 tabs** (needs the real freezer, so **not** in bwrap and **never on Erik's
session**): a NixOS VM test (`nixosTest` with a user session and systemd user manager, run with
`runic-cloud-build`) serving 90 local fixture pages per Space (a third article, a third app with
timers, a third silent `<video>` page). Steps: open all, visit each once, sit in Space 1, then sample at
+5 min, +30 min (`away_spaces_unload_after = "30m"` for the test), after Sleep Space now on Space 2,
after Wake Space, and after entering Space 3. Pass: after Sleep Space now, Space 2's attributable private
memory is 0 for its Unload tabs and ≤ ¼ of its awake size for Freeze tabs; entering an asleep Space
shows its active tab's first frame within one page load; no visible tab ever freezes (the RAV-48
visible-guard check runs throughout).

**C. Wake latencies** (both A and B): command on a frozen tab (thaw), on an unloaded tab (reload with
resume), switching into an asleep Space (time to first frame). 20 runs each, p50 and p95.

---

## 9. Edge cases

| Case | Behaviour |
|---|---|
| **An agent read arrives mid-freeze** | Reads use their own offscreen view and never touch agent tabs, so they don't wait. A live-tab command waits for `ensureAwakeForAgent`: a freeze in progress finishes, then the tab thaws (< 5 ms); a discard in progress finishes or is declined, then the tab reloads (§4.3). The Automation clock resets. |
| **Space switch while thawing** | Entering a Space first clears its asleep flag, then runs the normal activation path: thaw before the first frame (RAV-48 step 1), and reload with resume if the active tab was unloaded. Leaving again mid-reload lets the load finish; the tab is then hidden and gets its normal grace period. Background Doze thaws from Wake Space run on the lifecycle worker and never block the switch. |
| **PiP or media in a sleeping Space** | Picture-in-Picture, Peek, playing sound, camera, microphone, location and calls are kept-awake reasons: Sleep Space now skips those tabs and says so in the menu caption. When the reason ends (PiP closed, sound stopped for 1 min), the tab follows the asleep Space after 15 s. MPRIS play or pause on a frozen media tab thaws it first. |
| **The Space you're looking at never sleeps under you** | Sleep Space now isn't offered for it; `sleep-space` refuses it (`user_active_space`); "Spaces you're not in" only counts time away; a rules reload can't sleep a visible tab (RAV-48 §4.7, looser now, stricter later); the visible guard (RAV-48 §3.1) still protects processes shared with visible tabs in other Spaces. |
| **Downloads** | A tab with a download it started still running gets a new kept-awake reason, "downloading", until the download finishes. *Builder: check whether upstream downloads survive the initiating renderer being frozen or discarded. If they do, drop the reason for freeze and keep it for unload only.* |
| **Agent opens a tab in an asleep Space** (Full Control user Space) | The tab opens in the background and the Space stays asleep. When the assistant is done (30 s idle), the tab goes to its deepest state after 15 s. The dot doesn't change. |
| **Crash recovery** | Frozen scopes from a dead shell are thawed and stopped by RAV-48's start-up clean-up. `asleep` is in `session.json`, so the Space comes back asleep. `PrivateSessionKeeper` is recreated at start-up. |
| **Session restore of slept Spaces** | Asleep Spaces stay asleep. Their tabs restore unloaded (Ravel's lazy restore already does this), with resume points (RAV-48 Q4b). Wake Space reloads nothing; entering the Space loads only its active tab. |
| **Automation Space turned off** | Today's code unloads its tabs. `PrivateSessionKeeper` is released if no other Sandboxed Space exists. `[lifecycle.automation]` is ignored while off. |
| **Automation Space Sandboxed and fully unloaded** | Logins survive because `PrivateSessionKeeper` holds the session (§4.4). Without it, the next read would be signed out. |
| **Rules make a level looser while a Space is asleep** | The asleep intent wins for tabs in that Space until it wakes; an explicit Always-awake rule is respected (Always awake is never slept). |
| **Memory pressure (PSI)** | Unchanged: PSI only unloads Unload-after tabs hidden ≥ 10 min (RAV-48). Tabs in an asleep Space are already at their deepest state. |
| **Many Spaces** | The Spaces card scrolls with the page; rows are cheap (no sampling until visible). |

---

## 10. Implementation steps (for a builder)

One feature branch per step (`rav-54-<slug>`), each reviewed independently (AGENTS.md §3), merged in
this order:

| Order | Step | Branch | Can start | Merges after |
|---|---|---|---|---|
| 1 | **A. Sandboxed logins survive full unload** | `rav-54-private-session-keeper` | now | — (ships first, alone) |
| 2 | B. Space level and asleep state (engine) | `rav-54-space-level` | after `rav-48-sleep-ui` (RAV-48 Step 4) is merged | A |
| 3 | C. Automation fast path, wake-before-command | `rav-54-automation-zero` | with B | A, B |
| 4 | D. UI | `rav-54-space-sleep-ui` | with B | B |
| 5 | E. Rules keys and measurement script | `rav-54-rules-keys` | after `rav-48-rules-file` (RAV-48 Step 5) is merged | B |

**Step A ships first.** It guarantees a login that today survives only by an upstream accident, it is small and it touches
none of the other steps' files, so it isn't held back by them. Nothing that makes Ravel unload more
Sandboxed tabs (Steps B and C) merges before it.

### Step A: Sandboxed logins survive full unload (ships first)

**Ships first, on its own branch (`rav-54-private-session-keeper`), before any other RAV-54 step.**
It guards against a logout that upstream's ownership rules allow: with a Sandboxed Space, closing or
unloading the last Sandboxed tab while no read is running may destroy the private cookie jar (§4.4).
On pin 518646bc a private RequestServer keeps the jar alive anyway (§1, measured in Step A), so the
logout does not reproduce today; the keeper makes the login survive on purpose, not by that accident. It doesn't depend on
the RAV-48 Step 4/5 branches or on anything else here, so it can start now. Steps B–E don't merge
until it is on `main`.

**Files:** new `shell/src/engine/PrivateSessionKeeper.{h,cpp}` (holds
`RefPtr<WebView::BrowsingSession>` from `WebView::Application::session_for_new_view(IsPrivate::Yes)`
while any Space has `logins = "sandboxed"` and automation is on, or a Sandboxed tab exists; releases
otherwise); wiring in `main.cpp` or `TabManager` on `workspacesChanged` and `configChanged`.

**Done when:**
- Self-test (offscreen, loopback fixture that sets a cookie): sign in by fixture in a Sandboxed Space
  tab, unload every Sandboxed tab, run `read --auth` → the cookie is still sent.
- With no Sandboxed Space, no private session exists (it is released and upstream destroys it).
- The self-test is added to AGENTS.md §4 and is a merge gate for Steps B and C (nothing that unloads
  more Sandboxed tabs, Sleep Space now or the Automation fast path, merges without it).
- Uses only public LibWebView API (`scripts/verify-ladybird-pin.sh` unaffected; no `LibWeb`/`LibJS`
  changes).

### Step B: Space level and the asleep state (engine)

**Files:** `shell/src/lifecycle/SleepPolicy.{h,cpp}` (add `SleepSource::Space` between `Folder` and
`Notifications`, `SleepFacts::space` and `spaceName`; resolver and `sourceToString` "space");
`shell/src/model/TabManager.{h,cpp}` (`WorkspaceEntry` gains `sleep`, `unloadAfterMs`, `asleep`,
`asleepSince`, runtime `leftAtMs`; `Q_INVOKABLE setSpaceSleepLevel`, `sleepSpace`, `wakeSpace`,
`spaceSleepSummary(id)`; `switchWorkspace` clears `asleep` for the target);
`shell/src/model/SessionStore.cpp` (additive keys); `shell/src/lifecycle/TabLifecycleManager.{h,cpp}`
(asleep handling: deepest state now, Doze → freeze, kept-awake reasons, 15 s re-sleep; the
`away_spaces_unload_after` timer from `leftAtMs`; `downloading` reason);
`shell/src/config/RavelConfig.{h,cpp}` and `crates/ravel-ipc/src/config.rs`
(`[lifecycle] away_spaces_unload_after`, compat warnings); `shell/tests/test_lifecycle.cpp`, a resolver
test table.

**Done when:**
- Resolver table: every precedence row with a Space level set and unset; Essentials ignore Space
  levels (an Essential with no level of its own follows the Essentials default in every Space); a tab
  level and a folder level inside the Space beat the Space level; the Space level beats the
  notification-site doze (D5 (a)); the source label is "Work Space".
- Simulated clock: Sleep Space now unloads Unload tabs, freezes and compresses Freeze and Doze tabs,
  skips Always-awake and kept-awake tabs, and sleeps a kept-awake tab 15 s after its reason ends.
- Wake Space thaws Doze tabs only; no reloads (counted).
- Entering an asleep Space wakes it; the current Space can't be slept (`sleepSpace` returns false).
- `away_spaces_unload_after`: default `"1h"` when the key is missing; with `"1h"`, an Unload-after-2h
  tab in a Space left 1 h ago unloads, and a Freeze tab, a Doze tab and an Essential don't; `"never"`
  turns it off; `"45m"` works though the dropdown doesn't offer it. A matching `away_unload_after`
  rule beats the config value (the resolver takes it from `RuleEffect` once Step E lands; until then
  the field is plumbed and unset).
- `session.json` round-trips `asleep`; an older build loads the file (fixture).
- All AGENTS.md §4 checks pass.

### Step C: Automation Space fast path and wake-before-command

Requires Step A on `main`.

**Files:** `shell/src/automation/AgentBridgeService.{h,cpp}` (`ensureAwakeForAgent(tabId, budget)`
used by every live-tab handler; `woke` and `wake_ms` in responses; a "done" signal to lifecycle when
the idle timer fires; `sleep-space` / `wake-space` handlers); `shell/src/automation/AuthReadService.cpp`
(emit read start and finish for the Automation clock; no change to per-read views);
`TabLifecycleManager` (no grace and an early compress for agent tabs in the Automation Space;
`keep_frozen_for` timer from "assistant done"; Automation asleep = all unloaded and idle); `RavelConfig`
and `config.rs` (`[lifecycle.automation] keep_frozen_for`); `crates/ravel-ipc` (new command
envelopes); `crates/ravel-cli` (`sleep-space`, `wake-space`, `--json` fields, `ravel status` Spaces block);
the MCP tool list; `crates/raveld` (forward the new commands if it proxies live-shell commands).

**Done when:**
- Fake clock: after the last command plus 30 s, agent tabs are frozen; after `keep_frozen_for` more
  (default `"2m"`, D3 (a)), unloaded; `"0"` unloads at once; `"never"` never unloads.
- Every live-tab command on an unloaded tab succeeds and returns `"woke": "reloaded"`; on a frozen tab,
  `"thawed"`; a command arriving during a discard waits, then succeeds (unit test with a fake view).
- `sleep-space` refuses the active Space and non-Full-Control Spaces with the right reasons.
- The bwrap measurement (§8 A) meets the targets: +3 min → baseline processes, ≤ +15 MB private,
  0 ticks / 60 s.
- New headless self-test `--verify-space-sleep` (offscreen, local fixtures, no network): open 3 agent
  tabs, wait past the timers with a test-shortened clock, assert unloaded, send `read --tab`, assert
  success and `woke`. Added to AGENTS.md §4.

### Step D: UI (Space menu, dots, Performance cards, Automation line)

**Files:** `shell/qml/components/SpaceSwitcher.qml` (right-click opens the menu; asleep α; tooltip
copy; Automation tooltip states), `BottomStrip.qml` (the editor opens from "Edit Space…"), the Step 4
`SleepMenu.js` (a `header` and `caption` parameter; the Automation variant links to Settings),
`PopoverCard.qml` (nothing new expected), `SettingsPerformance.qml` (Spaces and Automation Space cards,
Tabs-table Space headers), `SettingsAutomation.qml` (status line), `TabHoverPopover.qml` (the "Space is
asleep" and "Messages paused…" meter text), `Theme.qml` (`spaceDotAsleep: inkA(0.16)`), and the
`--verify-sleep-ui` self-test from Step 4, extended.

**Done when:**
- `--verify-sleep-ui` covers: the Space menu rows and checks for an awake Space, an asleep Space, the
  current Space (no Sleep Space now) and the Automation Space; the "Tabs in this Space" submenu shows
  "Essentials keep their own setting" and the Performance Spaces label shows the same hint; the
  "Spaces you're not in" dropdown shows 1 hour on a fresh profile and the "(from config.toml)" text for
  a value it doesn't offer; dot opacity per state; Performance rows
  match `spaceSleepSummary`.
- Nothing is sampled while neither the menu, the tooltip nor the Performance page is visible.
- Rendering budget: opening the Space menu stays under 2 ms of GUI-thread work per frame (RAV-4 §5.3).
- Screenshots match mockups 1–3 (manual review).

### Step E: rules keys and measurement script

**Files:** `shell/src/rules/RulesFile.{h,cpp}`, `crates/ravel-ipc/src/rules.rs`,
`tests/fixtures/rules/opened-by*.toml`, `away-unload-after*.toml` and their `.expected.json`
(`RuleEffect` gains `awayUnloadAfterMs`, with `"never"` as its own value); `TabManager` saves
`openedBy`; the Step B resolver reads `awayUnloadAfterMs`;
`docs/rules.md`; `scripts/bench/space_sleep.py` and a section in `docs/benchmarking.md`.

**Done when:**
- Both parsers match on the new fixtures, warnings included (bad duration; `away_unload_after` with
  `sleep = "freeze"`, `"doze"` or `"awake"` in the same rule);
- `ravel rules test <url> --space Work` shows the `away_unload_after` that applies and which rule set
  it; with no rule it shows `away_spaces_unload_after` "from config.toml" or "default"; `ravel rules test <url> --opened-by
  assistant` names the winning rule.
- `space_sleep.py` reproduces §2's run 2 and 3 numbers (±20% timing) on `main`, and the A targets on
  the RAV-54 build.

---

## 11. Decisions (answered by Erik, 2026-12-15)

All five are decided; the design above follows them.

| | Question | Decision |
|---|---|---|
| D1 | What does "Sleep Space now" do to its tabs? | **(a)** Everything hidden goes to its deepest state now, and **Doze tabs freeze too**: their messages pause until you go back or wake the Space. Always-awake tabs are left alone. The Space stays asleep until you return. (§3.2) |
| D2 | What happens to Spaces you're not in? | **Adjustable, default 1 hour.** After that long away, their "Unload after" tabs unload; Essentials, Freeze, Doze and Always-awake tabs are untouched and the dot doesn't change. Set in Settings → Performance (Never / 30 min / 1 h / 2 h / 4 h), in `config.toml` (`[lifecycle] away_spaces_unload_after`, any 1m–7d or `"never"`) and per Space, site or folder in `rules.toml` (`away_unload_after`, new). (§3.3, §5, §6) |
| D3 | The Automation Space after an assistant is done | **(a)** Freeze at once, **stay frozen 2 minutes**, then unload (`[lifecycle.automation] keep_frozen_for = "2m"`). (§3.4, §4.2) |
| D4 | Right-clicking a Space dot | **(a)** A small menu: Edit Space…, Sleep ›, Sleep Space now / Wake Space. (§7.1) |
| D5 | Where a Space's level sits | **(a)** Below folders, above "sites that send notifications doze" and the kind defaults, so the Space setting wins over the notification doze. (§3.1) |

**Erik's follow-up on D5: can I still override this for Essentials?** Yes, and nothing extra is
needed. Essentials belong to no Space, so a Space level never touches them in any Space. They follow
their own level: the Essentials default (Settings → Performance → Defaults → Essentials), the
"Sleep: all Essentials" group menu, or a per-tile **Sleep** menu. The UI says so where it matters:
the Space's "Tabs in this Space" submenu and the Performance → Spaces card both show **"Essentials keep
their own setting"**. Inside a Space, a tab's own level or its folder's level still beats the Space
level, so "Work: Freeze" with Gmail set to Doze keeps Gmail dozing.

**Also from Erik:** Step A (the Sandboxed-login fix, `PrivateSessionKeeper`) ships first (§10).

---

## 12. Risks

| Risk | Mitigation |
|---|---|
| **Signed-out Sandboxed reads** if every Sandboxed view closes (upstream `WeakPtr`). Not reproducible on pin 518646bc, where a private RequestServer keeps the session alive (§1), but nothing upstream promises that, so a pin bump could make it real. | Step A ships **first**, on its own branch, before Steps B and C (decided by Erik, §10). Its self-test is a merge gate. |
| Upstream changes `session_for_new_view` or private-session lifetime on a pin bump. | Kept in one file (`PrivateSessionKeeper`); the self-test catches it; it's public API. |
| A command on an unloaded tab exceeds an agent's own timeout (slow site). | `wake_ms` is reported; the 10 s wake budget is separate from the command timeout; the D3 default keeps follow-ups warm for 2 min. |
| Users don't notice that Sleep Space paused Discord (D1 (a)). | Tooltip and meter say "Messages paused while Work sleeps"; entering the Space wakes it; a tab or folder set to Doze is paused too, so the copy names the Space, not the tab. |
| A dimmed dot is too subtle, or too similar to "inactive". | α0.16 versus 0.35 is the same step RAV-48 uses for unloaded tabs (α0.55 versus 1). The tooltip always says "Asleep". Erik reviews mockup 2. |
| Changing right-click to a menu breaks muscle memory (D4). | "Edit Space…" is the first item and opens the same editor. |
| Downloads interrupted by freezing or unloading. | "Downloading" kept-awake reason until verified (§9). |
| Timing numbers in §2 are noisy (machine under load, loopback pages). | Memory numbers are stable. Timings are re-measured by `space_sleep.py` on a quiet machine (`--wait-idle`, RAV-52 gate) before Step C's Done-when is checked. |
| Frozen-state numbers weren't measured here (no freezer in bwrap). | Scenario B runs in a NixOS VM with a user systemd, never on Erik's session. |
| `asleep` state and away timers interact with PSI or the rules reload in unexpected ways. | One state machine in `TabLifecycleManager`; simulated-clock tests cover the combinations in §9. |
