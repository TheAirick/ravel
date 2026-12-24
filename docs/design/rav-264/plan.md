# RAV-264: cards and a drag handle for Split View

Mockup: [split-cards-mockup.html](split-cards-mockup.html) (open it in any browser). Pictures: [pictures/](pictures/).
Check it again with `node docs/design/rav-264/tools/shots.mjs --check`. Design only; nothing in the browser has changed.

**Pick: card A.** It is today's card with one quiet line under it. B (a list) says every word in full, but it is about 90 px taller and feels like a menu opening each time the pointer passes.

## The card

| Place | Two pages | Three pages |
| --- | --- | --- |
| Name, site, memory, sleep | as today | as today |
| Three buttons (44 px) | **Pin split** · **Add a tab** · **Take out** | **Pin split** · **Take out** |
| New line (31 px, plain words, hairline above) | **Swap sides** · **Even widths** … **Close split** | **← Move →** · **Even widths** … **Close split** |

- Width stays 260. Height goes from 123 to 158. Words in the new line are 11 px, medium, buttons 26 px high.
- **Pin split** becomes **Unpin split** when pinned. Tooltips: "Pin these tabs together", "Add a tab to this split", "Take this tab out of the split", "Move left", "Move right".
- **Even widths** shows only when the widths differ. Nothing to even out, no button. **Add a tab** goes away at three.
- **Close split** is dimmer, at the end furthest from the sidebar. A click changes the line to **Close both tabs** (red; "Close all 3 tabs") and **Keep them**, which lands under the pointer, so a double click keeps the tabs. Leaving the card cancels.
- **Essential is not on this card.** Essentials are single tabs, and today the button would quietly break up the split. Take the tab out; its card then has Essential again.
- From half to half the card stays put (both halves are on one row). The name and icon slide 12 px the same way as the pointer, 95 ms. The half the card is about stays lit.
- Swap, Move and Even keep the card open. The other buttons close it, as today. Waits are today's: 420 ms to open, 180 ms to leave.

## The handle

- It lives in the **6 px frame above each page, never on the page**. So it can't cover a site's top bar or take a click from it. It is the same idea as the gap between pages, which already resizes them.
- Pointer within 32 px of a page's top: a faint 44 × 3 bar fades in (90 ms; out 200). Pointer on the frame: 64 × 4, open hand. The whole width of the frame above the page can be grabbed, less 12 px at each corner.
- Drag starts after 8 px, left and right only. The page lifts (0.985, card shadow, 120 ms). Another page makes room (220 ms) once the dragged page's edge passes its middle. Drop settles in 205 ms. Escape puts it back.
- **A page keeps its width when it moves**, so no page is laid out again during or after a drag. A click without a drag just goes to that page.
- Dragging the halves in the sidebar row uses the same rules. Today they swap places on release; with three pages they should move past each other instead.
- Reduced motion: pages change place at once, with a 120 ms fade.

## At the edges

| Case | What happens |
| --- | --- |
| Unloaded half | Pointing never wakes it. Its card says "0 MB · Unloaded" and every button works. It isn't on screen, so it has no handle; if only one page is awake there are no handles. |
| Taking out | What is left stays on screen. The tab you took out goes just below the split, still pinned or in its folder if it was. From two pages, both become ordinary tabs. |
| Pinned split | Same card. A tab you add is pinned with it. |
| Sandboxed Space | Same card. A new tab opens in the same Space with its logins. No button here moves a tab out of the sandbox. |
| Unsaved text | Closing the split still lets a site ask before its page closes, as today. |
| Sidebar on the right | Card on the other side; the new line is mirrored, so Close split stays furthest away. |
| Hidden sidebar | Same cards when it slides out. The handle works, as the frame is still there. |
| Zero-chrome, full screen, or no window frame (under 4 px) | No frame, so no handle. Use the keys or the command palette. |
| Hover cards turned off | The right-click menu has everything, with the same words as the card. |
| Split shown as one tile in a folder grid | No card in the first version; right-click works. |

**Keys (new):** `Ctrl+Alt+Shift+[` and `]` move the page you are in, next to today's `Ctrl+Alt+[` and `]`, which go between pages. The palette gets the same actions. The mockup also shows focus on the halves and in the card, but Ravel's sidebar can't take keyboard focus at all yet; that is its own job for every row, not part of this one.

## For the builder

**Reuse:** `TabHoverPopover` (timers, placement, memory line, glass), `PopoutTile`, `Motion.tabHoverGlide / listMove / pageSettle / dragLift`, `resetSplitPaneRatios`, `unsplitTab`, `createSplitWithNewTab`, `requestCloseSplitGroup`, and `setTabPinned`, which already pins a whole split. `WindowPointerTracker` can show the handle without touching the page's input. One new Lucide icon: `arrow-down-from-line`.

**Small changes under the hood**
- `SidebarList.setRowHoveredInternal` only passes on rows of kind `tab`; each half must report itself as a card target.
- `swapSplitPanes` leaves widths in place and only swaps. It needs a "move to position" that carries the width.
- `unsplitTab` on the page in use should hand over to its neighbour first, so the rest stays on screen.

**Hard parts**
1. The halves are rebuilt when the order changes, so an open card must find its half again by tab.
2. The new line sits low, so the pointer crosses other rows on its way there, and today that swaps the card at once. The card has to hold while the pointer keeps heading for it (110 ms, renewed by each move toward the card). Today's rule covers only tiles on one line.
3. Moving live pages: slide the picture only, never resize while dragging, and freeze page hover meanwhile. Check on a real desktop with GPU drawing; the automated tests are headless.

**Do first:** closing a whole split can't be undone today: those tabs are not kept for `Ctrl+Shift+T`. RAV-265 should land before Close split gets a button.
