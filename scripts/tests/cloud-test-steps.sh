#!/usr/bin/env bash
# Checks the cloud-test step bookkeeping (scripts/lib/cloud-test-steps.sh) with fake gates: which
# failures get the one timing retry, and what the table row then says. Runs anywhere, in seconds:
#   scripts/tests/cloud-test-steps.sh
set -uo pipefail

main() {
  local here
  here=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
  # shellcheck source=scripts/lib/cloud-test-steps.sh
  . "$here/lib/cloud-test-steps.sh"

  local dir
  dir=$(mktemp -d)
  trap 'rm -rf "$dir"' RETURN
  local failures=0

  # fake_gate LOG CASE: one run of a fake gate. Each case lists what run 1, run 2, ... print and
  # exit with, as "exit-code|log text" entries separated by ";;".
  fake_gate() {
    local log=$1 case=$2 n
    n=$(( $(cat "$dir/$case.runs" 2>/dev/null || echo 0) + 1 ))
    echo "$n" > "$dir/$case.runs"
    local spec=${CASES[$case]} entry
    entry=$(printf '%s' "$spec" | awk -v n="$n" 'BEGIN { RS = ";;" } NR == n { print; exit }')
    [ -n "$entry" ] || entry=$(printf '%s' "$spec" | awk 'BEGIN { RS = ";;" } { last = $0 } END { print last }')
    printf '%b\n' "${entry#*|}" > "$log"
    return "${entry%%|*}"
  }

  # expect CASE STATUS RUNS PATTERN: the row for CASE has STATUS, the gate ran RUNS times, and the
  # row matches PATTERN (an extended regex; "" for any).
  expect() {
    local case=$1 status=$2 runs=$3 pattern=$4 row got_runs
    row=$(printf '%s\n' "${RESULTS[@]}" | grep -F "| --verify-$case " | tail -n 1)
    got_runs=$(cat "$dir/$case.runs" 2>/dev/null || echo 0)
    if [[ "$row" == *"| $status |"* ]] && [ "$got_runs" = "$runs" ] && { [ -z "$pattern" ] || printf '%s' "$row" | grep -q -E "$pattern"; }; then
      echo "PASS: $case -> $status after $runs run(s)"
    else
      echo "FAIL: $case: want $status after $runs run(s) matching /$pattern/; got $got_runs run(s): $row"
      failures=$((failures + 1))
    fi
  }

  local lat='FAIL 3b.socket-latency (median=4.100ms p95=12.800ms samples=20 (limit 10ms))'
  local ok='ravel-shell: verify-palette OK (6/6 checks passed, median=1.2ms, p95=5.2ms)'
  declare -A CASES=(
    # A timing check fails, then passes: PASS, with the first run's exit, checks, load and log.
    [flaky-latency]="1|$lat;;0|$ok"
    # The same timing check fails twice: FAIL, and the row says it was retried.
    [slow-twice]="1|$lat;;1|$lat"
    # A non-timing check fails: no retry.
    [real-failure]="1|FAIL 3.socket-exec (perms=bad themeChanged=true spaceSwitched=true err=none)"
    # Timing and non-timing checks fail together: no retry.
    [mixed]="1|FAIL 2.theme (themeChanged=false)\n$lat"
    # A non-timing check whose detail prints a timing (must-fix 1): no retry.
    [timing-in-detail]="1|FAIL 1.kernel-cgroup-freeze (backend=systemd eventsFrozen=0 cpuTicksDelta320ms=14);;0|ok"
    # A permission failure whose detail also prints timings (palette 3 printed median/p95 before
    # it was split into 3 and 3b): no retry, so a security failure can't turn into a PASS.
    [old-compound]="1|FAIL 3.socket-exec (perms=bad median=4.1ms p95=12.8ms);;0|ok"
    # A crash, a timeout or a SIGILL after a timing FAIL line is never retried (must-fix 2).
    [crash]="139|$lat;;0|$ok"
    [timeout]="124|$lat;;0|$ok"
    [sigill]="132|$lat;;0|$ok"
    # A gate with no FAIL lines at all that exits 1: no retry.
    [no-fail-lines]="1|something went wrong;;0|$ok"
    # The other log format names its checks, and a timing check there is retried too.
    [bracket-format]="1|ravel-shell: verify-x [7.hover-latency] FAIL (p95=3ms);;0|ravel-shell: verify-x OK (7/7 checks passed)"
    [bracket-real]="1|ravel-shell: verify-x [2.sandbox] FAIL (cookie gone)"
    # Without RETRY_TIMING (test binaries, smoke test): never retried.
    [no-retry-env]="1|$lat;;0|$ok"
  )

  local c
  for c in flaky-latency slow-twice real-failure mixed timing-in-detail old-compound crash timeout sigill \
           no-fail-lines bracket-format bracket-real; do
    RETRY_TIMING=1 step "--verify-$c" "$dir/verify-$c.log" fake_gate "$dir/verify-$c.log" "$c" > /dev/null
  done
  step "--verify-no-retry-env" "$dir/verify-no-retry-env.log" fake_gate "$dir/verify-no-retry-env.log" no-retry-env > /dev/null

  expect flaky-latency    PASS 2 'retried once: first run exit 1, 1 failed: 3b\.socket-latency at load [0-9.]+; first log logs/verify-flaky-latency\.first\.log'
  expect slow-twice       FAIL 2 '1 failed: 3b\.socket-latency.*\(retried once: first run exit 1'
  expect real-failure     FAIL 1 '1 failed: 3\.socket-exec; log'
  expect mixed            FAIL 1 '2 failed: 2\.theme; 3b\.socket-latency; log'
  expect timing-in-detail FAIL 1 '1 failed: 1\.kernel-cgroup-freeze; log'
  expect old-compound     FAIL 1 '1 failed: 3\.socket-exec; log'
  expect crash            FAIL 1 '^\| --verify-crash .*exit 139; 1 failed'
  expect timeout          FAIL 1 'timed out; 1 failed'
  expect sigill           FAIL 1 'SIGILL'
  expect no-fail-lines    FAIL 1 'exit 1; log'
  expect bracket-format   PASS 2 'retried once: first run exit 1, 1 failed: 7\.hover-latency'
  expect bracket-real     FAIL 1 '1 failed: 2\.sandbox; log'
  expect no-retry-env     FAIL 1 '1 failed: 3b\.socket-latency; log'
  if [ -f "$dir/verify-flaky-latency.first.log" ] && grep -q '^FAIL 3b' "$dir/verify-flaky-latency.first.log"; then
    echo "PASS: the first run's log is kept as .first.log"
  else
    echo "FAIL: the first run's log was not kept"; failures=$((failures + 1))
  fi
  if [ "$RETRIED" = 3 ]; then
    echo "PASS: 3 steps counted as retried"
  else
    echo "FAIL: RETRIED=$RETRIED, want 3"; failures=$((failures + 1))
  fi

  if [ "$failures" = 0 ]; then
    echo "cloud-test-steps: all checks passed"
  else
    echo "cloud-test-steps: $failures check(s) failed"
    return 1
  fi
}

main "$@"; exit $?
