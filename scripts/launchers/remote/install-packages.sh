#!/bin/sh
# Installs each launcher from the distro's own repositories, one package at a time, so one that a
# distro doesn't package is recorded in /etc/rav60-packages.txt instead of failing the image.
set -u
distro=$1
out=/etc/rav60-packages.txt
: > "$out"
case $distro in
  arch)
    pacman -Syu --noconfirm >/dev/null
    base="sway wtype python python-dbus python-gobject glib2 dbus xorg-server-xvfb xdotool gawk ttf-dejavu procps-ng which"
    launchers="rofi fuzzel wofi tofi bemenu bemenu-wayland ulauncher"
    inst() { pacman -S --noconfirm --needed $1 >/dev/null 2>&1; }
    ver() { pacman -Q "$1" 2>/dev/null | awk '{print $2}'; } ;;
  fedora)
    # gobject-introspection: a weak dependency of Ulauncher's GTK stack (the cairo typelib).
    base="sway wtype python3 python3-dbus python3-gobject gobject-introspection glib2 dbus-daemon dbus-tools xorg-x11-server-Xvfb xdotool gawk dejavu-sans-fonts procps-ng which findutils"
    # Fedora's rofi is 2.x (X11 and Wayland); rofi-wayland is only an alias for it now.
    launchers="rofi fuzzel wofi tofi bemenu ulauncher"
    inst() { dnf install -y -q --setopt=install_weak_deps=False $1 >/dev/null 2>&1; }
    ver() { rpm -q --qf '%{VERSION}-%{RELEASE}' "$1" 2>/dev/null; } ;;
  ubuntu)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq >/dev/null
    base="sway wtype python3 python3-dbus python3-gi dbus dbus-user-session libglib2.0-bin xvfb xdotool gawk fonts-dejavu-core procps"
    launchers="rofi fuzzel wofi tofi bemenu ulauncher"
    inst() { apt-get install -y -qq --no-install-recommends $1 >/dev/null 2>&1; }
    ver() { dpkg-query -W -f '${Version}' "$1" 2>/dev/null; } ;;
  *) echo "unknown distro $distro" >&2; exit 2 ;;
esac
# The base (desktop, input, D-Bus, Python) must all be there: install it in one go, once more if a
# mirror hiccups, and fail the image otherwise.
# shellcheck disable=SC2086
inst_all() { inst "$base"; }
if ! inst_all && ! inst_all; then
  for p in $base; do inst "$p" || { echo "base package $p failed to install" >&2; exit 1; }; done
fi
for p in $launchers; do
  if inst "$p"; then printf '%s\t%s\n' "$p" "$(ver "$p")" >> "$out"; else printf '%s\t-\n' "$p" >> "$out"; fi
done
grep . /etc/os-release | sed -n 's/^PRETTY_NAME=//p' | tr -d '"' > /etc/rav60-os.txt
case $distro in
  arch) pacman -Scc --noconfirm >/dev/null 2>&1 ;;
  fedora) dnf clean all >/dev/null 2>&1 ;;
  ubuntu) rm -rf /var/lib/apt/lists/* ;;
esac
cat "$out"
