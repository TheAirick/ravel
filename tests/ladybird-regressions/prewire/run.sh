#!/usr/bin/env bash
set -eu
shell=${RAVEL_OUT:-}/bin/ravel-shell
[[ -n ${RAVEL_OUT:-} && -x $shell ]] || exit 77
log=$(mktemp)
trap 'rm -f "$log"' EXIT
timeout 60 scripts/run-offscreen.sh env RAVEL_TEST_PREWIRE_ONLY=1 "$shell" --verify-agent-bridge >"$log" 2>&1 || { cat "$log"; exit 1; }
cat "$log"
grep -Fq 'RAV-514-prewire-passed' "$log" || exit 77
