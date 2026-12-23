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

# Result

Built and checked on the development PC, against `main` at `86755c4`. The code is the same as at the
end of the "drop the includes" commit; only documents follow it.

## Sizes

| File | Lines |
| --- | --- |
| `RavelWebViewItemPage.cpp` | 1,438 |
| `RavelWebViewItemInput.cpp` | 1,336 |
| `RavelWebViewItemPresentation.cpp` | 1,208 |
| `RavelWebViewItem.cpp` | 580 |
| `RavelWebViewItemViewport.cpp` | 563 |
| `RavelWebViewItemClose.cpp` | 525 |
| `RavelPageView.h` | 522 |
| `RavelWebViewItemAutofill.cpp` | 517 |
| `RavelWebViewItemNavigation.cpp` | 487 |
| `RavelWebViewItemScripts.cpp` | 483 |
| `RavelWebViewItemLinks.cpp` | 467 |
| `RavelWebViewItemProblems.cpp` | 429 |
| `RavelWebViewItemContextMenu.cpp` | 385 |
| `RavelWebViewItemSleep.cpp` | 281 |
| `RavelWebViewItemFindZoom.cpp` | 279 |
| `RavelWebViewItemDialogs.cpp` | 227 |
| `RavelWebViewItemInternal.h` | 61 |
| Total (was 9,369) | 9,788 |

`RavelWebViewItem.h` is unchanged (1,043 lines), so moc, QML and every user of the class see the same thing.

## Moves only

`python3 docs/investigations/rav-221-split/check-moves.py` reads both versions from git and exits 0:

- All 8,635 non-blank lines of the old file are in the new files as often as before, except
  three includes nothing uses (`<QCursor>`, `<QInputDevice>`, `<QMimeData>`) and one closing brace of a namespace.
- All 305 top-level blocks (functions, classes, variables, each with its comment) are in exactly one new
  file. 302 are whole and unchanged; 3 were groups of neighbouring variables that were separated, and each
  variable is found once.
- What is not a move, all in the "share" commit: one benchmark helper became `inline`; one function and three
  variables left the anonymous namespace, with 4 declarations for them in `RavelWebViewItemInternal.h`.
- New lines: `#include`, namespace and guard lines, one comment per file, and the comments in that header.

The checker was itself checked: changing one number in one function makes it fail.

## Symbols

```sh
nm -C --defined-only ravel-shell | sed -E 's/^[0-9a-f]+ //' | grep -E '^[TBDRVu] ' \
  | grep -E 'Ravel::(RavelWebView|RavelPageView)' | sort
```

412 before, 416 after. The 412 are identical, including all 326 member functions of `RavelWebViewItem`; the 4 new
ones are the shared function and variables above. Weak copies of templates and inline functions
differ by a handful, because the compiler inlines them per file.

## Rebuild time

One line changed inside one function, then `ninja ravel-shell` (compile, moc scan and link), three runs each,
on 8 cores shared with other work. Median:

| Changed | Wall | CPU |
| --- | --- | --- |
| Before: any function in the 9,369-line file | 22.2 s | 19.7 s |
| After: a function in `Navigation` | 12.7 s | 10.6 s |
| After: a function in `Input` | 13.6 s | 11.3 s |
| After: a function in `Page` (the biggest part) | 14.6 s | 13.9 s |
| After: `RavelPageView.h` | 45.8 s | 137.1 s |

The file is compiled into 7 programs, so a full build with the tests repeats the saving 7 times. The one thing
that got slower is a change to `RavelPageView` itself: it's a header now, and 15 files include it.

## Tests

Run with throwaway HOME and XDG folders, offscreen, without DISPLAY or WAYLAND_DISPLAY.

| Check | Split | `main` |
| --- | --- | --- |
| Each of the 20 commits builds `ravel-shell` | yes | |
| Whole tree with all test programs, and `ravel-scroll-bench` (the only build with the benchmark lines) | builds | |
| CTest | 36 of 36 | not run |
| `ravel-boosts-vim-tests`; `ravel-known-bugs-tests --fuzz 3000 --steps 200` | pass | not run |
| `cargo fmt`, `clippy`, `cargo test --workspace` (236 tests) | pass | not run |
| `--smoke-test` and 37 `--verify-*` gates (all but the two below) | all pass | all pass |
| `--verify-palette` | 1 of 4 runs | 1 of 4 runs |
| `--verify-motion` | 2 of 4 runs | 0 of 4 runs |
| `scripts/ribbon-drawing-check.sh` | pass | pass |
| Flake, change notes, chaos scoring, SDK, licence and engine pin checks | pass | |

- **Palette**: always the same check fails (`11.rav136-icon-column`, a label under a resting mouse), on both
  builds, on a PC at load 25. It has its own card.
- **Motion**: four runs each, taking turns, first one alternating, load 9 to 30. Every failure is a frame-time budget; no
  animation check failed. `main` missed "Space jump, after first frame" in all four runs (p95 2.07 to 2.92 ms, limit 2.0).
  The split missed budgets only in its first two runs (load 19 and 12): "sidebar dock" twice (2.01 and 2.05 ms; `main` 2.23 ms once),
  "rapid Space switching" and "palette open" (2.03 ms) once each.
  Over the 43 scenarios the split's median is 0.94 of `main`'s for p95 and 0.91 for the longest frame.
  That is noise from a busy PC, not a speed-up: single scenarios go from 0.54 to 1.33 times, and the ones above 1.2 differ by at most 0.12 ms.

## Not checked

- Drawing on a real screen (GPU buffers, Wayland surfaces): everything ran offscreen. That code moved unchanged.
- The packaged build and the full pass on another machine: the cloud run follows the review.

## Exit order

The file-wide variables now live in three files instead of one, so their order of destruction at exit is no longer
fixed between those files. None of them uses another while being destroyed: they hold a page view, a
link and callbacks. The page view and the link are cleared when the tabs shut down, before that.

## Next: `RavelConfig.cpp` (7,561 lines)

Done in RAV-254: see `rav-254-split.md`.

1. **Reading and saving**: `applyConfigToml()` (1,173 lines, stays whole), theme file, reload, include files, derived values; and a second part for pending writes and "reset to default" (about 700 lines).
2. **Addresses and sites**: host and site patterns, sign-in and redirect detection, typed text, search engines (about 2,000 lines). Much of it is static functions that read no settings, so it could be its own class straight away.
3. **Settings by page**: the setters and their checks, grouped as Settings shows them (look, tabs and Spaces, privacy, reading and media), with automation and per-Space permissions as their own part.
