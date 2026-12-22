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
| KRunner | Your usual shortcut finds Ravel's tabs too. | It finds Ravel's tabs too, after your next login. |
| Walker | (the same line) | It gets a Ravel menu with your tabs, after your next login. |
| Other launchers | (the same line) | Pick "Ravel Tabs" in it to find your tabs. |

Runic's palette keeps the mockup's line, which is true for it.

"Keep AI off" changed because Ravel's launcher connection, which is a separate switch, can list the titles of open tabs to programs on the same computer.

New lines the mockup had no case for: looking for browsers, no bookmarks found, bookmarks that can't be read, a launcher that can't be connected, a search address that is missing or has no `%s`, a settings file that can't be changed, and, in the AI step, rights that were already set up differently in Settings. A browser with pinned tabs says how many.

## What each AI choice sets

| Choice | Automation | The helper's own Space | Websites there | Signed in |
| --- | --- | --- | --- | --- |
| Keep AI off | off | as it was | as it was | no |
| Look only | on | read-only | any public site | no |
| Look and act | on | full control | any public site | no |

No other Space is touched, and Essentials stay invisible to helpers whatever is picked. If Settings already lets a helper into other Spaces, or gives it your logins, the note under the choices says so instead of promising a separate, signed-out Space.

## How it behaves

- **Closing halfway:** it comes back at the same step with every choice kept, including a launcher picked but not connected yet.
- **Back:** bookmarks are not copied twice. "Start fresh" after a copy takes the copy out again. Another launcher disconnects the first one, but only if this welcome connected it.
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

- `--verify-welcome` (84 checks, offscreen): every step, Back, Not now, Skip setup from every screen, Escape, closing at every step, keyboard only, five window sizes, dark, light and reduced motion, no graphics card. Each choice is read back from the settings file, the copied bookmarks from the sidebar, and the launcher from what the `ravel` command was asked.
- `scripts/ribbon-drawing-check.sh`: the ending with its real shaders: drawn at 10 of 10 moments, lands exactly on the icon, turns into the plain icon when frames are slow, and ends when the window is covered.
- `ravel-welcome-ribbon-tests`: the ribbon's path at ten window sizes.
- All 34 C++ test programs, the known-bugs run (3,000 rounds), 232 Rust tests, formatting, lint, the flake check and the release-note checks pass.
- Of the 38 `ravel-shell` checks in `AGENTS.md`, 37 pass. Some needed a second run by themselves, because other work kept this PC busy: address retry, link routing, agent bridge, lifecycle and motion.
- **The 38th, `--verify-before-unload`, passes only sometimes on this branch:** 4 of 18 runs. It loses a closing page's last message, which main has since repaired in the check itself (RAV-106). With main's version of the check on this branch's code, 4 of 4 runs passed. This branch gets it when it takes in the newer main.

## Not verified

- **A real graphics card, a weak laptop, and how smooth it feels.** Everything here ran without a graphics card and nothing was put on Erik's screen. The ribbon's drawing was measured on Erik's card in RAV-201 (at most 0.13 ms a frame); the shaders have hardly changed since, but this ending was not measured again.
- **Launchers in use.** The real `ravel launchers connect` command was run for ten launchers in a throwaway home and answers as the welcome expects. No real launcher was opened, and nobody logged out and in again.
- **Screen readers.** Every control has a name and a role; no reader was run.
- **Bigger text, other languages, and more than one screen scale.**
- **Another machine.** The cloud run follows the review.
- **The newest main.** Main moved to the Ladybird of December 22 while this was built. The branch has main up to RAV-194 and RAV-195, and everything above was run on that.
