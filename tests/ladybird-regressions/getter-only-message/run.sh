#!/usr/bin/env bash
# Regression test for pins/ladybird-patches/0002-getter-only-message.patch (RAV-339).
#
#   tests/ladybird-regressions/getter-only-message/run.sh [--ravel RAVEL] [--timeout S]
#
#   --ravel RAVEL  a built .#ravel (default: $RAVEL_OUT, as the nightly passes it)
#   --timeout S    seconds for loading the page (default 90)
#
# The bug: when a script sets a property that has only a getter, Ladybird's error doesn't say so ("Cannot set
# property 'x' of [object Object]"). Chrome, Firefox and Safari all do, and console.hetzner.com ignores the error
# only when it reads that reason, so its list of servers never appeared.
#
# page.html, read with `ravel-shell --headless-read`, tries such writes in many ways, and also what must stay as it
# is: writes that fail for another reason, code that isn't strict, Reflect.set, and proxies, whose traps may not run
# once more to find the reason. It takes any wording those browsers use, not only the patch's, so it passes as soon
# as Ladybird names the reason in its own way.
#
# Exit 0: every case passed. 1: some failed (they are listed). 77: the test couldn't run (no Ravel build, or the
# page didn't get to its end).
# Runs offscreen in a throwaway HOME, in a few seconds; the page loads nothing else. It never uses the cloud builder.
set -uo pipefail

main() {
  local ravel=${RAVEL_OUT:-} timeout=90
  while [ $# -gt 0 ]; do
    case "$1" in
      --ravel) ravel=${2:-}; shift 2 ;;
      --timeout) timeout=${2:-}; shift 2 ;;
      -h|--help) sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
      *) echo "getter-only-message: unknown argument: $1" >&2; return 2 ;;
    esac
  done
  local shell="$ravel/bin/ravel-shell"
  if [ -z "$ravel" ] || [ ! -x "$shell" ]; then
    echo "getter-only-message: no ravel-shell (pass --ravel or set RAVEL_OUT to a built .#ravel)" >&2
    return 77
  fi

  local page work status cases
  page=$(cd "$(dirname "$0")" && pwd)/page.html
  work=$(mktemp -d "${TMPDIR:-/tmp}/getter-only-XXXXXX") || return 77
  # shellcheck disable=SC2064
  trap "rm -rf '$work'" RETURN
  mkdir -p "$work"/{home,config,data,state,run,cache}
  chmod 700 "$work/run"
  cp "$page" "$work/page.html" || return 77

  timeout --kill-after=10 "$timeout" env -i \
    HOME="$work/home" XDG_CONFIG_HOME="$work/config" XDG_DATA_HOME="$work/data" \
    XDG_STATE_HOME="$work/state" XDG_RUNTIME_DIR="$work/run" XDG_CACHE_HOME="$work/cache" \
    PATH="$PATH" QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 DBUS_SESSION_BUS_ADDRESS=disabled: \
    "$shell" --headless-read "file://$work/page.html" > "$work/read.json" 2> "$work/log"
  status=$?
  # One JSON object whose "markdown" is the page's text: put each line of it on a line of its own.
  sed 's/\\n/\n/g' "$work/read.json" | grep -E '^(PASS|FAIL|DONE) ' > "$work/cases"
  cat "$work/cases"

  cases=$(sed -n 's/^DONE \([0-9]*\)$/\1/p' "$work/cases")
  if [ -z "$cases" ] || [ "$cases" -eq 0 ] || [ "$(grep -cE '^(PASS|FAIL) ' "$work/cases")" -ne "$cases" ]; then
    echo "getter-only-message: the page didn't get to its end (exit $status); can't tell" >&2
    head -c 2000 "$work/read.json" >&2
    tail -n 20 "$work/log" >&2
    return 77
  fi
  if grep -q '^FAIL ' "$work/cases"; then
    echo "getter-only-message: FAIL ($(grep -c '^FAIL ' "$work/cases") of $cases cases)" >&2
    return 1
  fi
  echo "getter-only-message: PASS ($cases cases)"
}

main "$@"
