# RAV-53 built clips (batch 1a)

Recorded from the real shell with `ravel-shell --record-motion <scenario> --out <dir>`
(offscreen, basic render loop, animation clock stepped exactly 1000/120 ms per frame), so every
run gives the same frames. Bounce = Subtle, motion = Full, window 1280 × 800.

| File | What it shows |
|---|---|
| `03-sidebar-hide-show-side-by-side.mp4` | Mockup 03 (left) next to the built shell (right), real speed, same timeline: dock 450 ms, hover reveal 1450 ms, hover hide 2550 ms, dock back 3250 ms |
| `03-sidebar-hide-show-side-by-side-slow.mp4` | The same at quarter speed |
| `03-sidebar-hide-show.mp4`, `-slow.mp4`, `.gif` | The built clip alone (real speed / quarter speed / GIF) |
| `13-toast.mp4`, `-slow.mp4`, `.gif` | Toast arrives on the pop spring (rises 8 px, 0.96 → 1), a repeat of the same message jumps to `Motion.jumpScale`, then it leaves (fade + 0.98) |

There is no toast mockup in `../clips`, so the toast clip has nothing to sit beside.

Re-record (frames and `trace.json` stay in the output directory; the curve checks run too):

```sh
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --record-motion sidebar --out /tmp/motion-sidebar
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --record-motion toast --out /tmp/motion-toast
```

`ffmpeg` on `PATH` turns the frames into the `.mp4` / `-slow.mp4` / `.gif` files. Other
scenarios: `sidebar-dock`, `sidebar-reveal`.
