# RAV-182: a warmer first welcome (round 2)

Open `welcome-mockup.html` and click through it, on a PC or a phone. The grey bar is only for the mockup (on a phone it sits below the window).

Erik chose **A, around the words**, and the ending stays exactly as it is. B is still behind the switch. New since then: the first screen is looser and uneven, and the mockup fits a phone held upright.

## Decisions for Erik

1. **Which colours?** Everything is graphite and white until you pick one of the four palettes. I would keep the ribbon grey even then, because it turns into the grey icon.
2. **Is this the right AI choice?** Off by default. When on: "Look only" or "Look and act". Letting a helper use sites where you are signed in stays in Settings.
3. **OK to drop three things from the welcome?** Passwords, backup browser and browser layout all have sensible defaults, so they would live only in Settings.

## The flow, and what the ribbon does

| Screen | What it asks | A, around the words | B, at the side |
| --- | --- | --- | --- |
| Welcome | Nothing. Start, or Skip setup | Four loops, all different sizes and heights: the most restless screen | A dancer's spiral |
| 1. Make it yours | Light or dark, and search engine | Three turns falling on the right, then under the words | Three wide petals |
| 2. Bring your bookmarks? | Copy from a browser, or start fresh | Two tall loops with the words between them | Two loops, one above the other |
| 3. Find anything with one shortcut | Ravel's own box, or your launcher | One wide loop with the words inside | One great loop |
| 4. Use AI with Ravel? | Off, or on with a level | One long line under the words | One easy wave |
| The end | Nothing | The R, then the browser | The same |

- **It moves like a train.** The whole journey is one fixed track. The front leads, the rest follows, and the ribbon never slides sideways or changes shape.
- **Next** and **Not now** send it on. **Back** runs the same track in reverse. **Skip setup** goes straight to the ending. Buttons work at once, even while it is moving.
- **It never crosses words or buttons.** The closest it came in my checks was 13 pixels, at seven window widths from a 390-pixel phone to full size, and 9 pixels on a very narrow 360-pixel phone. On a phone it slims to pass beside the words.
- **The ending.** The ribbon runs into the R in one go, tail last, and lands on the real, unchanged icon. The browser opens out of it. This takes about 2.5 seconds, less after Skip setup, and any key or click ends it.
- **Staying on a step.** It drifts gently, rests about 8 seconds after arriving, and then nothing is drawn. It stops at once when the window is hidden.
- **Reduced motion.** One still picture per step, then the browser simply appears.

Settings already has "Run setup wizard", so anyone who skipped can come back.

## What it costs to draw

At 1280 x 800, without a graphics card, on a busy computer. Use the times only to compare columns.

| | A, around | B, side | Old ball | Old strings |
| --- | --- | --- | --- | --- |
| Triangles | 3,200 | 3,200 | 2,800 | 23,040 |
| Welcome screen: area painted | 0.16 windows | 0.11 windows | 0.39 windows | 1.28 windows |
| Welcome screen: one frame | 31 ms | 25 ms | 36 ms | 103 ms |
| Same, simple graphics | 25 ms | 21 ms | not re-timed | not re-timed |
| Last choice: one frame | 25 ms | 25 ms | 32 ms | 26 ms |

All of these were timed again in one run, on a busier computer than last time, so every number is higher than before. A costs a little less than the old ball did. The drift adds up to 7 seconds of drawing per step that round 1 didn't have.

**Budget, as a target:** at most 2 ms of processor time and 3 ms of graphics time per frame on older built-in graphics. If frames run late, drop the drift and shadows first, then sharpness while moving, then all movement. With no graphics card, go straight to the still pictures.

## Building it in Qt Quick (not started)

- **How:** one custom drawing item (`QQuickRhiItem`, Qt 6.7 or newer) with its own depth and shadow pass. Plain QML shapes can't show a ribbon passing over itself with shadows. The track is worked out once per window size. After that, moving the ribbon changes only two numbers per frame: where its front is and where its tail is.
- **Size:** medium. One new C++ item, about three small shaders, and a rewrite of the welcome screen (1,218 lines today) and its checks.
- **Main risks:**
  - That Qt drawing interface can change between Qt versions.
  - A is laid out around the words, so longer translations or bigger text need room.
  - The R must be matched again if the icon is redrawn, and other icon choices need their own ending or a plain fade.
- **First step:** build the ribbon alone and measure it on a weak laptop before touching the welcome.
- **Needed for the words to be true:**
  - Turning AI on must also let the helper's own Space open ordinary websites. Today that is a second switch in Settings.
  - Open tabs come across only from Ardia. Other browsers bring bookmarks only.
  - Some launchers need a one-time hookup, which the welcome must do or explain.

## Not checked

A real phone (only a phone-sized window), real graphics cards, weak laptops, other browsers than Chromium, screen readers, bigger text and other languages. Browser names and counts in the mockup are made up.

## Pictures and sources

In `stills/`: every step for A and B, `movement-a` and `movement-b` (each row is one move, left to right), both endings, light mode, reduced motion and a 700-pixel window, plus `phone-a` for A on a phone. Round 1, with the strings and the ball, is in the git history. The icon is `packaging/ravel.svg`, unchanged. NullBee images used: locked sidebar layout `01a26956-7e27-7296-b8e7-2e916d326fee`, locked craft and density `01a2695a-9b34-7195-bdb3-a840a0bb9afa`, and today's welcome (not locked) `01a28fa0-ceb7-72e8-96ea-8496eed6b0b2`.
