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
  mkdir -p "$repo/scripts/lib" "$repo/shell/src" "$repo/shell/tools"
  cp "$src_root/scripts/focused-check.sh" "$repo/scripts/"
  chmod +x "$repo/scripts/focused-check.sh"
  cp "$src_root/scripts/lib/test-steps.sh" "$repo/scripts/lib/"
  cp "$src_root/AGENTS.md" "$repo/AGENTS.md"
  printf 'project(ravel-shell)\n' > "$repo/shell/CMakeLists.txt"

  local sdk_a="$t/sdk-a"
  local sdk_b="$t/sdk-b"
  mkdir -p "$sdk_a" "$sdk_b"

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

  # Fake cmake records configure/build invocations, writes CMakeCache.txt + build.ninja, and emits
  # fake ravel-shell (with real per-gate summary formats) + ravel-helper-launcher.
  cat > "$fakes/cmake" <<'EOF'
#!/usr/bin/env bash
set -uo pipefail
rec=${FAKE_REC:?}
printf 'cmake %s\n' "$*" >> "$rec/cmake.log"

if [ "${1:-}" = "-S" ]; then
  sdir=""
  bdir=""
  sdk="${LADYBIRD_SDK_DIR:-${LADYBIRD_PREFIX:-default}}"
  while [ $# -gt 0 ]; do
    case "$1" in
      -S) sdir=$2; shift 2 ;;
      -B) bdir=$2; shift 2 ;;
      -DRAVEL_LADYBIRD_SDK_DIR=*) sdk=${1#-DRAVEL_LADYBIRD_SDK_DIR=}; shift ;;
      *) shift ;;
    esac
  done
  printf 'configure %s %s %s\n' "$sdir" "$bdir" "$sdk" >> "$rec/configure.log"
  [ "${FAKE_CONFIGURE_FAIL:-0}" = 1 ] && { echo "fake cmake configure failure"; exit 1; }
  mkdir -p "$bdir"
  local_src=$sdir
  [ "${FAKE_BAD_CACHE_SRC:-0}" = 1 ] && local_src="/nonexistent/wrong/shell"
  printf 'CMAKE_HOME_DIRECTORY:INTERNAL=%s\n' "$local_src" > "$bdir/CMakeCache.txt"
  if [ "${FAKE_DROP_SDK:-0}" = 1 ]; then
    printf '# fake ninja without sdk\n' > "$bdir/build.ninja"
  else
    printf '# fake ninja\n# RAVEL_LADYBIRD_SDK_DIR=%s\n' "$sdk" > "$bdir/build.ninja"
  fi
  echo "Configuring done"
  exit 0
fi

if [ "${1:-}" = "--build" ]; then
  bdir=${2:-}
  printf 'build %s\n' "$*" >> "$rec/build.log"
  [ "${FAKE_BUILD_FAIL:-0}" = 1 ] && { echo "fake cmake build failure"; exit 1; }
  mkdir -p "$bdir"

  if [ "${FAKE_OMIT_SHELL:-0}" != 1 ]; then
    cat > "$bdir/ravel-shell" <<SHELL_EOF
#!/usr/bin/env bash
set -uo pipefail
rec="$rec"
gate="\${1#--verify-}"
printf '%s\n' "\$gate" >> "\$rec/gates.log"
printf 'gate=%s|HOME=%s|XDG_CONFIG_HOME=%s|XDG_DATA_HOME=%s|XDG_STATE_HOME=%s|XDG_CACHE_HOME=%s|XDG_RUNTIME_DIR=%s|QT_QPA_PLATFORM=%s|DBUS=%s|DISPLAY=%s|WAYLAND=%s|DESKTOP=%s|SWAY=%s|NIRI=%s|HYPR=%s|MPRIS=%s|HYPR_IPC=%s|ONLY_MR=%s|ONLY_MRS=%s|ONLY_SV=%s|TEST_DESK=%s\n' \
  "\$gate" "\${HOME:-}" "\${XDG_CONFIG_HOME:-}" "\${XDG_DATA_HOME:-}" "\${XDG_STATE_HOME:-}" \
  "\${XDG_CACHE_HOME:-}" "\${XDG_RUNTIME_DIR:-}" "\${QT_QPA_PLATFORM:-}" \
  "\${DBUS_SESSION_BUS_ADDRESS:-}" "\${DISPLAY:-}" "\${WAYLAND_DISPLAY:-}" \
  "\${XDG_CURRENT_DESKTOP:-}" "\${SWAYSOCK:-}" "\${NIRI_SOCKET:-}" \
  "\${HYPRLAND_INSTANCE_SIGNATURE:-}" "\${RAVEL_DISABLE_MPRIS:-}" \
  "\${RAVEL_DISABLE_HYPRLAND_PIP_IPC:-}" "\${RAVEL_MINI_RAVEL_ONLY:-}" \
  "\${RAVEL_MINI_RAVELS_ONLY:-}" "\${RAVEL_SPLIT_VIEW_ONLY:-}" \
  "\${RAVEL_TEST_DESKTOP:-}" >> "\$rec/env.log"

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
    echo "Landlock ABI 2 does not restrict file truncation. Linux 6.2 or later is needed for that."
    case "\$gate" in
      mini-ravel-move)  echo "ravel-shell: verify-mini-ravel-move summary: passes=68 failures=0" ;;
      mini-ravels)      echo "ravel-shell: verify-mini-ravels summary: passes=88 failures=0" ;;
      mini-ravel-start) echo "ravel-shell: verify-mini-ravel-start OK (158/158 checks passed)" ;;
      link-routing)     echo "ravel-shell: verify-link-routing PASSED" ;;
      split-view)       echo "ravel-shell: verify-split-view OK (139 checks passed, warnings=0)" ;;
      tab-drag)         echo "ravel-shell: verify-tab-drag OK (119 checks passed, warnings=0)" ;;
      motion)           echo "verify-motion: all checks passed" ;;
      *)                echo "unexpected gate: \$gate" >&2; exit 1 ;;
    esac
    exit 0
    ;;
  fail)
    echo "ravel-shell: verify-\$gate [2.fake-assertion] FAIL (simulated regression)"
    echo "ravel-shell: verify-\$gate FAILED (1 check(s) failed)"
    exit 1
    ;;
  timing-fail)
    echo "FAIL budget sidebar-dock [200 tabs, bounce=subtle] (p95 2.4 ms > 2.0)"
    echo "verify-motion: 1 check(s) failed"
    exit 1
    ;;
  crash)
    echo "ravel-shell: verify-\$gate [1.setup] FAIL (boom)"
    exit 139
    ;;
  timeout)
    echo "still running..."
    exit 124
    ;;
  empty-zero)
    exit 0
    ;;
  warning-zero)
    echo "Landlock ABI 2 does not restrict file truncation. Linux 6.2 or later is needed for that."
    echo "qt.qpa.plugin: warning: harmless startup message"
    exit 0
    ;;
  wrong-gate-zero)
    case "\$gate" in
      split-view) echo "ravel-shell: verify-tab-drag OK (119 checks passed, warnings=0)" ;;
      *)          echo "ravel-shell: verify-link-routing PASSED" ;;
    esac
    exit 0
    ;;
  zero-passes)
    echo "ravel-shell: verify-mini-ravel-move summary: passes=0 failures=0"
    exit 0
    ;;
  fail-zero)
    echo "FAIL 4.hidden-failure (exited zero wrongly)"
    echo "ravel-shell: verify-mini-ravels summary: passes=88 failures=0"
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

  # Caller profile & hostile ambient environment that must NEVER leak or alter checks.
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
      LADYBIRD_SDK_DIR="$sdk_a" \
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
      RETRY_TIMING=1 \
      GATE_RETRY_TIMING=1 \
      RAVEL_FOCUSED_JOBS=16 \
      RAVEL_MINI_RAVEL_ONLY="hover" \
      RAVEL_MINI_RAVELS_ONLY="moves" \
      RAVEL_SPLIT_VIEW_ONLY="names" \
      RAVEL_TEST_DESKTOP="sway" \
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
  check "mini-ravel builds shell + helper with default -j2 (ignores RAVEL_FOCUSED_JOBS)" \
    grep -q -- '--target ravel-shell ravel-helper-launcher --parallel 2' "$rec/build.log"
  check "mini-ravel runs exactly 4 gates" [ "$(count_lines "$rec/gates.log")" = 4 ]
  check "mini-ravel runs move, list, start, link-routing in order" \
    [ "$(paste -sd ',' "$rec/gates.log")" = "mini-ravel-move,mini-ravels,mini-ravel-start,link-routing" ]
  check "mini-ravel prints PARTIAL CHECK ONLY banner" grep -q 'PARTIAL CHECK ONLY' "$out"
  check "mini-ravel prints full cloud-test reminder" grep -q 'scripts/cloud-test.sh' "$out"
  check "mini-ravel summary prints exact build/gate counts" grep -q 'builds=1 (configure=1, jobs=2), gates=4 (passed=4, failed=0), failures=0' "$out"

  # ---- 2. Isolation, no live bus/desktop, no ambient gate filters, no dirty state, no cloud -----
  local env_ok=1
  local -A seen_homes=()
  local _gate h xc xd xs xca xr qt dbus disp way desk sway niri hypr mpris hipc omr omrs osv tdesk
  while IFS='|' read -r _gate h xc xd xs xca xr qt dbus disp way desk sway niri hypr mpris hipc omr omrs osv tdesk; do
    h=${h#HOME=}; xc=${xc#XDG_CONFIG_HOME=}; xd=${xd#XDG_DATA_HOME=}
    xs=${xs#XDG_STATE_HOME=}; xca=${xca#XDG_CACHE_HOME=}; xr=${xr#XDG_RUNTIME_DIR=}
    qt=${qt#QT_QPA_PLATFORM=}; dbus=${dbus#DBUS=}; disp=${disp#DISPLAY=}
    way=${way#WAYLAND=}; desk=${desk#DESKTOP=}; sway=${sway#SWAY=}
    niri=${niri#NIRI=}; hypr=${hypr#HYPR=}; mpris=${mpris#MPRIS=}; hipc=${hipc#HYPR_IPC=}
    omr=${omr#ONLY_MR=}; omrs=${omrs#ONLY_MRS=}; osv=${osv#ONLY_SV=}; tdesk=${tdesk#TEST_DESK=}
    [ "$qt" = "offscreen" ] || env_ok=0
    [ "$dbus" = "disabled:" ] || env_ok=0
    [ -z "$disp" ] && [ -z "$way" ] && [ -z "$desk" ] && [ -z "$sway" ] && [ -z "$niri" ] && [ -z "$hypr" ] || env_ok=0
    [ -z "$omr" ] && [ -z "$omrs" ] && [ -z "$osv" ] && [ -z "$tdesk" ] || env_ok=0
    [ "$mpris" = "1" ] && [ "$hipc" = "1" ] || env_ok=0
    case "$h" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    case "$xc" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    case "$xd" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    case "$xs" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    case "$xca" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    case "$xr" in "$caller_home"*|"$caller_xdg"*|"$caller_sb"*|"") env_ok=0 ;; esac
    [ -z "${seen_homes[$h]:-}" ] || env_ok=0
    seen_homes[$h]=1
    [ ! -e "$(dirname "$h")" ] || env_ok=0
  done < "$rec/env.log"
  check "each gate ran offscreen, no bus/desktop/filters, fresh unique HOME/XDG, cleaned up" [ "$env_ok" = 1 ]
  check "caller HOME untouched (only keep.txt)" [ "$(find "$caller_home" -mindepth 1 | wc -l | tr -d ' ')" = 1 ]
  check "caller XDG untouched (only keep.toml)" [ "$(find "$caller_xdg" -type f | wc -l | tr -d ' ')" = 1 ]
  check "caller shared SANDBOX_DIR ignored and empty" [ "$(find "$caller_sb" -mindepth 1 | wc -l | tr -d ' ')" = 0 ]
  check "zero cloud or nix tool invocations" [ "$(count_lines "$rec/forbidden.log")" = 0 ]

  # ---- 3. split-view preset: reuses verified build dir, bounded --jobs 3, 3 exact gates ---------
  reset_records
  run_helper --build-dir "$bdir" --jobs 3 split-view > "$out" 2>&1; rc=$?
  check "split-view exits 0 (got $rc)" [ "$rc" = 0 ]
  check "split-view skips reconfigure when checkout and SDK match" [ "$(count_lines "$rec/configure.log")" = 0 ]
  check "split-view builds once with --parallel 3" grep -q -- '--parallel 3' "$rec/build.log"
  check "split-view runs exactly 3 gates" [ "$(count_lines "$rec/gates.log")" = 3 ]
  check "split-view runs split-view, tab-drag, motion in order" \
    [ "$(paste -sd ',' "$rec/gates.log")" = "split-view,tab-drag,motion" ]

  # ---- 4. Both presets together + deduplication: 1 build, 7 unique gates ------------------------
  reset_records
  run_helper --build-dir "$bdir" mini-ravel split-view split-view > "$out" 2>&1; rc=$?
  check "mini-ravel + split-view together exits 0 (got $rc)" [ "$rc" = 0 ]
  check "both presets together build shell and helper only once" [ "$(count_lines "$rec/build.log")" = 1 ]
  check "both presets together run 7 deduplicated gates" [ "$(count_lines "$rec/gates.log")" = 7 ]
  check "both presets together preserve exact order" \
    [ "$(paste -sd ',' "$rec/gates.log")" = "mini-ravel-move,mini-ravels,mini-ravel-start,link-routing,split-view,tab-drag,motion" ]
  check "both presets summary reports builds=1, gates=7" grep -q 'builds=1 (configure=0, jobs=2), gates=7 (passed=7, failed=0), failures=0' "$out"

  # ---- 5. SDK change triggers reconfigure and updates SDK cleanly -------------------------------
  reset_records
  run_helper LADYBIRD_SDK_DIR="$sdk_b" --build-dir "$bdir" split-view > "$out" 2>&1; rc=$?
  check "SDK change reconfigures and exits 0 (got $rc)" [ "$rc" = 0 ]
  check "SDK change runs configure once" [ "$(count_lines "$rec/configure.log")" = 1 ]
  check "SDK change passes new SDK to cmake" grep -q -- "$sdk_b" "$rec/configure.log"
  check "SDK change builds once" [ "$(count_lines "$rec/build.log")" = 1 ]
  # Restore sdk_a for subsequent tests on $bdir.
  reset_records
  run_helper LADYBIRD_SDK_DIR="$sdk_a" --build-dir "$bdir" split-view > "$out" 2>&1

  # ---- 6. Negative fixtures: wrong checkout, missing CMakeCache.txt, bad SDK configure ----------
  local foreign_bdir="$t/foreign-build"
  mkdir -p "$foreign_bdir"
  printf 'CMAKE_HOME_DIRECTORY:INTERNAL=/tmp/other-ravel-checkout/shell\n' > "$foreign_bdir/CMakeCache.txt"
  printf '# fake ninja\n# RAVEL_LADYBIRD_SDK_DIR=%s\n' "$sdk_a" > "$foreign_bdir/build.ninja"
  printf '#!/usr/bin/env bash\nexit 0\n' > "$foreign_bdir/ravel-shell"
  printf '#!/usr/bin/env bash\nexit 0\n' > "$foreign_bdir/ravel-helper-launcher"
  chmod +x "$foreign_bdir/ravel-shell" "$foreign_bdir/ravel-helper-launcher"
  touch -d '+5 minutes' "$foreign_bdir/ravel-shell" "$foreign_bdir/ravel-helper-launcher"
  reset_records
  run_helper --build-dir "$foreign_bdir" mini-ravel > "$out" 2>&1; rc=$?
  check "wrong checkout build dir exits 1 even with newer binaries (got $rc)" [ "$rc" = 1 ]
  check "wrong checkout build dir runs 0 configures" [ "$(count_lines "$rec/configure.log")" = 0 ]
  check "wrong checkout build dir runs 0 builds" [ "$(count_lines "$rec/build.log")" = 0 ]
  check "wrong checkout build dir runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]
  check "wrong checkout explains mismatch" grep -q 'belongs to different checkout' "$out"

  local nocache_bdir="$t/nocache-build"
  mkdir -p "$nocache_bdir"
  printf '# orphan build.ninja\n' > "$nocache_bdir/build.ninja"
  reset_records
  run_helper --build-dir "$nocache_bdir" mini-ravel > "$out" 2>&1; rc=$?
  check "existing build dir without CMakeCache.txt exits 1 (got $rc)" [ "$rc" = 1 ]
  check "existing build dir without CMakeCache.txt runs 0 builds" [ "$(count_lines "$rec/build.log")" = 0 ]
  check "existing build dir without CMakeCache.txt runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]

  local badsdk_bdir="$t/badsdk-build"
  reset_records
  run_helper FAKE_DROP_SDK=1 --build-dir "$badsdk_bdir" split-view > "$out" 2>&1; rc=$?
  check "configure ignoring current SDK fails closed (got $rc)" [ "$rc" = 1 ]
  check "configure ignoring current SDK runs 0 builds" [ "$(count_lines "$rec/build.log")" = 0 ]
  check "configure ignoring current SDK runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]

  # ---- 7. Negative fixtures: warning-only exit 0, wrong gate success, zero-pass, empty, fail ----
  reset_records
  echo warning-zero > "$rec/gate-mode-split-view"
  run_helper --build-dir "$bdir" split-view > "$out" 2>&1; rc=$?
  check "warning-only exit-0 gate fails (got $rc)" [ "$rc" = 1 ]
  check "warning-only exit-0 gate reports missing positive completion" grep -q 'missing positive completion summary' "$out"

  reset_records
  echo wrong-gate-zero > "$rec/gate-mode-split-view"
  run_helper --build-dir "$bdir" split-view > "$out" 2>&1; rc=$?
  check "wrong-gate success on exit 0 fails for split-view (got $rc)" [ "$rc" = 1 ]
  check "wrong-gate success reports missing positive completion" grep -q 'missing positive completion summary' "$out"

  reset_records
  echo wrong-gate-zero > "$rec/gate-mode-mini-ravels"
  run_helper --build-dir "$bdir" mini-ravel > "$out" 2>&1; rc=$?
  check "wrong-gate success on exit 0 fails for mini-ravels (got $rc)" [ "$rc" = 1 ]

  reset_records
  echo zero-passes > "$rec/gate-mode-mini-ravel-move"
  run_helper --build-dir "$bdir" mini-ravel > "$out" 2>&1; rc=$?
  check "passes=0 summary fails (got $rc)" [ "$rc" = 1 ]

  reset_records
  echo empty-zero > "$rec/gate-mode-motion"
  run_helper --build-dir "$bdir" split-view > "$out" 2>&1; rc=$?
  check "empty-output exit-0 gate fails (got $rc)" [ "$rc" = 1 ]
  check "empty-output gate explains empty output" grep -q 'empty gate output' "$out"

  reset_records
  echo fail-zero > "$rec/gate-mode-mini-ravels"
  run_helper --build-dir "$bdir" mini-ravel > "$out" 2>&1; rc=$?
  check "exit-0 gate with FAIL line fails even with pass summary (got $rc)" [ "$rc" = 1 ]
  check "exit-0 gate with FAIL line reports failing check" grep -q '4\.hidden-failure' "$out"

  # ---- 8. Failure, crash, timeout, and ambient retry suppression --------------------------------
  reset_records
  echo fail > "$rec/gate-mode-tab-drag"
  local fail_logs="$t/fail-logs"
  run_helper --build-dir "$bdir" --logs-dir "$fail_logs" split-view > "$out" 2>&1; rc=$?
  check "failed gate exits 1 (got $rc)" [ "$rc" = 1 ]
  check "failed gate still runs all 3 selected gates" [ "$(count_lines "$rec/gates.log")" = 3 ]
  check "failed gate names the failing check in table" grep -q '1 failed: 2\.fake-assertion' "$out"
  check "failed gate keeps log file" [ -s "$fail_logs/verify-tab-drag.log" ]
  check "failed gate summary shows passed=2, failed=1" grep -q 'gates=3 (passed=2, failed=1), failures=1' "$out"

  # Ambient RETRY_TIMING=1 and GATE_RETRY_TIMING=1 must NEVER trigger retries on a timing failure.
  reset_records
  echo timing-fail > "$rec/gate-mode-motion"
  run_helper --build-dir "$bdir" split-view > "$out" 2>&1; rc=$?
  check "timing failure exits 1 even with ambient RETRY_TIMING=1 (got $rc)" [ "$rc" = 1 ]
  check "timing failure runs motion exactly once (no ambient retry)" [ "$(grep -cx 'motion' "$rec/gates.log")" = 1 ]

  reset_records
  echo crash > "$rec/gate-mode-split-view"
  run_helper --build-dir "$bdir" split-view > "$out" 2>&1; rc=$?
  check "crashing gate exits 1 (got $rc)" [ "$rc" = 1 ]
  check "crashing gate is classified as CRASH (SIGSEGV)" grep -q 'CRASH.*exit 139 (SIGSEGV)' "$out"

  reset_records
  echo timeout > "$rec/gate-mode-motion"
  run_helper --build-dir "$bdir" split-view > "$out" 2>&1; rc=$?
  check "timed-out gate exits 1 (got $rc)" [ "$rc" = 1 ]
  check "timed-out gate reports timed out" grep -q 'timed out' "$out"

  # ---- 9. Build failure & missing binaries never run gates --------------------------------------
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

  # ---- 10. Unknown / invalid / removed inputs & missing AGENTS.md gate (exit 2, 0 builds/gates) -
  local -a bad_cases=(
    "no-args|"
    "unknown-preset|bogus-area"
    "unknown-option|--not-a-flag"
    "removed-no-build|--no-build split-view"
    "removed-gate|--gate split-view"
    "removed-list|--list"
    "jobs-zero|--jobs 0 split-view"
    "jobs-nonnumeric|--jobs abc split-view"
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

  cp "$repo/AGENTS.md" "$t/AGENTS.md.bak"
  grep -v -- '--verify-mini-ravels' "$t/AGENTS.md.bak" > "$repo/AGENTS.md"
  reset_records
  run_helper --build-dir "$bdir" mini-ravel > "$out" 2>&1; rc=$?
  check "missing gate in AGENTS.md fails with exit 2 (got $rc)" [ "$rc" = 2 ]
  check "missing gate in AGENTS.md runs 0 builds" [ "$(count_lines "$rec/build.log")" = 0 ]
  check "missing gate in AGENTS.md runs 0 gates" [ "$(count_lines "$rec/gates.log")" = 0 ]
  mv "$t/AGENTS.md.bak" "$repo/AGENTS.md"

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
