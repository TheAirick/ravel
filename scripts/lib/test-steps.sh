# shellcheck shell=bash
# The test steps of a full Ravel test pass, shared by scripts/cloud-test.sh and the hardware matrix
# (scripts/matrix/). Both send this file to the test machine and run it there; it needs only bash,
# coreutils and util-linux there (no Nix, no repository checkout).
#
# State: RESULTS (table lines), FAILED and SKIPPED (counts). With RESULTS_TSV set, every result is
# also appended to that file as "name<TAB>status<TAB>seconds<TAB>detail".
# Statuses: PASS, FAIL, SKIP and CRASH (the step died on a signal, e.g. SIGILL or SIGSEGV).

RESULTS=()
FAILED=0
SKIPPED=0

record() { # name status seconds detail
  local detail
  detail=$(printf '%s' "$4" | tr '|\t\n' '/  ')
  RESULTS+=("$(printf '| %-34s | %-5s | %5ss | %s |' "$1" "$2" "$3" "$detail")")
  case "$2" in
    PASS) ;;
    SKIP*) SKIPPED=$((SKIPPED + 1)) ;;
    *) FAILED=$((FAILED + 1)) ;;
  esac
  [ -n "${RESULTS_TSV:-}" ] && printf '%s\t%s\t%s\t%s\n' "$1" "$2" "$3" "$detail" >> "$RESULTS_TSV"
  echo "[${STEP_TAG:-cloud-test}] $2 $1 ($3 s) $4"
}

# results_table: the results so far as a Markdown table.
results_table() {
  echo "| Step | Result | Time | Detail |"
  echo "| --- | --- | --- | --- |"
  printf '%s\n' "${RESULTS[@]}"
}

# A throwaway HOME/XDG tree per run; Qt offscreen unless EXTRA_ENV says otherwise; no session bus
# unless the host has a user bus ($BUS). EXTRA_ENV adds NAME=value words for one step.
SHELL_ENV="RAVEL_DISABLE_MPRIS=1 RAVEL_DISABLE_HYPRLAND_PIP_IPC=1"
# SANDBOX_DIR=DIR reuses (and keeps) DIR instead, for checks that span two runs.
sandbox_run() { # log-file command...
  local log=$1; shift
  local sb=${SANDBOX_DIR:-}
  [ -n "$sb" ] || sb=$(mktemp -d "${TMPDIR:-/tmp}/ravel-ct-XXXXXX")
  mkdir -p "$sb"/{home,config,data,state,cache,run,tmp}; chmod 700 "$sb/run"
  local bus="disabled:"
  [ -S "${BUS:-}" ] && bus="unix:path=$BUS"
  # shellcheck disable=SC2086 # EXTRA_ENV is a list of NAME=value words
  env -i PATH="$PATH" LANG=C.UTF-8 HOME="$sb/home" XDG_CONFIG_HOME="$sb/config" XDG_DATA_HOME="$sb/data" \
    XDG_STATE_HOME="$sb/state" XDG_CACHE_HOME="$sb/cache" XDG_RUNTIME_DIR="$sb/run" TMPDIR="$sb/tmp" \
    QT_QPA_PLATFORM=offscreen DBUS_SESSION_BUS_ADDRESS="$bus" \
    ${EXTRA_ENV:-} timeout "${STEP_TIMEOUT:-900}" "$@" > "$log" 2>&1
  local rc=$?
  [ -n "${SANDBOX_DIR:-}" ] || rm -rf "$sb"
  return $rc
}

# The failing checks a log names: "N failed: first; second; third".
failed_checks() { # log
  local n
  n=$(grep -c -E '^FAIL' "$1" 2>/dev/null)
  [ "${n:-0}" -gt 0 ] || return 0
  printf '%s failed: %s' "$n" "$(grep -E '^FAIL' "$1" | head -n 3 | sed -E 's/^FAIL:? *//; s/ \(.*//' | cut -c1-60 | paste -sd ';' | sed 's/;/; /g')"
}

# signal_name RC: "SIGSEGV" for 139 and so on; empty unless RC is 128 + a signal.
signal_name() {
  [ "$1" -gt 128 ] && [ "$1" -lt 160 ] || return 0
  local s
  s=$(kill -l $(($1 - 128)) 2>/dev/null) || return 0
  printf 'SIG%s' "${s#SIG}"
}

# classify_failure RC LOG: sets FAIL_STATUS (FAIL or CRASH) and FAIL_WHY for a non-zero exit.
classify_failure() {
  local rc=$1 log=$2 sig
  FAIL_STATUS=FAIL
  FAIL_WHY="exit $rc"
  sig=$(signal_name "$rc")
  if [ "$rc" = 124 ]; then
    FAIL_WHY="timed out"
  elif [ -n "$sig" ]; then
    FAIL_STATUS=CRASH
    FAIL_WHY="exit $rc ($sig)"
    [ "$sig" = SIGILL ] && FAIL_WHY="exit $rc (SIGILL: illegal instruction)"
  elif grep -q -E 'Segmentation fault|Illegal instruction|core dumped|Aborted \(core' "$log" 2>/dev/null; then
    FAIL_STATUS=CRASH
    FAIL_WHY="exit $rc ($(grep -o -m1 -E 'Segmentation fault|Illegal instruction|core dumped|Aborted' "$log"))"
  fi
  # A fatal Qt message says why better than the exit code does.
  local fatal
  fatal=$(grep -m1 -E '^(qt\.[a-z.]+: )?(Failed to create|Could not|QQmlApplicationEngine failed)|qFatal|^FATAL' "$log" 2>/dev/null | cut -c1-80)
  [ -n "$fatal" ] && FAIL_WHY="$FAIL_WHY: $fatal"
  return 0
}

step() { # name log command...
  local name=$1 log=$2; shift 2
  local start=$SECONDS
  "$@"
  local rc=$?
  local secs=$((SECONDS - start))
  if [ $rc = 0 ]; then
    local summary
    summary=$(grep -E '(^|[^A-Za-z])OK([^A-Za-z]|$)|passed' "$log" 2>/dev/null | tail -n 1)
    [ -n "$summary" ] || summary=$(tail -n 1 "$log" 2>/dev/null)
    record "$name" PASS "$secs" "$(printf '%s' "${summary:-exit 0}" | cut -c1-90)"
    return 0
  fi
  classify_failure "$rc" "$log"
  local checks shown
  checks=$(failed_checks "$log")
  shown="logs/$(basename "$log")"
  # LOGS_ROOT (optional): show the log's path relative to it instead of logs/<name>.
  [ -n "${LOGS_ROOT:-}" ] && shown=${log#"$LOGS_ROOT"/}
  record "$name" "$FAIL_STATUS" "$secs" "$FAIL_WHY${checks:+; $checks}; log $shown"
  return $rc
}

# check_user_bus: --verify-lifecycle freezes tabs through the systemd user manager, which it reaches
# over the user's D-Bus session bus. A user manager that was already running when the bus package
# was installed has not started dbus.socket yet; a new login would, so start it the same way.
# Sets BUS; returns non-zero (after explaining) if there is no bus.
check_user_bus() {
  BUS=/run/user/$(id -u)/bus
  if [ ! -S "$BUS" ] && systemctl --user cat dbus.socket >/dev/null 2>&1; then
    systemctl --user start dbus.socket >/dev/null 2>&1 || true
  fi
  [ -S "$BUS" ] && return 0
  echo "[${STEP_TAG:-cloud-test}] FAIL precondition: no user D-Bus session bus at $BUS, so --verify-lifecycle cannot reach systemd."
  echo "[${STEP_TAG:-cloud-test}] fix (Debian/Ubuntu): sudo apt-get install -y dbus-user-session, then log in again"
  echo "[${STEP_TAG:-cloud-test}] (other distros: enable the dbus user socket, e.g. systemctl --user enable --now dbus.socket)"
  return 3
}

# check_swap: --verify-lifecycle 4b (a frozen tab gives memory back) asks the kernel to reclaim a
# frozen tab's memory. Anonymous memory can only go to swap or zram, so without either 4b fails.
check_swap() {
  SWAP_KB=$(awk '/^SwapTotal:/ { print $2 }' /proc/meminfo)
  local swaps
  swaps=$(awk 'NR > 1 { printf "%s%s %d MB", sep, $1, $3 / 1024; sep = ", " }' /proc/swaps)
  if [ "${SWAP_KB:-0}" -gt 0 ]; then
    record "host has swap or zram (lifecycle 4b)" PASS 0 "$swaps"
  else
    record "host has swap or zram (lifecycle 4b)" FAIL 0 \
      "none, so lifecycle 4b will fail. Debian: apt-get install systemd-zram-generator; zram-size = min(ram / 4, 8192)"
  fi
}

# run_cxx_tests TESTS LOGS: every C++ test binary (ravel-*-tests) of the tests-on build.
run_cxx_tests() {
  local tests=$1 logs=$2 t n
  for t in "$tests"/libexec/ravel-tests/ravel-*-tests; do
    [ -x "$t" ] || continue
    n=$(basename "$t")
    step "$n" "$logs/$n.log" sandbox_run "$logs/$n.log" "$t"
  done
}

# shell_gates AGENTS_MD: the `ravel-shell --verify-*` gates AGENTS.md lists (without resume, which
# needs the tests-on shell), one per line, in order.
shell_gates() {
  grep -oE 'ravel-shell --verify-[a-z0-9-]+' "$1" | sed 's/.*--verify-//' | awk '!seen[$0]++' | grep -vx resume
}

# run_shell_gates RAVEL TESTS AGENTS_MD LOGS: the packaged --smoke-test, every offscreen
# `ravel-shell --verify-*` gate in AGENTS.md section 4 (so a new gate is picked up without editing
# this file), and --verify-resume, which plays a fixture video only the tests-on shell embeds.
run_shell_gates() {
  local ravel=$1 tests=$2 agents=$3 logs=$4 g
  STEP_TIMEOUT=300 EXTRA_ENV="$SHELL_ENV RAVEL_NO_SESSION=1" step "ravel-shell --smoke-test" "$logs/smoke-test.log" \
    sandbox_run "$logs/smoke-test.log" "$ravel/bin/ravel-shell" --smoke-test
  local gates
  mapfile -t gates < <(shell_gates "$agents")
  [ "${#gates[@]}" -gt 0 ] || record "--verify-* gates from AGENTS.md" FAIL 0 "no gates found in AGENTS.md"
  for g in "${gates[@]}"; do
    EXTRA_ENV="$SHELL_ENV RAVEL_CLI_BIN=$ravel/bin/ravel" STEP_TIMEOUT=600 step "--verify-$g" "$logs/verify-$g.log" \
      sandbox_run "$logs/verify-$g.log" "$ravel/bin/ravel-shell" "--verify-$g"
  done
  EXTRA_ENV="$SHELL_ENV" STEP_TIMEOUT=600 step "--verify-resume (tests-on shell)" "$logs/verify-resume.log" \
    sandbox_run "$logs/verify-resume.log" "$tests/bin/ravel-shell" --verify-resume
}

# lifecycle_swap_note LOGS: explain a lone lifecycle 4b failure on a host without swap.
lifecycle_swap_note() {
  if [ "${SWAP_KB:-0}" = 0 ] && [ "$(grep -c '^FAIL' "$1/verify-lifecycle.log" 2>/dev/null)" = 1 ] \
     && grep -q '^FAIL 4b\.' "$1/verify-lifecycle.log"; then
    echo "[${STEP_TAG:-cloud-test}] note: this host has no swap or zram, so --verify-lifecycle 4b (a frozen tab gives"
    echo "[${STEP_TAG:-cloud-test}] memory back) has nowhere to reclaim into; that failure is the host, not the build."
  fi
}
