# RAV-63 tab showcase on the cloud machine, sites of 2026-12-16

The same 100 real sites went into Ravel, Chromium and Firefox in the same order, on the same machine. Each
browser used its own tab sleeping, then was left alone for 130 minutes. The method is in the
[folder README](../README.md). The tables are in [results.md](results.md). One image sums it all up:
[summary.png](summary.png).

## Wins and losses, in short

Ravel (default settings) against Chromium and Firefox. Memory always counts what the kernel swapped
out, because swapped memory still exists.

| | Ravel | Chromium | Firefox | Who wins |
| --- | --- | --- | --- | --- |
| Background CPU, last 5 idle min | **0.077%** of one core | 0.231% | 144.6% | **Ravel** |
| CPU used over the 130 idle min | **0.6** core-minutes | 14.5 | 200 | **Ravel** |
| Memory after 130 min alone, swap included | 2.72 GB | **1.78 GB** | 21.74 GB | **Chromium**. Ravel beats Firefox |
| Of that, in RAM (not swapped) | **1.13 GB** | 1.78 GB | 21.74 GB | Ravel, but only because 1.58 GB more of it sat in swap |
| Peak memory while opening, swap included | 33.9 GB | **12.3 GB** | 21.9 GB | **Chromium**. Ravel is last |
| Time to open the 100 sites | 68 min | **14 min** | 20 min | **Chromium**. Ravel is last |
| Wake a sleeping tab, median to first paint | 247 ms | 89 ms | **50 ms** | Firefox (its tabs never slept), then Chromium. Ravel is last |

**Ravel wins on CPU and loses on memory.** With its tabs asleep it is the quietest browser by far. It is
not the lightest: at rest Chromium uses less memory than Ravel, and while the tabs load Ravel uses the
most memory of the three.

**Headline check.** The hero image and the summary card count memory the same way for every browser
(RAM plus swapped out), and the hero says in words that Chromium uses less memory at rest than Ravel.
The aggressive-setting run is greyed out on the summary card as not comparable (see below). Nothing in
either image claims a win the tables don't show.

**Where:** the shared cloud builder (runic-builder): 16-core AMD Zen 3, 32 GB of RAM, 8 GB of zram swap.
Every browser drew with software rendering in its own Xvfb. No GPU was used. Each run held the shared
Ravel build lock, so no other Ravel build or test ran during it. The load average in the idle-CPU windows
was at most 0.08, apart from Firefox's 1.8, which is Firefox's own CPU. This is a cloud result.
The run on Erik's PC (real hardware) is kept apart in [2026-12-17-local](../2026-12-17-local/README.md).

![Summary](summary.png)

## Each browser's tab sleeping

| Browser | Version | Tab-sleeping setting used | What it does |
| --- | --- | --- | --- |
| Ravel (default) | 0.1.0, commit a6adec2, Ladybird of 2026-12-16 | Defaults, including unloading under memory pressure (on by default) | A background tab is frozen after 2 min (no CPU, memory kept) and unloaded after 30 min (memory freed, reloads when you come back). Under memory pressure it unloads sooner |
| Ravel (most aggressive) | the same build | `freeze_after = "30s"`, and for today's tabs `sleep = "unload"`, `unload_after = "15m"` | Meant as freeze after 30 s, unload after 15 min. **In this run freezing was off** (the machine had just restarted, see below), so tabs stayed awake until they were unloaded at 15 min. Not comparable |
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

## The memory guard hid every browser's low-memory tab sleeping

The harness has a safety guard: it opens no new tab while the machine has less than a set amount of
memory available. In this run that floor was **8 GB**, far too high. It kept the 32 GB machine out of
real memory pressure the whole time:

- **Ravel's unloading under memory pressure never had a reason to act.** It is on by default and reacts
  when the kernel reports that programs are stalling for memory. The guard paused Ravel's opening 20
  times and kept at least 5.5 GB available. In the aggressive run, the only Ravel run that recorded
  pressure, programs stalled for under 2 seconds in total over the whole run. So Ravel's peak (33.9 GB)
  is what Ravel reaches when someone holds the tabs back, not what it does on its own: opening faster
  would have loaded more tabs at once, and either the peak would have been higher or Ravel's pressure
  unloading would have stepped in. Which of the two happens is what the next run has to show.
- **Firefox's unloading never had a reason to act either.** Firefox only unloads when the system runs low.
  The guard never paused Firefox. The machine simply had enough: 12.9 GB was still free at Firefox's peak.
  So all 100 tabs stayed awake, which is why Firefox ends with 21.7 GB and 145% CPU. This says nothing
  about how well Firefox unloads when it does.
- **Chromium was not affected.** Its Memory Saver works on a timer, not on memory pressure, and the guard
  never paused it.

**What changed in the harness for the next run.** The guard is now an emergency floor of 1 GB, there only
to keep the machine alive. A new option holds part of the machine's memory in a balloon for the whole run
(`--reserve-gb 16` makes the 32 GB builder behave like a 16 GB machine), so every browser's own low-memory
handling gets its chance. A run on a real smaller machine is possible too (`--host`). See the
[folder README](../README.md).

## The aggressive run is not a finding about Ravel

Ravel's most aggressive setting froze nothing. That was not the setting's fault. The cloud machine had
restarted 8 seconds before that run began. When Ravel starts it checks that the user's session services
(the session message bus and the user's service manager) are there, because freezing a tab works through
them. They were not up yet, so Ravel turned freezing off for the whole run, without saying so anywhere
visible. It never created the per-tab groups it freezes. The tabs then stayed awake until they were
unloaded at 15 minutes, which is why that run used more idle CPU than the default.

So the run says nothing about how the aggressive setting behaves. It is kept as a record, greyed out on the
summary card. Two things follow:

- **The harness now waits** for the user's session bus and service manager to be ready before it starts
  any browser, and **fails the run loudly** if Ravel has created no tab groups after the first 3 sites.
- **Ravel should not turn freezing off silently.** That is a product bug of its own, filed separately.

## What was measured

All four runs finished. GB here means 1024³ bytes. Memory at rest is the last sample of the 130 minutes.

| | Ravel, default | Ravel, most aggressive (not comparable) | Chromium, Memory Saver Maximum | Firefox, unloading on |
| --- | --- | --- | --- | --- |
| Time to open the 100 sites | 68 min | 50 min | 14 min | 20 min |
| Times the 8 GB guard paused the opening | 20 | 13 | 0 | 0 |
| Peak memory (PSS) | 27.6 GB | 27.8 GB | 12.3 GB | 21.9 GB |
| Peak with swapped-out memory | **33.9 GB** (zram's 8 GB full) | 27.8 GB | 12.3 GB | 21.9 GB |
| At the peak: processes, and tabs loaded | 448 processes, 37 tabs loaded (7 awake, 30 frozen) | 339, 31 awake | 239 processes, 103 tabs awake | 233 processes, 100 tabs awake |
| Memory after 130 min alone (RAM + swapped) | 1.13 + 1.58 = **2.72 GB** | 2.69 + 0 = 2.69 GB | 1.78 + 0 = **1.78 GB** | 21.74 + 0 = **21.74 GB** |
| Tabs after 130 min: awake / frozen / unloaded | 1 / 1 / 100 | 2 / 0 / 100 | 4 / 0 / 98 | 100 / 0 / 0 |
| Background CPU, last 5 idle min (% of one core) | **0.077%** | 0.138% | 0.231% | 144.6% |
| CPU used over the whole 130 idle min (core-minutes) | **0.6** | 1.2 | 14.5 | 200 |
| Wake: switch to first paint, median (slowest) | 247 ms (840) | 176 ms (800) | 89 ms (724) | 50 ms (63) |
| Wake: until the page settles, median | 489 ms | 460 ms | 93 ms | 50 ms |
| What the woken tabs were | 10 unloaded | 10 unloaded | 8 discarded, 2 awake | 10 awake |
| Woken tabs back where left: yes / no / can't tell | 1 / 0 / 9 | 1 / 0 / 9 | 6 / 3 / 1 | 6 / 1 / 3 |
| Sites blank after opening | 2 | 1 | 2 | 1 |

Real hardware, kept apart (Erik's PC, 2026-12-17; see [its README](../2026-12-17-local/README.md)):
Ravel (default) loaded only **35 of 100 sites** before the run's memory guard stopped it. It peaked at
13.6 GB PSS (17.0 GB with swapped-out memory), ended at 0.92 + 0.67 GB, used 0.074% CPU idle, and woke
tabs in 201 ms median. The Helium run on the same PC is **not comparable**: its built-in uBlock Origin
was on.

![Memory over time](memory-over-time.png)

Memory is PSS summed over every process of the browser. "Swapped" is SwapPss: memory the kernel moved into
zram. It is compressed but still there. Background CPU is the share of one core over the last 5 idle minutes.
Wake is the time from switching to a sleeping tab to its first painted frame.

## The honest reading

**Where Ravel wins: background CPU.** Once its tabs are asleep Ravel is close to silent: 0.077% of
one core in the last 5 minutes, a third of Chromium's 0.231%. The bigger gap is the two hours before
Chromium discards anything. There Chromium kept all 100 tabs running at about 10% of a core, while
Ravel froze each tab 2 minutes after it was last shown. Over the whole idle time Ravel used 0.6
core-minutes of CPU and Chromium 14.5. On a laptop that is the difference that shows in battery life.
Firefox's 145% is not a fair number to put a ratio on: all its tabs stayed awake (see the guard above),
and more than half of that CPU was its media process decoding video in software, since this machine has no
GPU.

**Where Ravel loses: memory at rest against Chromium.** After 130 minutes Ravel's processes held
1.13 GB of RAM, less than Chromium's 1.78 GB, but Ravel also had 1.58 GB swapped out to zram. Counted
in, Ravel's total is 2.72 GB against Chromium's 1.78 GB. Ravel beats Firefox (21.7 GB) only because
Firefox never unloaded anything.

**Where Ravel loses badly: memory while the tabs are loaded.** Ravel peaked at 27.6 GB of RAM plus
8 GB in zram (zram was full), with 37 tabs loaded at once: roughly 900 MB and 12 processes per loaded
tab. Chromium held all 103 tabs awake in 12.3 GB: about 120 MB and 2.3 processes per tab. Firefox held
100 tabs in 21.9 GB. Freezing a tab stops its CPU but keeps every byte until the tab is unloaded 30
minutes later. That is also why opening took Ravel 68 minutes: the guard kept pausing it.

**Where Ravel loses: waking.** Every tab Ravel woke had been unloaded, so it reloaded from the network:
247 ms to first paint and 489 ms to settle (median). Chromium's discarded tabs came back in 89 ms and
settled in 93 ms (median), and Firefox's awake tabs in 50 ms. Ravel's slowest wake (840 ms) was about
as slow as Chromium's slowest (724 ms).

**"Back where you left it."** On the probe page, which reports itself the same way in every browser,
Ravel (both runs) brought back scroll position, video time and typed text after a full unload and
reload. In Chromium and Firefox the probe tab was still awake when it was woken, so it shows nothing
about their restore. On real sites Chromium lost the place on 3 of its 8 discarded woken tabs
(Wikipedia, GitHub, YouTube). Firefox lost the YouTube video position, and nothing else, since all its
tabs were awake. Ravel's real sites can't be read the same way (see below). Its screenshots after
waking matched the ones before at 0.79 to 0.98 in the default run (1.00 is identical).

## What Ravel would need to win this comparison outright

1. **Much less memory per loaded tab.** At about 900 MB per loaded real-site tab against Chromium's
   120 MB, no sleeping policy wins the peak. Much of this is in the engine (Ladybird's WebContent,
   per-tab helper processes, decoded images and JS heaps). It has to be measured per process and
   fixed upstream, since Ravel never forks LibWeb. The 12 processes per loaded tab are the first thing
   to look at.
2. **Unload under pressure before the kernel swaps.** Ravel filled 8 GB of zram before its 30-minute
   unload freed anything, which is what left 1.58 GB swapped at rest. Its pressure unloading exists but
   was never tested here (see the guard above). The memory budget work (RAV-70) and the next run with a
   smaller machine will show whether it caps the peak.
3. **Faster wake from unloaded.** A reload is 2.5 to 5 times slower than Chromium's discarded-tab
   restore. Keeping a recent screenshot to show at once, or keeping the most likely next tabs frozen
   rather than unloaded, would close most of the visible gap.
4. **Measure "back where left" on real sites.** Ravel needs a read-only way to report a page's scroll,
   video time and form text, so this claim can be checked beyond the probe page.
5. **Smaller fixed cost.** About 2.7 GB with every tab unloaded is more than Chromium's 1.78 GB with
   four tabs awake.

## What could favour Ravel, and what could favour the others

- **The 8 GB guard** (see above) held back Ravel's opening and kept every browser out of memory pressure.
  It favoured Ravel's peak (it was held down) and hurt Firefox's memory and CPU at rest (nothing was ever
  unloaded). The final numbers of Ravel and Chromium are not affected: by the end of the 130 minutes both
  had reached their steady state.
- **Ravel's woken tabs all reloaded.** Ravel unloads after 30 min, so after 130 min every tab Ravel woke
  came from the network, while Firefox's tabs were all awake and only repainted. Compare Ravel's wake times
  with Chromium's, whose woken tabs were mostly discarded, not with Firefox's.
- **First paint may sometimes be a placeholder.** The wake timer stops at the first frame where the page
  area is no longer the home tab's flat colour. A browser that draws a blank or a placeholder first can get
  a short time that is not the page: the aggressive run's MDN wake at 9 ms is almost certainly that. The
  settle time does not have this problem.
- **"Back where left" can't be read the same way in Ravel.** Chromium and Firefox let the harness read
  the page's scroll, video time and typed text. Ravel's automation has no page scripting, so on real sites
  it says "can't tell". The local probe page reports itself in every browser alike, and there Ravel brought
  back scroll, video time and typed text after an unload.
- **The harness version was not the same for every browser.** Ravel (default) ran with harness 9ff96f1,
  the other three with 6b1cab0. The later version only added recording (memory pressure, LazyFree, Firefox's
  add-ons); the measurements and the scenario are the same. The old runs didn't record their harness version,
  so these are reconstructed from when each run started (marked "reconstructed" in results.md). New runs
  write the harness commit and the Ravel commit into every raw file, and a date can no longer mix harness
  versions.
- **Machine settings were not recorded.** The old runs didn't save swappiness, zram size and compression,
  or transparent huge pages. New runs do.
- **Memory pressure and LazyFree** were added to the samples after the Ravel (default) run had started, so
  that run is the only one without them. LazyFree is memory a program has given back that the kernel has not
  yet reclaimed. It reached 6.4 GB in the aggressive Ravel run and 3.3 GB in Firefox; Chromium shows none.
- **CPU over the idle time was miscounted before.** An earlier version of this README said Chromium used
  27.5 core-minutes. Some of Chromium's samples were taken half a second apart (right after the harness reads
  Chromium's tab list), and the old sum counted each as 30 seconds. Weighted by the real time between samples
  it is 14.5.
- **The VM was preempted once.** Chromium's first rerun was cut off 87 minutes into its idle time when
  Compute Engine preempted the Spot VM. It was run again in full. Chromium's very first attempt (kept
  outside the repository) had valid memory and CPU but a harness bug in its wake test.
- **Bot walls.** From a cloud address some sites showed a check page instead of content: eBay's error
  page, Old Reddit "Blocked" and NBA "Access Denied" in more than one browser, plus one or two others each
  (Ravel: Stack Overflow and Bloomberg; Chromium: IMDb and CodePen; Firefox: Etsy, Britannica,
  Craigslist). It is about even, and each such page is lighter than the real one.
- **Software rendering.** No GPU was used in any browser, so GPU memory and GPU-process CPU are not in
  these numbers, and video decoding costs more CPU than on a real desktop.

## The next runs

They wait until the memory budget work (RAV-70) is in `main`. Then, all on one Ravel commit and one
harness commit:

1. All four browsers again on one day, with the 1 GB emergency floor instead of the 8 GB guard.
2. The same with `--reserve-gb 16`: a 32 GB machine acting as a 16 GB one, so pressure unloading in
   Ravel and Firefox gets tested.
3. The 300-site list (`sites-300.tsv`, whose first 100 sites are this run's list).

The exact commands are in the [folder README](../README.md).
