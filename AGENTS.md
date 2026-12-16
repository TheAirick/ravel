# AGENTS.md — Ravel Engineering Rules

These rules apply to every human and AI contributor working in the **Ravel** repository.

## 1. Issue Tracking (NullBee — NOT Linear)
- Ravel is tracked in **NullBee** (project `ravel`, issue prefix `RAV`, e.g. `RAV-1`, `RAV-14`).
- **Do NOT create or update Linear issues** for Ravel work.
- Include the NullBee feature key (`RAV-*`) in branch names (e.g. `rav-1-project-foundation`) and commit messages (e.g. `feat(RAV-1): scaffold Rust workspace`).

## 2. Locked Product & Architectural Guardrails
1. **Product identity:** **Ravel** (`ravel`, `ravelbrowser.com` — *"Composed for Linux"*).
2. **Standalone, distro-agnostic Linux browser:** Works cleanly on NixOS, Arch, Omarchy, Hyprland, Fedora, etc. Never hard-couple Ravel core code to RunicOS or any single desktop/distro. Distro integrations belong in external/optional config packs.
3. **Pin upstream Ladybird — NEVER fork `LibWeb` / `LibJS`:** Keep the Rust core daemon (`crates/raveld`) and Qt Quick/QML shell (`shell/`) cleanly decoupled from Ladybird internals so upstream engine pins (`pins/ladybird.json`, `flake.nix`) update cleanly.
4. **Plain, intuitive naming:** Use everyday English in UI, CLI, config, and docs (`Workspaces`, `Essentials`, `Pinned Tabs`, `Stacked Tabs`, `Split View`, `Reader Mode`, `Zero-Chrome`). Avoid opaque or musical jargon in user-facing features.
5. **Zero forced AI UI, zero telemetry, zero required cloud accounts:** Local automation over `$XDG_RUNTIME_DIR/ravel/socket` is strictly opt-in behind a hard config kill switch (`automation.enabled = false` by default).
6. **No secrets anywhere:** Never commit tokens, passwords, private keys, or credentials.

## 3. Workflow & Review Policy
- Work on dedicated feature branches (`rav-<id>-<slug>`), never directly on `main`.
- **Two-worker build + independent review:** Every feature branch should be built and verified cleanly, then reviewed by an independent reviewer before merging into `main`.
- Keep commits atomic and keep `git status` clean — never commit `target/`, `build/`, `result`, or temporary scratch files.

## 4. Standard Build & Verification Commands

All builds and checks must pass inside `nix develop`:

```sh
# 1. Flake integrity
nix flake check --no-build

# 2. Rust formatting, linting, and tests
nix develop --command cargo fmt --all -- --check
nix develop --command cargo clippy --workspace --all-targets -- -D warnings
nix develop --command cargo test --workspace

# 3. Qt Quick / QML shell build, CTest & headless smoke/read/snapshot checks
nix develop --command cmake -S shell -B build/shell -G Ninja
nix develop --command cmake --build build/shell
nix develop --command ctest --test-dir build/shell --output-on-failure
nix develop --command ./build/shell/ravel-boosts-vim-tests
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --smoke-test
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-settings
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-lifecycle
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-resume
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-sleep-ui
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-palette
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-icons
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-context-actions
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-autofill
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-essentials
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-clipboard
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-auth-read
# RAV-54 merge gate: Sandboxed logins survive unloading every Sandboxed tab. Nothing that unloads more
# Sandboxed tabs (RAV-54 Steps B and C: Sleep Space now, the Automation fast path) merges unless it passes.
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-private-session
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-agent-bridge
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-ricing-onboarding
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-popouts
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-tile-folders
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-import
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-reader
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-space-organizer

# 4. Opt-in local daemon + starter CLI (automation.enabled = false by default)
nix develop --command cargo run -p raveld -- --enable-automation
nix develop --command cargo run -p ravel-cli -- status

# 5. Upstream Ladybird engine pin verification
nix develop --command ./scripts/verify-ladybird-pin.sh

# 6. Standalone NixOS flake package build & outside-devShell verification
nix build .#ladybird-sdk --no-link
nix build .#ravel -o /tmp/ravel-pkg-verify
env -i HOME=/tmp/ravel-pkg-sandbox XDG_CONFIG_HOME=/tmp/ravel-pkg-sandbox/config \
  XDG_DATA_HOME=/tmp/ravel-pkg-sandbox/data XDG_STATE_HOME=/tmp/ravel-pkg-sandbox/state \
  XDG_RUNTIME_DIR=/tmp/ravel-pkg-sandbox/run PATH=/run/wrappers/bin:/run/current-system/sw/bin \
  QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
  /tmp/ravel-pkg-verify/bin/ravel-shell --smoke-test
env -i HOME=/tmp/ravel-pkg-sandbox XDG_CONFIG_HOME=/tmp/ravel-pkg-sandbox/config \
  XDG_DATA_HOME=/tmp/ravel-pkg-sandbox/data XDG_STATE_HOME=/tmp/ravel-pkg-sandbox/state \
  XDG_RUNTIME_DIR=/tmp/ravel-pkg-sandbox/run PATH=/run/wrappers/bin:/run/current-system/sw/bin \
  QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
  /tmp/ravel-pkg-verify/bin/ravel-shell --verify-import
rm -rf /tmp/ravel-pkg-verify /tmp/ravel-pkg-sandbox
```
