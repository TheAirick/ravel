# RAV-53 built clips (batches 1a and 1b)

Recorded from the real shell with `ravel-shell --record-motion <scenario> --out <dir>`
(offscreen, basic render loop, animation clock stepped exactly 1000/120 ms per frame), so every
run gives the same frames. Bounce = Subtle, motion = Full, window 1280 × 800.

| File | What it shows |
|---|---|
| `01-active-pill-glide-side-by-side.mp4` | Mockup 01 (left) next to the built shell (right), real speed, same timeline: t1 active, picks t4 at 520 ms, t2 at 1350 ms, t6 at 2150 ms, t1 at 2950 ms. One shared pill glides 165 ms on emilEaseOut |
| `01-active-pill-glide-side-by-side-slow.mp4` | The same at quarter speed |
| `01-active-pill-glide.mp4`, `-slow.mp4`, `.gif` | The built clip alone |
| `02-press-spring-side-by-side.mp4` | Mockup 02 (left) next to the built shell (right), real speed, same timeline: press t3 at 600 ms (held 220 ms), the Essential at 1500 ms (140 ms), t2 at 2350 ms (210 ms). Each press opens its tab on the press; the row (0.985) or tile (0.97) presses on the critical spring and comes back on the Bounce spring; the pill glides to t3, fades out for the Essential and fades in at t2 |
| `02-press-spring-side-by-side-slow.mp4` | The same at quarter speed |
| `02-press-spring.mp4`, `-slow.mp4`, `.gif` | The built clip alone |
| `03-sidebar-hide-show-side-by-side.mp4` | Mockup 03 (left) next to the built shell (right), real speed, same timeline: dock 450 ms, hover reveal 1450 ms, hover hide 2550 ms, dock back 3250 ms |
| `03-sidebar-hide-show-side-by-side-slow.mp4` | The same at quarter speed |
| `03-sidebar-hide-show.mp4`, `-slow.mp4`, `.gif` | The built clip alone (real speed / quarter speed / GIF) |
| `13-toast.mp4`, `-slow.mp4`, `.gif` | Toast arrives on the pop spring (rises 8 px, 0.96 → 1), a repeat of the same message jumps to `Motion.jumpScale`, then it leaves (fade + 0.98) |

There is no toast mockup in `../clips`, so the toast clip has nothing to sit beside.

The built row clips use the harness's row fixture: six `data:` pages titled with mockup 01's tab
names, plus one Essential ("Mail"), under the session's own tab (its start page, "Ravel — Start"),
so the rows sit one row lower than in the mockups. The harness waits for the pages to load before
it records, so the rows show those titles from the first frame. Mockup 02 has four rows; the built
clip presses the third and second fixture rows on its timeline.

Re-record (frames and `trace.json` stay in the output directory; the curve checks run too):

```sh
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --record-motion sidebar --out /tmp/motion-sidebar
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --record-motion toast --out /tmp/motion-toast
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --record-motion pill-glide --out /tmp/motion-pill
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --record-motion row-press --out /tmp/motion-press
```

`ffmpeg` on `PATH` turns the frames into the `.mp4` / `-slow.mp4` / `.gif` files. Other
scenarios: `sidebar-dock`, `sidebar-reveal`, `pill-glide-move` (a tab opens above the rows mid-glide).

The side-by-side clips are the mockup clip's first seconds and the built clip, each scaled to
640 × 400 at 60 fps and put side by side with `ffmpeg … hstack`, then slowed 4× for `-slow`.
