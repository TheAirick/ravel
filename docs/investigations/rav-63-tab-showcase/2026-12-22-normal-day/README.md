# A normal day in Ravel and Helium on Erik's PC, 2026-12-22

One hour of ordinary use with 34 tabs: 4 busy ones (a film, a feed, a text editor, a long article) and 30 left alone.
Ravel ran first (10:21 to 11:19 PM), then Helium (11:21 PM to 12:24 AM), with the same pages, order and waits.

**After an hour Ravel uses half the memory Helium does: 1.52 GB against 3.07 GB, or 49%.** Before its quiet tabs
unload, in the first 19 minutes or so, it is the other way round: Ravel uses 44% more. Ravel also uses about 3 times Helium's
background CPU.

![Memory during the hour](memory-over-time.png)

## Results

Memory counts swapped-out memory. CPU is in percent of one core.

| | Ravel | Helium | Ravel as a share of Helium |
| --- | --- | --- | --- |
| **Reading an article, nothing else happening** (the everyday number) | **1.52 GB** | **3.07 GB** | **49%** |
| Watching the film | 1.65 GB | 3.19 GB | 52% |
| Everyday number, once Helium's quiet tabs sleep too (done by hand) | 1.52 GB | 1.58 GB | 96% |
| Minutes 6 to 16, before Ravel unloads the quiet tabs | 4.07 GB | 2.82 GB | **144%** |
| Highest at any moment | 4.48 GB | 3.19 GB | **140%** |
| Average during the 40 minutes of use | 2.38 GB | 2.99 GB | 80% |
| Background CPU, reading an article | 4.4% | 1.4% | **3.2 times** |
| CPU while watching the film | 18.0% | 17.8% | the same |
| Average CPU during the 40 minutes of use | 20.3% | 10.0% | **2 times** |

With file memory counted once and in full, as if no other Ravel or Helium ran on the PC, the everyday numbers
are 1.52 GB and 3.09 GB (49%), and 1.69 GB for Helium with its quiet tabs asleep (90%).

## Where Ravel loses

- **The first 19 minutes or so.** While the tabs are only frozen, Ravel holds 4.1 GB and Helium 2.8 GB. About 2.2 GB of Ravel's is
  swapped out, so it takes less RAM than Helium then (1.8 GB against 2.8 GB), but it fills swap.
- **Background CPU.** With one article on screen and nothing happening, Ravel uses 4.4% of a core, Helium 1.4%. Most
  of it is Ravel's page process, then its drawing process. All its other tabs were asleep. Why is not known yet.
- **CPU during use.** Twice Helium's. Part of this may come from how the test presses keys in Ravel, through its
  automation; that part was not measured.
- **Against a Helium whose tabs also sleep, Ravel has no real lead.** 1.52 against 1.58 GB is too close to call from one run.
- **Going back to a quiet tab.** Ravel had unloaded all 30, so each would have to load again. Helium's were only
  frozen, so they were still in memory. How long that takes was not timed here.

## Helium's two numbers

Helium's Memory Saver was on, as on first install (Balanced), and put no tab to sleep within the hour. Its default is reported to be
4 hours. Chromium froze the quiet tabs by itself, which stops their work but keeps their memory. For the second
number the script put the quiet tabs to sleep by hand at the end; one of the 30 was back in memory when counted.

## Ad blockers were on

Both browsers ran as on first install, so both blocked ads: Ravel with its own blocker, Helium with its built-in uBlock Origin.
The 100-tab comparison runs with blockers off. Don't put these numbers in the same table.

## Can it be trusted

- Both runs finished. All 34 pages opened in both, and none of the 1,672 key presses and typed notes per browser failed.
- **Two pages were lighter in Helium.** Amazon showed it a "continue shopping" page and IMDb a check for humans.
  Ravel got the full pages. This helps Helium in the rows where its tabs were still in memory.
- **The film ran on, hidden, during round 2, in both browsers.** The scene at that moment was so still that the script
  took it for stopped and didn't press pause. It was paused in round 3, half an hour before the measurements. Fixed in the
  script afterwards; that fix has not been run yet.
- **The PC was quiet.** Other programs used about half a core on average in both everyday measurements. The nightly Ladybird job and
  the small timers at 12:05 and 12:07 fell in Helium's run. Other programs stayed at their usual level through both of
  Helium's last measurements, so no effect shows. The busiest moment, 2 cores for half a minute, came at 12:02 AM, during ordinary use.
- About 17 GB of memory or more stayed available, and nobody touched the PC.
- **Cut off from Erik's own browsers:** checked at the start, after the use and at the end, in both; no problem found.
  Nothing was left running, and the temporary profiles are deleted.

## Not tested

One run per browser, on one evening. No signed-in sites: Vimeo, DEV Community and StackEdit stand in for YouTube, a
social feed and mail or documents. No graphics card (the CPU drew everything), no graphics memory, no
extensions beyond what comes built in, no old profile, no waking of sleeping tabs. No other browsers: this is
Ravel and Helium only.

## Versions and files

Ravel 0.1.0-nightly.12 (13af707) as installed, Helium 0.19.2.1 (Chromium 155), harness c162c36. Every setting and
the method: [normal-day.md](../normal-day.md). Full tables: [results.md](results.md). Raw files: `raw/`.
GB is 1024³ bytes.
