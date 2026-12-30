#!/usr/bin/env bash
# Runs on the shared cloud builder, sent there by lbn_builder_open (scripts/lib/ladybird-nightly.sh): one
# check of the nightly on a Ravel that was built there and that the PC running the nightly couldn't
# copy back (RAV-393). The checks are the nightly's own, unchanged.
#
#   bash ladybird-builder-checks.sh patches RAVEL ENGINE TESTS   lbn_resolve_queue on DIR/patches
#   bash ladybird-builder-checks.sh smoke NAME RAVEL [ARG...]  scripts/ladybird-smoke.sh ARG...
#
# DIR, the directory above this checkout's scripts/, is a throwaway one: src/ is the bump's checkout,
# tools/ the nightly's own scripts, chaos/ the hostile pages. Results go to DIR/out under the names the nightly uses in its run
# directory, with the check's own exit code in patches.rc or NAME.rc.
# Exit 0: the check ran, whatever it found. 72: the build isn't on this machine. 70: it couldn't start.
set -uo pipefail

main() {
  local dir what=$1 py
  dir=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../../.." && pwd) || return 70
  shift
  mkdir -p "$dir/out" "$dir"/{home,config,data,state,cache,run} || return 70
  chmod 700 "$dir/run"
  unset DISPLAY WAYLAND_DISPLAY DBUS_SESSION_BUS_ADDRESS
  export QT_QPA_PLATFORM=offscreen HOME="$dir/home" XDG_CONFIG_HOME="$dir/config" XDG_DATA_HOME="$dir/data" \
    XDG_STATE_HOME="$dir/state" XDG_CACHE_HOME="$dir/cache" XDG_RUNTIME_DIR="$dir/run"
  if ! command -v python3 >/dev/null; then
    py=$(cd "$dir/src" && nix --extra-experimental-features "nix-command flakes" build --no-link \
      --print-out-paths --inputs-from . nixpkgs#python3 2>/dev/null | head -n 1)
    [ -x "$py/bin/python3" ] || { echo "ladybird-builder-checks: no python3" >&2; return 70; }
    export PATH="$py/bin:$PATH"
  fi
  case "$what" in
    patches)
      [ -x "$1/bin/ravel-shell" ] && [ -d "$2" ] || return 72
      # shellcheck source=scripts/lib/ladybird-nightly.sh
      . "$dir/tools/scripts/lib/ladybird-nightly.sh" || return 70
      LBN_TEST_ROOT="$dir/src" RAVEL_OUT=$1 LADYBIRD_OUT=$2 RAVEL_TESTS_OUT=${3:-} \
        lbn_resolve_queue "$dir/patches" "$dir/queue-check.tsv" "$dir/out/queue.tsv" "$dir/out/patch-tests"
      echo $? > "$dir/out/patches.rc"
      ;;
    smoke)
      local name=$1 ravel=$2
      shift 2
      [ -x "$ravel/bin/ravel-shell" ] || return 72
      timeout "${LBN_SMOKE_TIMEOUT:-3600}" "$dir/tools/scripts/ladybird-smoke.sh" --ravel "$ravel" --out "$dir/out/$name.md" \
        --logs "$dir/out/$name" --chaos-dir "$dir/chaos/scripts/chaos" "$@" > "$dir/out/$name.log" 2>&1
      echo $? > "$dir/out/$name.rc"
      ;;
    *) return 70 ;;
  esac
}

main "$@"; exit $?
