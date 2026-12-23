# A normal day in Ravel and Helium on Erik's PC, 2026-12-22

One hour of ordinary use with 34 tabs: 4 busy ones (a film, a feed, a text editor, a long article) and 30 left alone.
Ravel ran first (10:21 to 11:19 PM), then Helium (11:21 PM to 12:24 AM), with the same pages, order and waits.

**In this one run, after an hour, Ravel held 1.52 GB and Helium 3.07 GB (49%), because Ravel had unloaded its 30 quiet
tabs and Helium had not. With Helium's quiet tabs put to sleep too, the two were level: 1.52 and 1.58 GB.** Any memory
Ravel used on the graphics card is not counted, so it may really be behind there. In the first 19 minutes or so it was the other
way round: Ravel used 44% more (minutes 6 to 16), although it had already unloaded 12 of its 30 quiet tabs to stay near its 4 GB limit.
Ravel also used about 3 times Helium's background CPU, although it probably had the graphics card to help and Helium didn't.

![Memory during the hour](memory-over-time.png)

## Results

Memory counts swapped-out memory at its full size. Swap on this PC is compressed memory, so it takes up less than
that. CPU is in percent of one core.

| | Ravel | Helium | Ravel as a share of Helium |
| --- | --- | --- | --- |
| **Reading an article, nothing else happening** (the everyday number) | **1.52 GB** | **3.07 GB** | **49%** |
| Watching the film | 1.65 GB | 3.19 GB | 52% |
| Everyday number, once Helium's quiet tabs sleep too (done by hand) | 1.52 GB | 1.58 GB | 96% |
| Minutes 6 to 16: Ravel with 18 of its 30 quiet tabs still loaded, Helium with all 30 | 4.07 GB | 2.82 GB | **144%** |
| Highest reading (one every 30 s) | 4.48 GB | 3.19 GB | **140%** |
| Average during the 40 minutes of use | 2.38 GB | 2.99 GB | 79% |
| Background CPU, reading an article | 4.4% | 1.4% | **3.2 times** |
| CPU while watching the film | 18.0% | 17.8% | about the same, but see [the graphics card](#can-it-be-trusted) |
| Average CPU during the 40 minutes of use | 20.3% | 10.0% | **2 times** |

With file memory counted once and in full, as if no other Ravel or Helium ran on the PC, the everyday numbers
are 1.53 GB and 3.10 GB (49%), and 1.61 GB for Helium with its quiet tabs asleep (95%).

## Where Ravel loses

- **The first 19 minutes or so.** In minutes 6 to 16 Ravel holds 4.1 GB and Helium 2.8 GB, and that flatters Ravel:
  it had gone over its own 4 GB limit while the tabs were opening, and unloaded 12 quiet tabs early to get back near it. So this is Ravel
  with 18 quiet tabs loaded against Helium with all 30; with all 30 loaded Ravel would have used more. About 2.2 GB of Ravel's is
  swapped out. That is no free win: swap here is compressed memory, so it still takes RAM. The run didn't record how well
  it compressed. Two looks at the whole PC after the run gave 2.9 and 3.5 to 1; at that rate Ravel took about 2.5 to 2.6 GB of
  real RAM, against Helium's 2.8 GB. It also fills swap.
- **Background CPU.** With one article on screen and nothing happening, Ravel uses 4.4% of a core, Helium 1.4%. Most
  of it is Ravel's page process, then its drawing process. All its other tabs were asleep. Why is not known yet.
- **Scrolling the feed costs more and more.** In the first round it took Ravel 23% of a core, in the eighth, 35
  minutes later, 80% (23, 35, 31, 33, 38, 47, 67, 80). Helium stayed between 13 and 19%. The key presses were the same every
  round, so they don't explain the growth. The film, typing and the article show no such growth. Filed as RAV-274.
- **CPU during use.** Twice Helium's on average, partly because of that feed. How the test presses keys in Ravel, through its
  automation, may add some; that was not measured. Work done in tab groups that came or went between two readings is not
  counted, so Ravel's true figure is higher, by an unknown amount.
- **Against a Helium whose tabs also sleep, Ravel has no real lead.** 1.52 against 1.58 GB is too close to call from one run.
- **Going back to a quiet tab.** Ravel had unloaded 12 of them within 6 minutes and all 30 after about 20, and an unloaded
  tab has to load again. Helium's were only
  frozen, so they were still in memory. How long that takes was not timed here.

## Helium's two numbers

Helium's Memory Saver was on, as on first install (Balanced), and put no tab to sleep within the hour. Its default is reported to be
4 hours, by a blog and not by Google. The raw files also show a value of 120 minutes; whether Balanced uses it is unknown,
but nothing was due within the hour either way. Chromium froze the quiet tabs by itself, which stops their work but keeps their memory. For the second
number the script put the quiet tabs to sleep by hand at the end; one of the 30 was back in memory when counted.

## Ad blockers were on

Both browsers ran as on first install, so both blocked ads: Ravel with its own blocker, Helium with its built-in uBlock Origin.
The 100-tab comparison runs with blockers off. Don't put these numbers in the same table.

## Can it be trusted

- Both runs finished. All 34 pages opened in both, and the browsers accepted all 1,672 key
  presses and typed notes each. The word counts in the text editor agree at the end.
- **Three of the 34 were a different page** (all compared by screenshot; a few others differed only in a cookie or donation panel). Amazon showed Helium a "continue shopping"
  page and IMDb a check for humans. TechCrunch showed Ravel only a wall: "Something went wrong. Disable your adblocker on
  TechCrunch". Each helps the browser that got the lighter page while that tab was in memory: Helium twice, in every row
  but the one with its tabs asleep, and Ravel once, until it unloaded that tab in the first 20 minutes or so.
- **Ravel probably had help from the graphics card; Helium did not.** An earlier copy of this page said the CPU drew
  everything. That was never checked, and is probably wrong for Ravel. The run didn't record it, but a short check
  afterwards, with the same packages and display, found Ravel's drawing and video processes with the NVIDIA card open and
  its driver loaded. Helium had no card open. How much work the card did is not known. So Ravel's CPU numbers may look
  better than they should, most of all for the film, and any memory it used on the card is missing from its totals.
  The film's stream quality was not recorded either.
- **The film ran on, hidden, during round 2, in both browsers.** The scene at that moment was so still that the script
  took it for stopped and didn't press pause. It was paused in round 3, half an hour before the film and
  everyday measurements. Round 2 is part of the 6 to 16 minute row and of the 40-minute averages, but matters little: without
  it, CPU during use is 19.7% against 9.4%, still about twice.
- **The PC was quiet.** Other programs used about half a core on average in both everyday measurements. The nightly Ladybird job and
  the small timers at 12:05 and 12:07 fell in Helium's run. Other programs stayed at their usual level through both of
  Helium's last measurements, so no effect shows. The busiest moment, 2 cores for half a minute, came at 12:02 AM, during ordinary use.
- About 17 GB of memory or more stayed available, and nobody touched the PC.
- **Cut off from Erik's own browsers:** checked at the start, after the use and at the end, in both; no problem found.
  Nothing was left running, and the temporary profiles are deleted.
- **The film was in its credits** by the end of the film measurement, with 22 seconds left in Ravel.
- **Ravel's page area is smaller** at the same window size (964 by 786 against 1271 by 729), as its tabs sit at the side. Helium had 22%
  more to draw.

## Not tested

One run per browser, on one evening, always Ravel first. No signed-in sites: Vimeo, DEV Community and StackEdit stand in for YouTube, a
social feed and mail or documents. No graphics memory, no
extensions beyond what comes built in, no old profile, no waking of sleeping tabs. No other browsers: this is
Ravel and Helium only.

## Versions and files

Ravel 0.1.0-nightly.12 (13af707) as installed, Helium 0.19.2.1 (Chromium 155), harness c162c36. Every setting and
the method: [normal-day.md](../normal-day.md). Full tables: [results.md](results.md). Raw files: `raw/`
(`raw/graphics-check.json` is an extract, made by hand, from the short check afterwards; that check's own files were not kept.
In it, play and pause also worked on the real film in both browsers, at the first press each time).
GB is 1024³ bytes.
