#!/usr/bin/env bash
# scripts/blended-tile-check.sh [ravel-shell]: pages keep their content where a box blends with what is below it (RAV-317).
#
# Ladybird draws pages with Skia on the GPU, and without Ladybird's own Skia fix (flake.nix, ladybirdSkia) a tile that
# has both a blended box and an outlined shape loses everything but the page's background. The other checks can't see
# that: on a machine without a graphics card the engine draws with the CPU. This one makes it draw through Vulkan on
# Mesa's software driver, takes a picture of the window, and looks for the page's 16 green cards. It is offscreen, uses
# no graphics card, and its home and settings are throwaway.
#
# Mesa's driver needs /dev/udmabuf for the way the engine shares its pictures; the cloud builder's kernel has none.
# Mesa comes from MESA (a store path) if set, else from the flake's own nixpkgs. BLENDED_TILE_DRIVER=system draws with
# this machine's own Vulkan driver instead.
# Exit: 0 every card is drawn, 1 some are missing, 2 the check couldn't run or the page was drawn with the CPU.
set -uo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
shell_bin=$(readlink -f "${1:-$root/build/shell/ravel-shell}")
[ -x "$shell_bin" ] || { echo "blended-tile-check: no ravel-shell at $shell_bin" >&2; exit 2; }

driver=()
if [ "${BLENDED_TILE_DRIVER:-mesa}" = mesa ]; then
  [ -w /dev/udmabuf ] || { echo "blended-tile-check: Mesa's software Vulkan driver needs /dev/udmabuf, which isn't usable here" >&2; exit 2; }
  mesa=${MESA:-$(nix build --no-link --print-out-paths --inputs-from "$root" nixpkgs#mesa | head -n 1)}
  icd=$(find "$mesa/share/vulkan/icd.d" -name 'lvp_icd*.json' 2>/dev/null | head -n 1)
  [ -n "$icd" ] || { echo "blended-tile-check: needs Mesa's software Vulkan driver" >&2; exit 2; }
  driver=(VK_DRIVER_FILES="$icd")
fi

sandbox=$(mktemp -d /tmp/ravel-blended.XXXXXX)
trap 'rm -rf "$sandbox"' EXIT
mkdir -p "$sandbox"/{config,data,state,cache}
mkdir -m 700 "$sandbox/run"

env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u VK_ICD_FILENAMES \
  HOME="$sandbox" XDG_CONFIG_HOME="$sandbox/config" XDG_DATA_HOME="$sandbox/data" \
  XDG_STATE_HOME="$sandbox/state" XDG_CACHE_HOME="$sandbox/cache" XDG_RUNTIME_DIR="$sandbox/run" \
  DBUS_SESSION_BUS_ADDRESS=disabled: QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 "${driver[@]}" \
  RAVEL_RENDER_CHECK_GPU_PAINTING=1 RAVEL_RENDER_CHECK_SETTLE_MS=1500 RAVEL_RENDER_CHECK_SHOT="$sandbox/shot.png" \
  timeout 120 "$shell_bin" "--render-check=$(python3 "$root/scripts/blended-tile-check.py" url)" > "$sandbox/log" 2>&1
rc=$?
if [ "$rc" != 0 ] || [ ! -s "$sandbox/shot.png" ]; then
  echo "blended-tile-check: ravel-shell --render-check failed (exit $rc)" >&2
  tail -n 15 "$sandbox/log" >&2
  exit 2
fi
if ! grep -q 'gpuPainting=true' "$sandbox/log" || grep 'Vulkan context creation failed' "$sandbox/log" >&2; then
  echo "blended-tile-check: the page was drawn with the CPU, so this says nothing about GPU drawing" >&2
  exit 2
fi
[ -z "${BLENDED_TILE_SHOT:-}" ] || cp "$sandbox/shot.png" "$BLENDED_TILE_SHOT"
python3 "$root/scripts/blended-tile-check.py" check "$sandbox/shot.png"
