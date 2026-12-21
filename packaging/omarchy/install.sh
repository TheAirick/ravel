#!/usr/bin/env bash
# Install Ravel on Omarchy (or any Arch Linux system) from the bundled PKGBUILD.
# Builds the latest tagged release recorded in packaging/aur/ravel-browser/PKGBUILD
# (v<_release_ver>), not uncommitted working-copy changes.
#
#   packaging/omarchy/install.sh                     # build and install
#   packaging/omarchy/install.sh --default-browser   # ...and make Ravel the default browser
#
# Optional pack: Ravel itself never depends on Omarchy. This script only runs makepkg and,
# when asked, `xdg-settings`. It never edits Hyprland or Omarchy config files.
set -euo pipefail

make_default=0
for arg in "$@"; do
  case "$arg" in
    --default-browser) make_default=1 ;;
    -h | --help)
      sed -n '2,10p' "$0"
      exit 0
      ;;
    *)
      echo "unknown option: $arg" >&2
      exit 2
      ;;
  esac
done

if [ ! -f /etc/arch-release ]; then
  echo "This installer is for Arch-based systems such as Omarchy." >&2
  echo "See packaging/README.md for NixOS, Home-Manager and Flatpak." >&2
  exit 1
fi
if [ "$(id -u)" -eq 0 ]; then
  echo "Run this as your normal user; makepkg asks for sudo when it installs." >&2
  exit 1
fi
if ! command -v makepkg >/dev/null 2>&1; then
  echo "makepkg not found. Install it with: sudo pacman -S --needed base-devel" >&2
  exit 1
fi

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "$here/../.." && pwd)"
cd "$here/../aur/ravel-browser"
release_ver="$(sed -n 's/^_release_ver=//p' PKGBUILD | head -n1)"
if [ -n "$release_ver" ] && git -C "$repo_root" rev-parse --verify --quiet "refs/tags/v${release_ver}^{commit}" >/dev/null; then
  RAVEL_GIT_URL="file://${repo_root}" RAVEL_GIT_REF="tag=v${release_ver}" \
    makepkg --syncdeps --install --needed
else
  makepkg --syncdeps --install --needed
fi

if [ "$make_default" -eq 1 ]; then
  xdg-settings set default-web-browser com.ravelbrowser.ravel.desktop
  echo "Ravel is now your default browser."
fi
echo "Done. Launch Ravel from your app launcher, or run: ravel-shell"
