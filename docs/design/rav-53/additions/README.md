# RAV-53 batch 2: Erik's additions, before and after

Captures of the four things Erik added to batch 2, recorded with `ravel-shell --record-motion`
(offscreen, a fixed 120 fps clock, Bounce = Subtle, motion = Full) in both themes
(`RAVEL_RECORD_THEME=light|dark`). **Before** is the batch 2 build without the additions (main
65fb2b8's QML with this branch's harness), **after** is this branch.

- `<scenario>-<theme>.mp4`: before on the left, after on the right, the sidebar only (312 × 600 px
  each), 60 fps; `-slow.mp4` is the same at quarter speed.
- `<scenario>-<theme>.png`: key frames, before on top, after below: 160 ms after each event of the
  scenario, then the last frame.
- `pill-edges-<theme>.png`: the selected tab's pill at the end of `pill-glide`, its left end and its
  right end at 6× (nearest neighbour), before on top, after below. The glow is a GPU shader item and
  the offscreen platform draws in software, without it, so these two were recorded on GL in a
  private headless Weston (`weston --backend=headless --renderer=gl`, `QT_QPA_PLATFORM=wayland`).
  Before, the glow stops in a flat line 4 px out from each end of the pill (where the list's clip
  was); after, it wraps around both ends. Only those 4 px columns differ, by up to 29 levels of 255.

| Scenario | Events | What changed |
|---|---|---|
| `folder-header` | pointer on the "Linux Stack" header at 200 ms, click (opens) at 500, click (closes) at 1000, pointer leaves at 1400 | Before, the header's hover fill stays on while the folder is open. After, it fades out (200 ms) as the folder opens and back in (50 ms) as it closes; a closed header still lights up |
| `drag-drop` | press at 200 ms, lift, over t2 at 500, over t1 at 900, drop at 1300 | Before, a thin line shows where the tab lands and the rows only nudge 3 px apart. After, a row-sized slot opens there and the rows below slide down a row (125 ms outCubic); on the drop the tab settles into the slot and the pushed rows don't move again |
| `drag-into-folder` | a loose tab over the open folder's first tab at 500 ms, its third at 900, drop at 1300 | The slot opens inside the folder, indented like its tabs, and the tabs below it slide aside the same way as in the loose list |
| `essentials-reflow` | Mail lifted, over Music's right edge at 500 ms, Notes's middle at 800, Maps's right edge at 1100, drop at 1400 | Before, a blue line between tiles. After, the tiles slide aside and reflow across rows around a tile-sized ghost slot; over Notes's middle the ghost dims and Notes shows the stack outline (stack, not insert); Mail lands from the drag's lift on the release spring |
| `tab-into-essentials` | a list tab over Calendar's left edge at 500 ms, drop at 900 | The grid opens a ghost slot before Calendar and the tiles after it shift one cell, the last of each row moving down to the next; the tab becomes an Essential in that slot |
| `pill-glide` (edges only) | the active tab changes four times | Before, the pill's glow is cut flat where the list's clip ended, at both sides. After, the list clips only above and below and the glow stays inside the sidebar's side padding |

The same scenarios are checked by `--verify-motion` (curves at every Bounce level, the slot and
ghost places, stack versus insert, the settle, the pill inside every clipping ancestor). Recorded
on the "before" build, their new curve checks fail, as they should: nothing slides there.

Re-record one:

```sh
QT_QPA_PLATFORM=offscreen RAVEL_RECORD_THEME=light ./build/shell/ravel-shell --record-motion essentials-reflow --out /tmp/motion-essentials-reflow
```
