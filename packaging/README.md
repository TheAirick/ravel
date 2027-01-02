# Packaging Ravel

Ravel is a standalone, distro-agnostic Linux browser. This directory holds its desktop assets,
Nix Home-Manager module, Arch/AUR `PKGBUILD`, optional Omarchy helper installer, Flatpak
manifest, and AppStream metadata.

## Install Matrix

| Method | Command | Builds Ladybird? | Status |
|---|---|---|---|
| Arch Linux (ready-made package) | `yay -S ravel-browser-bin` (or `paru -S ravel-browser-bin`; direct download: `sudo pacman -U ravel-browser-bin-<ver>-x86_64.pkg.tar.zst`) | no (prebuilt binary) | supported |
| Portable Linux download | `tar --zstd -xf ravel-<ver>-linux-x86_64.tar.zst && ./ravel` (ships Mesa; CPU fallback on NVIDIA) | no (prebuilt bundle) | supported |
| NixOS flake | `nix run github:TheAirick/ravel` / `environment.systemPackages = [ ravel.packages.${system}.ravel ];` | yes, or from a binary cache | supported |
| Nix on other distros | `nix profile install github:TheAirick/ravel#ravel-portable` (ships Mesa; plain `ravel` only finds drivers on NixOS) | yes, or from a binary cache | supported |
| Home-Manager | `imports = [ ravel.homeModules.default ]; programs.ravel.enable = true;` | same | supported |
| Arch / Omarchy (from source) | `yay -S ravel-browser`, `packaging/omarchy/install.sh`, or `cd packaging/aur/ravel-browser && makepkg -si` | yes (needs network for upstream vcpkg) | supported |
| Flatpak | `flatpak-builder --user --install --force-clean build-flatpak packaging/flatpak/com.ravelbrowser.ravel.yml` | yes (offline, pinned) | preview, build unverified |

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

- `packaging/aur/ravel-browser-bin/PKGBUILD` installs the prebuilt Arch release archive (`ravel-browser-bin-<ver>-x86_64.pkg.tar.zst`, or the earlier `ravel-0.1.0-nightly.8-x86_64.pkg.tar.zst`) without compiling Ladybird.
- `packaging/aur/ravel-browser/PKGBUILD` builds Ravel alongside its pinned upstream Ladybird engine (applying `pins/ladybird-patches/*.patch`, installing privately under `/usr/lib/ravel/ladybird` so it does not conflict with a system `ladybird` package, and assembling the pinned offline content-blocking lists).
- **Package names:** The AUR packages are named `ravel-browser-bin` and `ravel-browser` because `ravel-bin` on the AUR is an unrelated GNOME viewer app. Both packages conflict with each other and with `ravel` (with no `replaces`, and neither provides `ravel` or `ravel-bin`), because both Ravel and the unrelated GNOME viewer (`ravel-bin` / `ravel-git`, which provide `ravel`) install `/usr/bin/ravel` — as did Ravel's own earlier manual and source builds named `ravel`. `pacman` therefore asks cleanly to remove the conflicting package instead of failing with a file clash, and user data under `~/.config/ravel` and `~/.local/share/ravel` stays untouched.
- **Network access during `build()`:** Upstream Ladybird's Linux build flow (`Meta/ladybird.py` + `vcpkg`) downloads pinned third-party sources during `build()`. This is expected for AUR source builds and not intended for Arch official repositories.
- **Building release assets in the cloud:** `scripts/build-release-assets.sh --rev <sha> --out <dir>` builds and verifies both the native Arch `ravel-browser-bin-<ver>-x86_64.pkg.tar.zst` (plus `ravel-browser-bin.PKGBUILD` and `ravel-browser-bin.SRCINFO`) and the cross-distro portable `.tar.zst` bundle from one command. It stops if the browser, `ravel` or `raveld` in any of them doesn't show that commit's version, hash and date; a commit that isn't a clean release must show `+dev`.
- **Source pinning:** In `ravel-browser`, `sha256sums=('SKIP' 'SKIP' '<easylist sha256>')` is used because both Git sources are pinned by commit (`_ravel_rev` and `_ladybird_rev`), and `prepare()` fails if `_ladybird_rev` or `_easylist_rev` differs from `pins/ladybird.json` or `pins/content-blocker-lists.json`.
- **Omarchy helper:** `packaging/omarchy/install.sh` is an optional convenience wrapper around `makepkg --syncdeps --install --needed` (and `xdg-settings` when `--default-browser` is passed). It builds the latest tagged release recorded in `packaging/aur/ravel-browser/PKGBUILD` (`v<_release_ver>`), not the working copy. Ravel itself never depends on Omarchy and the script never edits Hyprland or Omarchy config files.

### Publishing to the AUR

First time (creates the two AUR package repositories on aur.archlinux.org):

```sh
git clone ssh://aur@aur.archlinux.org/ravel-browser-bin.git
git clone ssh://aur@aur.archlinux.org/ravel-browser.git
```

For each GitHub release (replace `0.2.0` with the new version, without the `v` of its tag; pass `--asset /path/to/pkg.tar.zst` if you have the release package locally):

```sh
scripts/aur-update.sh 0.2.0
scripts/aur-update.sh --check
```

The script leaves a plain version such as `0.2.0` as it is (it drops the hyphen of a pre-release version, so that one sorts older than the stable release in `vercmp`), reads Ladybird and EasyList pins from the local git tag `v<version>` (failing if the tag is missing), updates `pkgrel=1`, release URL, and SHA-256 checksum, regenerates both `.SRCINFO` files, and prints the exact files to copy into each AUR git repo. It never commits or pushes anywhere. Copy `PKGBUILD` and `.SRCINFO` from `packaging/aur/ravel-browser-bin/` and `packaging/aur/ravel-browser/` into their matching AUR clones, commit, and `git push`.

---

## Flatpak

`packaging/flatpak/com.ravelbrowser.ravel.yml` builds offline from pinned upstream Ladybird modules vendored under `packaging/flatpak/ladybird/` and Rust crate archives in `packaging/flatpak/ravel-cargo-sources.json`.

The sandbox has no standing grant to read other browsers’ profiles. Choose files
through the desktop file chooser when available. Automatic profile discovery
may miss files outside the sandbox. Secret Service access covers the whole bus
service, including items from other apps that the keyring makes available.

Only if you enable `[automation] enabled = true` and need the host CLI, grant
access to the runtime folder. This also exposes other Ravel sockets there.
Remove the override when you finish.

```sh
flatpak override --user --filesystem=xdg-run/ravel:create com.ravelbrowser.ravel
flatpak override --user --nofilesystem=xdg-run/ravel com.ravelbrowser.ravel
```

### Known Flatpak Limits

- **Tab freezing:** Because `/sys/fs/cgroup` is read-only inside the Flatpak sandbox, cgroup tab freezing falls back to Ladybird's own process lifecycle.
- **Password autofill:** Host CLI providers (`op`, `pass`, `keepassxc-cli`) are unavailable inside the sandbox; desktop Secret Service (`credentials.provider = "secret-service"`) works via `org.freedesktop.secrets`.
- **App icon:** In-app and window icons switch live, while the host dock/launcher icon stays Carbon because Flatpak exports desktop icons at build time.
- **Not yet on Flathub:** Flathub submission still requires screenshots and `flatpak-builder-lint` review.

---

## App Icon

Ravel ships four icon variants selectable in **Settings → Appearance → App Icon** or via `[appearance] app_icon`: **Carbon** (Default), **Vapor** (Cut-out), **Slate** (Aero), and **Indigo** (Platinum).

When **Use in Dock and App Launcher** (`app_icon_desktop = true`) is enabled and a non-Carbon variant is selected, Ravel writes user-local overrides under `$XDG_DATA_HOME/icons/hicolor/{64x64,128x128,256x256,512x512,scalable}/apps/ravel.*`, records their SHA-256 hashes in `$XDG_STATE_HOME/ravel/app-icon.json`, and bumps the `hicolor` directory mtime to invalidate icon caches without spawning external cache tools. Check existing overrides and symlinks before enabling this setting. Switching back to **Carbon** or turning the toggle off removes all Ravel-owned override files and empty directories it created.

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
3. Review the synced `ladybird-src` commit, patches and `git-pins.json`. Resolve new upstream refs with `git ls-remote` and use the peeled commit for annotated tags. (`packaging/aur/ravel-browser/PKGBUILD` tracks the latest tagged release and is updated per release by `scripts/aur-update.sh` from that tag's pins.)
4. Whenever `Cargo.lock` changes, regenerate Flatpak Rust crate sources:
   ```sh
   python3 -I packaging/flatpak/generate-cargo-sources.py
   ```

## Release verification

Use a reviewed checkout and an empty output folder. Provision the builder with
trusted Arch, Ubuntu image signing and Fedora release keyrings for `gpgv`.
The defaults are `/usr/share/pacman/keyrings/archlinux.gpg`,
`/usr/share/keyrings/ubuntu-archive-keyring.gpg` and `/usr/share/keyrings/fedora.gpg`.
On Debian 12, the archive keyring in `ubuntu-keyring` includes the Ubuntu CD Image
signing key. Check the Fedora signing fingerprint again when the release changes.

Pin the builder’s SSH host key before connecting. When the shared builder has an
existing `compute.<instance-id>` pin in `~/.ssh/google_compute_known_hosts`, Ravel
uses it across IP changes. Otherwise SSH requires a trusted key for the address.
For nightly cache seeding set
`RAVEL_NIGHTLY_SIGNING_KEY` to a dedicated Nix signing key whose public key
the shared builder already trusts.

To enable release signing, the maintainer adds the verified OpenSSH **public**
key to `packaging/allowed_signers` following the comments there, then sets
`RAVEL_RELEASE_SIGNING_KEY` to a local key path outside the checkout. The builder
receives no release key. Requested signing fails if verification fails. Without
that variable the build produces unsigned checksums. Get the trusted
`allowed_signers` independently and verify signed releases in order.

```sh
ssh-keygen -Y verify -f allowed_signers -I release@ravelbrowser.com -n ravel-release -s SHA256SUMS.sig < SHA256SUMS
sha256sum -c SHA256SUMS
```

Stop if either command fails. The checksums cover the downloaded archives.

## Maintainer Checks

```sh
# Shell syntax & lint
bash -n packaging/aur/ravel-browser/PKGBUILD packaging/aur/ravel-browser-bin/PKGBUILD \
  packaging/omarchy/install.sh packaging/scripts/make-ladybird-sdk.sh \
  scripts/aur-update.sh scripts/build-release-assets.sh
nix shell nixpkgs#shellcheck -c sh -c '
  shellcheck -s bash -e SC2034,SC2154,SC2164 packaging/aur/ravel-browser/PKGBUILD packaging/aur/ravel-browser-bin/PKGBUILD &&
  shellcheck packaging/omarchy/install.sh packaging/scripts/make-ladybird-sdk.sh scripts/aur-update.sh scripts/build-release-assets.sh
'

# The SDK script makes the same headers as flake.nix
python3 scripts/test_ladybird_sdk_scripts.py

# AUR metadata sync & naming checks
scripts/aur-update.sh --check

# AppStream & .desktop validation
nix shell nixpkgs#libxml2 nixpkgs#appstream -c sh -c '
  xmllint --noout packaging/flatpak/com.ravelbrowser.ravel.metainfo.xml &&
  appstreamcli validate --no-net --pedantic packaging/flatpak/com.ravelbrowser.ravel.metainfo.xml
'
desktop-file-validate packaging/com.ravelbrowser.ravel.desktop

# Flatpak manifest & pin freshness
nix shell nixpkgs#flatpak-builder -c flatpak-builder --show-manifest packaging/flatpak/com.ravelbrowser.ravel.yml >/dev/null
python3 -I packaging/flatpak/generate-cargo-sources.py --check
test "$(cat packaging/flatpak/ladybird/PIN)" = "$(./scripts/ravel-doctor.sh --json pins/ladybird.json rev)"

# Flake & Home-Manager module check
nix flake check --no-build
nix build .#checks.x86_64-linux.home-manager-module --no-link
```
