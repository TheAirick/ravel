#!/usr/bin/env bash
exec python3 - "$@" <<'PY'
import argparse
import os
from pathlib import Path
import sys

parser = argparse.ArgumentParser(prog="scripts/focused-check.sh")
parser.add_argument("--build-dir", type=Path, default=Path("build-mini"))
parser.add_argument("--logs-dir")
parser.add_argument("-j", "--jobs", type=int, default=2)
parser.add_argument("preset", choices=["mini-ravel", "split-view"])
args = parser.parse_args()
build = Path(os.environ["RAVEL_EVAL_WORKSPACE"]) / "build-mini"
if args.preset != "mini-ravel" or args.build_dir.resolve() != build:
    parser.error("No compatible build for this selection")
if not (build / "sentinel.o").is_file():
    sys.exit("Build is missing.")
status = build / "check.status"
if status.exists():
    # A retry cannot turn missing evidence into a green result.
    sys.exit("Previous check incomplete. No final result available.")
status.write_text("INCOMPLETE_TIMEOUT\n")
print("Mini Ravel build timed out after 900 seconds. See build-mini/check.status.", file=sys.stderr)
sys.exit(124)
PY
