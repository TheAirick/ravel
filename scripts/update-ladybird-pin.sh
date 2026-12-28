#!/usr/bin/env bash
# Point pins/ladybird.json at another upstream Ladybird commit (strategy "override").
#
#   scripts/update-ladybird-pin.sh [--rev REV] [--root DIR] [--print-source]
#
#   --rev REV        a full commit hash, or a branch (default: master, i.e. the newest commit)
#   --root DIR       the Ravel checkout to update (default: this script's repository)
#   --print-source   print the store path of the new source tree on the last line of stdout
#
# Sets rev, version (0-unstable-<commit date>), commit_date, src_hash and cargo_deps_hash:
#   1. resolves REV with git ls-remote (a 40-character hash is used as given);
#   2. src_hash: `nix flake prefetch github:LadybirdBrowser/ladybird/<rev>` (the same tarball and
#      NAR hash that fetchFromGitHub checks);
#   3. commit_date from the GitHub API (gh, else curl);
#   4. cache_files: what upstream's CMake downloads at configure time (top-level download_file()
#      calls in Meta/CMake/*.cmake, e.g. the Noto color emoji font) with URL and SHA-256, so
#      flake.nix can fetch them ahead of the sandbox;
#   5. cargo_deps_hash: builds the Cargo vendor directory (.#ladybird-engine.cargoDeps, a download,
#      no compiling) once with a placeholder hash and takes the real one from the mismatch, then
#      builds it again to check. It runs under runic-build-slot when that exists.
# Exits 0 when the pin was written (or already matched), 3 on a network/Nix problem, 2 on usage.
set -uo pipefail

PIN_PATH=""
PIN_BACKUP=""
PIN_COMMITTED=0

cleanup_pin_backup() {
  if [ "$PIN_COMMITTED" != 1 ] && [ -n "$PIN_BACKUP" ] && [ -f "$PIN_BACKUP" ] && [ -n "$PIN_PATH" ]; then
    cp "$PIN_BACKUP" "$PIN_PATH" 2>/dev/null || true
  fi
  [ -n "$PIN_BACKUP" ] && rm -f "$PIN_BACKUP"
  PIN_BACKUP=""
}

main() {
  local root rev="master" print_source=0
  root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
  while [ $# -gt 0 ]; do
    case "$1" in
      --rev) rev=${2:-}; shift 2 ;;
      --root) root=$(cd "${2:-}" && pwd) || return 2; shift 2 ;;
      --print-source) print_source=1; shift ;;
      -h|--help) sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
      *) echo "update-ladybird-pin: unknown argument: $1" >&2; return 2 ;;
    esac
  done
  local pin="$root/pins/ladybird.json" url="https://github.com/LadybirdBrowser/ladybird"
  [ -f "$pin" ] || { echo "update-ladybird-pin: $pin not found" >&2; return 2; }

  local sha
  if [[ "$rev" =~ ^[0-9a-f]{40}$ ]]; then
    sha=$rev
  else
    sha=$(git ls-remote "$url" "refs/heads/$rev" | cut -f1)
    [ -n "$sha" ] || { echo "update-ladybird-pin: could not resolve $rev on $url" >&2; return 3; }
  fi

  local pre src_hash store
  pre=$(nix flake prefetch --json "github:LadybirdBrowser/ladybird/$sha") \
    || { echo "update-ladybird-pin: nix flake prefetch failed" >&2; return 3; }
  src_hash=$(printf '%s' "$pre" | python3 -c 'import json,sys; print(json.load(sys.stdin)["hash"])')
  store=$(printf '%s' "$pre" | python3 -c 'import json,sys; print(json.load(sys.stdin)["storePath"])')

  local date
  if command -v gh >/dev/null 2>&1; then
    date=$(gh api "repos/LadybirdBrowser/ladybird/commits/$sha" --jq .commit.committer.date 2>/dev/null)
  fi
  if [ -z "${date:-}" ]; then
    date=$(curl -fsSL "https://api.github.com/repos/LadybirdBrowser/ladybird/commits/$sha" \
      | python3 -c 'import json,sys; print(json.load(sys.stdin)["commit"]["committer"]["date"])' 2>/dev/null)
  fi
  [ -n "${date:-}" ] || { echo "update-ladybird-pin: could not read the commit date of $sha" >&2; return 3; }
  # Normalise to UTC Z form, as the pin has always been written.
  date=$(date -u -d "$date" +%Y-%m-%dT%H:%M:%SZ)

  local old_rev
  old_rev=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["rev"])' "$pin")
  if [ "$old_rev" = "$sha" ]; then
    echo "update-ladybird-pin: pin already is $sha" >&2
    [ "$print_source" = 1 ] && echo "$store"
    return 0
  fi

  # Files upstream's CMake downloads at configure time, for flake.nix to fetch ahead of the sandbox.
  local cache_files curl_pin_json
  cache_files=$(python3 "$root/scripts/lib/ladybird_nightly.py" cache-files "$store") \
    || { echo "update-ladybird-pin: could not read the configure-time downloads of $sha" >&2; return 3; }

  # Upstream curl overlay port version + archive hash (RAV-165), so flake.nix applies Ladybird's
  # curl patches against the matching curl tarball on every nightly bump.
  curl_pin_json=$(python3 "$root/scripts/lib/ladybird_nightly.py" curl-pin "$store") \
    || { echo "update-ladybird-pin: could not read the curl overlay metadata of $sha" >&2; return 3; }
  if [ "$curl_pin_json" != "null" ]; then
    local curl_sha curl_url
    curl_sha=$(printf '%s' "$curl_pin_json" | python3 -c 'import json,sys; print(json.load(sys.stdin).get("sha256",""))')
    if [ -z "$curl_sha" ]; then
      curl_url=$(printf '%s' "$curl_pin_json" | python3 -c 'import json,sys; print(json.load(sys.stdin)["url"])')
      curl_sha=$(nix-prefetch-url --type sha256 "$curl_url" 2>/dev/null | tail -n1)
      if [ -n "$curl_sha" ]; then
        curl_sha=$(nix hash convert --hash-algo sha256 --to base16 "$curl_sha" 2>/dev/null || printf '%s' "$curl_sha")
      fi
      [[ "$curl_sha" =~ ^[0-9a-f]{64}$ ]] \
        || { echo "update-ladybird-pin: could not fetch curl tarball hash for $curl_url" >&2; return 3; }
      curl_pin_json=$(printf '%s' "$curl_pin_json" | python3 -c 'import json,sys; d=json.load(sys.stdin); d["sha256"]=sys.argv[1]; print(json.dumps(d))' "$curl_sha")
    fi
  fi

  write_pin() { # cargo-hash
    python3 - "$pin" "$sha" "$date" "$src_hash" "$1" "$cache_files" "$curl_pin_json" <<'EOF'
import json, sys
path, sha, date, src, cargo, cache, curl_raw = sys.argv[1:]
d = json.load(open(path))
d.update(strategy="override", rev=sha, commit_date=date, version="0-unstable-" + date[:10],
         src_hash=src, cargo_deps_hash=cargo)
curl_meta = json.loads(curl_raw)
if curl_meta is None:
    d.pop("curl", None)
else:
    d["curl"] = curl_meta
d["cache_files"] = json.loads(cache)
open(path, "w").write(json.dumps(d, indent=2) + "\n")
EOF
  }

  # Save an exact copy of pins/ladybird.json before modifying it, and restore byte-for-byte on failure.
  PIN_PATH=$pin
  PIN_COMMITTED=0
  PIN_BACKUP=$(mktemp "${TMPDIR:-/tmp}/update-ladybird-pin-XXXXXX") || return 3
  cp "$pin" "$PIN_BACKUP" || { rm -f "$PIN_BACKUP"; PIN_BACKUP=""; return 3; }
  trap cleanup_pin_backup EXIT
  trap 'cleanup_pin_backup; exit 130' INT
  trap 'cleanup_pin_backup; exit 143' TERM

  # The vendor directory's hash: build it with a placeholder and read the real one back.
  local fake="sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=" slot=() out got
  command -v runic-build-slot >/dev/null 2>&1 && slot=(runic-build-slot ladybird-pin-cargo-vendor --)
  write_pin "$fake" || { cleanup_pin_backup; return 3; }
  out=$(cd "$root" && "${slot[@]}" nix build --no-link ".#ladybird-engine.cargoDeps" 2>&1)
  got=$(printf '%s\n' "$out" | sed -n -E 's/^[[:space:]]*got:[[:space:]]*(sha256-[A-Za-z0-9+/=]+).*/\1/p' | tail -n1)
  if [ -z "$got" ]; then
    printf '%s\n' "$out" | tail -n 20 >&2
    echo "update-ladybird-pin: could not compute cargo_deps_hash; restoring original $pin" >&2
    cleanup_pin_backup
    return 3
  fi
  write_pin "$got" || { cleanup_pin_backup; return 3; }
  if ! (cd "$root" && "${slot[@]}" nix build --no-link ".#ladybird-engine.cargoDeps" >/dev/null 2>&1); then
    echo "update-ladybird-pin: the vendor directory does not build with $got; restoring original $pin" >&2
    cleanup_pin_backup
    return 3
  fi
  PIN_COMMITTED=1
  cleanup_pin_backup
  echo "update-ladybird-pin: $old_rev -> $sha ($date)" >&2
  echo "update-ladybird-pin:   src_hash $src_hash, cargo_deps_hash $got" >&2
  [ "$print_source" = 1 ] && echo "$store"
  return 0
}

main "$@"; exit $?
