#!/usr/bin/env bash
# Runs a long local command apart from the terminal that started it, and tells you the moment it ends.
# Use it instead of "sleep 120; tail log". AGENTS.md section 7 says when, and when your own tool is better.
#
#   scripts/local-job.sh start [--] COMMAND [ARG...]   prints the job's folder (its log and result go there)
#   scripts/local-job.sh wait FOLDER [--timeout SECONDS] [--tail LINES]
#
# `wait` returns as soon as the job ends, or after --timeout (default 110, at most 3600; 0 only looks).
# It prints the end of the log (default 20 lines, at most 500), then one line with the outcome:
#   0  the job passed (exit code 0)
#   1  the job failed, or was stopped; the line has its exit code
#   2  wrong arguments, or not a job folder
#   3  still running: call wait again
#   4  the job is gone without a result that can be trusted (killed, PC restarted, damaged file)
#
# A job ends by itself; there is no command to stop one. Give it a limit of its own when it may hang:
#   scripts/local-job.sh start -- timeout 30m COMMAND
# Nothing here ever signals a process because of what a file says: `wait` only ends its own helper, and a
# runner that is told to end (shutdown, say) ends only the job it started itself.
#
# How: a small runner holds a lock on FOLDER/lock for as long as the job runs, and `wait` sleeps in the
# kernel on that lock: no polling, no process numbers to mix up, and a runner that is killed lets go too.
# The result is written whole, names its job, and counts only once the lock is free.
# Folders are made in ~/.cache/ravel/local-jobs (RAVEL_JOBS_DIR) and never removed by this script. `wait`
# refuses every other folder, and shows nothing of it.
set -uo pipefail

MARK="ravel-local-job 1"

say() { echo "local-job: $*" >&2; }
# jobs_dir: the folder the job folders are in.
jobs_dir() { echo "${RAVEL_JOBS_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/ravel/local-jobs}"; }
usage() { say "$1"; sed -n '5,6s/^# *//p' "$SELF" >&2; exit 2; }

start() {
  [ "${1:-}" != -- ] || shift
  [ $# -gt 0 ] || usage "start needs a command"
  local base dir
  base=$(jobs_dir)
  { mkdir -p "$base" && base=$(cd "$base" && pwd -P) && dir=$(mktemp -d "$base/$(date +%Y%m%d-%H%M%S)-XXXXXX") \
    && : > "$dir/log" && exec 9> "$dir/lock" && flock -n 9 && echo "$MARK ${dir##*/}" >&9; } || { say "can't make a job folder in $base"; exit 4; }
  # The runner inherits the lock on fd 9, so the job counts as running before anyone knows its folder.
  setsid "$BASH" "$SELF" __run "$dir" "$@" > "$dir/log" 2>&1 < /dev/null &
  echo "$dir"
}

# The runner: in its own session, so it outlives the tool call that started it.
run() {
  local dir=$1 child="" stopped="" how=exit rc; shift
  # shellcheck disable=SC2329 # called by the trap
  end_job() { stopped=1; [ -z "$child" ] || kill -TERM -- "-$child" 2>/dev/null || kill -TERM "$child" 2>/dev/null; }
  trap end_job TERM HUP
  # The job has its own process group, not the lock, and the usual Ctrl-C handling (bash turns that off for `&`).
  env --default-signal=INT,QUIT setsid -- "$@" 9>&- &
  child=$!
  [ -z "$stopped" ] || end_job
  while :; do
    if [ -n "$stopped" ]; then
      for _ in {1..50}; do kill -0 -- "-$child" 2>/dev/null || break; sleep 0.1; done
      kill -KILL -- "-$child" 2>/dev/null
    fi
    wait "$child"; rc=$?
    # A signal to the runner also ends `wait`; only the job's own end counts, and bash's list of jobs knows that.
    [ -n "$(jobs -p)" ] || break
  done
  child=""
  [ -z "$stopped" ] || how=stopped
  printf '%s %s %s %s\n' "$MARK" "${dir##*/}" "$how" "$rc" > "$dir/result.tmp" \
    && mv -f "$dir/result.tmp" "$dir/result"
}

# open_job FOLDER: sets DIR and opens its lock on fd 8, if `start` made FOLDER: it is ours, in the jobs folder,
# and its lock file names it. No links, so that no other file is ever shown.
open_job() {
  local base file ok=1
  base=$(cd "$(jobs_dir)" 2>/dev/null && pwd -P) && [ -n "${1:-}" ] && DIR=$(cd "$1" 2>/dev/null && pwd -P) \
    && [ "${DIR%/*}" = "$base" ] || ok=""
  for file in lock log; do [ -n "$ok" ] && [ -f "$DIR/$file" ] && [ ! -L "$DIR/$file" ] && [ -O "$DIR/$file" ] || ok=""; done
  [ -n "$ok" ] && [ "$(head -c 200 "$DIR/lock" | tr '\0' '?')" = "$MARK ${DIR##*/}" ] && exec 8< "$DIR/lock" || ok=""
  [ -n "$ok" ] || usage "not a job folder: ${1:-(none given)}"
}

# lock_free SECONDS: 0 once the job has ended, 3 when it still runs after SECONDS.
lock_free() {
  local waiter rc
  # setpriv: the helper also ends when this script is killed outright.
  setpriv --pdeathsig TERM flock -s -w "$1" -E 3 8 > /dev/null 2>&1 &
  waiter=$!
  # shellcheck disable=SC2064 # this waiter, now
  trap "kill $waiter 2>/dev/null; exit 130" INT TERM HUP
  wait "$waiter"; rc=$?
  trap - INT TERM HUP
  return "$rc"
}

# outcome: prints and returns the verdict of a job that has ended. The file is only ever compared as text.
outcome() {
  local text=""
  [ -L "$DIR/result" ] || text=$(head -c 200 "$DIR/result" 2>/dev/null | tr '\0' '?'; echo x)
  if [[ $text =~ ^"$MARK ${DIR##*/} "(exit|stopped)" "(0|[1-9][0-9]{0,2})$'\nx'$ ]] && [ "${BASH_REMATCH[2]}" -le 255 ]; then
    if [ "${BASH_REMATCH[1]}" = stopped ]; then echo "STOPPED before it finished (exit code ${BASH_REMATCH[2]}): $DIR"; return 1; fi
    if [ "${BASH_REMATCH[2]}" = 0 ]; then echo "PASSED (exit code 0): $DIR"; return 0; fi
    echo "FAILED (exit code ${BASH_REMATCH[2]}): $DIR"; return 1
  fi
  echo "NO RESULT, so not a pass (its runner was killed, the PC restarted, or the result file is damaged): $DIR"; return 4
}

wait_job() {
  local folder="" timeout=110 lines=20 rc
  while [ $# -gt 0 ]; do
    case $1 in
      --timeout|--tail)
        [[ ${2:-} =~ ^(0|[1-9][0-9]{0,3})$ ]] || usage "$1 needs a whole number"
        if [ "$1" = --timeout ]; then timeout=$2; else lines=$2; fi; shift 2 ;;
      -*) usage "unknown option: $1" ;;
      *) [ -z "$folder" ] || usage "one job folder at a time"; folder=$1; shift ;;
    esac
  done
  [ "$timeout" -le 3600 ] || usage "--timeout is at most 3600"
  [ "$lines" -le 500 ] || usage "--tail is at most 500"
  open_job "$folder"
  lock_free "$timeout"; rc=$?
  # Log text is only shown: at most 64 KB of it, without control characters, and indented so that it can't
  # look like the outcome line.
  tail -c 65536 "$DIR/log" 2>/dev/null | tr '\r' '\n' | LC_ALL=C tr -d '\000-\010\013-\037\177' | tail -n "$lines" | awk '{ print "  | " $0 }'
  case $rc in
    0) outcome ;;
    3) echo "STILL RUNNING after waiting $timeout s: $DIR"; return 3 ;;
    *) say "couldn't wait on $DIR/lock (flock exit $rc)"; return 4 ;;
  esac
}

main() {
  SELF=$(readlink -f "${BASH_SOURCE[0]}")
  local tool verb=${1:-}
  for tool in flock setsid setpriv; do command -v "$tool" > /dev/null || { say "$tool not found (util-linux)"; exit 4; }; done
  [ $# -eq 0 ] || shift
  case $verb in
    start) start "$@" ;;
    wait) wait_job "$@" ;;
    __run) run "$@" ;;
    -h|--help) sed -n '2,/^set /{/^set /d;s/^# \{0,1\}//p}' "$SELF" ;;
    *) usage "unknown command: ${verb:-(none)}" ;;
  esac
}

main "$@"; exit
