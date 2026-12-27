#!/usr/bin/env bash
# Read-only. No dev shell, package lookup or build.
set -euo pipefail
if (( $# > 1 )) || [[ ${1:-} == --help ]]; then
  echo 'Usage: scripts/ravel-doctor.sh [extended regular expression for source paths]' >&2
  exit 2
fi

for tool in grep rg jq python3 git; do
  printf '%-8s %s\n' "$tool" "$(command -v "$tool" || echo missing)"
done

cd "$(dirname "${BASH_SOURCE[0]}")/.."
root=$(pwd -P)
branch=unknown
if command -v git >/dev/null && top=$(git rev-parse --show-toplevel 2>/dev/null); then
  root=$top
  cd "$root"
  branch=$(git branch --show-current)
  if [[ -z $branch ]]; then
    branch="detached at $(git rev-parse --short HEAD)"
  fi
fi
printf 'Repository root: %s\nBranch: %s\n' "$root" "$branch"

pin=pins/ladybird.json
rev=
if [[ -r $pin ]]; then
  rev=$(sed -nE 's/.*"rev"[[:space:]]*:[[:space:]]*"([^"]+)".*/\1/p' "$pin")
fi
printf 'Ladybird pin (%s): %s\n' "$pin" "${rev:-unavailable}"

echo 'Source files:'
if [[ ! -d shell/src ]]; then
  echo 'shell/src unavailable'
  exit 0
fi
pattern=${1:-'/(TabManager|RavelConfig|RavelWebViewItem)[^/]*$'}
find shell/src -type f \( -name '*.cpp' -o -name '*.h' \) | sort | {
  grep -Ei -e "$pattern" || {
    rc=$?
    if (( rc == 1 )); then echo 'No matching source files.'; else exit "$rc"; fi
  }
}
