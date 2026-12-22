# RAV-182: a warmer first welcome (round 2)

Open `welcome-mockup.html` and click through it. The grey bar on top is only for the mockup.

New in this round: one long ribbon instead of the ball, and the strings are gone. The words, the four choices and the ending are the same, plus Perplexity and a custom search engine under More.

## Decisions for Erik

1. **Around the words, or at the side?** I recommend **A, around the words**. It is the long ribbon you described: it uses the whole window, and each step is a real journey. B is calmer and a little lighter to draw.
2. **Which colours?** Everything is graphite and white until you pick one of the four palettes. I would keep the ribbon grey even then, because it turns into the grey icon.
3. **Is this the right AI choice?** Off by default. When on: "Look only" or "Look and act". Letting a helper use sites where you are signed in stays in Settings.
4. **OK to drop three things from the welcome?** Passwords, backup browser and browser layout all have sensible defaults, so they would live only in Settings.

## The flow, and what the ribbon does

| Screen | What it asks | A, around the words | B, at the side |
| --- | --- | --- | --- |
| Welcome | Nothing. Start, or Skip setup | Four loops, one near each corner | A dancer's spiral |
| 1. Make it yours | Light or dark, and search engine | Three turns falling on the right, then under the words | Three wide petals |
| 2. Bring your bookmarks? | Copy from a browser, or start fresh | Two tall loops with the words between them | Two loops, one above the other |
| 3. Find anything with one shortcut | Ravel's own box, or your launcher | One wide loop with the words inside | One great loop |
| 4. Use AI with Ravel? | Off, or on with a level | One long line under the words | One easy wave |
| The end | Nothing | The R, then the browser | The same |

- **It moves like a train.** The whole journey is one fixed track. The front leads, the rest follows, and the ribbon never slides sideways or changes shape.
- **Next** and **Not now** send it on. **Back** runs the same track in reverse. **Skip setup** goes straight to the ending. Buttons work at once, even while it is moving.
- **It never crosses words or buttons.** The closest it came in my checks was 16 pixels, at five window widths.
- **The ending.** The ribbon runs into the R in one go, tail last, and lands on the real, unchanged icon. The browser opens out of it. This takes about 2.5 seconds, less after Skip setup, and any key or click ends it.
- **Staying on a step.** It drifts gently, rests about 8 seconds after arriving, and then nothing is drawn. It stops at once when the window is hidden.
- **Reduced motion.** One still picture per step, then the browser simply appears.

Settings already has "Run setup wizard", so anyone who skipped can come back.

## What it costs to draw

At 1280 x 800, without a graphics card, on a busy computer. Use the times only to compare columns.

| | A, around | B, side | Old ball | Old strings |
| --- | --- | --- | --- | --- |
| Triangles | 3,200 | 3,200 | 2,800 | 23,040 |
| Welcome screen: area painted | 0.19 windows | 0.11 windows | 0.39 windows | 1.28 windows |
| Welcome screen: one frame | 22 ms | 17 ms | 20 ms | 57 ms |
| Same, simple graphics | 15 ms | 12 ms | not re-timed | not re-timed |
| Last choice: one frame | 15 ms | 15 ms | 20 ms | 15 ms |

So the long ribbon costs about the same as the ball did. The drift adds up to 7 seconds of drawing per step that round 1 didn't have.

**Budget, as a target:** at most 2 ms of processor time and 3 ms of graphics time per frame on older built-in graphics. If frames run late, drop the drift and shadows first, then sharpness while moving, then all movement. With no graphics card, go straight to the still pictures.

## Building it in Qt Quick (not started)

- **How:** one custom drawing item (`QQuickRhiItem`, Qt 6.7 or newer) with its own depth and shadow pass. Plain QML shapes can't show a ribbon passing over itself with shadows. The track is worked out once per window size. After that, moving the ribbon changes only two numbers per frame: where its front is and where its tail is.
- **Size:** medium. One new C++ item, about three small shaders, and a rewrite of the welcome screen (1,218 lines today) and its checks.
- **Main risks:**
  - That Qt drawing interface can change between Qt versions.
  - A is laid out around the words, so longer translations or bigger text need room. B is safer there.
  - The R must be matched again if the icon is redrawn, and other icon choices need their own ending or a plain fade.
- **First step:** build the ribbon alone and measure it on a weak laptop before touching the welcome.
- **Needed for the words to be true:**
  - Turning AI on must also let the helper's own Space open ordinary websites. Today that is a second switch in Settings.
  - Open tabs come across only from Ardia. Other browsers bring bookmarks only.
  - Some launchers need a one-time hookup, which the welcome must do or explain.

## Not checked

Real graphics cards, weak laptops, other browsers than Chromium, screen readers, bigger text and other languages. Browser names and counts in the mockup are made up.

## Pictures and sources

In `stills/`: every step for A and B, `movement-a` and `movement-b` (each row is one move, left to right), both endings, light mode, reduced motion and a 700-pixel window. Round 1, with the strings and the ball, is in the git history. The icon is `packaging/ravel.svg`, unchanged. NullBee images used: locked sidebar layout `01a26956-7e27-7296-b8e7-2e916d326fee`, locked craft and density `01a2695a-9b34-7195-bdb3-a840a0bb9afa`, and today's welcome (not locked) `01a28fa0-ceb7-72e8-96ea-8496eed6b0b2`.
