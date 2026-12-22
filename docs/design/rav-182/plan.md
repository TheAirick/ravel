# RAV-182: a warmer first welcome

Open `welcome-mockup.html` and click through it. The grey bar on top is only for the mockup.

## Decisions for Erik

1. **Ribbon or strings?** I recommend **B, the ribbon**. It ends as your icon, it never sits behind the words, and its busiest screen costs well under half as much to draw.
2. **Which colours?** Everything is in Ravel's graphite and white until you pick one of the four palettes. I would keep the ribbon grey even then, because it turns into the grey icon.
3. **Is this the right AI choice?** Off by default. When on: "Look only" or "Look and act". Letting a helper use sites where you are signed in stays in Settings.
4. **OK to drop three things from the welcome?** Passwords, backup browser and browser layout all have sensible defaults, so they would live only in Settings.

## The flow: a hello and four choices

| Screen | What it asks | Compared with today |
| --- | --- | --- |
| Welcome | Nothing. Start, or Skip setup | New |
| 1. Make it yours | Light or dark, and which search engine | Kept, without the layout choice |
| 2. Bring your bookmarks? | Which browser to copy from, or start fresh | Was a small link on the last step |
| 3. Find anything with one shortcut | Ravel's own box, or the launcher you already use | Kept, in plainer words |
| 4. Use AI with Ravel? | Off, or on with a level | Was "Local Automation" |

"Not now" skips one step and leaves it as it was. "Skip setup" skips everything. Next and Start browsing work straight away, even while things are still moving.

## The two directions

- **A, many strings.** They fill the whole window behind a glass card. Each step pulls three of the twelve strings straight. At the end they gather into the R.
- **B, one ribbon.** Words on the left, one satin ribbon on the right. The calm spreads along it, so each step looks more like an R. Then it folds.

**Next** calms it a little. **Not now** calms it just as much, so skipping is never punished. **Back** loosens it again, a bit faster. **Skip setup** goes straight to the ending.

**The ending.** The last fold lands on the real icon, which is unchanged. The browser window opens out of the icon, and the icon shrinks to a small mark on the first start page. This takes about 2 seconds, less after Skip setup. Any key or click ends it at once.

Settings already has "Run setup wizard", so anyone who skipped can come back.

**Reduced motion.** One still, already calm picture per step, then the browser simply appears.

**When nothing changes, nothing is drawn.** I checked this in the mockup: no new frames while a step sits idle.

## What it costs to draw

At 1280 x 800. The times come from drawing without a graphics card, so use them only to compare A with B.

| | A, strings | B, ribbon |
| --- | --- | --- |
| Triangles | 23,040 | 2,800 |
| Welcome screen: area painted | 1.28 windows | 0.39 windows |
| Welcome screen: one frame | 61 ms | 23 ms |
| Same, simple graphics | 53 ms | 20 ms |
| Last choice, nearly calm: one frame | 15 ms | 22 ms |

So the ribbon costs about the same all the way through, while the strings start heavy and end light. The heavy start is what a weak computer would struggle with.

A also has to keep redoing the blur in its glass card while strings move behind it. B has no blur at all.

**Budget, as a target:** at most 2 ms of processor time and 3 ms of graphics time per frame on older built-in graphics. If frames run late, drop things in this order: shadows (and the twist on the strings), then sharpness while moving, then all movement (one still picture per step). With no graphics card, go straight to the still pictures.

## Building it in Qt Quick (not started)

- **How:** one custom drawing item (`QQuickRhiItem`, Qt 6.7 or newer) with its own depth and shadow pass. Plain QML shapes can't show a ribbon passing over itself with shadows. The shape follows from a few numbers per frame, so the graphics card can do nearly all the work.
- **Size:** medium. One new C++ item, about three small shaders, and a rewrite of the welcome screen (1,218 lines today) and its checks. A needs the same parts plus the blur.
- **Main risks:** that Qt drawing interface can change between Qt versions; the fold must still match if the icon is redrawn; other icon choices need their own ending, or a plain fade. I would build the ribbon alone first and measure it on a weak laptop before touching the welcome.
- **Needed for the words to be true:**
  - Turning AI on must also let the helper's own Space open ordinary websites. Today that is a second switch in Settings.
  - Open tabs come across only from Ardia. Other browsers bring bookmarks only.
  - Some launchers need a one-time hookup, which the welcome must do or explain.

## Not checked

Real graphics cards, weak laptops, other browsers than Chromium, screen readers and other languages. Browser names and counts in the mockup are made up.

## Pictures and sources

Stills are in `stills/`: every step for A and B, plus light mode, reduced motion, a 700-pixel window and both endings. The icon is `packaging/ravel.svg`, unchanged; NullBee's image list has no picture of it. NullBee images used: locked sidebar layout `01a26956-7e27-7296-b8e7-2e916d326fee`, locked craft and density `01a2695a-9b34-7195-bdb3-a840a0bb9afa`, and today's welcome (not locked) `01a28fa0-ceb7-72e8-96ea-8496eed6b0b2`.
