# RAV-63 "normal day": how it is measured

The 100-tab showcase asks what a pile of tabs costs. This test asks what an ordinary hour costs on Erik's
own PC: 4 tabs in use, 30 left alone, Ravel first and then Helium. Each run gets a dated folder here
(`<date>-normal-day`) with its results and raw files. This page is the method.

Runs so far: [2026-12-22](2026-12-22-normal-day/README.md).

```sh
scripts/bench/tab-showcase/normal-day.sh --ravel /nix/store/…-ravel-0.1.0 --ravel-rev <commit> --report
```

It takes 2 hours 10 minutes for both browsers and ends by 02:30 at the latest (`--stop-by`). `--test` is a
short, light check of the script itself.

## The hour, on a fixed clock

| Minutes | What happens |
| --- | --- |
| 0 to 1 | Start with an empty profile. Prove the browser is cut off from Erik's own session. |
| 1 to 7 | Open 30 quiet tabs, then the 4 busy ones, one every 10 seconds. |
| 7 to 47 | Ordinary use: 8 rounds of 5 minutes. Watch the video (1 min), scroll the feed (75 s), write in the text editor (1 min), read the article (105 s). The quiet tabs are never touched. |
| 47 to 51 | **Video window:** 3 minutes with the video playing, hands off. |
| 51 to 60 | Pause the video, show the article, wait 3 minutes. Then the **background window**: 5 minutes, hands off. This is the everyday number. |
| Helium only, 5 more | The quiet tabs are put to sleep by hand and measured again (see below). |

The pages are in `scripts/bench/tab-showcase/normal-day.tsv`. The 30 quiet ones are from the 100-site list.
Nothing signs in, so three of the busy tabs are stand-ins:

- **Video:** Sintel, a 15-minute film, on Vimeo instead of YouTube. In a test here YouTube played in Ravel, but in Helium
  it broke off after 17 seconds with "Something went wrong".
- **Feed:** DEV Community, instead of a social feed that needs an account.
- **Web app:** the StackEdit text editor, instead of mail or an online document.
- **Article:** Wikipedia's page on Linux. The real thing.

Both browsers get the same actions: the down arrow key to scroll, a click on the player's button to play or
pause (after one up arrow key, as a page may only start sound after a real key press), and typed text.

## Helium's Memory Saver doesn't act within an hour

Helium has Memory Saver on from the first start, set to Balanced. Chromium's Balanced is reported to put a tab to
sleep after [4 hours unused, Moderate after 6 and Maximum after 2](https://thetabextension.com/blog/is-chrome-memory-saver-good);
[Google's help page](https://support.google.com/chrome/answer/12929150?hl=en) gives no hours. Our December 17 run saw
Maximum act at 2 hours. No setting acts inside an hour, so the fair answer is two Helium numbers from the same run:

1. **As it is after an hour:** Helium's normal setting, no tab put to sleep by Memory Saver. Chromium does freeze some
   hidden tabs by itself, which stops their CPU use but gives little memory back; the report says how many.
2. **As it will be once the saver has acted:** the 30 quiet tabs are put to sleep through Chromium's own tab page
   (chrome://discards), then measured again. This is the number Ravel has to beat on a longer day.

Ravel freezes a hidden tab after 2 minutes and unloads it after 15, so its quiet tabs do sleep within the hour.

## Settings

| | Ravel | Helium |
| --- | --- | --- |
| Settings | as on first install | as on first install |
| Tab sleeping | freeze after 2 min, unload after 15 min, memory budget automatic (4 GB on this PC) | Memory Saver on, Balanced |
| Ad blocker | its own, **on** (first-install setting), cookie banners hidden | its own uBlock Origin, **on** (first-install setting) |
| Changed for the test | automation on, for the 4 busy sites only, so the script can scroll and click; media keys off | DevTools pipe, so the script can scroll and click; welcome page skipped; passwords in the profile, not the keyring; the page that lists sleeping tabs unlocked |
| Window | 1280 by 800, private X display | the same |

The ad blockers differ from the 100-tab run, where every browser runs without one. Don't mix the two tables.

## What is counted

- **Memory:** PSS plus swapped-out memory (SwapPss) over all of the browser's processes, as in the 100-tab run.
  Swapped-out memory counts at its full size. Swap on this PC is compressed memory, so it really takes about a third of that.
- **The same memory, counted once:** PSS shares a page out among every process that maps it. Erik's own Ravel comes from
  the same package, and so does the Helium that RunicOS runs, so both test browsers look lighter than they
  would alone. The report also gives a total in which each file page counts once and in full.
- **CPU:** the CPU time of every cgroup the browser's processes are in, in percent of one core.
- **Other programs:** the CPU everything else used, so a disturbed window shows.

## How it stays out of Erik's way

- **Own everything:** its own home, config, data, state, cache and runtime folders, so its own sockets. A filter on
  the session D-Bus lets through only systemd, which Ravel's tab freezer needs; the keyring, notifications and media keys
  are out of reach. Ravel also connects to the PC's system D-Bus, which is not part of Erik's session. Sound goes to a private sound server with no speakers, which plays in real time. (In an early test Helium had a
  sound device that swallowed sound at once, and its videos ran about 20 times too fast.) The display is a private Xvfb.
- **Proved, not assumed:** at the start, after the use and at the end the script reads `/proc` for every process of the
  test browser. It stops if one is in a foreign cgroup, has a file of Erik's Ravel or Helium or a real
  sound card open, or is connected to a socket of Erik's session. The proof is in `results.json` under `isolation`.
- **It waits for a quiet PC:** no builds or benchmarks, load under 3, 14 GB available and 2 GB of free swap, nobody at the keyboard for 5 minutes.
- **It stops at once** when the keyboard or mouse is used, when available memory falls under 8 GB, or at the time
  limit. One knock on the desk (a single input, over within 5 seconds) doesn't count. In the 2026-12-22 run a stop could
  still get lost while a page was opening or a key was being pressed; that is fixed, and `test_normal_day.py` proves it offline.
- **It cleans up:** it ends only processes and scopes it wrote down as its own, and deletes the profiles.

One thing any Ravel does when it starts: it clears tab groups left behind by a Ravel that has crashed. It never touches
those of a running Ravel.

## Not covered

One run per browser, on one evening. The private display doesn't keep a browser off the graphics card:
Ravel opens it, Helium doesn't. New runs list what each had open, in `results.json` under `isolation`. No signed-in sites, extensions or
long-lived profile. No waking of sleeping tabs (the 100-tab run times that). Graphics memory isn't counted.
