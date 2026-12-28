#!/usr/bin/env bash
# The wrapped engine's share symlink points into the unwrapped store prefix.
ladybird_hub() {
  local engine=$1 label=$2 unwrapped hub
  unwrapped=$(dirname "$(readlink -f "$engine/share")")
  hub="$unwrapped/libexec/.ladybird-hub-wrapped"
  [ -x "$hub" ] || hub="$unwrapped/libexec/ladybird-hub"
  [ -x "$hub" ] || { echo "$label: no ladybird-hub in $unwrapped" >&2; return 1; }
  printf '%s\n' "$hub"
}

# The hub locates helpers beside its executable. Keep the real hub beside the
# wrapped helpers so the renderer can load FFmpeg, and print the hub's library path.
prepare_ladybird_prefix() {
  local engine=$1 hub=$2 prefix=$3 f
  local unwrapped=${hub%/libexec/*}
  mkdir -p "$prefix/libexec" || return 1
  cp "$hub" "$prefix/libexec/ladybird-hub-real" || return 1
  for f in "$engine"/libexec/*; do
    [ "${f##*/}" = ladybird-hub ] || cp "$f" "$prefix/libexec/" || return 1
  done
  chmod -R u+w "$prefix" || return 1
  ln -sfn "$unwrapped/share" "$prefix/share" || return 1
  ln -sfn "$unwrapped/lib" "$prefix/lib" || return 1
  strings "$engine/libexec/ladybird-render" 2>/dev/null | grep -m1 -oE '/nix/store/[^:[:space:]]+-ffmpeg-[^:[:space:]]+/lib' || true
}
