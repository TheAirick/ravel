# Ravel — Vision & Architecture Blueprint

> **Name:** Ravel (`ravel`, `ravelbrowser.com`) — *"Composed for Linux."*  
> **Scope:** Standalone open-source Linux browser (distro-agnostic: Omarchy, Arch, NixOS, Hyprland, Fedora, etc.) that RunicOS can also ship via an optional, decoupled dotfiles/integration pack.  
> **Naming rule:** Keep all UI/CLI/docs feature names plain and intuitive (Workspaces, Essentials, Pinned Tabs, Stacked Tabs, Split View, Reader Mode, Zero-Chrome)—keep the Ravel composer nod subtle in the brand and tagline.

---

## 1. Thesis & Positioning

Linux desktop adoption is accelerating (Omarchy, Hyprland/Wayland, NixOS, Linux gaming), yet Linux remains a second-class target for modern browsers—and almost every alternative is another heavy Chromium fork. Meanwhile, **Ladybird** provides a decoupled multi-process Rust/C++ engine (`LibWeb`, `LibJS`, `LibGfx`, `LibWebView`) with native Qt/Wayland support.

**Positioning:**  
Not an "AI browser" with forced chat sidebars. Ravel is a **customizable, Linux-native browser powered by Ladybird—scriptable down to the bone over an opt-in Unix socket**, so your OS launcher, dotfiles, scripts, *or* your AI agents can drive it seamlessly (and users who do not want automation can leave it completely off).

**Why standalone (never coupled to a single distro):**
- Reaches the entire Linux desktop community (Omarchy, NixOS, Arch/Hyprland, Fedora, developers) on its own merits.
- Any distro integration (such as a RunicOS integration pack providing theme tokens, launcher providers, or context actions) lives cleanly outside Ravel's core codebase.

---

## 2. Core Experience

- **Fluid Collapsible Sidebar & Workspaces:**
  - Isolated Workspaces (cookies, storage, history, theme accent, custom icon/color) with instant keyboard/gesture switching.
  - **Essential Tabs (Top Grid):** Always-visible global or per-profile icon grid at the very top of the sidebar (e.g., Mail, Calendar, Cloud Drives).
  - **Pinned Tabs & Collapsible Folders:** Persistent per-Workspace pinned tabs and collapsible folders below Essentials. Collapsing a folder hides all *inactive* tabs in that folder while keeping the currently active tab visible.
  - **Smart Middle-Click Tab Placement:** Middle-clicking a link opens the new tab directly below the source tab and automatically joins its folder.
  - **Stacked Essential & Pinned Tabs (Drag-to-Stack):** Drag any tab onto an existing Essential or Pinned tab to stack them together into a compact slot with a crisp popover switcher.
  - **Auto Picture-in-Picture (PiP) with Persistent Geometry:** Toggleable Auto-PiP (global + per-site override) that pops playing video into a floating Wayland PiP window when switching tabs/Workspaces and remembers its last position and size.
  - **Ephemeral Tabs & Auto-Archive:** Active tabs below a clean divider that archive automatically after inactivity to prevent tab hoarding.
  - Smooth high-refresh animations and native Wayland compositor blur/glass.
- **Peek Window (Floating `xdg-open` Preview):**
  - Intercepts `xdg-open` links from chat apps, terminals, or editors into a floating Wayland peek window with a one-key **Promote to Workspace** action.
- **Native Split View:**
  - Tile 2–3 `LibWebView` panes side-by-side inside one window with draggable dividers.
- **Site Boosts (Declarative Per-Site Tweaks):**
  - Per-domain CSS/JS files in `~/.config/ravel/boosts/` with instant hot-reload.
- **Keyboard / Vim-First Navigation Built In:**
  - Native link-hint jumping (`f`), smooth scroll, and tab/split navigation without extensions.

---

## 3. Linux-Only Superpowers

### A. One Launcher Palette (Onboarding-Driven)
- Ships a built-in command palette **and** a sub-10ms **Palette Provider API** over the local Unix socket/CLI (`palette list --json` → tabs, Workspaces, bookmarks, history, actions; `palette exec <id>`).
- **Onboarding auto-detects installed Linux launchers** (Walker/Omarchy, Vicinae, Fuzzel, Rofi, Wofi, KRunner, Runic Palette).
- Choosing your OS palette automatically installs/enables its provider and disables the built-in browser palette so you never memorize two palettes.

Review shared dotfiles before installing them. Custom QML in `~/.config/ravel/chrome/`,
`[actions]`, rules and editor commands can run code with your account's permissions.

### B. True Ricing & Swappable Chrome (Including Zero-Chrome Mode)
Because the UI shell is decoupled from the core daemon and `LibWebView`:
1. **Tier 1 — Dotfiles Config (`~/.config/ravel/config.toml` + `theme.toml`):** Move bar to left/right/top/bottom, auto-hide, density, radii, fonts, and live desktop theme sync (Omarchy themes, Matugen/Pywal, GTK/Wayland accent, RunicOS tokens).
2. **Tier 2 — Custom QML Chrome (`~/.config/ravel/chrome/`):** Power users can customize or swap the browser's QML shell like Quickshell/Waybar.
3. **Tier 3 — Zero-Chrome Mode (`chrome = "none"`):** Pure 100% edge-to-edge web content; your OS bar and OS palette act as the entire browser UI over the Unix socket.

### C. Two-Stage Kernel Tab Freezing & 0-RAM Discard
- **Stage 1 — Linux `cgroup` Freeze (e.g., 2 min inactive):**
  - Freezes the tab's `WebContent` process via `cgroup.freeze = 1` → **0.0% CPU**, wakes in **< 5 ms** with exact scroll, form, and JS state preserved.
- **Stage 2 — True 0-RAM Discard (e.g., 30 min inactive OR Linux PSI `memory.pressure`):**
  - Serializes URL, title, scroll offset, back/forward history, form state, and thumbnail, then terminates `WebContent` → **0 MB RAM**.
  - **PSI-aware:** automatically sheds stale background tabs right before the system hits memory pressure.
  - Automatic exemptions for pinned tabs, active audio, and active automation tabs.

### D. Native Secret Store & Credential Providers
Rather than blocking v1 on a heavy JS extension runtime:
- **Ad/Tracker Blocking:** Ladybird's built-in `adblock-rust` + custom filter lists.
- **Password & TOTP Autofill:** Native Credential Provider interface supporting:
  - **1Password** via `op` CLI (unlocked by the Linux 1Password desktop app, with in-memory origin indexing),
  - **`org.freedesktop.secrets`** (GNOME Keyring / KWallet),
  - **KeePassXC** native socket, **Bitwarden (`rbw`)**, and **`pass`**.
- **Visual/Site Mods:** Built-in Site Boosts (`~/.config/ravel/boosts/`).
- **Navigation:** Built-in Vim/hint mode.
- **Web Clippers:** Declarative Context Actions (below).

### E. Declarative Context Menu — "Send To Anything"
- Only install actions from trusted authors. Plain config files in `~/.config/ravel/actions/` define right-click items scoped to `page`, `link`, `selection`, `image`, or `video`.
- On click, Ravel pipes structured JSON (`url`, `title`, `selection_text`, `selection_markdown`, readability-extracted `page_markdown`, local `image_path`, `workspace`) to any local CLI, Unix socket, or webhook (Obsidian, Raindrop, Readwise, Notion, `mpv`, `yt-dlp`, KDE Connect, Runic Library, etc.).

### F. Linux Plumbing Extras
- **Per-tab PipeWire audio nodes:** route, mute, or mix individual tabs natively in PipeWire/OBS.
- **Per-Workspace network routing:** bind a Workspace to a specific WireGuard/Tailscale interface or network namespace.
- **Built-in Fallback Escape Hatch:** per-domain rules (e.g., Widevine DRM sites) + 1-click **"Open in Fallback"** launching an installed fallback browser so you can daily-drive Ladybird today.

---

## 4. First-Class Local Automation Protocol (Opt-In, Kill-Switchable)

- **Clean Local Unix Socket (`$XDG_RUNTIME_DIR/ravel/socket`) + CLI (`ravel`):**
  - **Read live tabs:** `read` (clean Markdown/text), `snapshot` (accessibility tree with stable element refs), `screenshot`, `console`, `network`.
  - **Drive webapps & E2E test local apps:** `open`, `click`, `fill`, `type`, `key`, `eval`, `wait`, `split`, `switch-workspace`, `boost`.
- **Authenticated Headless / Background Worker Mode (Opt-In per Workspace):**
  - Spawns an offscreen `WebContent` process with a real offscreen viewport—never stealing focus, windows, or cursor.
  - Two modes: **Ephemeral/Clean** (fast scraping, E2E testing) OR **Authenticated Workspace** (`allow_agent_auth = true`), sharing the Workspace's `RequestServer` cookie jar & storage.
  - If a site triggers a CAPTCHA or login prompt, Ravel surfaces the tab cleanly to the user ("Needs your attention") rather than attempting anti-bot bypass.
- **Trust & Visibility Controls:**
  - **Hard kill switch:** `automation.enabled = false` by default (zero AI UI, zero socket, zero background overhead).
  - **Per-Workspace trust levels:** `Off` | `Read-Only` | `Full Control` (+ separate `allow_agent_auth` flag).
  - **Visible automation indicator:** subtle colored rim/badge on any tab being driven externally + 1-click **Pause / Take Over**.

---

## 5. The Welcome (First Run, Skippable)

Four quick choices (RAV-182), each saved as it is made and each changeable later in Settings:

1. **Look and search:** match the computer, dark or light, and the search engine.
2. **Bookmarks:** copy them from a browser found on this computer, or start fresh.
3. **One shortcut:** Ravel's own box (`Ctrl+K`), or an installed launcher, connected on the spot.
4. **AI:** off by default, look only, or look and act, in a separate signed-out Space.

Then a ribbon folds into the Ravel icon and the browser opens out of it. Passwords, the fallback browser and the browser layout keep their defaults and live in Settings.

---

## 6. High-Level Technical Architecture

```mermaid
flowchart TB
    subgraph UI["Swappable UI Layer (Qt Quick / QML — or chrome=none)"]
        Sidebar["Sidebar / Workspaces / Split View"]
        Peek["Floating Wayland Peek Window"]
        Onboard["First-Run Onboarding"]
    end

    subgraph Core["Rust Core Daemon (raveld)"]
        State["Workspaces, Tabs, History, Config (~/.config/ravel)"]
        Socket["Opt-In Unix Socket + ravel CLI + Palette Provider"]
        Mem["2-Stage Tab Lifecycle (cgroup.freeze + PSI 0-RAM Discard)"]
        Plumb["Linux Bridges (1Password/Secrets, Context Actions, PipeWire)"]
    end

    subgraph Engine["Upstream Ladybird (Pinned, Not Forked)"]
        LWV["LibWebView IPC Layer"]
        Req["RequestServer (Per-Workspace Cookies/Net)"]
        WC1["WebContent (Visible Tab)"]
        WC2["WebContent (Offscreen/Headless Tab)"]
        Ad["adblock-rust"]
    end

    UI <--> Core
    Core <--> LWV
    LWV <--> Req
    LWV <--> WC1
    LWV <--> WC2
    Req --- Ad
```

**Key architectural principle:** Pin upstream Ladybird (`LibWebView`) instead of forking `LibWeb`/`LibJS`, so every upstream engine fix lands cleanly without maintaining a browser-engine fork.

---

## 7. Phased Roadmap

- **Phase 0 — Foundation & Proof of Concept:** Repo layout, Nix dev shell, pinned upstream Ladybird (`LibWebView`), decoupled Rust workspace + minimal Qt Quick/QML shell, Wayland rendering, offscreen `WebContent`, and basic opt-in Unix socket control (`open`, `read`, `snapshot`).
- **Phase 1 — Core Browser + Escape Hatch:** Collapsible sidebar, Workspaces (isolated cookies), Essentials & Pinned Tabs, Split View, Peek Window, declarative `~/.config/ravel/` hot-reload, and per-domain Fallback escape hatch.
- **Phase 2 — Linux Superpowers:** Two-stage `cgroup.freeze` + PSI 0-RAM discard, Palette Provider API, declarative right-click Context Actions, and native Credential Providers (1Password `op` + Secret Service).
- **Phase 3 — Automation Bridge, Ricing & Polish:** Full opt-in Unix socket/CLI automation (authenticated headless mode, per-Workspace trust + visual rim), Zero-Chrome mode, custom QML chrome loading, Site Boosts, PipeWire per-tab audio, and a short welcome.
- **Phase 4 — Packaging & Launch:** Nix flake + Home-Manager module, AUR/Omarchy package, Flatpak, optional distro integration packs.
