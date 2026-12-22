# RAV-254: splitting the settings file

`shell/src/config/RavelConfig.cpp` is 7,648 lines at `15c05f3`, and most new work touches it. This is the
plan for splitting it the way RAV-77 (TabManager) and RAV-221 (RavelWebViewItem) were: one class, one
header, several `.cpp` files with one subject each. Code is moved, not rewritten.

## The parts

Every file is `shell/src/config/RavelConfig<Part>.cpp`. Lines are estimates.

| Part | What goes there | Lines |
| --- | --- | --- |
| `RavelConfig.cpp` | The object itself: constructor and timers, `instance()`, default paths, what the desktop reports (dark mode, motion, blur, launcher), and `recomputeDerivedState()`, which works out the values that depend on both | 300 |
| `Read` | `applyConfigToml()` and `applyThemeToml()` with the typed readers and the list of known sections | 1,510 |
| `Load` | When files are read: `loadFromPaths()`, `reloadInternal()`, file watching, warnings, what stays in force when a file is broken | 420 |
| `Save` | `commitSetting()`, `flushPendingWrites()`, whether the file can be written, opening the files from Settings | 430 |
| `Reset` | One key, or a whole Settings page, back to defaults | 740 |
| `Sites` | Site patterns for the per-site lists, the site an address belongs to, sign-in pages, redirect links | 790 |
| `AddressBar` | What typed text means, how addresses are shown, search engines and their settings | 960 |
| `Automation` | The Automation page: switches, upload folders, each Space's trust, sites and logins, and the one-time move of old logins | 790 |
| `Appearance` | The Appearance page and the sidebar's size | 310 |
| `Tabs` | The Tabs page and the start page | 340 |
| `Sleep` | The Performance page: when tabs sleep, memory budget, moving old sleep keys to new ones | 370 |
| `General` | The General and Shortcuts pages: command palette, scrolling, Mini Ravel, actions, Vim keys | 370 |
| `Browsing` | The pages under Browsing in Settings: passwords, privacy, Site Boosts, media, fallback browser. Also the Reader, whose settings are in its own toolbar | 490 |
| `RavelConfigInternal.h` | Only what two parts share | 50 |

## Why these lines

- **Helpers decide.** The file has 41 private helpers and constants. With these parts, 36 are used by one
  file only. Five are shared: two size limits, `is_valid_hex_rgb()`, `expand_include_path()` and `sha256_bytes()`.
- **Settings follow the Settings pages**, so a new switch goes where its page is. A setter sits with
  the check for its value (`isValidSleepDuration()` with sleep, `isValidAutomationTrust()` with automation).
- **Three exceptions.** Search is on the General page but lives in `AddressBar`: the search address and the
  typed-text rules are one subject. The patterns behind the per-site lists are together in `Sites`, because
  automation, Boosts, privacy and Mini Ravel share the same two helpers. The launcher Ravel found on the
  desktop is not a setting, so it stays in `RavelConfig.cpp`.
- **`applyConfigToml()` stays whole.** It is 1,173 lines and makes `Read` the biggest part. Cutting it by
  section means changing how it reports the first error: a rewrite, so not here.
- **Reading has four parts, not one**: what a file means (`Read`), when it is read (`Load`), writing (`Save`)
  and defaults (`Reset`). Together they would be 3,100 lines.

## What must stay the same

- **State that must be single.** `instance()` holds the one settings object, in one function in one file. The
  only file-wide variables that are built at start are the two lists of section names; only `Read` uses them.
- **Start and exit order.** Nothing outside `Read` can see those lists, and nothing builds a `RavelConfig` before
  `main()`. The settings object is never destroyed, as before.
- **moc** reads `RavelConfig.h`, which doesn't change.

## Steps

One commit each, each building: the source list in CMake; `RavelConfigInternal.h` (the only commit that
changes how anything is declared); one per part; then unused includes in `RavelConfig.cpp`; then docs.

# Result

Built and checked on the development PC, against `main` at `15c05f3`. The code is the same as at the end of the
"drop the includes" commit; only documents and checks follow it.

## Sizes

| File | Lines |
| --- | --- |
| `RavelConfigRead.cpp` | 1,508 |
| `RavelConfigAddressBar.cpp` | 971 |
| `RavelConfigSites.cpp` | 788 |
| `RavelConfigAutomation.cpp` | 782 |
| `RavelConfigReset.cpp` | 737 |
| `RavelConfigBrowsing.cpp` | 482 |
| `RavelConfigSave.cpp` | 439 |
| `RavelConfigLoad.cpp` | 425 |
| `RavelConfigSleep.cpp` | 363 |
| `RavelConfigGeneral.cpp` | 359 |
| `RavelConfigTabs.cpp` | 336 |
| `RavelConfigAppearance.cpp` | 309 |
| `RavelConfig.cpp` | 289 |
| `RavelConfigInternal.h` | 44 |
| Total (was 7,648) | 7,832 |

`RavelConfig.h` is unchanged (993 lines), so moc, QML and every user of the class see the same thing.

## Moves only

`python3 docs/investigations/rav-254-split/check-moves.py` reads both versions from git and exits 0:

- All 7,085 non-blank lines of the old file are in the new files as often as before, except one include nothing
  uses (`<QDesktopServices>`).
- All 295 top-level blocks (functions, constants, types, each with its comment) are in exactly one new file. 294 are
  whole and unchanged; one was three neighbouring size limits, and each limit is found once.
- What is not a move, all in the "share" commit: three helpers became `inline` in `RavelConfigInternal.h`.
- New lines: `#include`, namespace and guard lines, and one comment per file.

The checker was itself checked: changing one number in one function makes it fail.

## Symbols

```sh
nm -C --defined-only ravel-shell | sed -E 's/^[0-9a-f]+ //' | grep -E '^[TBDRVu] ' | grep 'Ravel::RavelConfig' | sort
```

303 before, 303 after, identical, 267 of them functions. Weak copies of templates and inline functions differ by a
handful, because the compiler inlines them per file.

## Saved settings are the same

```sh
nix develop --command docs/investigations/rav-254-split/compare-settings.sh <tree at 15c05f3> <this tree>
```

It links one probe program with the settings objects of each build, runs both in throwaway folders and compares
everything they write down: every property, every signal in order, every warning, and the file's bytes and mode after
each save. The two logs are identical: 2,044,939 lines, 992 cases, 20,030 saves.

- **Files loaded, changed, saved, reset page by page, and loaded again**: a file with every setting set, one from
  before sleep per tab kind and Space ids, one with keys from a newer Ravel, one with broken values, and the files
  `ravel-config-parity-tests` uses. The probe stops if the first is refused or leaves any setting at its default.
- **Every invokable function**, called with each of 723 words (every string literal of the old file) and 103
  addresses, on an empty file, the full file and the old one, with saving on and off.
- **Situations**: no file, no folder, read-only file and folder, links (good, dangling, read-only), a folder or a pipe
  in the file's place, a file over 1 MiB, file mode kept, a file broken between loading and saving, theme files with
  nested and circular includes, a watched file changed, broken, mended and removed, saving by timer, dark mode,
  accent and motion from the desktop, and the one-time move of old Automation logins.

The comparison was itself checked: swapping the order of two signals after a save makes it fail.

## Rebuild time

One line changed inside one function, then `ninja ravel-shell` (compile, moc scan and link). Three rounds, taking turns, on
8 cores shared with other builds (load 17 to 26). Median:

| Changed | Wall | CPU |
| --- | --- | --- |
| Before: any function in the 7,648-line file | 36.3 s | 24.3 s |
| After: a function in `Appearance` | 12.1 s | 7.1 s |
| After: a function in `AddressBar` | 19.9 s | 10.4 s |
| After: a function in `Read` (the biggest part) | 20.4 s | 9.9 s |

CPU time is the steadier number: 2.3 to 3.4 times less. The file is compiled into 14 programs, so a build with the tests
repeats the saving 14 times. The price: a change to
`RavelConfig.h` now recompiles 13 settings files instead of one (not measured).

## Tests

Run with throwaway HOME and XDG folders, offscreen, without DISPLAY or WAYLAND_DISPLAY. Gates that freeze tabs reached
systemd through a proxy that lets nothing else through, so the real keyring was out of reach.

| Check | Split | `main` |
| --- | --- | --- |
| Each of the 14 commits that touch code builds `ravel-shell` | yes | |
| Whole tree with all test programs | builds | |
| CTest | 36 of 36 | not run |
| `ravel-boosts-vim-tests`; `ravel-known-bugs-tests --fuzz 3000 --steps 200` | pass | not run |
| `cargo fmt`, `clippy`, `cargo test --workspace` (236 tests) | pass | not run |
| `--smoke-test` and 38 `--verify-*` gates (all but motion) | all pass | smoke, auth-read and autofill pass; the rest not run |
| `--verify-motion` | misses 1, 3 and 1 of 564 budgets and checks in three runs | misses 1, 2 and 2 in three runs |
| `scripts/ribbon-drawing-check.sh` | pass | not run |
| Flake, change notes, chaos scoring, SDK, licence and engine pin checks | pass | |

**Motion fails its time limits on both builds here.** The PC was busy (load 7 to 49), and only time budgets were missed, never a
correctness check. 95th percentile in ms, limit 2.0, runs 1 / 2 / 3:

| Budget | Split | `main` |
| --- | --- | --- |
| Space jump, after the first frame | **2.02 / 2.36 / 2.05** | **2.10 / 2.66 / 2.36** |
| Sidebar dock, subtle bounce | 1.50 / **2.43** / 1.59 | 1.54 / **2.80** / **2.07** |
| Rapid Space switching, after the first frame | 1.68 / **2.34** / 1.53 | 1.46 / 1.56 / 1.50 |

The first two are slow on `main` as well. The third was missed once, by the split only, and passed in the other two runs; no code
it runs has changed, so this looks like the busy PC, but only a quiet machine can settle it. The cloud run should.

## Not checked

- The packaged build and the full pass on another machine: the cloud run follows the review.
- Drawing on a real screen: everything ran offscreen. No drawing code moved.
- `scripts/check-search-engines.py` uses real sites, so only its reading of the engine list was run: it finds the same six.

## Left as they are

- Older reports name `RavelConfig.cpp` with line numbers. They describe the file on their date, so they stay.
- Two small things noticed and filed instead of fixed: RAV-255 (the "Go to" label can't take an address without a site;
  nothing asks it to today) and RAV-256 (opening the theme file ignores the "don't open apps" switch the gates use).

## What could become its own class later

1. **The address code**: the best candidate. `Sites` and the first 845 lines of `AddressBar` are static functions that
   read no settings. They could become a class or a plain namespace of their own; the names on `RavelConfig` that QML
   uses would stay as one-line calls.
2. **Saving**: the last ten lines of `commitSetting()` are repeated in `resetCategory()`,
   `removeSpaceAutomationPolicy()` and `migrateSpaceAutomationPolicy()`. One function would do.
3. **One table of settings** (section, key, check, default) would replace `applyConfigToml()`, `resetKeyInState()` and most
   setters. That is a rewrite, and the comparison above is the safety net for it.

## Next: `AgentBridgeService.cpp` (7,031 lines, 44 commits in two weeks)

1. **Page scripts** (most of the first 1,480 lines): the functions that build the scripts for reading, clicking, filling and keys. They only take
   text and give text back, so they come out first.
2. **Which tab, and is it allowed** (about 1,300 lines): finding the tab, waking it, permission and limits. Every action uses these, so
   they get their own part and the shared header.
3. **The actions by subject**: tabs and Spaces; reading (read, snapshot, screenshot); doing (click, fill, type, keys, upload); waiting and
   handing over to the person.
