# Mini Ravel: one list, and Gather (RAV-305)

Design only; nothing is built. Open `mockup.html` in any browser. The bar above the picture is the mockup's, not Ravel's: choose how many Mini Ravels are open, then press **Play Gather**. Film: `18-gather-film.webp`.

**What you get.** While a Mini Ravel is open, a small arrow with a number sits bottom left in the sidebar. Click it for the list; click a row and that window comes to you. New: **Gather** turns them all into real tabs in Ravel, side by side and one above the other. The separate grid window is gone.

## Decisions

| | |
| --- | --- |
| **The words** | The list ends with "Gather · Open all as tabs · Close all". Inside a Mini Ravel it says "Gather in Ravel", because the pages appear in another window than the one you are in; that page goes along too. |
| **Layouts** | Two: side by side. Three: the one used last is large, two stacked beside it. Four: two by two. More: the four used last are tiled, the rest are tabs right below, and a message says so. If Ravel's window is narrow, only two are tiled, one above the other (not shown in the mockup). |
| **Separate logins** | A page from a Space with its own logins opens as a tab in that Space, and the message says so. |
| **Your other tabs** | Nothing changes. The new split is one new row on top. |
| **Undo, 10 seconds** | The pages go back to their Mini Ravels without reloading, and Ravel shows what it showed before. |
| **Stack by hand** | Drag a tab onto the top, bottom, left or right edge of a page. Tinted glass shows exactly where it will land. The middle does nothing. Four is the most. |
| **Move and resize** | The hidden handle above each page now also goes up and down: drop on a page to trade places, on its edge to stand next to it. Drag a gap to resize, double-click it to make sizes even. Between two stacked pages, the middle of the gap is the handle and the rest resizes. |
| **Take one out** | "Take out" on the tab's hover card, or drag the page into the sidebar. The card also gets up and down arrows. No new toolbar. |
| **Sidebar row** | A small map of the split. Side by side stays one line. Stacked pages make it two lines, so four names get as much room as two do today. |
| **Motion** | Half a second. The list's rows grow into the tiles, then the pages fade in, while the Mini Ravels fade where they are. With reduced motion it is only a short fade. |

Kept from the first round: at most 12, sleeping rows after a restart, "Close all" keeps pages with unsent text, the same link never opens twice.

## Two questions for you

1. **You press "Gather in Ravel" on another workspace. Should Ravel come to you, or take you to it?** I recommend that it comes to you, like a row does. It works the same on every desktop; the other way, Hyprland by default only marks the window.
2. **You are in Personal and gather a Work page. May it move to Personal?** I recommend yes: they share logins, a split can only live in one Space, and Undo puts it back.

## Honest limits

- **Windows can't really fly into their tiles.** On Wayland an app isn't told where its windows are, so Ravel can only move things inside its own window. From inside a Mini Ravel the tiles simply rise in.
- **Undo can't always restore the exact place.** Windows you couldn't see can wait, empty, where they were until Undo runs out. Ones you could see close at once, and the desktop chooses where they reopen.
- **Split View needs real work first.** Today it is at most three pages, side by side only, and a tab can't be dropped on a page. Saved sessions must learn the new layouts, and an older Ravel must still open them.
- **One Mini Ravel at a time is all Ravel has today.** Having several is its own piece of work, before Gather.

## A build must test

- A page with a playing video and half-typed text moves into a tile and back without reloading. Ravel can already turn a Mini Ravel into a tab live, but not while the page is still starting, has crashed, or is asking whether you want to leave; say what happens then.
- Four awake pages: speed and memory (a heavy page used about 540 MB in our 100-site test).
- Empty windows kept for Undo, and Ravel's window coming to you while it shows a split and a video, on Hyprland, Niri, KDE and GNOME, with two screens.
- That Ravel gets the keyboard after "Gather in Ravel" on KDE and GNOME.
- The handle and the resize strip in the same thin gap, with mouse and touchpad; the smallest page sizes; keyboard shortcuts for up and down.
- Old sessions, saved splits, and pinned splits.

**Found on the way, not fixed:** links from other apps arrive without the desktop's permission to take focus, so they may open behind other windows on KDE and GNOME. On GNOME and Niri, Mini Ravel probably opens on the main window's workspace, not yours.

<sub>From reading source code only (Ravel, Hyprland 0.56.2, Niri c8c137d, KWin f9b2515, Mutter 9214ce7, Qt 6.12); nothing ran on a desktop. The handle and hover card follow RAV-264, which is still in work. The pages in the pictures are made up.</sub>
