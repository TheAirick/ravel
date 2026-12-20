# Packaging Ravel

Ravel is a standalone, distro-agnostic Linux browser. This directory holds its desktop assets,
Nix Home-Manager module, Arch/AUR `PKGBUILD`, optional Omarchy helper installer, Flatpak
manifest, and AppStream metadata.

## Install Matrix

| Method | Command | Builds Ladybird? | Status |
|---|---|---|---|
| Arch Linux (ready-made package) | `sudo pacman -U ravel-<ver>-x86_64.pkg.tar.zst` (or `packaging/aur/ravel-bin/PKGBUILD`) | no (prebuilt binary) | supported |
| Portable Linux download | `tar --zstd -xf ravel-<ver>-linux-x86_64.tar.zst && ./ravel` (ships Mesa; CPU fallback on NVIDIA) | no (prebuilt bundle) | supported |
| NixOS flake | `nix run github:TheAirick/ravel` / `environment.systemPackages = [ ravel.packages.${system}.ravel ];` | yes, or from a binary cache | supported |
| Nix on other distros | `nix profile install github:TheAirick/ravel#ravel-portable` (ships Mesa; plain `ravel` only finds drivers on NixOS) | yes, or from a binary cache | supported |
| Home-Manager | `imports = [ ravel.homeModules.default ]; programs.ravel.enable = true;` | same | supported |
| Arch / Omarchy (from source) | `packaging/omarchy/install.sh` or `cd packaging/aur && makepkg -si` | yes (needs network for upstream vcpkg) | supported |
| Flatpak | `flatpak-builder --user --install --force-clean build-flatpak packaging/flatpak/com.ravelbrowser.ravel.yml` | yes (offline, pinned) | needs update (RAV-145) |

---

## Home-Manager Module

Ravel exports its Home-Manager module under both `homeModules.{default,ravel}` (primary) and
`homeManagerModules.{default,ravel}` (compatibility alias).

```nix
{
  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";
    home-manager.url = "github:nix-community/home-manager";
    ravel.url = "github:TheAirick/ravel";
  };

  outputs = { nixpkgs, home-manager, ravel, ... }: {
    homeConfigurations.me = home-manager.lib.homeManagerConfiguration {
      pkgs = nixpkgs.legacyPackages.x86_64-linux;
      modules = [
        ravel.homeModules.default
        {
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
            theme = {
              colors = { mode = "dark"; accent = "#7AA2F7"; glass = "#1a1b26"; };
            };
            boosts = {
              "news.ycombinator.com" = ''
                body { max-width: 900px; margin: auto; }
              '';
            };
          };
        }
      ];
    };
  };
}
```

### Module Options

- `programs.ravel.enable`: Enable Ravel and install `programs.ravel.package`.
- `programs.ravel.package`: Package to install (defaults to `ravel.packages.${system}.ravel`; set to `null` to manage config only).
- `programs.ravel.settings`: Written to `$XDG_CONFIG_HOME/ravel/config.toml` and validated at build time with `raveld --check-config` when `checkConfig = true`.
- `programs.ravel.appIcon`: Shortcut for `settings.appearance.app_icon` (`"carbon"`, `"vapor"`, `"slate"`, or `"indigo"`).
- `programs.ravel.checkConfig`: Validate generated `config.toml` with `raveld --check-config` at build time (defaults to `package != null`).
- `programs.ravel.theme`: Written to `$XDG_CONFIG_HOME/ravel/theme.toml` when non-null.
- `programs.ravel.boosts`: Attribute set of `<domain> = "<css>"` written to `$XDG_CONFIG_HOME/ravel/boosts/<domain>.css`.
- `programs.ravel.defaultBrowser`: Register `com.ravelbrowser.ravel.desktop` as the default `http`/`https` handler via `xdg.mimeApps`.
- `programs.ravel.enableDaemon`: Run `raveld run` as a `systemd` user service. Requires `settings.automation.enabled = true` (`raveld` exits immediately otherwise).

### Home-Manager Caveats

- When `settings` or `appIcon` is set, `$XDG_CONFIG_HOME/ravel/config.toml` is a read-only Nix store symlink. Ravel detects this automatically and keeps changes made in the Settings page for the current session only. Leave both unset if you want the Settings page to write `config.toml`.
- If you already have a hand-written `~/.config/ravel/config.toml`, Home-Manager refuses to overwrite it. Move it aside first or run `home-manager switch -b backup`.
- `theme.toml` and `boosts/*.css` work cleanly as Nix store symlinks.

---

## Arch Linux / AUR & Omarchy

- `packaging/aur/ravel-bin/PKGBUILD` installs the prebuilt Arch release package (`ravel-<ver>-x86_64.pkg.tar.zst`) without compiling Ladybird.
- `packaging/aur/PKGBUILD` builds Ravel alongside its pinned upstream Ladybird engine (applying `pins/ladybird-patches/*.patch`, installing privately under `/usr/lib/ravel/ladybird` so it does not conflict with a system `ladybird` package, and assembling the pinned offline content-blocking lists).
- **Network access during `build()`:** Upstream Ladybird's Linux build flow (`Meta/ladybird.py` + `vcpkg`) downloads pinned third-party sources during `build()`. This is expected for AUR source builds and not intended for Arch official repositories.
- **Building release assets in the cloud:** `scripts/build-release-assets.sh --rev <sha> --out <dir>` builds and verifies both the native Arch `.pkg.tar.zst` (plus `ravel-bin.PKGBUILD`) and the cross-distro portable `.tar.zst` bundle from one command.
- **Source pinning:** `sha256sums=('SKIP' 'SKIP')` is used because both sources are pinned via Git ref (in-tree builds default to `#branch=main`; remote release builds with `RAVEL_GIT_URL` default to `#tag=v${pkgver}`) and commit (`_ladybird_rev`), and `prepare()` fails if `_ladybird_rev` differs from `pins/ladybird.json`.
- **Before publishing to AUR:** Set `_ravel_git`'s default to `https://github.com/TheAirick/ravel.git` (or pass `RAVEL_GIT_URL=https://github.com/TheAirick/ravel.git`), validate on an Arch system with `namcap PKGBUILD`, and generate `.SRCINFO` via `makepkg --printsrcinfo > .SRCINFO`.
- **Omarchy helper:** `packaging/omarchy/install.sh` is an optional convenience wrapper around `makepkg --syncdeps --install --needed` (and `xdg-settings` when `--default-browser` is passed). Ravel itself never depends on Omarchy and the script never edits Hyprland or Omarchy config files.

---

## Flatpak

`packaging/flatpak/com.ravelbrowser.ravel.yml` builds offline from pinned upstream Ladybird modules vendored under `packaging/flatpak/ladybird/` and Rust crate archives in `packaging/flatpak/ravel-cargo-sources.json`.

### Known Flatpak Limits

- **Tab freezing:** Because `/sys/fs/cgroup` is read-only inside the Flatpak sandbox, cgroup tab freezing falls back to Ladybird's own process lifecycle.
- **Password autofill:** Host CLI providers (`op`, `pass`, `keepassxc-cli`) are unavailable inside the sandbox; desktop Secret Service (`credentials.provider = "secret-service"`) works via `org.freedesktop.secrets`.
- **App icon:** In-app and window icons switch live, while the host dock/launcher icon stays Carbon because Flatpak exports desktop icons at build time.
- **Not yet on Flathub:** Flathub submission still requires screenshots and `flatpak-builder-lint` review.

---

## App Icon

Ravel ships four icon variants selectable in **Settings → Appearance → App Icon** or via `[appearance] app_icon`: **Carbon** (Default), **Vapor** (Cut-out), **Slate** (Aero), and **Indigo** (Platinum).

When **Use in Dock and App Launcher** (`app_icon_desktop = true`) is enabled and a non-Carbon variant is selected, Ravel writes user-local overrides under `$XDG_DATA_HOME/icons/hicolor/{64x64,128x128,256x256,512x512,scalable}/apps/ravel.*`, records their SHA-256 hashes in `$XDG_STATE_HOME/ravel/app-icon.json`, and bumps the `hicolor` directory mtime to invalidate icon caches without spawning external cache tools. Ravel never overwrites foreign files or follows symlinks at target paths. Switching back to **Carbon** or turning the toggle off removes all Ravel-owned override files and empty directories it created.

### Platform Behavior

| Surface | What changes when you pick Vapor / Slate / Indigo |
|---|---|
| Ravel window decorations, Alt-Tab on X11 (`_NET_WM_ICON`) | immediately |
| Taskbar on KWin ≥ 6.1 (`xdg-toplevel-icon-v1`, Qt ≥ 6.9) | immediately |
| Hyprland 0.56, Waybar, GNOME Shell dash, app grids, Walker / rofi / fuzzel | via the XDG `hicolor` override (`Icon=ravel`). New lookups see it immediately; GTK and GNOME Shell rescan on the `hicolor` mtime bump. Qt/Quickshell docks that cache `QIcon::fromTheme` update on their next theme reload or restart. KDE's `icon-cache.kcache` may require re-login. |
| Custom icon themes (Papirus, etc.) that ship their own `ravel` icon | that icon theme wins over `hicolor` per XDG inheritance order; Ravel does not modify third-party themes. |
| Flatpak | in-app and window icon only; the exported desktop icon stays Carbon. |

### Removing the Override Manually

To clear the override by hand, delete the paths listed under `"files"` in `~/.local/state/ravel/app-icon.json` (under `~/.local/share/icons/hicolor/`) and then remove `~/.local/state/ravel/app-icon.json`:

```sh
rm -f \
  ~/.local/share/icons/hicolor/64x64/apps/ravel.png \
  ~/.local/share/icons/hicolor/128x128/apps/ravel.png \
  ~/.local/share/icons/hicolor/256x256/apps/ravel.png \
  ~/.local/share/icons/hicolor/512x512/apps/ravel.png \
  ~/.local/share/icons/hicolor/scalable/apps/ravel.svg \
  ~/.local/state/ravel/app-icon.json
```

---

## Updating the Ladybird Pin

Whenever `pins/ladybird.json` changes:

1. Run `./scripts/verify-ladybird-pin.sh`.
2. Re-vendor upstream Flatpak modules:
   ```sh
   python3 -I packaging/flatpak/sync-ladybird-modules.py \
     "$(nix build --no-link --print-out-paths .#ladybird-engine.src)" .
   ```
3. Update `_ladybird_rev` in `packaging/aur/PKGBUILD` and the `ladybird-src` commit in `packaging/flatpak/com.ravelbrowser.ravel.yml` to match `pins/ladybird.json`.
4. Whenever `Cargo.lock` changes, regenerate Flatpak Rust crate sources:
   ```sh
   python3 -I packaging/flatpak/generate-cargo-sources.py
   ```

## Maintainer Checks

```sh
# Shell syntax & lint
bash -n packaging/aur/PKGBUILD packaging/omarchy/install.sh packaging/scripts/make-ladybird-sdk.sh
nix shell nixpkgs#shellcheck -c sh -c '
  shellcheck -s bash -e SC2034,SC2154,SC2164 packaging/aur/PKGBUILD &&
  shellcheck packaging/omarchy/install.sh packaging/scripts/make-ladybird-sdk.sh
'

# AppStream & .desktop validation
nix shell nixpkgs#libxml2 nixpkgs#appstream -c sh -c '
  xmllint --noout packaging/flatpak/com.ravelbrowser.ravel.metainfo.xml &&
  appstreamcli validate --no-net --pedantic packaging/flatpak/com.ravelbrowser.ravel.metainfo.xml
'
desktop-file-validate packaging/com.ravelbrowser.ravel.desktop

# Flatpak manifest & pin freshness
nix shell nixpkgs#flatpak-builder -c flatpak-builder --show-manifest packaging/flatpak/com.ravelbrowser.ravel.yml >/dev/null
python3 -I packaging/flatpak/generate-cargo-sources.py --check
test "$(cat packaging/flatpak/ladybird/PIN)" = "$(jq -r .rev pins/ladybird.json)"

# Flake & Home-Manager module check
nix flake check --no-build
nix build .#checks.x86_64-linux.home-manager-module --no-link
```
