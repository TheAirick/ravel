# shellcheck shell=bash
# Step bookkeeping for the scripts/cloud-test.sh runner: it is sent to the test machine in front of
# the runner, and scripts/tests/cloud-test-steps.sh checks it with fake gates.
#
# Globals: RESULTS (table rows), FAILED, SKIPPED, RETRIED (counts).

RESULTS=()
FAILED=0
SKIPPED=0
RETRIED=0

# record NAME STATUS SECONDS DETAIL: one table row (PASS, FAIL or SKIP), echoed to the log too.
record() {
  RESULTS+=("$(printf '| %-34s | %-4s | %5ss | %s |' "$1" "$2" "$3" "$(printf '%s' "$4" | tr '|' '/')")")
  case "$2" in
    PASS) ;;
    SKIP) SKIPPED=$((SKIPPED + 1)) ;;
    *) FAILED=$((FAILED + 1)) ;;
  esac
  echo "[cloud-test] $2 $1 ($3 s) $4"
}

# fail_names LOG: the name of every failing check in LOG, one per line, without its detail. Gates
# print either "FAIL name (detail)" / "FAIL: name" or "ravel-shell: verify-x [name] FAIL (detail)".
fail_names() {
  {
    grep -E '^FAIL' "$1" | sed -E 's/^FAIL:? *//; s/ \(.*//'
    sed -n -E 's/^ravel-shell: verify-[a-z0-9-]+ \[([^]]*)\] FAIL.*/\1/p' "$1"
  } 2>/dev/null
}

# failed_checks LOG: "N failed: first; second; third" (nothing if no check failed).
failed_checks() {
  local names n
  names=$(fail_names "$1")
  [ -n "$names" ] || return 0
  n=$(printf '%s\n' "$names" | grep -c '')
  printf '%s failed: %s' "$n" "$(printf '%s\n' "$names" | head -n 3 | cut -c1-60 | paste -sd ';' | sed 's/;/; /g')"
}

# A timing check is one whose *name* says it measures time (a latency budget): other users' builds
# on a shared VM can push it over its limit. Only the name counts, never the detail, because many
# checks print timings in their detail (lifecycle 1.kernel-cgroup-freeze prints cpuTicksDelta320ms).
TIMING_RE='latency|p95|median|[0-9]ms([^a-z]|$)'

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

# fresh_mtimes DIR: set the mtime of everything under DIR (symlinks themselves, not their targets)
# to now. The runner calls it under run.lock, so its sources are newer than every earlier run's
# build in the shared cargo target, even one that kept building after this run sent its source.
fresh_mtimes() {
  find "$1" -exec touch -h {} +
}

# newer_than DIR FILE: true if anything under DIR is newer than FILE. Right after fresh_mtimes,
# a file in the shared cargo target newer than the sources means the clock went back (an NTP step).
newer_than() {
  [ -n "$(find "$1" -newer "$2" -print -quit 2>/dev/null)" ]
}

# step NAME LOG COMMAND...: run one step and record it. With RETRY_TIMING=1, a step that exits 1 (a
# gate's normal "checks failed" exit) with only timing checks failing runs once more. A crash, a
# SIGILL or a timeout is never retried. A retried step's row says so: the first run's exit code,
# failing checks and load, and its log, kept as <log>.first.log.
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
    echo "[cloud-test] $name: only timing checks failed ($retried); running it again"
    RETRIED=$((RETRIED + 1))
    "$@"
    rc=$?
  fi
  local secs=$((SECONDS - start))
  if [ "$rc" = 0 ]; then
    local summary
    summary=$(grep -E '(^|[^A-Za-z])OK([^A-Za-z]|$)|passed' "$log" 2>/dev/null | tail -n 1)
    [ -n "$summary" ] || summary=$(tail -n 1 "$log" 2>/dev/null)
    summary=$(printf '%s' "${summary:-exit 0}" | cut -c1-90)
    record "$name" PASS "$secs" "$summary${retried:+ ($retried)}"
  else
    local why="exit $rc"
    [ "$rc" = 132 ] && why="exit 132 (SIGILL: illegal instruction)"
    [ "$rc" = 124 ] && why="timed out"
    local checks
    checks=$(failed_checks "$log")
    record "$name" FAIL "$secs" "$why${checks:+; $checks}; log logs/$(basename "$log")${retried:+ ($retried)}"
  fi
}

# clean_workspace_crates: cargo clean -p for every package of the workspace in the current directory
# (inside its dev shell), leaving registry dependencies cached. Prints "cargo clean -p: N crate(s)".
clean_workspace_crates() {
  local names n=0 p
  # --no-deps lists only workspace packages; each package object starts "name":...,"version".
  names=$(cargo metadata --no-deps --format-version 1 | grep -o '"name":"[^"]*","version"' | cut -d'"' -f4) || return 1
  [ -n "$names" ] || { echo "cargo clean -p: no workspace crates found" >&2; return 1; }
  for p in $names; do
    cargo clean -p "$p" || return 1
    n=$((n + 1))
  done
  echo "cargo clean -p: $n workspace crate(s)"
}
