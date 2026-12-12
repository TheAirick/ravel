# Ravel

> **Composed for Linux.**

Ravel is a standalone, open-source Linux browser built on an un-forked upstream [Ladybird](https://ladybird.org) engine (`LibWebView`), a decoupled Rust core daemon (`raveld`), and a swappable Qt Quick / QML Wayland shell (`ravel-shell`).

- **Linux-native, distro-agnostic:** Built for Wayland desktops across NixOS, Arch, Omarchy, Hyprland, Fedora, and beyond.
- **Un-forked Ladybird engine:** Upstream `LadybirdBrowser/ladybird` is pinned — never forked — so weekly upstream engine improvements land cleanly.
- **Zero forced AI, zero telemetry, zero required cloud accounts:** Local automation over a Unix socket is strictly opt-in (`automation.enabled = false` by default).
- **Decoupled & riceable:** Core browser state and lifecycle live in Rust (`raveld`), cleanly separated from the Qt Quick/QML UI layer (`shell/`).

See [docs/VISION.md](docs/VISION.md) for the full architecture and roadmap, and [docs/LADYBIRD_PIN.md](docs/LADYBIRD_PIN.md) for the pinned upstream Ladybird engine details.

---

## Repository Layout

```text
.
├── Cargo.toml                 # Rust workspace (ravel-ipc, raveld, ravel-cli)
├── crates/
│   ├── ravel-ipc/             # Versioned IPC protocol, socket paths, config schema
│   ├── raveld/                # Core browser daemon (config, state, lifecycle)
│   └── ravel-cli/             # CLI client (status, open, read, snapshot)
├── shell/                     # Minimal Qt Quick / QML Wayland shell (ravel-shell)
├── pins/
│   └── ladybird.json          # Canonical pinned upstream Ladybird metadata
├── scripts/
│   └── verify-ladybird-pin.sh # Verifies pinned Ladybird libraries, headers & helpers
├── docs/
│   ├── VISION.md              # Product vision & technical architecture
│   └── LADYBIRD_PIN.md        # Upstream Ladybird pin & RAV-2 embedding guide
├── AGENTS.md                  # Engineering guardrails & workflow for agents
└── flake.nix                  # Reproducible Nix dev shell & pinned Ladybird package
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
