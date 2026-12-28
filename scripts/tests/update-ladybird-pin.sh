#!/usr/bin/env bash
# Offline checks for scripts/update-ladybird-pin.sh atomic rollback (RAV-464):
#   1. Failure while computing cargo_deps_hash restores pins/ladybird.json byte-for-byte.
#   2. Failure during the verification `nix build` restores pins/ladybird.json byte-for-byte.
#   3. Success writes the updated pin cleanly and leaves no temp backup behind.
#
# Runs offline in <1 second using only throwaway temp dirs and fakes; never touches Nix or network.
#   bash scripts/tests/update-ladybird-pin.sh
set -uo pipefail

main() {
  local root R fails=0 rc py
  root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
  py=$(command -v python3 || true)
  if [ -z "$py" ] && [ -x "/home/chi/.cache/ravel/tab-showcase/normal-day-tools/py/bin/python3" ]; then
    py="/home/chi/.cache/ravel/tab-showcase/normal-day-tools/py/bin/python3"
  fi
  [ -n "$py" ] || { echo "update-ladybird-pin-test: python3 not found" >&2; return 77; }

  T=$(readlink -f "$(mktemp -d "${TMPDIR:-/tmp}/ravel-update-pin-test-XXXXXX")") || return 70
  trap 'rm -rf "${T:-}"' EXIT

  check() {
    local name=$1; shift
    if "$@"; then echo "PASS: $name"; else echo "FAIL: $name"; fails=$((fails + 1)); fi
  }

  R=$T/repo
  mkdir -p "$R/pins" "$R/scripts/lib" "$T/bin" "$T/tmp"
  ln -sf "$py" "$T/bin/python3"

  # Distinctive whitespace/formatting so byte-for-byte cmp proves exact backup restore, not re-serialization.
  cat > "$T/orig.json" <<'EOF'
{
    "strategy": "override",
    "rev": "1111111111111111111111111111111111111111",
    "commit_date": "2026-01-01T00:00:00Z",
    "version": "0-unstable-2026-01-01",
    "src_hash": "sha256-OldSrcHash00000000000000000000000000000000=",
    "cargo_deps_hash": "sha256-OldCargoHash000000000000000000000000000000=",
    "cache_files": [],
    "extra_preserved_field": "keep-exact-bytes"
}
EOF

  cat > "$R/scripts/lib/ladybird_nightly.py" <<'EOF'
import sys
cmd = sys.argv[1]
if cmd == "cache-files":
    print('[{"url": "https://example.invalid/font.ttf", "sha256": "abcd"}]')
elif cmd == "curl-pin":
    print("null")
else:
    sys.exit(2)
EOF

  cat > "$T/bin/gh" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' "2026-12-27T12:34:56Z"
EOF
  chmod +x "$T/bin/gh"

  cat > "$T/bin/nix" <<'EOF'
#!/usr/bin/env bash
if [ "${1:-}" = "flake" ] && [ "${2:-}" = "prefetch" ]; then
  printf '%s\n' '{"hash":"sha256-NewSrcHash11111111111111111111111111111111=","storePath":"/nix/store/fake-ladybird-src"}'
  exit 0
fi
if [ "${1:-}" = "build" ]; then
  n=0
  [ -f "$FAKE_STATE/build.count" ] && n=$(cat "$FAKE_STATE/build.count")
  n=$((n + 1))
  echo "$n" > "$FAKE_STATE/build.count"
  cp "$FAKE_PIN" "$FAKE_STATE/pin-at-build-$n.json"
  case "${FAKE_NIX_MODE:-succeed}" in
    fail-cargo-hash)
      echo "error: simulated network failure before hash mismatch" >&2
      exit 1
      ;;
    fail-verify)
      if [ "$n" = 1 ]; then
        echo "  specified: sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=" >&2
        echo "  got:       sha256-RealCargoHash12345678901234567890123456=" >&2
        exit 1
      fi
      echo "error: simulated verification failure" >&2
      exit 1
      ;;
    succeed)
      if [ "$n" = 1 ]; then
        echo "  specified: sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=" >&2
        echo "  got:       sha256-RealCargoHash12345678901234567890123456=" >&2
        exit 1
      fi
      exit 0
      ;;
  esac
fi
echo "unexpected nix invocation: $*" >&2
exit 99
EOF
  chmod +x "$T/bin/nix"

  local new_rev="2222222222222222222222222222222222222222"

  run_case() {
    local mode=$1
    rm -rf "$T/state" "$T/tmp"
    mkdir -p "$T/state" "$T/tmp"
    cp "$T/orig.json" "$R/pins/ladybird.json"
    env PATH="$T/bin:$PATH" TMPDIR="$T/tmp" FAKE_STATE="$T/state" FAKE_PIN="$R/pins/ladybird.json" \
      FAKE_NIX_MODE="$mode" \
      "$root/scripts/update-ladybird-pin.sh" --root "$R" --rev "$new_rev" >"$T/out" 2>"$T/err"
  }

  # 1. cargo_deps_hash computation failure -> exact byte-for-byte rollback.
  run_case fail-cargo-hash; rc=$?
  check "cargo_deps_hash failure exits 3 (got $rc)" [ "$rc" = 3 ]
  check "cargo_deps_hash failure wrote placeholder before failing" \
    grep -q "sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=" "$T/state/pin-at-build-1.json"
  check "cargo_deps_hash failure restores pins/ladybird.json byte-for-byte" \
    cmp -s "$T/orig.json" "$R/pins/ladybird.json"
  check "cargo_deps_hash failure cleans up backup temp file" \
    [ -z "$(ls -A "$T/tmp")" ]

  # 2. Verification nix build failure -> exact byte-for-byte rollback.
  run_case fail-verify; rc=$?
  check "verification nix build failure exits 3 (got $rc)" [ "$rc" = 3 ]
  check "verification build saw computed cargo_deps_hash before failing" \
    grep -q "sha256-RealCargoHash12345678901234567890123456=" "$T/state/pin-at-build-2.json"
  check "verification nix build failure restores pins/ladybird.json byte-for-byte" \
    cmp -s "$T/orig.json" "$R/pins/ladybird.json"
  check "verification nix build failure cleans up backup temp file" \
    [ -z "$(ls -A "$T/tmp")" ]

  # 3. Success updates pin and cleans up backup temp file.
  run_case succeed; rc=$?
  check "successful update exits 0 (got $rc)" [ "$rc" = 0 ]
  check "successful update wrote new rev" grep -q "\"rev\": \"$new_rev\"" "$R/pins/ladybird.json"
  check "successful update wrote computed cargo_deps_hash" \
    grep -q '"cargo_deps_hash": "sha256-RealCargoHash12345678901234567890123456="' "$R/pins/ladybird.json"
  check "successful update cleans up backup temp file" [ -z "$(ls -A "$T/tmp")" ]

  if [ "$fails" = 0 ]; then
    echo "update-ladybird-pin-test: all checks passed"
  else
    echo "update-ladybird-pin-test: $fails check(s) failed"
  fi
  [ "$fails" = 0 ]
}

main "$@"; exit $?
