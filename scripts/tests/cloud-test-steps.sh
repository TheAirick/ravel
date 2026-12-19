#!/usr/bin/env bash
# Checks the test-step bookkeeping (scripts/lib/test-steps.sh) with fake gates: which
# failures get the one timing retry, and what the table row then says. With cargo on PATH it also
# replays the stale-cargo race against a real cargo. Runs anywhere, in seconds:
#   scripts/tests/cloud-test-steps.sh
set -uo pipefail

main() {
  local here
  here=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
  # shellcheck source=scripts/lib/test-steps.sh
  . "$here/lib/test-steps.sh"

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
    if [[ "$row" =~ \|\ $status\ +\| ]] && [ "$got_runs" = "$runs" ] && { [ -z "$pattern" ] || printf '%s' "$row" | grep -q -E "$pattern"; }; then
      echo "PASS: $case -> $status after $runs run(s)"
    else
      echo "FAIL: $case: want $status after $runs run(s) matching /$pattern/; got $got_runs run(s): $row"
      failures=$((failures + 1))
    fi
  }

  local lat='FAIL 3b.socket-latency (median=4.100ms p95=12.800ms samples=20 (limit 10ms))'
  local ok='ravel-shell: verify-palette OK (6/6 checks passed, median=1.2ms, p95=5.2ms)'
  local mot='FAIL budget sidebar-dock [200 tabs, bounce=subtle] (110 frames x 5 runs, 44 animating: p50 1.503 ms, p95 2.118 ms over animating frames; max 2.626 ms over all (limits p95 2.0, max 4.0))'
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
    # The gate's own failure count must match the FAIL lines found: a second failure printed in a
    # form fail_names can't read (here an indented line) is never hidden behind a timing one.
    [count-mismatch]="1|$lat\n  FAIL 2.theme (indented)\nravel-shell: verify-palette FAILED (2 check(s) failed);;0|$ok"
    [count-match]="1|$lat\nravel-shell: verify-palette FAILED (1 check(s) failed);;0|$ok"
    [count-match-steps]="1|ravel-shell: verify-sleep-ui [8.hover-latency-under-2ms] FAIL (p95=3ms)\nravel-shell: verify-sleep-ui FAILED (1 step(s));;0|ravel-shell: verify-sleep-ui OK (all steps passed)"
    # --verify-motion's frame budgets are timing checks (RAV-59: its 200-tab budget sits close to
    # its limit on the builder): retried once. A slowdown that fails twice still fails, and its
    # animation-curve checks are correctness checks, never retried.
    [motion-budget-flaky]="1|$mot\nverify-motion: 1 check(s) failed;;0|verify-motion: all checks passed"
    [motion-budget-twice]="1|$mot\nverify-motion: 1 check(s) failed;;1|$mot\nverify-motion: 1 check(s) failed"
    [motion-curve]="1|FAIL curve sidebar-dock collapse.canvasX [bounce=subtle] (22 frames, max error 9.1 px (limit 6.04))\nverify-motion: 1 check(s) failed;;0|verify-motion: all checks passed"
    [motion-curve-and-budget]="1|$mot\nFAIL curve toast enter.y [bounce=none] (max error 9.1 px)\nverify-motion: 2 check(s) failed;;0|verify-motion: all checks passed"
    # Without RETRY_TIMING (test binaries, smoke test): never retried.
    [no-retry-env]="1|$lat;;0|$ok"
  )

  local c
  for c in flaky-latency slow-twice real-failure mixed timing-in-detail old-compound crash timeout sigill \
           no-fail-lines bracket-format bracket-real count-mismatch count-match count-match-steps \
           motion-budget-flaky motion-budget-twice motion-curve motion-curve-and-budget; do
    RETRY_TIMING=1 step "--verify-$c" "$dir/verify-$c.log" fake_gate "$dir/verify-$c.log" "$c" > /dev/null
  done
  step "--verify-no-retry-env" "$dir/verify-no-retry-env.log" fake_gate "$dir/verify-no-retry-env.log" no-retry-env > /dev/null

  expect flaky-latency    PASS 2 'retried once: first run exit 1, 1 failed: 3b\.socket-latency at load [0-9.]+; first log logs/verify-flaky-latency\.first\.log'
  expect slow-twice       FAIL 2 '1 failed: 3b\.socket-latency.*\(retried once: first run exit 1'
  expect real-failure     FAIL 1 '1 failed: 3\.socket-exec; log'
  expect mixed            FAIL 1 '2 failed: 2\.theme; 3b\.socket-latency; log'
  expect timing-in-detail FAIL 1 '1 failed: 1\.kernel-cgroup-freeze; log'
  expect old-compound     FAIL 1 '1 failed: 3\.socket-exec; log'
  expect crash            CRASH 1 '^\| --verify-crash .*exit 139 \(SIGSEGV\); 1 failed'
  expect timeout          FAIL 1 'timed out; 1 failed'
  expect sigill           CRASH 1 'exit 132 \(SIGILL: illegal instruction\); 1 failed'
  expect no-fail-lines    FAIL 1 'exit 1; log'
  expect bracket-format   PASS 2 'retried once: first run exit 1, 1 failed: 7\.hover-latency'
  expect bracket-real     FAIL 1 '1 failed: 2\.sandbox; log'
  expect no-retry-env     FAIL 1 '1 failed: 3b\.socket-latency; log'
  expect count-mismatch   FAIL 1 '1 failed: 3b\.socket-latency; log'
  expect count-match      PASS 2 'retried once: first run exit 1, 1 failed: 3b\.socket-latency'
  expect count-match-steps PASS 2 'retried once: first run exit 1, 1 failed: 8\.hover-latency-under-2ms'
  expect motion-budget-flaky PASS 2 'retried once: first run exit 1, 1 failed: budget sidebar-dock \[200 tabs, bounce=subtle\]'
  expect motion-budget-twice FAIL 2 '1 failed: budget sidebar-dock.*\(retried once: first run exit 1'
  expect motion-curve     FAIL 1 '1 failed: curve sidebar-dock collapse\.canvasX \[bounce=subtle\]; log'
  expect motion-curve-and-budget FAIL 1 '2 failed: budget sidebar-dock'
  if [ -f "$dir/verify-flaky-latency.first.log" ] && grep -q '^FAIL 3b' "$dir/verify-flaky-latency.first.log"; then
    echo "PASS: the first run's log is kept as .first.log"
  else
    echo "FAIL: the first run's log was not kept"; failures=$((failures + 1))
  fi
  if [ "$RETRIED" = 7 ]; then
    echo "PASS: 7 steps counted as retried"
  else
    echo "FAIL: RETRIED=$RETRIED, want 7"; failures=$((failures + 1))
  fi

  # sandbox_run_private_dbus: isolates the test command on a throwaway bus and cleans it up.
  if command -v dbus-run-session > /dev/null; then
    local pbus_addr pbus_dir
    if BUS="/nonexistent/host-bus" DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent/host-bus" \
       sandbox_run_private_dbus "$dir/pbus.log" sh -c 'printf "%s\n" "$DBUS_SESSION_BUS_ADDRESS"'; then
      pbus_addr=$(cat "$dir/pbus.log")
      pbus_dir=$(printf '%s' "$pbus_addr" | sed -n -E 's|^unix:path=(/tmp/ravel-dbus-[^/]+)/bus.*|\1|p')
      if [ -n "$pbus_dir" ] && ! printf '%s' "$pbus_addr" | grep -q '/nonexistent/host-bus' && [ ! -e "$pbus_dir" ]; then
        echo "PASS: sandbox_run_private_dbus uses isolated /tmp bus and cleans up"
      else
        echo "FAIL: sandbox_run_private_dbus addr='$pbus_addr' dir='$pbus_dir' exists=$([ -e "$pbus_dir" ] && echo yes || echo no)"
        failures=$((failures + 1))
      fi
    else
      echo "FAIL: sandbox_run_private_dbus exited non-zero: $(cat "$dir/pbus.log")"
      failures=$((failures + 1))
    fi
  else
    echo "SKIP: sandbox_run_private_dbus: no dbus-run-session on PATH"
  fi

  # newer_than: the runner's check for a clock that went back.
  mkdir -p "$dir/target"
  touch -d '1 hour ago' "$dir/target/old"
  touch "$dir/sources" # after the target directory last changed, as fresh_mtimes runs after builds
  if ! newer_than "$dir/target" "$dir/sources"; then
    echo "PASS: newer_than: a target older than the sources is kept"
  else
    echo "FAIL: newer_than: an older target was reported as newer"; failures=$((failures + 1))
  fi
  touch -d '1 hour' "$dir/target/future"
  if newer_than "$dir/target" "$dir/sources"; then
    echo "PASS: newer_than: a target file newer than the sources is found"
  else
    echo "FAIL: newer_than: a newer target file was missed"; failures=$((failures + 1))
  fi

  # The stale cargo build: run A outlived its local script and is still building in the shared
  # cargo target when run B sends its source. A's build then ends after B's files were written,
  # so B's sources look older than A's build and cargo reuses A's test binary. fresh_mtimes, which
  # the runner calls once it holds run.lock (after A ended), makes cargo rebuild. Needs cargo: the
  # cloud runner runs this script inside nix develop.
  local race="race skipped: no cargo"
  if command -v cargo > /dev/null; then
    race="race reproduced and fixed, cargo $(cargo --version 2>/dev/null | cut -d' ' -f2)"
    race_tree() { # DIR VALUE: a crate whose one test asserts VALUE == 2
      mkdir -p "$1/src"
      printf '[package]\nname = "ct_race_probe"\nversion = "0.1.0"\nedition = "2021"\n\n[workspace]\n' > "$1/Cargo.toml"
      printf '#[test]\nfn probe() { assert_eq!(%s, 2); }\n' "$2" > "$1/src/lib.rs"
    }
    race_test() { # DIR LOG: cargo test in DIR against the shared target
      (cd "$1" && CARGO_TARGET_DIR="$dir/race-target" cargo test --offline) > "$2" 2>&1
    }
    race_tree "$dir/race-a" 2
    race_tree "$dir/race-b-plain" 3
    race_tree "$dir/race-b-fresh" 3
    # Run B's source arrived before run A's build finished.
    find "$dir/race-b-plain" "$dir/race-b-fresh" -exec touch -h -d '1 minute ago' {} +
    if race_test "$dir/race-a" "$dir/race-a.log"; then
      echo "PASS: race: run A builds and passes"
    else
      echo "FAIL: race: run A did not pass (log below)"; sed 's/^/  /' "$dir/race-a.log"; failures=$((failures + 1))
    fi
    # Control: without fresh_mtimes, B's failing test is never compiled, so the race is real.
    if race_test "$dir/race-b-plain" "$dir/race-b-plain.log" && ! grep -q 'Compiling ct_race_probe' "$dir/race-b-plain.log"; then
      echo "PASS: race control: without fresh_mtimes cargo reuses run A's build (the bug)"
    else
      echo "FAIL: race control: cargo rebuilt run B without fresh_mtimes, so this test no longer shows the race"
      race="race control did not reproduce"
      sed 's/^/  /' "$dir/race-b-plain.log"; failures=$((failures + 1))
    fi
    fresh_mtimes "$dir/race-b-fresh"
    if ! race_test "$dir/race-b-fresh" "$dir/race-b-fresh.log" && grep -q 'Compiling ct_race_probe' "$dir/race-b-fresh.log" \
       && grep -q 'assertion' "$dir/race-b-fresh.log"; then
      echo "PASS: race: with fresh_mtimes cargo rebuilds run B and its failing test fails"
    else
      race="race NOT fixed"
      echo "FAIL: race: with fresh_mtimes cargo still reused run A's build"; sed 's/^/  /' "$dir/race-b-fresh.log"; failures=$((failures + 1))
    fi
    # clean_workspace_crates (run before cargo test): finds the workspace crate and removes its build.
    if (cd "$dir/race-a" && CARGO_TARGET_DIR="$dir/race-target" clean_workspace_crates) > "$dir/clean.log" 2>&1 \
       && grep -q '^cargo clean -p: 1 workspace crate(s)' "$dir/clean.log" && race_test "$dir/race-a" "$dir/race-a2.log" \
       && grep -q 'Compiling ct_race_probe' "$dir/race-a2.log"; then
      echo "PASS: clean_workspace_crates: cleans the one workspace crate, which then rebuilds"
    else
      echo "FAIL: clean_workspace_crates"; sed 's/^/  /' "$dir/clean.log" "$dir/race-a2.log" 2>/dev/null; failures=$((failures + 1))
    fi
  else
    echo "SKIP: race: no cargo on PATH (the cloud runner runs this inside nix develop)"
  fi

  if [ "$failures" = 0 ]; then
    echo "cloud-test-steps: all checks passed ($race)"
  else
    echo "cloud-test-steps: $failures check(s) failed ($race)"
    return 1
  fi
}

main "$@"; exit $?
