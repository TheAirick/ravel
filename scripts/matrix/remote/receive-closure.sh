#!/usr/bin/env bash
# Unpacks a tar of Nix store paths (from stdin) into /nix/store, as root. No Nix needed. On NixOS,
# where /nix/store is a read-only bind mount, it remounts it writable in a private mount namespace.
set -euo pipefail
mkdir -p /nix/store
if touch /nix/store/.ravel-matrix-rw 2>/dev/null; then
  rm -f /nix/store/.ravel-matrix-rw
  exec tar -C / --skip-old-files -xf -
fi
exec unshare -m sh -c 'mount -o remount,bind,rw /nix/store && tar -C / --skip-old-files -xf -'
