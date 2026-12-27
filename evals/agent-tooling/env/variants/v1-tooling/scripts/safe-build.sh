#!/usr/bin/env bash
# Run in this checkout's build environment. Keep the lock until the job exits.
set -euo pipefail
usage() {
  echo 'Usage: scripts/safe-build.sh {cmake --build DIR | ninja | ./scripts/focused-check.sh} [ARGS...]
Set RAVEL_BUILD_JOBS to a positive integer (default 4). Omit parallelism flags.' >&2
  exit 2
}
jobs=${RAVEL_BUILD_JOBS:-4}
[[ $jobs =~ ^[1-9][0-9]*$ ]] && (( ${#jobs} < 10 )) || usage

case ${1:-} in
  cmake)
    [[ ${2:-} == --build && -n ${3:-} && $3 != -* ]] || usage
    build=(cmake --build "$3")
    shift 3 ;;
  ninja|./scripts/focused-check.sh|scripts/focused-check.sh)
    build=("$1")
    shift ;;
  *) usage ;;
esac

# A second limit (even after CMake's --) could turn one bounded job into an unlimited build.
for arg in "$@"; do
  case $arg in
    -j*|--jobs*|--parallel*) usage ;;
  esac
  [[ ! $arg =~ ^-[nv]+j ]] || usage
done

lock_dir="${HOME:?HOME must be set}/.cache/ravel"
mkdir -p "$lock_dir"
exec 9>>"$lock_dir/local-heavy.lock"
if ! flock -n 9; then
  echo 'Local build lock unavailable. Defer this build and leave the lock in place.' >&2
  exit 75
fi
# No cleanup on timeout. Leave compatible incremental output for the next attempt.
exec "${build[@]}" -j "$jobs" "$@"
