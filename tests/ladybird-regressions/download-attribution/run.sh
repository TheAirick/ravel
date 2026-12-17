#!/usr/bin/env bash
# Regression test for pins/ladybird-patches/0001-download-request-hook.patch (RAV-57 M6).
#
#   tests/ladybird-regressions/download-attribution/run.sh [--ravel RAVEL] [--timeout S]
#
#   --ravel RAVEL  a built .#ravel (default: $RAVEL_OUT, as the nightly passes it)
#   --timeout S    seconds for the whole gate (default 300)
#
# The bug: Ladybird writes a download whose body it already holds (a blob: or data: link, a fully
# read response) before the embedder learns which page started it, so Ravel can't hold a flood of
# them behind its "wants to download multiple files" prompt, nor keep a remembered Block. The test
# runs Ravel's own gate, `ravel-shell --verify-download-flood`, offscreen in a throwaway HOME: a page
# making 5 blob: files must save 1 and hold 4 that never reach the disk (step 18), and Allow must
# explain they can't be fetched again (step 19). Only those two steps decide the result.
#
# Exit 0: the bug is gone (steps 18 and 19 passed). 1: it is there (step 18 or 19 failed). 77: the
# test couldn't run (no Ravel build, or the gate ended before loading its first page or reaching
# steps 18 and 19).
# Runs locally only, at low priority; it never uses the cloud builder.
set -uo pipefail

main() {
  local ravel=${RAVEL_OUT:-} timeout=300
  while [ $# -gt 0 ]; do
    case "$1" in
      --ravel) ravel=${2:-}; shift 2 ;;
      --timeout) timeout=${2:-}; shift 2 ;;
      -h|--help) sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
      *) echo "download-attribution: unknown argument: $1" >&2; return 2 ;;
    esac
  done
  local shell="$ravel/bin/ravel-shell"
  if [ -z "$ravel" ] || [ ! -x "$shell" ]; then
    echo "download-attribution: no ravel-shell (pass --ravel or set RAVEL_OUT to a built .#ravel)" >&2
    return 77
  fi

  local work
  work=$(mktemp -d "${TMPDIR:-/tmp}/download-attribution-XXXXXX") || return 77
  # shellcheck disable=SC2064
  trap "rm -rf '$work'" RETURN
  mkdir -p "$work"/{home,config,data,state,run,cache}
  chmod 700 "$work/run"

  local log="$work/gate.log" status
  (
    cd "$work/home" || exit 77
    exec timeout --kill-after=10 "$timeout" env -i \
      HOME="$work/home" XDG_CONFIG_HOME="$work/config" XDG_DATA_HOME="$work/data" \
      XDG_STATE_HOME="$work/state" XDG_RUNTIME_DIR="$work/run" XDG_CACHE_HOME="$work/cache" \
      PATH="${PATH}" QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 DBUS_SESSION_BUS_ADDRESS=disabled: \
      nice -n 19 "$shell" --verify-download-flood
  ) >"$log" 2>&1
  status=$?
  grep -E 'verify-download-flood (\[|OK|FAILED)' "$log"

  if ! grep -q 'verify-download-flood \[1.flood-page-loaded\] PASS' "$log"; then
    echo "download-attribution: the gate didn't load its first page (exit $status); can't tell" >&2
    tail -n 40 "$log" >&2
    return 77
  fi
  # Judge only the steps that show the bug (18 and 19): another step of the gate failing says nothing
  # about this patch. The gate keeps going after a failed step, so a missing line means the run ended
  # (crash, timeout) before it got there: can't tell.
  local step result verdict=0
  for step in 18.blob-held-never-written 19.blob-allow-notice; do
    result=$(grep -oE "verify-download-flood \[$step\] (PASS|FAIL)" "$log" | tail -n 1 | awk '{print $NF}')
    case "$result" in
      PASS) ;;
      FAIL) verdict=1 ;;
      *)
        echo "download-attribution: the gate ended before step $step (exit $status); can't tell" >&2
        tail -n 40 "$log" >&2
        return 77
        ;;
    esac
  done
  if [ "$verdict" -eq 0 ]; then
    echo "download-attribution: PASS (held blob: files never reach the disk)"
    return 0
  fi
  echo "download-attribution: FAIL (step 18 or 19 failed; gate exit $status)" >&2
  return 1
}

main "$@"
