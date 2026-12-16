# RAV-60: Ravel in your own launcher (recipes, `ravel launchers`, tested on real launchers)

**In short:**

- **Ten launchers work with Ravel through small plain-text recipes**, and all of them were tested
  for real: Walker, Rofi (script mode and dmenu mode), Fuzzel, Wofi, Vicinae, KRunner, Ulauncher,
  Tofi, bemenu and Anyrun.
  - The final matrix ran on Arch, Fedora, Ubuntu 24.04 and nixpkgs: **31 PASS, 0 FAIL, 4 SKIP**.
    A SKIP means that distro doesn't package the launcher.
  - Each cell is 10 checks. The tab list appears, picking a tab switches Ravel, and picking a Space
    opens it. Sandboxed and private tabs are hidden, and a hostile title arrives clean. The list is
    quick with 517 tabs. The launcher shows a friendly message when the switch is off and when
    Ravel isn't running. `connect` and `disconnect` add and remove exactly the recipe.
- **Quick with 517 tabs.** Ravel answers `palette list --limit 200` in about 9 ms.
  - Dmenu-style launchers have the whole list 32–60 ms after the recipe starts.
  - Walker (through Elephant) answers in about 65 ms and Rofi's script mode lists in 46 ms.
    KRunner's `Match` time is not known yet: the run below passed its query to `gdbus` unquoted,
    so the timed call was most likely refused for its arguments (fixed in the harness; the next
    run measures it).
  - Timings measured from inside a container include about 80 ms of `docker exec`.
- **Nothing to install, nothing until asked.**
  - The recipes are 21 KB of shell, Lua and Python, with no compiled code and no new dependencies.
  - `ravel launchers connect <name>` writes one recipe, and `disconnect` removes exactly that.
  - Nothing is ever overwritten without a backup.
- **Three real problems were found and fixed in the recipes:**
  1. With more than 200 tabs, dmenu launchers and Rofi couldn't open a Space or run an action.
     The 200 items Ravel returns were all tabs. The recipes now add every Space and action after
     them.
  2. Anyrun 26.10.0 prints the chosen line twice with no newline (an upstream bug, see below), so
     picking a tab did nothing. The shared dmenu script now accepts that exact doubled line.
  3. The Walker menu now sends what you type to Ravel. Before, it listed only the 200 most recent
     tabs.
- **Spot VM cost: about $0.07 in total**, for five VM runs (budget: $1). Every run ended with a
  clean leftover check.

## What was built

- **Recipes, not packages.** [`integrations/launchers/`](../../integrations/launchers/) has one
  small recipe per launcher: shell scripts, a Lua menu, a Python extension, desktop entries and a
  README each. The recipes are 21 KB in total (31 KB with the READMEs), with no compiled code.
  Ravel doesn't bundle any launcher or depend on one.
- **One shared dmenu script.** Fuzzel, Wofi, Tofi, bemenu, Anyrun (its stdin plugin) and Rofi's
  dmenu mode all use [`dmenu/ravel-dmenu`](../../integrations/launchers/dmenu/ravel-dmenu)
  (POSIX sh). Each launcher only adds a one-line wrapper with its own flags.
- **Opt-in hookup:** `ravel launchers status | connect <name> | disconnect <name>`
  ([`crates/ravel-cli/src/launchers.rs`](../../crates/ravel-cli/src/launchers.rs)). Nothing is
  written until you run `connect`.
  - Every file `connect` writes carries a header with a hash of its content:
    `Installed by: ravel launchers connect <name> [ravel:<hash>]`.
    This lets Ravel tell its own untouched file from a file you changed or your own file.
  - `connect` is idempotent: running it again changes nothing.
  - A file in the way is never overwritten. Your own file is moved to
    `<file>.before-ravel-<time>`, and a Ravel file you edited is moved to `<file>.ravel-edited-<time>`.
  - A symlink, or a folder Ravel can't write, is managed elsewhere (Home Manager, stow). `connect`
    checks every file first; if any is managed elsewhere it writes nothing, exits 1, and prints the
    file to add to your own config with its Home Manager line. A link that already holds exactly
    the recipe counts as connected, and `disconnect` never removes a link.
  - The data folder's path is quoted per format (desktop entry `Exec`, D-Bus service `Exec`, shell),
    and refused with a plain message where a format can't hold it.
  - `disconnect` removes only Ravel's untouched files. It keeps your edits and puts back what
    `connect` moved aside. The shared dmenu script stays while another connected launcher uses it.
- **Friendly messages.** `ravel palette list` and `exec` exit with 3 when Ravel isn't running, 4
  when launcher search is off, and 5 when Ravel doesn't answer within 3 seconds. Every recipe turns
  those codes into one line in the launcher itself: "Ravel isn't running. Open Ravel, then search
  again.", "Launcher search is off in Ravel. Turn on Settings > General > Command Palette > "Let
  your desktop launcher search Ravel"." or "Ravel didn't answer. It may be busy; try again in a
  moment."
- **Privacy, from RAV-57.** Launchers list and switch; they never read pages. Sandboxed Spaces
  (Ravel's private browsing) are hidden from `palette.sock`, and titles arrive with control and
  bidi characters removed. The launcher switch (`[palette] enabled`, on by default) is separate
  from automation.

## How each launcher plugs in

| Launcher | How it plugs in | What `connect` writes | Searches |
|---|---|---|---|
| Walker (Omarchy) | Elephant Lua menu, Walker's provider system (`walker --provider menus:ravel`) | `~/.config/elephant/menus/ravel.lua` | all tabs: Elephant passes what you type to Ravel |
| Rofi (X11 and Wayland) | script mode (`rofi -show ravel`); dmenu mode with `--dmenu` | `ravel-rofi`, desktop entry | 200 most relevant tabs, every Space and action |
| Fuzzel | dmenu mode | `ravel-fuzzel`, desktop entry | 200 most relevant tabs, every Space and action |
| Wofi | dmenu mode | `ravel-wofi`, desktop entry | 200 most relevant tabs, every Space and action |
| Vicinae | script command that opens `vicinae dmenu` | `ravel-vicinae`, `~/.local/share/vicinae/scripts/ravel-tabs.sh` | 200 most relevant tabs, every Space and action |
| KRunner | D-Bus runner `org.kde.krunner1`, started by D-Bus activation | `ravel-krunner`, `krunner/dbusplugins/ravel.desktop`, D-Bus service file | all tabs |
| Ulauncher | Python extension, API v2 (keyword `rt`) | `~/.local/share/ulauncher/extensions/com.ravelbrowser.tabs/` | all tabs |
| Tofi | dmenu mode | `ravel-tofi`, desktop entry | 200 most relevant tabs, every Space and action |
| bemenu | dmenu mode | `ravel-bemenu`, desktop entry | 200 most relevant tabs, every Space and action |
| Anyrun | its bundled stdin plugin (`libstdin.so`): dmenu mode, no compiled plugin of ours | `ravel-anyrun`, desktop entry | 200 most relevant tabs, every Space and action |
| Runic Palette | reads `palette.sock` itself (protocol in [`runic/README.md`](../../integrations/launchers/runic/README.md)) | nothing | all tabs |

Not done this way, on purpose:

- **Vicinae's extension API** is TypeScript/React built with npm, which means a compiled bundle
  and a Node toolchain. Its script commands plus `vicinae dmenu` do the same job with a shell
  script.
- **A native Anyrun plugin** would be a compiled `.so` per Anyrun version. Anyrun's own stdin
  plugin makes it a dmenu, so the shared script works and nothing is compiled.

200 items is Ravel's cap per `palette.sock` request. A dmenu filters a fixed list, so with more
than 200 tabs, the least relevant ones aren't in it. Every Space and action is added after them.
Walker, KRunner and Ulauncher send what you type to Ravel, so they find any tab.

## Test matrix on real launchers

`scripts/launchers/run.sh` runs the whole matrix with one command. Most of the work happens on a
throwaway Spot VM (Ubuntu 24.04, e2-standard-4, `--max-run-duration 2h`, deleted when it stops,
labelled `ravel-launchers=1`, a one-off SSH key). Ravel and the nixpkgs launchers are built on the
shared cloud builder under the build lock.

**Fixture.** One headless `ravel-shell` (offscreen, throwaway HOME) holds 517 tabs:

- 33 "Fixture <animal> page" tabs to pick;
- a tab titled `Evil\0Null\e[31mRed\u202eReversed\aBell hostile-tab` (NUL, ESC, BEL, U+202E);
- a "Workbench" Space with 6 tabs;
- a Sandboxed Space "Vault" and Ravel's private browsing (a second Sandboxed Space,
  "Private Window"), each with 3 tabs titled `VAULTSECRET …` / `PRIVATESECRET …`;
- 470 filler tabs.

**Rows.** Each row is a distro.

- **Arch, Fedora and Ubuntu** are Docker containers built from `archlinux:latest`, `fedora:latest`
  and `ubuntu:24.04`, with each launcher installed from that distro's own repositories.
- **nixpkgs** runs on the VM itself, with the launchers from a pinned nixpkgs.
- Each row has its own headless Sway (`WLR_BACKENDS=headless`), Xvfb for X11-only Rofi on
  Ubuntu, and a session bus. It reaches Ravel's `palette.sock` through a bind mount.
- Every launcher is hooked up with the real `ravel launchers connect` and driven without a person:
  - **dmenu launchers, Rofi, Vicinae and Anyrun:** the recipe runs the real launcher in the
    headless session. A shim in front of the launcher's binary records exactly what it was given.
    `wtype` (or `xdotool` on X11) types the query and presses Enter, and the driver then checks
    which tab is active in Ravel.
  - **Walker:** Elephant's own client (`elephant query` / `elephant activate`), which is what the
    Walker window calls.
  - **KRunner:** `gdbus` calls `Match`/`Run` on the D-Bus runner, which D-Bus starts on demand from
    the service file. Plasma itself isn't installed; its `org.kde.krunner1` calls are what was
    tested.
  - **Ulauncher:** the extension's listeners are called with Ulauncher's own event classes.

**Checks** (each is a row of `results.tsv`):

| Check | Passes when |
|---|---|
| connect | `ravel launchers connect` writes the recipe, and a second `connect` changes nothing |
| list | the launcher gets ≥ 150 items, including the fixture tabs and the Workbench Space |
| switch | typing an animal and pressing Enter makes that tab Ravel's active tab |
| space | typing "Workbench" and pressing Enter switches Ravel to that Space |
| deep | Walker, KRunner, Ulauncher only (they pass what you type to Ravel): picking "Filler 469", a tab outside the 200 most relevant items, switches Ravel to it. Added after the review, so the run below doesn't have it yet; the next matrix run does |
| hidden | no Sandboxed / private tab or Space reaches the launcher |
| clean | the hostile title arrives with no control or bidi characters, and its markup and separators (`<b>bold</b> &amp; & \| ;`) arrive as plain text on one line (markup and separators added after the review; the next run checks them) |
| speed | median time from opening the launcher to it holding the list ≤ 500 ms (5 runs) |
| switch-off | with `[palette] enabled = false` while Ravel runs, the launcher shows "Launcher search is off in Ravel…" |
| not-running | with Ravel stopped, the launcher shows "Ravel isn't running. Open Ravel, then search again." |
| disconnect | `ravel launchers disconnect` leaves none of the files `connect` wrote |

**Result: run 20261216-104839, commit 570191c** (this branch with main merged, so RAV-57's launcher switch
and Sandboxed-Space hiding are in). The raw results are in
[`rav-60-launchers/`](rav-60-launchers/) (`results.tsv`, `report.md`).

| Launcher | Distro | Package | Result | List time (500 tabs) | Checks | Notes |
|---|---|---|---|---|---|---|
| walker | nixpkgs | walker 2.17.2, elephant 2.22.0 | PASS | 66 ms | 10/10 |  |
| rofi-script | arch | rofi 2.1.2-1 | PASS | 158 ms | 10/10 |  |
| rofi-script | fedora | rofi 2.1.2-1.fc45 | PASS | 150 ms | 10/10 |  |
| rofi-script | ubuntu | rofi 1.7.5-0.1build2 | PASS | 136 ms | 10/10 |  |
| rofi-script | nixpkgs | rofi 2.1.2 | PASS | 46 ms | 10/10 |  |
| rofi-dmenu | arch | rofi 2.1.2-1 | PASS | 59 ms | 9/9 |  |
| rofi-dmenu | fedora | rofi 2.1.2-1.fc45 | PASS | 40 ms | 9/9 |  |
| rofi-dmenu | ubuntu | rofi 1.7.5-0.1build2 | PASS | 34 ms | 9/9 |  |
| rofi-dmenu | nixpkgs | rofi 2.1.2 | PASS | 33 ms | 9/9 |  |
| fuzzel | arch | fuzzel 1.15.0-5 | PASS | 58 ms | 10/10 |  |
| fuzzel | fedora | fuzzel 1.15.0-1.fc45 | PASS | 40 ms | 10/10 |  |
| fuzzel | ubuntu | fuzzel 1.9.2-1build2 | PASS | 34 ms | 10/10 |  |
| fuzzel | nixpkgs | fuzzel 1.15.0 | PASS | 32 ms | 10/10 |  |
| wofi | arch | wofi 1.5.3-1 | PASS | 58 ms | 10/10 |  |
| wofi | fedora | wofi 1.5.3-3.fc45 | PASS | 40 ms | 10/10 |  |
| wofi | ubuntu | wofi 1.4.1-1build2 | PASS | 34 ms | 10/10 |  |
| wofi | nixpkgs | wofi 1.5.3 | PASS | 32 ms | 10/10 |  |
| vicinae | nixpkgs | vicinae 0.31.0 | PASS | 32 ms | 10/10 |  |
| krunner | arch | org.kde.krunner1 over D-Bus (no Plasma) | PASS | 92 ms | 10/10 |  |
| krunner | fedora | org.kde.krunner1 over D-Bus (no Plasma) | PASS | 95 ms | 10/10 |  |
| krunner | ubuntu | org.kde.krunner1 over D-Bus (no Plasma) | PASS | 85 ms | 10/10 |  |
| krunner | nixpkgs | org.kde.krunner1 over D-Bus (no Plasma) | PASS | 12 ms | 10/10 |  |
| ulauncher | arch | - | SKIP | - | - | ulauncher isn't packaged for Arch Linux |
| ulauncher | fedora | ulauncher 5.16.3-1.fc45 | PASS | 8 ms | 10/10 |  |
| ulauncher | ubuntu | - | SKIP | - | - | ulauncher isn't packaged for Ubuntu 24.04.5 LTS |
| ulauncher | nixpkgs | ulauncher 5.16.3 | PASS | 8 ms | 10/10 |  |
| tofi | arch | - | SKIP | - | - | tofi isn't packaged for Arch Linux |
| tofi | fedora | - | SKIP | - | - | tofi isn't packaged for Fedora Linux 45 (Container Image) |
| tofi | ubuntu | tofi 0.9.1-2build2 | PASS | 33 ms | 10/10 |  |
| tofi | nixpkgs | tofi 0.9.1 | PASS | 32 ms | 10/10 |  |
| bemenu | arch | bemenu 0.6.23-1 | PASS | 59 ms | 10/10 |  |
| bemenu | fedora | bemenu 0.6.23-6.fc45 | PASS | 40 ms | 10/10 |  |
| bemenu | ubuntu | bemenu 0.6.15+dfsg-1build2 | PASS | 34 ms | 10/10 |  |
| bemenu | nixpkgs | bemenu 0.6.23 | PASS | 32 ms | 10/10 |  |
| anyrun | nixpkgs | anyrun 26.10.0 | PASS | 32 ms | 10/10 |  |

KRunner's list times above aren't trustworthy: that check sent `Match Filler 4` to `gdbus`
without quotes, so it was most likely timing a call refused for its arguments. KRunner's list,
switch, Space and hidden checks used one-word queries and are not affected. The harness now quotes
the query and requires matches.

"List time" means:

- **dmenu-style launchers, Vicinae and Anyrun:** from starting the recipe until the launcher has
  the whole list on its stdin. This is three `ravel palette list` calls.
- **rofi-script:** one run of the script as Rofi runs it.
- **Walker:** an `elephant query`.
- **KRunner:** a `Match` over D-Bus.
- **Ulauncher:** the query listener.

Container rows include `docker exec` (about 80 ms) for rofi-script and KRunner.

The disconnect check doesn't run for rofi-dmenu, because it is the same recipe as rofi-script.

**Skipped, and why:**

| Launcher | Not tested on | Why |
|---|---|---|
| Ulauncher | Arch, Ubuntu | Not in the distro's repositories (AUR on Arch; the project's own PPA on Ubuntu). |
| Tofi | Arch, Fedora | Not in the distro's repositories (AUR on Arch; not packaged for Fedora). |
| Walker, Vicinae, Anyrun | Arch, Fedora, Ubuntu | Not in those official repositories (AUR on Arch). Tested from nixpkgs, which is how NixOS users get them (Omarchy ships Walker preinstalled). |
| KRunner in Plasma | all | Installing Plasma is too heavy for a headless test. The runner's D-Bus API (`org.kde.krunner1`) was tested on every distro. KRunner finds the runner through `~/.local/share/krunner/dbusplugins/ravel.desktop` (written by `connect`), which wasn't exercised. |

No launcher was skipped for being infeasible. Anyrun needs no compiled plugin because its own
`libstdin.so` makes it a dmenu.

**Upstream bug, worth reporting to Anyrun:** in Anyrun 26.10.0, `HandleResult::Stdout` writes the
bytes in `app.rs` (`io::stdout().write_all`) and again in `main.rs` through `PostRunAction::Stdout`.
The stdin plugin returns the title without a newline. Every `anyrun --plugins libstdin.so` user
gets the chosen line twice with no newline. Ravel's recipe copes.

**Harness lessons** (test-only; none of these affects a real desktop):

- **Keyboard.** Headless Sway has no keyboard, and a `wtype` keyboard goes away when `wtype` exits.
  Without a keyboard, Fuzzel closes (focus loss) and bemenu doesn't start. After a typing `wtype`
  exits, the seat keeps its keymap, and Tofi 0.9.1 and Fuzzel 1.9.2 then crash at startup. Each
  launch now gets a fresh, long-lived `wtype` as its keyboard.
- **Killing by name.** `pkill -f rofi` also matches "profile" in Ravel's helper processes. In one
  early run it killed Ravel's compositor three times, and Ravel then stopped, as Ladybird does after
  three compositor crashes. The driver now kills only the processes of the row it is testing.
- **Sway in Docker.** Arch's and Fedora's `sway` binary has `cap_sys_nice`, so it needs
  `--cap-add SYS_NICE` to start in Docker.

**Spot VM cost:**

| Run | What happened | VM time | Cost |
|---|---|---|---|
| dev 1 | stopped before creating a VM (harness fix) | – | $0 |
| dev 2 | VM creation refused: the project's 32-CPU quota was full | ~1 min | $0.001 |
| dev 3 | first full drive; the Spot VM was preempted after it | 37 min | $0.032 |
| run 4 | stopped before creating a VM (harness fix) | – | $0 |
| run 5 | all but 2 checks passed (the keymap crash in the harness) | 15 min | $0.013 |
| run 6 | all pass (scratch merge with RAV-57) | 15 min | $0.013 |
| final | all pass, this branch at 570191c | 14 min | $0.012 |
| **Total** | | | **about $0.07** |


## Packaging

- The recipes add **21 KB** of plain text (31 KB with READMEs). `nix build .#ravel` and the AUR
  package install them to `share/ravel/launchers/` for anyone who wants to copy them by hand.
- `ravel launchers connect` doesn't read that directory. The recipes are compiled into the `ravel`
  binary (`include_str!`), which adds about 21 KB, so connect works from any install, including
  `cargo install` or a copied binary.
- **No new dependencies.** The `ravel` binary and `flake.nix` gain no crates or runtime inputs.
  A recipe needs only what its own launcher already has:
  - the dmenu scripts need `sh`, `awk` and `cut`;
  - the Walker menu runs inside Elephant;
  - KRunner's runner needs `python3` with dbus-python and PyGObject, which KDE Plasma ships;
  - the Ulauncher extension runs inside Ulauncher.
  `notify-send` is used only if it is there.

## Settings today, and what a Connect button would need

Today, Settings > General > **Command Palette** has:

- a "Command palette" menu: Built-in / Auto / one entry per detected launcher / Off;
- the switch "Let your desktop launcher search Ravel" (`[palette] enabled`, on by default). Since
  RAV-57 its subtitle says any program running as you can list tab titles and site names and
  switch tabs and Spaces, that it can't read pages, and that Sandboxed Spaces never show up;
- "Hide the built-in palette" (only when an external launcher is chosen);
- a helper line: "Ready — press Ctrl+K", or a one-line shell command for the chosen launcher
  (`ravel palette list --dmenu | fuzzel --dmenu … | cut -f1 | xargs -r ravel palette exec`)
  with a **Copy Command** button. The user still has to bind it to a key themselves.

No new UI was added. A **Connect** button would need:

1. **The `ravel` command from the shell.** Run it with `QProcess`: first the `ravel` next to
   `ravel-shell` (same `bin/`), then `PATH`. Run it asynchronously, because it writes files.
2. **State:** `ravel --json launchers status` already returns, per launcher: installed or not,
   hookup state (`not_connected`, `connected`, `outdated`, `edited`, `partial`, `built_in`), how to
   open it, notes, and every file with its state. That is enough for a "Connected" chip.
3. **Connect / Disconnect:** `ravel --json launchers connect|disconnect <id>` returns the files
   it wrote, the backups it made and `how_to_open`. Show `how_to_open` in place of the Copy Command
   snippet, plus the notes (e.g. "restart Elephant", "needs python dbus").
4. **Discovery:** add bemenu and Ulauncher to `LauncherDiscovery` (C++) and `LAUNCHER_SPECS`
   (Rust). The recipe ids already match the discovery ids, so the selected launcher maps straight
   to a recipe.
5. **Flatpak:** the sandbox would need write access to `~/.config/elephant`,
   `~/.local/share/{ravel,applications,krunner,dbus-1,ulauncher,vicinae}`. Otherwise it can only
   show the command to run.
6. **Search:** a `SettingsIndex.js` entry ("Connect launcher").

## Rerun

```sh
scripts/launchers/run.sh                       # every row (arch, fedora, ubuntu, nixpkgs)
scripts/launchers/run.sh --rows nixpkgs --only walker
scripts/launchers/run.sh --hold 30             # keep the VM 30 min afterwards to look around
```

- It builds `.#ravel` of the checkout and the pinned nixpkgs launchers on the cloud builder, in
  one hold of the build lock. Don't change the checkout while a run waits for the lock; the run
  notices and stops.
- It waits for room if the project's CPU quota is full: the builder and other workers' VMs share
  it, and it is 32 CPUs.
- It exits 5 if Compute Engine preempts the Spot VM. Run it again.
- It refuses to start if the worst case (the VM living its full 2 hours) would cost more than
  `--max-usd` (default $1; the worst case is about $0.10).
- Results go to `~/.cache/ravel/launcher-runs/<run>/` (`report.md`, `results.tsv`, every
  launcher's input and logs).
