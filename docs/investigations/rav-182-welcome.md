# RAV-182: the new welcome, built

The mockup Erik approved on Dec 22 (`docs/design/rav-182/welcome-mockup.html`) is now Ravel's welcome: a first screen, four steps, and the ribbon that folds into the R and opens the browser. Each choice is an ordinary Ravel setting, written the moment it is picked.

## Beside the mockup

Left the mockup, right Ravel, both 1280x800. Ravel is drawn on software OpenGL in an invisible window.

![The steps](rav-182-welcome/steps.webp)
![The ribbon](rav-182-welcome/ribbon.webp)
![The browser opens](rav-182-welcome/opening.webp)

A small window, 760x560. The mockup's own picture is cut off at the bottom; Ravel keeps the buttons in sight and scrolls the rest.

![A small window](rav-182-welcome/small-window.webp)

What still differs:

- **The colours of the frame, sidebar and start page** are Ravel's own glass and Space colours. The mockup has plain greys. Nothing lies behind the window in these pictures, so its glass looks darker than on a desktop.
- **The headings** are a hair wider. The mockup's font has a narrower cut for large letters and the font Ravel ships has not, so the letters are set closer together instead.
- **The browsers and launchers** listed are made up in both.
- **The mockup's phone layout** (words low on the first screen) is left out: Ravel's window can't get that small.

## Words that changed, because the mockup's were not true

| Where | Mockup | Ravel |
| --- | --- | --- |
| Keep AI off | Nothing outside Ravel can see or touch your tabs. | Nothing outside Ravel can read your pages, click or type. |
| Look and act | My helper can also click and type. | My helper can also click, type, and upload files from Pictures and Downloads. |
| KRunner | Your usual shortcut finds Ravel's tabs too. | It finds Ravel's tabs too, after your next login. It needs python3-dbus. |
| Walker | (the same line) | It gets a Ravel menu with your tabs, after your next login. |
| Vicinae | (the same line) | Run "Reload Script Directories" in it once, then pick "Ravel Tabs". |
| Other launchers | (the same line) | Pick "Ravel Tabs" in it to find your tabs. |

Runic's palette keeps the mockup's line, which is true for it. If the folders a helper may upload from were changed in Settings, "Look and act" no longer names Pictures and Downloads.

"Keep AI off" changed because Ravel's launcher connection, which is a separate switch, can list the titles of open tabs to programs on the same computer.

New lines the mockup had no case for: looking for browsers, no bookmarks found, bookmarks that can't be read, a launcher that can't be connected, a search address that is missing or has no `%s`, a settings file that can't be changed, bookmarks already brought before Ravel was closed halfway ("Nothing more" instead of "Start fresh"), the Space a copy goes into when it is not the one on screen, and, in the AI step, rights that were already set up differently in Settings. A browser with pinned tabs says how many.

One thing the mockup doesn't show: **Escape does the same as "Skip setup"**, on every screen.

## What each AI choice sets

| Choice | Automation | The helper's own Space | Websites there | Your logins |
| --- | --- | --- | --- | --- |
| Keep AI off | off | as it was before the welcome | as it was before the welcome | never |
| Look only | on | read-only | any public site | never |
| Look and act | on | full control | any public site | never |

No other Space is touched, and Essentials stay invisible to helpers whatever is picked. **"Keep AI off" and "Not now" put back exactly what was there before the welcome**, whatever was picked in between, and also when Ravel was closed or crashed halfway. So switching AI on in Settings later gives the least again: read-only, and only sites you allow. What was there is written to disk before the first change, and forgotten only once the welcome is finished and the settings are on disk. Until the review, both could leave full control and all public sites behind.

The note under the choices says whose logins a helper uses, in the same words as Settings, which both take from one place:

- **Usually:** agents have their own logins in their Space, never yours, and stay signed in after Ravel closes. Without a keyring that keeps them, the second half is left out.
- **If you have a Sandboxed Space:** agents and your Sandboxed Spaces use the same logins, and switching AI off also signs you out there.
- **If Settings gives helpers your logins, or lets them into other Spaces:** it says that instead.

## How it behaves

- **Closing halfway:** it comes back at the same step with every choice kept, including a launcher picked but not connected yet.
- **Back:** bookmarks are not copied twice. "Start fresh" after a copy takes the copy out again. After closing halfway Ravel can't take that earlier copy out any more, so the step says those bookmarks are already there. Another launcher disconnects the first one, but only if this welcome connected it, also after closing halfway.
- **A launcher that can't be connected:** the one you had before stays.
- **Settings → Import** keeps its own choice of Space while the welcome is open. From a Sandboxed Space the copy goes into a regular one, and the step names it.
- **Not now** goes back to Ravel's own choice, or to what was set before if the welcome was opened again.
- **People who already use Ravel** never see it by itself. "Show the welcome again" is at the foot of the first part of Settings → Appearance, and in the app menu. Looking at it again writes nothing until something is picked.
- **Left out of the welcome, in Settings as before:** passwords, the backup browser and the browser layout. The check opens each one there.
- **The ending** falls back to the icon fading in with reduced motion, without a graphics card, if the ribbon isn't ready within 0.3 s, or if frames come too slowly. A click, a key or a resize ends it at once, and after 7 s it ends whatever happens.

## A fault found on the way

The page engine collects every child process that ends, so Qt sometimes never learns how a command it started ended. Connecting a launcher then looked like a failure though it had worked. The welcome now goes by what the command reports.

## Smaller code

The ribbon and welcome sources went from 6,704 to 5,236 lines, including the new screens and a new 900-line check. Gone: the old wizard, the ribbon's five resting shapes, its still pictures, going back, step-down, its test screen and `--verify-ribbon`.

## Start-up time

Time from start to the first picture in the window, on a brand-new profile and on one where the welcome is done. Nine starts of each in turn, on software OpenGL in an invisible window, on a busy PC:

| | Middle | Fastest | Slowest |
| --- | --- | --- | --- |
| With the welcome | 0.85 s | 0.74 s | 1.11 s |
| Without it | 1.20 s | 1.00 s | 1.69 s |

The welcome comes up sooner because it is simpler to draw than the browser, which isn't drawn until the ending. A normal start doesn't load the welcome at all. With a graphics card both will be faster, and the difference smaller.

## Checks

- `--verify-welcome` (129 checks, offscreen): every step, Back, Not now, Skip setup from every screen, Escape, closing at every step, keyboard only, five window sizes, dark, light and reduced motion, no graphics card. Each choice is read back from the settings file, the copied bookmarks from the sidebar, and the launcher from what the `ravel` command was asked. After the review it also goes through 22 orders of AI picks, with and without closing in between, and compares the rights left behind, and what switching AI on in Settings gives afterwards, with a profile that never saw the welcome. With the old behaviour put back, 15 of the new checks fail.
- **A crash as the welcome ends:** `--verify-welcome` starts three browsers, picks full access, takes it back, and kills each one in the moment the welcome ends. AI is off in the settings every time. Settings that can't be saved right then keep the record of what was there until they can.
- `scripts/ribbon-drawing-check.sh`: the ending with its real shaders: drawn at 10 of 10 moments, lands exactly on the icon, turns into the plain icon when frames are slow, and ends when the window is covered.
- `ravel-welcome-ribbon-tests`: the ribbon's path at ten window sizes.
- With the agents' own logins merged in, these pass: `--verify-welcome`, `--verify-agent-logins` (77 checks), `--verify-settings`, `--verify-import`, the ribbon check, all 35 C++ test programs, 235 Rust tests, formatting, lint and the release-note check.
- Before that merge, all 39 `ravel-shell` checks then in `AGENTS.md` passed on the Ladybird of December 22, each on its first run, as did the known-bugs run (3,000 rounds) and the flake check. The rest of them were not run again after it. `--verify-before-unload`, which passed only sometimes before, passes 6 of 6 with the version that came in from main.

## Not verified

- **A real graphics card, a weak laptop, and how smooth it feels.** Everything here ran without a graphics card and nothing was put on Erik's screen. The ribbon's drawing was measured on Erik's card in RAV-201 (at most 0.13 ms a frame); the shaders have hardly changed since, but this ending was not measured again.
- **Launchers in use.** The real `ravel launchers connect` command was run for ten launchers in a throwaway home and answers as the welcome expects. No real launcher was opened, and nobody logged out and in again.
- **Screen readers.** Every control has a name and a role; no reader was run.
- **Bigger text, other languages, and more than one screen scale.**
- **Another machine.** The cloud run follows the review.

## The reviews, and what was left as it is

The must-fix, the five should-fix items and these small ones are done: Enter held down counts once, one Escape is enough while a launcher takes its time, the first screen is read out, upload folders and Sandboxed Spaces are named truthfully, KRunner and Vicinae say what they need, and Escape is in the list above.

Left as it is:

- **Bookmarks brought before closing halfway can't be taken out again by the welcome.** Ravel only remembers how to undo a copy while it runs. The step now says they are already there instead of claiming a fresh start.
- **Escape while a launcher takes its time** still waits for the answer, 5 seconds at most, so that a failed connection can be put right first.
- **An empty Automation Space** can stay behind after picking AI and changing one's mind. It is hidden while AI is off, and Settings makes the same one.
- **"Not now" on a third look can give more than is set at that moment.** Someone with Full access picks "Look only", quits without finishing, and later picks "Not now": they get back the Full access they had before. It is what they had chosen themselves, but going by the smaller of the two would be safer.
