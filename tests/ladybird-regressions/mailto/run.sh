#!/usr/bin/env bash
set -eu
out=${RAVEL_TESTS_OUT:-${RAVEL_OUT:-}}
shell=$out/bin/ravel-shell
[[ -n $out && -x $shell ]] || exit 77
log=$(mktemp)
trap 'rm -f "$log"' EXIT
timeout 300 scripts/run-offscreen.sh "$shell" --verify-external-scheme >"$log" 2>&1 || { cat "$log"; exit 1; }
cat "$log"
grep -Fq 'RAV-514-mailto-passed' "$log" || exit 77
