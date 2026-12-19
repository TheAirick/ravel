#!/usr/bin/env bash
# Cut one sequential Ravel nightly release on local main (run once per install to Erik's PC).
#
#   scripts/cut-nightly.sh [--date YYYY-MM-DD] [--engine-date YYYY-MM-DD]
#                          [--dry-run] [--allow-branch] [--repo DIR]
#
# Bird runs this on local main right before handing the commit to Rune to install.
# The nightly Ladybird bump job (RAV-59) does NOT run this because it installs nothing.
#
# What it does:
#   1. checks that the repository is clean and on branch main (unless --allow-branch);
#   2. runs scripts/changelog.py --release nightly (bumps changes/nightly.json, folds
#      changes/unreleased/*.md into CHANGELOG.md, removes those fragments);
#   3. stages only CHANGELOG.md, changes/nightly.json, and changes/unreleased and creates
#      one commit titled "Release <version>-nightly.<N>";
#   4. verifies the result with scripts/changelog.py --check-release.
# Never pushes.
set -euo pipefail

SCRIPT_ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
ROOT="$SCRIPT_ROOT"
DATE=""
ENGINE_DATE=""
DRY_RUN=0
ALLOW_BRANCH=0

while [ $# -gt 0 ]; do
  case "$1" in
    --date)
      [ $# -ge 2 ] || { echo "cut-nightly: --date requires YYYY-MM-DD" >&2; exit 2; }
      DATE="$2"
      shift 2
      ;;
    --engine-date)
      [ $# -ge 2 ] || { echo "cut-nightly: --engine-date requires YYYY-MM-DD" >&2; exit 2; }
      ENGINE_DATE="$2"
      shift 2
      ;;
    --repo)
      [ $# -ge 2 ] || { echo "cut-nightly: --repo requires a directory" >&2; exit 2; }
      ROOT="$2"
      shift 2
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    --allow-branch)
      ALLOW_BRANCH=1
      shift
      ;;
    -h|--help)
      sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      echo "cut-nightly: unknown argument: $1" >&2
      exit 2
      ;;
  esac
done

ROOT=$(cd "$ROOT" && pwd)
if [ "$(git -C "$ROOT" rev-parse --is-inside-work-tree 2>/dev/null || true)" != "true" ]; then
  echo "cut-nightly: $ROOT is not inside a git working tree" >&2
  exit 1
fi

if [ "$ALLOW_BRANCH" -ne 1 ]; then
  BRANCH=$(git -C "$ROOT" symbolic-ref --short -q HEAD || true)
  if [ "$BRANCH" != "main" ]; then
    echo "cut-nightly: must be on branch 'main' (currently '${BRANCH:-detached}'); pass --allow-branch to override" >&2
    exit 1
  fi
fi

if [ -n "$(git -C "$ROOT" status --porcelain)" ]; then
  echo "cut-nightly: working tree has uncommitted changes; commit or stash them first" >&2
  exit 1
fi

CHANGELOG_PY="$SCRIPT_ROOT/scripts/changelog.py"
ARGS=(--release nightly --root "$ROOT")
if [ -n "$DATE" ]; then
  ARGS+=(--date "$DATE")
fi
if [ -n "$ENGINE_DATE" ]; then
  ARGS+=(--engine-date "$ENGINE_DATE")
fi
if [ "$DRY_RUN" -eq 1 ]; then
  ARGS+=(--dry-run)
  exec python3 "$CHANGELOG_PY" "${ARGS[@]}"
fi

python3 "$CHANGELOG_PY" "${ARGS[@]}"

VERSION=$(python3 - "$ROOT" "$SCRIPT_ROOT/scripts" <<'PY'
import sys
from pathlib import Path

root = Path(sys.argv[1])
sys.path.insert(0, sys.argv[2])
import changelog

num, _ = changelog.read_nightly_counter(root)
print(f"{changelog.workspace_version(root / 'Cargo.toml')}-nightly.{num}")
PY
)

git -C "$ROOT" add -A -- CHANGELOG.md changes/nightly.json changes/unreleased
git -C "$ROOT" commit -m "Release ${VERSION}"
python3 "$CHANGELOG_PY" --check-release --root "$ROOT"
echo "cut-nightly: committed Release ${VERSION} ($(git -C "$ROOT" rev-parse --short HEAD))"
