# RAV-63 tab showcase on the cloud machine, sites of 2026-12-16

The same 100 real sites went into Ravel, Chromium and Firefox in the same order, on the same machine. Each
browser used its own tab sleeping, then was left alone for 130 minutes. The method is in the
[folder README](../README.md). The tables are in [results.md](results.md). One image sums it all up:
[summary.png](summary.png).

**Where:** the shared cloud builder (runic-builder): 16-core AMD Zen 3, 32 GB of RAM, 8 GB of zram swap.
Every browser drew with software rendering in its own Xvfb. No GPU was used. Each run held the shared
Ravel build lock, so no other Ravel build or test ran during it. The load average in the idle-CPU windows
was at most 0.08, apart from Firefox's 1.8, which is Firefox's own CPU. This is a cloud result.
The run on Erik's PC (real hardware) is kept apart in [2026-12-17-local](../2026-12-17-local/README.md).

![Summary](summary.png)

## Each browser's tab sleeping

| Browser | Version | Tab-sleeping setting used | What it does |
| --- | --- | --- | --- |
| Ravel (default) | 0.1.0, commit a6adec2, Ladybird of 2026-12-16 | Defaults | A background tab is frozen after 2 min (no CPU, memory kept) and unloaded after 30 min (memory freed, reloads when you come back) |
| Ravel (most aggressive) | the same build | `freeze_after = "30s"`, and for today's tabs `sleep = "unload"`, `unload_after = "15m"` | Meant as freeze after 30 s, unload after 15 min. In the run, tabs were never frozen: they stayed awake until unloaded at 15 min (see below) |
| Chromium | 159.0.8154.58 (nixpkgs) | Memory Saver on, set to Maximum through Settings > Performance | Discards a tab after 2 h unused |
| Firefox | 162.0 (nixpkgs) | `browser.tabs.unloadOnLowMemory = true` (off by default on Linux) | Unloads tabs only when the system runs low on memory. Firefox has no timed tab sleeping |

**No content blockers or extensions in any browser.** Ravel: Ladybird's content blocker is off by
default and the throwaway profile never turned it on; sites themselves logged that they saw no ad blocker
("AdBlocker detected: false", `adBlock: false`), and video ads played. Chromium: the stock nixpkgs build, a
new empty profile and no extension flags. Firefox: the run recorded every active add-on. They were all
Mozilla's built-in system add-ons (form autofill, picture-in-picture, webcompat, new tab, add-on search
detection, the IP-protection activator), the default theme and the OpenH264 plugin. Firefox's built-in
tracking protection was at its default, Standard. That is a built-in default, not an add-on. In normal windows
it blocks known social trackers, cryptominers and fingerprinters but not ads.

## What was measured

All four runs finished cleanly. GB here means 1024³ bytes.

| | Ravel, default | Ravel, most aggressive | Chromium, Memory Saver Maximum | Firefox, unloading on |
| --- | --- | --- | --- | --- |
| Time to open the 100 sites | 68 min | 50 min | 14 min | 22 min |
| Peak memory (PSS) | 27.6 GB | 27.8 GB | 12.3 GB | 21.9 GB |
| Peak with swapped-out memory | **33.9 GB** (zram's 8 GB full) | 27.8 GB | 12.3 GB | 21.9 GB |
| Memory after 130 min alone (PSS + swapped) | 1.13 + 1.58 = **2.71 GB** | 2.69 + 0 = **2.69 GB** | 1.78 + 0 = **1.78 GB** | 21.64 + 0 = **21.6 GB** |
| Tabs after 130 min: awake / frozen / unloaded | 1 / 1 / 100 | 2 / 0 / 100 | 4 / 0 / 98 | 100 / 0 / 0 |
| Background CPU, last 5 idle min (% of one core) | **0.077%** | 0.138% | 0.231% | 144.6% |
| CPU used over the whole 130 idle min (core-minutes) | **0.6** | 1.2 | 27.5 | 194 |
| Wake: switch to first paint, median (slowest) | 247 ms (840) | 176 ms (800) | 89 ms (724) | 50 ms (63) |
| Wake: until the page settles, median | 489 ms | 460 ms | 93 ms | 50 ms |
| What the woken tabs were | 10 unloaded | 10 unloaded | mostly discarded (8 unknown, 2 awake) | 10 awake |
| Woken tabs back where left: yes / no / can't tell | 1 / 0 / 9 | 1 / 0 / 9 | 6 / 3 / 1 | 6 / 1 / 3 |
| Sites blank after opening | 2 | 1 | 2 | 1 |

Real hardware, kept apart (Erik's PC, 2026-12-17; see [its README](../2026-12-17-local/README.md)):
Ravel (default) got through only **35 of 100 sites** before the run's memory guard stopped it. It peaked at
13.6 GB PSS (17.0 GB with swapped-out memory), ended at 0.92 + 0.67 GB, used 0.074% CPU idle, and woke
tabs in 201 ms median. The Helium run on the same PC is **not comparable**: its built-in uBlock Origin
was on.

![Memory over time](memory-over-time.png)

Memory is PSS summed over every process of the browser. "Swapped" is SwapPss: memory the kernel moved into
zram. It is compressed but still there. Background CPU is the share of one core over the last 5 idle minutes.
Wake is the time from switching to a sleeping tab to its first painted frame.

## The honest reading

**Where Ravel wins: background CPU.** Once its tabs are asleep Ravel is close to silent: 0.077% of
one core in the last 5 minutes, a third of Chromium's 0.231%, and about 1/1900 of Firefox's 144.6%.
The bigger gap is the two hours before Chromium discards anything. There Chromium kept all 100 tabs
running at about 10% of a core (median), and Firefox, which never unloaded, about 140%, mostly in its
media decoding process. Ravel froze each tab 2 minutes after it was last shown. Over the whole idle
time Ravel used 0.6 core-minutes of CPU, Chromium 27.5 and Firefox 194. On a laptop that is the
difference that shows in battery life.

**Where Ravel wins: memory at rest against Firefox, and resident memory against Chromium.** After
130 minutes Ravel's processes held 1.13 GB of RAM, against Chromium's 1.78 GB and Firefox's 21.6 GB.

**Where Ravel loses: total memory at rest against Chromium.** Ravel also had 1.58 GB swapped out to
zram. That memory is compressed, but it still exists. Counted in, Ravel's total is 2.71 GB against
Chromium's 1.78 GB. The most aggressive setting ended at the same total (2.69 GB, nothing swapped).
That suggests about 2.7 GB is what Ravel's own processes (the shell, helpers and the last awake tabs)
cost, whether or not some of it sits in swap. Chromium keeps four tabs awake in less.

**Where Ravel loses badly: memory while the tabs are loaded.** Ravel peaked at 27.6 GB of RAM plus
8 GB in zram (zram was full), with about 32 tabs loaded at once. That is roughly 850 MB per loaded
tab, and 375 processes for those 32 tabs. Chromium held all 103 tabs awake in 12.3 GB (about
110 MB a tab) and 32 processes. Firefox held 100 in 21.9 GB. Up to 6.4 GB of Ravel's PSS was LazyFree
(memory the engine has given back but the kernel has not yet reclaimed), so even counting that out,
Ravel's peak was near twice Chromium's with a third of the tabs loaded. Freezing a tab stops its CPU,
but it keeps every byte until the tab is unloaded 30 minutes later. That is also why opening 100 sites
took Ravel 68 minutes: the harness waits whenever the machine falls below 8 GB available, and Ravel
kept it there. A real user with 16 GB would hit swap and Ravel's own memory-pressure unloading instead.

**Where Ravel loses: waking.** Every tab Ravel woke had been unloaded, so it reloaded from the network:
247 ms to first paint and 489 ms to settle (median). Chromium's discarded tabs came back in 89 ms and
settled in 93 ms (median), and Firefox's awake tabs in 50 ms. Ravel's slowest wake (840 ms) was about
as slow as Chromium's slowest (724 ms).

**"Back where you left it."** On the probe page, which reports itself the same way in every browser,
Ravel (both settings) brought back scroll position, video time and typed text after a full unload and
reload. In Chromium and Firefox the probe tab was still awake when it was woken, so it shows nothing
about their restore. On real sites Chromium lost the place on 3 of its 8 discarded woken tabs
(Wikipedia, GitHub, YouTube). Firefox lost the YouTube video position, and nothing else, since all its
tabs were awake. Ravel's real sites can't be read the same way (see below). Its screenshots after
waking matched the ones before at 0.79 to 0.98 in the default run (1.00 is identical), but the aggressive
run's Wikipedia came back at 0.34, most likely not at the place it was left.

**The most aggressive setting is not more aggressive on CPU.** With "sleep: unload" for today's tabs,
Ravel's tabs were never frozen. They stayed fully awake until they were unloaded at 15 minutes (32
awake, 0 frozen at a time while opening), so the 30-second freeze did not apply. It ended with the same
memory as the default, nearly twice the idle CPU (0.138%), and the same peak. As configured, it is
worse than the default on CPU in the first 15 minutes of a tab's background life. That is worth a
product look: the setting users would pick as "strongest" should freeze first and unload later.

## What Ravel would need to win this comparison outright

1. **Much less memory per loaded tab.** At about 850 MB per loaded real-site tab against Chromium's
   110 MB, no sleeping policy wins the peak. Much of this is in the engine (Ladybird's WebContent,
   per-tab helper processes, decoded images and JS heaps). It has to be measured per process and
   fixed upstream, since Ravel never forks LibWeb. The 375 processes for 32 tabs are the first thing
   to look at.
2. **Unload under pressure before the kernel swaps.** Ravel filled 8 GB of zram before its 30-minute
   unload freed anything. Unloading the oldest frozen tabs as soon as memory pressure rises (PSI is now
   sampled) would cap the peak and keep swap empty, which is what left 1.58 GB swapped at rest.
3. **Make "most aggressive" freeze first.** Freeze after 30 s and then unload, instead of keeping tabs
   awake until they unload.
4. **Faster wake from unloaded.** A reload is 2.5 to 5 times slower than Chromium's discarded-tab
   restore. Keeping a recent screenshot to show at once, or keeping the most likely next tabs frozen
   rather than unloaded, would close most of the visible gap.
5. **Measure "back where left" on real sites.** Ravel needs a read-only way to report a page's scroll,
   video time and form text, so this claim can be checked beyond the probe page.
6. **Smaller fixed cost.** About 2.7 GB with every tab unloaded is more than Chromium's 1.78 GB with
   four tabs awake.

## What could favour Ravel, and what could favour the others

- **Firefox's setting can't win this test.** Firefox only unloads under memory pressure. With 32 GB it never
  got there (12.9 GB stayed available), so all 100 tabs stayed awake. That is what a Firefox user gets by
  default, but it says nothing about how well Firefox unloads when it does.
- **Ravel's woken tabs all reloaded.** Ravel unloads after 30 min, so after 130 min every tab Ravel woke
  came from the network, while Firefox's tabs were all awake and only repainted. Compare Ravel's wake times
  with Chromium's, whose tabs were mostly discarded, not with Firefox's.
- **"Back where left" can't be read the same way in Ravel.** Chromium and Firefox let the harness read
  the page's scroll, video time and typed text. Ravel's automation has no page scripting, so on real sites
  it says "can't tell". The local probe page reports itself in every browser alike, and there Ravel brought
  back scroll, video time and typed text after an unload.
- **Ravel's opening took 68 minutes, Chromium's 14 and Firefox's 22.** The harness stops opening tabs
  while the VM has less than 8 GB available, and Ravel kept it there for most of the opening. So Ravel's
  first tabs had been asleep for longer when the idle time began. By the end of the 130 minutes every
  browser had reached its steady state, so the final numbers are comparable; the peaks are not affected.
- **The VM was preempted once.** Chromium's first rerun was cut off 87 minutes into its idle time when
  Compute Engine preempted the Spot VM. It was run again in full. Chromium's very first attempt (kept
  outside the repository) had valid memory and CPU but a harness bug in its wake test.
- **Bot walls.** From a cloud address some sites showed a check page instead of content: eBay's error
  page, Old Reddit "Blocked" and NBA "Access Denied" in more than one browser, plus one or two others each
  (Ravel: Stack Overflow and Bloomberg; Chromium: IMDb and CodePen; Firefox: Etsy, Britannica,
  Craigslist). It is about even, and each such page is lighter than the real one.
- **Software rendering.** No GPU was used in any browser, so GPU memory and GPU-process CPU are not in
  these numbers.
- **Memory pressure and LazyFree** (`/proc/pressure/memory`, LazyFree from smaps_rollup) were added to the
  samples after the Ravel (default) and Chromium runs had started. Firefox's and Ravel (most aggressive)'s
  samples have them; the first two don't.
