# What's new in Ravel

Every Ravel build, newest first, in plain words. Each build names the Ladybird
engine it was built with, and a build with a newer engine also has highlights
from the Ladybird team's work on it.

## 0.1.0-nightly.17 · December 31, 2026 · Ladybird engine of December 24, 2026

### New

- **Share tabs, Pinned folders and Essentials with agents for as long as you choose.** Choose Read page to allow scrolling and reading, Browse site to also follow links on that site, or Control site for clicks, typing and keys like Page Down and Delete. Sleeping tabs wake in the background when needed, and you can change access without restarting the timer in Agents or Settings → Automation.

### Fixed

- **Shared tabs can load styles, images and CAPTCHA widgets when an assistant wakes them.** Pages can now fetch these resources and search results from other public sites. The assistant still needs permission to leave the shared site.

### Smaller

- **The Agents menu shows how much sharing time is left.** A soft glow stays on shared folders and tabs while an agent works, and opening a folder puts the orange dot on the tab that needs you. Agents can follow links between a site and its www address and tell you when an overlay blocks a click.
- **Expand a shared folder to see which tab an agent is using or which one needs your help.** Folder cards show memory use and sharing time in the same places as tab cards, and agents can end the working glow as soon as they finish. Ravel also catches verification prompts on background tabs after they wake and explains when a full-page overlay blocks a click.

## 0.1.0-nightly.16 · December 30, 2026 · Ladybird engine of December 24, 2026

### Fixed

- **The address bar no longer marks failed connections or special pages as secure.** Ravel checks site rules more carefully and keeps local file paths and passwords out of searches. Clicking a downloaded script or app opens its folder instead of running it.
- **Links from other apps can no longer run browser commands.** Ravel treats incoming links as addresses. The browser you install also leaves out internal tests, and the rules editor opens only files in your rules folders.
- **Switching Spaces is smoother with many tabs open.** Ravel reuses more of the sidebar during a switch and stops moving pages once they are out of sight.
- **The portable download now starts from a shortcut even when its folder name contains spaces.** On Ubuntu, you can allow Ravel to start without changing the rules for every other app.
- **Websites have less control over what an assistant can read or click.** Ravel keeps page scripts separate from assistant commands, filters hidden text and sensitive fields, and checks that a button still matches the one the assistant saw. Replies label page content as untrusted.
- **Ravel stays responsive when a page rapidly changes its title or icon.** Ravel keeps recent downloads and site settings while making room for new ones.
- **Ravel shows page and download names as plain text and blocks web requests from browser controls.** Media artwork now comes through the playing page. Ravel checks image sizes before using site icons or copying PNGs, and keeps desktop file lists out of web clipboard reads.
- **You can open several links in quick succession again.** Each click can open its own tab, sign-in window or Mini Ravel. Ravel still blocks bursts of unwanted pop-ups.
- **Ravel checks login fields, local scripts and imported bookmarks more carefully.** Autofill checks that fields are visible and that the login matches the site's address. Review scripts, browser controls and automation added outside Ravel in Settings → Rules.
- **Ravel checks where assistants can browse and which files they can share.** Assistant tabs block automatic downloads, and uploads require permission in each Space. Email links ask before opening another app.
- **Ravel is less likely to crash when you organize tabs or quit with several windows open.** Saved browser data stays private, and an older version of Ravel leaves newer settings intact.
- **Ravel now forgets where you paused a video once you resume it.** If the tab goes to sleep later, its player no longer reappears in the Space where you paused it.
- **Ravel keeps Sandboxed tabs, downloads and suggestions out of shared Spaces.** Ravel asks before moving tabs between different logins. In Privacy settings, you can now clear browsing data or forget one site.
- **A stray click is less likely to approve a page request or fill a login.** Ravel waits half a second before accepting either action, and you can still cancel right away. You can also see when a tab uses your camera, microphone, location or screen and stop screen sharing from the browser.
- **Ravel tells assistants when you stop sharing logins.** If a request is still running, Ravel cancels it and explains that access to signed-in pages has ended.
- **Long dropdown lists now open with the first 2,000 rows.** A field partly off the edge of the page keeps its menu wide enough to read. The menu stays inside the page.
- **Ravel recognizes all the Quit shortcuts your desktop offers.** Previously, only the first one worked.
- **You can now look up the Quit shortcut in Settings.** Press Ctrl+Q to quit Ravel.

## 0.1.0-nightly.15 · December 29, 2026 · Ladybird engine of December 24, 2026

### New

- **Report a problem from a crashed page, Settings > About, or the command line.** Ravel fills in your version and system details and can add a short crash summary. Review and edit the draft on GitHub before you post it.
- **Each link sent to Mini Ravel gets its own window, with one list for up to 12 pages.** Open the list from the sidebar or a Mini Ravel, or type “mini” in the palette to bring a page back without reloading. Close all keeps busy pages open, and you have 10 seconds to undo it and reload the closed pages.
- **Split View holds up to four pages, and pages can stand one above another.** Drag a tab onto an edge of a page, or a page by the handle above it, and tinted glass shows where it will land. Drag the gap between two pages to resize them, and see the split as a small map in its sidebar row.
- **You can open a tab in Mini Ravel from its hover card.** Hover over a sidebar tab and select the small window beside its title. The page moves with your edits and scroll position intact.
- **You can change settings right in the search results.** Flip a switch, pick an option or edit a field without losing your place. Use the arrow beside a result to see it in its section, then go Back to return to your search.
- **You can now control Picture-in-Picture from a shortcut or a desktop tool.** You can place the video on another screen and keep typing in your current app. Ravel remembers your usual window size and position for next time.
- **Links to desktop apps now ask before opening them.** When a page links or redirects to a registered app like Unity Hub, VS Code, Discord, Slack, Steam, or Obsidian, Ravel shows a frosted prompt with the site, app, and scheme, omits link tokens from prompts, logs, and saved permissions, and lets you remember that choice.
- **Organize Spaces shows your Spaces side by side.** Press Ctrl+Shift+O to find tabs, drag tabs and folders between Spaces, or drag Space headers to reorder them. Ravel asks before moving a tab to a Space that uses different logins.

### Fixed

- **Opening a second tab in Mini Ravel no longer sends the first one back to the sidebar.** Each tab you open there gets its own window and keeps its page and anything you typed. The list of open Mini Ravels shows them all, and you can bring back or close each one on its own.
- **In Split View, a page's question shows over the page that asks.** Leaving with unsaved changes, reading the clipboard and saving several files were always asked in the middle at the top, often over another page. Now two pages can ask at the same time, each over itself.
- **Closing or unloading a page in Split View brings the nearest awake page forward.** If all the other pages in the split are asleep, closing the current page wakes the nearest one. Unloading it leaves those pages asleep.
- **Dividers in Recently closed now extend under the icons.** The lines between rows have matching margins on both sides, and are equally thick at every display scale.
- **Middle-clicking a link keeps you on the page you’re reading.** Links that a site opens in its own way now stay in the background too, even if you click again or type before they open. To follow the link right away, turn on “Switch to the new tab on middle-click” under Settings → Tabs → Opening.
- **Returning to a tab just as Ravel prepares to unload it lets the page keep loading.** If you came back while Ravel was saving the tab, it could cancel a script the site needed and leave the page only partly working.
- **Each half of a Split View in the sidebar shows only its own page's name.** After you dropped a tab on the edge of a page, that page's old name could stay behind and cover the names on both halves.
- **You can choose which tab to load when every tab in an Essential stack is unloaded.** Click the tile with several icons to see the tabs. Only the tab you choose loads.
- **You can now type into the new-tab search bar right away while your pointer stays on the sidebar.** Opening a new tab from the auto-hidden sidebar now slides the sidebar back out of the way and dismisses tab hover cards, and closing your last tab or dismissing an overlay returns keyboard focus straight to the Start Page search box.
- **Switching back to a Space returns you to the page you left if it’s still loaded.** That includes pages in collapsed folders and the pane you were using in Split View. If you closed or unloaded that page, Ravel looks for another loaded tab in the same Space.
- **Moving a video into Picture-in-Picture and back to its tab now transitions more smoothly.** Picture-in-Picture briefly waits for the resized video and window placement before fading in. It can keep the previous frame visible during resizing and briefly cover the tab while the page redraws.

### Smaller

- **A pinned tab you put beside another page goes back to its place in Pinned.** While you hold it over a page that isn't pinned, a small label says that it will be unpinned. When it leaves the split, it is pinned again where it was.
- **The command palette finds and reopens archived tabs faster.** The difference is most noticeable when you have thousands of archived tabs. Searches from your desktop launcher get the same speedup.

## 0.1.0-nightly.14 · December 24, 2026 · Ladybird engine of December 24, 2026

### New

- **Point at half of a split tab to swap sides, take it out or close the whole split.** You can also drag a page by the thin frame above it to move it past the others, and each page keeps its width. Ctrl+Alt+Shift+[ and ] do the same from the keyboard.
- **A link from another app now opens only Mini Ravel, even when Ravel is closed.** The full browser and your saved tabs stay asleep until you open Ravel or keep the page as a tab. To get the full browser instead, turn off "Open links from other apps in Mini Ravel" in Settings.

### Fixed

- **Clearing or deleting a Sandboxed Space also forgets its archived tabs.** Undo can't bring them back either, so nothing from before stays in the list. Archived tabs of your other Spaces are kept.
- **Undo after Clear no longer loads every page at once.** The tabs come back asleep and load when you open them. The tab you are looking at stays as it is.
- **Downloads that fail before they start no longer make Ravel ask about the next one.** A page may still save only one file without asking. Dead links don't use that up, unless a page keeps starting them without end.
- **Assistants get through sites like X without false CAPTCHA stops.** A hidden check on a normal page no longer blocks it, and pages that draw late are waited for. An assistant that may not change your tab's page is now told how to open its own tab instead.
- **Ravel now finds login boxes that a site puts in a frame, like the ones on many bank home pages.** Clicking the field and asking by hand both work, and the list opens right under the field. A login box that belongs to another site is still never filled, and Ravel now tells you why instead of saying it found nothing.
- **Fixed a fault that turned large parts of some pages into a blank box.** On computers that draw pages with the graphics card, a large rectangle of a page could lose all its text and pictures and show only the page's background. The box could come and go as you moved the mouse.
- **The Hetzner Console lists your servers and load balancers.** The lists stayed empty with "An unknown error has occurred". An error message inside the browser left out a word that Hetzner's page looks for.

### Smaller

- **Release notes now open on our own website.** In Settings, under About, Release notes opens ravelbrowser.com at the build you are running. It used to open GitHub.
- **The menus now always say folder.** Some of them called the same thing a group. Folders you already have keep their names.
- **The ravel command says clearly when something didn't happen.** A refused or failed step now ends with an error, so a script stops there. You can give text to fill as a plain word, and name a tab the same way in every command.
- **A closed split or stack under Recently closed now shows its icon.** It used to say "Split of 3 tabs" where other rows show the site; point at the icon to read that. The highlight of the first and last row also stays inside the rounded corners, there and in the browser list when you import.

### Engine: Ladybird of December 24, 2026

Highlights from the Ladybird team's work on the engine:

- Pictures are prepared only once you scroll near them, so long pages full of pictures do less work at the start.
- Live video and calls keep playing past a damaged picture, and give late sound more time to arrive.
- More work on fast scripts, such as ones that search in text or work with long lists of numbers.
- Shadows show on text inside drawings, and borders and rounded edges follow the page's design more closely.
- Several crashes are fixed, such as one when a page added text at the moment its look was changing.

## 0.1.0-nightly.13 · December 23, 2026 · Ladybird engine of December 23, 2026

### Fixed

- **Freezing background tabs now also works when Ravel starts right after you log in.** It could stay off until you restarted Ravel. If your computer can't freeze tabs, Settings, Performance now says so and why.
- **The page is where you left it when Picture-in-Picture ends.** Putting a video in Picture-in-Picture made its page jump to the top and stay there. Now you come back to the same place.
- **Links to other sites leave your Essentials alone in Mini Ravel too.** While an Essential was showing in Mini Ravel, a link to another site replaced its page. Now the Essential goes back to its tile as you left it, and the link opens in Mini Ravel.
- **Agents are told when an address can't be opened because its port number is impossible.** Ravel used to answer that such an address was open, although no page could ever load from it. Port numbers go from 1 to 65535; anything else is now refused with a message that says so.
- **History keeps a page's name when you leave before the page has loaded.** Opening a page you had visited before replaced its name with its address until the page gave a name again. Now the known name stays, and a new name still replaces it.
- **A web app that uses one name for all its pages keeps it when a reload fails.** Tabs, Pinned tabs and Essentials showed the site's address instead of the app's name if you had moved around in the app before the reload.
- **A link opened while Ravel is still starting now opens, exactly once.** Opening Ravel or a link a second time during a slow start could fail with an error, or open the link more than once. Now it waits up to 30 seconds for the first Ravel.
- **Assistants you allow to use Ravel can scroll and click on more sites.** Ordinary pages on sites with strict security settings were mistaken for a CAPTCHA, so everything there was refused. Real CAPTCHAs are still left to you.
- **You can drag a tab without switching to it.** The page you are looking at stays in front while you drag a tab, tile or stack, and a sleeping tab stays asleep, so you can drop one on the tab you are on to see both side by side. A click still answers as you press, and the page opens when you let go.
- **A split or a stack you close comes back whole when you reopen it.** Ctrl+Shift+T and Recently Closed on the start page bring back all its tabs in one step, side by side or stacked as before. Until now they were gone for good.
- **A folder you close comes back whole when you reopen it.** Ctrl+Shift+T and Recently Closed on the start page bring back its name, color, place, splits, stacks and inner folders, with its tabs asleep so even a big folder opens lightly. Undo after Clear brings folders back too.
- **Restarting Ravel after an update shouldn't make 1Password turn it away any more.** It could refuse until you closed Ravel and opened it yourself; do that once more after this update. When you ask for a login and a password manager can't answer, Ravel now says why and what to do, with a button to try again.
- **Clearing or deleting a Sandboxed Space also forgets the tabs you closed there.** Until now Ctrl+Shift+T could still bring them back until you quit Ravel. Tabs closed in your other Spaces are kept.

### Smaller

- **If Ravel is stuck and can't open a link from another app, your desktop now tells you.** After 30 seconds without an answer, a message names the site and says the link was not opened. Your desktop needs to support notifications.

### Engine: Ladybird of December 23, 2026

Highlights from the Ladybird team's work on the engine:

- Tabs you switch away from let go of some of the memory used to draw them sooner.
- The Ladybird team reports faster scripts, such as ones that search and replace text or copy lists.
- Charts and other drawings on a page skip drawing work that nobody would see.
- Pages keep running while the helpers that play their sound and video or decode their pictures start.
- Some pages built as grids line up closer to how other browsers show them.
- Text files on your computer with unusual endings open as text.

## 0.1.0-nightly.12 · December 22, 2026 · Ladybird engine of December 22, 2026

### New

- **Agents stay signed in to their own accounts after Ravel closes.** The Automation Space has logins of its own, saved encrypted on your computer; without a system keyring they are wiped when Ravel closes, and Settings can make them private or sign agents out. Some sites keep their login in a way Ravel can't save yet, so agents may have to sign in there again.
- **A calmer welcome: four quick choices, then a ribbon folds into your browser.** It asks about look and search, bookmarks, one shortcut and AI, and you can skip any of them or go on later where you left off. If you already use Ravel you won't see it, but Settings can show it again without changing anything.

### Fixed

- **A page that can't be reached no longer lands in your history or renames anything.** Pages, tabs, Essentials and Pinned Tabs keep the name and icon they had when a visit fails. Most failed visits saved in your history by earlier versions are cleared.
- **Buttons on the amber notes in Settings are easy to read in light mode.** The words were pale amber on pale amber. They are a dark brown now, and a little lighter than before in dark mode.
- **The Go to row always shows the real end of a site's name.** A long address with unusual characters, or a narrow window, could hide whose site it is. Now a name that is too long loses its start instead.
- **Not now in the welcome never gives an AI helper more than the screen shows.** If you picked Look only and then Not now, a helper that could click and type before got that back. Now it stays at looking.
- **Buttons on the red and blue notes in Settings are easy to read too.** Their words now get darker or lighter until they stand out, whatever color your Space has.

### Smaller

- **Settings says when a choice about AI helpers also signs you out in your Sandboxed Spaces.** The warning now also shows for a helper's logins, for hiding or showing the Automation Space, and for turning AI on when its logins are private.
- **The welcome says when picking an AI helper also signs you out in your Sandboxed Spaces.** It says so before you pick, in the same words as Settings, and only when it would happen.

## 0.1.0-nightly.11 · December 22, 2026 · Ladybird engine of December 22, 2026

### New

- **Tabs move into Mini Ravel and back without reloading.** Your scroll position, typed text and playing video come along, and the tab returns to its old spot instead of leaving a copy. Pages that start in Mini Ravel become tabs the same way, except in Spaces with separate logins, where they load fresh.

### Fixed

- **Pictures in Reddit comments now open in Mini Ravel as the picture, not as the comment again.** Links that open in Mini Ravel now tell the new site which site you came from, as they do in a normal tab, so sites that check it show what you clicked. Links that ask to keep that private still do.
- **Trying a site again after "Can't reach" now really tries again.** If your network wasn't ready the first time, such as right after starting your PC, a site could keep failing for up to a minute. Now Try again, reload, a new search or typing the address checks the network again.
- **Ravel saves your settings on a brand-new Linux account.** If your account had no settings folder yet, Ravel called its config read-only and forgot your welcome choices when you closed it. It now makes the folders it needs, readable only by you.
- **Ravel's menus, tabs and settings no longer look like a typewriter on some systems.** Ravel now brings its own interface font, Inter, so it looks right without installing anything. A font you set yourself still wins, and web pages keep their own fonts.
- **The ready-made downloads show their real version instead of calling themselves a test build.** The portable download and the command-line tools in the Arch package wrongly said they were test builds.
- **Ravel no longer crashes now and then in the last moment of quitting.** The part that collects crash details kept working while Ravel was already shutting down. It now stops first, and real crashes are still recorded.
- **Enter works in the search field Mini Ravel shows before it has a page.** It opens the address or searches for what you typed; before, nothing happened.
- **Typing a site's address and pressing Enter always goes to that site.** The command palette could open an old page from your history instead. Now "Go to" is the first row there, in the address box and on the start page, with search right below, and letters scattered through a long address no longer count as a match.

### Smaller

- **Closing your last Sandboxed tab takes finished Sandboxed downloads off the list.** It also signs you out of Sandboxed sites right away, even during a download, which stays listed until it is done. The files stay where you saved them, and with assistant access on, a Sandboxed Space keeps both its list and its logins.
- **Agents are told when Ravel can't open an address in a visible window.** Visible windows only open web addresses, but asking for a local file or a page written into the address itself used to be reported as opened while the window closed again at once. Now the reason comes back instead.
- **On a new account, a Boost file you add by hand shows up right away.** Ravel only noticed it after a restart if its settings folder didn't exist yet.
- **Ravel starts even if your system names one of its folders without a full path.** It ignores such a setting, as Linux rules ask, and uses the usual folder. Settings and tabs already saved in the other folder stay there but aren't read; run from a terminal, Ravel names the setting, the reason and the folder it uses.

### Engine: Ladybird of December 22, 2026

Highlights from the Ladybird team's work on the engine:

- Pages can now ask to share your screen. Your desktop's own dialog asks you first, every time.
- Many common script operations run faster, on sites from web mail to online editors.
- Ladybird has its own memory manager now, built to give unused memory back to your computer.
- Japanese and Chinese pages show emphasis marks and upright numbers in vertical text.
- Downloaded files get the same names as in other browsers.
- HDR photos show the right brightness on ordinary screens.

## 0.1.0-nightly.10 · December 21, 2026 · Ladybird engine of December 20, 2026

### New

- **Arch users can install and update Ravel from the AUR as ravel-browser-bin.** New versions now arrive with your normal system update instead of needing a manual download each time. Your settings and open tabs stay untouched when moving over from the earlier preview package.
- **Agents can now leave tabs for you in any Space where you allow them, not just Automation.** When you give an agent full access to a Space like Personal, it can keep a tab for you with the same small marker. Left tabs sleep without getting auto-archived and stay across restarts until you open, move, or close them, while Spaces with agents off still refuse.
- **Local assistants can now upload files into web pages without you picking each file by hand.** Uploads only work in Spaces where you granted full control, and only from folders you allow under Settings > Automation (Pictures and Downloads by default). Hidden files, keys, browser profiles, and system folders are always blocked, and every upload reports its file names, sizes, and site host.

### Fixed

- **New-tab links now open in Mini Ravel by default across all tabs, including Gmail Essentials.** Plain clicks on links that open a new tab or window now open in Mini Ravel, with a new "Open new-tab links in Mini Ravel" switch in Settings to turn it off and per-site choices still taking priority. Sign-in pop-ups, middle-click, Ctrl-click, Shift-click, and ordinary same-tab links keep their existing behaviour.
- **Heavy sites load and update faster with Ravel's built-in ad and cookie blocking turned on.** Nearly 300 cookie-banner and ad hiding rules now use faster matching inside the browser engine, cutting page-load and DOM-update overhead on busy sites with no reduction in what gets blocked.

## 0.1.0-nightly.9 · December 21, 2026 · Ladybird engine of December 20, 2026

### New

- **Ready-made Linux downloads let you install and try Ravel in under a minute without compiling.** Arch Linux users can install the prebuilt package with pacman (keeping full Intel, AMD, and NVIDIA GPU support) or build from the updated AUR package, and users on Fedora, openSUSE, Ubuntu, and Debian can unpack and run the self-contained portable archive.
- **Command palette rows show a tidy icon column instead of text pills.** Open, pinned, Essential, history, and archived rows line up with small status icons and a Space colour dot, tooltips explain each icon on hover, sleeping tabs dim cleanly, and the selected row spells out its states for keyboard users.
- **Agents can now leave tabs for you in the Automation Space until you look at them.** Left tabs stay asleep across restarts with a small marker until you open, move, or close them, and closed non-private agent tabs now appear in Recently closed. Sleeping agent tabs also no longer count against the awake page limit.
- **Ravel now keeps a local crash log in Settings > About that you can inspect, copy, or clear.** When a page crashes, Ravel saves the time, site name, crash reason, and engine error lines on your computer only, leaving out the site for Essentials and Sandboxed Spaces. If you turn on local automation, connected assistants can also read recent crashes (read-only) to help diagnose problems.

### Fixed

- **Agent tools no longer get blocked by hidden or invisible CAPTCHAs on web forms.** Only visible challenges count now, and when a form shows a real CAPTCHA widget, agents can still read the page and fill ordinary fields while leaving the challenge for you.
- **Agents can now research public websites in the Automation Space with Read-only access.** Turning on "Let agents browse public websites" lets agents open, navigate, read, and close their own signed-out tabs in the Automation Space and hand you public links without adding sites to Allowed websites. Clicking and typing still require Full access, and Allowed websites only gates signed-in reads.
- **Settings now lets you switch an agent Space's logins back to Off at any time.** Your Automation Space now starts signed out. You can turn shared logins back on in Settings > Automation.
- **Stacked media cards behind the front player card now have rounded corners.** When two or more videos or songs wait in the sidebar player, the edges peeking out behind the front card sit a little higher and match its rounded shape.
- **Media started from an Essential now funnels back to the Space you played it from.** Switching to another Space while an Essential video plays or sits in picture-in-picture now shows its funnel and Space chip on the sidebar player card.
- **Mini Ravel's Space menu and right-click menus now use the same frosted glass as the main window.** The Open in Space dropdown used to show as a flat box, and menus inside Mini Ravel could not blur the page behind them.
- **Wrapped links from Essentials and Pinned tabs now open in Mini Ravel with their logins.** Clicking a wrapped link (such as Gmail links) opens the destination once in Mini Ravel with your normal logins instead of dropping the link or jumping to an unrelated tab in a Sandboxed Space, while same-site sign-in redirects stay in the tab and Essential links never enter the sandbox.
- **Tab menus, Essentials menus and Mini Ravel titles now use the Mini Ravel name consistently.** The tab right-click menu and window title no longer say Peek, and right-clicking an Essential tile now includes Open in Mini Ravel.
- **Right-clicking highlighted text inside a link now offers search options alongside link actions.** Highlighting words inside a link or linked image now puts your search and open options above a divider ahead of the link actions, while plain link clicks stay unchanged.
- **Side menus in Site Controls now open one at a time and close cleanly.** Opening another side menu closes the first, clicking the same row or outside closes it, and Escape or Left returns to the card before closing it.
- **Command palette highlight stays on the selected row, and open tabs stay in recently used order.** The highlight no longer falls behind or hides on the first arrow presses, tabs keep their newest-first order across restarts, the search box stays at one height across views, and pressing the palette or History shortcut again closes the pop-up.
- **Mini Ravel now shows the crash card with Reload, and crash cards include Copy details.** When a page crashes in Mini Ravel it no longer stays blank grey, and clicking Copy details on any crash card copies the build, crash reason, and engine error with the site's address cut to its name.
- **Clicking a muted tab opens it instead of unmuting it.** Hovering a muted tab no longer highlights the whole row or draws the speaker icon over its title, and clicking the speaker itself still toggles mute.
- **Assistants can read and work with their own tabs again after those tabs have gone to sleep.** Frozen tabs thaw quietly and unloaded tabs reload by address without resending forms, stealing focus, or changing your active Space, while sleeping Essentials and tabs in Spaces with access turned off stay untouched.
- **Clicking, hovering, and typing on busy sites like X no longer trigger extra background work.** Link hovers no longer write the session and cookie files to disk, clicking outside login inputs no longer scans the page for password fields, typing the letter f inside a text box no longer pauses for link hints, and browsing history now saves in the background.
- **Opening a sleeping YouTube tab now resumes cleanly without playing, pausing, and reloading.** Videos that were paused before sleep stay paused instead of starting briefly and pausing when the page finishes loading, videos that were playing keep playing without an extra seek or rebuffer, and clicking play works on the first try.
- **Busy sites now share one network connection instead of opening several at once.** Ravel's web engine now includes the network library fixes used in official Ladybird builds, reducing extra handshakes and request stalls on sites that load many items from the same server.

### Engine: Ladybird of December 20, 2026

Highlights from the Ladybird team's work on the engine:

- 67 changes to how pages are laid out and styled.
- 66 changes to how pages and web features behave.
- 21 changes to how fast and how correctly pages run scripts.
- 14 changes to audio and video playback.

## 0.1.0-nightly.8 · December 19, 2026 · Ladybird engine of December 19, 2026

### New

- **Choose whether links to other websites open in Mini Ravel or normally.** Essentials and Pinned tabs now open links to other sites in Mini Ravel by default, while other tabs open normally. You can change either default in Settings under Mini Ravel, or override it for the current site in Site Controls.
- **You can now search highlighted text from the right-click menu and from the command palette.** Right-clicking highlighted text offers web search in a new tab or in Mini Ravel, opens web addresses directly, and drops navigation items to keep the menu short. Opening the command palette with text highlighted fills it in ready to search in Mini Ravel with Enter or in a new tab with Ctrl+Enter.

### Fixed

- **Turning signed-in access off now keeps agents out of your logins everywhere.** With saved logins off, reading, screenshots, page inspections, and page actions are all blocked on tabs that carry your logins. Tabs agents open in the Automation Space automatically run signed out so agents can still browse the web.
- **Paused videos now stay stacked behind new playback, and "Hide them" works after every pause.** Starting a new video keeps older paused videos you actually played stacked behind it so you can pick them back up. When "Paused videos you switch away from" is set to "Hide them", leaving a paused video now reliably hides its player card even when you switch tabs or Spaces right away.
- **Right-click menus now grow smoothly from where you click and keep the hover highlight steady.** Opening a menu scales in cleanly over 200 ms and reverses when it closes, or fades gently with reduced motion. Moving the pointer across rows and dividers glides directly to the option under the cursor without jumping or flickering.
- **History, the find bar, and onboarding now use the same frosted glass as other pop-ups.** Their dark grey overlay sheets are gone, and frosted pop-ups now gently deepen their tint over very bright or very dark pages so secondary text stays easy to read while keeping the blur and Space colour.
- **Menus, the command palette, and bottom strip pop-ups now match the shared frosted glass.** The command palette drops its dark grey sheet and uses the same frosted glass, corners, and row highlight as sidebar pop-outs, and menus follow your window corner setting.
- **Switching Spaces no longer hitches at the start of the slide, even with hundreds of tabs open.** The slide now starts straight away, whether you click a Space, use a shortcut, pick one from the command palette, or jump across several Spaces at once.
- **Page zoom now stays in sync across mouse wheel, shortcuts, site controls, and tab previews.** Zooming shows a small glass indicator with a quick Reset button, updates every open tab for that site, and shows a Reset link in tab hover previews when a page is not at 100%.
- **Opening a link in Mini Ravel from a Sandboxed Space now keeps its private session.** Right-clicking a link or opening Mini Ravel inside a Sandboxed Space no longer uses your normal logins. Opening it as a full tab, middle-clicking links, Ctrl+clicking links, or opening a site pop-up from it all stay in that same private Space.
- **Agents can never see or read your Essentials, and new Automation Spaces start signed out.** Every agent read, snapshot, screenshot, console check, and tab list now blocks or hides Essentials whatever a Space allows. New Automation Spaces also start with signed-in pages off while keeping existing settings unchanged.

## 0.1.0-nightly.7 · December 19, 2026 · Ladybird engine of December 19, 2026

### New

- **Space cards in Automation settings now carry a soft wash of each Space's colour.** The gentle left-to-right tint behind each Space's header makes it easier to tell your Spaces apart at a glance while keeping text clear in both dark and light modes.
- **You can now reorder Spaces by dragging their dots along the bottom of the sidebar.** Other dots slide aside to show where the Space will land, or you can right-click a Space dot and use Move left or Move right in Edit Space. Your order is saved across restarts and followed by Space switching, swiping, menus, and the command palette.

### Fixed

- **The search-box-only New Tab now opens in the same spot as the start page search box.** It lines up with the page area and sits at the same height as the start page search box, so switching between the two modes feels steady.
- **Start page cards now match Ravel's frosted glass, and the background glow fades smoothly.** The search box, suggestions list, and add-shortcut dialog use the same frosted glass, corners, border, and shadow as other pop-outs. The coloured background glow also blends smoothly without visible steps in dark or light mode.
- **Pop-outs, select lists, autofill, and the archive drawer now share the same glass style.** The stack picker follows your window corner setting, web select and autofill rows use the cleaner compact spacing, and the archived tabs drawer now casts a soft shadow.
- **Tightened privacy and automation safeguards across tabs, settings, and launches.** Sensitive fields stay hidden from automation results, Essentials tabs stay protected, browser privacy defaults stay locked off, crashed tabs no longer write memory dumps to disk, and links opened on first launch follow the same safety checks as running-window links.
- **Sleep now asks before unloading unsaved work, and saved tabs drop script links.** Sleeping a tab to unload now shows the Leave site question first when a page asks, while still keeping your scroll position and history on wake. Damaged saved-tabs files drop script and data links instead of restoring them, and Settings search titles match their rows.

### Smaller

- **Ravel stays quieter while idle and shows its window faster when you open it.** The unresponsive-page check now pauses when hidden or minimised and checks a quiet visible page far less often, while still catching hung tabs. On launch, the window draws before ad-block lists are built, keeping the first page filtered, and the Nix package skips a redundant startup check.

### Engine: Ladybird of December 19, 2026

Highlights from the Ladybird team's work on the engine:

- Passwords and sign-in tokens sent to websites are no longer saved in the page cache on disk.
- Clicking a page to stop middle-button auto-scrolling no longer clicks links underneath.
- File downloads work on sites like GitHub releases that attach strict sandbox headers.
- Faster page layout, script execution, and accessibility tree building across sites.

## 0.1.0-nightly.6 · December 19, 2026 · Ladybird engine of December 17, 2026

### New

- **When memory runs low, pages shown after sending a form can be unloaded, biggest first.** They go only after other tabs and come back by their address, so the form is never sent again; otherwise they stay loaded as before. Most text you typed comes back, but passwords and codes never do.
- **The highlight behind the active tab now glides to the tab you switch to.** It used to jump from row to row. Switching Spaces still moves it at once, and with Motion set to Reduced in Appearance it jumps as before.
- **Dragged tabs now lift when you pick them up, open a space where they will land, and settle into it.** The tabs below the space slide aside as you move, the same way in a folder, in the loose list and across into Pinned. Press Escape and everything glides back.
- **Essentials and tile folders make room as you drag a tile over them.** The other tiles slide aside and an empty tile shows where yours will go, or drop on the middle of a tile to stack them. The dropped tile settles in with the bounce you chose.
- **Folders in the sidebar now open and close smoothly, their tabs sliding in one after another.** Closing a folder tucks its tabs away quickly, and the rows below glide up or down instead of jumping. With Motion set to Reduced in Appearance the tabs only fade.
- **Pinning a tab or adding it to Essentials now shows it travelling to its new place.** The tab glides from where it was to where it goes, and back again when you take it out. With Motion set to Reduced it fades in at its new place instead.
- **Tabs and tiles in the sidebar now sink a little when you press them and spring back when you let go.** How much they bounce back follows the Bounce setting in Appearance. With Motion set to Reduced they show a pressed shade instead and don't move.
- **New tabs now slide into the sidebar, and closed tabs fold away.** The tabs below make room or close the gap with a glide instead of jumping. With Motion set to Reduced in Appearance tabs only fade in and out.
- **A new ravel-portable package brings working graphics to Arch, Fedora, Ubuntu and other distros.** It carries its own graphics drivers, so pages and effects draw on Intel and AMD graphics without extra setup. On NixOS, keep using the regular package, which uses the system's drivers.
- **Search and switch Ravel's tabs from your own desktop launcher.** Walker, Rofi, Fuzzel, Wofi, Vicinae, KRunner, Ulauncher, Tofi, bemenu and Anyrun are supported. Run "ravel launchers connect" with your launcher's name to set it up, and "ravel launchers disconnect" to remove exactly what it added; nothing is installed until you ask.
- **The sidebar player now follows you across Spaces and points to the Space where your media plays.** Several videos or songs stack up so you can switch between them, paused ones show which Space they are from, and a Space's dot takes its colour while something plays there. New Media settings choose what follows you and for how long.
- **New tabs and closed Spaces now open on Ravel's own start page.** Closing a tab returns to the tab you used just before if it is still awake instead of waking pinned tabs, or shows a search box, your shortcuts, and recently closed tabs. New Tab opens a faint draft row that folds away if left empty, and you can customize the page or pick a website in Settings.
- **Ads, trackers, and cookie pop-ups are blocked out of the box using lists bundled offline.** You can turn ad or cookie blocking off in Settings or for a single site from its address bar controls, with zero background downloads unless you opt in to daily updates.
- **The About page in Settings now shows the date your Ravel build was made.** You can tell at a glance whether you are on a recent build, right next to the version number. Copying version info also includes a short build code for bug reports.
- **The command palette, menus and downloads list now open with smoother motion.** Pressing Tab in the command palette narrows results to Tabs, Spaces, Actions, History or Archive with a filter chip, and Backspace clears it. Results cascade in with a gliding highlight, menus open from where you clicked, downloads rise from the bottom, and reduced motion fades instead.
- **Switching Spaces now slides whole pages across the sidebar.** Picking a Space dot, using a shortcut or swiping with two fingers slides the tab list on a smooth spring while keeping Essentials, the address bar and the bottom strip still. With Motion set to Reduced in Appearance, Spaces cross-fade instead.
- **Settings → About now shows a nightly build number.** Each update moves the number up by one so About, the version copy, and the release notes all name the same build.
- **You can now turn smooth scrolling on or off in Settings.** Turn it off in General to make mouse wheel clicks jump straight to the spot and stop touchpad flicks from coasting, while keeping two-finger scrolling direct. Reduced motion turns smooth scrolling off automatically, and websites now get your Reduced motion choice too.

### Fixed

- **A tab left showing under a collapsed folder now stays visible when you click another tab.** It used to disappear back into the folder as soon as you switched away. Any tab you open in that collapsed folder stays visible too until you collapse the folder again, close it, or move it out.
- **Tabs from another Space, or ones you just closed, no longer stay drawn in the sidebar.** After switching Spaces or closing tabs quickly, an old tab could stay half-hidden behind a split row or another tab until you restarted Ravel. It now disappears right away.
- **Play and picture-in-picture in the sidebar player now work on a sleeping video in another Space.** The tab wakes or reloads in the background and goes on from where you left off, without leaving your Space. If the site wants a click before it plays sound, the player says Tap to resume and takes you to the tab.
- **Non-square site icons keep their shape in History and the command palette.** Wide or tall site icons used to stretch to fill the square icon slot in the History drawer and command palette instead of staying centered at their natural shape.
- **Frozen tabs now give back almost all of their memory.** A frozen tab used to keep 70 to 260 MB that compressing could not reach; now it keeps a few MB, and its video decoder sleeps with it. A frozen tab still uses some memory; an unloaded one doesn't.
- **Big tabs that never finish loading now unload on time.** A tab still loading when it was due to unload used to stay loaded and frozen for good. Ravel now stops its load and, if it still won't finish, unloads it a minute later; when memory runs low, big tabs go first.
- **The highlight around the selected tab is no longer cut off at its left and right edges.** Its soft glow and thin rim now show all the way round, at every sidebar width.
- **Ravel no longer runs out of open files with dozens of tabs.** It starts with the highest open-file limit your system allows, and saving your session still works, or fails gently, when that limit is reached.
- **The Settings tab shows a close button again when you point at it.** Ravel pages like Settings can't be unloaded, so their row now offers close (×) instead of the unload (–) button that did nothing. Other tabs keep unload, then close, as before.
- **If your settings file breaks while Ravel runs, local automation turns off until it is fixed.** Your look, tabs and Space settings stay as they were, and Settings shows why. Fix the file and automation comes back as it was.
- **Desktop launchers never see or open tabs from your Sandboxed Spaces.** Page titles reach the launcher cleaned, so a page can't fake another entry. While launcher search is on, any program running as you, AI agents included, can list tab titles and switch tabs, so Settings now says so.
- **Agents reading a page that didn't load now get an error, not the browser's error page.** The error says what went wrong, such as an unknown site, a refused connection or a page that answered with an error code.
- **Very long links opened from other apps now open in Ravel.** Links over about 8,000 characters used to be refused, even when Ravel wasn't running.
- **A site that tries to download many files at once now asks you first.** The first file is saved and the rest wait for Allow or Block, which Ravel remembers for that site; files the page made itself can't be fetched again, so after Allow Ravel asks you to start those from the page. Agent tabs never ask and save only the first file.
- **Ravel now reads your settings file exactly as its command-line tools do.** Settings written with quoted or dotted names, or in braces, used to be skipped, so a Space set to keep agents out could let them in. A file the tools already called broken now gets safe defaults until you fix it.
- **With ravel-portable, apps that Ravel opens start with their usual settings.** Ravel's own graphics settings no longer reach the browser, file manager, password manager or Send To command it starts, where they could break them. With no desktop opener available, Ravel no longer starts a web browser on its own.
- **Ravel no longer quits at start when it can't load any graphics driver.** It now draws with the processor instead and says so once: pages work, but scrolling and effects are slower. The message points to ravel-portable or nixGL for faster drawing.
- **Rules files on Ubuntu, Debian and Fedora no longer get a false "other users can change it" warning.** These systems make new files writable by a group that only you are in. Ravel now accepts that, and still ignores run hooks in a file that other people really can change.
- **The sidebar player shows only media you played: about 10 seconds with sound, or paused by you.** Opening a video page or a preview that starts by itself no longer puts it in the player, and while your video is on screen nothing else shows unless it is really playing, like music in another tab. A video in picture-in-picture shows in the player, pointing to its Space, with a button that takes you back to its tab.
- **Starting a new video puts older paused videos away from the sidebar player.** Pausing what you are watching no longer brings back an earlier paused video, and finished videos clear after a few seconds. You can also choose in Media settings whether paused tabs you leave get a sidebar player.
- **Dropdown menus on web pages open again.** Clicking a page's dropdown (like "Choose One" on a sign-up or benefits form) now opens a list right below it that you can pick from with the mouse or keyboard, and Escape or a click elsewhere closes it without changing anything. Before, the click did nothing and could leave the other dropdowns on the page stuck too.
- **Pages now scroll and animate at your monitor's real refresh rate.** Ravel previously kept pages capped at 60 frames per second even on high-refresh displays. Each window, including Peek and Picture-in-Picture, now matches the monitor it is on and updates when you move it between screens, without waking sleeping tabs.
- **Touchpad flicks now glide to a smooth stop, and horizontal scroll wheels go the right way.** Lifting your fingers after a touchpad swipe used to stop the page dead, and tilting the wheel sideways scrolled the wrong way. Swipes now coast to a stop, holding Shift while turning the wheel scrolls sideways, Alt with the wheel now scrolls normally, and each click scrolls as far as your desktop's setting says.
- **Pages that use 3D graphics no longer crash the browser's graphics helper.** Opening pages that start WebGL, including YouTube, used to restart the graphics helper on Linux and could fall back to slower software drawing for the rest of the session. Those pages now stay on the GPU without crashing.
- **Opening many tabs quickly uses far less memory and swap.** Ravel now watches its own memory use and swap space, unloading the largest sleeping tabs early when needed, compresses sleeping tabs faster, unloads ordinary tabs after 15 minutes instead of 30, and lets stale form-result tabs unload safely.
- **Auto-archive skips tabs with unsaved work or active tasks.** Background tabs with unsaved forms, picture-in-picture video, active downloads, open prompts, or developer tools are kept safe until you finish.
- **Closing tabs, navigating away, or quitting now asks before leaving unsaved work.** Pages with unsaved changes prompt in the browser so you can stay or leave instead of losing edits, including when closing folders or Spaces or restarting to update, and sites get a chance to save before they close.
- **Damaged saved tabs and history files now recover automatically from backups.** Ravel keeps recent backup copies, moves damaged files aside instead of throwing them away, lets you know when your tabs are restored, and leaves files from newer versions untouched.
- **Floating videos you opened yourself stay open, and paused videos stay put.** Returning to a video's tab no longer closes a floating video you opened by hand, while automatic floating videos still tuck back into the page. Switching tabs right after pausing a video no longer pops it out.
- **Tab switching, sidebar focus, and site icons behave cleanly.** Ctrl+Tab skips sleeping tabs and tabs hidden inside closed folders, and clicking the sidebar, closing menus, or pressing Escape returns focus to the page while Find takes your first keystrokes. Opening another site in the same tab drops the previous icon.
- **Sites remember things like YouTube theater mode after you restart Ravel.** When Ravel brings your tabs back on launch, temporary session cookies now come back too, including after a crash. Sandboxed Spaces still forget theirs when Ravel closes.
- **Settings search highlights one result at a time, jumps to the setting, and uses plain labels.** Hovering a search result now highlights only that row instead of every row, clicking or pressing Enter opens and focuses the setting on its page, and results show plain section names and current values without internal setting names.
- **Switching from a scrolled Space no longer leaves the next Space's sidebar blank.** Returning to a shorter Space after scrolling a longer one, such as an imported Space, could leave its folders and tabs hidden until you switched away and back again. Each Space now replaces the sidebar list cleanly so every folder and tab draws right away.
- **Closing a Peek window with unsaved typing now asks before leaving, and Esc stays inside text boxes.** Pressing Esc while typing in a Peek window now goes to the page instead of dismissing the window. Closing, expanding, or restarting with a Peek window—or unloading a tab with the close button—now asks before leaving when the page warns of unsaved changes.

### Smaller

- **Ravel can tell you why a tab it would unload is still loaded.** The detailed status lists each such tab with its reason, such as still loading or unsaved edits, and says when a sent form's page was unloaded for memory. An agent asking to put an Always awake tab to sleep is told no.
- **Switching to a Space with many tabs is now several times quicker.** The sidebar no longer tears down every row of the Space you leave while it draws the new one, so a Space with 200 tabs shows up in a fraction of the time it used to take.
- **An open folder's name no longer lights up when you point at it.** A closed folder still does. With the keyboard, a thin ring shows which folder has focus.
- **Tabs and tiles in the sidebar now open as soon as you press them, not when you let go.** Dragging them still works, and the page only takes the keyboard once you let go without dragging. Middle-click, right-click, the close button and split views still act when you let go.
- **The sidebar now scrolls to show the active tab when you switch to one that is out of sight.** It scrolls just far enough to show the whole tab and leaves the list alone when the tab is already in view. With Motion set to Reduced it jumps there at once.
- **Paused videos and music in background tabs no longer keep Ravel busy.** Ravel used to check a tab's media every second and a half for as long as the tab stayed open, and now checks only while something plays and for a few seconds after you pause, skip or switch to it. The sidebar player and picture-in-picture work as before.
- **Switching tabs and Spaces stays smooth when you have many tabs open, even while the disk is busy.** Ravel now saves your open tabs in the background instead of pausing the window to write them, and skips the save when nothing changed. Quitting still saves everything before Ravel closes, and a crash during a save keeps your last saved tabs.
- **Idle or slow programs can no longer tie up the local automation service.** Connections that stall are closed, so other scripts and the command-line tool still get an answer.
- **The open-source licenses page now lists toml++.** Ravel now uses it to read its settings files, so its license ships with Ravel too.
- **Outside NixOS, Ravel tells you when NVIDIA's own driver means it has to draw with the processor.** The notice suggests nixGL or your distro's Ravel package for faster drawing. Laptops that also have an Intel or AMD graphics chip draw with that chip and see no notice.

### Engine: Ladybird of December 17, 2026

Highlights from the Ladybird team's work on the engine:

- 76 changes to how pages and web features behave.
- 73 changes to how fast and how correctly pages run scripts.
- 72 changes to how pages are laid out and styled.
- 14 changes to how pages and images are drawn.
- Pages with extremely deeply nested HTML no longer crash the tab.
- Color emoji now show up on Linux even when no emoji font is installed.
- Many speed-ups to how quickly pages run their scripts.
- More animated SVG graphics now play correctly.
- Selecting and copying long passages of text is faster.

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
