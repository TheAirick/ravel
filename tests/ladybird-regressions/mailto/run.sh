#!/usr/bin/env bash
set -eu
shell=${RAVEL_OUT:-}/bin/ravel-shell
[[ -n ${RAVEL_OUT:-} && -x $shell ]] || exit 77
log=$(mktemp)
trap 'rm -f "$log"' EXIT
timeout 300 scripts/run-offscreen.sh "$shell" --verify-external-scheme >"$log" 2>&1 || { cat "$log"; exit 1; }
cat "$log"
grep -Fq 'RAV-514-mailto-passed' "$log" || exit 77
