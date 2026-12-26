#!/usr/bin/env bash
# Offline regression tests for scripts/focused-check.sh (RAV-402), using fakes and an isolated
# fixture checkout: no real CMake/C++ build, no cloud calls, no nix calls, no live sites, no
# desktop or user profile access.
#   scripts/tests/focused-check.sh
set -uo pipefail

main() {
  local src_root
  src_root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)

  TEST_TMP=$(readlink -f "$(mktemp -d "${TMPDIR:-/tmp}/ravel-focused-check-test-XXXXXX")") || return 70
  trap 'rm -rf "${TEST_TMP:-}"' EXIT
  local t=$TEST_TMP

  local failures=0
  pass() { echo "PASS: $*"; }
  fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
  check() {
    local name=$1; shift
    if "$@"; then pass "$name"; else fail "$name"; fi
  }

  # ---- isolated fixture checkout with the real helper, test-steps.sh and AGENTS.md --------------
  local repo="$t/ravel"
  mkdir -p "$repo/scripts/lib" "$repo/shell/src" "$repo/shell/qml" "$repo/shell/shaders" \
           "$repo/shell/fonts" "$repo/shell/cmake" "$repo/shell/tools"
  cp "$src_root/scripts/focused-check.sh" "$repo/scripts/"
  chmod +x "$repo/scripts/focused-check.sh"
  cp "$src_root/scripts/lib/test-steps.sh" "$repo/scripts/lib/"
  cp "$src_root/AGENTS.md" "$repo/AGENTS.md"
  printf 'project(ravel-shell)\n' > "$repo/shell/CMakeLists.txt"
  printf 'int main() { return 0; }\n' > "$repo/shell/src/main.cpp"
  printf 'import QtQuick\nItem {}\n' > "$repo/shell/qml/Main.qml"
  printf 'int main() { return 0; }\n' > "$repo/shell/tools/ravel-helper-launcher.c"

  # Set fixture source timestamps in the past so newly created fake binaries are deterministically newer.
  find "$repo/shell" -type f -exec touch -d '5 minutes ago' {} +

  # ---- fake tools on PATH: cmake builds fake binaries; cloud/nix tools fail if ever touched -----
  local fakes="$t/bin"
  local rec="$t/records"
  mkdir -p "$fakes" "$rec"

  local forbidden
  for forbidden in ssh gcloud runic-cloud-build nix; do
    cat > "$fakes/$forbidden" <<EOF
#!/usr/bin/env bash
printf '%s %s\n' "$forbidden" "\$*" >> "$rec/forbidden.log"
echo "FORBIDDEN TOOL CALLED: $forbidden \$*" >&2
exit 99
EOF
    chmod +x "$fakes/$forbidden"
  done

  # Fake cmake records configure/build invocations and emits fake ravel-shell + ravel-helper-launcher.
  cat > "$fakes/cmake" <<'EOF'
#!/usr/bin/env bash
set -uo pipefail
rec=${FAKE_REC:?}
printf 'cmake %s\n' "$*" >> "$rec/cmake.log"

if [ "${1:-}" = "-S" ]; then
  bdir=""
  while [ $# -gt 0 ]; do
    case "$1" in
      -B) bdir=$2; shift 2 ;;
      *) shift ;;
    esac
  done
  printf 'configure %s\n' "$bdir" >> "$rec/configure.log"
  [ "${FAKE_CONFIGURE_FAIL:-0}" = 1 ] && { echo "fake cmake configure failure"; exit 1; }
  mkdir -p "$bdir"
  printf '# fake ninja\n# LADYBIRD_SDK_DIR=%s\n' "${LADYBIRD_SDK_DIR:-default}" > "$bdir/build.ninja"
  echo "Configuring done"
  exit 0
fi

if [ "${1:-}" = "--build" ]; then
  bdir=${2:-}
  printf 'build %s\n' "$*" >> "$rec/build.log"
  [ "${FAKE_BUILD_FAIL:-0}" = 1 ] && { echo "fake cmake build failure"; exit 1; }
  mkdir -p "$bdir"

  if [ "${FAKE_SKIP_UPDATE_SHELL:-0}" != 1 ] && [ "${FAKE_OMIT_SHELL:-0}" != 1 ]; then
    cat > "$bdir/ravel-shell" <<SHELL_EOF
#!/usr/bin/env bash
set -uo pipefail
rec="$rec"
gate="\${1#--verify-}"
printf '%s\n' "\$gate" >> "\$rec/gates.log"
printf 'gate=%s|HOME=%s|XDG_CONFIG_HOME=%s|XDG_DATA_HOME=%s|XDG_STATE_HOME=%s|XDG_CACHE_HOME=%s|XDG_RUNTIME_DIR=%s|QT_QPA_PLATFORM=%s|DBUS=%s|DISPLAY=%s|WAYLAND=%s|DESKTOP=%s|SWAY=%s|NIRI=%s|HYPR=%s|MPRIS=%s|HYPR_IPC=%s\n' \
  "\$gate" "\${HOME:-}" "\${XDG_CONFIG_HOME:-}" "\${XDG_DATA_HOME:-}" "\${XDG_STATE_HOME:-}" \
  "\${XDG_CACHE_HOME:-}" "\${XDG_RUNTIME_DIR:-}" "\${QT_QPA_PLATFORM:-}" \
  "\${DBUS_SESSION_BUS_ADDRESS:-}" "\${DISPLAY:-}" "\${WAYLAND_DISPLAY:-}" \
  "\${XDG_CURRENT_DESKTOP:-}" "\${SWAYSOCK:-}" "\${NIRI_SOCKET:-}" \
  "\${HYPRLAND_INSTANCE_SIGNATURE:-}" "\${RAVEL_DISABLE_MPRIS:-}" \
  "\${RAVEL_DISABLE_HYPRLAND_PIP_IPC:-}" >> "\$rec/env.log"

# Prove each gate starts with clean browsing state and write dirty files inside its sandbox.
if [ -e "\$HOME/.dirty-sentinel" ] || [ -e "\$XDG_CONFIG_HOME/ravel/state.toml" ] || [ -e "\$XDG_DATA_HOME/ravel/tabs.json" ]; then
  echo "FAIL dirty-state (pre-existing browsing state found in sandbox)"
  exit 1
fi
mkdir -p "\$XDG_CONFIG_HOME/ravel" "\$XDG_DATA_HOME/ravel"
printf 'dirty=%s\n' "\$gate" > "\$HOME/.dirty-sentinel"
printf 'dirty=1\n' > "\$XDG_CONFIG_HOME/ravel/state.toml"
printf '{"tabs":["dirty"]}\n' > "\$XDG_DATA_HOME/ravel/tabs.json"

mode=\$(cat "\$rec/gate-mode-\$gate" 2>/dev/null || echo pass)
case "\$mode" in
  pass)
    echo "ravel-shell: verify-\$gate OK (all checks passed)"
    exit 0
    ;;
  fail)
    echo "ravel-shell: verify-\$gate [2.fake-assertion] FAIL (simulated regression)"
    echo "ravel-shell: verify-\$gate FAILED (1 check(s) failed)"
    exit 1
    ;;
  crash)
    echo "ravel-shell: verify-\$gate [1.setup] FAIL (boom)"
    exit 139
    ;;
  empty-zero)
    exit 0
    ;;
  fail-zero)
    echo "FAIL 4.hidden-failure (exited zero wrongly)"
    exit 0
    ;;
  *)
    echo "unknown fake mode: \$mode" >&2
    exit 1
    ;;
esac
SHELL_EOF
    chmod +x "$bdir/ravel-shell"
  fi

  if [ "${FAKE_OMIT_HELPER:-0}" != 1 ]; then
    printf '#!/usr/bin/env bash\nexit 0\n' > "$bdir/ravel-helper-launcher"
    chmod +x "$bdir/ravel-helper-launcher"
  fi
  echo "Build succeeded"
  exit 0
fi

echo "unexpected cmake args: $*" >&2
exit 1
EOF
  chmod +x "$fakes/cmake"

  # Caller profile & hostile desktop environment that must NEVER be touched or inherited.
  local caller_home="$t/caller-home"
  local caller_xdg="$t/caller-xdg"
  local caller_sb="$t/caller-shared-sb"
  mkdir -p "$caller_home" "$caller_xdg"/{config,data,state,cache,run} "$caller_sb"
  printf 'caller-profile\n' > "$caller_home/keep.txt"
  printf 'caller-config\n' > "$caller_xdg/config/keep.toml"

  reset_records() {
    rm -f "$rec"/cmake.log "$rec"/configure.log "$rec"/build.log "$rec"/gates.log \
          "$rec"/env.log "$rec"/forbidden.log "$rec"/gate-mode-*
  }

  count_lines() {
    [ -f "$1" ] && wc -l < "$1" | tr -d ' ' || echo 0
  }

  run_helper() {
    local -a extra=()
    while [ $# -gt 0 ] && [[ "$1" == *=* ]]; do
      extra+=("$1")
      shift
    done
    env PATH="$fakes:$PATH" \
      FAKE_REC="$rec" \
      HOME="$caller_home" \
      XDG_CONFIG_HOME="$caller_xdg/config" \
      XDG_DATA_HOME="$caller_xdg/data" \
      XDG_STATE_HOME="$caller_xdg/state" \
      XDG_CACHE_HOME="$caller_xdg/cache" \
      XDG_RUNTIME_DIR="$caller_xdg/run" \
      DISPLAY=":99" \
      WAYLAND_DISPLAY="wayland-99" \
      XDG_CURRENT_DESKTOP="Hyprland" \
      SWAYSOCK="/tmp/fake-sway.sock" \
      NIRI_SOCKET="/tmp/fake-niri.sock" \
      HYPRLAND_INSTANCE_SIGNATURE="fake-hypr" \
      DBUS_SESSION_BUS_ADDRESS="unix:path=/tmp/fake-live-bus" \
      BUS="/tmp/fake-live-bus" \
      SANDBOX_DIR="$caller_sb" \
      "${extra[@]}" \
      "$repo/scripts/focused-check.sh" "$@"
  }

  local bdir="$t/build-shell"
  local out="$t/out.txt"
  local rc

  # ---- 1. mini-ravel preset: 1 configure, 1 build (-j2), 4 exact gates --------------------------
  reset_records
  run_helper --build-dir "$bdir" mini-ravel > "$out" 2>&1; rc=$?
  check "mini-ravel exits 0 (got $rc)" [ "$rc" = 0 ]
  check "mini-ravel configures once on fresh build dir" [ "$(count_lines "$rec/configure.log")" = 1 ]
  check "mini-ravel builds once" [ "$(count_lines "$rec/build.log")" = 1 ]
  check "mini-ravel builds shell + helper with default -j2" grep -q -- '--target ravel-shell ravel-helper-launcher --parallel 2' "$rec/build.log"
  check "mini-ravel runs exactly 4 gates" [ "$(count_lines "$rec/gates.log")" = 4 ]
  check "mini-ravel runs move, list, start, link-routing in order" \
    [ "$(paste -sd ',' "$rec/gates.log")" = "mini-ravel-move,mini-ravels,mini-ravel-start,link-routing" ]
  check "mini-ravel prints PARTIAL CHECK ONLY banner" grep -q 'PARTIAL CHECK ONLY' "$out"
  check "mini-ravel prints full cloud-test reminder" grep -q 'scripts/cloud-test.sh' "$out"
  check "mini-ravel summary prints exact build/gate counts" grep -q 'builds=1 (configure=1, jobs=2), gates=4 (passed=4, failed=0), failures=0' "$out"

  # ---- 2. Isolation, no live bus/desktop, no dirty browsing state, no cloud/nix -----------------
  local env_ok=1
  local -A seen_homes=()
  local _gate h xc xd xs xca xr qt dbus disp way desk sway niri hypr mpris hipc
  while IFS='|' read -r _gate h xc xd xs xca xr qt dbus disp way desk sway niri hypr mpris hipc; do
    h=${h#HOME=}; xc=${xc#XDG_CONFIG_HOME=}; xd=${xd#XDG_DATA_HOME=}
    xs=${xs#XDG_STATE_HOME=}; xca=${xca#XDG_CACHE_HOME=}; xr=${xr#XDG_RUNTIME_DIR=}
    qt=${qt#QT_QPA_PLATFORM=}; dbus=${dbus#DBUS=}; disp=${disp#DISPLAY=}
    way=${way#WAYLAND=}; desk=${desk#DESKTOP=}; sway=${sway#SWAY=}
    niri=${niri#NIRI=}; hypr=${hypr#HYPR=}; mpris=${mpris#MPRIS=}; hipc=${hipc#HYPR_IPC=}
    [ "$qt" = "offscreen" ] || env_ok=0
    [ "$dbus" = "disabled:" ] || env_ok=0
    [ -z "$disp" ] && [ -z "$way" ] && [ -z "$desk" ] && [ -z "$sway" ] && [ -z "$niri" ] && [ -z "$hypr" ] || env_ok=0
    [ "$mpris" = "1" ] && [ "$hipc" = "1" ] || env_ok=0
    case "$h" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    case "$xc" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    case "$xd" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    case "$xs" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    case "$xca" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    case "$xr" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    # Each gate must have its own unique HOME and its throwaway sandbox must be cleaned up.
    [ -z "${seen_homes[$h]:-}" ] || env_ok=0
    seen_homes[$h]=1
    [ ! -e "$(dirname "$h")" ] || env_ok=0
  done < "$rec/env.log"
  check "each gate ran offscreen, no live bus/desktop, fresh unique HOME/XDG, cleaned up" [ "$env_ok" = 1 ]
  check "caller HOME untouched (only keep.txt)" [ "$(find "$caller_home" -mindepth 1 | wc -l | tr -d ' ')" = 1 ]
  check "caller XDG untouched (only keep.toml)" [ "$(find "$caller_xdg" -type f | wc -l | tr -d ' ')" = 1 ]
  check "caller shared SANDBOX_DIR ignored and empty" [ "$(find "$caller_sb" -mindepth 1 | wc -l | tr -d ' ')" = 0 ]
  check "zero cloud or nix tool invocations" [ "$(count_lines "$rec/forbidden.log")" = 0 ]

  # ---- 3. split-view preset: reuses configured build dir, bounded --jobs 3, 3 exact gates -------
  reset_records
  run_helper --build-dir "$bdir" --jobs 3 split-view > "$out" 2>&1; rc=$?
  check "split-view exits 0 (got $rc)" [ "$rc" = 0 ]
  check "split-view skips redundant configure when build.ninja exists" [ "$(count_lines "$rec/configure.log")" = 0 ]
  check "split-view builds once with --parallel 3" grep -q -- '--parallel 3' "$rec/build.log"
  check "split-view runs exactly 3 gates" [ "$(count_lines "$rec/gates.log")" = 3 ]
  check "split-view runs split-view, tab-drag, motion in order" \
    [ "$(paste -sd ',' "$rec/gates.log")" = "split-view,tab-drag,motion" ]

  # ---- 4. Both presets together + deduplication: 1 build, 7 unique gates ------------------------
  reset_records
  run_helper --build-dir "$bdir" mini-ravel split-view --gate split-view > "$out" 2>&1; rc=$?
  check "mini-ravel + split-view together exits 0 (got $rc)" [ "$rc" = 0 ]
  check "both presets together build shell and helper only once" [ "$(count_lines "$rec/build.log")" = 1 ]
  check "both presets together run 7 deduplicated gates" [ "$(count_lines "$rec/gates.log")" = 7 ]
  check "both presets together preserve exact order" \
    [ "$(paste -sd ',' "$rec/gates.log")" = "mini-ravel-move,mini-ravels,mini-ravel-start,link-routing,split-view,tab-drag,motion" ]
  check "both presets summary reports builds=1, gates=7" grep -q 'builds=1 (configure=0, jobs=2), gates=7 (passed=7, failed=0), failures=0' "$out"

  # ---- 5. Individual --gate selection -----------------------------------------------------------
  reset_records
  run_helper --build-dir "$bdir" --gate mini-ravels --gate tab-drag > "$out" 2>&1; rc=$?
  check "individual --gate selection exits 0 (got $rc)" [ "$rc" = 0 ]
  check "individual --gate runs only chosen 2 gates" [ "$(paste -sd ',' "$rec/gates.log")" = "mini-ravels,tab-drag" ]

  # ---- 6. Failure semantics: failed check, crash, empty-zero, fail-zero -------------------------
  reset_records
  echo fail > "$rec/gate-mode-tab-drag"
  local fail_logs="$t/fail-logs"
  run_helper --build-dir "$bdir" --logs-dir "$fail_logs" split-view > "$out" 2>&1; rc=$?
  check "failed gate causes non-zero exit (got $rc)" [ "$rc" = 1 ]
  check "failed gate still runs all 3 selected gates" [ "$(count_lines "$rec/gates.log")" = 3 ]
  check "failed gate names the failing check in table" grep -q '1 failed: 2\.fake-assertion' "$out"
  check "failed gate keeps log file" [ -s "$fail_logs/verify-tab-drag.log" ]
  check "failed gate summary shows passed=2, failed=1" grep -q 'gates=3 (passed=2, failed=1), failures=1' "$out"

  reset_records
  echo crash > "$rec/gate-mode-split-view"
  run_helper --build-dir "$bdir" --gate split-view > "$out" 2>&1; rc=$?
  check "crashing gate exits 1 (got $rc)" [ "$rc" = 1 ]
  check "crashing gate is classified as CRASH (SIGSEGV)" grep -q 'CRASH.*exit 139 (SIGSEGV)' "$out"

  reset_records
  echo empty-zero > "$rec/gate-mode-motion"
  run_helper --build-dir "$bdir" --gate motion > "$out" 2>&1; rc=$?
  check "empty-output exit-0 gate fails (got $rc)" [ "$rc" = 1 ]
  check "empty-output gate explains empty output" grep -q 'empty gate output' "$out"

  reset_records
  echo fail-zero > "$rec/gate-mode-mini-ravels"
  run_helper --build-dir "$bdir" --gate mini-ravels > "$out" 2>&1; rc=$?
  check "exit-0 gate with FAIL line fails (got $rc)" [ "$rc" = 1 ]
  check "exit-0 gate with FAIL line reports failing check" grep -q '4\.hidden-failure' "$out"

  # ---- 7. Build failure, missing binaries, stale unchecked binaries -----------------------------
  reset_records
  run_helper FAKE_BUILD_FAIL=1 --build-dir "$bdir" mini-ravel > "$out" 2>&1; rc=$?
  check "build failure exits 1 (got $rc)" [ "$rc" = 1 ]
  check "build failure runs 0 gates (never tests stale binary)" [ "$(count_lines "$rec/gates.log")" = 0 ]

  local bdir_no_helper="$t/build-no-helper"
  reset_records
  run_helper FAKE_OMIT_HELPER=1 --build-dir "$bdir_no_helper" mini-ravel > "$out" 2>&1; rc=$?
  check "missing ravel-helper-launcher exits 1 (got $rc)" [ "$rc" = 1 ]
  check "missing ravel-helper-launcher runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]
  check "missing ravel-helper-launcher is named" grep -q 'binary ravel-helper-launcher.*FAIL' "$out"

  local bdir_no_shell="$t/build-no-shell"
  reset_records
  run_helper FAKE_OMIT_SHELL=1 --build-dir "$bdir_no_shell" mini-ravel > "$out" 2>&1; rc=$?
  check "missing ravel-shell exits 1 (got $rc)" [ "$rc" = 1 ]
  check "missing ravel-shell runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]

  # Fresh --no-build succeeds with 0 builds.
  reset_records
  run_helper --build-dir "$bdir" --no-build --gate split-view > "$out" 2>&1; rc=$?
  check "fresh --no-build exits 0 (got $rc)" [ "$rc" = 0 ]
  check "fresh --no-build invokes 0 builds" [ "$(count_lines "$rec/build.log")" = 0 ]
  check "fresh --no-build runs 1 gate" [ "$(count_lines "$rec/gates.log")" = 1 ]

  # Stale ravel-shell (--no-build) fails with 0 gates.
  touch -d '+5 seconds' "$repo/shell/src/main.cpp"
  reset_records
  run_helper --build-dir "$bdir" --no-build --gate split-view > "$out" 2>&1; rc=$?
  check "stale ravel-shell under --no-build exits 1 (got $rc)" [ "$rc" = 1 ]
  check "stale ravel-shell runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]
  check "stale ravel-shell names the newer source file" grep -q 'stale binary: older than shell/src/main.cpp' "$out"

  # Stale ravel-shell even after a broken build that did not update ravel-shell fails with 0 gates.
  reset_records
  run_helper FAKE_SKIP_UPDATE_SHELL=1 --build-dir "$bdir" --gate split-view > "$out" 2>&1; rc=$?
  check "unchanged stale ravel-shell after build exits 1 (got $rc)" [ "$rc" = 1 ]
  check "unchanged stale ravel-shell runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]
  touch -d '5 minutes ago' "$repo/shell/src/main.cpp"

  # Stale ravel-helper-launcher (--no-build) fails with 0 gates.
  touch -d '+5 seconds' "$repo/shell/tools/ravel-helper-launcher.c"
  reset_records
  run_helper --build-dir "$bdir" --no-build --gate split-view > "$out" 2>&1; rc=$?
  check "stale ravel-helper-launcher under --no-build exits 1 (got $rc)" [ "$rc" = 1 ]
  check "stale ravel-helper-launcher runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]
  check "stale ravel-helper-launcher names its source" grep -q 'stale binary: older than shell/tools/ravel-helper-launcher.c' "$out"
  touch -d '5 minutes ago' "$repo/shell/tools/ravel-helper-launcher.c"

  # ---- 8. Unknown / invalid inputs & missing gate in AGENTS.md (exit 2, 0 builds, 0 gates) ------
  local -a bad_cases=(
    "no-args|"
    "unknown-preset|bogus-area"
    "unknown-option|--not-a-flag"
    "unknown-gate|--gate does-not-exist"
    "missing-gate-arg|--gate"
    "jobs-zero|--jobs 0 split-view"
    "jobs-nonnumeric|--jobs abc split-view"
    "timeout-zero|--timeout 0 split-view"
  )
  local spec label args_str
  for spec in "${bad_cases[@]}"; do
    label=${spec%%|*}
    args_str=${spec#*|}
    reset_records
    # shellcheck disable=SC2086 # intentional word splitting of simple fixture arg lists
    run_helper --build-dir "$bdir" $args_str > "$out" 2>&1; rc=$?
    check "bad input ($label) exits 2 (got $rc)" [ "$rc" = 2 ]
    check "bad input ($label) runs 0 builds" [ "$(count_lines "$rec/build.log")" = 0 ]
    check "bad input ($label) runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]
  done

  # Missing gate in AGENTS.md section 4 fails before building or running.
  cp "$repo/AGENTS.md" "$t/AGENTS.md.bak"
  grep -v -- '--verify-mini-ravels' "$t/AGENTS.md.bak" > "$repo/AGENTS.md"
  reset_records
  run_helper --build-dir "$bdir" mini-ravel > "$out" 2>&1; rc=$?
  check "missing gate in AGENTS.md fails with exit 2 (got $rc)" [ "$rc" = 2 ]
  check "missing gate in AGENTS.md runs 0 builds" [ "$(count_lines "$rec/build.log")" = 0 ]
  check "missing gate in AGENTS.md runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]
  mv "$t/AGENTS.md.bak" "$repo/AGENTS.md"

  # ---- 9. --list prints presets and gates with 0 builds/gates -----------------------------------
  reset_records
  run_helper --list > "$out" 2>&1; rc=$?
  check "--list exits 0 (got $rc)" [ "$rc" = 0 ]
  check "--list shows mini-ravel preset" grep -q 'mini-ravel :' "$out"
  check "--list shows split-view preset" grep -q 'split-view :' "$out"
  check "--list runs 0 builds" [ "$(count_lines "$rec/build.log")" = 0 ]
  check "--list runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]

  check "zero forbidden cloud/nix invocations across all tests" [ "$(count_lines "$rec/forbidden.log")" = 0 ]

  if [ "$failures" = 0 ]; then
    echo "focused-check-tests: all checks passed"
    return 0
  else
    echo "focused-check-tests: $failures check(s) failed"
    return 1
  fi
}

main "$@"; exit $?
