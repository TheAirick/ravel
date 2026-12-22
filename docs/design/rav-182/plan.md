# RAV-182: a calm setup, and the ribbon only at the end (round 5)

Open `welcome-mockup.html` and click through it, on a PC or a phone. The grey bar is only for the mockup: it switches the computer between dark and light, turns on reduced motion, starts over, or plays the ending.

**What changed.** The satin looked dirty, so it is gone, with the violet and layout B. The setup screens have no ribbon at all. After the last step, or Skip setup, the ribbon is seen for the first and only time: it sweeps in, folds into the R, and the R opens into the browser. It has the look from round 3, the one you called perfection.

## Decisions for Erik

1. **No icon on the first screen?** You said it may be there, small. I left it out: the icon is the R, so showing it first gives the ending away. The words are very large instead.
2. **Is this the right AI choice?** Off by default. When on: "Look only" or "Look and act". Letting a helper use sites where you are signed in stays in Settings.
3. **OK to drop three things from the welcome?** Passwords, backup browser and browser layout have sensible defaults, so they would live only in Settings.

The four colour palettes can wait. I would keep the ribbon grey with all of them.

## The setup

| Screen | What it asks |
| --- | --- |
| Welcome | Nothing. Start, or Skip setup |
| 1. Make it yours | Match my computer, dark or light; and the search engine |
| 2. Bring your bookmarks? | Copy from a browser, or start fresh |
| 3. Find anything with one shortcut | Ravel's own box, or your launcher |
| 4. Use AI with Ravel? | Off, look only, or look and act |

- **It is shaped like Ravel.** The list of steps sits where the sidebar will be, and the questions sit on the page. That fills a large window with something useful, not decoration.
- **Your answers show at once.** The list says what you picked, and each line takes you back to that step. Dark and Light change the whole window as you pick.
- **The questions are one narrow column**, centred where the R will land. The buttons never move between steps.
- **Small windows** (under about 860 pixels) have no list, only "1 of 4" and Skip setup above the words. On a phone the first screen's words sit low, near the thumb.
- **Motion is plain:** the list slides in once after Start, and the words fade. When you do nothing, nothing is drawn.

## The ending

- **One sweep.** The ribbon comes in at the top right, runs down, along the bottom and up the left, then into the R. It is one big turn, the same way round as the R's own curve, and it only gets faster until the R begins to form.
- **Time:** about 1.7 to 1.9 seconds for the ribbon, depending on the window, then 0.9 for the browser to open. Any key or click ends it at once.
- **The R forms as in round 3.** At full size and phone size the ribbon is in the same place in every frame I compared, and only the smoothing of edges differs. At 700 pixels wide it starts within one pixel of round 3 and ends the same.
- **Reduced motion, or no graphics card:** the icon fades in, stays about a second, and the browser fades in.

## What Ravel's own ribbon no longer needs

Ravel already has a tested ribbon (RAV-201) that could travel between all five steps. Nothing there was changed. Now it only has to do one run, so much of it can go. This is from reading the code; I have not tried removing anything.

| Part of `shell/src/ribbon` and its QML | Can go | Stays |
| --- | --- | --- |
| `WelcomeTracks.js` | The figures for the five steps | One sweep, wide and narrow |
| `RibbonTrack` | Pieces and rest points, joins outside the window, over and under crossings, the short way for Skip setup, `mapTo` | The smooth curve, slimming in bends, the R itself |
| `RibbonMotion` | Drifting, Back, changing direction, `lifts`, `jump`, `moveTo` | One fixed run, plus the smooth join before the R |
| `RibbonStill` | The still pictures drawn without a graphics card | The icon drawing the ribbon turns into, and the greys |
| `RibbonItem` | Step-down when frames are late, simpler bends, stills per step, carrying a run over a resize | Working out the track just before the end; the graphics card check |
| `RibbonTestScreen`, `--verify-ribbon` and the other ribbon checks | Everything about steps, stills and step-down | Checks of the ending |
| `RibbonMesh`, `RibbonLayer`, the shaders, `WelcomeRibbon.qml` | The height per figure; showing a step | The rest, as it is |

- **Step-down can go** because the run lasts under two seconds. If the computer can't keep up, end the run and fade in the icon. That small rule must be added.
- **A resize during the ending** opens the browser at once.
- **The order of layers matters:** the browser opens above the ribbon, so it covers the R as the icon shrinks.

**Cost:** nothing on the setup screens. In the ending, the look is the one already measured in Ravel: at most 0.13 ms a frame on an RTX 4070 Super, against a limit of 3 ms. Older built-in graphics are not measured yet.

**Also needed for the welcome's words to be true:** turning AI on must also let the helper's own Space open ordinary websites; open tabs come across only from Ardia; and some launchers need a one-time hookup.

## Checked, and not checked

Checked in Chromium: every button and choice, Back, Skip setup, keys, resizing during the ending, reduced motion and no graphics card, at seven window sizes from phone width to 1440 pixels, with light mode at three of them. Nothing is drawn on any step, and nothing goes to the network.

Not checked: a real phone, a real graphics card or a weak laptop, other browsers, screen readers, bigger text and other languages. How smooth it feels has to be judged by eye. Browser names and counts are made up.

## Pictures and sources

In `stills/`: the five screens and the browser, `light`, `large-window`, `small-window`, `phone`, `phone-light`, `ending`, `ending-light` and `reduced-motion`. The studies of satin, violet and layout B are only in this branch's history (commit `d1fb489`). The icon is `packaging/ravel.svg`, unchanged. NullBee images used: locked sidebar layout `01a26956-7e27-7296-b8e7-2e916d326fee`, locked craft and density `01a2695a-9b34-7195-bdb3-a840a0bb9afa`, and today's welcome (not locked) `01a28fa0-ceb7-72e8-96ea-8496eed6b0b2`.
