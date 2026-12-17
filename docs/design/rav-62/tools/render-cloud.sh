#!/usr/bin/env bash
# Render the RAV-62 mockup sheets to 2x PNGs on the shared cloud builder instead of this PC: writes
# the HTML locally (python, instant), then copies it with the fonts it uses to runic-builder and
# runs a headless Chromium from nixpkgs there. Counts as a VM user and holds the shared Ravel cloud
# lock (scripts/lib/cloud-vm.sh) for the whole run, like scripts/cloud-test.sh.
#   docs/design/rav-62/tools/render-cloud.sh
set -euo pipefail
main() {
  local here repo sheets fonts f
  here="$(cd "$(dirname "$0")/.." && pwd)"
  repo="$(git -C "$here" rev-parse --show-toplevel)"
  sheets=(design stacked funnel-motion settings)
  # shellcheck source=/dev/null
  . "$repo/scripts/lib/cloud-vm.sh"
  cloud_vm_config
  cloud_vm_configured || { echo "render-cloud: no cloud VM configured" >&2; exit 69; }
  python3 "$here/tools/gen.py"
  fonts=()
  for f in Inter "JetBrains Mono" "DejaVu Sans"; do fonts+=("$(fc-match "$f" -f '%{file}')"); done
  trap 'cloud_vm_release' EXIT
  cloud_vm_register "rav62-render"
  cloud_vm_lock
  cloud_vm_start || { echo "render-cloud: VM could not start" >&2; exit 69; }
  local ssh_opts=(-o BatchMode=yes -o StrictHostKeyChecking=accept-new -o ConnectTimeout=10 -o ServerAliveInterval=30 -i "$CLOUD_KEY")
  local i ok=0
  for i in $(seq 1 30); do cloud_nolock ssh "${ssh_opts[@]}" "$CLOUD_HOST" true 2>/dev/null && { ok=1; break; }; sleep 5; done
  [ "$ok" = 1 ] || { echo "render-cloud: no ssh to $CLOUD_HOST" >&2; exit 69; }
  local rdir="rav62-render-$$"
  cloud_nolock ssh "${ssh_opts[@]}" "$CLOUD_HOST" "mkdir -p $rdir/fonts"
  cloud_nolock scp -q "${ssh_opts[@]}" "${fonts[@]}" "$CLOUD_HOST:$rdir/fonts/"
  for f in "${sheets[@]}"; do cloud_nolock scp -q "${ssh_opts[@]}" "$here/$f.html" "$CLOUD_HOST:$rdir/"; done
  cloud_nolock ssh "${ssh_opts[@]}" "$CLOUD_HOST" "bash -s" "$rdir" "${sheets[@]}" <<'REMOTE'
set -euo pipefail
D="$HOME/$1"; shift
cd "$D"
cat > fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><dir>$D/fonts</dir><cachedir>$D/fc-cache</cachedir><include ignore_missing="yes">/etc/fonts/fonts.conf</include></fontconfig>
CONF
export FONTCONFIG_FILE="$D/fonts.conf"
chr="$(nix --extra-experimental-features 'nix-command flakes' build --no-link --print-out-paths nixpkgs#chromium)/bin/chromium"
run() { HOME="$D/home" timeout 120 "$chr" --headless=new --no-sandbox --disable-gpu --user-data-dir="$D/profile" --hide-scrollbars --no-first-run "$@" 2>/dev/null; }
for f in "$@"; do
  size="$(run --dump-dom "file://$D/$f.html" | grep -o 'data-size="[0-9]*x[0-9]*"' | head -1 | tr -dc '0-9x')"
  run --force-device-scale-factor=2 --window-size="${size%x*},${size#*x}" --screenshot="$D/$f.png" "file://$D/$f.html" >/dev/null
  echo "$f.png $size css px"
done
REMOTE
  for f in "${sheets[@]}"; do cloud_nolock scp -q "${ssh_opts[@]}" "$CLOUD_HOST:$rdir/$f.png" "$here/$f.png"; done
  cloud_nolock ssh "${ssh_opts[@]}" "$CLOUD_HOST" "rm -rf $rdir"
}
main "$@"
