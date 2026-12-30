#!/usr/bin/env bash
set -eu
out=${RAVEL_TESTS_OUT:-${RAVEL_OUT:-}}
shell=$out/bin/ravel-shell
[[ -n $out && -x $shell ]] || exit 77
log=$(mktemp)
trap 'rm -f "$log"' EXIT
# Keep the private mktemp profile short enough for the nested automation socket.
TMPDIR=/tmp timeout 60 scripts/run-offscreen.sh env RAVEL_TEST_PREWIRE_ONLY=1 "$shell" --verify-agent-bridge >"$log" 2>&1 || { cat "$log"; exit 1; }
cat "$log"
grep -Fq 'RAV-514-prewire-passed' "$log" || exit 77
