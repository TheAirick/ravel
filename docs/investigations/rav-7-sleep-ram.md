# RAV-7 investigation: why sleeping tabs don't reach ~0 MB RAM

NullBee: RAV-7 "Two-Stage Kernel Tab Freezing & PSI 0-RAM Discard" (bug 01a279b2).
Date: 2026-12-15. Investigation only: no product code changed, and all live checks were read-only
(`/proc/<pid>/status`, `/proc/<pid>/stat`, `/sys/fs/cgroup`, the user journal, and
`~/.local/state/ravel/session.json`). No live process or cgroup was signaled or written.

Live target: `ravel-shell` PID 3663167, started 03:23:46, measured 04:35–04:40 PST (about 1h12m up).
Ladybird pin: `518646bc` (local source `/nix/store/h0k8am6g…-source`, confirmed as the input of the
running `ladybird-0-unstable-2026-12-12` derivation).

---

## TL;DR

1. **Almost no tab is allowed to sleep.** By default (`exempt_pinned = true`), anything pinned,
   in Essentials, or **in a folder** is skipped by both stage 1 (freeze) and stage 2 (discard).
   In Erik's session, **17 of 19 tabs** fall in that group. Only Gemini (tab 86) and Kagi (tab 62)
   can sleep. Over the whole 72-minute run, the journal shows exactly **2** `ravel-tab-*` freeze
   scopes created, and **0** exist now. So stage 1 isn't "working". The tabs sit at 0% CPU only
   because they're hidden and quiet, and 5 hidden renderers are still burning CPU.
2. **The "1.6 GB of idle renderers" is mostly a measuring error.** Adding up RSS counts the same
   Ladybird `.so` pages in each of the 60 processes. At 04:35, 3.32 GB of the 4.86 GB total RSS was
   `RssFile`, while the *whole* login-session cgroup holds only **167 MB** of file pages. The 15 idle
   renderers hold **0–5 MB of private memory each** (about 50 MB total). The kernel has already moved
   the rest to zram (437 MB of swap). The real cost is in the **6 awake, exempt renderers**:
   about **1.07 GB private + 0.89 GB swap**.
3. **Most of the "15 idle renderers" aren't tabs.** Upstream Ladybird now puts cross-site iframes in
   their own processes, plus one spare renderer. One burst at 03:46:39–44 launched 7 renderers in
   5 seconds, each with ≤3 MB private memory and under 1.1 s of CPU. Ravel only tracks each tab's
   *main* renderer PID, so these processes are invisible to the sleep engine. They go away only
   when the tab that embeds them is discarded.
4. **Helper processes aren't leaked.** Audio, camera, media and video helpers belong to one
   renderer each. Network and image helpers belong to one site each. They exit as soon as their
   owner goes away (`ControlConnection::die → terminate_immediately`). Their private memory is tiny
   (8 audio helpers = 1.7 MB in total). They disappear by themselves once renderers are discarded.

**Biggest wins:** (1) let pinned, folder and Essentials tabs sleep (freeze, then discard; keep
Essentials freeze-only if wanted), and (2) proactively reclaim frozen tabs' memory into zram with
the cgroup's `memory.reclaim`. Fix (1) alone would have freed about **0.95 GB private RAM, about
1.4 GB of swap, 47 of 60 processes and most of the ~10% background CPU** in this session.

---

## 1. How the pipeline works today

| Piece | Where | What it does |
|---|---|---|
| Sweep timer | `shell/src/lifecycle/TabLifecycleManager.cpp:22-26`, `.h:46` (`kSweepIntervalMs = 15000`) | Every 15 s, runs `runLifecycleSweepNow()` |
| Sweep | `TabLifecycleManager.cpp:441-486` | For each loaded, non-internal tab: idle ≥ `discard_after` and not exempt → discard (`:463`); idle ≥ `freeze_after`, state is Awake and not exempt → mark freeze-eligible (`:469-479`) |
| Exemptions | `TabLifecycleManager.cpp:298-332` | Never sleep: active tab, active split, PiP, internal pages, agent-active/busy. With `exempt_pinned`: **pinned, Essentials, and any tab with a `groupId` (folder)** (`:320-321`). With `exempt_audio`: audible or playing tabs |
| Stage 1 freeze | `shell/src/lifecycle/CgroupFreezer.cpp:524-554, 639-711` | Moves the tab's **main** renderer PID into `ravel-tab-<shell>-<pid>.scope` with systemd-user `StartTransientUnit` (Delegate=yes), then writes `1` to `cgroup.freeze`. PIDs are refcounted per tab (`:327-409`) |
| Which PID | `shell/src/engine/RavelWebViewItem.cpp:3973-3985` | `m_pageView->web_content_pid()` = `page().client().pid()`, only the top-level renderer. Cross-site iframe renderers and helpers are never frozen |
| Stage 2 discard | `TabLifecycleManager.cpp:539-584` → `shell/src/model/TabManager.cpp:2823-2873` | Thaws, takes a ≤250 ms snapshot, sets `isLoaded=false`, then `webView->setDeferredLoad(true)` (`TabManager.cpp:2857`) |
| Teardown | `RavelWebViewItem.cpp:837-848` → `unloadPageView()` `:909-990` | `m_pageView.clear()` (`:983`) destroys the `ViewImplementation`. Upstream `~ViewImplementation` (`LibWebView/ViewImplementation.cpp:156-224`) calls `close_page_of_closed_tab`, then `close_server_if_unused` (`WebContentClient.cpp:560-582, 690-730`), which **ends the renderer** unless another tab's page, a shared worker or a service worker still uses it. The QML `RavelWebViewItem` stays as an empty shell (`WebCanvasFrame.qml:677`, `everLoaded`), and the renderer is really gone |
| PSI discard | `shell/src/lifecycle/PsiMemoryMonitor.cpp:122-170`, `TabLifecycleManager.cpp:488-537` | System-wide `/proc/pressure/memory` trigger, `some 100ms / 1s` (2 s window when unprivileged), 5 s cooldown. Discards one non-exempt tab per trigger. It prefers frozen tabs; awake tabs need ≥10 s idle (`.h:47`) |

**Defaults** (`shell/src/config/RavelConfig.h:535-540`, `crates/ravel-ipc/src/config.rs:1375-1384`):
`enabled=true, freeze_after="2m", discard_after="30m", psi_discard=true, psi_level="some",
psi_stall_ms=100, exempt_pinned=true, exempt_audio=true`.

**Erik's `~/.config/ravel/config.toml`** has no `[lifecycle]` section, so all defaults apply.

**Q2, does discard run without memory pressure?** Yes. The 30-minute idle discard runs from the
sweep regardless of PSI (`:463`). PSI only adds extra discards under pressure. Both paths use the
same exemption check, so neither touches pinned, folder or Essentials tabs.

## 2. Root causes, with evidence

### RC1 (main cause): the exemptions cover 17 of 19 tabs

`session.json` (saved 04:33):

| Tabs | Kind | Exempt via |
|---|---|---|
| 2 (YouTube, the active tab), 82 (Discord), 13 (NullBee), 32 (Gmail) | Essentials | `isEssential` |
| 4, 5, 76, 77, 78, 80 (Reddit, X, GitHub, …) | pinned, `group-1` | `isPinned`, `groupId` |
| 10, 88, 89 (Amazon, Best Buy, Walmart) | pinned, `group-4` "Shopping" | `isPinned`, `groupId` |
| 27, 29, 30 (YouTube ×3) | pinned, `group-2` | `isPinned`, `groupId` |
| 39 (Wikipedia, Automation Space) | pinned, `group-3` | `isPinned`, `groupId` |
| **86 (Gemini), 62 (Kagi)** | plain tabs | **eligible** |

Live cgroup check: every one of the 60 children sits in `/user.slice/user-1000.slice/session-2.scope`.
`find /sys/fs/cgroup -name 'ravel-tab-*'` finds nothing. The user journal shows only two freezes for
this shell: `ravel-tab-3663167-3680299.scope` at 03:40:17 and `ravel-tab-3663167-3685123.scope` at
03:48:17. Both started cleanly, which shows the systemd scope mechanism works on this machine, even
for PIDs that start in the root-owned login-session scope. Neither PID is alive now. That fits the
two eligible tabs being frozen and then discarded after 30 minutes. So the engine works; the policy
just never lets it run.

CPU impact (10-second sample at 04:38): five hidden, exempt renderers used 2.3%, 1.2%, 0.8% and
0.6% CPU, plus media helpers. The renderers with the most CPU since launch are 143 s, 51 s, 43 s,
19 s, 16 s and 14 s. Only one tab is visible.

### RC2: freezing saves no memory, and discarding is slow and blocked

Stage 1 only stops CPU. Pages stay in memory. The only memory win is stage 2, which waits 30 minutes
and is blocked by RC1. Nothing in Ravel trims a frozen tab's memory.

### RC3: RSS overstates memory 2–3×, and "idle renderer" ≠ "sleeping tab"

From `/proc/<pid>/status` at about 04:35 (MB):

| Process | n | RSS | private anon | file (shared libs) | shmem | swap (zram) |
|---|---:|---:|---:|---:|---:|---:|
| `ladybird-render` (WebContent) | 21 | 3204 | 1154 | 2047 | 3 | 1265 |
| `ladybird-video` | 4 | 374 | 11 | 306 | 57 | 101 |
| `ladybird-gpu` | 1 | 265 | 46 | 121 | 98 | 146 |
| `ravel-shell` | 1 | 248 | 63 | 158 | 26 | 167 |
| `ladybird-net` | 9 | 245 | 31 | 214 | 0 | 106 |
| `ladybird-media` | 4 | 151 | 28 | 113 | 11 | 119 |
| `ladybird-audio` | 8 | 130 | 2 | 128 | 0 | 19 |
| `ladybird-camera` | 5 | 108 | 3 | 105 | 0 | 17 |
| `ladybird-image` | 5 | 106 | 3 | 95 | 8 | 52 |
| `ladybird-webrtc` | 2 | 33 | 0 | 32 | 0 | 6 |
| **Total** | **60** | **4863** | **1339** | **3321** | **204** | **1997** |

- The `file` column is mostly the same mapped Ladybird libraries, counted once per process. All of
  `session-2.scope`, which also holds orca-ide, 1Password and Wine, has `file 166850560` and
  `file_mapped 152657920` in `memory.stat`. So the **3.3 GB of RssFile is at most about 0.17 GB of
  real RAM**. Four minutes later, after other workloads finished, total RSS was **2.70 GB**: the
  kernel had evicted about 2.1 GB of these clean, shared pages. Private anon and swap barely moved.
- **What Ravel really costs ≈ 1.34 GB private + ≤0.17 GB shared file + ~0.2 GB shmem (GPU frames,
  partly counted twice between gpu/shell/video) + 2.0 GB swapped into zram.** zram's measured ratio
  is 3.28:1 (`mm_stat`: 9.84 GB in, 3.00 GB stored), so the swap uses about 0.6 GB of RAM. Total:
  about **2.3 GB of physical RAM, not 5.3 GB.**
- Idle vs active renderers (04:39): the 15 idle ones total **50 MB private, 437 MB swap**. The 6
  awake ones (3663346, 3685140, 3697817, 3692371, 3693238, 3681751) total **1074 MB private,
  886 MB swap**.

Matching renderers to tabs: `smaps_rollup` and `/proc/<pid>/fd` can't be read from the agent
sandbox, and the automation CLI lists no tabs for read-only Spaces, so the match comes from launch
times:

| Launched | Renderers (private MB) | Reading |
|---|---|---|
| 03:23:47 | 3663220 (1) | Spare or startup renderer (`Application::launch_spare_web_content_process`, `Application.cpp:2212`) |
| 03:23:51 | **3663346 (215)** + image, webrtc, media, audio, camera, video within 3 s | Active tab 2 (YouTube Essential), restored at launch |
| 03:35:39 | **3681751 (80)**, 3681770 (24), 3681812 (1) | One tab + 2 cross-site iframe renderers |
| 03:38:04 | 3684496 (5) | Small page or iframe |
| 03:38:41 | **3685140 (234)**, 3685230 (0) + media, video, audio, camera | A media-heavy tab + 1 iframe |
| 03:46:39–44 | **3692371 (193)** + **six** renderers at 0–3 MB | One site with many cross-site iframes (ads, embeds, auth) |
| 03:46:51 | **3693238 (107)**, 3693323 (0) | One tab + 1 iframe |
| 03:47:23 | 3694204 (3) | Small page or iframe |
| 03:48:16 | **3697817 (219)**, 3697761 (0), 3697762 (3) + media, video | A media tab + spare/iframe |

So about 7 tabs are really loaded; the other 12 were never restored (lazy restore works). Most of
the 14 small renderers are cross-site iframe processes or the spare. Ravel can't see them: it only
tracks `web_content_pid()`. Upstream says it plainly: *"A process may host pages of several tabs,
such as tabs of one origin, or the cross-site frames of one site in several tabs"*
(`ViewImplementation.cpp:864-865`).

### RC4 (risk that becomes real once RC1 is fixed): freezing works on one PID

`CgroupFreezer` refcounts only each tab's main PID. If a frozen tab's renderer also hosts a
cross-site iframe of the *visible* tab (for example, a hidden youtube.com tab's renderer that also
hosts a YouTube embed in the visible Reddit tab), that iframe freezes too. Hidden tabs' own iframe
and helper processes are also never frozen, so they keep using CPU. Today this almost never happens
because almost nothing freezes. It needs fixing together with RC1.

### RC5: PSI discard is too eager for a shared workstation

The trigger reads system-wide `/proc/pressure/memory`. On this machine, with parallel cargo and Nix
builds and agents, `some avg10` was 5.08 at 04:35 and zram held 10 GB. Each trigger discards one
tab, with a 5 s cooldown, and a frozen tab can be chosen after only 2 minutes hidden. Upstream uses
**10 minutes hidden** before any pressure discard (`TabDiscarder.cpp:18`) and reacts only to
`MemoryPressure::Critical`. Today this does little harm because only 2 tabs are eligible. Once RC1
is fixed, a build storm could unload every hidden tab in about a minute.

## 3. Helper processes (Q4)

| Helper | Scope | Code | Why there are N | Leaked? |
|---|---|---|---|---|
| `ladybird-net` (RequestServer) | 1 global + 1 per **top-level site** (`--cache-path …/RequestServer/Sites/<hash>`) | `RequestServerManager.cpp:155` | 9 = 1 global + 8 sites | No. Per-site, shared by all of that site's tabs |
| `ladybird-image` | per site or client | `ImageDecoderManager.cpp:42` | 5 | No |
| `ladybird-audio` | **per renderer** that touched audio (`WebContentClient::m_audio_server_client`, `WebContentClient.h:414`) | `HelperProcess.cpp:758-763`, `WebContentClient.cpp:1548` | 8 renderers used audio | No. `AudioServer/ControlConnection.cpp:22` exits when the owner's connection drops |
| `ladybird-camera` | per renderer (`WebContentClient.h:432`) | `HelperProcess.cpp:777-782`, `WebContentClient.cpp:1886` | 5 renderers asked about media devices | No, `CameraServer/ControlConnection.cpp:22` |
| `ladybird-media` + `ladybird-video` | 1 media server per renderer playing media, plus 1 video decoder each | `HelperProcess.cpp:832-858` (one VideoDecoderServer per MediaServer) | 4 media renderers | No. "A server exits once its last renderer has gone" |
| `ladybird-webrtc` | per renderer using WebRTC | `WebContentClient.cpp:2052` | 2 | No |
| `ladybird-gpu` | 1 global | | 1 | |

By the code, audio, camera, media and video helpers end when their renderer's `WebContentClient`
goes away. Live, every helper launch group lines up with a group of renderers that are still running
(see the launch-time table). Proving which helper belongs to which renderer would need the shell's
internal child map, which the sandbox can't read, but nothing suggests orphans.
**Discarding a tab reaps its helpers.** Their private cost is small:
audio 1.7 MB for 8, camera 2.1 MB for 5, net 25 MB for 9, media and video about 25 MB + 57 MB shmem.
Upstream offers no API to clean helpers up separately, and none is needed. Sharing one
audio/camera server across renderers would be an upstream design change with little to gain.

## 4. Reclaiming without killing the tab (Q5)

- Ravel can write to this. `/sys/kernel/cgroup/delegate` lists `memory.reclaim`, and under
  `user@1000.service` the user manager owns `memory.reclaim`, `memory.high` and `memory.swap.max`
  (`--w------- chi users memory.reclaim` on an app scope). The `ravel-tab-*` scopes are created there.
- `echo <bytes> > ravel-tab-…scope/memory.reclaim` on a frozen scope moves its private pages to
  zram right away. Frozen tasks don't need to run for that. This is better than `memory.high`,
  which keeps throttling and must be reset on thaw. `memory.reclaim` is one-shot and keeps no state.
- Evidence it helps: the kernel already does this slowly. Idle renderers here have 0–5 MB private
  and 11–82 MB swap each. Proactive reclaim gets the same result minutes after freezing, before
  pressure builds, and applies it to the heavy tabs too.
- Wake cost: thawing stays under 5 ms. Pages then come back from zram as the tab uses them (zstd here,
  roughly 0.5–1.5 GB/s per core). Expect about **50–300 ms of extra page-ins spread over the first
  seconds** for a 100–250 MB tab, against **1–3 s for a reload** after a discard. Rule: reclaim only
  frozen tabs that weren't woken in the last few minutes, to avoid thrashing back and forth.
- For the 6 awake renderers in this session: about 1.07 GB private → about 0.33 GB in zram, a net
  saving of about **0.7 GB** without reloading anything.

## 5. Ranked fix plan

| # | Fix | Expected saving (this session) | Risk | Size | Upstream? |
|---|---|---|---|---|---|
| 1 | **Let pinned, folder and Essentials tabs sleep.** Stop treating `groupId` as exempt; folders are just organization. Split `exempt_pinned` into two settings: pinned/Essentials **freeze** like other tabs, and **discard** after a longer, separate delay (for example `discard_pinned_after = "2h"`, or `never` for Essentials if Erik wants Discord/Gmail always warm). Change `TabLifecycleManager.cpp:320-321`, both config parsers, Settings UI and tests. | Freeze: ~10% → ~3% CPU now. Discard of everything hidden except YouTube: **~0.95 GB private, ~1.4 GB swap (~0.45 GB zram), ~38 MB page tables, 47 of 60 processes**. RSS sum ~4.9 GB → ~0.8–1.2 GB | Medium: Gmail/Discord lose live badges or notifications while discarded. Reduce this by keeping Essentials freeze-only and honoring upstream blockers (#3) | S | No |
| 2 | **Freeze the whole tab, not one PID** (fixes RC4; must ship with #1). Collect PIDs with `view.traversable().for_each_hosting_page(page → page.client().pid())` (public, `CanonicalTraversable.h:122`, `WebContentClient.h:257`). Refcount each PID across *all* tabs that host pages in it, and never freeze a PID that hosts part of a visible tab. Optionally move the tab's media and video helpers into the same scope. | CPU of iframe and helper processes in hidden tabs; prevents frozen iframes in the visible tab | Medium (more refcounting) | M | No (public API) |
| 3 | **Use upstream's discard signals** instead of guessing. Call `discard_blockers(Inactivity/MemoryPressure, now)` (`ViewImplementation.h:270`), which covers UserEdits, AwaitingPermissionPrompt, Capturing*, RecentlyPlayedAudio, Loading, ChangedTitleWhileHidden and MayShowNotifications. Prefer PSI victims with `discarding_ends_a_process()` (`:272`), since discarding a tab that shares its process frees nothing. Optionally use `keep_state_for_discarding()` for a better restore. | Avoids wasted discards and lost form input; makes #1 safe for Gmail/Discord | Low | M | No (public API) |
| 4 | **Proactive `memory.reclaim` on frozen scopes** (§4). About 60 s after a freeze, if the tab is still frozen and wasn't woken recently, write its `memory.current` to `memory.reclaim`. | ~0.7 GB net for the 6 heavy renderers, without reloading | Low–medium: 50–300 ms of page-ins on wake; needs a recently-woken guard | S–M | No |
| 5 | **Make PSI discard calmer** (RC5): require ≥10 min hidden for pressure discards (match upstream), raise the cooldown to about 30 s, and also require low `MemAvailable` or high `full` pressure, so other programs' builds don't empty Ravel. Optionally watch Ravel's own cgroup `memory.pressure`. | Prevents unwanted reloads once #1 lands | Low | S | No |
| 6 | **Shorter default `discard_after` for plain tabs** (30m → 15m) once #2–#3 are in. | Brings #1's savings 15 minutes sooner | Low | XS | No |
| 7 | **Report memory honestly.** Ravel (the parent process, which *can* read `smaps_rollup`) should show per-tab private memory + swap, or the scope's `memory.current`, in Settings → Performance and `ravel status`, and count iframe and spare renderers separately. The Hermes `ps` RSS sum overstates memory about 2×. | No RAM saved; stops false alarms | None | S | No |
| 8 | Share audio and camera servers across renderers, or start the camera helper only on real `getUserMedia`. | ~3–5 MB private, about 10 fewer processes | Upstream design change | L | **Yes** (not worth it) |

Recommended order: **#2 + #3 + #1 together** (one feature branch), then **#5**, then **#4**,
then #6 and #7. Nothing here needs a Ladybird fork. Everything uses public `LibWebView` API or
cgroup files Ravel already owns.

## 6. Side observations (not part of this fix; file as Backlog)

- The Rust `ravel` CLI that Hermes uses (`~/.cache/ravel/gc-roots/ravel/bin/ravel`) rejects the
  current `config.toml`: `unknown field 'reader'` (journal, 04:26:32 via Hermes). The CLI build is
  out of date with the config schema.
- `ravel tabs --space <id>` returns `[]` for the read-only Personal and Test Spaces, even though
  they have loaded tabs. That may be intended by the trust policy, but it leaves no read-only way
  to match tabs to PIDs for diagnostics.

## 7. How to reproduce these numbers (read-only)

```sh
P=$(pgrep -x ravel-shell)
for p in $(pgrep -P $P); do echo "$p $(cat /proc/$p/comm) $(cut -d: -f3 /proc/$p/cgroup)"; done   # cgroup per child
find /sys/fs/cgroup -name 'ravel-tab-*'                                                            # live freeze scopes
journalctl --user -o verbose | grep 'USER_UNIT=ravel-tab-'                                         # freezes ever made
grep -E 'RssAnon|RssFile|RssShmem|VmSwap' /proc/<pid>/status                                       # private vs shared
grep -E '^(anon|file|file_mapped) ' /sys/fs/cgroup/user.slice/user-1000.slice/session-2.scope/memory.stat
cat /sys/block/zram0/mm_stat                                                                       # zram ratio
```
