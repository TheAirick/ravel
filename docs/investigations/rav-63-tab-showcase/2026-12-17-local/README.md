# RAV-63 on Erik's PC (real hardware), 2026-12-17

> **The Helium result is not comparable.** A review found that Helium's built-in uBlock Origin was on for
> this run, against the rule of no content blockers in any browser. Blocking ads and trackers lowers both
> memory and CPU, so Helium's numbers below are left in only as a record. They must not be compared with
> Ravel's or anyone else's. A fair Helium run needs its content blocker off, and that needs Erik's PC again.

Kept apart from the cloud comparison. The machine has 16 cores, 30 GB of RAM, 15.5 GB of zram swap and an RTX 4070 Super (not used: every
browser drew in its own Xvfb with software rendering). Erik's own session kept running beside it.
The browsers ran one after another, never side by side: Ravel first, then Helium.

- **Ravel** at main 14d30db, built locally, with default sleep settings (freeze after 2 min, unload after 30 min).
- **Helium** 0.19.2.1 (Chromium 155), with Memory Saver set to Maximum (discard after 120 min unused).
- **Zen** and **Ardia** were not run. Zen 1.26b's Flatpak sandbox wrote caches into Erik's own
  ~/.var/app/app.zen_browser.zen even with a separate profile and HOME. Those caches were removed, his profiles
  were untouched, and Zen was dropped. Zen also has no timed tab sleeping, only Firefox's unload-on-low-memory,
  which the cloud Firefox run covers. Ardia did not fit before the 13:45 hard stop.

## What happened

| | Ravel (default sleep) | Helium (Memory Saver: Maximum; **uBlock Origin on, not comparable**) |
| --- | --- | --- |
| Sites opened | **35 of 100**: the memory guard stopped it | 100 of 100 |
| Peak memory while opening (PSS) | 13.9 GB (17.4 GB with swapped-out memory) | 8.0 GB, nothing swapped |
| After 130 min alone (PSS + swapped) | 0.94 GB + 0.69 GB, every tab unloaded | 0.73 GB + 0.22 GB, 98 tabs discarded |
| Background CPU, 5 idle min (% of one core) | 0.074% | 0.116% |
| Waking a sleeping tab | reloads; first paint 22 to 656 ms (median 200 ms) | not measured (harness bug, fixed afterwards) |

- **Ravel stopped at 35 sites.** The run keeps Erik's PC out of memory pressure: no new tab while less than 10 GB of RAM
  or 4 GB of swap is free, and after 10 minutes of that it opens no more sites. Ravel compresses frozen tabs
  into zram. By 35 tabs its 35 frozen tabs held 10.7 GB of swapped-out memory, and zram was full. RAM never fell
  below 8.4 GB available, so Erik's own Ravel never reached its 10% point for unloading tabs. When Ravel's
  30-minute unload began, swap went back to Erik's usual 4 GB. Before that unload, Ravel's frozen tabs cost far
  more memory than Helium's awake ones.
- **The probe page was not opened in Ravel.** It comes after the 100 sites, and a harness bug (fixed afterwards) refused it
  once sites had been skipped. Ravel's scroll, video and text checks are therefore in the cloud run only.
- **Helium's wake test failed.** A tab Memory Saver discards comes back under a new DevTools id. The harness has
  found such tabs by their address since then (checked on Helium), but too late for a rerun before 13:45.

The hero image says 35 sites loaded: Ravel's tab list held all 102 tabs from the start, but 66 of them (65 sites
and the probe page) were never loaded, so they cost nothing and prove nothing. Earlier copies of the hero said
"102 tabs open", which overstated the run.

Full tables: [results.md](results.md). One-image summary: [summary.png](summary.png). Raw files: `raw/`. Harness: `scripts/bench/tab-showcase/local.sh`.
