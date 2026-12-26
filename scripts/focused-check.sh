#!/usr/bin/env bash
# Fast, opt-in local focused checks for Ravel shell iteration before booking scripts/cloud-test.sh.
#
# Verifies the build directory matches this checkout and current Ladybird SDK, builds ravel-shell
# and ravel-helper-launcher once with bounded jobs, and runs only the chosen preset's offscreen
# --verify-* gates in fresh private HOME/XDG sandboxes with no live session bus or desktop.
#
# PARTIAL CHECK ONLY: never replaces scripts/cloud-test.sh, C++ unit tests, Cargo tests,
# desktop/compositor/GPU checks, or independent review.
#
# Usage:
#   scripts/focused-check.sh [OPTIONS] PRESET [PRESET...]
#
# Presets:
#   mini-ravel     mini-ravel-move, mini-ravels, mini-ravel-start, link-routing
#   split-view     split-view, tab-drag, motion
#
# Options:
#   -j, --jobs N       Bounded build parallelism (default: 2)
#   --build-dir DIR    CMake build directory (default: build/shell)
#   --logs-dir DIR     Keep build and gate logs in DIR (default: temp dir, kept on failure)
#   -h, --help         Show this help
set -uo pipefail

# Everything runs inside main(), so editing this file during a run cannot change what runs.
main() {
  local root
  root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)

  local steps_lib="$root/scripts/lib/test-steps.sh"
  if [ ! -r "$steps_lib" ]; then
    echo "focused-check: missing shared step library: $steps_lib" >&2
    return 2
  fi
  # shellcheck source=scripts/lib/test-steps.sh
  . "$steps_lib"

  # Lock down shared step-runner state so ambient environment cannot enable retries,
  # leak a live D-Bus session bus, reuse a sandbox, or alter timeouts.
  STEP_TAG="focused-check"
  BUS=""
  SANDBOX_DIR=""
  RETRY_TIMING=0
  GATE_RETRY_TIMING=0
  RESULTS_TSV=""
  LOGS_ROOT=""
  EXTRA_ENV=""
  STEP_TIMEOUT=600

  local jobs=2
  local build_dir="$root/build/shell"
  local logs_dir=""
  local -a presets=()

  usage() {
    sed -n '11,22p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  }

  while [ $# -gt 0 ]; do
    case "$1" in
      mini-ravel|split-view)
        presets+=("$1")
        shift
        ;;
      -j|--jobs)
        if [ $# -lt 2 ] || [ -z "$2" ]; then
          echo "focused-check: $1 requires a positive integer" >&2
          return 2
        fi
        jobs=$2
        shift 2
        ;;
      --build-dir)
        if [ $# -lt 2 ] || [ -z "$2" ]; then
          echo "focused-check: --build-dir requires a directory path" >&2
          return 2
        fi
        build_dir=$2
        shift 2
        ;;
      --logs-dir)
        if [ $# -lt 2 ] || [ -z "$2" ]; then
          echo "focused-check: --logs-dir requires a directory path" >&2
          return 2
        fi
        logs_dir=$2
        shift 2
        ;;
      -h|--help)
        usage
        return 0
        ;;
      -*)
        echo "focused-check: unknown option: $1" >&2
        return 2
        ;;
      *)
        echo "focused-check: unknown preset: $1 (supported presets: mini-ravel, split-view)" >&2
        return 2
        ;;
    esac
  done

  if ! [[ "$jobs" =~ ^[1-9][0-9]*$ ]]; then
    echo "focused-check: invalid --jobs value: '$jobs' (must be a positive integer)" >&2
    return 2
  fi
  if [ "${#presets[@]}" -eq 0 ]; then
    echo "focused-check: select at least one preset (mini-ravel, split-view)" >&2
    usage >&2
    return 2
  fi

  local agents_md="$root/AGENTS.md"
  if [ ! -r "$agents_md" ]; then
    echo "focused-check: missing $agents_md; cannot verify gate names" >&2
    return 2
  fi
  local section4
  section4=$(mktemp "${TMPDIR:-/tmp}/ravel-focused-s4-XXXXXX") || return 2
  sed -n '/^## 4\./,/^## 5\./p' "$agents_md" > "$section4"
  local -a known_gates=()
  mapfile -t known_gates < <(shell_gates "$section4")
  rm -f "$section4"
  if [ "${#known_gates[@]}" -eq 0 ]; then
    echo "focused-check: no --verify-* gates found in AGENTS.md section 4" >&2
    return 2
  fi

  is_known_gate() {
    local needle=$1 g
    for g in "${known_gates[@]}"; do
      [ "$g" = "$needle" ] && return 0
    done
    return 1
  }

  # Expand presets into an ordered, deduplicated list of gates and verify each exists in AGENTS.md.
  local -a raw_gates=()
  local p
  for p in "${presets[@]}"; do
    case "$p" in
      mini-ravel) raw_gates+=(mini-ravel-move mini-ravels mini-ravel-start link-routing) ;;
      split-view) raw_gates+=(split-view tab-drag motion) ;;
    esac
  done

  local -a selected_gates=()
  declare -A seen_gate=()
  local g
  for g in "${raw_gates[@]}"; do
    if ! is_known_gate "$g"; then
      echo "focused-check: missing gate in AGENTS.md section 4: '$g'" >&2
      return 2
    fi
    if [ -z "${seen_gate[$g]:-}" ]; then
      seen_gate[$g]=1
      selected_gates+=("$g")
    fi
  done

  FOCUSED_TEMP_LOGS=0
  FOCUSED_LOGS_DIR=$logs_dir
  if [ -z "$FOCUSED_LOGS_DIR" ]; then
    FOCUSED_LOGS_DIR=$(mktemp -d "${TMPDIR:-/tmp}/ravel-focused-check-XXXXXX") || return 2
    FOCUSED_TEMP_LOGS=1
  else
    mkdir -p "$FOCUSED_LOGS_DIR" || return 2
  fi
  logs_dir=$FOCUSED_LOGS_DIR

  # shellcheck disable=SC2329 # called via trap EXIT
  cleanup() {
    if [ "${FOCUSED_TEMP_LOGS:-0}" = 1 ] && [ "${FAILED:-1}" = 0 ] && [ -n "${FOCUSED_LOGS_DIR:-}" ]; then
      rm -rf "$FOCUSED_LOGS_DIR"
    fi
  }
  trap cleanup EXIT

  local configure_invocations=0
  local build_invocations=0
  local gates_run=0
  local gates_passed=0
  local gates_failed=0

  echo "[focused-check] PARTIAL CHECK ONLY: running ${#selected_gates[@]} selected offscreen gate(s): ${selected_gates[*]}"
  echo "[focused-check] Scope: fast local iteration only. Does NOT replace scripts/cloud-test.sh,"
  echo "[focused-check] C++ unit tests, Cargo tests, desktop/GPU checks, or independent review."

  # shellcheck disable=SC2329 # called indirectly via step()
  run_to_log() {
    local log=$1
    shift
    "$@" > "$log" 2>&1
  }

  finish_report() {
    echo
    results_table
    echo
    echo "[focused-check] summary: builds=$build_invocations (configure=$configure_invocations, jobs=$jobs), gates=$gates_run (passed=$gates_passed, failed=$gates_failed), failures=$FAILED"
    echo "[focused-check] PARTIAL CHECK ONLY: run scripts/cloud-test.sh on the final exact commit before review."
    if [ "$FAILED" -gt 0 ]; then
      echo "[focused-check] failure logs kept in: $logs_dir"
    fi
  }

  # ---- verify CMake build dir belongs to this checkout and current SDK, then build once ---------
  if ! command -v cmake >/dev/null 2>&1; then
    record "cmake available" FAIL 0 "cmake not found on PATH (enter your dev environment or nix develop first)"
    finish_report
    return 1
  fi

  local expected_src
  expected_src=$(readlink -f "$root/shell")
  local expected_sdk="${LADYBIRD_SDK_DIR:-${LADYBIRD_PREFIX:-}}"
  local expected_sdk_real=""
  if [ -n "$expected_sdk" ]; then
    expected_sdk_real=$(readlink -f "$expected_sdk" 2>/dev/null || printf '%s' "$expected_sdk")
  fi

  cache_matches_checkout() {
    local cache="$build_dir/CMakeCache.txt"
    [ -f "$cache" ] || return 1
    local cached_src cached_src_real
    cached_src=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$cache" | head -n 1)
    [ -n "$cached_src" ] || return 1
    cached_src_real=$(readlink -f "$cached_src" 2>/dev/null || printf '%s' "$cached_src")
    [ "$cached_src_real" = "$expected_src" ]
  }

  ninja_matches_sdk() {
    local ninja_file="$build_dir/build.ninja"
    [ -f "$ninja_file" ] || return 1
    [ -z "$expected_sdk" ] && return 0
    grep -Fq "$expected_sdk" "$ninja_file" || { [ -n "$expected_sdk_real" ] && grep -Fq "$expected_sdk_real" "$ninja_file"; }
  }

  if [ -f "$build_dir/CMakeCache.txt" ]; then
    if ! cache_matches_checkout; then
      local foreign_src
      foreign_src=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$build_dir/CMakeCache.txt" | head -n 1)
      record "cmake build dir" FAIL 0 "belongs to different checkout (${foreign_src:-unknown} != $expected_src)"
      finish_report
      return 1
    fi
  elif [ -f "$build_dir/build.ninja" ] || [ -e "$build_dir/ravel-shell" ] || [ -e "$build_dir/ravel-helper-launcher" ]; then
    record "cmake build dir" FAIL 0 "existing build dir lacks CMakeCache.txt; cannot verify source checkout"
    finish_report
    return 1
  fi

  local need_configure=0
  if [ ! -f "$build_dir/CMakeCache.txt" ] || [ ! -f "$build_dir/build.ninja" ]; then
    need_configure=1
  elif ! ninja_matches_sdk; then
    need_configure=1
  fi

  if [ "$need_configure" = 1 ]; then
    configure_invocations=1
    local -a cmake_cfg=(cmake -S "$expected_src" -B "$build_dir" -G Ninja)
    if [ -n "$expected_sdk" ]; then
      cmake_cfg+=("-DRAVEL_LADYBIRD_SDK_DIR=$expected_sdk")
    fi
    if ! RETRY_TIMING=0 step "cmake configure (shell)" "$logs_dir/cmake-configure.log" \
         run_to_log "$logs_dir/cmake-configure.log" "${cmake_cfg[@]}"; then
      finish_report
      return 1
    fi
    if ! cache_matches_checkout; then
      record "cmake build dir" FAIL 0 "configure did not record expected source dir ($expected_src)"
      finish_report
      return 1
    fi
    if ! ninja_matches_sdk; then
      record "cmake build dir" FAIL 0 "configure did not record current Ladybird SDK ($expected_sdk)"
      finish_report
      return 1
    fi
  fi

  build_invocations=1
  if ! RETRY_TIMING=0 step "build ravel-shell + helper (-j$jobs)" "$logs_dir/cmake-build.log" \
       run_to_log "$logs_dir/cmake-build.log" \
       cmake --build "$build_dir" --target ravel-shell ravel-helper-launcher --parallel "$jobs"; then
    finish_report
    return 1
  fi

  local shell_bin="$build_dir/ravel-shell"
  local helper_bin="$build_dir/ravel-helper-launcher"
  if [ ! -x "$shell_bin" ]; then
    record "binary ravel-shell" FAIL 0 "missing or not executable: $shell_bin"
    finish_report
    return 1
  fi
  if [ ! -x "$helper_bin" ]; then
    record "binary ravel-helper-launcher" FAIL 0 "missing or not executable: $helper_bin"
    finish_report
    return 1
  fi

  # ---- narrow runtime-only env allowlist (never desktop, bus, profile, or gate filters) ---------
  local -a forward_env=()
  local var
  for var in QT_PLUGIN_PATH QML_IMPORT_PATH QML2_IMPORT_PATH \
             FONTCONFIG_FILE FONTCONFIG_PATH \
             LADYBIRD_PREFIX LADYBIRD_SDK_DIR LADYBIRD_LIB_DIR LADYBIRD_LIBEXEC_DIR \
             RAVEL_CONTENT_BLOCKER_LISTS_DIR LD_LIBRARY_PATH RAVEL_CLI_BIN; do
    if [ -n "${!var:-}" ]; then
      forward_env+=("$var=${!var}")
    fi
  done

  # Exact positive completion summary required for each supported gate.
  # shellcheck disable=SC2329 # called inside run_gate via step()
  gate_pass_regex() {
    case "$1" in
      mini-ravel-move)  printf '%s' '^ravel-shell: verify-mini-ravel-move summary: passes=[1-9][0-9]* failures=0$' ;;
      mini-ravels)      printf '%s' '^ravel-shell: verify-mini-ravels summary: passes=[1-9][0-9]* failures=0$' ;;
      mini-ravel-start) printf '%s' '^ravel-shell: verify-mini-ravel-start OK \([1-9][0-9]*/[1-9][0-9]* checks passed\)$' ;;
      link-routing)     printf '%s' '^ravel-shell: verify-link-routing PASSED$' ;;
      split-view)       printf '%s' '^ravel-shell: verify-split-view OK \([1-9][0-9]* checks passed, warnings=0\)$' ;;
      tab-drag)         printf '%s' '^ravel-shell: verify-tab-drag OK \([1-9][0-9]* checks passed, warnings=0\)$' ;;
      motion)           printf '%s' '^verify-motion: all checks passed$' ;;
      *) return 1 ;;
    esac
  }

  # shellcheck disable=SC2329 # called indirectly via step()
  run_gate() {
    local log=$1 gate=$2 rc pass_re
    pass_re=$(gate_pass_regex "$gate") || {
      printf 'FAIL verify-%s: unsupported gate (no positive completion pattern)\n' "$gate" >> "$log"
      return 1
    }
    if [ "${#forward_env[@]}" -gt 0 ]; then
      sandbox_run "$log" env "${forward_env[@]}" "$shell_bin" "--verify-$gate"
    else
      sandbox_run "$log" "$shell_bin" "--verify-$gate"
    fi
    rc=$?
    if [ "$rc" = 0 ]; then
      if [ ! -s "$log" ]; then
        printf 'FAIL verify-%s: empty gate output (check did not report pass)\n' "$gate" >> "$log"
        return 1
      fi
      if [ -n "$(fail_names "$log")" ] || grep -q -E 'failures=[1-9][0-9]*|FAILED \([1-9]|^ravel-shell: verify-[a-z0-9-]+ FAILED' "$log" 2>/dev/null; then
        printf 'FAIL verify-%s: exited 0 with failure lines in log\n' "$gate" >> "$log"
        return 1
      fi
      if ! grep -q -E "$pass_re" "$log" 2>/dev/null; then
        printf 'FAIL verify-%s: missing positive completion summary\n' "$gate" >> "$log"
        return 1
      fi
    fi
    return "$rc"
  }

  for g in "${selected_gates[@]}"; do
    gates_run=$((gates_run + 1))
    if EXTRA_ENV="$SHELL_ENV" STEP_TIMEOUT=600 RETRY_TIMING=0 \
       step "--verify-$g" "$logs_dir/verify-$g.log" run_gate "$logs_dir/verify-$g.log" "$g"; then
      gates_passed=$((gates_passed + 1))
    else
      gates_failed=$((gates_failed + 1))
    fi
  done

  finish_report
  [ "$FAILED" = 0 ]
}

main "$@"; exit $?
