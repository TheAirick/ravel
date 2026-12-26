#!/usr/bin/env bash
# scripts/mini-ravel-desktop-check.sh [ravel-shell] [sway|niri ...]: Mini Ravel on a desktop with workspaces (RAV-305).
#
# The offscreen gates have no workspaces. This runs the desktop part of --verify-mini-ravels on Mesa's
# software OpenGL inside a private, invisible Sway, and inside a Niri in such a Sway: nothing reaches your
# desktop, no graphics card is used, home and settings are throwaway, and only those private desktops are
# told to change workspace. It checks that a Mini Ravel left on another workspace comes to the person with
# its page still alive, that it floats, and that the main window stays where it was.
#
# Sway, Niri and Mesa come from SWAY, NIRI and MESA (store paths) if set, else from the flake's own nixpkgs.
set -uo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
shell_bin=$(readlink -f "${1:-$root/build/shell/ravel-shell}")
[ -x "$shell_bin" ] || { echo "mini-ravel-desktop-check: no ravel-shell at $shell_bin" >&2; exit 2; }
shift || true
desktops=("$@")
[ $# -gt 0 ] || desktops=(sway niri)
from_nixpkgs() { nix build --no-link --print-out-paths --inputs-from "$root" "nixpkgs#$1" | head -n 1; }
sway=${SWAY:-$(from_nixpkgs sway-unwrapped)} mesa=${MESA:-$(from_nixpkgs mesa)}
[ -x "$sway/bin/sway" ] && [ -f "$mesa/share/glvnd/egl_vendor.d/50_mesa.json" ] \
  || { echo "mini-ravel-desktop-check: needs Sway and Mesa" >&2; exit 2; }

sandbox=
pids=()
stop() {
  for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null; wait "$pid" 2>/dev/null; done
  pids=()
  [ -z "$sandbox" ] || rm -rf "$sandbox"
  sandbox=
}
trap stop EXIT

# The first file that matches a pattern, once there is one.
wait_for() {
  local file
  for _ in $(seq 150); do
    for file in $1; do [ -e "$file" ] && { echo "$file"; return 0; }; done
    sleep 0.1
  done
  return 1
}

check() { # check <sway|niri>
  local kind=$1 rc msg socket sock=()
  sandbox=$(mktemp -d /tmp/ravel-mini.XXXXXX)
  mkdir -p "$sandbox"/{config,data,state,cache}
  mkdir -m 700 "$sandbox/run"
  local clean=(env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u SWAYSOCK -u I3SOCK -u NIRI_SOCKET -u HYPRLAND_INSTANCE_SIGNATURE
    -u __EGL_VENDOR_LIBRARY_DIRS HOME="$sandbox" XDG_CONFIG_HOME="$sandbox/config" XDG_DATA_HOME="$sandbox/data"
    XDG_STATE_HOME="$sandbox/state" XDG_CACHE_HOME="$sandbox/cache" XDG_RUNTIME_DIR="$sandbox/run"
    DBUS_SESSION_BUS_ADDRESS=disabled:
    LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe LIBGL_DRIVERS_PATH="$mesa/lib/dri" GBM_BACKENDS_PATH="$mesa/lib/gbm"
    __EGL_VENDOR_LIBRARY_FILENAMES="$mesa/share/glvnd/egl_vendor.d/50_mesa.json")
  printf '%s\n' 'output HEADLESS-1 resolution 1920x1200 position 0,0' 'default_border none' 'focus_follows_mouse no' > "$sandbox/sway.conf"
  "${clean[@]}" WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=pixman \
    "$sway/bin/sway" -c "$sandbox/sway.conf" > "$sandbox/sway.log" 2>&1 &
  pids+=($!)
  socket=$(wait_for "$sandbox/run/wayland-[0-9]") && sock=(SWAYSOCK="$(wait_for "$sandbox/run/sway-ipc.*.sock")") \
    || { echo "mini-ravel-desktop-check: Sway did not start" >&2; tail -n 5 "$sandbox/sway.log" >&2; return 2; }
  msg=$sway/bin/swaymsg
  if [ "$kind" = niri ]; then
    local niri=${NIRI:-$(from_nixpkgs niri)} outer
    outer=$(basename "$socket")
    printf '%s\n' 'hotkey-overlay { skip-at-startup; }' 'animations { off; }' > "$sandbox/niri.kdl"
    "${clean[@]}" WAYLAND_DISPLAY="$outer" "$niri/bin/niri" -c "$sandbox/niri.kdl" > "$sandbox/niri.log" 2>&1 &
    pids=($! "${pids[@]}")
    sock=(NIRI_SOCKET="$(wait_for "$sandbox/run/niri.*.sock")") \
      || { echo "mini-ravel-desktop-check: Niri did not start" >&2; tail -n 5 "$sandbox/niri.log" >&2; return 2; }
    socket=$(basename "${sock[0]#NIRI_SOCKET=}" | cut -d. -f2)
    msg=$niri/bin/niri
  fi
  "${clean[@]}" "${sock[@]}" WAYLAND_DISPLAY="$(basename "$socket")" QT_QPA_PLATFORM=wayland QSG_RHI_BACKEND=opengl \
    QT_FORCE_STDERR_LOGGING=1 RAVEL_NO_SESSION=1 RAVEL_TEST_DESKTOP="$kind" RAVEL_TEST_DESKTOP_MSG="$msg" \
    timeout 240 "$shell_bin" --verify-mini-ravels
  rc=$?
  [ "$rc" = 0 ] || tail -n 5 "$sandbox"/{sway,niri}.log 2>/dev/null >&2
  return "$rc"
}

worst=0
for kind in "${desktops[@]}"; do
  echo "== $kind"
  check "$kind"; rc=$?
  [ "$rc" -le "$worst" ] || worst=$rc
  stop
done
exit "$worst"
