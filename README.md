<div align="center">

<img src="docs/screenshots/banner.webp" alt="Ravel, Composed for Linux: the Ravel icon and name next to a Ravel window" width="100%" />

# Ravel

**A web browser composed for Linux, built on the independent Ladybird engine. Scriptable, customizable, and no telemetry.**

<p>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-BSD--2--Clause-2b303b?style=flat-square" alt="License: BSD-2-Clause" /></a>
  <a href="#install"><img src="https://img.shields.io/badge/nix-flake-5277c3?style=flat-square&logo=nixos&logoColor=white" alt="Nix Flake" /></a>
  <a href="docs/VISION.md"><img src="https://img.shields.io/badge/desktop-Wayland%20%2F%20Linux-2b303b?style=flat-square&logo=linux&logoColor=white" alt="Wayland / Linux" /></a>
  <a href="docs/LADYBIRD_PIN.md"><img src="https://img.shields.io/badge/engine-Ladybird%20(pinned)-2b303b?style=flat-square" alt="Engine: Pinned Upstream Ladybird" /></a>
</p>

<p>
  <a href="#visual-tour">Visual Tour</a> •
  <a href="#features">Features</a> •
  <a href="#install">Install</a> •
  <a href="#architecture--development">Architecture</a>
</p>

</div>

> [!IMPORTANT]
> **Ravel is a very early preview.** It is made by one person with AI helpers and updated often. Things will break. Please keep another browser installed, and don't rely on Ravel for anything critical yet.
>
> **Found a problem?** Choose **Report a problem** on a crashed page or in **Settings > About**. Expand a crash log entry to report that crash. GitHub receives the draft when you open it. Check the details and edit the issue before you post it. Site names, page titles and raw crash logs stay out of the draft.
>
> **Found a security problem?** Please don't open a public issue. See [SECURITY.md](SECURITY.md).
>
> **Want to help?** [CONTRIBUTING.md](CONTRIBUTING.md) says how to build Ravel and send a change.

<div align="center">

<br />

<img src="docs/screenshots/hero.webp" alt="Ravel in dark mode showing the Ladybird website, with a see-through sidebar holding favourite sites, a Linux folder and today's tabs" width="100%" />

<details>
<summary>Light mode</summary>
<br />
<img src="docs/screenshots/hero-light.webp" alt="The same Ravel window in light mode" width="100%" />
</details>

</div>

---

## Why Ravel?

Ravel is a standalone, open-source web browser made to work across Linux distros and desktops, including NixOS, Arch, Omarchy, Fedora, Hyprland, GNOME, and KDE. Not every combination has been tested yet.

- **Not based on Chromium** — Runs on the independent [Ladybird](https://ladybird.org) engine (`LibWebView` / `LibWeb` / `LibJS`), with as few changes of our own as we can. The exact version is pinned in `pins/ladybird.json` and `flake.nix`.
- **Smooth, calm design on Wayland** — Native Qt 6 Quick / QML shell framing a rounded inset web canvas with translucent glass, Spaces, Stacked Essentials, Tile-Grid Folders, Split View, and Native Reader Mode.
- **Linux-first superpowers** — Two-stage `cgroup.freeze` + PSI tab resting, auto-detected external launchers, native password managers (zero browser extensions), hot-reloading `config.toml` + custom QML ricing, and 1-click browser import.
- **Unix-scriptable first, AI strictly opt-in** — Zero telemetry, zero required cloud accounts, and zero forced AI UI. Automation commands in the `ravel` CLI, `ravel mcp`, and background agent tabs sit behind a hard kill switch (`automation.enabled = false` by default).

---

## Visual Tour

<table>
<tr>
<td width="50%" valign="top">
<img src="docs/screenshots/command-palette.webp" alt="Ravel command palette listing matching tabs and history for the word lady" width="100%" />
<p><b>Command palette</b> (<code>Ctrl+K</code>). One box for open tabs, history and commands.</p>
</td>
<td width="50%" valign="top">
<img src="docs/screenshots/start-page.webp" alt="Ravel start page with a search box and favourite site tiles" width="100%" />
<p><b>Start page.</b> A new tab opens on a calm page with a search box and your favourite sites.</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img src="docs/screenshots/split-view.webp" alt="Ravel Split View with a Wikipedia article on the left and a GitHub page on the right" width="100%" />
<p><b>Split View.</b> Two pages side by side in one window.</p>
</td>
<td width="50%" valign="top">
<img src="docs/screenshots/mini-ravel.webp" alt="A small Mini Ravel window with a Wikipedia article floating in front of the main window" width="100%" />
<p><b>Mini Ravel.</b> Links from other apps open in a small floating window. Keep it as a tab, or close it.</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img src="docs/screenshots/reader-mode.webp" alt="Ravel Reader Mode showing a Wikipedia article as clean, book-style text" width="100%" />
<p><b>Reader Mode</b> (<code>Ctrl+Alt+R</code>). Just the article, in easy-to-read type.</p>
</td>
<td width="50%" valign="top">
<img src="docs/screenshots/settings-appearance.webp" alt="Ravel Settings open on Appearance, with theme, accent colour, app icon and glass choices" width="100%" />
<p><b>Settings.</b> Change the theme, accent colour, glass and app icon, and see it right away.</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img src="docs/screenshots/sidebar-player.webp" alt="Ravel window with a small media player at the bottom of the sidebar" width="100%" />
<p><b>Sidebar player.</b> Whatever is playing gets a small player at the bottom of the sidebar.</p>
</td>
<td width="50%" valign="top">
<img src="docs/screenshots/sidebar-player-closeup.webp" alt="Close-up of the sidebar player playing Big Buck Bunny, pointing to the Space it plays in" width="100%" />
<p><b>Up close.</b> Pause or skip without hunting for the tab. The player points to the Space where it plays.</p>
</td>
</tr>
</table>

<details>
<summary>Light mode</summary>
<br />
<table>
<tr>
<td width="50%" valign="top">
<img src="docs/screenshots/command-palette-light.webp" alt="Ravel command palette in light mode" width="100%" />
<p><b>Command palette</b> in light mode.</p>
</td>
<td width="50%" valign="top">
<img src="docs/screenshots/settings-appearance-light.webp" alt="Ravel Settings, Appearance page in light mode" width="100%" />
<p><b>Settings</b> in light mode.</p>
</td>
</tr>
</table>
</details>

---

## Features

### Everyday Browsing
- **Translucent Wayland Glass Sidebar** — GPU-composited glass chrome framing a rounded inset web canvas, collapsible on either side of the window.
- **Spaces (Workspaces)** — Isolated browsing Spaces with per-Space accents, custom icons or minimal bottom Space dots, hover tooltips, and right-click editing.
- **Stacked Essentials** — Compact icon tiles pinned across all Spaces; drag tiles together to create stacked groups with clean dropdown pickers.
- **Tile-Grid Folders** — Toggle any pinned folder between a classic vertical list and a 3-column icon tile grid.
- **Side-by-Side Space Organizer (`Ctrl+Shift+O`)** — Dual-sidebar Space organizer, right-click *Move to Space*, Space-dot drag-and-drop, Shared ↔ Sandboxed boundary confirmation, and one-click Undo.
- **Split View** — Up to four pages side by side or one above another, inside any Space. Drag tabs, pages and the gaps between them.
- **Mini Ravel** — Each link sent to Mini Ravel from the browser or another app gets a window. Opening the same link in the same Space brings it back without reloading. Use the sidebar count or type **mini** in the palette to find an open page.
- **Two-Tone URL Pill & Site Controls Pop-Out** — Clean host/path hierarchy paired with a sidebar-adjacent pop-out for per-site tools, Reader Mode, Boosts, zoom, and fallback rules.
- **Ask Before Multiple Downloads** — A page's first download goes through; more without a click wait for one "wants to download multiple files" question, and the Allow or Block is remembered per site in Site Controls. The answer belongs to the site in the address bar, so frames from other sites inside its pages share it, as in Chrome.
- **Native Reader Mode (`Ctrl+Alt+R`)** — Instant, sanitized distraction-free reading surface with theme, font, size, and column-width controls.
- **Mini Media Player (MPRIS) & Toggleable Auto-PiP** — Sidebar media controls wired to desktop MPRIS plus optional Auto Picture-in-Picture with smart filtering that ignores ads, tiny embeds, and muted videos.

### Linux-Native Superpowers
- **2-Stage Tab Freezing** — Freezes idle background tab processes via Linux `cgroup.freeze` (0% CPU, instant wake), then unloads dormant tabs to free their memory under Linux PSI memory pressure.
- **External Linux Palette Auto-Detect** — Automatically detects and integrates with Runic Palette, Walker / Omarchy, Fuzzel, Rofi, Vicinae, and KRunner, disabling the built-in command bar when an external launcher is chosen.
- **1-Click Browser Importer** — Read-only, single-transaction unloaded import with Undo from Ardia (`session.json` Essentials, Pinned Folders, and Tabs), Chromium, Helium, Brave, Chrome, Vivaldi, Firefox, Zen, and `bookmarks.html`.
- **Native Credential Providers** — Autofill directly from 1Password (`op`), desktop Secret Service (`org.freedesktop.secrets`), KeePassXC, Bitwarden, or `pass` — no browser extensions required.
- **Declarative "Send To Anything" Right-Click Actions** — Define custom context-menu actions (e.g., *Play in mpv*, *Save to notes*) in TOML.
- **Per-Site Boosts & Vim Hint Navigation** — Custom per-domain CSS (plus opt-in scripts) and keyboard link hints for mouse-free browsing.
- **Per-Domain Fallback Escape Hatch** — Hand off DRM or alpha edge-case domains to a chosen secondary browser manually or automatically.
- **Zero-Chrome & Dotfiles Ricing** — Hide all browser chrome on demand, edit hot-reloading `config.toml` / `theme.toml` / custom QML overrides, and manage everything declaratively in dotfiles or Home-Manager. Review shared files first. QML, actions, rule commands and editor settings can run code as you.
- **Symlink-Aware Native Updates** — Detects both in-place binary updates and atomic `/nix/store` symlink switches cleanly.

### Unix-Scriptable First, AI Opt-In
- **Off by Default (`automation.enabled = false`)** — The automation socket stays off. A running browser still listens locally on `shell-handoff.sock` for links and window requests. Launcher search (`palette.sock`) has its own switch, also off by default.
- **Local Unix Socket, CLI & MCP** — Talk to Ravel over `$XDG_RUNTIME_DIR/ravel/socket` (`0700` dir / `0600` socket) via the `ravel` CLI or `ravel mcp` (28 MCP tools for reading, snapshotting, interacting, and managing tabs).
- **Simultaneous Background Agent Space** — Run offscreen live agent tabs with zero focus or Space theft:
  - Toggleable **Dedicated Automation Space** (ON/OFF)
  - **Agents have their own logins** in the Automation Space, apart from yours, and stay signed in after Ravel closes (encrypted, key in your system keyring); *Sign out agents* wipes them
  - Per-Space **Sandboxed vs. Shared** login controls and strict **domain allowlists**
    - Sandboxed Spaces separate logins. Treat media titles and desktop controls (MPRIS) as potentially visible outside the Space. Private browsing cannot guarantee erasure of all site data, including files stored through OPFS.
  - Per-Space **public web** switch (`web = "public"`): agents may read any public website, always signed out in a fresh private session, with network filtering as described below
  - **Watch an agent's tab live**, with instant **Pause** and **Take Over** controls on the page
  - True live-tab DOM reads with **prompt-injection guardrails** (hidden-text filtering and random-nonce content fencing)

---

## Selectable App Icons

Ravel ships four folded-ribbon **"R"** icon variants — switchable live in **Settings → Appearance** (or `[appearance] app_icon` in `config.toml`), with optional XDG `hicolor` integration for your dock and app launcher:

<div align="center">

| <img src="packaging/icons/variants/ravel-carbon.png" alt="Carbon Void" width="96" /> | <img src="packaging/icons/variants/ravel-vapor.png" alt="Vapor Cut-Out" width="96" /> | <img src="packaging/icons/variants/ravel-slate.png" alt="Aero Slate" width="96" /> | <img src="packaging/icons/variants/ravel-indigo.png" alt="Platinum Indigo" width="96" /> |
| :---: | :---: | :---: | :---: |
| **Carbon Void** *(default)* | **Vapor Cut-Out** | **Aero Slate** | **Platinum Indigo** |
| `carbon` | `vapor` | `slate` | `indigo` |

</div>

---

## Install

The fastest way to try Ravel without waiting for a 30–90 minute engine build is a ready-made download from the [GitHub Releases](https://github.com/TheAirick/ravel/releases) page. The newest one is at the top. In the file names below, `<version>` stands for its version number.

### Verify a download

For signed releases, get `SHA256SUMS`, `SHA256SUMS.sig` and the archives.
Save a trusted copy of `packaging/allowed_signers` as `allowed_signers` and
confirm the release key independently. Run the second command only if the
signature verifies. An empty key list cannot verify a release. A checksum
alone can detect damage but cannot establish who published the file.

```sh
ssh-keygen -Y verify -f allowed_signers -I release@ravelbrowser.com -n ravel-release -s SHA256SUMS.sig < SHA256SUMS
sha256sum -c SHA256SUMS
```

### Arch Linux (recommended — AUR)

Install the prebuilt package from the AUR so your normal system updates (`yay -Syu` or `paru`) pick up new Ravel releases automatically:

```sh
yay -S ravel-browser-bin
# or with paru:
paru -S ravel-browser-bin
```

Then launch **Ravel** from your app menu or run `ravel-shell`. It uses your system's own Qt 6 and graphics drivers (full hardware drawing on Intel, AMD, and NVIDIA GPUs), installs the `ravel` CLI into `/usr/bin`, and uninstalls cleanly with `sudo pacman -R ravel-browser-bin`. Because both install a `ravel` command, Ravel cannot be installed side by side with the unrelated GNOME viewer named `ravel`. If you have that viewer or an earlier manual `ravel` preview package installed, `pacman` will ask to remove it during the install; your Ravel settings and open tabs stay untouched.

To install directly from a downloaded release file instead, download `ravel-browser-bin-<version>-x86_64.pkg.tar.zst` from the newest release and run:

```sh
sudo pacman -U ravel-browser-bin-<version>-x86_64.pkg.tar.zst
```

The matching PKGBUILD is in `packaging/aur/ravel-browser-bin/PKGBUILD`.

### Other Linux distros (Fedora, openSUSE, Ubuntu, Debian — portable download)

Download `ravel-<version>-linux-x86_64.tar.zst` from the newest release, unpack it, and run it — no compiling and no Nix required:

```sh
tar --zstd -xf ravel-<version>-linux-x86_64.tar.zst
cd ravel-<version>-linux-x86_64
./ravel                 # launch Ravel
./install.sh            # optional: add Ravel to ~/.local/bin and your app menu (no sudo)
```

- **Graphics:** Intel and AMD GPUs get hardware drawing automatically through the bundled Mesa drivers. On **NVIDIA proprietary drivers**, the portable download cannot load the host driver, so Ravel tells you and falls back to software (CPU) drawing.
- **Ubuntu 24.04 and newer** may restrict user namespaces. Move the verified bundle
  to a folder such as `~/.local/opt/ravel-1` before installing shortcuts. If Ravel
  reports a restriction, review the bundled AppArmor profile, then run these
  commands from that folder. The profile covers helpers in specific installation
  folders. Keep those folders under your control.

  ```sh
  HERE=$(pwd -P)
  sudo install -Dm644 "$HERE/share/apparmor/ravel-portable" /etc/apparmor.d/ravel-portable
  sudo apparmor_parser -r /etc/apparmor.d/ravel-portable
  ```

The portable launcher supplies its own `/nix` through `nix-user-chroot`. Like a
native app, Ravel can read and write your home folder. The optional desktop
installer needs Python 3.

### NixOS (Flake)

Try Ravel directly without installing (compiles Ladybird from source on first run until a binary cache is set up):

```sh
nix run github:TheAirick/ravel
```

Or add Ravel to your NixOS configuration:

```nix
# flake.nix
inputs.ravel.url = "github:TheAirick/ravel";

# configuration.nix
environment.systemPackages = [ inputs.ravel.packages.${pkgs.system}.ravel ];
```

### Nix on other distros (Ubuntu, Fedora, Arch, …)

Use `ravel-portable` there. It is the same Ravel plus Mesa from Ravel's own nixpkgs, because a Nix
program can't load the distro's graphics drivers:

```sh
nix run github:TheAirick/ravel#ravel-portable
nix profile install github:TheAirick/ravel#ravel-portable
```

It draws with Mesa's GPU drivers on Intel and AMD (and nouveau, virtio), and with the CPU elsewhere.
NVIDIA's own driver can't be loaded from Nix: Ravel says so and draws with the CPU; start it through
[nixGL](https://github.com/nix-community/nixGL) for GPU drawing. Plain `ravel` (the default, about
820 MiB smaller) is for NixOS, where it uses the system's drivers; on other distros it draws in
software and says how to get GPU drawing.

### Home-Manager

```nix
imports = [ inputs.ravel.homeModules.default ];

programs.ravel = {
  enable = true;
  appIcon = "vapor";
  defaultBrowser = true;
  settings = {
    theme = { mode = "dark"; accent = "#7AA2F7"; };
    sidebar = { side = "left"; density = "compact"; };
    lifecycle = { enabled = true; freeze_after = "5m"; };
    automation.enabled = false;
  };
};
```

### Arch Linux / AUR & Omarchy (build from source)

Builds Ravel and its pinned upstream Ladybird engine privately under `/usr/lib/ravel/ladybird` (requires network access during `build()` for upstream's `vcpkg` step and takes 30–60 minutes):

```sh
yay -S ravel-browser
# Or build locally from a git clone:
git clone https://github.com/TheAirick/ravel.git
cd ravel
./packaging/omarchy/install.sh              # or add --default-browser
# Or build directly with makepkg:
cd packaging/aur/ravel-browser && makepkg -si
```

### Flatpak (preview)

The preview recipe uses pinned Ladybird and Rust sources. See the packaging notes for runtime and permission limits.

```sh
flatpak-builder --user --install --force-clean build-flatpak \
  packaging/flatpak/com.ravelbrowser.ravel.yml
```

See [packaging/README.md](packaging/README.md) for all Home-Manager options, app icon platform notes, and packaging status.

---

## Configuration & Opt-In CLI

Ravel reads optional configuration from `~/.config/ravel/config.toml` (hot-reloaded live, see [docs/config.example.toml](docs/config.example.toml)) and keeps local automation disabled by default. Built-in ad, tracker, and cookie-banner blocking (`[privacy]`) uses bundled offline lists with daily network updates turned off by default. Settings an older build doesn't recognize (for example, written by a newer Ravel) are skipped with a warning in Settings and on stderr instead of breaking the file; `raveld --check-config` stays strict:

```toml
[theme]
mode = "dark"
accent = "#7AA2F7"

[privacy]
block_ads_and_trackers = true
hide_cookie_popups = true
update_lists_daily = false
allowed_sites = []

[automation]
enabled = false # flip to true to enable $XDG_RUNTIME_DIR/ravel/socket
```

Turning automation off leaves link handoff, and desktop launcher search if you turned it on.
Launcher search has its own switch under **Settings → General → Command Palette**.
Nix sets the bundled filter list directory at launch. Keep upload folders small
and private. A file in a writable shared folder can change after it is checked.

When opted in (or started for one session with `raveld --enable-automation`), drive Ravel from any shell or script:

```sh
ravel status
ravel open https://example.com --visible
ravel tabs --json
ravel read --tab tab_1
ravel snapshot --tab tab_1
ravel mcp                     # stdio MCP server (28 tools)
```

Working in a tab of the browser you have open (`ravel tabs` lists them with their numbers):

```sh
ravel snapshot --tab 5                # what is on the page, each thing with a ref like @e1
ravel click @e4 --tab 5
ravel fill @e7 "Composed for Linux" --tab 5
ravel open-tab https://example.com/ --space default   # a tab of its own, in the background
ravel close-tab --tab 5
```

- **Names:** every command that acts on a tab takes `--tab`. `close-tab`, `close`, `leave` and `sleep-tab` also take the number as a plain word. `fill`, `type` and `click` take the ref and the text as plain words or as `--ref`, `--value` and `--text`; text that starts with `-` needs `--value` or `--text`.
- **Failures:** a command that didn't do what was asked says why and exits with 1, so `a && b` stops there. An unknown option or an extra word prints the usage and exits with 2. (`fill` and `type` don't repeat the words you gave.) With `--json` the reason is on stdout as `{"ok": false, "reason": …, "message": …}`.
- **Your tabs stay yours:** with Full access an assistant can click, type and fill in a tab you opened, also in the Space you are using. It can't send that tab to another address: `navigate` is refused there (`user_visible_tab`), and the message gives the command that opens the address in a tab of its own in the background (`ravel open-tab <url> --space <space>`). `navigate` works in tabs it opened, and with Full access in your tabs in other Spaces, unless one holds text you typed and didn't send (`unsaved_changes`). None of the commands and tools for assistants switches the tab in front, the Space or the keyboard focus (`ravel palette`, for your app launcher, does what you pick there).
- **Empty pages:** a read waits a few seconds for a page that draws itself late. If there is still nothing, it fails with `page_empty`.
- **CAPTCHAs:** `status: "needs_attention"`, `reason: "captcha"` with `ok: true` is a page you can use that also shows a CAPTCHA; with `ok: false` the CAPTCHA is the whole page or covers it. Detection can miss a challenge or its boundaries. Pause automation and complete challenges yourself.

`ravel report-problem` (also `ravel bug-report`) prints a local draft and a GitHub link. Use `--title`, `--summary` and `--steps` for your own words. Leave out private details. Add `--include-latest-crash` for a short summary if a crash is saved, or `--json` for structured output. Only `--open` asks a running Ravel to open the draft on GitHub. You choose whether to post it. No automation setup is needed.

`ravel --version`, `raveld --version`, and `ravel-shell --version` print the source commit's short hash and UTC date (`<version> (<hash>, <YYYY-MM-DD>)`) when known. `<version>` is the release number, such as `0.2.0`. `ravel status --json` includes the same `build_rev` (ending in `-dirty` for Nix builds of an uncommitted tree) and `build_date` (UTC `YYYY-MM-DD`) fields, omitting either when unknown.

### Agent web access per Space

Each Space has its own rules for scripts and assistants under `[automation.spaces.<space-id>]`:

```toml
[automation.spaces.automation]
trust = "read-only"           # off | read-only | full-control
allowed_domains = ["example.com"] # sites agents may use with your saved logins
web = "allowed-only"             # allowed-only (default) | public
logins = "own"                   # Automation Space only: own (default) | sandboxed | shared
```

- **`logins`** — Settings → Automation → *Logins*. In the Automation Space, agents use accounts of their own, not those of your normal Spaces:
  - **`"own"`** (*Its own, kept*, the default there) — cookies and local storage of that Space come back after a restart or a crash. They are saved in one file next to the browser profile, encrypted with AES-256-GCM. The key is only in your system keyring (Secret Service: GNOME Keyring, KWallet, KeePassXC, …). Without a keyring, or while it is locked, nothing is written, agents are signed out when Ravel closes, and Settings says so. While another Space is Sandboxed, keeping is paused and the saved logins are put away: agents and Sandboxed Spaces then use one private session, so signing in to a site in one signs in the other too (Settings says so). Your other Spaces and Essentials are never part of it. If the saved file can't be opened (another keyring, say), it is set aside and tried again at every start (at most five such files are kept).
  - **`"sandboxed"`** (*Private*) — the same, but wiped when Ravel closes.
  - **`"shared"`** with `allow_agent_auth = true` (*Share saved logins*) — agents use your logins on `allowed_domains`.
  - *Sign out agents* deletes the file, any set aside, and their keys, and empties the open session at once, also in Mini Ravel. Another Ravel profile on the same keyring keeps its own. Turning AI off, or changing to *Share saved logins*, puts the agents' session away, so no Space of yours ever gets it. Neither the CLI nor MCP can read or export these logins. Data that sites keep only in IndexedDB is not saved yet.
- For every other Space, `logins` is `"shared"` or `"sandboxed"`.
- **`web = "allowed-only"`** (default) — agents only reach the sites in `allowed_domains`.
- **`web = "public"`** — Settings → Automation → *Let agents browse public websites*. Agents can also read **any public `http(s)` site**: `ravel read <url> --space automation` or MCP `ravel_read` (omit `auth`, or pass `auth: false`). Each read runs in a fresh, signed-out, throwaway headless profile — never your sessions, never your open windows.
  - Signed-out headless reads use a local proxy to check destinations, including redirects and page resources. It rejects local names and many private or reserved addresses. Do not rely on this as a firewall, especially for unusual address ranges such as `0.0.0.0` or `3fff::/20`.
  - Signed-in reads (`auth: true` or `--auth`) require the site in `allowed_domains`. This check does not restrict every resource that page can load. Use trusted sites and isolate sensitive networks separately.
  - Live agent tabs (`ravel_open_tab`, `ravel_navigate`) only open public sites when the Space has logins apart from yours (`logins = "sandboxed"`, or `"own"` in the Automation Space); Spaces that share your saved logins stay limited to `allowed_domains`. Live tabs run in the normal browser with that Space's sandboxed cookie jar: Ravel checks the address they open (including what the name resolves to), but not what the page itself loads, so prefer `ravel_read` for just reading a page. Those address lookups run off the browser's UI thread and are cached for a minute. A command that needs an address Ravel hasn't checked yet (a new site, a redirect, an expired answer) waits for the lookup within its own timeout and then carries on; if the lookup is too slow it fails with `timeout` before doing anything, and it never runs later. Closing or sleeping a tab and listing tabs never wait on DNS.
  - The kill switch (`automation.enabled`), Space trust `off`, and the untrusted-content guardrails still apply.

### Picture-in-Picture from a desktop shortcut

```sh
ravel pip status [--json] [--socket PATH]
ravel pip enter  [--external-dock] [--no-focus] [--dock-rect X,Y,W,H] [--json] [--socket PATH]
ravel pip toggle [--external-dock] [--no-focus] [--dock-rect X,Y,W,H] [--json] [--socket PATH]
ravel pip exit   [--json] [--socket PATH]
```

These commands talk directly to the running browser. They never bring the main window forward.
Use `--external-dock` to detach the video, keep keyboard focus in your current app and let your
desktop place the window. A rectangle implies docking. Hyprland can place it exactly through
its local IPC. Other Wayland compositors decide where the window goes. Docking preserves your
usual Picture-in-Picture position and size. Run `enter` again to change placement.

The client uses `--socket`, then `RAVEL_HANDOFF_SOCKET`, then `$XDG_RUNTIME_DIR/ravel/shell-handoff.sock`.
Each connection carries one JSON request and one reply, each on a single line ending in a newline.
Set `action` to `pip_status`, `pip_exit`, `pip_enter` or `pip_toggle`. Only the last two accept
`external_dock` and `no_focus` (booleans) and `rect` (integer fields `x` and `y` from −32768 to 32768,
`w` from 280 to 7680 and `h` from 158 to 4320). A rectangle conflicts with `external_dock:false`.
Both flags default to false, except docking defaults `no_focus` to true. An explicit false is
reported as requested. Detached windows always decline keyboard focus.

```json
{"action":"pip_toggle","external_dock":true}
{"ok":true,"action":"pip_toggle","active":true,"tab_id":42,"title":"Video","is_playing":true,"has_video_candidate":true,"externally_docked":true,"no_focus":true,"window_class":"com.ravelbrowser.ravel","window_title":"Picture-in-Picture — Ravel"}
```

The reply describes the state immediately after the action. Window placement can finish later.
Status and exit succeed even when closed. Entering needs a known video in the active tab or
front media card. Private media is excluded from selection and its details are hidden.
With no candidate, the reply includes the state, `"ok":false` and `"error":"no_video_candidate"`.
Invalid requests return `ok:false` and an explanation in `error`. The CLI exits nonzero on
failure and reports `shell_not_running` if it cannot find a running browser.

### Desktop launchers (`palette.sock`)

External launchers (Walker, Rofi, Fuzzel, Runic Palette, …) search Ravel over
`$XDG_RUNTIME_DIR/ravel/palette.sock` (`ravel palette list` / `ravel palette exec`). A palette
isn't AI, so this is not local automation:

- it follows only the launcher switch, `[palette] enabled` (Settings: *Let your desktop launcher
  search Ravel*), which is off until you choose a launcher in Welcome or turn it on in Settings;
  `automation.enabled` and agent trust don't affect it;
- a launcher can list open tabs, Spaces, archived tabs, recent history and actions, and switch to
  or open them; it gets titles and site names only and can never read page content;
- **anyone running as you can use it:** while the switch is on, any program running as your user,
  AI agents included (even with local automation off), can list the titles and site names of your
  tabs, history and archive, and switch tabs and Spaces. Turn the switch off if you don't want that;
- it never lists or opens anything from a Sandboxed Space (`logins = "sandboxed"`, Ravel's private
  session) or the Automation Space while it has its own logins, including tabs archived from one; while a Sandboxed Space is active it won't open
  history or archived pages into it, and *Open Current Page in Fallback Browser* is refused;
- launcher titles are shortened and filtered. A page still controls its title, so check
  the site name before selecting a result.

### When `config.toml` breaks while Ravel runs

If `config.toml` stops being valid TOML (or readable) while Ravel is running, the shell keeps your
last good looks, tabs and Space settings — including Sandboxed logins — but **local automation turns
off** (fail closed) until the file reads again; Ravel shows a warning, and Settings can't switch automation back on
meanwhile. Fix the file and automation comes back as it was. Check Settings for warnings after changing `theme.toml`. `ravel status`, `raveld` and the shell read the file with the same TOML rules
(the shell uses [toml++](https://marzer.github.io/tomlplusplus/), header-only, from nixpkgs; a
shared fixture set and fuzz corpus in `tests/fixtures/config-parity/` keep the Rust and C++
readers agreeing).

### Headless reads that fail

`ravel-shell --headless-read <url>` (also `--headless-check`, `--headless-snapshot`) prints
`ok: false` when the page didn't load, never the browser's error page as content:

```json
{"ok":false,"status":"error","reason":"network_error","network_error":"dns_failed","error":"The page could not be loaded: Unable to resolve host","url":"https://no-such-host.example/"}
```

`network_error` is one of `dns_failed`, `connection_failed`, `timed_out`, `tls_failed`,
`too_many_redirects`, `redirect_blocked`, `blocked`, `bad_response`, `proxy_unresolved`,
`invalid_url` or `unknown`. An HTTP error answer gives `"reason": "http_error"` with
`http_status` and still includes the server's page; successful reads carry `http_status` too.

---

## Architecture & Development

Ravel keeps three layers cleanly decoupled:

1. **Engine (Pinned Upstream Ladybird)** — `LibWebView` / `LibWeb` / `LibJS` built from the exact upstream commit in [`pins/ladybird.json`](pins/ladybird.json) (with as few changes of our own as we can; see [`docs/LADYBIRD_PIN.md`](docs/LADYBIRD_PIN.md)).
2. **Wayland Shell (`shell/`)** — Native Qt 6 Quick / QML interface (`ravel-shell`) handling Spaces, Sidebar, Reader Mode, Space Organizer, Settings, Media/MPRIS, Credential Providers, and `cgroup.freeze` / PSI tab lifecycle.
3. **Rust Core (`crates/`)** — `ravel-ipc` (versioned Unix socket protocol & config schema), `raveld` (opt-in local daemon), and `ravel-cli` (`ravel` CLI & `ravel mcp`).

```text
.
├── Cargo.toml                  # Rust workspace (ravel-ipc, raveld, ravel-cli)
├── crates/
│   ├── ravel-ipc/              # Versioned IPC protocol, socket paths, config schema
│   ├── raveld/                 # Core browser daemon (config, state, lifecycle)
│   └── ravel-cli/              # CLI & stdio MCP server (status, open, read, snapshot, mcp)
├── shell/                      # Qt 6 Quick / QML Wayland shell (ravel-shell)
├── packaging/                  # Home-Manager module, AUR, Omarchy, Flatpak, icons & AppStream
├── pins/ladybird.json          # Canonical pinned upstream Ladybird metadata
├── scripts/                    # Pin verification & build helpers
├── docs/                       # Guides, Ladybird pin notes, design notes, and screenshots
└── flake.nix                   # Reproducible Nix dev shell, packages & Home-Manager module
```

### Build & Test in the Nix Dev Shell

```sh
nix develop

# Rust core
cargo fmt --all -- --check
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace

# Qt Quick / QML shell
cmake -S shell -B build/shell -G Ninja
cmake --build build/shell
ctest --test-dir build/shell --output-on-failure
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --smoke-test

# Verify pinned upstream Ladybird engine
./scripts/verify-ladybird-pin.sh
```

See [docs/VISION.md](docs/VISION.md) for where Ravel's product vision and design live, [AGENTS.md](AGENTS.md) for the full headless verification suite, and [CONTRIBUTING.md](CONTRIBUTING.md) for how to send a change.

For coding agents, start with [the quick start](CLAUDE.md). The repository includes guides for
[working on Ravel](.agents/skills/ravel-workflow/SKILL.md) and [choosing checks](.agents/skills/ravel-verify/SKILL.md).

---

## License

Ravel is open-source software licensed under the [BSD 2-Clause License](LICENSE).

<div align="center">

**Ravel** · *Composed for Linux*

</div>
