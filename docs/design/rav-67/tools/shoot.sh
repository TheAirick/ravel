#!/usr/bin/env bash
# RAV-67: render one mockup state to PNG with headless Chromium, then close it.
# One page at a time, a throwaway profile inside the worktree, nothing on screen, no input sent anywhere.
#   tools/shoot.sh PAGE.html[#scene] OUT.png
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
page="$1"; out="$2"
file="${page%%#*}"; frag=""; [[ "$page" == *"#"* ]] && frag="#${page#*#}"
size=$(grep -o 'name="shot" content="[0-9]*x[0-9]*"' "$here/$file" | grep -o '[0-9]*x[0-9]*')
chromium="${CHROMIUM:-$(command -v chromium || ls -d /nix/store/*-chromium-155*/bin/chromium | head -1)}"
prof="$(mktemp -d "$here/.render-XXXXXX")"
trap 'rm -rf "$prof"' EXIT
"$chromium" --headless=new --disable-gpu --hide-scrollbars --mute-audio --no-first-run \
  --no-default-browser-check --user-data-dir="$prof" --force-device-scale-factor=2 \
  --window-size="${size%x*},${size#*x}" --virtual-time-budget=1500 \
  --screenshot="$here/$out" "file://$here/$file$frag" >/dev/null 2>&1
echo "$out"
