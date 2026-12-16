#!/usr/bin/env bash
# Runs a RAV-54 measurement script in a throwaway bwrap sandbox:
#   - tmpfs over $HOME, /run/user and /tmp: no real profile, config, session, sockets or D-Bus;
#   - own PID namespace (Ravel's freezer and crash clean-up stay off there by design) and own
#     network namespace (loopback only: the fixture server, nothing else);
#   - the only writable host path is /tmp/rav54-out-host (results).
# Usage: measure/sandbox.sh reads.sh|agent-tabs.sh   (scripts are read from /tmp/rav54-tools)
set -eu
mkdir -p /tmp/rav54-out-host
U=$(id -u)
exec bwrap --ro-bind / / --dev /dev --tmpfs /dev/shm --proc /proc \
  --tmpfs "$HOME" --tmpfs /run/user --tmpfs /tmp \
  --ro-bind /tmp/rav54-tools /tmp/rav54-tools --ro-bind /tmp/rav54-fixtures /tmp/rav54-fixtures \
  --bind /tmp/rav54-out-host /tmp/rav54-out \
  --unshare-pid --unshare-net --unshare-ipc --die-with-parent --new-session --clearenv \
  --setenv HOME "$HOME" --setenv XDG_CONFIG_HOME "$HOME/.config" --setenv XDG_DATA_HOME "$HOME/.local/share" \
  --setenv XDG_STATE_HOME "$HOME/.local/state" --setenv XDG_CACHE_HOME "$HOME/.cache" \
  --setenv XDG_RUNTIME_DIR "/run/user/$U" --setenv PATH /run/current-system/sw/bin:/run/wrappers/bin \
  --setenv LANG C.UTF-8 ${RAVEL_PKG:+--setenv RAVEL_PKG "$RAVEL_PKG"} \
  bash "/tmp/rav54-tools/${1:-agent-tabs.sh}"
