#!/usr/bin/env bash
# Fast, opt-in local focused checks for Ravel shell iteration before booking scripts/cloud-test.sh.
#
# Builds ravel-shell and ravel-helper-launcher once with bounded parallelism in the local build
# directory, then runs only the chosen offscreen --verify-* gates in fresh, private, throwaway
# HOME/XDG sandboxes with no live session D-Bus and no desktop/display variables.
#
# PARTIAL CHECK ONLY: this helper never replaces scripts/cloud-test.sh, C++ unit tests,
# Cargo tests, desktop/compositor/GPU checks, or independent review.
#
# Usage:
#   scripts/focused-check.sh [OPTIONS] [PRESET...]
#
# Presets:
#   mini-ravel     mini-ravel-move, mini-ravels, mini-ravel-start, link-routing
#   split-view     split-view, tab-drag, motion
#
# Options:
#   --gate NAME        Also run an individual offscreen gate listed in AGENTS.md section 4
#                      (repeatable; e.g. --gate mini-ravels --gate split-view)
#   -j, --jobs N       Bounded build parallelism (default: 2, or RAVEL_FOCUSED_JOBS)
#   --build-dir DIR    CMake build directory (default: build/shell)
#   --logs-dir DIR     Keep build and gate logs in DIR (default: temp dir, kept on failure)
#   --timeout SECS     Per-gate timeout in seconds (default: 600)
#   --no-build         Reuse existing binaries only if present and newer than shell sources
#   --list             Print available presets and AGENTS.md section 4 gates, then exit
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

  # Never touch the caller's live D-Bus session bus or reuse a shared sandbox directory.
  STEP_TAG="focused-check"
  BUS=""
  SANDBOX_DIR=""

  local jobs="${RAVEL_FOCUSED_JOBS:-2}"
  local build_dir="$root/build/shell"
  local logs_dir=""
  local timeout_secs=600
  local no_build=0
  local list_only=0
  local -a presets=()
  local -a extra_gates=()

  usage() {
    sed -n '11,28p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  }

  while [ $# -gt 0 ]; do
    case "$1" in
      mini-ravel|split-view)
        presets+=("$1")
        shift
        ;;
      --gate)
        if [ $# -lt 2 ] || [ -z "$2" ] || [[ "$2" == -* ]]; then
          echo "focused-check: --gate requires a gate name (e.g. --gate split-view)" >&2
          return 2
        fi
        extra_gates+=("$2")
        shift 2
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
      --timeout)
        if [ $# -lt 2 ] || [ -z "$2" ]; then
          echo "focused-check: --timeout requires a positive integer" >&2
          return 2
        fi
        timeout_secs=$2
        shift 2
        ;;
      --no-build)
        no_build=1
        shift
        ;;
      --list)
        list_only=1
        shift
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
        echo "focused-check: unknown preset: $1 (supported presets: mini-ravel, split-view; or use --gate NAME)" >&2
        return 2
        ;;
    esac
  done

  if ! [[ "$jobs" =~ ^[1-9][0-9]*$ ]]; then
    echo "focused-check: invalid --jobs value: '$jobs' (must be a positive integer)" >&2
    return 2
  fi
  if ! [[ "$timeout_secs" =~ ^[1-9][0-9]*$ ]]; then
    echo "focused-check: invalid --timeout value: '$timeout_secs' (must be a positive integer)" >&2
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

  if [ "$list_only" = 1 ]; then
    echo "Presets:"
    echo "  mini-ravel : mini-ravel-move mini-ravels mini-ravel-start link-routing"
    echo "  split-view : split-view tab-drag motion"
    echo
    echo "Offscreen gates from AGENTS.md section 4 (${#known_gates[@]}):"
    printf '  %s\n' "${known_gates[@]}"
    return 0
  fi

  if [ "${#presets[@]}" -eq 0 ] && [ "${#extra_gates[@]}" -eq 0 ]; then
    echo "focused-check: select at least one preset (mini-ravel, split-view) or --gate NAME" >&2
    usage >&2
    return 2
  fi

  is_known_gate() {
    local needle=$1 g
    for g in "${known_gates[@]}"; do
      [ "$g" = "$needle" ] && return 0
    done
    return 1
  }

  local -a raw_gates=()
  local p
  for p in "${presets[@]}"; do
    case "$p" in
      mini-ravel)
        raw_gates+=(mini-ravel-move mini-ravels mini-ravel-start link-routing)
        ;;
      split-view)
        raw_gates+=(split-view tab-drag motion)
        ;;
    esac
  done
  if [ "${#extra_gates[@]}" -gt 0 ]; then
    raw_gates+=("${extra_gates[@]}")
  fi

  # Validate every selected gate against AGENTS.md section 4 and deduplicate in order.
  local -a selected_gates=()
  declare -A seen_gate=()
  local g
  for g in "${raw_gates[@]}"; do
    if ! is_known_gate "$g"; then
      echo "focused-check: unknown or missing gate in AGENTS.md section 4: '$g'" >&2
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

  # ---- build shell and helper once (unless --no-build) ------------------------------------------
  if [ "$no_build" = 0 ]; then
    if ! command -v cmake >/dev/null 2>&1; then
      record "cmake available" FAIL 0 "cmake not found on PATH (enter your dev environment or nix develop first)"
      finish_report
      return 1
    fi

    local need_configure=0
    if [ ! -f "$build_dir/build.ninja" ]; then
      need_configure=1
    elif [ -n "${LADYBIRD_SDK_DIR:-}" ] && ! grep -Fq "$LADYBIRD_SDK_DIR" "$build_dir/build.ninja"; then
      need_configure=1
    fi

    if [ "$need_configure" = 1 ]; then
      configure_invocations=1
      if ! step "cmake configure (shell)" "$logs_dir/cmake-configure.log" \
           run_to_log "$logs_dir/cmake-configure.log" \
           cmake -S "$root/shell" -B "$build_dir" -G Ninja; then
        finish_report
        return 1
      fi
    fi

    build_invocations=1
    if ! step "build ravel-shell + helper (-j$jobs)" "$logs_dir/cmake-build.log" \
         run_to_log "$logs_dir/cmake-build.log" \
         cmake --build "$build_dir" --target ravel-shell ravel-helper-launcher --parallel "$jobs"; then
      finish_report
      return 1
    fi
  fi

  # ---- verify both binaries exist and are not stale relative to shell sources -------------------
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

  if [ "$no_build" = 1 ] && [ -n "${LADYBIRD_SDK_DIR:-}" ] && [ -f "$build_dir/build.ninja" ] \
     && ! grep -Fq "$LADYBIRD_SDK_DIR" "$build_dir/build.ninja"; then
    record "freshness (build.ninja)" FAIL 0 "stale build dir: build.ninja does not match LADYBIRD_SDK_DIR; rerun without --no-build"
    finish_report
    return 1
  fi

  local -a shell_inputs=()
  local path
  for path in "$root/shell/src" "$root/shell/qml" "$root/shell/shaders" "$root/shell/fonts"; do
    [ -e "$path" ] && shell_inputs+=("$path")
  done
  if [ "$no_build" = 1 ]; then
    for path in "$root/shell/cmake" "$root/shell/CMakeLists.txt"; do
      [ -e "$path" ] && shell_inputs+=("$path")
    done
  fi

  local stale=""
  if [ "${#shell_inputs[@]}" -gt 0 ]; then
    stale=$(find "${shell_inputs[@]}" -type f ! -name '*.swp' ! -name '*~' -newer "$shell_bin" -print -quit 2>/dev/null)
  fi
  if [ -n "$stale" ]; then
    record "freshness (ravel-shell)" FAIL 0 "stale binary: older than ${stale#"$root"/}; rebuild required"
    finish_report
    return 1
  fi

  if [ -f "$root/shell/tools/ravel-helper-launcher.c" ]; then
    stale=$(find "$root/shell/tools/ravel-helper-launcher.c" -newer "$helper_bin" -print -quit 2>/dev/null)
    if [ -n "$stale" ]; then
      record "freshness (ravel-helper-launcher)" FAIL 0 "stale binary: older than ${stale#"$root"/}; rebuild required"
      finish_report
      return 1
    fi
  fi

  # ---- narrow runtime-only env allowlist (never desktop, bus, or user profile) ------------------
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

  # shellcheck disable=SC2329 # called indirectly via step()
  run_gate() {
    local log=$1 gate=$2 rc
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
      if [ -n "$(fail_names "$log")" ] || grep -q -E 'failures=[1-9][0-9]*|FAILED \([1-9]' "$log" 2>/dev/null; then
        printf 'FAIL verify-%s: exited 0 with failure lines in log\n' "$gate" >> "$log"
        return 1
      fi
    fi
    return "$rc"
  }

  for g in "${selected_gates[@]}"; do
    gates_run=$((gates_run + 1))
    if EXTRA_ENV="$SHELL_ENV" STEP_TIMEOUT="$timeout_secs" RETRY_TIMING=0 \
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
