#!/usr/bin/env bash
# scripts/ribbon-drawing-check.sh [ravel-shell]: the welcome's ending with its real shaders (RAV-182, RAV-201).
#
# The offscreen gates draw in software, so they can't see whether the ribbon's shaders draw anything.
# This runs the ending part of --verify-welcome on Mesa's software OpenGL inside a private, invisible
# Weston: nothing reaches a desktop, no graphics card is used, and home and settings are throwaway. It
# looks for the ribbon all along its way, compares where it lands with the icon, and covers the window
# for real in the middle of it.
#
# RAVEL_WELCOME_SHOTS=<folder> saves pictures of the steps and the ending instead, to lay beside the
# mockup (RAVEL_WELCOME_SIZE=1280x800, RAVEL_WELCOME_LOOK=dark|light).
#
# Weston and Mesa come from WESTON and MESA (store paths) if set, else from the flake's own nixpkgs.
set -uo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
shell_bin=$(readlink -f "${1:-$root/build/shell/ravel-shell}")
[ -x "$shell_bin" ] || { echo "ribbon-drawing-check: no ravel-shell at $shell_bin" >&2; exit 2; }
from_nixpkgs() { nix build --no-link --print-out-paths --inputs-from "$root" "nixpkgs#$1" | head -n 1; }
weston=${WESTON:-$(from_nixpkgs weston)} mesa=${MESA:-$(from_nixpkgs mesa)}
[ -x "$weston/bin/weston" ] && [ -f "$mesa/share/glvnd/egl_vendor.d/50_mesa.json" ] \
  || { echo "ribbon-drawing-check: needs Weston and Mesa" >&2; exit 2; }

sandbox=$(mktemp -d /tmp/ravel-ribbon.XXXXXX)
compositor=
cleanup() {
  [ -z "$compositor" ] || { kill -CONT "$compositor"; kill "$compositor"; wait "$compositor"; } 2>/dev/null
  rm -rf "$sandbox"
}
trap cleanup EXIT
mkdir -p "$sandbox"/{config,data,state,cache}
mkdir -m 700 "$sandbox/run"

clean=(env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u __EGL_VENDOR_LIBRARY_DIRS
  HOME="$sandbox" XDG_CONFIG_HOME="$sandbox/config" XDG_DATA_HOME="$sandbox/data"
  XDG_STATE_HOME="$sandbox/state" XDG_CACHE_HOME="$sandbox/cache" XDG_RUNTIME_DIR="$sandbox/run"
  DBUS_SESSION_BUS_ADDRESS=disabled:
  LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe LIBGL_DRIVERS_PATH="$mesa/lib/dri" GBM_BACKENDS_PATH="$mesa/lib/gbm"
  __EGL_VENDOR_LIBRARY_FILENAMES="$mesa/share/glvnd/egl_vendor.d/50_mesa.json")
"${clean[@]}" "$weston/bin/weston" --backend=headless --renderer=gl --width=1920 --height=1200 --shell=kiosk \
  --socket=ribbon --idle-time=0 --log="$sandbox/weston.log" > /dev/null 2>&1 &
compositor=$!
for _ in $(seq 100); do [ -S "$sandbox/run/ribbon" ] && break; sleep 0.1; done
[ -S "$sandbox/run/ribbon" ] || { echo "ribbon-drawing-check: Weston did not start" >&2; tail -n 5 "$sandbox/weston.log" >&2; exit 2; }

"${clean[@]}" WAYLAND_DISPLAY=ribbon QT_QPA_PLATFORM=wayland QSG_RHI_BACKEND=opengl QT_FORCE_STDERR_LOGGING=1 \
  RAVEL_NO_SESSION=1 RAVEL_TEST_WELCOME_DRAWING=1 RAVEL_TEST_COMPOSITOR_PID="$compositor" timeout 180 "$shell_bin" --verify-welcome
rc=$?
[ "$rc" = 0 ] || tail -n 5 "$sandbox/weston.log" >&2
exit "$rc"
