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
