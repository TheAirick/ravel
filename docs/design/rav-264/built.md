# RAV-264: what was built

The real card and handle, next to the approved mockup ([plan.md](plan.md)). Pictures come from
`--verify-split-view` with `RAVEL_SPLIT_VIEW_SHOT_DIR` set: the shell itself, drawn off screen in software,
with plain colour pages that have a lighter bar of their own at the top. Mockup on the left, Ravel on the right.

![The card](built/1-card-mockup-and-real.png)

![The handle: near the top, on the frame, dragging](built/2-handle-mockup-and-real.png)

[Sidebar on the right](built/3-sidebar-on-the-right.png) ·
[A half dragged past the other two in the sidebar](built/4-halves-in-the-sidebar.png)

## What differs from the mockup and the plan

| Where | What |
| --- | --- |
| Name sliding from half to half | It comes in the way the pointer goes, as the plan says. The mockup's code does the opposite. |
| Floating windows | The outermost 2 px above the pages still resize the window; the handle has the rest of the frame. |
| Taking out the only awake page | Nothing is woken for it: the tab stays in front, and the split's other tabs stay asleep. |
| Dragging past the ends | The page follows a little and stops after 16 px. The plan gives no number. |
| Site controls: Exit Split View | Keeps the page you are in, as before. Only Take out hands over to the neighbour. |
| Unloaded page in a split of three | Keys and the card count its place. The handle only moves the pages on screen past each other. |
| Close split in the command palette | In Ravel's own palette only. A desktop launcher can't list or run it. |
| Right-click menu | Also keeps Move split to Space, Move this tab to Space, Unload this tab and Close this tab, which it already had. |
| Add a tab next to an empty new tab | Goes to that empty tab. Before, both could disappear. |
| Clicks on the card itself | A click on an empty spot or a dimmed arrow stays on the card. Before, it went through to the page under it. This holds for every tab's card. |

## Found on the way

- RAV-297: tabs that are moved while their rows still fade in can stay faint or blank. The list code is
  unchanged here; the gate lets new rows finish first, and checks at the end that every row is drawn.
- RAV-298: a settings test fails now and then on a busy PC. Settings code is unchanged here.

## How the checks were shown to fail

These were undone in two builds, and each made its own check fail: holding the card, asking before closing, the
handle staying off the page (0 of 3 clicks reached the site), the neighbour taking over, and widths travelling
with the page (94 changed page sizes in 67 frames). The check that clicks stay on the card failed before that was
fixed. One did not fail: without the shield over the pages during a drag, the pages still felt nothing, because
the pressed handle already gets every move. The shield stays for the wheel and the other mouse buttons, which no check covers.

## Check results

- Tests: 36 of 37 passed in the last full run. The one that failed, the second-launch test, missed a time limit
  (4.7 s, limit 1.5 s) while the PC was busy; it also missed it in an earlier full run. Alone it passed 3 of 3.
  It covers opening Ravel twice, which this branch does not touch, but it has not passed inside a full run here.
- Gates: split view, tab drag, essentials, tile folders, palette, motion and 15 others pass.
- In that full run, three right-click checks of the split gate failed: after full screen the test looked at the
  hidden sidebar's menu. Only the test was corrected; the whole split gate then passed in one run. The other gates
  and tests were not repeated after that correction.

## Not verified

- Drawing on a real desktop with the graphics card (the plan's hard part 3): how smooth live pages are while
  they slide, their rounded corners and shadow, and the open and closed hand pointers.
- Resizing a floating window by the 2 px left above the pages. No window system takes part in the tests.
- The keys on a real keyboard. The test sends both forms, `[` and `{`, through Qt's shortcuts; other layouts are not tried.
- The full test pass on another machine (`scripts/cloud-test.sh`) was not run.
