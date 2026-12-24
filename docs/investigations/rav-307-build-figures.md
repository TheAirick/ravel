# RAV-307: figures for every build, and the proof that they can be trusted

`scripts/bench/build-figures.sh` compares two Ravel builds on the cloud builder (method: `docs/benchmarking.md`,
"Figures for every build"). These three runs were made on Dec 23, 2026. The machine draws without a graphics card:
the figures only compare these Ravel builds with each other, never with other browsers or results from a PC.

The tables were worked out again from the saved runs after the first review. No figure and no verdict changed; the last
column is new. Every run is in `rav-307-build-figures/<run>/`, and
`python3 scripts/bench/build_figures.py report --dir <copy of that folder>` makes the table from it.

| Run | Speed part | Memory part | Whole command |
| --- | --- | --- | --- |
| Nightly 13 against nightly 12 | 5.7 min | 17.8 min | 29 min 39 s, about 5 of them waiting for its turn |
| Slowed-down nightly 12 against nightly 12 | 5.4 min | 17.8 min | 24 min 6 s |
| Nightly 12 against itself | 5.1 min | 18.0 min | 52 min 12 s, about 28 of them waiting for the machine's next start |

## Nightly 13 (aedd21c) against nightly 12 (13af707)

| Figure | This build | Last build | Change | Verdict | Can miss a loss under |
| --- | --- | --- | --- | --- | --- |
| Page speed (Speedometer 3.1, higher is better) | 10.94 (10.85 to 11.10) | 10.66 (10.49 to 10.77) | +2.6% | better | 3% |
| Start until the window shows its page and answers | 824 ms (784 to 870) | 961 ms (947 to 974) | -14.3% | better | 5% |
| New tab until you can type in it | 6.8 ms (6.7 to 7.0) | 6.7 ms (6.6 to 6.9) | +2.2% | about the same | 2.2 ms (33%) |
| Memory, 20 tabs just opened | 1545 MB (1523 to 1552) | 1825 MB (1823 to 1852) | -15.4% | better | 4% |
| Memory, 20 tabs settled, before unloading | 1476 MB (1469 to 1491) | 1705 MB (1700 to 1731) | -13.4% | better | 4% |
| Memory, after background tabs unloaded | 424 MB (400 to 430) | 446 MB (429 to 452) | -5.0% | about the same | 10% |
| Processor use, 20 tabs left alone (% of one core) | 0.07% (0.07 to 0.07) | 0.08% (0.07 to 0.09) | -11.8% | about the same | 0.07 points (92%) |

In both builds 19 of 20 tabs were frozen at "settled" and 19 were unloaded at the end. One warm-up turn was measured
again: the script took its own Speedometer for someone else's (fixed since, before the next run). The start times of
nightly 13 differed so much that a loss under 52 ms could not have shown.

## Old against old: nightly 12 (13af707) against itself

| Figure | This build | Last build | Change | Verdict | Can miss a loss under |
| --- | --- | --- | --- | --- | --- |
| Page speed (Speedometer 3.1, higher is better) | 10.56 (10.32 to 10.73) | 10.62 (10.51 to 10.70) | -0.5% | about the same | 3% |
| Start until the window shows its page and answers | 948 ms (927 to 969) | 958 ms (931 to 974) | -1.0% | about the same | 5% |
| New tab until you can type in it | 6.7 ms (6.5 to 6.9) | 6.7 ms (6.6 to 6.9) | -0.7% | about the same | 2.2 ms (33%) |
| Memory, 20 tabs just opened | 1830 MB (1804 to 1838) | 1831 MB (1808 to 1838) | -0.1% | about the same | 4% |
| Memory, 20 tabs settled, before unloading | 1703 MB (1680 to 1722) | 1710 MB (1688 to 1718) | -0.4% | about the same | 4% |
| Memory, after background tabs unloaded | 441 MB (417 to 446) | 439 MB (421 to 445) | +0.4% | about the same | 10% |
| Processor use, 20 tabs left alone (% of one core) | 0.08% (0.07 to 0.09) | 0.08% (0.07 to 0.09) | +1.3% | about the same | 0.07 points (92%) |

## Slower and heavier on purpose, against nightly 12 (13af707)

`rav-307-build-figures/handicap.patch` on nightly 12: every page process stands still for about a tenth of the time and
drags 12 MB along, the start takes 150 ms longer and 60 MB more, a new tab 20 ms longer. Never merge it.

| Figure | This build | Last build | Change | Verdict | Can miss a loss under |
| --- | --- | --- | --- | --- | --- |
| Page speed (Speedometer 3.1, higher is better) | 9.33 (8.99 to 9.45) | 10.62 (10.46 to 10.75) | -12.2% | worse | 3% |
| Start until the window shows its page and answers | 1224 ms (1200 to 1249) | 946 ms (935 to 994) | +29.4% | worse | 5% |
| New tab until you can type in it | 26.3 ms (26.1 to 26.6) | 6.7 ms (6.5 to 6.9) | +292.5% | worse | 2.2 ms (33%) |
| Memory, 20 tabs just opened | 2120 MB (2112 to 2132) | 1818 MB (1799 to 1849) | +16.6% | worse | 4% |
| Memory, 20 tabs settled, before unloading | 2018 MB (2011 to 2023) | 1705 MB (1698 to 1722) | +18.4% | worse | 4% |
| Memory, after background tabs unloaded | 509 MB (498 to 520) | 444 MB (425 to 452) | +14.7% | worse | 10% |
| Processor use, 20 tabs left alone (% of one core) | 96.12% (95.84 to 103.78) | 0.09% (0.09 to 0.11) | +104383.7% | worse | 0.07 points (76%) |

The extra process also kept Ravel from freezing its tabs (0 of 20 frozen, against 19), so they worked on in the
background. That is where the huge processor figure comes from; the note under the table reports it.

## What this shows, and what it doesn't

- **How small a change counts.** In these runs 2 to 2.6% for page speed, 2% for memory before unloading, 19 to 52 ms
  for the start, 2 ms for a new tab, 17 to 18 MB (4%) after unloading, and 0.05 points of processor use. Those are the
  smallest changes that *can* count, not the ones that will be seen: the runs of the two builds must also hardly overlap.
  Nightly 13's 22 MB less after unloading missed that. The next part says what is really seen.
- The slowed-down build was slowed a lot. No build with a change just above those limits was tried.
- **Swap.** Nothing is swapped out in the memory part. An earlier trial with swap gave 1454 to 1484 MB for nightly 13
  (1469 to 1491 without) and 1754 to 1770 MB for nightly 12 (1700 to 1731 without), so nightly 13's gain at "settled"
  may be slightly larger than the table says.
- **Counting.** Program files are counted once per Ravel, as if it were the only one running. With a single Ravel
  open this gave 1550.8 MB against 1550.9 MB of plain PSS, and 1489.5 against 1489.1 MB when settled.

## What "about the same" can hide

`rav-307-build-figures/can_miss.py` invents builds that are really worse by a known amount, with runs that differ as much
as nightly 12's did here, and judges them with the real rules. The share of tries in which the loss was called "about the
same" (the reviewer's own simulation gave nearly the same):

| Real loss | 2% | 3% | 4% | 5% | 6% | 7% | 8% | 10% |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Page speed | 64% | 8% | 0 | 0 | 0 | 0 | 0 | 0 |
| Start | 83% | 53% | 24% | 5% | 1% | 0 | 0 | 0 |
| Memory, just opened | 72% | 28% | 4% | 1% | 0 | 0 | 0 | 0 |
| Memory, settled | 70% | 18% | 2% | 0 | 0 | 0 | 0 | 0 |
| Memory, after unloading | 98% | 94% | 84% | 71% | 56% | 38% | 26% | 8% |

A new tab: 2.0 ms (30%) more is missed about half the time, 2.2 ms almost never. Processor use: 0.05 points more is missed
about half the time, 0.07 points in 2%.

- So a real 5% loss of memory after unloading is missed about two times in three, and only a loss of about 10% shows nine
  times in ten. Each table now says so, with a limit for each row.
- **Measuring more often doesn't help enough.** With 6 or 7 sessions instead of 5, a 5% loss after unloading would still be
  missed about 6 times in 10, and the machine has no room for more side by side. The limits were left as they are.
- Small losses add up: ten builds that each lose 2% never show. Comparing with a much older release now and then does show it.

## A Ravel that crashes, or can't be read

Until the first review, a Ravel that ended in the last 20 seconds counted as 0 MB, and so did memory that couldn't be read.
Neither happened in the runs above: every session has its processes and all 20 tabs at each point, and none is near zero.
Now either one fails the run, and so does a crashed page. Tried on the PC with a real nightly 12 and three test pages: left
alone it was measured as usual, all 12 processes read; with Ravel itself or one page killed in those last seconds, the
session failed and named the crash. Memory that can't be read was only tried with a stand-in program.
