# RAV-182: a warmer first welcome (round 4, satin)

Open `welcome-mockup.html` and click through it, on a PC or a phone. The grey bar is only for the mockup (on a phone it sits below the window).

Already decided by Erik: **A, around the words**, and the **ending stays exactly as it is**. New in this round: the travelling ribbon is satin instead of metal, and it moves like cloth. The bar has two new switches, "Which satin" and "Violet light". B is still behind its switch.

## Decisions for Erik

1. **Is silk the right satin?** It is the default and my pick. Soft and Duchess are one click away.
2. **Grey only, or one violet light?** I would stay with grey. The ribbon turns into the grey icon, so the violet has to fade out just before the best moment. If the website keeps its violet, it is good to go here too.
3. **Is this the right AI choice?** Off by default. When on: "Look only" or "Look and act". Letting a helper use sites where you are signed in stays in Settings.
4. **OK to drop three things from the welcome?** Passwords, backup browser and browser layout have sensible defaults, so they would live only in Settings.

The four colour palettes can wait. Whichever you pick, I would keep the ribbon grey.

## The three satins, honestly

`stills/studies.webp` has them at rest and moving; `stills/close-up-old-new.webp` shows old next to new.

| | How it looks | My view |
| --- | --- | --- |
| **Silk** (default) | Broad shine that slides along slanted folds, with real depth | **Best.** Closest to the photos of satin, and it still has life when small |
| Soft matte | Even, quiet, hardly any shine | Safest, and the least like metal, but a little plain |
| Duchess | Heavy cloth, deep folds, strong light and dark | Handsome close up. In tight loops it starts to look like a tube |

- **Why the old one looked like metal:** about a third of it was almost pure white, the greys changed in steps, and it had a thin bright line along a perfectly stiff edge.
- **Now:** none of it is that white, mid greys carry most of it, the edges are soft and slightly slack, and fine threads show only close up. I threw out versions that looked like liquid metal, brushed steel, felt and hose.
- **Still true:** a silver-grey ribbon on black will always look a little like silver. Light mode and the violet both soften that.

## The flow, and what the ribbon does

| Screen | What it asks | A, around the words | B, at the side |
| --- | --- | --- | --- |
| Welcome | Nothing. Start, or Skip setup | Four loops, all different | A dancer's spiral |
| 1. Make it yours | Light or dark, and search engine | Three turns on the right, then under the words | Three wide petals |
| 2. Bring your bookmarks? | Copy from a browser, or start fresh | Two tall loops with the words between them | Two loops, one above the other |
| 3. Find anything with one shortcut | Ravel's own box, or your launcher | One wide loop with the words inside | One great loop |
| 4. Use AI with Ravel? | Off, or on with a level | One long line under the words | One easy wave |
| The end | Nothing | The R, then the browser | The same |

- **It moves like cloth now.** It slows down in the bends, its twist trails a little behind, and the loose end swings on and settles in about a second. A step takes 3 seconds. Buttons work at once, even while it moves.
- **Back** runs the same way in reverse. **Skip setup** goes straight to the ending.
- **It never crosses words or buttons.** I checked what is really drawn during every move, forward and back. With silk in A it always stayed more than 8 pixels away, and more than 12 at full size. The one exception is a very narrow 360-pixel phone, with 6 to 8. In B it was never within 16.
- **The ending is the same, frame for frame.** From the moment the ribbon reaches the R, every frame I compared matches the last round exactly, in dark and light and on a phone. The satin turns into the icon's look on the way there.
- **Staying on a step.** It drifts gently, rests about 8 seconds after arriving, and then nothing is drawn. It stops at once when the window is hidden.
- **Reduced motion.** One still picture per step, then the browser simply appears.

## What it costs to draw

Best of several tries at 1280 x 800, without a graphics card, on a busy computer. Old and new were timed in turns. Use the times only to compare columns.

| One frame | Old look | Silk |
| --- | --- | --- |
| A, welcome screen | 31 ms | 39 ms |
| A, last choice | 21 ms | 33 ms |
| B, welcome screen | 23 ms | 32 ms |
| B, last choice | 21 ms | 30 ms |
| A, welcome screen, simple graphics | 23 ms | 19 ms |

So silk costs a quarter to a bit over a half more than the old look. Soft, Duchess and the violet light cost about 10% more than plain grey silk here, which is within the noise. Simple graphics leaves out shadows and threads, and still looks like satin. The target stays at most 2 ms of processor time and 3 ms of graphics time per frame on older built-in graphics.

## What the new look needs from Ravel's own ribbon

The real ribbon exists (RAV-201) and took at most 0.13 ms a frame on an RTX 4070 Super. Nothing there was changed. The new look keeps the same triangles, passes and pictures. It needs:

- **Band shader** (`ribbon_band.frag`), all worked out per pixel, about a dozen waves and two small noise patterns:
  - the folds' slopes along and across the cloth, which now change the light;
  - a broad shine along the threads plus a soft second light from the lower right;
  - a duller edge, a faint glow where the cloth turns away, and fine threads that fade out when small or moving fast;
  - a smooth line through the eight greys instead of today's `smoothstep` between them, which makes the steps;
  - a soft limit near white, and the 16 shadow samples turned differently for each pixel.
- **Two new values per pixel:** the direction along the ribbon, and the distance from its head in half-widths. Folds must be tied to the head, or they stay still while the cloth moves.
- **New settings in `ribbon.glsl`:** 16 material numbers, the violet and its strength, and four live ones (twist lag, swing, hurry, and how far it has turned into the icon's look).
- **Today's satin must stay in the shader.** The way into the R uses it. Build it as separate versions (satin, simple satin, and the blend). With one shader for everything, computers without a graphics card worked out both looks for every pixel, and simple graphics saved nothing.
- **`RibbonMesh`:** twist lag, a small twist of its own, slack edges (none in tight bends) and the swinging end. Limit the twist smoothly; a hard limit makes corners.
- **`RibbonMotion`:** a pace table per track (slower in bends) and three small springs. The run into the R keeps its present timing.
- **`RibbonStill.cpp`** draws the still pictures without a graphics card and needs the same satin.

**Size:** medium: one shader rewritten, three C++ files extended, no new pieces. **Main risk:** weak built-in graphics, not measured yet for either look. If it is too slow, drop shadows and threads together, as simple graphics does here.

**Also needed for the welcome's words to be true:** turning AI on must also let the helper's own Space open ordinary websites; open tabs come across only from Ardia; and some launchers need a one-time hookup.

## Not checked

A real graphics card, a weak laptop, a real phone (only a phone-sized window), browsers other than Chromium, screen readers, bigger text and other languages. The distance to the words was not measured for Soft and Duchess above phone width. Browser names and counts in the mockup are made up.

## Pictures and sources

In `stills/`: every step for A and B, `studies`, `close-up-old-new`, `violet`, `movement-a` and `movement-b` (each row is one move, left to right), both endings, light mode, reduced motion, a 700-pixel window and `phone-a`. Satin was studied from photos on Wikimedia Commons (silver satin ribbon spools, blue charmeuse, an 1884 silk satin dress, satin bedding); none are included. The violet, `#6A5AE8`, comes from the leg of the R in the Platinum and Violet-Indigo icon. The icon is `packaging/ravel.svg`, unchanged. NullBee images used: locked sidebar layout `01a26956-7e27-7296-b8e7-2e916d326fee`, locked craft and density `01a2695a-9b34-7195-bdb3-a840a0bb9afa`, and today's welcome (not locked) `01a28fa0-ceb7-72e8-96ea-8496eed6b0b2`.
