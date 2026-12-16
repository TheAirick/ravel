# RAV-48 / RAV-56: cloud soak of Ravel's tab sleep (live run on the cloud builder)

**In short:**

- **Unloaded tabs reach the near-0 MB goal; frozen tabs do not yet.**
  - Unloaded tabs use exactly 0 MB in every steady sample of all three runs.
  - **A typical frozen tab still holds about 50–55 MB of private memory** after it is compressed:
    the median per tab is 53, 56 and 52 MB in the three runs, and in each run the middle half
    of single-renderer tabs falls within 42–99 MB. About 65 MB per renderer is charged outside the tab's own
    scope, so compressing the tab cannot reach it (bug 2).
  - Ad-heavy news tabs, which have 3–41 renderers each, stay at 0.1–2.6 GB while frozen (a median
    of about 1 GB) until their unload timer fires.
  - **Best case today: 4–15 MB.** Only a few tabs reach it (Hacker News, one probe page, once
    Ladybird's issues page): the ones whose memory happens to be charged to their own scope. That
    is where every frozen tab should land once bug 2 is fixed.
  - Doze tabs cost 13–106 MB (a median of about 42 MB).
- **Waking works.** 43 of 43 frozen-tab wakes thawed in under 50 ms (median 0.8 ms, max 46 ms),
  and 43 of 43 smart-resume checks put scroll and video back where they were, including after an
  unload.
- **Agent reads are clean.** 65 of 65 `ravel read` calls returned content and left nothing running.
- **No growth in the churn soak.** In part 2 (2.8 h after settling), the 95% upper bounds of the
  trends are −2.0 MB/h for the shell and +15.7 MB/h for the GPU process. These intervals allow for
  autocorrelation. The shell's open files follow its live processes. Unloading tabs pulls every
  trend down, so a leak smaller than that fall could hide inside it.
- **No crashes or hangs** with the open-files limit raised.
- **Two problems keep frozen tabs from the target, and the shell crashes at a normal desktop
  limit:**
  - Renderer memory allocated before a renderer joins its tab's scope stays charged to the shell,
    so compressing the tab cannot reach it. It costs about 65 MB per renderer: a typical frozen
    tab sits at 50–55 MB, GitHub at 132 MB, and news tabs at up to 2.6 GB (bug 2).
  - Stack Overflow, a Today tab set to unload after 5 min, never unloaded in any run and stayed
    frozen at 1.4–2.9 GB (bug 7).
  - At the usual desktop open-files limit of 1024, the shell crashes at about 32 tabs (bug 1).
- **Run B ran as 95 + 190 min instead of one 7-hour run.** The cloud builder is a Spot VM that
  Compute Engine stops 4 hours after every start.

Ten bugs are listed below for NullBee. The `report_bug` tool was not available in this session, so
they have not been filed. None is fixed on this branch.

| | Run A (1 h, all states) | Run B part 1 (churn) | Run B part 2 (churn) |
| --- | --- | --- | --- |
| Unloaded tab, private MB | **0.0** | **0.0** | **0.0** |
| **Frozen tab, typical**: private MB per tab after compression, median (middle half) | **53** (47–68) | **56** (42–99) | **52** (43–65) |
| Frozen news tab with 3–41 renderers, median (range) | 1017 (226–1991) | 1219 (133–2169) | 1009 (114–2622) |
| Frozen tab, best case (memory charged to its own scope) | 10–14 | 11–15 | 4.3–6 (Hacker News) |
| Doze tab, private MB | 13–48 | 42 (median) | 32–106 |
| Thaw < 50 ms | 6/6 (max 4.7 ms) | 10/10 (max 34 ms) | 27/27 (max 46 ms) |
| Smart resume ok | 6/6 | 10/10 | 27/27 |
| `ravel read` ok, leftovers | 10/10, 0 | 17/17, 0 | 38/38, 0 |
| Shell PSS trend after settling, ± 95% (upper bound) | +23 ± 19 MB/h over 0.7 h, too short to tell | −26 ± 53 MB/h (+26) | **−16 ± 14 MB/h (−2.0)** |
| GPU process PSS trend after settling, ± 95% (upper bound) | +22 ± 30 MB/h | −88 ± 124 MB/h (+36) | **−1.4 ± 17 MB/h (+15.7)** |
| Crashes / hangs | 0 / 0 | 0 / 0 (stopped with the VM) | 0 / 0 |
| Other workers' cloud-tests running | 81% of the time | 91% | 86% |

How the frozen rows are measured:

- They count owner tabs only (the tab whose scope holds the renderer), in samples from 3 min into
  each frozen spell onward, once Ravel has compressed the tab. The value is the median per tab.
- All per-tab numbers count only the processes in the tab's own scope. Per-tab state kept inside
  the shell (session, history, thumbnails) is not counted.
- The middle-half and news numbers were computed from each run's `tabs.csv.gz` for this summary.
  The run reports give the per-state tables.
- The ± values are 95% intervals that allow for autocorrelation (see "Leak verdict").

## How the soak runs

`scripts/soak/cloud-soak.sh --run A|B` does everything from this machine. The browser only ever runs on
the cloud builder (`runic-builder`), never on a desktop.

| | |
| --- | --- |
| Machine | `runic-builder`: AMD EPYC 7B13 (Zen 3, no AVX-512), 16 vCPUs, 32 GB RAM, 8 GB zram swap, no GPU, Debian 12, kernel 6.1. Other workers build there at the same time (load average 15–35 during the runs). |
| Build | `.#ravel` of `main` at `1a2fe34` (RAV-55 merge), built through `scripts/cloud-build.sh` (`/nix/store/3d0iidkjhcs5pcq4jbdpmv2mhavrlny5-ravel-0.1.0`). It stays in the VM's store. The soak takes the Ravel build lock only for that build. |
| Display | Headless weston 16 (`--backend=headless --renderer=pixman --shell=kiosk`, 1600×1000), from the Nix binary cache at the Ravel flake's nixpkgs. Ravel runs as a normal Wayland client (`QT_QPA_PLATFORM=wayland`). |
| Session | A throwaway HOME and XDG tree per run, the builder user's **real systemd user manager and D-Bus session bus**. Tab freezing uses the real backend: every tab's processes go into `app.slice/ravel-tab-<shell>-<tab>.scope`, frozen with `cgroup.freeze`, compressed with `memory.reclaim` into zram. |
| Process | The soak runs as a transient user service (`systemd-run --user`), at nice 10 with CPU and IO weight 50, so builds on the VM keep priority. One SSH session from this machine stays open for the whole run so the user manager keeps running, and a PID file in runic-cloud-build's active directory keeps the VM up. The VM is a Spot VM that Compute Engine stops 4 hours after each start, so `cloud-soak.sh` shortens a soak to end 25 min before that. |
| Side logs | Two read-only loggers at nice 19 run next to Run B: `vm-activity-logger.sh` (other workers' cloud-tests from the run lock in `/proc/locks`, VM CPU, load, PSI, free memory, every 30 s) and `memstat-logger.sh` (`memory.stat` of every tab scope, every 2 min). |
| Input | None. Tabs are opened and woken through the palette socket (`palette_exec tab:<id>`, the path a desktop launcher uses), and the agent path through the `ravel` CLI. No synthetic keyboard or mouse input anywhere. |

Two environment workarounds, both caused by bugs this soak found (below):

- **Qt Quick software backend** (`QT_QUICK_BACKEND=software`). The builder has no GPU and no EGL, and
  `ravel-shell` aborts at start there (bug 4). Tabs (Ladybird) render the same way either way; only
  the shell's own drawing and memory differ.
- **Open-files limit raised to 65536** (`LimitNOFILE=65536:1048576`). With the usual desktop soft
  limit of 1024 the shell runs out of file descriptors at about 25 tabs and crashes at about 32
  (bug 1). Dry run 4 ran at 1024 and crashed; Runs A and B use 65536 and record the shell's open
  files every 30 s.

### The profile

3 Spaces (Personal, Work, Research) and 40 tabs of real public sites (`scripts/soak/profile.py`):

- **Essentials (5):** Wikipedia, GitHub, Hacker News, Element (heavy JS chat app, set to Doze), a probe page.
- **Pinned and folders (17):** BBC News, a playing YouTube video, The Guardian, Wikipedia articles,
  a "Live" folder set to Doze (Wikimedia live edit stream, the Blitzortung live lightning map over
  WebSocket), GitHub issues, MDN, Rust/Python/kernel docs, arXiv, OpenStreetMap, Nature, LWN.
- **Today (18):** AP News, CNN Lite, old Reddit, a paused YouTube video, Excalidraw, TodoMVC (React),
  Photopea, GitHub Status (set to Always awake), The Verge, NPR, docs.rs, web.dev, Stack Overflow,
  Ars Technica, and the home tab (gnu.org, a site no other tab uses, so it never keeps another
  tab's renderer awake).
- **Four probe pages**, each on its own loopback address (127.0.0.2–.5, so each has its own
  renderer): a tall page with a 1-hour video that reports its own scroll position, video position
  and load count to the soak's HTTP server once a second. On its first load the page scrolls to a
  set place and seeks its video (playing, or paused at 421 s); on any later load (the reload after
  an unload) it does nothing itself, so where it ends up is what smart resume restored.
- No `rules.toml` (the rules file is not on `main` yet); per-tab and per-folder levels come from
  `session.json`, everything else from Settings → Performance defaults with shortened timers:

```toml
[lifecycle]
freeze_after = "1m"            # Doze/Freeze grace period (default 2m)
[lifecycle.essentials]
sleep = "freeze"
[lifecycle.pinned]             # pinned tabs and folders
sleep = "unload"
unload_after = "10m"           # default 2h
[lifecycle.today]
sleep = "unload"
unload_after = "5m"            # default 30m
```

Automation is on, with the Automation Space at `web = "public"` and the three user Spaces at
`trust = "full-control"` with their own sites in `allowed_domains` (so `ravel sleep-tab` and
`close-tab` work there). The config is checked with `raveld --check-config` before each run.

### What is measured, and how

Every 30 s (`samples.csv`, one row; `tabs.csv`, one row per tab):

- **Per-tab memory** comes from outside the browser. The soak reads `smaps_rollup` of every process
  in the tab's own cgroup scope and records private (`Private_Clean + Private_Dirty`), PSS and swapped
  (`SwapPss`, which here is zram). It also records the scope's `memory.current` and
  `memory.swap.current`. This is the same private-memory definition as Settings → Performance
  (design §2.8), but measured externally, so there is no `k(P)` split. Same-site tabs share one
  renderer, which lives in one of their scopes, and that tab carries the whole renderer. The others
  ("riders") show 0 processes and are counted separately in the tables.
- **State per tab:** Unloaded and Frozen come from the palette's badges, cross-checked with the
  scope's `cgroup.events` (`frozen 1`). Doze is a scope that is not frozen with `cpu.weight` < 100
  (Doze sets 25). Active is the shown tab, and everything else is Awake.
- **Whole browser:** PSS, private and swapped of the shell and all its descendants. Also tracked:
  the shell, the GPU process, the network, image and media helpers, renderers outside any tab scope,
  CPU (% of one core), process and thread count, and the shell's open files by type. It also records
  where renderer memory is charged: the shell's own cgroup or the tab scopes.
- **Health:** whether the shell answers the palette socket (round-trip time), crash-like lines in
  its log, unexpected exits.

Actions (`events.jsonl`):

- **Wakes:** every 3.5 min (Run A) or 4 min (Run B) the soak wakes a tab in a chosen state through
  the palette socket, holds it for 12 s, and goes back to the home tab. For a frozen tab it measures
  the thaw time, from sending the command until the tab's scope reports `frozen 0`. For an unloaded
  tab it measures how long until a renderer is back in its scope. For probes it checks that scroll
  and video came back.
- **Agent reads:** every 5 min, `ravel --json read <public url> --space automation`. The soak records
  time, size, peak memory of the throwaway headless reader, and whether anything is left running 10 s
  later.
- **Run B only, churn** every ~3 min (randomised 0.6–1.4×): open a tab the way a launcher does
  (switch Space, open a history entry or a new tab), close one with `ravel close-tab`, put one to
  sleep with `ravel sleep-tab`, wake one, switch Space, open and close an agent tab in the
  Automation Space, or a burst of 4–8 fuzz-like calls (bogus and malformed palette ids, junk frames,
  a storm of 12 wakes, reads of `localhost` and `10.0.0.1` and an `open-tab ravel:` that must be
  refused, and more). Each
  fuzz call states what must happen, and any other outcome is logged.

## Run A: one hour, all states (unloaded tabs reach 0 MB, frozen tabs only in the best case)

Started 2026-12-16 03:58 VM time (UTC). It loaded all 40 tabs in 7 min (one by one, waiting for
enough free memory between them), then ran 50 min with wakes and agent reads, then 10 quiet
minutes with no actions (the green window in the chart). Data: `rav-48-cloud-soak/run-A/`
(`samples.csv`, `tabs.csv.gz`, `events.jsonl`, `report.md`, `charts/`).

![Tab memory by sleep state over time](rav-48-cloud-soak/run-A/charts/memory-by-state.png)

### Per-tab memory by state

These are owner tabs only: the tab whose scope holds the renderer. The window is the quiet last
10 minutes, and memory is private memory of the tab's own processes. By then most tabs had
reached their unload timers, so only six frozen owner tabs are left in this window, and the two
best cases are two of them. Across the whole run the typical frozen tab held 53 MB (the middle
half 47–68 MB; see the summary table).

| State | Tab-samples | Private MB (median) | Private MB (range) | Swapped to zram MB (median) | Processes |
| --- | ---: | ---: | --- | ---: | ---: |
| **Unloaded** | 584 | **0.0** | 0.0–0.0 | 0 | 0 |
| **Frozen**, renderer charged to its scope | 40 | **10–14** | 10.3 (probe), 13.7 (Hacker News) | 54–59 | 1 |
| Frozen, renderer charged elsewhere (bug 2) | 56 | 70–258 | playing-video probe 69.6 (got the spare renderer on reload), GitHub 131.8, Wikipedia 232–258 | 7–134 | 1 |
| Frozen, never unloaded (bug 7) | 20 | 1934 | Stack Overflow | 85 | 27 |
| **Doze** | 60 | 43.3 | 12.9 (Wikimedia stream) – 48.2 | 129 | 1–3 |
| Active (the home tab, gnu.org) | 20 | 89.5 | 89.5–89.6 | 0 | 1 |
| Awake (GitHub Status, set to Always awake) | 20 | 647.6 | 646–651 | 0 | 2 |

![Per-tab private memory by state](rav-48-cloud-soak/run-A/charts/per-tab-by-state.png)

The near-0 goal holds for unloaded tabs. Frozen tabs reach it only in the best case:

- **Unloaded is exactly 0 MB.** No process stays behind in any of 584 tab-samples, and no tab ever
  had processes for two samples in a row while it showed as unloaded. Reloading takes 58–70 ms until
  a renderer is back in the tab's scope. Outside the steady windows a tab sometimes showed
  processes in a single sample while it was marked unloaded: the sample fell between the unload
  and its processes exiting. Examples are the paused YouTube tab at 529 MB at 8 min in Run A, and
  223, 70, 369 and 275 MB once each in Run B.
- **A typical frozen tab stays at about 50 MB private** (arXiv 45, MDN 46, Python 47, Rust 50,
  Nature 50, LWN 53, OpenStreetMap 68, three of the four probe pages 59–67 MB). It sits there in
  the minutes between freezing and its unload timer. Almost none of it is charged to the tab's
  scope, so compression cannot reach it (bug 2).
- **A frozen tab whose memory is charged to its own scope drops to 10–14 MB private.** The rest
  (50–60 MB) is compressed in zram. What is left is not the scope's: the scope itself has under
  0.5 MB charged. Only the essential-scroll probe, Hacker News and Ladybird's issues page got
  there. This is the best case, and where every frozen tab should land once bug 2 is fixed.
- **Frozen tabs far above that** fall into two groups. The first is more of bug 2, with the
  renderer's memory charged to the shell instead of the tab:
  - GitHub 132 MB and Wikipedia 258 MB;
  - the news tabs, at 0.2–2 GB with one ~65 MB share per iframe renderer.

  The second group is Stack Overflow, which never unloaded (bug 7).
- **Doze** costs 13–48 MB, with most of the page in zram, as designed.
- **Compression is not free.** zram is VM-wide. In Run A it held up to 8.0 GB of pages (7.1 GB of
  them the browser's), which is its full 8 GB size, compressed 5.9× into 1.4 GB of RAM. In Run B it
  held 4.8× compressed. So a frozen tab's 50–60 MB in zram still costs about 10–12 MB of RAM.

### Whole browser

Over the soak phase, whole-browser PSS had a median of 5.4 GB and ended at 4.2 GB, with 40 tabs
open. Of those 4.2 GB:

- Stack Overflow is 1.96 GB and GitHub Status (always awake) is 0.68 GB.
- The shell is 280 MB, the GPU process 254 MB, the network helper about 190 MB and media helpers
  about 80 MB.

Without the Stack Overflow anomaly the whole browser would sit at about 2.2 GB with 40 tabs:

- about 0.7 GB for the Always-awake tab;
- about 0.8 GB for the shell, GPU process and helpers;
- about 0.4 GB of frozen memory that compression cannot reach (bug 2);
- the rest for the home tab and the Doze tabs.

The 23.6 GB peak is the load phase: every tab awake at once, and news sites with 25–33 iframe
renderers each (2.3–2.8 GB per news tab awake). The harness waited for 5 GB of free memory before
opening each tab. Even so, at 10 min, right after loading and with a cloud-test starting:

- the browser was at 11.9 GB PSS;
- zram was full;
- the VM's MemAvailable fell to **0.4 GB**.

That put the other workers' builds and tests at risk, not only the soak. The soak itself did not crash,
but it was too close. Since then the harness has these
guards:

- It waits for **10 GB** free before opening each tab.
- It pauses wakes, reads and churn while less than 10 GB is free, and logs this as
  `memory_guard_pause` / `memory_guard_resume`.
- `--load-limit N` opens only the first N tabs, for smaller runs.

![Leak watch](rav-48-cloud-soak/run-A/charts/leak-watch.png)

### Waking tabs and smart resume

All wakes went through the palette socket, the path a launcher uses, never synthetic input.

| | Result |
| --- | --- |
| Thaw time (command sent → scope reports `frozen 0`) | median **0.79 ms**, p95 3.84 ms, max **4.67 ms**; **6/6 under 50 ms** |
| Palette command round trip | 2.5–60 ms (median 6 ms) |
| Unloaded tab → renderer back in its scope | 58–70 ms |
| Resume checks on the probe pages | **6/6 ok** |

The resume checks covered four cases:

- A frozen tab kept its scroll position: 4321 → 4321, twice.
- Unloaded Today tabs got their scroll position back: 4321 → 4321.
- An unloaded paused video came back paused at 421.0 s with scroll at 2345, twice.
- An unloaded playing video came back at the exact position it was unloaded at: 645.07 s, scroll 1234.

After each reload the probe page does no positioning of its own, so these positions are what smart
resume restored. Whether a resumed video *keeps playing* is not checked: the harness only compares
positions.

![Thaw latency](rav-48-cloud-soak/run-A/charts/thaw-latency.png)

### Agent reads

`ravel --json read <url> --space automation` ran every 5 min against public pages: Wikipedia,
docs.kernel.org, kernel.org, LWN, Hacker News, rust-lang.org and MDN.

- **10 of 10 returned content**, with a median of 2.3 s (1.0–9.9 s).
- The headless reader peaked at 289–574 MB PSS while it worked.
- 10 s after every read, **0 reader processes and 0 Automation Space tabs were left**, so the
  Automation Space goes back to zero between reads.

### Crashes and hangs

None. The shell answered the palette socket in every sample (median 2 ms, max 7 ms). It logged no
crash lines and exited 0 on SIGTERM, and no tab scope was left behind. The one crash in this
investigation was in dry run 4, at the default open-files limit (bug 1).

## Run B: the churn soak, in two parts (leak check)

Run B was planned as one 7-hour run. It ran as two parts because the cloud builder is a **Spot VM
with a 4-hour maximum run duration**: Compute Engine stops it 4 hours after every start, whoever is
using it (`scheduling.maxRunDuration = 14400 s`, `instanceTerminationAction = STOP`). Part 1 started
2 h 24 min into the VM's 4 hours and was stopped with it at 06:43 UTC, 95 min in. The data up to the
last sample was on the VM's disk and was kept. Part 2 started on the restarted VM at 07:09 UTC, and
`cloud-soak.sh` now shortens a soak to end 25 min before the VM's stop. This report does not change
the VM's settings. A single 6–8 hour run needs that limit raised.

| | Part 1 (`run-B1/`) | Part 2 (`run-B2/`) |
| --- | --- | --- |
| Run time | 96 min (stopped by Compute Engine) | 196.5 min (190 min soak, ended normally) |
| Soak phase after loading the 40 tabs | 86 min | 190 min |
| Wakes (palette socket) | 28 (10 frozen, 13 unloaded, 4 doze) | 58 (27 frozen, 22 unloaded, 8 doze) |
| Agent reads | 17, all ok | 38, all ok |
| Churn actions | 15 | 44 |
| Fuzz-like calls | 22, 0 unexpected | 45, 0 unexpected |
| Crashes, hangs, unresponsive shell | 0 | 0 |
| Shell at the end | stopped with the VM | running, SIGTERM exit 0, 0 tab scopes left |

The churn did less than intended, and the reasons are two of the bugs below:

- Every `ravel close-tab` was refused (5 + 18), because the tabs it picked were new-tab pages, which
  automation may not touch (bug 10).
- Every `ravel open-tab --space automation` failed with `space_not_found` (3 + 11), because the
  Automation Space never existed (bug 9).

What did happen was 7 new tabs opened the way a launcher does (the session grew from 40 to 44
tabs), 8 Space switches, 6 `ravel sleep-tab` calls (5 froze the tab, 1 was refused because the tab
is an Essential, as designed), 86 wakes and 55 agent reads. The fuzz-like calls included bogus,
huge, malformed and control-character tab ids, unknown prefixes, junk frames on the palette socket,
a storm of 12 wakes at once, and reads of `localhost` and `10.0.0.1` and an `open-tab ravel:` that
must be refused. Every one of them did what was expected.

![Run B part 2: tab memory by sleep state](rav-48-cloud-soak/run-B2/charts/memory-by-state.png)

### Leak verdict: no growth found

The check is the least-squares slope of each process's PSS once the soak has settled, from 20 min
into the soak to the end, so that the tabs opened in the load phase have frozen, compressed and
unloaded. Samples 30 s apart are strongly correlated, so a plain least-squares interval would be
5–7 times too narrow. `report.py` therefore widens it:

- It treats the residuals as AR(1), so the effective number of samples is n_eff = n·(1 − r₁)/(1 + r₁),
  where r₁ is their lag-1 autocorrelation.
- It scales the standard error to match and uses Student's t with n_eff − 2 degrees of freedom.

The ± is that 95% interval. The upper bound is the largest growth per hour the data still allows.

| Process | Part 1 (1.1 h settled) | Part 2 (2.8 h settled) | Part 2 upper bound | Part 2 start → end |
| --- | ---: | ---: | ---: | --- |
| **Shell** (`ravel-shell`) PSS | −26 ± 53 MB/h | **−16 ± 14 MB/h** | **−2.0 MB/h** | 421 → 332 MB |
| **GPU process** PSS | −88 ± 124 MB/h | **−1.4 ± 17 MB/h** | **+15.7 MB/h** | 314 → 280 MB |
| Network helper PSS | −151 ± 387 MB/h | −68 ± 37 MB/h | −31 MB/h | 356 → 170 MB |
| Media helpers PSS | −185 ± 286 MB/h | −88 ± 58 MB/h | −30 MB/h | 390 → 199 MB |
| Shell open files | −25 ± 169 /h | −164 ± 65 /h | −99 /h | 888 → 584 |
| Threads, whole browser | −59 ± 305 /h | −429 ± 191 /h | −238 /h | 2022 → 1208 |
| Whole browser PSS | −1865 ± 2848 MB/h | −1146 ± 418 MB/h | −728 MB/h | 6964 → 3950 MB |

Nothing grows:

- **Part 2.** The shell falls by at least 2 MB/h, and the GPU process grows by at most 15.7 MB/h.
- **Part 1.** It is too short to say much on its own: its intervals are wide (n_eff 5–8).
- **Run A.** Its 0.7 h settled window shows the shell at +23 ± 19 MB/h (269 → 280 MB). That is
  too short and too close to loading to tell settling from growth, and part 2's 2.8 h do not show
  it.

There are two limits to this:

- Unloading tabs pulls every trend down, so a leak smaller than that fall could hide inside it.
  These numbers rule out a large leak, not a small one.
- Two sessions of 1.1 h and 2.8 h are not one 7-hour session, so a leak that only shows after many
  hours of one session is not ruled out.

The shell's open files, pipes, sockets, shared-memory files and pidfds all follow the number of live
processes and come back down when tabs unload, with no residue after 86 wakes, 113 unloads and 67
fuzz calls.

![Run B part 2: leak watch](rav-48-cloud-soak/run-B2/charts/leak-watch.png)

### Sleep states in Run B

Run A's results held in both parts. Unloaded tabs stayed at 0 MB. Frozen tabs held about 50 MB
(single-renderer median 56 and 52 MB), with the best cases far lower and the news tabs far
higher. The steady-window medians below mix those groups.

| State (steady window) | Part 1: private MB per tab, median | Part 2: private MB per tab, median | Notes |
| --- | ---: | ---: | --- |
| Unloaded | **0.0** (1023 tab-samples) | **0.0** (2524 tab-samples) | 0.0 in every steady sample of both parts |
| Frozen | 189.6 | 51.6 | Part 2's frozen tabs at the end: Hacker News **4.3 MB**, essential-scroll probe 34 MB, "Linux kernel" (the Wikipedia renderer) 66 MB, GitHub 131 MB (bug 2), Stack Overflow 1443 MB (bug 7) |
| Doze | 41.7 | 40.4 | 32–106 MB, with 69–140 MB in zram |
| Active / home tab | 86.7 | 116.8 | |
| Awake (GitHub Status, always awake) | 342 | 589 | |

**Thaw:** 37 frozen tabs were woken across both parts, and **37 of 37 thawed in under 50 ms**
(part 2: median 0.79 ms, p95 16.9 ms, max 45.85 ms). The slow ones have two different causes:

- **The tab's size.** The slowest, 45.85 ms, was Stack Overflow: 27 processes, on an almost idle
  VM (load 0.4). Thawing a cgroup waits for every task in it.
- **CPU contention.** A one-renderer probe took 20.6 ms while the VM was at load 25 with 78% CPU
  PSI during a cloud-test build. In part 1, OpenStreetMap took 34 ms and the paused-video probe 30
  ms, both during cloud-tests.

A single-renderer tab on a quiet machine thaws in under 1 ms. Waking an unloaded tab put a renderer
back in its scope after 58–134 ms.

**Smart resume:** 37 of 37 probe checks were ok (10 in part 1, 27 in part 2). That covers 18 wakes
from unloaded and 19 from frozen, with scroll positions, a paused video at 421.0 s, and a playing
video back at the second it was unloaded at.

**Agent reads:** 55 of 55 ok, median 2.1–2.6 s. Every time, 0 reader processes and 0 Automation
Space tabs were left 10 s later.

**Stack Overflow never unloaded in any run (bug 7):** in part 1 it froze at 10 min and was still
frozen at 1.9–2.9 GB at 96 min. In part 2 it froze at 7.5 min and was still loaded at 196.5 min
(1.4–1.8 GB, 27 processes). It was woken 9 times in part 2 and froze again each time, but never
unloaded, although its timer is 5 min.

## Sharing the VM with other workers

The soak ran next to everyone else's work, at nice 10 with CPU weight 50. Run A shared the VM with
4 cloud-tests, part 1 with 11 and part 2 with 16, covering **81%, 91% and 86%** of their soak phases.
There were also other workers' builds and a chaos run. The windows come from the cloud-test run
directories for Run A (`run-A/other-tests.csv`) and from a read-only logger of the cloud-test run
lock, every 30 s, for Run B (`activity.csv`, `scripts/soak/vm-activity-logger.sh`). Each run's
`charts/vm-sharing.png` puts them next to VM load, memory, PSI and response times, and its
`report.md` has the full table. "Without a cloud-test" there only means that no cloud-test held
the run lock: other workers' builds and chaos runs may still have been running, so it is not an
idle VM.

![Run B part 2 next to other workers' cloud-tests](rav-48-cloud-soak/run-B2/charts/vm-sharing.png)

- **Memory jumps:**
  - Run A had 10 whole-browser PSS changes of more than 400 MB between two samples, part 1 had
    21 and part 2 had 23. Most fell inside a cloud-test window, simply because cloud-tests were
    running most of the time.
  - Every one lines up with the soak's own timeline: tabs freezing and being compressed, tabs
    reaching their unload timers, a wake, or the 12-wake fuzz storm (+2.2 GB in part 1). The
    report lists the tab state changes in the same 30 s for each.
  - Four fall within half a minute of a cloud-test starting or ending, and each has a cause on
    the soak's side. Run A at 8 min and part 1 at 11.5 min are tabs reaching their timers after
    the load phase. Part 1 at 66 min is the wake storm. Part 2 at 19.5 min is a fuzz call waking
    AP News.
- **PSI discards:**
  - Ravel made 0 memory-pressure unloads in all three runs. Every unload was a sleep timer, a
    `ravel sleep-tab`, or a close. The count comes from the shell's `memory pressure (…) unloading
    idle tab` log lines. Each run keeps just those lines in `psi-discards.txt`, which is empty in all
    three runs. The full shell logs are not committed because they hold third-party ad and cookie
    IDs.
  - The closest call was Run A at about 10 min. VM MemAvailable fell to about 0.4 GB, with zram
    full. That was mostly the soak's own doing: the browser was at 11.9 GB PSS right after loading
    40 tabs, and a cloud-test was starting. The soak was a risk to the other workers there, which
    is why the harness now keeps 10 GB free (see Run A, "Whole browser").
  - Even then Ravel could not have unloaded anything. Memory-pressure unloads skip any tab the user
    saw in the last 10 minutes (`kMinPsiHiddenMs`), and the harness had just shown every tab. That
    is by design, but it means a burst of tab opening is exactly when the pressure safety net
    cannot help.
- **Slowdowns:**
  - Shell response times stayed at 1–2 ms median and 2.2–3.3 ms p95, with or without a cloud-test
    (with the caveat above).
  - Agent reads were no slower.
  - The only visible effect is on thaw time under heavy CPU contention (20–34 ms instead of under
    1 ms, above), still under 50 ms.
  - The browser's own CPU use was about 1% of one core either way.

## Bugs found

The NullBee `report_bug` tool was not available in this session, so the bugs are listed here for
filing. None is fixed on this branch.

### 1. The shell runs out of file descriptors at about 25 tabs and crashes at about 32 (high)

`ravel-shell` never raises its soft `RLIMIT_NOFILE`. Under systemd (user services, and so most
desktop sessions) the soft limit is 1024 (`DefaultLimitNOFILE=1024:524288`). The shell holds about 8 open
files per browser process (pipes and sockets to every renderer and helper, shared-memory files
shown as `(deleted)`, and pidfds for the freezer), and a news tab brings 25–33 renderers for its
iframes. In dry run 4 (limit 1024):

- at about 25 tabs: `Could not prepare ladybird-image crash reporting: Too many open files`; images
  stop decoding (`Failed to connect to an image decoder`);
- at about 28: new tabs cannot get a renderer (`Unable to obtain a page to populate the navigation's
  document: socketpair: Too many open files`);
- at about 32: `failed to initialize Ladybird page view: fcntl`, **`failed to save session (failed to
  open temp session file: Too many open files)`**, then `UNEXPECTED ERROR: dup: Too many open files at
  …/WebContentServerEndpoint.cpp:16863` and the shell dies with signal 4 (SIGILL from the trap).

So a user with a normal-sized session loses the browser, and the session save just before the crash
fails too. Evidence: `docs/investigations/rav-48-cloud-soak/evidence/fd-exhaustion-crash.txt`.

Run A, with the limit at 65536, shows the size of it. With all 40 tabs loaded the shell held
**2355 open files** (1118 pipes, 576 sockets, 434 deleted shared-memory files, 188 pidfds) for 284
browser processes. That is more than twice the 1024 limit. Once most tabs were unloaded it fell
back to 557–874 (chart `run-A/charts/shell-fds.png`), so the count follows live processes and does
not leak (see Run B).

Fix: raise the soft limit to the hard limit at start-up (as Chromium and Firefox do), and look at
the per-tab count.

Fixed on `rav-48-soak-fixes` (RAV-56): the shell raises its soft limit to the hard limit at start.
Programs Ravel starts for the user (context actions, credential helpers, "open with", the restart
after an update) get the limit the user had back, so a raised limit never leaks into them: a
`QProcess` child modifier resets it before `exec`, and a `posix_spawn` child gets it set with
`prlimit` right after the spawn. Ladybird's own helpers keep the raised limit.

### 2. Frozen tabs keep memory that compression can never reach (high, blocks "near 0 MB")

cgroup v2 charges memory to the cgroup a process was in when it allocated it, and never moves the
charge (design §3.1, "where a tab's memory is charged"). Ravel moves a renderer into its tab's scope
only after it knows the tab's process set. Everything the renderer allocated before that stays
charged to the shell's own cgroup. That includes the warm-up of the spare renderer Ladybird keeps
ready, which is about 60–70 MB of JS realm, fonts and so on. `memory.reclaim` on the tab's scope
cannot reach it, so a frozen, compressed renderer bottoms out at about 45–70 MB private (a median of
52–56 MB per tab across the runs) instead of a few MB. This is the typical frozen tab today.

Run A measures this directly. For each frozen tab in the steady window, compare its processes'
private memory with what is charged to its scope (`memory.current`):

| Frozen tab | Private MB of its processes | Charged to its scope MB | Swapped (zram) MB |
| --- | ---: | ---: | ---: |
| Probe: essential scroll | 10.3 | 0.3 | 58.6 |
| Hacker News | 13.7 | 0.4 | 53.5 |
| Probe: playing video (before its unload) | 69.6 | 0.1 | 6.7 |
| GitHub: Ladybird | 131.8 | **0.0** | 133.5 |
| Wikipedia | 232–258 | 0–170 (see bug 6) | 74.2 |

Everything that *is* charged to a frozen scope compresses to under half a megabyte. Everything left
is memory charged somewhere else. The GitHub renderer has nothing at all charged to its scope, so
reclaim has no effect on it. Across the whole browser, the renderers' anonymous memory had a median
of 4463 MB, and only 887 MB of it was charged to tab scopes. The shell's own cgroup carried 4039 MB
of anonymous memory, against a shell PSS of about 270 MB. Run B shows the same: frozen GitHub
averaged 127 MB private over 389 samples, of which 14 MB was charged to its scope.

News sites make it much worse: every cross-site iframe gets its own renderer (25–33 on AP News,
NPR, The Guardian, The Verge, Stack Overflow), each with its own ~65 MB out of reach.
Options: start renderers (including the spare) inside a holding scope that Ravel also reclaims; or
have the renderer page itself out (`MADV_PAGEOUT` on its own heap) just before it is frozen, which
needs no capability. `process_madvise` from the shell needs `CAP_SYS_NICE`, as the design notes.

### 3. Media helper processes are never put in their tab's scope (medium)

Every `.ladybird-media` process (video/audio decoding for a page; 80–100 MB each) stayed in the
shell's own cgroup for the whole run (8–31 media processes, and in every soak sample of all three runs, 654 samples, all of them were outside any tab scope). So a frozen YouTube or video tab's decoder is
neither frozen nor compressed with it. The design (§2.8, §3.1) says per-renderer helpers belong in
the tab's set.

### 4. `ravel-shell` aborts at start on a machine without EGL (medium)

With no GPU driver (a VM, a remote session, a broken Mesa install) Qt Quick's OpenGL RHI fails and
Qt aborts: `qt.qpa.wayland: EGL not available … Failed to initialize graphics backend for OpenGL`,
then SIGABRT. Ravel should fall back to the software backend (`QQuickWindow::setGraphicsApi
(QSGRendererInterface::Software)`) when no GL context can be created, instead of a crash with no
window. Workaround in this soak: `QT_QUICK_BACKEND=software`.

### 5. `ravel` exits 0 when a request is denied (low)

`ravel sleep-tab`, `close-tab`, `open-tab` and the other policy-gated commands print `denied: …`
(or `"status": "denied"` with `--json`) and still exit 0 (`crates/ravel-cli/src/lib.rs`, the
`*Response::denied(…)` paths return `Ok`). A script can't tell a refusal from success without parsing
the output.

### 6. Memory already in use drifts into a frozen tab's scope (low, an observation)

The same thing happened in both runs. In Run A, Wikipedia (an Essential, Freeze) was compressed at
56 min, which brought the memory charged to its scope from 27 MB to 0. Over the next 9 minutes,
still frozen and never woken, the charge climbed back to 170 MB. In Run B it went from 0 to 211 MB
between 52 and 66 min.

The side log (`memstat.log`, every 2 min) shows it is all `anon`. There are no socket buffers,
`shmem` or kernel memory, the scope holds one process the whole time, and the cgroup reports
`frozen 1` throughout. The renderer's own private memory stays about flat (266–290 MB in Run B,
232–258 MB in Run A). So this is not new memory and not a leak. Memory the renderer already had,
charged to the shell's cgroup or to a cgroup that has since gone, gets charged to the tab's scope
later. The likeliest cause is the kernel's rules for pages brought back from swap.

It matters in two ways:

- `memory.current` of a tab scope is not a reliable "cost of this tab". Settings → Performance
  correctly uses private memory instead.
- Ravel compresses a frozen tab only once, 5 min after it froze. Memory that drifts into the scope
  afterwards stays uncompressed, so a periodic re-compress of long-frozen tabs would reach it.

### 7. Stack Overflow, a Today tab set to unload after 5 min, never unloaded (medium, needs a look)

It reproduces in every run:

- **Run A:** it froze at 7.5 min and stayed frozen until the end (66.5 min) at **1.9 GB private
  with 27 processes**. It was not woken in that time.
- **Run B part 1:** it froze at 10 min and was still frozen at 96 min, at 1.9–2.9 GB.
- **Run B part 2:** it froze at 7.5 min and was still loaded at 196.5 min, at 1.4–1.8 GB. It was
  woken 9 times and froze again after each wake.

The other Today tabs unloaded on time.

Ravel does not expose why a tab is not discarded, so the reason is not visible from outside. The
likeliest cause is one of the discard blockers in `shell/src/lifecycle/DiscardBlockers.h`:

- `Loading`, if the page, with 27 iframe renderers, never counts as finished loading. Being awake
  for about a minute at each of the 9 wakes in part 2 makes this less likely, unless its ad
  iframes keep it loading even then.
- `ChangedTitleWhileHidden`.
- `StateNotKept`.

A sleep timer that is not re-armed after a freeze is also possible. None of these is confirmed.

That one tab was 46% of the whole browser's memory at the end of Run A. A "why is this tab still
loaded" line in the hover meter or `ravel status` would make this findable.

### 8. `ravel sleep-tab` says "frozen" for an Always-awake tab that stays awake (low)

Run B part 1 at 77 min: `ravel sleep-tab 28` on GitHub Status, whose level is Always awake, printed
`tab 28 -> frozen`. For the next 5 minutes the tab stayed awake in every sample: its cgroup was
never frozen, its 2 processes kept running, and the palette showed no Frozen badge.
`AgentBridgeService::handleSleepTab` calls `freezeTabNow()`, which only marks the tab as eligible
for freezing, and then reports whatever lifecycle state it reads straight away. Either Always awake
should win, with an answer that says so (`denied: always_awake`), or an explicit request should
freeze the tab. A success message for something that does not happen is the wrong outcome either way.

### 9. The Automation Space only exists if automation was switched on in Settings (low)

With `automation.enabled = true` and `[automation.spaces.automation]` set in `config.toml` from
the start, as the soak does and as anyone who edits the config file would, there is no Automation
Space. `ravel open-tab <url> --space automation` fails every time with `space_not_found` (3 of 3 in
Run B part 1, 11 of 11 in part 2), while `ravel read --space automation` works, because it uses its own headless engine.
In the shell, `TabManager::ensureAutomationSpace()` runs only on the off → on transition of the
Settings toggle (`syncAutomationSpaceState(createdOnEnableTransition=true)`), not at start-up when
the config already has it on. Creating it at start-up when it is enabled (or on the first
`open-tab --space automation`) would fix it.

### 10. Automation cannot close a new-tab page (low)

`ravel close-tab <id>` on a tab still showing the start page (`Ravel — Start`) is refused:
`denied: domain_not_allowed (Live tab automation requires a valid https:// URL …)`. All of the
soak's `close-tab` calls in Run B hit one (5 in part 1, 18 in part 2). Closing an empty internal page reveals nothing,
so `close-tab` could allow internal pages even when reading them is refused.

## Ideas (not bugs)

- **Content blocking for ad-heavy news sites.** AP News, NPR, The Guardian, The Verge and Stack
  Overflow each bring 25–33 iframe renderers and cost 2.3–2.8 GB while awake (the 18–24 GB peaks
  in the load phase). Blocking the ad and tracker iframes would cut both the awake cost and the
  number of processes to freeze and thaw.
- **"Why is this tab still loaded?"** Show the active discard blocker in the hover memory meter and
  `ravel status`. Bug 7 would have been a one-line answer.
- **Re-compress long-frozen tabs now and then** (bug 6). Ravel compresses once, 5 min after a freeze.
- **The memory-pressure safety net right after a burst of tab opening.** Pressure unloads skip tabs
  seen in the last 10 minutes, so after restoring or opening many tabs at once nothing qualifies,
  however short memory is (Run A at 10 min: 0.4 GB available). A shorter window for tabs that were
  only opened in the background might help.
- **A CLI or socket command to move a tab to another Space.** There is none, so the soak's churn
  could not do "move between Spaces".
- **Loopback addresses for live-tab automation.** Only `127.0.0.1` and `localhost` count as
  loopback (`http://` is allowed for them). The probe pages on 127.0.0.2–.5 had to be handled
  through the palette socket.
- **Long soaks on the cloud builder** need its 4-hour maximum run duration raised. That is a VM
  setting, and a cost decision, so this investigation left it alone.

## Data

Each run's directory has `samples.csv` (one row per 30 s), `tabs.csv.gz` (one row per tab per 30
s), `events.jsonl` (wakes, reads, churn, fuzz, problems),
`probes.jsonl.gz` (what the probe pages reported every second), `profile.json`, `report.md` (all
tables), `stats.json` and `charts/`. Run B adds `activity.csv` (other workers' cloud-tests, VM
load, PSI) and `memstat.log.gz` (cgroup memory counters of the frozen tab scopes every 2 min).
`run-A/other-tests.csv` has the cloud-test windows of Run A, from their run directories. Each run's
`psi-discards.txt` holds the shell's memory-pressure unload lines, and is empty in all three.
`evidence/fd-exhaustion-crash.txt` is the shell log of the crash in bug 1.

| Run | Directory | Charts |
| --- | --- | --- |
| A | [`run-A/`](rav-48-cloud-soak/run-A/report.md) | memory-by-state, per-tab-by-state, leak-watch, shell-fds, cpu-procs, thaw-latency, vm-sharing |
| B part 1 | [`run-B1/`](rav-48-cloud-soak/run-B1/report.md) | the same |
| B part 2 | [`run-B2/`](rav-48-cloud-soak/run-B2/report.md) | the same |

## Reproduce

```sh
scripts/soak/cloud-soak.sh --run A                 # 1 hour (about 70 min with opening the tabs)
scripts/soak/cloud-soak.sh --run B                 # 7 hours with churn
scripts/soak/cloud-soak.sh --run A --nofile 1024   # the desktop default: shows bug 1
scripts/soak/cloud-soak.sh --attach <label>        # follow a running soak again
scripts/soak/cloud-soak.sh --fetch <label>         # copy a finished one back and chart it
scripts/soak/cloud-soak.sh --run A --minutes 6 --soak-args "--load-limit 6"   # a short check run
```

A soak that would outlast the VM's 4-hour run time is shortened to fit, with a message. `soak.py`
also gets an absolute deadline 25 min before the VM's stop (`--deadline-epoch`), so a slow load
phase cannot push it past that. If Compute Engine stops the VM during a run anyway, `cloud-soak.sh`
starts it again, keeps the data recorded up to the stop, and exits with 72.

The script keeps the soak alive and keeps the VM up for as long as it runs:

- It counts itself as a VM user first, before its build, so the "last one out stops the VM" of
  `scripts/cloud-build.sh` cannot stop the VM between the build and the soak.
- It holds one `ssh -N` session, which keeps the builder's systemd user manager running (the
  builder has no linger). If that session drops, it is opened again within about a second, well
  inside the user manager's 10 s stop delay.

**Ctrl-C ends the soak.** When the script stops, it closes that session and releases the VM, so
the user manager stops the soak, and the VM stops if nobody else is using it. `--attach` is for
following a run from a second terminal, or after a short loss of contact. `--fetch` collects
whatever a run recorded.

Both fixes were checked with 6-minute runs on the VM:

- The soak's VM-user file appeared a second before the build's, while the build waited for the
  lock.
- Killing the `ssh -N` session brought a new one up in 1.1 s, with the soak and both side loggers
  still running.
- The run ended with exit 0 and left no processes, tab scopes or PID files behind. The browser
  profile was removed from the VM after the fetch.

Results go to `docs/investigations/rav-48-cloud-soak/<label>/` by default. `scripts/soak/report.py
<dir>` re-makes the tables (`report.md`), `stats.json` and the charts from the CSVs (plain or gzipped), using matplotlib from the Ravel flake's nixpkgs.
