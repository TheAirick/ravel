#!/usr/bin/env bash
# Ravel's Speedometer 3.1 benchmark harness (RAV-52). See docs/benchmarking.md.
#   scripts/bench/speedometer.sh run --browser ravel|ladybird|helium|firefox|chromium [--iterations N] [--cpus LIST] [--out PATH]
#   scripts/bench/speedometer.sh compare A.json B.json [...]
#   scripts/bench/speedometer.sh gate | fetch
set -euo pipefail
exec python3 -I "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/speedometer.py" "$@"
