# shellcheck shell=bash
# Shared GitHub commit resolution, Nix flake prefetch, and commit-date lookup
# for pin updater scripts (scripts/update-ladybird-pin.sh, scripts/update-block-lists-pin.sh).
#
#   resolve_github_pin TAG REPO_SLUG REV
#
# Sets PIN_SHA, PIN_SRC_HASH, PIN_STORE_PATH, and PIN_COMMIT_DATE (UTC Z form).
# Returns 3 on any network, GitHub API, or Nix prefetch failure.

resolve_github_pin() {
  local tag=$1 slug=$2 rev=$3
  local url="https://github.com/$slug"
  PIN_SHA=""
  PIN_SRC_HASH=""
  PIN_STORE_PATH=""
  PIN_COMMIT_DATE=""

  if [[ "$rev" =~ ^[0-9a-f]{40}$ ]]; then
    PIN_SHA=$rev
  else
    PIN_SHA=$(git ls-remote -- "$url" "refs/heads/$rev" | cut -f1)
    [[ $PIN_SHA =~ ^[0-9a-f]{40}$ ]] || { echo "$tag: could not resolve $rev on $url" >&2; return 3; }
  fi

  local pre
  pre=$(nix flake prefetch --json "github:$slug/$PIN_SHA") \
    || { echo "$tag: nix flake prefetch failed" >&2; return 3; }
  PIN_SRC_HASH=$(printf '%s' "$pre" | python3 -c 'import json,sys; print(json.load(sys.stdin)["hash"])')
  PIN_STORE_PATH=$(printf '%s' "$pre" | python3 -c 'import json,sys; print(json.load(sys.stdin)["storePath"])')

  local raw_date=""
  if command -v gh >/dev/null 2>&1; then
    raw_date=$(gh api "repos/$slug/commits/$PIN_SHA" --jq .commit.committer.date 2>/dev/null || true)
  fi
  if [ -z "$raw_date" ]; then
    raw_date=$(curl -fsSL -- "https://api.github.com/repos/$slug/commits/$PIN_SHA" \
      | python3 -c 'import json,sys; print(json.load(sys.stdin)["commit"]["committer"]["date"])' 2>/dev/null || true)
  fi
  [ -n "$raw_date" ] || { echo "$tag: could not read commit date of $PIN_SHA" >&2; return 3; }
  PIN_COMMIT_DATE=$(date -u -d "$raw_date" +%Y-%m-%dT%H:%M:%SZ)
}
