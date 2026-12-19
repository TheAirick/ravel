# shellcheck shell=bash
# The test steps of a full Ravel test pass, shared by scripts/cloud-test.sh and the hardware matrix
# (scripts/matrix/). Both send this file to the test machine and run it there; it needs only bash,
# coreutils and util-linux there (no Nix, no repository checkout), except clean_workspace_crates,
# which cloud-test runs inside the dev shell (cargo, jq). scripts/tests/cloud-test-steps.sh checks
# the retry rules with fake gates and the stale-cargo race with a real cargo.
#
# State: RESULTS (table lines), FAILED, SKIPPED and RETRIED (counts). With RESULTS_TSV set, every
# result is also appended to that file as "name<TAB>status<TAB>seconds<TAB>detail".
# Statuses: PASS, FAIL, SKIP and CRASH (the step died on a signal, e.g. SIGILL or SIGSEGV), and in
# the Ladybird smoke KNOWN-BUG (a case that tracks an open upstream bug: reported, never counted).

RESULTS=()
FAILED=0
SKIPPED=0
RETRIED=0

record() { # name status seconds detail
  local detail
  detail=$(printf '%s' "$4" | tr '|\t\n' '/  ')
  RESULTS+=("$(printf '| %-34s | %-5s | %5ss | %s |' "$1" "$2" "$3" "$detail")")
  case "$2" in
    PASS|KNOWN-BUG) ;;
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

# sandbox_run_private_dbus LOG COMMAND...: like sandbox_run, but runs COMMAND on a throwaway
# private session D-Bus (short /tmp socket path) instead of the host bus, for checks such as
# --verify-media-mpris that register well-known bus names. Set DBUS_RUN_SESSION to override lookup.
sandbox_run_private_dbus() { # log-file command...
  local log=$1; shift
  local drs=${DBUS_RUN_SESSION:-$(command -v dbus-run-session 2>/dev/null || true)}
  if [ -z "$drs" ]; then
    echo "sandbox_run_private_dbus: dbus-run-session not found" > "$log"
    return 127
  fi
  local sb=${SANDBOX_DIR:-}
  [ -n "$sb" ] || sb=$(mktemp -d "${TMPDIR:-/tmp}/ravel-ct-XXXXXX")
  mkdir -p "$sb"/{home,config,data,state,cache,run,tmp}; chmod 700 "$sb/run"
  local dbus_dir
  dbus_dir=$(mktemp -d /tmp/ravel-dbus-XXXXXX)
  chmod 700 "$dbus_dir"
  cat > "$dbus_dir/bus.conf" <<EOF
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:path=$dbus_dir/bus</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
EOF
  local dd_args=()
  local sibling_dd
  sibling_dd="$(dirname "$drs")/dbus-daemon"
  [ -x "$sibling_dd" ] && dd_args=("--dbus-daemon=$sibling_dd")
  # shellcheck disable=SC2086 # EXTRA_ENV is a list of NAME=value words
  env -i PATH="$PATH" LANG=C.UTF-8 HOME="$sb/home" XDG_CONFIG_HOME="$sb/config" XDG_DATA_HOME="$sb/data" \
    XDG_STATE_HOME="$sb/state" XDG_CACHE_HOME="$sb/cache" XDG_RUNTIME_DIR="$sb/run" TMPDIR="$sb/tmp" \
    QT_QPA_PLATFORM=offscreen DBUS_SESSION_BUS_ADDRESS="disabled:" \
    ${EXTRA_ENV:-} timeout "${STEP_TIMEOUT:-900}" \
    "$drs" "${dd_args[@]}" --config-file="$dbus_dir/bus.conf" -- "$@" > "$log" 2>&1
  local rc=$?
  rm -rf "$dbus_dir"
  [ -n "${SANDBOX_DIR:-}" ] || rm -rf "$sb"
  return $rc
}

# fail_names LOG: the name of every failing check in LOG, one per line, without its detail. Gates
# print either "FAIL name (detail)" / "FAIL: name" or "ravel-shell: verify-x [name] FAIL (detail)".
fail_names() {
  {
    grep -E '^FAIL' "$1" | sed -E 's/^FAIL:? *//; s/ \(.*//'
    sed -n -E 's/^ravel-shell: verify-[a-z0-9-]+ \[([^]]*)\] FAIL.*/\1/p' "$1"
  } 2>/dev/null
}

# The failing checks a log names: "N failed: first; second; third" (nothing if none).
failed_checks() { # log
  local names n
  names=$(fail_names "$1")
  [ -n "$names" ] || return 0
  n=$(printf '%s\n' "$names" | grep -c '')
  printf '%s failed: %s' "$n" "$(printf '%s\n' "$names" | head -n 3 | cut -c1-60 | paste -sd ';' | sed 's/;/; /g')"
}

# A timing check is one whose *name* says it measures time (a latency budget): other users' builds
# on a shared VM can push it over its limit. Only the name counts, never the detail, because many
# checks print timings in their detail (lifecycle 1.kernel-cgroup-freeze prints cpuTicksDelta320ms).
# `budget ...` is --verify-motion's frame-time budget per scenario (p95 and max frame time; its
# animation-curve checks are named `curve ...` and are never retried).
TIMING_RE='latency|p95|median|[0-9]ms([^a-z]|$)|^budget '

# gate_failure_count LOG: how many checks the gate itself says failed ("ravel-shell: verify-x FAILED
# (N check(s) failed)", or "(N step(s))" for sleep-ui); nothing if it prints no such line.
gate_failure_count() {
  sed -n -E 's/^ravel-shell: verify-[a-z0-9-]+ FAILED \(([0-9]+) (check|step).*/\1/p' "$1" 2>/dev/null | tail -n 1
}

# timing_only LOG: true if at least one check failed and every failing check is a timing check. When
# the gate prints its own failure count, it must equal the number of FAIL lines found, so a failure
# printed in a form fail_names can't read never hides behind a timing one.
timing_only() {
  local names count
  names=$(fail_names "$1")
  [ -n "$names" ] || return 1
  count=$(gate_failure_count "$1")
  [ -z "$count" ] || [ "$count" = "$(printf '%s\n' "$names" | grep -c '')" ] || return 1
  ! printf '%s\n' "$names" | grep -q -v -E "$TIMING_RE"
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

# step NAME LOG COMMAND...: run one step and record it; returns its exit code. With RETRY_TIMING=1,
# a step that exits 1 (a gate's normal "checks failed" exit) with only timing checks failing runs
# once more. A crash, a SIGILL or a timeout is never retried. A retried step's row says so: the first
# run's exit code, failing checks and load, and its log, kept as <log>.first.log.
step() {
  local name=$1 log=$2; shift 2
  local start=$SECONDS
  "$@"
  local rc=$?
  local retried=""
  if [ "$rc" = 1 ] && [ "${RETRY_TIMING:-0}" = 1 ] && timing_only "$log"; then
    local first="${log%.log}.first.log"
    retried="retried once: first run exit 1, $(failed_checks "$log") at load $(cut -d' ' -f1 /proc/loadavg); first log logs/$(basename "$first")"
    mv "$log" "$first"
    echo "[${STEP_TAG:-cloud-test}] $name: only timing checks failed ($retried); running it again"
    RETRIED=$((RETRIED + 1))
    "$@"
    rc=$?
  fi
  local secs=$((SECONDS - start))
  if [ $rc = 0 ]; then
    local summary
    summary=$(grep -E '(^|[^A-Za-z])OK([^A-Za-z]|$)|passed' "$log" 2>/dev/null | tail -n 1)
    [ -n "$summary" ] || summary=$(tail -n 1 "$log" 2>/dev/null)
    record "$name" PASS "$secs" "$(printf '%s' "${summary:-exit 0}" | cut -c1-90)${retried:+ ($retried)}"
    return 0
  fi
  classify_failure "$rc" "$log"
  local checks shown
  checks=$(failed_checks "$log")
  shown="logs/$(basename "$log")"
  # LOGS_ROOT (optional): show the log's path relative to it instead of logs/<name>.
  [ -n "${LOGS_ROOT:-}" ] && shown=${log#"$LOGS_ROOT"/}
  record "$name" "$FAIL_STATUS" "$secs" "$FAIL_WHY${checks:+; $checks}; log $shown${retried:+ ($retried)}"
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
# `ravel-shell --verify-*` gate in AGENTS_MD (so a new gate is picked up without editing this file),
# and --verify-resume, which plays a fixture video only the tests-on shell embeds. With
# GATE_RETRY_TIMING=1 (cloud-test, on a shared VM) a gate failing only timing checks runs once more.
run_shell_gates() {
  local ravel=$1 tests=$2 agents=$3 logs=$4 g
  STEP_TIMEOUT=300 EXTRA_ENV="$SHELL_ENV RAVEL_NO_SESSION=1" step "ravel-shell --smoke-test" "$logs/smoke-test.log" \
    sandbox_run "$logs/smoke-test.log" "$ravel/bin/ravel-shell" --smoke-test
  local gates
  mapfile -t gates < <(shell_gates "$agents")
  [ "${#gates[@]}" -gt 0 ] || record "--verify-* gates from AGENTS.md" FAIL 0 "no gates found in AGENTS.md"
  for g in "${gates[@]}"; do
    RETRY_TIMING=${GATE_RETRY_TIMING:-0} EXTRA_ENV="$SHELL_ENV RAVEL_CLI_BIN=$ravel/bin/ravel" STEP_TIMEOUT=600 \
      step "--verify-$g" "$logs/verify-$g.log" \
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

# fresh_mtimes DIR: set the mtime of everything under DIR (symlinks themselves, not their targets)
# to now. cloud-test calls it under run.lock, so its sources are newer than every earlier run's
# build in the shared cargo target, even one that kept building after this run sent its source.
fresh_mtimes() {
  find "$1" -exec touch -h {} +
}

# newer_than DIR FILE: true if anything under DIR is newer than FILE. Right after fresh_mtimes,
# a file in the shared cargo target newer than the sources means a clock step or a stray cargo.
newer_than() {
  [ -n "$(find "$1" -newer "$2" -print -quit 2>/dev/null)" ]
}

# clean_workspace_crates: cargo clean -p for every package of the workspace in the current directory
# (inside its dev shell: cargo and jq), leaving registry dependencies cached. Prints
# "cargo clean -p: N workspace crate(s)".
clean_workspace_crates() {
  local names n=0 p
  names=$(cargo metadata --no-deps --format-version 1 | jq -r '.packages[].name') || return 1
  [ -n "$names" ] || { echo "cargo clean -p: no workspace crates found" >&2; return 1; }
  for p in $names; do
    cargo clean -p "$p" || return 1
    n=$((n + 1))
  done
  echo "cargo clean -p: $n workspace crate(s)"
}
