#!/usr/bin/env bash
# Run in this checkout's build environment. Keep the lock until the job exits.
set -euo pipefail
usage() {
  echo 'Usage: scripts/safe-build.sh [--systemd] --build-dir DIR [--target NAME ...]
   or: scripts/safe-build.sh [--systemd] {cmake --build DIR | ninja | ./scripts/focused-check.sh} [ARGS...]
Run in the build environment. Set RAVEL_BUILD_JOBS to a positive integer (default 4).
Leave parallelism flags to this wrapper.'
}
invalid() { usage >&2; exit 2; }

service=false
if [[ ${1:-} == --systemd ]]; then service=true; shift; fi
original=("$@")
jobs=${RAVEL_BUILD_JOBS:-4}
[[ $jobs =~ ^[1-9][0-9]{0,8}$ ]] || invalid

case ${1:-} in
  -h|--help) usage; exit 0 ;;
  --build-dir)
    [[ -n ${2:-} && $2 != -* ]] || invalid
    build=(cmake --build "$2")
    shift 2
    if (( $# )); then
      [[ $1 == --target && -n ${2:-} && $2 != -* ]] || invalid
    fi ;;
  cmake)
    [[ ${2:-} == --build && -n ${3:-} && $3 != -* ]] || invalid
    build=(cmake --build "$3")
    shift 3 ;;
  ninja|./scripts/focused-check.sh|scripts/focused-check.sh)
    build=("$1")
    shift ;;
  *) invalid ;;
esac

# A second limit (even after CMake's --) could turn one bounded job into an unlimited build.
for arg in "$@"; do
  case $arg in
    -j*|--jobs*|--parallel*) invalid ;;
  esac
  [[ ! $arg =~ ^-[A-Za-z]+j ]] || invalid
done

if "$service"; then
  shell=$(command -v bash)
  [[ $shell == /* && -x $shell ]] || { echo 'Need an absolute Bash path.' >&2; exit 2; }
  # Services start in HOME with the manager's environment. Pass build and tracing
  # variables by name, without exposing values in argv or importing unrelated secrets.
  inherit=()
  while IFS= read -r name; do
    case $name in
      PATH|HOME|RAVEL_*|*TRACE*|LADYBIRD_*|NIX_*|IN_NIX_SHELL|CMAKE_*|QT_*|QML*|PKG_CONFIG*|LD_LIBRARY_PATH|CC|CXX)
        inherit+=("--setenv=$name") ;;
    esac
  done < <(compgen -e)
  # Acquire the lock inside the service so losing the client cannot release it early.
  exec systemd-run --user --wait --pipe --collect --property=Nice=19 \
    --working-directory="$PWD" --expand-environment=no "${inherit[@]}" \
    "$shell" "${BASH_SOURCE[0]}" "${original[@]}"
fi

lock_dir="${HOME:?HOME must be set}/.cache/ravel"
mkdir -p "$lock_dir"
exec 9>>"$lock_dir/local-heavy.lock"
if ! flock -n 9; then
  echo 'Local build lock unavailable. Defer this build and leave the lock in place.' >&2
  exit 75
fi
# No cleanup on timeout. Leave compatible incremental output for the next attempt.
exec "${build[@]}" -j "$jobs" "$@"
