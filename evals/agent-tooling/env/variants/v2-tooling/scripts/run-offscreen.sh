#!/usr/bin/env bash
# Run one headless command from the checkout root. Nix can reset Qt on entry.
set -euo pipefail
if [[ ${1:-} == --help || ${1:-} == -h ]]; then
  echo 'Usage: scripts/run-offscreen.sh COMMAND [ARG...]'
  exit 0
fi
if (( !$# )); then
  echo 'Usage: scripts/run-offscreen.sh COMMAND [ARG...]' >&2
  exit 2
fi
[[ $1 != -* && $1 != *=* ]] || { echo 'Expected an executable as the first argument.' >&2; exit 2; }

umask 077
profile=$(mktemp -d "${TMPDIR:-/tmp}/ravel-offscreen.XXXXXXXX")
cleanup() {
  local status=$?
  rm -rf -- "$profile" || echo "Could not clean $profile" >&2
  exit "$status"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir -p "$profile"/{home,config,data,state,cache,run,tmp}

env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET nix develop --command \
  env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
  -u XAUTHORITY -u SWAYSOCK -u HYPRLAND_INSTANCE_SIGNATURE -u SESSION_MANAGER \
  QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 DBUS_SESSION_BUS_ADDRESS=disabled: \
  RAVEL_DISABLE_MPRIS=1 RAVEL_DISABLE_HYPRLAND_PIP_IPC=1 \
  HOME="$profile/home" XDG_CONFIG_HOME="$profile/config" XDG_DATA_HOME="$profile/data" \
  XDG_STATE_HOME="$profile/state" XDG_CACHE_HOME="$profile/cache" \
  XDG_RUNTIME_DIR="$profile/run" TMPDIR="$profile/tmp" "$@"
