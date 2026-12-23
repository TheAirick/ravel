# RAV-53 built clips (batches 1a, 1b, 2 and 3)

Recorded from the real shell with `ravel-shell --record-motion <scenario> --out <dir>`
(offscreen, basic render loop, animation clock stepped exactly 1000/120 ms per frame), so every
run gives the same frames. Bounce = Subtle, motion = Full, window 1280 × 800.

| File | What it shows |
|---|---|
| `01-active-pill-glide-side-by-side.mp4` | Mockup 01 (left) next to the built shell (right), real speed, same timeline: t1 active, picks t4 at 520 ms, t2 at 1350 ms, t6 at 2150 ms, t1 at 2950 ms. One shared pill glides 165 ms on emilEaseOut |
| `01-active-pill-glide-side-by-side-slow.mp4` | The same at quarter speed |
| `01-active-pill-glide.mp4`, `-slow.mp4`, `.gif` | The built clip alone |
| `02-press-spring-side-by-side.mp4` | Mockup 02 (left) next to the built shell (right), real speed, same timeline: press t3 at 600 ms (held 220 ms), the Essential at 1500 ms (140 ms), t2 at 2350 ms (210 ms). Recorded before RAV-263, so each tab still opens on the press (now it opens when the button is let go); the row (0.985) or tile (0.97) presses on the critical spring and comes back on the Bounce spring; the pill glides to t3, fades out for the Essential and fades in at t2 |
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

## Batch 2: lists that move (items 5, 6, 8, 12, 14)

Each scenario plays one event of its mockup on the list fixture: a pinned folder "Linux Stack"
with five tabs, six rows (mockup 01's names), and a tab that travels ("GitHub · ravel pull
requests"). Bounce = Subtle, motion = Full.

| File | What it shows |
|---|---|
| `05-folder-open-side-by-side.mp4`, `-slow.mp4` | Mockup 05 (left) next to the built shell (right), same timeline for the first 1.3 s: the folder opens at 600 ms. Its five tabs drop in from 6 px above and fade in over 160 ms emil, 14 ms apart; the rows below move down 220 ms snappy |
| `05-folder-open.mp4`, `-slow.mp4`, `.gif` | The built clip alone |
| `05-folder-close.mp4`, `-slow.mp4`, `.gif` | The folder closes at 600 ms: its tabs fade out together over 90 ms easeIn, rising 4 px; the rows below move up 220 ms snappy |
| `06-tab-new.mp4`, `-slow.mp4`, `.gif` | The New Tab row is pressed at 300 ms (press spring) and let go at 500 ms: the new tab fades in over 140 ms emil after 50 ms while the New Tab row below glides down 180 ms emil (the `displaced` variant: rows keep their height) |
| `06-tab-close.mp4`, `-slow.mp4`, `.gif` | A tab is closed at 400 ms: it fades out (120 ms) while sliding 8 px left; 60 ms later the rows below close the gap over 200 ms emil |
| `08-pin.mp4`, `-slow.mp4`, `.gif` | The travelling tab is pinned at 400 ms: a stand-in flies from its row to its new place above the divider, 220 ms snappy, lifting 1.5 % with a shadow halfway; the divider and the rows between move 220 ms snappy |
| `08-to-essentials.mp4`, `-slow.mp4`, `.gif` | The same tab goes to Essentials at 400 ms (row to tile: the title fades out in the first 80 ms, the favicon moves to the tile's centre) and back to the list at 1000 ms (tile to row) |
| `12-drag-drop.mp4`, `-slow.mp4`, `.gif` | The tab is pressed at 200 ms and lifted (ghost to 1.02 with its shadow over 120 ms), dragged under t2 at 500 ms (a row-sized drop slot opens there and the rows below slide down a row, 125 ms outCubic), under t1 at 900 ms (the slot moves up, t2 slides down) and dropped at 1300 ms: it lands in the slot from where it was let go (220 ms snappy) and the rows the slot pushed don't move again. Re-recorded for Erik's additions; it used to show an insertion line |
| `05-folder-header.mp4`, `-slow.mp4`, `.gif` | The pointer rests on the closed folder's header at 200 ms (hover fill, 50 ms); the folder opens at 500 ms and the fill fades out over 200 ms (an open header has none), closes at 1000 ms and the fill comes back; the pointer leaves at 1400 ms |
| `12-drag-into-folder.mp4`, `-slow.mp4`, `.gif` | A loose tab dragged over the open folder's first tab at 500 ms and its third at 900 ms: the slot opens inside the folder, indented like its tabs, the tabs below slide aside; dropped at 1300 ms it joins the folder there |
| `12-essentials-reflow.mp4`, `-slow.mp4`, `.gif` | Mail is lifted out of Essentials, held over Music's right edge at 500 ms (the tiles slide aside around a tile-sized ghost slot), Notes's middle at 800 ms (the ghost dims, Notes shows the stack outline), Maps's right edge at 1100 ms (the ghost moves, the tiles reflow across rows) and dropped at 1400 ms: Mail lands from the lift on the release spring (Bounce) |
| `12-tab-into-essentials.mp4`, `-slow.mp4`, `.gif` | A list tab dragged over Calendar's left edge at 500 ms: a ghost slot opens before Calendar and the tiles after it shift a cell; dropped at 900 ms it becomes an Essential there |
| `14-reveal-row.mp4`, `-slow.mp4`, `.gif` | With 24 more rows below, the last one becomes active at 300 ms: the list scrolls just enough to show it (220 ms snappy); t1 at 1100 ms scrolls back up; t2 at 1900 ms is already in view, so nothing scrolls |

The mockups play several events on one timeline (mockup 05 opens at 600 ms and closes at 2200 ms;
06 adds at 500 and folds at 1700; 08 pins, unpins and sends to Essentials), while each built
scenario plays one, so only the folder opening sits side by side; the others are best compared with
the mockup clips in `../clips` by event time. Mockup 06 animates row height; the shell uses the
design's `displaced` variant (see `rav-53-motion-audit.md`, "Built in batch 2").

Re-record any of them the same way:

```sh
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --record-motion folder-open --out /tmp/motion-folder-open
```

Scenarios: `folder-open`, `folder-close`, `tab-new`, `tab-close`, `pin`, `to-essentials`,
`drag-drop`, `reveal-row`, and for Erik's additions `folder-header`, `drag-into-folder`,
`essentials-reflow`, `tab-into-essentials`. Before/after captures of the additions in light and
dark are in `../additions/`.

## Batch 3: Spaces and the palette (RAV-76; items 4, 7, 16)

| File | What it shows |
|---|---|
| `04b-space-pick.mp4`, `-slow.mp4`, `.gif` | Switching Spaces (1 → 2 → 3): whole sidebar-wide pages slide on Arc's critically damped spring (`springPager`, 277 ms), colour tint and Space dot follow the spring, Essentials, URL pill and bottom strip stay still, slivers under 24 px stay hidden and edges feather softly over 16 px while moving |
| `04b-space-jump.mp4`, `-slow.mp4`, `.gif` | Jumping across several Spaces (3 → 1) passes through the Space in between on `springPager` |
| `04b-space-swipe.mp4`, `-slow.mp4`, `.gif` | Swiping past the first Space hits the 0.15 rubber band, then swiping right reveals the live neighbour page 1:1 with blended tint and settles on `springPager` from the release speed |
| `07-palette-open.mp4`, `-slow.mp4`, `.gif` | Command palette eases in (140 ms `emilEaseOut`, opacity + scale 0.98 → 1 from Top + y −4 → 0), first six results cascade 12 ms apart, then closes over 90 ms `easeIn` |

Re-record any Batch 3 scenario:

```sh
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --record-motion space-pick --out /tmp/motion-space-pick
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --record-motion space-jump --out /tmp/motion-space-jump
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --record-motion space-swipe --out /tmp/motion-space-swipe
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --record-motion palette-open --out /tmp/motion-palette-open
```

Other Batch 3 verification scenarios: `palette-arrow`, `palette-scope`, `menu-open`.
