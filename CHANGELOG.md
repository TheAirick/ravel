# What's new in Ravel

Every Ravel build, newest first, in plain words. Each build names the Ladybird
engine it was built with, and a build with a newer engine starts with highlights
from the Ladybird team's work on it.

## 0.1.0-nightly.20261216 · December 16, 2026 · Ladybird engine of December 12, 2026

### New

- **You can write your own sleep rules for sites, folders and Spaces.** A plain text rules file says which tabs stay awake, doze, freeze or unload, and Ravel picks up changes the moment you save. The Sleep menus, the memory meter and Settings → Performance show which rule applies to each tab.
- **A crashed page now shows a card with a Reload button.** Before, it just went blank. If a page stops responding, Ravel tells you, even when it hung in a background tab while you were away.

### Fixed

- **Opening Ravel a second time brings up the window you already have.** It used to start a second copy on the same profile, which could overwrite your saved tabs. Two launches a moment apart are handled too.
- **Restoring a session with no open tabs keeps your Spaces and folders.** Opening a link at startup in that case no longer adds an extra blank tab.
- **A new tab in a Space you're not looking at no longer pulls you away from the one you are.** Stacked tabs now move together, and a reopened tab takes the Pinned or Today kind of the folder it returns to. Undo or deleting a Space always leaves you on a tab you can see.
- **The command bar, find bar, history and welcome guide now use their dark-mode look.** In dark mode they were showing their light-mode see-through settings.

### Smaller

- **Ravel opens about a tenth of a second faster.** The graphics card check now runs in the background and is remembered between launches.

## 0.1.0-nightly.20261215 · December 15, 2026 · Ladybird engine of December 12, 2026

### New

- **Tabs now sleep in levels, and pinned, folder and Essential tabs can sleep too.** Each tab can stay awake, doze, freeze or unload after a set time. An unloaded tab gives back all its memory, while a frozen one still keeps some, typically about 50 MB.
- **A tab that wakes up comes back where you left it.** Scroll position and video time are restored after a tab unloads. Ravel never keeps codes, PINs or card numbers, and never sends a form again.
- **Sleep menus and a memory meter.** Put a tab, folder or all your Essentials to sleep from the right-click menu, and hover a tab to see how much memory it really uses. Settings → Performance gathers every sleep setting in one place.
- **Settings has a new look.** Sections are grouped in a side rail, a search box jumps straight to any setting, and there is a new About page.
- **Animations can follow your desktop's reduce-motion setting.** You can also turn the bounce in Ravel's animations up or down, and notices and hover cards fade in more gently.
- **Automation can read the public web without your logins or your home network.** A Space set to public web reads pages signed out in a fresh private session, behind a filter that blocks requests to your computer and local network. Automation stays off unless you turn it on.

### Fixed

- **Sites in a Sandboxed Space stay signed in when all of its tabs go to sleep.** Unloading the last tab used to throw that Space's logins away.
- **Ravel's engine now runs on any 64-bit PC processor, not just the one it was built on.** It was accidentally built for one exact processor and could crash on many others.
- **A settings file written by a newer Ravel no longer resets your settings.** Settings this build doesn't know are skipped with a warning instead.

### Smaller

- **Memory numbers are honest now.** Memory figures count what each tab really uses, without counting shared parts many times over.
- **Ravel reacts more calmly when your computer runs low on memory.** It unloads at most one tab every 30 seconds, and never a tab you used in the last 10 minutes.

## 0.1.0-nightly.20261214 · December 14, 2026 · Ladybird engine of December 12, 2026

### New

- **Reader Mode turns an article into a clean, book-like page.** Press Ctrl+Alt+R, then pick dark, light or sepia and set the font, size and column width. The page itself is never reloaded or changed.
- **Bring your tabs over from another browser in one step.** Import Spaces, Essentials, pinned folders and tabs from Ardia, Chrome, Chromium, Brave, Vivaldi, Helium, Firefox, Zen or a saved bookmarks file. Imported tabs stay asleep until you open them, and the whole import can be undone.
- **Move tabs between Spaces with the Space Organizer.** Press Ctrl+Shift+O to open a second Space beside your sidebar and drag tabs and folders across. Move to Space menus and dropping onto a Space dot work too, and every move can be undone.
- **Folders can show their tabs as a grid of tiles.** Switch any folder between a list and a three-column grid of site icons.
- **A clearer address pill and a Site Controls pop-out.** The site name stands out from the rest of the address, and one pop-out holds Reader Mode, Boosts, zoom and other per-site tools. Hovering a tab shows a small preview card.
- **Pick your app icon.** Choose from four Ravel icons in Settings → Appearance, and your dock and app launcher follow along.
- **Ravel can be installed on NixOS, with Home Manager, on Arch and Omarchy, and as a Flatpak.** The Arch, Omarchy and Flatpak packages are early previews.
- **Automation tabs work quietly in the background.** When you turn automation on, assistant tabs never switch your Space or steal focus, and hidden trap text on pages is filtered out of what they read. Each Space can keep its own logins (Sandboxed) or share yours, and a separate Automation Space can be switched on or off.

### Fixed

- **Automatic picture-in-picture skips ads, muted clips and tiny or looping videos.** Only the video you are really watching pops out.
- **Picture-in-picture video fills its window correctly when resized.** Corners also look right on tiling desktops.
- **Selected text is readable in dark mode.** Ctrl+, now opens Settings too.
- **Password autofill is more dependable.** The shortcut now works on Wayland and Fill Password is in the right-click menu. Typing into a login box is never interrupted by the suggestions.
- **Updates installed by NixOS or Home Manager are now noticed.** The update pill appears so you can restart into the new version.

### Smaller

- **Tooltips match Ravel's frosted look.** They also stack above pop-outs instead of hiding behind them.
- **Your own right-click actions get more to work with.** Along with the page and selection, they now receive the page's title, description and similar details.

## 0.1.0-nightly.20261213 · December 13, 2026 · Ladybird engine of December 12, 2026

### New

- **Settings live in a tab inside the browser.** Change themes, tabs and more without editing a file, and your own notes in the settings file are kept when Ravel saves it.
- **Ctrl+K opens a command bar for tabs, history and actions.** Prefer your own launcher? Ravel can hand this over to Rofi, Fuzzel, Walker, KRunner, Vicinae and others it finds.
- **Find on page, per-site zoom and quick address copy.** Ctrl+F finds text, Ctrl+Plus and Ctrl+Minus zoom and remember it for each site, and Ctrl+Shift+C copies the address.
- **History, downloads and reopening closed tabs.** Ctrl+H shows your history, downloads appear at the bottom of the sidebar, and Ctrl+Shift+T brings back the last closed tab.
- **Type words in the address bar to search.** Pick your search engine in Settings, and a new tab puts the cursor straight in the address bar.
- **Fill passwords from the password manager you already use.** Ravel works with 1Password, Bitwarden, KeePassXC, pass and your desktop keyring, with no extension, and only fills on secure pages.
- **Idle tabs rest to save power and memory.** Background tabs that aren't pinned or in a folder pause after a couple of minutes and unload when memory runs low. The sidebar shows which ones are resting.
- **Right-click actions you define yourself.** Send a link, page or selection to any program, such as a video player or your notes app.
- **Ravel follows your desktop's light or dark theme.** Pages see the same choice, and one click flips it.
- **Open a site in another browser when it needs one.** Send a page to a backup browser with Ctrl+Shift+F, or set sites that should always open there.
- **Site Boosts and keyboard link hints.** Restyle any site with your own tweaks, and press f to follow links without the mouse.
- **A short welcome guide on first launch.** It walks you through the main choices in five steps.
- **A fresh set of crisp, gently animated icons.** Back, reload, sidebar, folder, download and settings icons move in step with what they do.
- **An app menu, a tidier bottom strip and an update pill.** The bottom strip appears when you hover it, and a pill tells you when a new version is installed and ready.
- **Opt-in automation for scripts and AI assistants.** When you switch it on, tools can read pages, including signed-in ones in Spaces you allow, and drive tabs. A colored rim shows when an assistant is working, with Pause and Take Over always one click away.
- **Copy, paste and file uploads work with your desktop.** Ravel shares the system clipboard and opens your desktop's file picker for uploads.
- **Middle-click or Ctrl+click opens a link in a new tab.** The new tab joins the folder of the tab you came from.

### Fixed

- **Leaving fullscreen on a tiling desktop puts the window back the way it was.** It no longer comes back floating or at the wrong size.
- **Playing and picture-in-picture tabs stay visible inside collapsed folders.** You can always find the tab that is making sound.

## 0.1.0-nightly.20261212 · December 12, 2026 · Ladybird engine of December 12, 2026

### New

- **The first Ravel build: a Linux browser on the independent Ladybird engine.** Pages are drawn by the graphics card straight to the screen, framed by a rounded glass sidebar.
- **Keep your tabs in a sidebar with Spaces, Essentials and folders.** Spaces keep projects apart, Essentials stay on hand in every Space and stack together, and Today tabs archive themselves when you're done with them.
- **The sidebar tucks away and peeks back in.** Collapse it and move to the edge of the window to see it again, frosted over the page.
- **Split View shows two or three pages side by side.** Drag one tab onto another to split, and drag the divider to resize.
- **Fullscreen for videos and for the whole window.** Videos can go fullscreen, F11 hides everything else, and both move smoothly.
- **A mini media player and automatic picture-in-picture.** Control what's playing from the sidebar or your desktop's media keys, and a video pops out when you switch away.
- **Links from other apps can open in a small Peek window.** Read it quickly, then promote it to a full tab with one click.
- **Zero-Chrome hides everything but the page.** Bring the toolbars and sidebar back whenever you want them.
- **Your tabs come back after a restart.** Ravel saves your session as you go and loads restored tabs only when you open them.
- **Sites remember you between launches.** Logins and site choices, such as YouTube's theater mode, are kept.
- **Link previews on hover.** Point at a link to see where it goes in a small pill.
