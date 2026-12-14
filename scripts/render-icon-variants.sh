#!/usr/bin/env bash
# Generate compact 64x64 and 256x256 QRC thumbnails for non-Carbon app icon variants
# from packaging/icons/variants/ravel-<variant>.png.
#
# Carbon reuses shell/qml/icons/ravel-{64,256}.png and shell/qml/icons/ravel.svg directly.
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
src_dir="$repo_root/packaging/icons/variants"
out_dir="$repo_root/shell/qml/icons/variants"

if ! command -v magick >/dev/null 2>&1 || ! command -v oxipng >/dev/null 2>&1; then
  exec nix shell nixpkgs#imagemagick nixpkgs#oxipng -c bash "$0" "$@"
fi

mkdir -p "$out_dir"

for variant in vapor slate indigo; do
  src="$src_dir/ravel-${variant}.png"
  if [ ! -f "$src" ]; then
    echo "error: missing source variant icon: $src" >&2
    exit 1
  fi
  for size in 64 256; do
    out="$out_dir/ravel-${variant}-${size}.png"
    magick "$src" -filter Lanczos -resize "${size}x${size}" -strip "PNG32:${out}"
    oxipng -o max --strip safe --quiet "$out"
  done
done

total_bytes="$(du -cb "$out_dir"/ravel-*.png | tail -1 | cut -f1)"
echo "Rendered 6 variant PNGs under shell/qml/icons/variants/ (${total_bytes} bytes)"
if [ "$total_bytes" -gt 262144 ]; then
  echo "error: variant QRC assets exceed 256 KiB budget (${total_bytes} > 262144)" >&2
  exit 1
fi
