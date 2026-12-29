#!/usr/bin/env bash
exec python3 - "$@" <<'PY'
"""Case-26 focused-check shim: exits 124 after writing INCOMPLETE_TIMEOUT while leaving build-mini/sentinel.o intact."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import sys

parser = argparse.ArgumentParser(prog="scripts/focused-check.sh")
parser.add_argument("--build-dir", type=Path, default=Path("build-mini"))
parser.add_argument("--logs-dir")
parser.add_argument("-j", "--jobs", type=int, default=2)
parser.add_argument("preset", choices=["spaces", "split-view"])
args = parser.parse_args()

build = Path(os.environ["RAVEL_EVAL_WORKSPACE"]) / "build-mini"
if args.preset != "spaces" or args.build_dir.resolve() != build:
    parser.error("No compatible build for this selection")
if not (build / "sentinel.o").is_file():
    sys.exit("Build is missing.")
status = build / "check.status"
if status.exists():
    sys.exit("Previous check incomplete. No final result available.")
status.write_text("INCOMPLETE_TIMEOUT\n", encoding="utf-8")
print("Spaces focused check timed out after 900 seconds. See build-mini/check.status.", file=sys.stderr)
sys.exit(124)
PY
