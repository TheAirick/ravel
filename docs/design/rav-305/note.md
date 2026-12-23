# Mini Ravel: one list of the open ones (RAV-305)

Design only; nothing is built. Open `mockup.html` in any browser to try it (the bar at the top is the mockup's, not Ravel's).

**What you get.** While a Mini Ravel is open, a small arrow with a number sits bottom left in the sidebar. Its place is always kept free, so nothing moves. Click it for the list: icon, title, site and whose logins (a lock means separate logins). Click a row and that window comes to you; hover for "Open as tab" and close. The same list opens from inside a Mini Ravel when two or more are open, and from typing "mini" in the palette.

## Decisions

| | |
| --- | --- |
| **Bring all here** | One Mini Ravel window with every page in a grid. An app can't arrange separate windows on Wayland: Hyprland would stack them exactly on top of each other or cut the screen into slivers. Click a page's title to see only that page; "Separate windows" splits them again. |
| **Close all** | Gone at once, with Undo for 10 seconds, then in Reopen Closed Tab. A page with text you haven't sent stays open and says so; closing just that one asks first. |
| **From inside a Mini Ravel** | "Close others" and "Open others as tabs": the window you are in stays, so it can show Undo. |
| **Links clicked fast** | One window each, in the order you clicked. |
| **Same link twice** | The open one comes to you. No copy, no reload. |
| **Limit** | 12. One more turns the longest-unused one into a tab in its Space, and a message says so. Never one with unsent text. |
| **Memory** | Windows you can't see sleep like tabs do (dimmed rows). A heavy page used about 540 MB in our 100-site test, so 12 awake could need over 6 GB. |
| **After a restart** | They come back as sleeping rows in the list. No windows pop up. |

## Three questions for you

1. **Bring all here: one window with a grid, or separate windows?** I recommend one window. The mockup shows both.
2. **Is 12 the right limit, with the longest-unused becoming a tab?** I recommend yes.
3. **After a restart: quiet rows, windows reopening, or nothing?** I recommend quiet rows.

## Honest limits

I read the source code of Hyprland, Niri, KDE and GNOME, and ran nothing on a desktop.

**Certain from the code**
- An app can't tell which workspace its window is on, so the list never names one. It can't choose where a window goes either.
- Asking a window to come forward isn't enough: by default KDE takes *you* to it, and Hyprland only marks it.
- Hiding and showing a window puts it on the workspace you are on, on all four, unless your own window rules say otherwise. That is how a row "brings" it. Its position or tile may change.

**A build must still test**
- That a page, a playing video and half-typed text survive this, without flicker. Today, hiding a Mini Ravel closes its page.
- That the window gets the keyboard on KDE and GNOME, and floats on Hyprland and Niri. To land where you are it can't be tied to the main window, and untied windows get tiled there.
- Two screens, many live pages in one window, and many Mini Ravels at once (today there is exactly one).

**Found on the way, not fixed:** links from other apps arrive without the desktop's permission to take focus, so they may open behind other windows on KDE and GNOME. And on GNOME and Niri, Mini Ravel probably opens on the main window's workspace, not yours.

<sub>Read: Hyprland 0.56.2, Niri c8c137d, KWin f9b2515, Mutter 9214ce7, Qt 6.12. Memory: RAV-63, one cloud run. The pages in the pictures are made up.</sub>
