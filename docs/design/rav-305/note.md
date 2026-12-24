# Mini Ravel: one list, and Gather (RAV-305)

The first step is built, without Gather; see "As built" below. The rest is design only. Open `mockup.html` in any browser. The bar above the picture is the mockup's, not Ravel's: choose how many Mini Ravels are open, then press **Play Gather**. Film: `18-gather-film.webp`.

**What you get.** While a Mini Ravel is open, a small arrow with a number sits bottom left in the sidebar. Click it for the list; click a row and that window comes to you. New: **Gather** turns them all into real tabs in Ravel, side by side and one above the other. The separate grid window is gone.

## Decisions

| | |
| --- | --- |
| **The words** | The list ends with "Gather · Open all as tabs · Close all". Inside a Mini Ravel it says "Gather in Ravel", because the pages appear in another window than the one you are in; that page goes along too. |
| **Ravel stays where it is** | The main window never changes workspace by itself. "Gather in Ravel" gathers the pages there, then asks the desktop to take you to it. Mini Ravels still come to you when you click their row: they are small and temporary. |
| **Layouts** | Two: side by side. Three: the one used last is large, two stacked beside it. Four: two by two. More: the four used last are tiled, the rest are tabs right below. If Ravel's window is narrow, only two are tiled, one above the other. |
| **The message** | "Gathered 6 pages: 4 on screen, 1 more tab, 1 in Shopping". The last two can be clicked and open that tab ("7 more tabs" opens the first). For four seconds the new rows and the Shopping dot are also marked in the sidebar. It fits on one line, or two at the smallest window with a normal sidebar. |
| **Separate logins** | A page from a Space with its own logins opens as a tab in that Space. Resting on "1 in Shopping" says why. |
| **Your other tabs** | Nothing changes. The new split is one new row on top. |
| **Undo, 10 seconds** | The pages go back to their Mini Ravels without reloading, and Ravel shows what it showed before. |
| **Stack by hand** | Drag a tab onto the top, bottom, left or right edge of a page. Tinted glass shows exactly where it will land. The middle does nothing. Four is the most. |
| **Move and resize** | The hidden handle above each page now also goes up and down: drop on a page to trade places, on its edge to stand next to it. Drag a gap to resize, double-click it to make sizes even. Between two stacked pages, the middle of the gap is the handle and the rest resizes. |
| **Take one out** | "Take out" on the tab's hover card, or drag the page into the sidebar. The card also gets up and down arrows. No new toolbar. |
| **Sidebar row** | A small map of the split. Side by side stays one line. Stacked pages make it two lines, so four names get as much room as two do today. |
| **Motion** | Half a second. The list's rows grow into the tiles, then the pages fade in, while the Mini Ravels fade where they are. With reduced motion it is only a short fade. |

Kept from the first round: at most 12, sleeping rows after a restart, "Close all" keeps pages with unsent text, the same link never opens twice.

## As built (step 1)

Pictures of the real thing, taken by its own check with test pages, beside the mockup:

| Built | Mockup | |
| --- | --- | --- |
| `built/quiet-sidebar.png` | 1, 2 | The arrow and the number, bottom left. |
| `built/sidebar-list.png`, `built/sidebar-list-row.png` | 3 | The list, and a row with the pointer on it. No Gather yet. |
| `built/list-with-12.png` | 4 | Twelve open: the list scrolls. |
| `built/mini-list.png` | 5 | The list inside a Mini Ravel. |
| `built/palette.png` | 15 | Typing "mini". |
| `built/close-all-undo.png` | 20 | Close all, with Undo. |
| `built/limit-message.png` | none | The thirteenth turns the least recently used one into a tab. |

Each link sent to Mini Ravel gets its own window, whether it came from Ravel or another app. Opening the same address in the same Space brings that window back without reloading. On a page opened from another app, a link that asks for a new window opens beside it even when the main browser is already running. Following a normal link in the same tab still works as before. All the windows share one list for the sidebar, the top bar, the palette and the planned Gather action.

Type **mini** in the palette to see open pages first. Enter brings the first one here. In the list, use the up and down arrows to pick a page, Tab or the left and right arrows to choose an action, then Space or Enter.

At twelve windows, the least recently used available page becomes a tab. If every page is in use, close one first. Close all leaves pages with unsent text, calls, playing audio, active downloads or selected files open. Undo reloads the closed pages and lasts ten seconds. If newer windows filled the list, extra pages return as tabs. A pinned tab or Essential returns to its saved spot.

Gather is a separate step. Its design is shown above.

## Getting you to Ravel's window

From the source code and docs of each desktop:

| | The normal request, with proof of your click | The request window switchers use |
| --- | --- | --- |
| **KDE, GNOME** | takes you there | not offered, not needed |
| **Niri** | takes you there | takes you there |
| **Hyprland** | only marks the window, unless you changed that setting | takes you there |
| **Sway** | only marks the window, unless you changed that setting | takes you there |

**What "only marks" looks like.** Hyprland itself draws nothing. A bar may colour that workspace, and a key set to "go to the urgent window" takes you there. Sway's own bar turns the workspace red.

**I recommend:**

1. Always make the normal request first.
2. If Ravel isn't in front a moment later, use the window-switcher request: once, only after your click, only for Ravel's own window. It is one shared standard for Hyprland, Niri and Sway. It does overrule Hyprland's "don't let apps take focus" setting, but you just asked to go there, and Hyprland allows it on purpose for this kind of use.
3. If that isn't possible either, the Mini Ravel you clicked in stays, says where the pages went, offers Undo, and closes once you are in Ravel (picture 23).

**The catches.** That request shows Ravel the names of all your open windows, so it should look only at that moment and keep nothing. A sandboxed Ravel, such as a Flatpak, may not get it; then step 3 applies.

**Not recommended: each desktop's own control socket.** All three have one that can focus a window, but that means three different languages (Hyprland even has two) and far more power over the desktop than Ravel needs. Anyone who prefers a setting can add a window rule in Hyprland that lets Ravel take focus.

## One question for you

**You are in Personal and gather a Work page. May it move to Personal?** I recommend yes: they share logins, a split can only live in one Space, and Undo puts it back.

## Honest limits

- **Windows can't really fly into their tiles.** On Wayland an app isn't told where its windows are, so Ravel can only move things inside its own window. From inside a Mini Ravel the tiles simply rise in.
- **Undo can't always restore the exact place.** Windows you can't see, such as those on the workspace you just left, can wait, empty, where they were until Undo runs out. Ones you could see close at once, and the desktop chooses where they reopen.
- **On KDE you can choose that windows come to you instead.** If you did, Ravel's window comes too. That is your setting, so Ravel leaves it alone.
- **Split View needs real work first.** Today it is at most three pages, side by side only, and a tab can't be dropped on a page. Saved sessions must learn the new layouts, and an older Ravel must still open them.
- **One Mini Ravel at a time is all Ravel has today.** Having several is its own piece of work, before Gather.

## A build must test

- A page with a playing video and half-typed text moves into a tile and back without reloading. Ravel can already turn a Mini Ravel into a tab live, but not while the page is still starting, has crashed, or is asking whether you want to leave; say what happens then.
- Four awake pages: speed and memory (a heavy page used about 540 MB in our 100-site test).
- "Gather in Ravel" from another workspace and another screen, on Hyprland, Niri, Sway, KDE and GNOME: you end up in Ravel with the keyboard, and its window has not moved.
- The Mini Ravel you clicked in must close last. GNOME ignores the request if that window is already gone.
- That Ravel picks its main window, not a Mini Ravel, for the window-switcher request. Today they all share one app name, so only the title tells them apart.
- Empty windows kept for Undo.
- The handle and the resize strip in the same thin gap, with mouse and touchpad; the smallest page sizes; keyboard shortcuts for up and down.
- Old sessions, saved splits, and pinned splits.

**Found on the way, not fixed:** links from other apps arrive without the desktop's permission to take focus, so they may open behind other windows on KDE and GNOME. On GNOME and Niri, Mini Ravel probably opens on the main window's workspace, not yours.

<sub>From reading source code only (Ravel, Hyprland 0.56.2 and its wiki 41bd8bf, Niri c8c137d, Sway c7aa14e, KWin f9b2515, Mutter 9214ce7, Qt 6.12); nothing ran on a desktop. The handle and hover card follow RAV-264, which is still in work. The pages in the pictures are made up.</sub>
