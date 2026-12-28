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
  local script_dir root rev="master"
  script_dir=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)
  root=$(cd "$script_dir/.." && pwd)
  while [ $# -gt 0 ]; do
    case "$1" in
      --rev) rev=${2:-}; shift 2 ;;
      --root) root=$(cd "${2:-}" && pwd) || return 2; shift 2 ;;
      -h|--help) sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
      *) echo "update-block-lists-pin: unknown argument: $1" >&2; return 2 ;;
    esac
  done

  local pin="$root/pins/content-blocker-lists.json"
  [ -f "$pin" ] || { echo "update-block-lists-pin: $pin not found" >&2; return 2; }

  # shellcheck source=scripts/lib/github-pin.sh
  . "$script_dir/lib/github-pin.sh"
  resolve_github_pin "update-block-lists-pin" "easylist/easylist" "$rev" || return $?
  local sha="$PIN_SHA" src_hash="$PIN_SRC_HASH" store="$PIN_STORE_PATH" commit_date="$PIN_COMMIT_DATE"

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
