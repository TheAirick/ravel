#!/usr/bin/env bash
# Prepares a fresh matrix VM (run as root by scripts/matrix/run.sh):
#   setup.sh DISTRO USER "DESKTOPS" WORKDIR ["vgem vkms"]
# - swap (zram, else a swap file) for --verify-lifecycle 4b;
# - the user's D-Bus session bus and a lingering systemd user manager for --verify-lifecycle;
# - the desktops' compositors from the distro's own packages (NixOS images have them built in);
#   a desktop the distro doesn't package is written to WORKDIR/missing-<desktop> (the row SKIPs it);
# - render/video group membership for /dev/dri; on request a virtual render node (vgem) and a virtual
#   KMS display (vkms) with seatd, so Hyprland (which only starts on a KMS device) runs on a GPU-less VM.
# Prints "SETUP-REBOOT" if the machine must reboot before testing (e.g. a new kernel or driver).
set -uo pipefail
distro=$1 user=$2 desktops=$3 work=$4 render_node=${5:-}
log() { echo "[setup] $*"; }
mkdir -p "$work"

# ---- swap ------------------------------------------------------------------------------------------
if [ "$(awk '/^SwapTotal:/ { print $2 }' /proc/meminfo)" = 0 ]; then
  mem_mb=$(awk '/^MemTotal:/ { print int($2 / 1024) }' /proc/meminfo)
  size=$((mem_mb / 2)); [ "$size" -gt 4096 ] && size=4096
  dev=""
  if modprobe zram 2>/dev/null; then
    dev=$(zramctl --find --size "${size}M" 2>/dev/null) || dev=""
  fi
  if [ -n "$dev" ] && mkswap "$dev" >/dev/null && swapon -p 100 "$dev"; then
    log "swap: zram $dev, $size MB"
  else
    rm -f /swapfile
    if [ "$(stat -f -c %T /)" = btrfs ]; then
      btrfs filesystem mkswapfile --size "${size}m" /swapfile >/dev/null
    else
      fallocate -l "${size}M" /swapfile && chmod 600 /swapfile && mkswap /swapfile >/dev/null
    fi
    swapon /swapfile && log "swap: /swapfile, $size MB"
  fi
fi

# ---- packages ---------------------------------------------------------------------------------------
missing() { echo "$2" > "$work/missing-$1"; chown "$user" "$work/missing-$1"; log "desktop $1: $2"; }
reboot_needed=0
case "$distro" in
  ubuntu)
    export DEBIAN_FRONTEND=noninteractive
    command -v cloud-init >/dev/null && timeout 600 cloud-init status --wait >/dev/null 2>&1
    apt_get() { apt-get -o DPkg::Lock::Timeout=900 -o Dpkg::Options::=--force-confold -y -q "$@"; }
    apt_get update >/dev/null
    pkgs=(dbus-user-session python3 zstd pciutils)
    for d in $desktops; do
      case "$d" in
        weston) pkgs+=(weston) ;;
        sway) pkgs+=(sway) ;;
        kde) pkgs+=(kwin-wayland) ;;
        gnome) pkgs+=(mutter) ;;
        hyprland) if apt-cache show hyprland >/dev/null 2>&1; then pkgs+=(hyprland); else missing hyprland "not packaged for $(. /etc/os-release; echo "$PRETTY_NAME")"; fi ;;
      esac
    done
    # mutter's binary lives in "mutter" on 24.04 and in mutter-common-bin on some releases.
    log "apt-get install ${pkgs[*]}"
    apt_get install --no-install-recommends "${pkgs[@]}" > "$work/setup-packages.log" 2>&1 \
      || { tail -n 20 "$work/setup-packages.log"; exit 1; }
    if [[ " $desktops " == *" gnome "* ]] && ! command -v mutter >/dev/null; then
      apt_get install --no-install-recommends mutter-common-bin >> "$work/setup-packages.log" 2>&1 || true
      [ -x /usr/libexec/mutter ] && ln -sf /usr/libexec/mutter /usr/local/bin/mutter
    fi
    ;;
  fedora)
    command -v cloud-init >/dev/null && timeout 600 cloud-init status --wait >/dev/null 2>&1
    pkgs=(python3 zstd pciutils dbus-daemon)
    for d in $desktops; do
      case "$d" in
        weston) pkgs+=(weston) ;;
        sway) pkgs+=(sway) ;;
        kde) pkgs+=(kwin-wayland) ;;
        gnome) pkgs+=(mutter) ;;
        hyprland) if dnf -q info hyprland >/dev/null 2>&1; then pkgs+=(hyprland); else missing hyprland "not packaged for Fedora $(rpm -E %fedora)"; fi ;;
      esac
    done
    log "dnf install ${pkgs[*]}"
    dnf -y -q --setopt=install_weak_deps=False install "${pkgs[@]}" > "$work/setup-packages.log" 2>&1 \
      || { tail -n 20 "$work/setup-packages.log"; exit 1; }
    ;;
  arch)
    command -v cloud-init >/dev/null && timeout 600 cloud-init status --wait >/dev/null 2>&1
    pkgs=(python zstd pciutils dbus)
    for d in $desktops; do
      case "$d" in
        weston) pkgs+=(weston) ;;
        sway) pkgs+=(sway) ;;
        kde) pkgs+=(kwin) ;;
        gnome) pkgs+=(mutter) ;;
        hyprland) pkgs+=(hyprland seatd) ;;
      esac
    done
    log "pacman -Syu ${pkgs[*]}"
    old_kernel=$(uname -r)
    { pacman -Sy --noconfirm --needed archlinux-keyring && pacman -Su --noconfirm \
        && pacman -S --noconfirm --needed "${pkgs[@]}"; } > "$work/setup-packages.log" 2>&1 \
      || { tail -n 20 "$work/setup-packages.log"; exit 1; }
    # A kernel upgrade removes the running kernel's modules (zram, drm, ...): reboot into the new one.
    [ -d "/usr/lib/modules/$old_kernel" ] || reboot_needed=1
    ;;
  nixos)
    # The image (scripts/matrix/images) has every compositor, Mesa and the NVIDIA driver built in.
    for d in $desktops; do
      case "$d" in
        weston) command -v weston >/dev/null || missing weston "not in this NixOS image" ;;
        sway) command -v sway >/dev/null || missing sway "not in this NixOS image" ;;
        kde) command -v kwin_wayland >/dev/null || missing kde "not in this NixOS image" ;;
        gnome) command -v mutter >/dev/null || missing gnome "not in this NixOS image" ;;
        hyprland) command -v Hyprland >/dev/null || missing hyprland "not in this NixOS image" ;;
      esac
    done
    ;;
  *) log "unknown distro $distro"; exit 2 ;;
esac

# ---- virtual DRM devices (GPU-less rows that ask for them) ----------------------------------------
# vgem: a render node with no display, loaded now.
# vkms: a virtual KMS display (one connected "Virtual-1" output), which Hyprland needs to start. It is
# NOT loaded now: wlroots and KWin would pick it up too and fail to allocate buffers on it as a
# non-master client, so desktops.sh loads it only while Hyprland runs ("use-vkms" marks the row).
rm -f "$work/use-vkms"
for mod in $render_node; do
  case "$mod" in
    vgem)
      if modprobe vgem 2>/dev/null; then
        udevadm settle 2>/dev/null || sleep 2
        log "vgem: loaded ($(ls /dev/dri 2>/dev/null | tr '\n' ' '))"
      else
        log "vgem: the kernel has no vgem module"
      fi ;;
    vkms)
      if modinfo vkms >/dev/null 2>&1; then
        : > "$work/use-vkms"; log "vkms: available, loaded only for Hyprland"
      else
        log "vkms: the kernel has no vkms module"
      fi ;;
    *) log "unknown virtual device $mod" ;;
  esac
done
# Hyprland opens the KMS device (vkms or a GPU) through a seat: seatd gives the test user one.
if [[ " $desktops " == *" hyprland "* ]] && command -v seatd >/dev/null; then
  getent group seat >/dev/null || groupadd -r seat
  usermod -aG seat "$user"
  # NixOS images run seatd as a service (group "seat"); elsewhere start it here with a known group.
  systemctl is-active --quiet seatd.service || [ -S /run/seatd.sock ] \
    || systemd-run --unit=ravel-seatd seatd -g seat >/dev/null 2>&1
  for _ in $(seq 1 20); do [ -S /run/seatd.sock ] && break; sleep 0.5; done
  log "seatd: $([ -S /run/seatd.sock ] && echo running || echo 'did not start')"
fi

# ---- the user's session ----------------------------------------------------------------------------
for g in render video; do
  getent group "$g" >/dev/null && usermod -aG "$g" "$user" 2>/dev/null
done
loginctl enable-linger "$user" 2>/dev/null || true
uid=$(id -u "$user")
for _ in $(seq 1 30); do [ -d "/run/user/$uid" ] && break; sleep 1; done
# A user manager started before dbus-user-session was installed has no dbus.socket yet.
systemctl --user -M "$user@" daemon-reload >/dev/null 2>&1 || true
systemctl --user -M "$user@" start dbus.socket >/dev/null 2>&1 || true
log "user bus: $([ -S "/run/user/$uid/bus" ] && echo yes || echo no)"
log "swap: $(awk '/^SwapTotal:/ { print int($2 / 1024) " MB" }' /proc/meminfo)"
log "DRM devices: $(ls /dev/dri 2>/dev/null | tr '\n' ' ' || echo none)"
command -v nvidia-smi >/dev/null && log "nvidia: $(nvidia-smi --query-gpu=name,driver_version --format=csv,noheader 2>&1 | head -n1)"
chown -R "$user" "$work"
[ "$reboot_needed" = 1 ] && echo "SETUP-REBOOT"
exit 0
