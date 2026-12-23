# RAV-63: 100-tab showcase, Ravel vs Chromium vs Firefox

A fair and repeatable test of one claim: **lots of tabs open and asleep, little memory, and no
background CPU.** The same 100 real sites go into Ravel, Chromium and Firefox, in the same order,
on the same machine. Each browser uses its own tab-sleeping feature at the strongest setting a
normal user can pick.

Each run has a folder named after its date. The folder holds a short summary (`README.md`), the full tables
(`results.md`), the charts, the hero image, contact sheets of every site as each browser drew it,
and the raw files.

| Run | Sites | Notes |
| --- | --- | --- |
| [2026-12-16](2026-12-16/README.md) | 100 (`sites-100.tsv`) | First full run, cloud machine: Ravel a6adec2 (default and most aggressive sleep), Chromium 159, Firefox 162. Runs Dec 17 to 18. The aggressive Ravel run is not comparable (its tab freezer was off after a machine restart), and an 8 GB memory guard kept every browser out of memory pressure |
| [2026-12-22](2026-12-22/README.md) | 100 (`sites-100.tsv`) | Cloud machine, Dec 22 to 23: Ravel 0.1.0-nightly.12 (default and most aggressive sleep), Chromium 159, Firefox 162. All four comparable. The 300-site run and the run on a machine acting as 16 GB are still to come |
| [2026-12-17-local](2026-12-17-local/README.md) | 100 (Ravel stopped at 35) | Erik's PC (real hardware): Ravel 14d30db and Helium 0.19; Helium not comparable (its uBlock Origin was on) |

## How to run it again

```sh
scripts/bench/tab-showcase/run.sh --rev <commit> --date <D>      # all four runs, then the report (about 12 h of VM time)
scripts/bench/tab-showcase/run.sh --quick         # 6 sites, 3 min background: checks the harness (about 1 h)
scripts/bench/tab-showcase/run.sh --report-only --date 2026-12-16   # rebuild charts and tables
```

It runs on the shared cloud builder (runic-builder), never on this machine's display or browsers. It
waits for `~/.cache/ravel/cloud-build.lock` for each browser and lets other builds and tests in between.
It never starts a VM of its own. One browser runs at a time. A run starts only when the
VM has enough of its 4-hour run time left (2 h 47 min for 100 sites). Otherwise it waits for
the VM's next start. A browser that already has results for the date is skipped, so an interrupted
comparison picks up where it stopped. The run's results are cached in `~/.cache/ravel/tab-showcase/<date>/`.
The report goes into this folder. Commit it by hand.

Add `--browsers ravel` (or `chromium`, `firefox`, `ravel-aggressive`) to run one browser per command, so the
machine is free in between, and `--end-by HH:MM` to never start a run that can't end by then (it also stops
one that is still going at that time).

### The runs still to come

```sh
R=13af707
# 300 sites (the first 100 are the 100-site list). About 3 h 20 min per browser, inside the VM's 4 h.
scripts/bench/tab-showcase/run.sh --rev $R --date <D>-300 --sites scripts/bench/tab-showcase/sites-300.tsv
# The 100 sites on a 32 GB builder acting as a 16 GB machine: 16 GB sits in a balloon for the whole run, so
# Ravel's and Firefox's low-memory unloading get tested. Results go to <D>-mem16.
scripts/bench/tab-showcase/run.sh --rev $R --date <D> --reserve-gb 16
# Ravel exactly as installed, with its blocker on: its own date, never in the comparison.
scripts/bench/tab-showcase/run.sh --rev $R --date <D>-as-installed --browsers ravel-as-installed
```

- **One harness, one Ravel.** A date remembers the harness commit and the Ravel commit of its first run and
  refuses to add a browser measured with another (`--allow-mixed-harness` overrides it; the report then
  shows each run's versions). Commit any harness change before a comparison: uncommitted changes are
  recorded as `-dirty`.
- **Every raw file says what made it.** `run_info.json` (also in `results.json` and the first line of
  `events.jsonl`) holds the harness commit, the Ravel commit and store path, the browser's version, the
  machine (kernel, CPU, memory, swap, swappiness, zram size and compression, transparent huge pages,
  memory pressure support), the memory guard and the balloon. Every CSV row has `harness` and `build` columns.
- **The memory guard is only an emergency floor now** (`--guard-gb`, default 1 GB). The first run used
  8 GB, which kept every browser out of memory pressure, so neither Ravel's nor Firefox's low-memory
  unloading ever had to act.
- **The user session is checked.** Before each browser starts, the harness waits up to 5 minutes for the
  user's session bus and service manager. Ravel freezes tabs through them, and when they aren't up yet
  (right after the VM starts) it turns freezing off for the whole run. After 3 sites the harness checks
  that Ravel has created its per-tab groups and fails the run loudly if it has not.
- **300 sites and the VM's 4 hours.** The time estimate assumes the memory guard rarely waits. If Ravel's
  opening is slowed a lot, the VM can stop before a browser finishes. `run.sh` then stops after 10 minutes
  without contact. Run the same command again: browsers that finished are skipped, and the one that was cut
  off starts from the beginning.

### On a smaller machine of your own

`--host USER@HOST --key FILE --ravel-store /nix/store/...-ravel` runs everything on another SSH machine
instead of the shared builder (no VM start, no shared lock). Build `.#ravel` at the commit you pass with
`--rev`, `nix copy` it there and pass its store path. The machine needs:

- Nix (with flakes), and network access to the Nix binary cache and the sites;
- cgroup v2 with a systemd user session (`/run/user/<uid>/bus`; on Debian/Ubuntu the `dbus-user-session`
  package), as Ravel freezes tabs through it;
- swap or zram (the builder has 8 GB of zram), as every browser here relies on it;
- for 100 sites, at least 16 GB of RAM to finish without the emergency floor stopping it (the builder has 32 GB);
- nothing else heavy running, since background CPU is measured to a hundredth of a percent.

Xvfb, the browsers and the Python tools come from the pinned nixpkgs, user level, in `~/ravel-showcase/tools`.

The harness is in `scripts/bench/tab-showcase/`:

| File | What it does |
| --- | --- |
| `run.sh` | Holds the lock, builds Ravel at `--rev` with `scripts/cloud-build.sh`, gets the other browsers from a pinned nixpkgs, runs each browser, fetches results, writes the report |
| `showcase.py` | One browser's run on the VM: the scenario and every measurement |
| `drivers.py` | One driver per browser, each through the browser's own automation: Chrome DevTools Protocol over a pipe, Firefox Marionette, Ravel's palette and automation sockets |
| `screen.py` | The virtual display (Xvfb) and reading its framebuffer, for wake timing and screenshots |
| `probes.py` | The local pages: the home tab and the probe page that reports scroll, video time and typed text |
| `sites.py`, `sites-100.tsv`, `sites-300.tsv` | The pinned site lists and the 10 tabs that get used |
| `report.py` | Tables, charts, contact sheets, hero image. Block and check pages are judged by eye from the contact sheets and written in `blocked.json` |
| `test_showcase.py`, `test_report.py` | Offline checks of the two, a few seconds, no browser: a stop always ends the run and cleans up; the figures come from the right samples |

## The scenario (the same for every browser)

1. **Start** the browser in its own throwaway profile, with no account, in a 1280x800 window. It runs in its own
   virtual X display (Xvfb, software rendering, no GPU), as a user service on the VM. The first tab is a
   plain magenta "home" page. The harness uses it to find the page area on the screen.
2. **Open every site** in list order, each in a new foreground tab shown for 8 s, with a screenshot.
   After the 100 sites comes one local probe page. In Ravel the tabs are in its saved session from the start,
   not loaded; each loads when it is first shown, at the same pace as the others open theirs.
3. **Use 10 tabs**, all in the same way. These are 9 real sites (Wikipedia, GitHub, YouTube, MDN,
   Hacker News, DuckDuckGo, Python docs, the Rust Book, Arch Wiki) plus the probe page. On each, the
   harness scrolls down (40 presses of the Down arrow; 3 of Space before Dec 22), plays and pauses the video, or types a sentence into
   a text field. Then it screenshots the tab as it was left.
4. **Leave it alone** for 130 minutes on the home tab. The time is long enough for every browser's
   own sleeping to start (Chromium's "Maximum" discards a tab after 2 hours). Memory, CPU and tab
   states are sampled every 30 s. The last 5 minutes are the **idle CPU window**. In that window the harness
   does nothing but read `/proc` and cgroup files, not even the browser's tab list. Chromium's tab list is only
   read just before and after that window, because reading it opens a page that costs Chromium memory and CPU.
5. **Wake the 10 used tabs**, one after another. Each switch goes back home first, then to the tab.
   The harness reads the screen every few milliseconds and writes down two times. **First paint** is the
   first frame where the page area shows content. **Settled** is when it stops changing. Then it checks whether the tab
   is **back where it was left**, by comparing the pictures taken before and after, the same way for every
   browser: the page counts as back when it sits within 3 pixels of where it was and at least 70% of it matches.
   YouTube and DuckDuckGo are judged by eye (`by_eye.json`), because a video and a typed text are what
   matter there. The probe page reports its own scroll position, video time and typed text.

## What is measured, and how

- **Memory: PSS, summed over every process of the browser.** PSS shares each shared page out
  among the processes that map it, so the sum is not inflated the way RSS sums are. The processes are
  the browser's launch scope, every descendant of the main process, and for Ravel the
  per-tab scopes it puts its tab processes in. Swapped-out memory is reported beside it, as SwapPss.
  The machine has zram, and memory that a browser frees by letting the kernel swap it out still exists.
- **Background CPU:** the CPU time of every cgroup the browser's processes live in, over the
  5 idle minutes, as a percentage of one core. Only cgroups that exist at both ends count.
- **Wake time:** from the switch command to the first frame whose page area changed to content
  (not the home tab's flat magenta). This is "click to first paint" without a mouse: the switch
  goes through each browser's own automation, never through synthetic desktop input.
- **Other programs:** every sample also records the CPU used by everything that is not the browser or the
  harness, and the time the cloud host took away. A disturbed run is redone, not explained away.
- **Rendered correctly:** a site counts as blank when its page area is one flat colour after the 8 s
  dwell. That catches pages that never drew, not pages that drew wrongly. For that, look at the
  `render-<browser>.jpg` contact sheets.

## Fairness rules

- Same site list, same order, same steps, same machine (16 cores AMD Zen 3, 32 GB, 8 GB zram), one browser at a time,
  one harness commit and one Ravel commit per date (the harness refuses to mix them).
- No logged-in accounts, no extensions, no content blockers in any browser. Ravel's own blocker and its
  hiding of cookie banners, on by default since Dec 19, are switched off. The probe page carries three
  decoys (an address that looks like an ad script, one that looks like a tracker, and a cookie banner), and a
  run fails if any browser blocked one. Every browser uses
  the same fonts (Ravel's fonts.conf: Inter, DejaVu and the system's fonts).
- Chromium and Firefox come from one pinned nixpkgs (`NIXPKGS` in `run.sh`), so a rerun gets the
  same versions. Ravel is built from the given commit.
- Each browser gets its strongest user-visible tab-sleeping setting. The run folder's README says which
  setting that was, what it means, and what could favour Ravel.
- Real pages change from day to day, so each run records its date. Compare runs of different dates with
  care, and rerun all browsers on one date rather than mixing dates.
