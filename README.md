# Ravel

> **Composed for Linux.** — [ravelbrowser.com](https://ravelbrowser.com)

Ravel is a standalone, open-source web browser for Linux. It runs on the upstream
[Ladybird](https://ladybird.org) engine (pinned, never forked), with a Qt Quick shell built for
Wayland desktops and a small Rust core. It works the same on NixOS, Arch, Omarchy, Hyprland,
GNOME, KDE and Fedora. No telemetry, no required accounts, no built-in AI.

See [docs/VISION.md](docs/VISION.md) for the full architecture and roadmap, and [docs/LADYBIRD_PIN.md](docs/LADYBIRD_PIN.md) for the pinned upstream Ladybird engine details.

---

## Features

- **Sidebar that stays organized** — Spaces, Essentials, Pinned Tabs, Stacked Tabs, folders that
  open as tile grids, Split View, Reader Mode, and Zero-Chrome when you just want the page.
- **Site Controls and tab hover pop-outs** — permissions, Boosts and media at a glance.
- **Import from Browser in one click** — bookmarks, pinned tabs and folders from Firefox, Chrome,
  Chromium, Brave, Vivaldi, Helium and Ardia (read-only; you can undo the import).
- **Tabs that rest** — idle tabs freeze, then unload under memory pressure (cgroup freezer + PSI).
- **Password autofill** — 1Password, the desktop Secret Service, Bitwarden, KeePassXC or pass.
- **Make sites yours** — per-site Boosts (CSS, opt-in scripts) and keyboard link hints.
- **App icon** — Carbon, Vapor, Slate or Indigo, also in your dock and app launcher.
- **Opt-in agent protocol** — off by default. When enabled: a local socket, the `ravel` CLI,
  `ravel mcp`, and background tabs in an agent-allowed Space that never steal focus.

---

## Install

### NixOS (flake)

Run directly without installing:

```sh
nix run github:<owner>/ravel
```

Or add the flake input and install the package:

```nix
# flake.nix
inputs.ravel.url = "github:<owner>/ravel";

# configuration.nix
environment.systemPackages = [ inputs.ravel.packages.${pkgs.system}.ravel ];
```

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
  };
};
```

### Arch Linux / Omarchy (preview)

Builds Ravel and its pinned upstream Ladybird engine from source (requires network access during `build()` for upstream's vcpkg step):

```sh
./packaging/omarchy/install.sh
# or add --default-browser, or build directly with:
cd packaging/aur && makepkg -si
```

### Flatpak (preview)

```sh
flatpak-builder --user --install --force-clean build-flatpak \
  packaging/flatpak/com.ravelbrowser.ravel.yml
```

See [packaging/README.md](packaging/README.md) for details, Home-Manager options, app icon platform notes, and the honest status of each format.

---

## Repository Layout

```text
.
├── Cargo.toml                 # Rust workspace (ravel-ipc, raveld, ravel-cli)
├── crates/
│   ├── ravel-ipc/             # Versioned IPC protocol, socket paths, config schema
│   ├── raveld/                # Core browser daemon (config, state, lifecycle)
│   └── ravel-cli/             # CLI client (status, open, read, snapshot, mcp)
├── shell/                     # Qt Quick / QML Wayland shell (ravel-shell)
├── packaging/                 # Nix Home-Manager module, AUR, Omarchy, Flatpak, icons & AppStream
├── pins/
│   └── ladybird.json          # Canonical pinned upstream Ladybird metadata
├── scripts/
│   └── verify-ladybird-pin.sh # Verifies pinned Ladybird libraries, headers & helpers
├── docs/
│   ├── VISION.md              # Product vision & technical architecture
│   └── LADYBIRD_PIN.md        # Upstream Ladybird pin & RAV-2 embedding guide
├── AGENTS.md                  # Engineering guardrails & workflow for agents
└── flake.nix                  # Reproducible Nix dev shell, packages & Home-Manager module
```

---

## Quick Start (Nix Dev Shell)

Enter the reproducible development shell (Rust toolchain, Qt 6 + QML + Wayland, CMake/Ninja, and the pinned Ladybird SDK/runtime):

```sh
nix develop
```

### Rust Core Workspace

```sh
cargo fmt --all -- --check
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace
```

### Qt Quick / QML Shell

```sh
cmake -S shell -B build/shell -G Ninja
cmake --build build/shell
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --smoke-test
```

### Verify Pinned Upstream Ladybird

```sh
./scripts/verify-ladybird-pin.sh
```

See [AGENTS.md](AGENTS.md) §4 for the full verification suite.

---

## Configuration & Privacy Defaults

Ravel reads optional user configuration from `~/.config/ravel/config.toml` and resolves its local IPC socket under `$XDG_RUNTIME_DIR/ravel/socket`.

By default:
- `automation.enabled = false` (local socket automation and agent control are off until explicitly enabled).
- No telemetry, no crash auto-upload, and no required cloud accounts.

Check your resolved configuration or socket path:

```sh
cargo run -p raveld -- --check-config
cargo run -p raveld -- --print-socket-path
cargo run -p ravel-cli -- status
```

### Opt-In Local Control Socket & Starter CLI

To opt in to the local Unix socket (`$XDG_RUNTIME_DIR/ravel/socket`, permissions `0700` dir / `0600` socket), add to `~/.config/ravel/config.toml`:

```toml
[automation]
enabled = true
```

Or start `raveld` for a single session without editing your config:

```sh
# Terminal 1: start the local daemon
cargo run -p raveld -- --enable-automation

# Terminal 2: drive Ravel over the Unix socket
cargo run -p ravel-cli -- status
cargo run -p ravel-cli -- open https://example.com
cargo run -p ravel-cli -- read --tab tab_1
cargo run -p ravel-cli -- snapshot --tab tab_1
cargo run -p ravel-cli -- tabs
cargo run -p ravel-cli -- close tab_1
```

Pass `--visible` to `ravel open` to launch a live `ravel-shell` window, or `--json` to any `ravel` subcommand for structured NDJSON/JSON output.
