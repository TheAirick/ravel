# RAV-63 tab showcase on Ravel nightly 12, cloud machine, 2026-12-22

The same 100 real sites went into Ravel, Chromium and Firefox in the same order, on the same machine. Each
browser used its own tab sleeping and was then left alone for 130 minutes. The method is in the
[folder README](../README.md), the full tables are in [results.md](results.md), and one image sums it up:
[summary.png](summary.png).

**One run per browser**, and 87 to 89 of the 100 sites showed their real page; the rest showed a block or check page,
because the machine is in a data centre.

**Still to come:** the run with 300 sites and the run on a machine acting as 16 GB. This report covers
the four standard runs with 100 sites only.

## Can we say "hundreds of tabs in 1 to 2 GB"?

**Not from this test: it had 100 tabs, not hundreds.** With those 100 left alone, Ravel used **0.66 GB** in one
run, swap counted. It got there within 15 minutes of being left alone and stayed there for the rest of the two hours.
The 300-site run has to show what hundreds take.

**Not while you are opening or using them.** Ravel peaked at **11.6 GB** while the sites were opening, and
the number comes from unloading: 101 of the 102 tabs were no longer in memory at all. They stay in the
sidebar and load again from the network when you go back to them. A sentence that leaves this out would mislead.

## Wins and losses, in short

Ravel (default settings) against Chromium and Firefox. Memory always counts what the kernel swapped out.
Differences up to 10% are called level: each browser ran once, and the peaks of Ravel's two runs were 7% apart,
Chromium's 8% apart between December 16 and now.

| | Ravel | Chromium | Firefox | Who wins |
| --- | --- | --- | --- | --- |
| Memory after 130 min alone | **0.66 GB** | 2.22 GB | 21.25 GB, about 3 of it already given back | **Ravel** |
| Average memory over those 130 min | **0.90 GB** | 10.46 GB | 20.66 GB | **Ravel** |
| Peak memory | 11.57 GB | 12.65 GB | 21.40 GB | Ravel and Chromium level, Ravel with far fewer tabs loaded (see below) |
| Memory 5 min after the start, while the sites open | 11.4 GB | **4.9 GB** | 7.7 GB | **Chromium**. Ravel is last, as in each of the first 6 minutes |
| Background CPU, last 5 idle min (of one core) | **0.027%** | 0.247% | 76.9% | **Ravel** |
| CPU used over the 130 idle min | **0.1** core-minutes | 14.3 | 112.7 | **Ravel** |
| Time to open the 100 sites | 14 min | 14 min | 20 min | Ravel and Chromium level. Most of it is the 8 s each site is shown |
| Memory for each loaded tab, roughly | 540 MB | **125 MB** | 215 MB | **Chromium**. Ravel is last |
| Wake a tab, median to first paint | 264 ms | 90 ms | **45 ms** | **Firefox** (its tabs never slept), then Chromium. Ravel is last |
| Wake a tab, median until it settles | 493 ms | 96 ms | **45 ms** | The same order. Ravel is last |
| The same, only the 8 tabs Chromium had really discarded: first paint, settled | 308 ms, 593 ms | **106 ms, 422 ms** | not asleep | **Chromium**, by less once the page settles |
| Woken tabs back where they were left | 8 of 10 | **9 of 10** | **9 of 10** | **Chromium and Firefox**, by one tab |

**Ravel wins on memory at rest and background CPU. It loses while the sites open and when you come back:** in the first
minutes it takes the most memory of the three, a tab you return to takes longer, and Ravel lost the place or the typed
text in one tab more than the others did. One tab in ten is a small difference for a single run, but the lost DuckDuckGo
text is real: it happened in both Ravel runs here and on December 16.

**Compare the wake times on the 8 tabs.** Two of Chromium's 10 woken tabs were still awake and only repainted, which pulls
its median down. On the tabs both browsers had put away, Ravel takes three times as long to the first paint and 1.4 times
as long until the page settles.

**About 3 GB of Firefox's 21.25 GB is memory it has already released** and Linux takes back when it is needed, so about
18 GB is really in use. Ravel and Chromium had none of that at the end.

![Summary](summary.png)

## Sentences that can be published

Each is backed by the number behind it. All are about 100 sites on one cloud machine, one run each.

1. "In one test we opened 100 websites in Ravel and left it alone for 130 minutes. It then used 0.66 GB of memory,
   because it had unloaded all the sites; each loads again when you go back to it. Chromium, with Memory Saver at
   Maximum, used 2.2 GB." (0.66 and 2.22 GB, swap counted for both.)
2. "In that test, once its tabs were unloaded, Ravel used 0.03% of one processor core and Chromium 0.25%."
   (0.027% and 0.247%, which is 0.08 and 0.69 seconds of processor time in one window of under 5 minutes.)
3. "Going back to a tab in Ravel showed the page after about a quarter of a second, and it took about half a second until
   the page settled, 3.4 seconds at worst, on a data centre's connection. Chromium was faster." (264 ms and 493 ms
   median, 3,429 ms at worst; Chromium 90 and 96 ms, 2,407 ms at worst. Every wake loads from the network, so
   a home connection will be slower.)

Don't use yet: anything with "hundreds of tabs". Don't use at all: a comparison with Firefox's 21 GB without
saying that Firefox only puts tabs to sleep when memory runs low, and here it never did.

## Against December 16

The first full run used an older Ravel. Its figures below are worked out again with today's counting, so
some differ a little from the old report.

| Ravel (default) | Dec 16 | Nightly 12 | |
| --- | --- | --- | --- |
| Memory after 130 min alone | 2.72 GB (1.58 of it swapped) | **0.66 GB** (none swapped) | 4 times less |
| Average memory over those 130 min | 7.36 GB | **0.90 GB** | 8 times less |
| Peak memory | 33.9 GB, 37 tabs loaded | **11.6 GB**, 22 tabs loaded | 3 times less |
| Memory for each loaded tab, roughly | 940 MB | **540 MB** | about 40% less |
| Background CPU, last 5 idle min | 0.077% | **0.027%** | a third |
| CPU used over the 130 idle min | 0.6 core-minutes | **0.1** | |
| Time to open the 100 sites | 68 min (the 8 GB guard kept pausing it) | **14 min** (never paused) | |
| Wake, median to first paint | 247 ms | 264 ms | about the same |
| Wake, median until it settles | 489 ms | 493 ms | the same |
| Woken tabs back where left | 8 of 10, 1 can't tell | 8 of 10 | the same |

| The others | Dec 16 | Now |
| --- | --- | --- |
| Chromium: memory at the end, peak, background CPU | 1.78 GB, 11.7 GB, 0.231% | 2.22 GB, 12.7 GB, 0.247% |
| Firefox: memory at the end, peak, background CPU | 21.7 GB, 21.9 GB, 145% | 21.3 GB, 21.4 GB, 77% |

On December 16 Ravel lost to Chromium on memory at rest and was last by far on peak memory and opening time.
Memory at rest has turned around; peak memory and opening time are now level with Chromium. Waking has not improved. Chromium and Firefox are the same versions with the same settings,
so their differences show how much the sites change from one week to the next: up to a quarter for Chromium's
memory at the end, and half for Firefox's CPU, which depends on which videos happen to play.

## Why Ravel's memory is so low, and what it costs

**A 4 GB limit does most of the work, not the timer.** Ravel's sleeping has two steps: a background tab is
frozen after 2 minutes, and unloaded after 15. New since December 16 is a memory limit, on by default: 15% of
the machine's memory, at least 2 GB and at most 4 GB. Here it was 4 GB. Whenever Ravel is over it, it
unloads tabs that are already frozen. It did that 95 times while the sites were
opening and being used (Ravel's own log lines are in `raw/ravel/unloads.txt`). When the time left alone began, 85 of the 102 tabs were already unloaded, and the 15-minute timer
only had the last 16 to clear.

**So with many tabs open, a tab you leave is often gone from memory after a few minutes, not 15.** That is
what the wake numbers show: all 10 woken tabs loaded again from the network.

**It is a limit for the tabs in the background, not for Ravel as a whole.** Only frozen tabs can be unloaded, and a tab
you used in the last 2 minutes is not frozen yet. With a new site every 8 seconds that was 18 tabs, and Ravel reached 11.6 GB,
almost three times the limit.

**Ravel is still heavy per loaded tab.** At its peak it held 22 loaded tabs in 11.6 GB (about 540 MB and 16
processes each). Chromium held all its tabs in 12.7 GB (about 125 MB each), Firefox 102 in 21.4 GB (about
215 MB each). Ravel wins on memory because it keeps few tabs loaded, not because its tabs are light.

![Memory over time](memory-over-time.png)

## Each browser's tab sleeping

| Browser | Version | Setting used | What it does |
| --- | --- | --- | --- |
| Ravel (default) | 0.1.0-nightly.12, commit 13af707, Ladybird of 2026-12-22 | Defaults | Freezes a background tab after 2 min (no CPU, memory kept). Unloads it after 15 min, or sooner while Ravel is over 4 GB (memory freed, loads again when you come back) |
| Ravel (most aggressive) | the same build | `freeze_after = "30s"`, and for today's tabs `sleep = "unload"`, `unload_after = "15m"` | The same with freezing after 30 s |
| Chromium | 159.0.8154.58 (nixpkgs) | Memory Saver on, set to Maximum in its settings (off in a new profile) | Discards a tab after 2 h unused, so it keeps every tab loaded until then |
| Firefox | 162.0 (nixpkgs) | `browser.tabs.unloadOnLowMemory = true` (off by default on Linux) | Unloads tabs only when the system runs low on memory. It never did here: at least 12.9 GB was free |

## The most aggressive Ravel setting

**It gained nothing here.** Freezing after 30 seconds instead of 2 minutes ended at the same place, because
the 4 GB limit already unloads frozen tabs in both.

| | Default | Most aggressive |
| --- | --- | --- |
| Memory after 130 min alone | 0.66 GB | 0.67 GB |
| Average memory over those 130 min | 0.90 GB | 0.91 GB |
| Peak memory | 11.57 GB, none of it swapped | 12.48 GB, 6.4 GB of it swapped |
| Most swapped at any time | 2.1 GB | 6.8 GB of the machine's 7.8 GB of swap |
| Background CPU, last 5 idle min | 0.027% | 0.027% |
| Wake, median to first paint, and until it settles | 264 ms, 493 ms | 280 ms, 520 ms |
| Woken tabs back where left | 8 of 10 | 8 of 10 |

The peak was no lower. Tabs froze sooner, but a frozen tab's memory first goes to swap, and the swap nearly filled
up. Six times Ravel also gave low swap as a reason for unloading a tab. Freezing worked this time, so unlike
on December 16 this run can be compared.

## Tabs that did not come back as they were

| Browser | Tab | What was lost |
| --- | --- | --- |
| Ravel | DuckDuckGo | The sentence typed into the search field was gone after the tab loaded again. The same happened on December 16. Filed as RAV-266 |
| Ravel | YouTube | The page came back scrolled to the top |
| Ravel (most aggressive) | DuckDuckGo | The typed sentence, again |
| Ravel (most aggressive) | Wikipedia | The page came back 243 pixels further down, probably because a donation banner was gone |
| Chromium | GitHub | The page came back at another place |
| Firefox | YouTube | The video had stopped with an error, though the tab never slept |

The tabs that were only scrolled are judged by comparing pictures before and after, the same way for every
browser. YouTube and DuckDuckGo are judged by eye. The local test page, which reports its own state,
came back complete in every browser: scroll position, video time and typed text. In Ravel it had been unloaded, in
Chromium and Firefox it was still awake. YouTube's video never started in Ravel or Chromium from this address, so
these runs say nothing about resuming a YouTube video there.

## Was the comparison fair?

**No browser blocked ads, trackers or cookie banners.** Since December 19 Ravel blocks ads and trackers and hides cookie
banners by default. That would have given it lighter pages, so both were switched off in every Ravel run
here. As proof, the test page carried an address that looks like an ad script, one that looks like a tracker,
and a cookie banner. In every browser both loaded and the banner showed. Chromium and Firefox had no extensions.

**Nothing else disturbed the runs.** Each held the shared lock, one browser at a time, on a freshly started machine.
Everything that is not the browser used 1 to 2% of one core in the median, 12.5% at most, not counting the
kernel's own workers, which these raw files count too high, and the host took no time
away. The emergency memory guard never paused a browser.

**Other defaults that changed in Ravel since December 16**, and whom they favour:

| Change | Effect here |
| --- | --- |
| A memory limit, 15% of the machine's memory between 2 and 4 GB, on by default | Favours Ravel's memory strongly. Costs it wakes: most tabs load again |
| Unloading after 15 minutes instead of 30 | Favours Ravel's average memory. No effect after 130 minutes |
| Unloading before the machine starts swapping | None seen in the default run: all 95 early unloads were for the memory limit. It played a part 6 times in the aggressive run |
| Ad, tracker and cookie-banner blocking on by default | Would favour Ravel. Switched off here |
| "Smart resume" of videos, scroll position and typed text; login cookies kept across restarts | Can help Ravel's "back where left" |
| Playing videos move into a small window when you leave the tab | No clear effect: hardly any video played |
| Six days of Ladybird engine updates, including several requests over one connection and the engine's own memory allocator | Probably favours Ravel's memory per tab and opening time. Not measured separately |

Nothing changed in Chromium or Firefox. They are the same versions with the same settings.

**What still tilts the numbers:**

- **Firefox never got to unload.** It only does so when memory runs low, and a 32 GB machine had enough. The run on a
  machine acting as 16 GB is meant to test that.
- **Chromium waits two hours.** Its memory at the end is fair to compare. Its average is high because of that wait,
  which is how its strongest setting works.
- **The woken tabs were not in the same state.** All of Ravel's had been unloaded, 8 of Chromium's 10 discarded,
  none of Firefox's. Ravel against Chromium is the fair comparison.
- **First paint can be a placeholder.** The time until the page settles does not have that problem, and gives the same order.
- **The browsers ran one after the other, not side by side** (times in UTC): Ravel December 22, 23:39 to 02:06; Chromium December 23,
  02:10 to 04:39; Firefox 04:43 to 07:16; Ravel (most aggressive) 14:50 to 17:18. News pages and ads changed in between.
- **The pages were not the same size.** Every window was 1280 x 800, but Ravel's tabs are at the side: its page area was 964 x 786
  pixels, Chromium's 1279 x 712 and Firefox's 1280 x 715. Ravel also got the dark version of many pages.
- **Firefox ran with Mozilla's test settings.** It was driven through Firefox's own test interface, which among other things
  turns off lower priority for background tabs, tracking protection and safe browsing. That was read in Mozilla's current source and
  not checked in version 162. It is unlikely to explain the memory. The same list turns tab unloading off, but our setting
  wins over it: the running Firefox 162 reported it as on.
- **Ravel's tabs were in its saved session from the start**, not loaded, and each loaded when first shown. Chromium and Firefox
  opened a new tab for each site. The pace was the same.
- **Blocked pages.** From a data centre some sites show a block or check page instead of their own, counted by eye from the
  pictures. Nine did so in every run: Reddit, eBay, Reuters, Etsy, Old Reddit, Target, Tripadvisor, Forbes and Medium. On top of that came
  the New York Times and Bloomberg in Ravel (11 in all); the New York Times, AP News, IMDb and NBA in Chromium (13); IMDb and NBA in Firefox
  (11); the New York Times and NBA in the aggressive Ravel run (11). Such a page is usually lighter than the real one, so with all
  real pages every browser would probably use more memory while they are loaded. Chromium had two more of them than Ravel. YouTube opened, but asked Ravel and Chromium to prove they are
  no robot before playing. Blank after opening: none in Ravel (NBA in the aggressive run), Forbes and NBA in Chromium, NBA in Firefox.
- **No graphics card.** Every browser drew in software. Decoding video this way was over 40% of Firefox's background CPU.
- **Ravel was driven through its automation**, so its pictures show an "Assistant active" mark over the page.
- **One run each.** Small differences mean nothing. The two Ravel runs of this report ended within 2% of each other in memory.
- **The aggressive run was started twice.** The first start was stopped after 15 minutes to let a release test use the machine,
  and nothing of it was kept.

## What changed in the test itself

| Change | What it does to the numbers |
| --- | --- |
| The memory guard is 1 GB instead of 8 GB | Ravel's opening is no longer held back |
| Pages are scrolled with 40 presses of the Down arrow instead of 3 of Space | The probe page did not scroll with Space in Ravel. All browsers now do the same |
| "Back where left" compares pictures, the same way for every browser | Ravel gets a verdict on real sites; before, 9 of its 10 were "can't tell" |
| The harness's reading of Chromium's tab list no longer counts | It opened a page that cost Chromium up to 2.5 GB for some seconds. Its peak is 12.65 GB instead of 14.50, and on December 16 11.69 instead of 12.28 |
| Swap is counted in every chart | None of the browsers had swapped memory at the end this time. Ravel had up to 2.1 GB swapped while the sites were opening, and nothing was swapped at its peak |
| Other programs' CPU is recorded, and the ad decoys are checked | Shows that a run was undisturbed and unblocked |
| It waits for the machine's session services before starting | Ravel's freezing worked in every run. On December 16 it was off in the aggressive one |

The runs used harness 89cd191. The tables were made with a later version of the report script; the raw files are unchanged in
[raw/](raw/). The full browser logs and the before-and-after pictures of the 10 woken tabs are not in there, only on the machine
that ran the report.

## Bugs found on the way

- **RAV-266:** text typed into DuckDuckGo's search field is lost when Ravel unloads the tab.
- **RAV-267:** Ravel's automation says it pressed the Space key, but the page does not scroll.
- **RAV-75** (known): Ravel turns tab freezing off for the whole session if it starts a moment too early after
  the machine boots. The cause is now written on the card.
