#!/usr/bin/env bash
# RAV-56 (bug 1): launching Ravel a second time with no URL (dock icon, `Exec=ravel-shell %u`
# with no link) must hand off to the running browser: the running window is raised and the
# second process exits 0 instead of starting a second browser on the same profile. Part 2 starts
# two launches at (almost) the same moment, 5 times: exactly one browser may come up, and the
# other launch must hand over to it and exit 0 (a double-click on a dock icon).
#
# Usage: second-launch-raises-running-browser.sh /path/to/ravel-shell
#   exit 0 = pass, 1 = fail, 2 = could not run the check
#
# Safety: every HOME/XDG directory is a fresh mktemp directory, D-Bus/Wayland/X are unset and
# Qt runs offscreen, so nothing touches the user's real browser, profile, sockets or cgroups.
set -u
SHELL_BIN=${1:?usage: $0 /path/to/ravel-shell}
T=$(mktemp -d /tmp/ravel-second-launch-XXXXXX)
PIDS=()
cleanup() {
  for p in ${A_PID:-} "${PIDS[@]}"; do kill -TERM "$p" 2>/dev/null; done
  for p in ${A_PID:-} "${PIDS[@]}"; do wait "$p" 2>/dev/null; done
  rm -rf "$T"
}
trap cleanup EXIT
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

fail() { echo "FAIL: $*"; echo "--- second launch:"; tail -5 "$T/b.log"; echo "--- running browser:"; tail -10 "$T/a.log"; exit 1; }
[ "$rc" -eq 124 ] && fail "the second launch kept running for 25 s as a second browser"
[ "$rc" -eq 0 ] || fail "the second launch exited with rc=$rc (expected 0)"
[ "$elapsed" -le 5 ] || fail "the second launch took ${elapsed}s to hand off (expected a few hundred ms)"
kill -0 "$A_PID" 2>/dev/null || fail "the running browser exited"
for _ in $(seq 1 20); do
  grep -q "a second launch raised this window" "$T/a.log" && break
  sleep 0.25
done
grep -q "a second launch raised this window" "$T/a.log" || fail "the running browser never got the raise request"
[ -S "$T/run/ravel/shell-handoff.sock" ] || fail "the running browser lost its handoff socket"
echo "PASS: second launch with no URL raised the running browser and exited 0 after ${elapsed}s"

# Part 2: two launches at once, each round on a fresh profile.
launch_in() { # profile dir, log file
  local P=$1
  exec env -u RAVEL_NO_SESSION -u DBUS_SESSION_BUS_ADDRESS -u WAYLAND_DISPLAY -u DISPLAY \
    HOME="$P/home" XDG_CONFIG_HOME="$P/config" XDG_DATA_HOME="$P/data" XDG_STATE_HOME="$P/state" \
    XDG_CACHE_HOME="$P/cache" XDG_RUNTIME_DIR="$P/run" QT_QPA_PLATFORM=offscreen RAVEL_DISABLE_MPRIS=1 \
    "$SHELL_BIN" >"$2" 2>&1
}
round=0
for gap in 0 0 0.05 0.1 0.2; do
  round=$((round + 1))
  P="$T/race$round"
  mkdir -p "$P/home" "$P/config" "$P/data" "$P/state" "$P/cache" "$P/run"
  chmod 700 "$P/run"
  (launch_in "$P" "$P/one.log") &
  ONE=$!
  sleep "$gap"
  (launch_in "$P" "$P/two.log") &
  TWO=$!
  PIDS+=("$ONE" "$TWO")
  # One of them must exit (handing over) while the other keeps running as the browser.
  exited=""; for _ in $(seq 1 100); do
    kill -0 "$ONE" 2>/dev/null || { exited=$ONE; break; }
    kill -0 "$TWO" 2>/dev/null || { exited=$TWO; break; }
    sleep 0.25
  done
  rfail() { echo "FAIL (round $round, ${gap}s apart): $*"; echo "--- one:"; tail -8 "$P/one.log"; echo "--- two:"; tail -8 "$P/two.log"; exit 1; }
  [ -n "$exited" ] || rfail "both launches kept running for 25 s: two browsers on one profile"
  wait "$exited"; erc=$?
  if [ "$exited" = "$ONE" ]; then survivor=$TWO; slog="$P/two.log"; else survivor=$ONE; slog="$P/one.log"; fi
  [ "$erc" -eq 0 ] || rfail "the launch that handed over exited with rc=$erc (expected 0)"
  kill -0 "$survivor" 2>/dev/null || rfail "neither launch kept running"
  for _ in $(seq 1 40); do grep -q "a second launch raised this window" "$slog" && break; sleep 0.25; done
  grep -q "a second launch raised this window" "$slog" || rfail "the running browser never got the raise request"
  kill -TERM "$survivor" 2>/dev/null; wait "$survivor" 2>/dev/null
  echo "PASS: round $round: two launches ${gap}s apart started one browser; the other handed over and exited 0"
done
exit 0
