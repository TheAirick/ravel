#!/usr/bin/env bash
# Regression test for the closing notification bug (RAV-106, docs/upstream/ladybird-closing-beacon-lost.md).
#
#   tests/ladybird-regressions/closing-beacon/run.sh [--engine ENGINE] [--fast] [--timeout S]
#
#   --engine ENGINE  a built .#ladybird-engine (default: $LADYBIRD_OUT)
#   --fast           the beacon's server accepts at once (a control run: usually delivered)
#   --timeout S      seconds to wait for the beacon once the window is closing (default 8)
#
# The bug: a window's pagehide handler calls navigator.sendBeacon() while the window closes. Ladybird ends
# the window's page process as soon as the page is gone, and RequestServer drops the requests of a client
# that went away, so a beacon that is still connecting is never sent.
#
# Exit 0: the beacon arrived. Exit 1: pagehide ran and the beacon never came. Exit 77: could not run.
# Runs locally only, in a throwaway HOME, against loopback servers; it never uses the cloud builder.
set -uo pipefail
source "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../common.sh" || exit 77

main() {
  local engine=${LADYBIRD_OUT:-} timeout=8 fast=
  while [ $# -gt 0 ]; do
    case "$1" in
      --engine) engine=${2:-}; shift 2 ;;
      --fast) fast=--fast; shift ;;
      --timeout) timeout=${2:-}; shift 2 ;;
      -h|--help) sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
      *) echo "closing-beacon: unknown argument: $1" >&2; return 2 ;;
    esac
  done
  if [ -z "$engine" ] || [ ! -d "$engine/libexec" ]; then
    echo "closing-beacon: no ladybird-engine (pass --engine or set LADYBIRD_OUT to a built .#ladybird-engine)" >&2
    return 77
  fi
  engine=$(readlink -f "$engine")
  local hub ldpath
  hub=$(ladybird_hub "$engine" closing-beacon) || return 77

  local here work server browser i
  here=$(cd "$(dirname "$0")" && pwd)
  work=$(mktemp -d "${TMPDIR:-/tmp}/closing-beacon-XXXXXX") || return 77
  mkdir -p "$work"/{home,config,data,state,cache,run,tmp}; chmod 700 "$work/run"
  : > "$work/log"
  python3 "$here/server.py" "$work/port" "$work/log" $fast &
  server=$!
  browser=
  # shellcheck disable=SC2064
  trap 'kill $server ${browser:-} 2>/dev/null; wait 2>/dev/null; rm -rf "$work"' RETURN
  for ((i = 0; i < 100; i++)); do [ -s "$work/port" ] && break; sleep 0.05; done
  [ -s "$work/port" ] || { echo "closing-beacon: the page server did not start" >&2; return 77; }

  ldpath=$(prepare_ladybird_prefix "$engine" "$hub" "$work/prefix") || return 77
  env -i HOME="$work/home" XDG_CONFIG_HOME="$work/config" XDG_DATA_HOME="$work/data" XDG_STATE_HOME="$work/state" \
    XDG_CACHE_HOME="$work/cache" XDG_RUNTIME_DIR="$work/run" TMPDIR="$work/tmp" PATH="$PATH" \
    QT_QPA_PLATFORM=offscreen DBUS_SESSION_BUS_ADDRESS=disabled: LD_LIBRARY_PATH="$ldpath" \
    timeout --kill-after=5 60 "$work/prefix/libexec/ladybird-hub-real" --headless=manual --temporary-profile --allow-popups \
      "http://127.0.0.1:$(cat "$work/port")/opener" > "$work/browser.log" 2>&1 &
  browser=$!

  for ((i = 0; i < 300; i++)); do grep -q ' pagehide$' "$work/log" && break; kill -0 $browser 2>/dev/null || break; sleep 0.05; done
  if ! grep -q ' pagehide$' "$work/log"; then
    echo "closing-beacon: the window never closed (events: $(cut -d' ' -f2 "$work/log" | tr '\n' ' ')); can't tell" >&2
    tail -n 20 "$work/browser.log" >&2
    return 77
  fi
  for ((i = 0; i < timeout * 20; i++)); do grep -q ' beacon$' "$work/log" && break; sleep 0.05; done
  if grep -q ' beacon$' "$work/log"; then
    echo "closing-beacon: PASS (the closing window's beacon arrived)"
    return 0
  fi
  echo "closing-beacon: FAIL (pagehide ran, but the beacon had not arrived ${timeout} s later)" >&2
  return 1
}

main "$@"
