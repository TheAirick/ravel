#!/usr/bin/env bash
# Point pins/content-blocker-lists.json at an upstream easylist/easylist commit.
#
#   scripts/update-block-lists-pin.sh [--rev REV] [--root DIR]
#
#   --rev REV   a 40-char commit hash or branch (default: master)
#   --root DIR  Ravel checkout to update (default: this script's repository)
#
# Resolves REV, prefetches the GitHub tarball via `nix flake prefetch`, reads the
# commit date from GitHub, verifies the lists build into a temporary directory, and
# updates pins/content-blocker-lists.json with rev, commit_date, src_hash, and built
# SHA-256 checksums.
set -uo pipefail

main() {
  local root rev="master"
  root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
  while [ $# -gt 0 ]; do
    case "$1" in
      --rev) rev=${2:-}; shift 2 ;;
      --root) root=$(cd "${2:-}" && pwd) || return 2; shift 2 ;;
      -h|--help) sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
      *) echo "update-block-lists-pin: unknown argument: $1" >&2; return 2 ;;
    esac
  done

  local pin="$root/pins/content-blocker-lists.json"
  local url="https://github.com/easylist/easylist"
  [ -f "$pin" ] || { echo "update-block-lists-pin: $pin not found" >&2; return 2; }

  local sha
  if [[ "$rev" =~ ^[0-9a-f]{40}$ ]]; then
    sha=$rev
  else
    sha=$(git ls-remote "$url" "refs/heads/$rev" | cut -f1)
    [ -n "$sha" ] || { echo "update-block-lists-pin: could not resolve $rev on $url" >&2; return 3; }
  fi

  local pre src_hash store
  pre=$(nix flake prefetch --json "github:easylist/easylist/$sha") \
    || { echo "update-block-lists-pin: nix flake prefetch failed" >&2; return 3; }
  src_hash=$(printf '%s' "$pre" | python3 -c 'import json,sys; print(json.load(sys.stdin)["hash"])')
  store=$(printf '%s' "$pre" | python3 -c 'import json,sys; print(json.load(sys.stdin)["storePath"])')

  local commit_date=""
  if command -v gh >/dev/null 2>&1; then
    commit_date=$(gh api "repos/easylist/easylist/commits/$sha" --jq .commit.committer.date 2>/dev/null || true)
  fi
  if [ -z "$commit_date" ]; then
    commit_date=$(curl -fsSL "https://api.github.com/repos/easylist/easylist/commits/$sha" \
      | python3 -c 'import json,sys; print(json.load(sys.stdin)["commit"]["committer"]["date"])' 2>/dev/null || true)
  fi
  [ -n "$commit_date" ] || { echo "update-block-lists-pin: could not read commit date of $sha" >&2; return 3; }
  commit_date=$(date -u -d "$commit_date" +%Y-%m-%dT%H:%M:%SZ)

  local tmpdir
  tmpdir=$(mktemp -d "${TMPDIR:-/tmp}/ravel-block-lists-XXXXXX")
  trap 'rm -rf "$tmpdir"' RETURN

  python3 - "$pin" "$tmpdir/pin.json" "$sha" "$commit_date" "$src_hash" <<'EOF'
import json, sys
src_pin, tmp_pin, sha, commit_date, src_hash = sys.argv[1:]
d = json.load(open(src_pin, encoding="utf-8"))
d["rev"] = sha
d["commit_date"] = commit_date
d["src_hash"] = src_hash
for item in d.get("lists", []):
    item.pop("sha256", None)
    item.pop("bytes", None)
open(tmp_pin, "w", encoding="utf-8").write(json.dumps(d, indent=2) + "\n")
EOF

  python3 "$root/scripts/build-block-lists.py" \
    --src "$store" \
    --pin "$tmpdir/pin.json" \
    --licenses "$root/packaging/content-blocking" \
    --out "$tmpdir/out" || {
    echo "update-block-lists-pin: failed to assemble lists from $sha" >&2
    return 3
  }

  python3 - "$tmpdir/pin.json" "$tmpdir/out/manifest.json" "$pin" <<'EOF'
import json, sys
pin_path, manifest_path, dest_path = sys.argv[1:]
pin = json.load(open(pin_path, encoding="utf-8"))
manifest = json.load(open(manifest_path, encoding="utf-8"))
by_id = {x["id"]: x for x in manifest["lists"]}
for item in pin["lists"]:
    built = by_id[item["id"]]
    item["sha256"] = built["sha256"]
    item["bytes"] = built["bytes"]
open(dest_path, "w", encoding="utf-8").write(json.dumps(pin, indent=2) + "\n")
EOF

  echo "update-block-lists-pin: updated to $sha ($commit_date, $src_hash)" >&2
  return 0
}

main "$@"; exit $?
