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
# A busy PC can keep the processes from running for seconds, and that says nothing about Ravel (RAV-235).
# So the launches wait for the answer itself (RAVEL_TEST_HANDOFF_WAIT_MS, test builds only), and the time
# limits here leave out the time the two processes were ready to run but got no CPU
# (/proc/<pid>/schedstat). On a quiet PC that is nothing, and the limits are the plain ones.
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

launch_in() { # profile dir, log file: becomes a plain launch on that profile
  local P=$1
  exec env -u RAVEL_NO_SESSION -u DBUS_SESSION_BUS_ADDRESS -u WAYLAND_DISPLAY -u DISPLAY \
    HOME="$P/home" XDG_CONFIG_HOME="$P/config" XDG_DATA_HOME="$P/data" XDG_STATE_HOME="$P/state" \
    XDG_CACHE_HOME="$P/cache" XDG_RUNTIME_DIR="$P/run" QT_QPA_PLATFORM=offscreen RAVEL_DISABLE_MPRIS=1 \
    RAVEL_TEST_HANDOFF_WAIT_MS=60000 "$SHELL_BIN" >"$2" 2>&1
}
new_profile() {
  mkdir -p "$1/home" "$1/config" "$1/data" "$1/state" "$1/cache" "$1/run"
  chmod 700 "$1/run"
}
now_ms() { date +%s%3N; }
# How long the main thread of a process has been ready to run without getting a CPU, in ms.
starved_ms() {
  local ran=0 waited=0 turns=0
  { read -r ran waited turns <"/proc/$1/schedstat"; } 2>/dev/null
  echo $((waited / 1000000))
}
answer_ms() { sed -n 's/^ravel-shell: handoff: answered after \([0-9]*\) ms$/\1/p' "$1" | tail -1; }

new_profile "$T"
# `exec` inside launch_in makes the background job's PID the shell's own, so the EXIT trap stops it.
(launch_in "$T" "$T/a.log") &
A_PID=$!
for _ in $(seq 1 240); do
  [ -S "$T/run/ravel/shell-handoff.sock" ] && break
  kill -0 "$A_PID" 2>/dev/null || { echo "first instance exited early:"; tail -20 "$T/a.log"; exit 2; }
  sleep 0.25
done
[ -S "$T/run/ravel/shell-handoff.sock" ] || { echo "first instance never opened its handoff socket"; exit 2; }
# The socket opens early in the start; this part is about a browser that is up. Once the engine's answer
# about this PC's graphics is saved, the browser's own loop runs and its start is over (part 2 is about
# launches during the start). A probe that fails saves nothing: go on after 30 s.
for _ in $(seq 1 120); do
  [ -n "$(find "$T/cache" -name SystemFacts.json 2>/dev/null)" ] && break
  kill -0 "$A_PID" 2>/dev/null || { echo "first instance exited early:"; tail -20 "$T/a.log"; exit 2; }
  sleep 0.25
done

# The second launch, exactly what a dock icon or `Exec=ravel-shell %u` with no URL runs.
fail() { echo "FAIL: $*"; echo "--- second launch:"; tail -5 "$T/b.log"; echo "--- running browser:"; tail -10 "$T/a.log"; exit 1; }
start=$(now_ms)
a_before=$(starved_ms "$A_PID")
(launch_in "$T" "$T/b.log") &
B_PID=$!
PIDS+=("$B_PID")
b_starved=0
while kill -0 "$B_PID" 2>/dev/null; do
  b_now=$(starved_ms "$B_PID")
  [ "$b_now" -gt "$b_starved" ] && b_starved=$b_now
  [ $(($(now_ms) - start)) -gt 90000 ] && fail "the second launch kept running for 90 s as a second browser"
  sleep 0.05
done
wait "$B_PID"
rc=$?
elapsed=$(($(now_ms) - start))
a_starved=$(($(starved_ms "$A_PID") - a_before))
own=$((elapsed - a_starved - b_starved))
[ "$rc" -eq 0 ] || fail "the second launch exited with rc=$rc (expected 0)"
grep -q "Ravel is already running; brought its window forward" "$T/b.log" || fail "the second launch didn't hand over to the running browser"
[ "$own" -le 5000 ] || fail "the second launch took ${own} ms of its own to hand off (expected a few hundred)"
# A launch gives the running browser 1 s to answer (a shipped build has no answer time in its log and gave up by itself).
answer=$(answer_ms "$T/b.log")
[ $((${answer:-0} - a_starved - b_starved)) -le 1000 ] || fail "the running browser took ${answer} ms to answer, starved for only $((a_starved + b_starved)) ms (limit: 1000 ms of its own)"
kill -0 "$A_PID" 2>/dev/null || fail "the running browser exited"
for _ in $(seq 1 40); do
  grep -q "a second launch raised this window" "$T/a.log" && break
  sleep 0.25
done
grep -q "a second launch raised this window" "$T/a.log" || fail "the running browser never got the raise request"
[ -S "$T/run/ravel/shell-handoff.sock" ] || fail "the running browser lost its handoff socket"
echo "PASS: second launch with no URL raised the running browser and exited 0 after ${elapsed} ms (answered after ${answer:-?} ms; starved: browser ${a_starved} ms, launch ${b_starved} ms)"

# Part 2: two launches at once, each round on a fresh profile.
round=0
for gap in 0 0 0.05 0.1 0.2; do
  round=$((round + 1))
  P="$T/race$round"
  new_profile "$P"
  start=$(now_ms)
  (launch_in "$P" "$P/one.log") &
  ONE=$!
  sleep "$gap"
  (launch_in "$P" "$P/two.log") &
  TWO=$!
  PIDS+=("$ONE" "$TWO")
  # One of them must exit (handing over) while the other keeps running as the browser.
  exited=""; one_starved=0; two_starved=0
  while [ $(($(now_ms) - start)) -le 90000 ]; do
    kill -0 "$ONE" 2>/dev/null || { exited=$ONE; break; }
    kill -0 "$TWO" 2>/dev/null || { exited=$TWO; break; }
    n=$(starved_ms "$ONE"); [ "$n" -gt "$one_starved" ] && one_starved=$n
    n=$(starved_ms "$TWO"); [ "$n" -gt "$two_starved" ] && two_starved=$n
    sleep 0.05
  done
  elapsed=$(($(now_ms) - start)); starved=$((one_starved + two_starved))
  rfail() { echo "FAIL (round $round, ${gap}s apart): $*"; echo "--- one:"; tail -8 "$P/one.log"; echo "--- two:"; tail -8 "$P/two.log"; exit 1; }
  [ -n "$exited" ] || rfail "both launches kept running for 90 s: two browsers on one profile"
  wait "$exited"; erc=$?
  if [ "$exited" = "$ONE" ]; then survivor=$TWO; slog="$P/two.log"; elog="$P/one.log"; else survivor=$ONE; slog="$P/one.log"; elog="$P/two.log"; fi
  [ "$erc" -eq 0 ] || rfail "the launch that handed over exited with rc=$erc (expected 0)"
  kill -0 "$survivor" 2>/dev/null || rfail "neither launch kept running"
  # A launch waits 10 s for a browser that is still starting, and 1 s for one that says it is up.
  [ $((elapsed - starved)) -le 10000 ] || rfail "handing over took ${elapsed} ms, starved for only ${starved} ms (limit: 10 s of their own)"
  answer=$(answer_ms "$elog")
  if grep -q "Ravel is already running; brought its window forward" "$elog"; then
    [ $((${answer:-0} - starved)) -le 1000 ] || rfail "the running browser took ${answer} ms to answer, starved for only ${starved} ms (limit: 1000 ms of its own)"
  fi
  for _ in $(seq 1 40); do grep -q "a second launch raised this window" "$slog" && break; sleep 0.25; done
  grep -q "a second launch raised this window" "$slog" || rfail "the running browser never got the raise request"
  kill -TERM "$survivor" 2>/dev/null; wait "$survivor" 2>/dev/null
  echo "PASS: round $round: two launches ${gap}s apart started one browser; the other handed over and exited 0 after ${elapsed} ms (answered after ${answer:-?} ms; starved: ${starved} ms)"
done
exit 0
