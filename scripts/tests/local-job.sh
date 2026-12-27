#!/usr/bin/env bash
# Checks scripts/local-job.sh: outcomes, bounds, interruption, and that nothing damaged, old or missing
# ever counts as a pass, gets a process signalled, or shows a file that isn't a job's. Offline, a few seconds, in a throwaway folder; it starts only its own small jobs.
#   scripts/tests/local-job.sh
# shellcheck disable=SC2016,SC2059,SC2329 # job commands are quoted for their own shell; checks run through check()
set -uo pipefail

main() {
  local root fails=0 d e out rc pid began text runner waiter flock
  root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
  JOB=$root/scripts/local-job.sh
  T=$(mktemp -d "${TMPDIR:-/tmp}/ravel-local-job-test-XXXXXX") || return 70
  export RAVEL_JOBS_DIR="$T/jobs"
  local own=()
  # end SIGNAL PID: signals only a process that carries this test's own throwaway folder in its environment.
  end() { grep -qz "^RAVEL_JOBS_DIR=$T/jobs$" "/proc/$2/environ" 2>/dev/null && kill "-$1" "$2"; }
  trap 'for pid in "${own[@]}"; do end KILL "$pid"; done; rm -rf "$T"' EXIT

  check() { # NAME CONDITION...
    local name=$1; shift
    if "$@"; then echo "PASS: $name"; else echo "FAIL: $name (rc=$rc out=$out)"; fails=$((fails + 1)); fi
  }
  # look FOLDER [OPTION...]: sets rc, out and the last line of it.
  look() { out=$("$JOB" wait "$@" 2>&1); rc=$?; last=${out##*$'\n'}; }
  ended() { [ "$rc" = "$1" ] && [[ $last == "$2"* ]]; }
  has() { [[ $out == *"$1"* ]]; }
  gone() { local _; for _ in {1..50}; do kill -0 "$1" 2>/dev/null || return 0; sleep 0.1; done; return 1; }
  # number FILE: the process number a job writes there.
  number() { local _; for _ in {1..50}; do [ -s "$1" ] && break; sleep 0.1; done; cat "$1"; }

  # Outcomes
  look "$("$JOB" start -- printf '%s|' 'two words' '$HOME' '*')"
  check "a passing job passes" ended 0 "PASSED (exit code 0)"
  check "its arguments arrive unchanged and its log is shown" has '  | two words|$HOME|*|'
  look "$("$JOB" start -- bash -c 'echo "PASSED (exit code 0): x"; exit 75')"
  check "a failing job fails with its own exit code, whatever its log says" ended 1 "FAILED (exit code 75)"
  look "$("$JOB" start -- no-such-command-here)"
  check "a command that doesn't exist fails" ended 1 "FAILED"
  look "$("$JOB" start -- bash -c 'kill -INT $$; echo survived')"
  check "a job ended by a signal fails, and Ctrl-C works in it" ended 1 "FAILED (exit code 130)"
  look "$("$JOB" start -- bash -c 'for i in {1..90}; do echo "line $i"; done; printf "\033[31mred\n"')" --tail 3
  check "only the last lines are shown, without control characters" [ "$(grep -c '^  | ' <<< "$out")" = 3 ]
  check "(no escape code)" has '  | [31mred'

  # Bounds
  began=$SECONDS
  d=$("$JOB" start -- bash -c 'while [ ! -e "$1" ]; do sleep 0.05; done' _ "$T/go")
  look "$d" --timeout 1
  check "a wait that runs out says the job still runs" ended 3 "STILL RUNNING"
  check "(and ends in time)" [ $((SECONDS - began)) -le 10 ]
  printf 'ravel-local-job 1 %s exit 0\n' "${d##*/}" > "$d/result"
  look "$d" --timeout 0
  check "a result doesn't count while the job still runs" ended 3 "STILL RUNNING"
  began=$SECONDS
  "$JOB" wait "$d" --timeout 60 > "$T/second" & pid=$!
  touch "$T/go"
  look "$d" --timeout 60
  check "a wait ends with the job, not at its limit" ended 0 PASSED
  wait "$pid"; rc=$?
  check "two waits on one job both get the result" [ "$rc" = 0 ]
  check "(and neither waited for the limit)" [ $((SECONDS - began)) -le 20 ]
  look "$("$JOB" start -- bash -c 'sleep 30 & echo $! > "$1"' _ "$T/left")" --timeout 20
  check "something the job left running doesn't hold up the result" ended 0 PASSED
  end TERM "$(cat "$T/left")"

  # Damaged, old and missing results. `kill` is a stand-in here that only notes that it was called (-0
  # signals nothing), and the folder names a live process of this test, as an older or made-up one could.
  sleep 60 & local bystander=$!; own+=("$bystander")
  export T; kill() { if [ "$1" = -0 ]; then builtin kill "$@"; else echo "$*" >> "$T/kills"; fi; }; export -f kill
  d=$("$JOB" start -- true); e=$("$JOB" start -- true)
  echo "$bystander" > "$d/pid"
  look "$d"; look "$e"
  cp "$e/result" "$d/result"; look "$d"
  check "another job's result is refused" ended 4 "NO RESULT"
  local good="ravel-local-job 1 ${d##*/} exit"
  for text in "" "$good 0" "$good\n" "$good 256\n" "$good 00\n" "$good 0\nmore\n" "$good \$(touch $T/ran)\n" \
              "$good 0;touch $T/ran\n" "x$good 0\n" "$good 0\0\n"; do
    printf "$text" > "$d/result"; look "$d"
    check "a damaged result is refused: $(printf %q "$text" | sed "s|$T||g; s|${d##*/}|ID|")" ended 4 "NO RESULT"
  done
  check "nothing in a result file is ever run" [ ! -e "$T/ran" ]
  rm "$d/result"; look "$d"
  check "a missing result is refused" ended 4 "NO RESULT"
  echo SECRET > "$T/secret"; ln -s "$T/secret" "$d/result"; look "$d"
  check "a result that is a link is refused" ended 4 "NO RESULT"

  # Folders that aren't jobs: refused, and nothing in them is shown
  refused() { [ "$rc" = 2 ] && [[ $out != *SECRET* ]]; }
  mkdir "$T/other"; cp "$e/lock" "$e/result" "$T/other"; echo SECRET > "$T/other/log"; look "$T/other"
  check "a folder outside the jobs folder is refused" refused
  cp -r "$e" "$T/jobs/copy"; echo SECRET > "$T/jobs/copy/log"; look "$T/jobs/copy"
  check "a copied job folder is refused" refused
  : > "$T/jobs/copy/lock"; look "$T/jobs/copy"
  check "a folder that start didn't make is refused" refused
  ln -s "$T/other" "$T/jobs/link"; look "$T/jobs/link"
  check "a link to another folder is refused" refused
  rm "$e/log"; ln -s "$T/secret" "$e/log"; look "$e"
  check "a log that is a link is refused" refused
  exec 7< "$d/lock"; flock 7; look "$d" --timeout 0; exec 7<&-
  check "a folder whose lock something else holds is only 'still running'" ended 3 "STILL RUNNING"
  out=$("$JOB" stop "$d" 2>&1); rc=$?
  check "there is no stop" [ "$rc" = 2 ]
  unset -f kill
  check "none of that signalled any process" [ ! -e "$T/kills" ]
  check "(and the process the folder names still runs)" kill -0 "$bystander"
  end TERM "$bystander"

  # Interruption. A job's parent is its runner.
  d=$("$JOB" start -- bash -c 'echo $PPID $$ > "$1"; exec sleep 60' _ "$T/job"); read -r runner pid <<< "$(number "$T/job")"
  own+=("$runner" "$pid"); end KILL "$runner"; look "$d" --timeout 20
  check "a killed runner is noticed at once and is not a pass" ended 4 "NO RESULT"
  end TERM "$pid"
  d=$("$JOB" start -- bash -c 'trap "" TERM; sleep 60 & echo $PPID $! > "$1"; wait; sleep 60' _ "$T/child")
  read -r runner pid <<< "$(number "$T/child")"; own+=("$runner" "$pid")
  for text in TERM KILL; do
    "$JOB" wait "$d" --timeout 60 > /dev/null 2>&1 & waiter=$!; flock=""
    for _ in {1..50}; do flock=$(pgrep -P "$waiter" -x flock) && break; sleep 0.1; done
    end "$text" "$waiter"; wait "$waiter" 2>/dev/null; rc=$?
    check "a wait ended by $text isn't a pass" [ "$rc" -gt 128 ]
    check "(and leaves no process behind)" gone "${flock:-$$}"
  done
  look "$d" --timeout 0
  check "(and the job goes on)" ended 3 "STILL RUNNING"
  end TERM "$runner"; look "$d" --timeout 20
  check "a runner told to end also ends a job that ignores that, and it is not a pass" ended 1 "STOPPED"
  check "(and the job's child process is gone)" gone "$pid"
  look "$("$JOB" start -- timeout 0.2 sleep 30)" --timeout 20
  check "a job with its own limit fails at that limit" ended 1 "FAILED (exit code 124)"

  # Wrong use
  for text in "" "start" "start --" "wait" "wait $T" "wait $T/none" "wait $d --timeout 3601" "wait $d --timeout -1" \
              "wait $d --timeout 1.5" "wait $d --timeout" "wait $d --tail 501" "wait $d $d" "stop $d" "other"; do
    # shellcheck disable=SC2086 # the words are the arguments
    out=$("$JOB" $text 2>&1); rc=$?
    check "refused: local-job.sh ${text//$T/...}" [ "$rc" = 2 ]
  done

  if [ "$fails" = 0 ]; then echo "local-job: all checks passed"; else echo "local-job: $fails failed"; return 1; fi
}

main "$@"; exit
