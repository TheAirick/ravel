# RAV-201: the welcome ribbon by itself, in Qt

**Answer: yes, build the full welcome this way.** The ribbon looks like the mockup, moves like it and ends as the real icon. It never holds up the window, and it draws nothing when it rests. One thing must still be measured first: how long a frame takes on real graphics cards, above all on a weak laptop. The command for that is below.

Nothing a person can reach has changed. The welcome is untouched, and the ribbon opens only with a developer flag.

## Next to the mockup

With the final tracks, including the looser first screen (design commit 30cb333). Left the approved mockup, middle ours, right the difference made four times stronger.

![Every step at rest](rav-201-welcome-ribbon/steps.webp)
![On the way, the last row going back](rav-201-welcome-ribbon/on-the-way.webp)
![The ending, from the last step and after Skip setup](rav-201-welcome-ribbon/ending.webp)
![The browser opens out of the icon](rav-201-welcome-ribbon/opening.webp)
![Close up](rav-201-welcome-ribbon/close-up.webp)

- 44 moments compared in each of four settings: 1280x800, 1440x900, 900x760, and 1280x800 on a double-density screen. On average a pixel differs by at most 0.25 out of 255. At most 0.2% of pixels differ by more than 24.
- The track is the same to within 0.0004 px. The icon lands within 0.03 px of where the mockup puts it.
- What still differs, all on purpose:
  - Edges are smoother.
  - The mockup has small dark smudges where the ribbon shades itself. Ours doesn't.
  - In the mockup the start page shines through the icon for about a tenth of a second, just after the ribbon lands. Ours keeps the R solid while the icon appears around it. The timing is the same.

## How it is drawn, and why not `QQuickRhiItem`

`QQuickRhiItem` exists in every Qt we ship on: Ravel needs 6.8 or newer, Nix has 6.12, the KDE Flatpak runtime 6.10, and Arch the newest. The problem is what goes inside it. Those drawing classes (`QRhi`) are marked private in Qt's libraries, with no promise that they stay the same between versions. Our prebuilt Arch package uses the system's Qt, so an ordinary system update could have crashed the very first welcome.

So the ribbon uses Qt Quick's public drawing classes (`QSGGeometryNode`, `QSGMaterialShader`) and three small shaders. It looks as good and needs less: no depth buffer and no multisampling. The ribbon's pieces are painted from far to near, and the shader smooths its own edges.

Tracks are plain data in one file, `shell/qml/components/WelcomeTracks.js`. The drawing code knows nothing about them. The five parts are track, motion, shape, drawing, and the item that keeps time.

## When it draws, and when it doesn't

Frames counted by `--verify-ribbon`:

| Situation | Frames |
| --- | --- |
| At rest | 0 in 1 second |
| Window hidden | 0 in half a second; at rest on the right step when it comes back |
| Reduced motion | up to 3 for a new step, then 0 |
| No graphics card | up to 4 allowed for a new step (2 seen), then 0 |
| After the ending | 0 |

A change of mind in the middle of a run (Next, then Back) moves the front by 0.03 px at most from where it would have been. A resize or a new screen scale in the middle of a run: no jump.

## When the computer can't keep up

If 8 of the last 12 frames took longer than 25 ms, one thing is given up, in the order asked for. The first half second doesn't count.

1. The slow drift and the shadows. This is nearly all of the saving.
2. Sharpness while moving: 600 pieces instead of 1,600. It looks the same but for a few edge pixels.
3. Movement: one still picture per step.

**A change from the plan:** step 2 was going to be a lower resolution. I built that and measured it, and it was *slower* (18 ms against 10 ms at 2560x1440, on a busy PC), because the low-resolution picture has to be laid over the whole window. The simpler shape does save, but only a little, and only processor time.

With no graphics card it goes straight to the still pictures, drawn on a background thread. They look the same as the graphics card's.

## Numbers

**These are from a processor pretending to be a graphics card** (llvmpipe, 8 shared cores). Use the graphics column only to compare rows. Times are ms per frame, middle / slowest 5%, from the real Ravel program on a fairly quiet PC.

| Window | What | Processor | Graphics (pretend) |
| --- | --- | --- | --- |
| 1280x800 | the same window, no ribbon | 0.05 / 0.07 | 0.5 / 1.2 |
| | first way in | 0.94 / 1.07 | 4.3 / 6.9 |
| | into the icon | 0.81 / 0.97 | 3.5 / 3.9 |
| | no drift or shadows | 0.45 / 0.55 | 1.9 / 2.3 |
| | simpler while moving | 0.21 / 0.26 | 1.2 / 1.5 |
| 2560x1440 | the same window, no ribbon | 0.07 / 0.08 | 1.8 / 2.1 |
| | first way in | 1.04 / 1.18 | 8.3 / 11.5 |
| | into the icon | 1.03 / 1.17 | 8.7 / 12.9 |
| | no drift or shadows | 0.45 / 0.53 | 3.1 / 3.6 |
| | simpler while moving | 0.24 / 0.31 | 2.8 / 3.4 |
| 3440x1440 | the same window, no ribbon | 0.08 / 0.11 | 2.1 / 2.4 |
| | first way in | 1.08 / 1.21 | 9.8 / 11.8 |
| | into the icon | 1.07 / 1.24 | 9.3 / 12.3 |
| | no drift or shadows | 0.47 / 0.56 | 4.2 / 7.3 |
| | simpler while moving | 0.25 / 0.32 | 3.5 / 5.4 |

Processor time is inside the plan's 2 ms. With other builds running on the same PC, processor times rose to at most 2 ms and the pretend graphics times roughly tripled; the order of the rows stayed the same.

**Starting up.** The window's first frame comes first; the ribbon starts after it. The track takes 3 to 4 ms on a background thread (up to 17 ms on a busy PC). The first ribbon frame is slow while the shaders are being prepared: 127 ms the first time here, 24 to 41 ms after that, and up to 200 ms on a busy PC. The window is already there by then, and the ribbon is still outside it. A still picture takes 70 to 300 ms, also in the background.

**Memory.** Graphics memory, calculated from the picture sizes: 10, 35 and 46 MB at the three sizes, only while the welcome is open. The whole test program grew by about 70 MB at each size. That includes the pretend graphics card's own memory, so it is an upper limit.

## Not measured

- **The full test on the cloud machine has not been run.** It is planned after the review and before any merge. Everything below was checked on one PC only.
- Any real graphics card: frame times, the first slow frame, memory.
- How smooth it looks to the eye on a real screen.
- A weak laptop, which is what the budget (3 ms of graphics time) is about.
- Moving the window between real screens with different scales. The code path is tested, but with a pretend scale.

**One command for Erik's PC, for later.** It shows no window, doesn't touch any Ravel data, and takes well under a minute:

```sh
cd ~/orca/workspaces/ravel/rav-201-welcome-ribbon && nix develop --command ./build/shell/ravel-shell --ribbon-bench
```

To look at it by hand, use `--ribbon-test` instead. That opens a window; the keys are written in it.

## Before the full welcome

- Run the command above on Erik's PC and on one weak laptop. If graphics time is over 3 ms there, make the soft shadow smaller first; it is the largest part.
- The welcome must give the ribbon the box its words need. Bigger text or longer translations need a larger box, and that hasn't been tried.
- If the icon is redrawn, the run into the R has to be matched again.

## Checks

`ravel-welcome-ribbon-tests` covers tracks at 8 window sizes, motion, the ending and the still pictures. `ravel-shell --verify-ribbon` covers motion, rest, hidden, reduced motion, no graphics card, resize, scale, the ending and slow computers. `--ribbon-shots=<folder>,1280x800,2` saves the pictures used above.

On this PC, without a screen: all 32 C++ tests, all 36 gates in AGENTS.md and the formatting, lint, pin and release-note checks pass. In the Rust tests everything passes except one end-to-end test that fails now and then. It fails the same way in a build without the ribbon, and is filed as RAV-203.
