#!/usr/bin/env bash
# Called by cloud-test.sh --install-local only after successful checks and
# signature-enforcing copy. Update the existing RAV-399 launcher in place.
set -euo pipefail
pkg=$1
revision=$2
[[ $pkg =~ ^/nix/store/[0-9a-z]{32}-ravel-0\.1\.0$ && $revision =~ ^[0-9a-f]{40}$ ]]
cache=$HOME/.cache/ravel
delivery=$cache/rav-399-local-delivery
active=$cache/gc-roots/rav-305-399-local-dcbb888
target=$delivery/target
check=$delivery/ravel-local.sh
root=$(cd "$(dirname "$(readlink -f "$0")")/../.." && pwd)

# Require the reviewed launcher and its existing links and system fallback.
# A different machine or a fresh install needs its own setup.
exec 8>"$delivery/install.lock"
flock -n 8 || exit 75
[[ $(sha256sum < "$check") == '950fb240f040a4a3da845f6e91725e665eb724d56dc1d80e69fefeda40d62ed2  -' ]]
old=$(readlink "$target")
[[ $(readlink "$active") == "$old" ]]
for name in ravel raveld ravel-shell runic-lean-browser; do
  [[ $(readlink "$HOME/.local/bin/$name") == "$delivery/launch" ]]
done
"$check" check "$old"
nix-store --check-validity "$pkg"
nix-store --realise --add-root "$cache/gc-roots/ravel-$revision" --indirect "$pkg" >/dev/null
nix-store --realise --add-root "$cache/gc-roots/rollback-${old##*/}" --indirect "$old" >/dev/null
tmp=$(mktemp -d "$delivery/.install.XXXXXXXX")
switching=0
replace() {
  ln -sT "$1" "$tmp/link" && mv -Tf "$tmp/link" "$2"
}
cleanup() {
  trap '' HUP INT TERM
  if ((switching)); then
    echo "Restoring $old" >&2
    rm -f "$tmp/link"
    replace "$old" "$active"
    replace "$old" "$target"
  fi
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
cd "$tmp"
"$root/scripts/run-offscreen.sh" timeout -k 5 180 "$pkg/bin/ravel-shell" --smoke-test
"$root/scripts/run-offscreen.sh" timeout -k 5 180 "$pkg/bin/ravel" pip --help
[[ $(readlink "$target") == "$old" && $(readlink "$active") == "$old" ]]
# Each rename is atomic. The reviewed launcher falls back to the system during
# the brief interval when the two links disagree. Both packages stay rooted.
switching=1
replace "$pkg" "$active"
replace "$pkg" "$target"
"$check" check "$pkg"
switching=0
echo "Installed $revision at $pkg (previously $old)"
