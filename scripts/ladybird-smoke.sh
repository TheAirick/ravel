#!/usr/bin/env bash
# Quick engine smoke for a built .#ravel (RAV-59): headless read/snapshot of a few real sites, the
# deep-DOM pages (RAV-57 C2), and, when the RAV-57 chaos harness is there, its hostile pages.
# Runs here, offscreen, every case in its own throwaway HOME/XDG tree (never ~/.config/ravel or a
# running Ravel). Prints a results table in the scripts/lib/test-steps.sh format.
#
#   scripts/ladybird-smoke.sh --ravel /nix/store/...-ravel-0.1.0 [--out FILE] [--no-sites]
#                             [--chaos-dir DIR] [--logs DIR]
#
#   --ravel P       the .#ravel store path to test (its bin/ravel-shell)
#   --out FILE      also write the results table to FILE
#   --no-sites      leave out the real sites (no network)
#   --chaos-dir D   the RAV-57 chaos harness (default scripts/chaos); its headless hostile-page
#                   cases run when D/run.sh exists, and are skipped otherwise
#   --logs DIR      keep every case's output there (default: a temporary directory)
# Cases named known-upstream-* track an open upstream engine bug: a crash or a hang is recorded as
# KNOWN-BUG (it never fails the smoke or blocks a bump), and a PASS says the bug looks fixed upstream.
# Exit status: 0 when every case passed or was skipped, 1 otherwise, 2 when it could not run at all.
set -uo pipefail

main() {
  local root ravel="" out="" sites=1 chaos="" logs=""
  root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
  chaos="$root/scripts/chaos"
  while [ $# -gt 0 ]; do
    case "$1" in
      --ravel) ravel=${2:-}; shift 2 ;;
      --out) out=${2:-}; shift 2 ;;
      --no-sites) sites=0; shift ;;
      --chaos-dir) chaos=${2:-}; shift 2 ;;
      --logs) logs=${2:-}; shift 2 ;;
      -h|--help) sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
      *) echo "ladybird-smoke: unknown argument: $1" >&2; return 2 ;;
    esac
  done
  [ -x "$ravel/bin/ravel-shell" ] || { echo "ladybird-smoke: no ravel-shell in '$ravel'" >&2; return 2; }
  # shellcheck source=scripts/lib/test-steps.sh
  . "$root/scripts/lib/test-steps.sh"
  RESULTS=(); FAILED=0; SKIPPED=0; STEP_TAG=smoke
  [ -n "$logs" ] || logs=$(mktemp -d "${TMPDIR:-/tmp}/ladybird-smoke-XXXXXX")
  mkdir -p "$logs"
  export PATH="$PATH:/run/current-system/sw/bin"

  # Local pages for the deep-DOM cases, served on 127.0.0.1 (agent reads refuse file://).
  local pages port srv
  pages=$(mktemp -d "${TMPDIR:-/tmp}/ladybird-smoke-pages-XXXXXX")
  python3 "$root/tests/ladybird-regressions/deep-nesting/make-cases.py" "$pages" || return 2
  python3 -c 'import http.server,sys,os
os.chdir(sys.argv[1])
class H(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a): pass
s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
print(s.server_address[1], flush=True)
s.serve_forever()' "$pages" > "$logs/server.port" 2>/dev/null &
  srv=$!
  # shellcheck disable=SC2064 # expand now: the paths are fixed for this run
  trap "kill $srv 2>/dev/null; rm -rf '$pages'" EXIT
  for _ in $(seq 1 50); do port=$(head -n1 "$logs/server.port" 2>/dev/null); [ -n "$port" ] && break; sleep 0.1; done
  [ -n "${port:-}" ] || { echo "ladybird-smoke: page server did not start" >&2; return 2; }

  local shell="$ravel/bin/ravel-shell"
  smoke_case() { # name mode url [want-text]   (KNOWN_BUG=<upstream issue> for known-upstream-* cases)
    local name=$1 mode=$2 url=$3 want=${4:-} log="$logs/$1.log" start rc detail
    start=$SECONDS
    STEP_TIMEOUT=120 sandbox_run "$log" env RAVEL_NO_SESSION=1 "$shell" "--$mode" "$url"
    rc=$?
    # A sentinel counts any crash as its known bug, even a different new one, and a hang too (a
    # half-fixed upstream bug may hang instead): it reports, it never gates.
    if [ -n "${KNOWN_BUG:-}" ] && grep -q -i -E 'process crashed|Segmentation fault|SIGSEGV|Aborted' "$log"; then
      record "$name" KNOWN-BUG $((SECONDS - start)) "crashes as reported upstream ($KNOWN_BUG); not counted"
    elif [ -n "${KNOWN_BUG:-}" ] && [ "$rc" = 124 ]; then
      record "$name" KNOWN-BUG $((SECONDS - start)) "hangs (over 120 s) instead of crashing: check $KNOWN_BUG; not counted"
    elif grep -q -i -E 'process crashed|Segmentation fault|SIGSEGV|Aborted|VERIFICATION FAILED' "$log"; then
      record "$name" CRASH $((SECONDS - start)) "$(grep -m1 -i -E 'process crashed|Segmentation|SIGSEGV|Aborted|VERIFICATION' "$log" | sed 's/\x1b\[[0-9;]*m//g' | cut -c1-140)"
    elif [ "$rc" = 124 ]; then
      record "$name" HANG $((SECONDS - start)) "still running after 120 s"
    elif ! grep -q '^{' "$log"; then
      record "$name" FAIL $((SECONDS - start)) "rc $rc, no JSON result: $(tail -n1 "$log" | cut -c1-120)"
    elif ! python3 -c 'import json,sys
for l in open(sys.argv[1], errors="replace"):
    l = l.strip()
    if l.startswith("{"):
        try: j = json.loads(l)
        except ValueError: continue
        if j.get("ok") is False or j.get("error"): sys.exit(1)
        if sys.argv[2] and sys.argv[2] not in json.dumps(j): sys.exit(1)
        sys.exit(0)
sys.exit(1)' "$log" "$want"; then
      detail=$(grep -m1 '^{' "$log" | cut -c1-140)
      record "$name" FAIL $((SECONDS - start)) "rc $rc: $detail"
    elif [ -n "${KNOWN_BUG:-}" ]; then
      record "$name" PASS $((SECONDS - start)) "rc $rc; the upstream bug ($KNOWN_BUG) looks fixed: retire this case"
    else
      record "$name" PASS $((SECONDS - start)) "rc $rc"
    fi
  }

  local base="http://127.0.0.1:$port"
  smoke_case deep-dom-read-10000 headless-read "$base/div-10000.html" deep
  smoke_case deep-dom-read-100000 headless-read "$base/div-100000.html" deep
  smoke_case deep-dom-script-read-20000 headless-read "$base/script-div-20000.html"
  smoke_case deep-dom-snapshot-100000 headless-snapshot "$base/div-100000.html"
  smoke_case deep-table-read-3000 headless-read "$base/table-3000.html" deep
  smoke_case deep-span-read-100000 headless-read "$base/span-100000.html" deep
  # innerText on a script-built DOM 60,000 deep: an open upstream crash, LadybirdBrowser/ladybird#18751
  # (docs/upstream/ladybird-deep-nesting-crash.md). A sentinel, not a gate: it says when upstream fixes it.
  KNOWN_BUG="Ladybird #18751" smoke_case known-upstream-innertext-60000 headless-read "$base/script-innertext-60000.html" "innerText length"

  if [ "$sites" = 1 ]; then
    smoke_case site-read-example headless-read "https://example.com/" "Example Domain"
    smoke_case site-read-wikipedia headless-read "https://en.wikipedia.org/wiki/Web_browser" "browser"
    smoke_case site-read-hackernews headless-read "https://news.ycombinator.com/" "Hacker News"
    smoke_case site-read-github headless-read "https://github.com/LadybirdBrowser/ladybird" "ladybird"
    smoke_case site-snapshot-wikipedia headless-snapshot "https://en.wikipedia.org/wiki/Web_browser"
    smoke_case site-snapshot-example headless-snapshot "https://example.com/"
  else
    record "real sites" SKIP 0 "--no-sites"
  fi

  if [ -x "$chaos/run.sh" ] && [ -f "$chaos/chaos.py" ]; then
    local start=$SECONDS chaos_out="$logs/chaos.md" crashes
    "$chaos/run.sh" --local --ravel "$ravel" --only '^headless-(read|snapshot)-' --out "$chaos_out" \
      > "$logs/chaos.log" 2>&1
    crashes=$(grep -c -E '\| (CRASH|HANG) ' "$chaos_out" 2>/dev/null || true)
    if [ -s "$chaos_out" ]; then
      # One row per chaos case, so the nightly can compare them with the current pin's.
      # chaos rows: | case | group | status | time | detail | finding |
      while IFS='|' read -r _ n _ s t d _; do
        n=$(echo "$n" | xargs); s=$(echo "$s" | xargs); t=$(echo "$t" | tr -dc 0-9); d=$(echo "$d" | xargs)
        [ -n "$n" ] && [ "$n" != Case ] && [ "$n" != --- ] || continue
        case "$s" in PASS|FAIL|CRASH|HANG|SKIP) record "chaos $n" "$s" "${t:-0}" "$d" ;; esac
      done < <(grep -E '^\| (headless-|[a-z])' "$chaos_out")
      echo "[smoke] chaos: $crashes crash/hang rows; table $chaos_out" >&2
    else
      record "chaos hostile pages" FAIL $((SECONDS - start)) "no results; log $logs/chaos.log"
    fi
  else
    record "chaos hostile pages" SKIP 0 "no RAV-57 harness at $chaos"
  fi

  echo
  results_table
  [ -n "$out" ] && results_table > "$out"
  echo "[smoke] $FAILED failed, $SKIPPED skipped; logs in $logs" >&2
  [ "$FAILED" = 0 ]
}

main "$@"; exit $?
