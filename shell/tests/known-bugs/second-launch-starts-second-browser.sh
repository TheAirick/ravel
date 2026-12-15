#!/usr/bin/env bash
# RAV-56 known bug (expected-fail): launching Ravel a second time with no URL starts a second
# browser on the same profile and session.json, instead of raising the running window.
#
# Usage: second-launch-starts-second-browser.sh /path/to/ravel-shell [--strict]
#   exit 0 = XFAIL (bug still reproduces) or PASS in --strict mode never happens while broken
#   exit 1 = XPASS (bug looks fixed: turn this into a normal test) or, with --strict, XFAIL
#   exit 2 = could not run the check
#
# Safety: every HOME/XDG directory is a fresh mktemp directory, D-Bus/Wayland/X are unset and
# Qt runs offscreen, so nothing touches the user's real browser, profile, sockets or cgroups.
set -u
SHELL_BIN=${1:?usage: $0 /path/to/ravel-shell [--strict]}
STRICT=${2:-}
T=$(mktemp -d /tmp/ravel-second-launch-XXXXXX)
trap 'kill -TERM ${A_PID:-0} 2>/dev/null; wait ${A_PID:-0} 2>/dev/null; rm -rf "$T"' EXIT
mkdir -p "$T/home" "$T/config" "$T/data" "$T/state" "$T/cache" "$T/run"
chmod 700 "$T/run"
run() {
  exec env -u RAVEL_NO_SESSION -u DBUS_SESSION_BUS_ADDRESS -u WAYLAND_DISPLAY -u DISPLAY \
    HOME="$T/home" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/data" XDG_STATE_HOME="$T/state" \
    XDG_CACHE_HOME="$T/cache" XDG_RUNTIME_DIR="$T/run" QT_QPA_PLATFORM=offscreen RAVEL_DISABLE_MPRIS=1 \
    "$SHELL_BIN" "$@"
}

# `exec` inside run() makes the background job's PID the shell's own, so the EXIT trap stops it.
(run >"$T/a.log" 2>&1) &
A_PID=$!
for _ in $(seq 1 120); do
  [ -S "$T/run/ravel/shell-handoff.sock" ] && break
  kill -0 "$A_PID" 2>/dev/null || { echo "first instance exited early:"; tail -20 "$T/a.log"; exit 2; }
  sleep 0.5
done
[ -S "$T/run/ravel/shell-handoff.sock" ] || { echo "first instance never opened its handoff socket"; exit 2; }

# The second launch, exactly what a dock icon or `Exec=ravel-shell %u` with no URL runs.
start=$(date +%s)
timeout 25 env -u RAVEL_NO_SESSION -u DBUS_SESSION_BUS_ADDRESS -u WAYLAND_DISPLAY -u DISPLAY \
  HOME="$T/home" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/data" XDG_STATE_HOME="$T/state" \
  XDG_CACHE_HOME="$T/cache" XDG_RUNTIME_DIR="$T/run" QT_QPA_PLATFORM=offscreen RAVEL_DISABLE_MPRIS=1 \
  "$SHELL_BIN" >"$T/b.log" 2>&1
rc=$?
elapsed=$(( $(date +%s) - start ))

if [ "$rc" -eq 124 ]; then
  echo "XFAIL: RAV56-INST-1: a second launch with no URL kept running for 25 s as a second browser (same profile, same session.json)"
  [ "$STRICT" = "--strict" ] && exit 1
  exit 0
fi
echo "XPASS: RAV56-INST-1: the second launch exited after ${elapsed}s (rc=$rc); move this into the real suite"
tail -5 "$T/b.log"
exit 1
