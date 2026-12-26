# RAV-309: Split View with up to four pages, as built

The approved design is in `docs/design/rav-305` (the rows Layouts, Stack by hand, Move and resize, Take one
out, Sidebar row). In each picture here the mockup is on the left and Ravel on the right. Ravel's side comes
from `--verify-split-view`, which uses plain coloured test pages and draws without a GPU, so the glass has no
blur there.

| Picture | Shows |
| --- | --- |
| `1-drop-on-an-edge.png` | A tab from the sidebar over the bottom edge of a page |
| `2-move-a-page.png` | A page held by its handle |
| `3-four-pages-and-card.png` | Two by two, and the card with its four arrows |
| `4-sidebar-rows.png` | The map in the sidebar row and in a folder's tile |
| `5-labels-and-a-narrow-window.png` | "Split" and "Stack" before letting go; four pages in a narrow window (no mockup) |

Different from the mockup: over a page the dragged tab is only its icon with the word under it, because the
glass already has the name.

## Choices

- **Shapes, not a tree.** A split is one or two lines (rows or columns) of one to three pages. That covers every
  shape in the design and nothing else, so there is no odd layout to repair, save or draw.
- **A joining tab takes the place of the page it lands on**: pinned or not, and its folder. That is what the
  Split button does.
- **Stacks.** One tab out of a stack leaves it when it lands on a page. If that page is from the same stack, it
  leaves too, since a tab is in a stack or in a split. A page still in another stack, a whole stack and an
  Essential can't split; the glass says so.
- **Too small a window.** Under 620 px wide no pages stand side by side, under 360 px high none are stacked. Then
  the page in front and the one used last before it show the way that fits, or the page in front alone. The
  others stay in the split and its row. A drop never makes a page smaller than 240 by 150 px.
  Dragging a gap stops at the same size.
- **A pinned tab beside a loose page** is loose while they are together, and the word under the held tab says so
  ("Split, unpins this tab", or "Split, unpins this tab and takes it out of its folder"). When it leaves the split, or the
  split ends, it goes back below the tab it stood under, also after a restart. If the whole split was moved to
  Pinned, a folder or another Space meanwhile, it stays there.
- **A page's questions are part of the page**: they move, shrink and hide with it. On a page too narrow for one
  line the text wraps and the buttons go below it; on one too low for two questions the second waits.
- **When the page in front closes or goes to sleep**, the nearest awake page of the split takes over. Closing it
  with all the others asleep wakes the nearest; putting it to sleep then leaves the split.
- **Older versions** open the file with every tab. They show stacked pages side by side, and the fourth page as a
  tab of its own.

## Four awake pages

Local pages with 300 cards each, no GPU, on a PC doing other work (`RAVEL_SPLIT_VIEW_ONLY=measure`):

| Awake pages | Page processes | Window process | Between frames while resizing, middle / 95% / longest | Work per move, middle / 95% |
| --- | --- | --- | --- | --- |
| 2 | 48 MB | 200 MB | 9 / 19 / 73 ms | 2.4 / 7.3 ms |
| 4 | 100 MB | 199 MB | 14 / 20 / 66 ms | 3.2 / 9.2 ms |
