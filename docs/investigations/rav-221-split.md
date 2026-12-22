# RAV-221: splitting the file that runs web pages

`shell/src/engine/RavelWebViewItem.cpp` was 9,369 lines at `86755c4`. This is the plan for splitting
it, following RAV-77 (TabManager): one class, one header, several `.cpp` files with one subject each.
Code is moved, not rewritten.

## The parts

Every file is `shell/src/engine/RavelWebViewItem<Part>.cpp` unless a full name is given.

| Part | What goes there | State it needs beyond the class's own members |
| --- | --- | --- |
| `RavelWebViewItem.cpp` | Constructor and its timers, the view registry, simple properties (tab, Space, sleeping, agent, picture-in-picture), site icon, colours and dark mode, mute, page full screen | none |
| `RavelPageView.h` | `RavelPageView`, the engine's view of one page. It lived inside the `.cpp`; every part calls it, so it becomes a header only these files include | its own list of live views |
| `Page` | `ensurePageView()` (start or adopt a page and wire about 35 engine callbacks), `clearAllPageViewCallbacks()`, handing a live page to another view, recreating it for another session, rows of a select list | page waiting to be adopted (shared with `Links`); pending parent page, pending hand-over (local) |
| `Close` | Unloading, shutdown, a clean close in the background, "leave this page?" | views closing in the background (local) |
| `Navigation` | Load an address, HTML, back, forward, reload, stop, loads held at startup or for a fresh lookup, the load a link hands to Mini Ravel | link waiting for Mini Ravel (shared with `Links`); loads the person asked for (local) |
| `Links` | Where a clicked link opens: this tab, a new tab or Mini Ravel; the hidden page that decides it | hidden pages being decided (local) |
| `Problems` | Crash and "not responding" states, and getting out of them | none |
| `FindZoom` | Find in page, zoom, page position to view position | none |
| `Autofill` | Finding sign-in fields and filling them in | none |
| `ContextMenu` | The right-click menu and what it does: selection, clipboard, image, media, saving a file | none |
| `Dialogs` | Paste question, select drop-down, choosing files (also for agents) | none |
| `Scripts` | Running scripts, console messages, Reader and page text | none |
| `Sleep` | The processes a page runs in, unloading a sleeping tab and bringing it back | none |
| `Viewport` | Size, scale, screens, window connections | render-thread state |
| `Presentation` | Frames on screen: Wayland surfaces, shared GPU buffers, software fallback, status text overlay, screenshots | render-thread state |
| `Input` | Mouse, wheel, keys, vim keys, text input, cursor, clicks made by agents and tests | none |
| `RavelWebViewItemInternal.h` | Only what two parts share: render-thread state, the three shared variables, `clearAllPageViewCallbacks()`, the scroll benchmark's clock | |

## Why these lines

- **State decides, not size.** The file had 13 file-wide variables. With these parts, 10 stay private to one
  file. Three are shared: the page waiting to be adopted with its private flag, and the link waiting
  for Mini Ravel. Each is still defined once.
- **`ensurePageView()` stays whole.** It is 1,094 lines and makes `Page` the biggest part. Cutting it
  up means turning callbacks into functions: that's a rewrite, so not here.
- **Unload and shutdown sit together** in `Close`: they are near twins and are usually fixed together.
- **Agents have no part of their own.** What they use is three subjects: scripts and page text
  (`Scripts`), choosing files (`Dialogs`) and clicks (`Input`, which owns the button tables).
- Downloads are one function here (the rest is `DownloadGuard`), and media is five short ones, so
  neither gets a file.

## What could become its own class later

1. **Presentation**: the best candidate. It talks to the rest through a frame, a size and a mode.
2. **Links**: the hidden pages and their decision hardly touch the item; the callbacks are already its way out.
3. **Problems**: the "not responding" probe is a small state machine with its own timer and clock.
4. **Scripts**: the script queue and the console log, each with its own state.
5. **Autofill**: mostly script text and one timer.

`Navigation`, `Page` and `Close` share too many flags for that today.

## Steps

One commit each, each building: the source list in CMake; `RavelPageView.h`; `RavelWebViewItemInternal.h`
(the only commit that changes how anything is declared); one per part; then unused includes in
`RavelWebViewItem.cpp`; then docs.
