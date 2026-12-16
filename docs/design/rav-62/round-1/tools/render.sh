#!/usr/bin/env bash
# Render the RAV-62 mockup sheets to 2x PNGs with a headless Chromium (Helium here), using a
# throwaway profile. Never touches a running browser or ~/.config/ravel.
#   docs/design/rav-62/tools/render.sh
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
browser="${BROWSER_BIN:-$(command -v helium || command -v chromium || command -v google-chrome-stable)}"
profile="$(mktemp -d /tmp/rav62-render.XXXXXX)"
trap 'rm -rf "$profile"' EXIT
python3 "$here/tools/gen.py"
run() { env -u WAYLAND_DISPLAY -u DISPLAY timeout 90 "$browser" --headless=new --no-sandbox --disable-gpu \
          --user-data-dir="$profile" --hide-scrollbars --no-first-run "$@" 2>/dev/null; }
for f in option-a option-b option-c compare settings; do
  size="$(run --dump-dom "file://$here/$f.html" | grep -o 'data-size="[0-9]*x[0-9]*"' | head -1 | tr -dc '0-9x')"
  w="${size%x*}"; h="${size#*x}"
  run --force-device-scale-factor=2 --window-size="$w,$h" --screenshot="$here/$f.png" "file://$here/$f.html" >/dev/null
  echo "$f.png ${w}x${h} css px"
done
