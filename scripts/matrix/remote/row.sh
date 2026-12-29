#!/usr/bin/env bash
# shellcheck disable=SC2034 # STEP_TAG and RESULTS_TSV are read by test-steps.sh
# Runs one matrix row on its test VM (sent there by scripts/matrix/run.sh, run detached).
# Inputs (environment): RAVEL, TESTS (store paths of .#ravel and .#ravel-tests, already on this
# machine), GL_DRIVERS (Mesa from Ravel's nixpkgs, also here), DESKTOPS (space-separated), ROW_ID.
# Files next to this one: test-steps.sh, desktops.sh,
# shell_audit.py, AGENTS.md (of the commit under test).
# Writes, in its own directory: sysinfo.env, results-<env>.tsv (offscreen and each desktop),
# gpu-<desktop>.env, startup-<desktop>-{cold,warm}.json and logs/<env>/*.log.
set -uo pipefail

main() {
HERE=$(cd "$(dirname "$0")" && pwd)
cd "$HERE" || return 70
# shellcheck source=scripts/lib/test-steps.sh
. "$HERE/test-steps.sh"
# shellcheck source=scripts/matrix/remote/desktops.sh
. "$HERE/desktops.sh"
STEP_TAG=matrix
LOGS=$HERE/logs
LOGS_ROOT=$HERE # failure details name logs/offscreen/<test>.log, logs/<desktop>/<check>.log
mkdir -p "$LOGS"
rm -f "$HERE"/results-*.tsv "$HERE"/gpu-*.env "$HERE"/startup-*.json "$HERE"/expected-offscreen.txt
trap 'desktop_stop' EXIT

# ---- what this machine is ------------------------------------------------------------------------
# shellcheck disable=SC1091
. /etc/os-release 2>/dev/null
HAS_NVIDIA=0
command -v nvidia-smi >/dev/null && nvidia-smi -L >/dev/null 2>&1 && HAS_NVIDIA=1
HAS_RENDER_NODE=0
ls /dev/dri/renderD* >/dev/null 2>&1 && HAS_RENDER_NODE=1
MATRIX_WORK=$HERE # desktops.sh reads setup.sh's markers (use-vkms) here
{
  echo "OS=${PRETTY_NAME:-unknown}"
  echo "KERNEL=$(uname -r)"
  echo "CPU_PLATFORM=$(curl -sf -m 5 -H 'Metadata-Flavor: Google' http://metadata.google.internal/computeMetadata/v1/instance/cpu-platform 2>/dev/null)"
  echo "MACHINE_TYPE=$(curl -sf -m 5 -H 'Metadata-Flavor: Google' http://metadata.google.internal/computeMetadata/v1/instance/machine-type 2>/dev/null | sed 's|.*/||')"
  echo "CPU_MODEL=$(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ //; s/(R)//g; s/(TM)//g; s/ CPU//; s/ @.*//')"
  echo "NPROC=$(nproc)"
  echo "MEM_GB=$(awk '/^MemTotal:/ { printf "%.1f", $2 / 1048576 }' /proc/meminfo)"
  echo "AVX512=$(grep -q -w avx512f /proc/cpuinfo && echo yes || echo no)"
  echo "AMX=$(grep -q -w amx_tile /proc/cpuinfo && echo yes || echo no)"
  echo "X86_64_V3=$(grep -q -w avx2 /proc/cpuinfo && echo yes || echo no)"
  if [ "$HAS_NVIDIA" = 1 ]; then
    echo "GPU=$(nvidia-smi --query-gpu=name --format=csv,noheader | head -n1)"
    echo "NVIDIA_DRIVER=$(nvidia-smi --query-gpu=driver_version --format=csv,noheader | head -n1)"
    echo "NVIDIA_KERNEL_MODULE=$(grep -q -i 'open' /proc/driver/nvidia/version 2>/dev/null && echo open || echo proprietary)"
  else
    echo "GPU="
  fi
  echo "RENDER_NODE=$([ "$HAS_RENDER_NODE" = 1 ] && ls /dev/dri/renderD* | head -n1 || echo none)"
  echo "KMS=$(for c in /dev/dri/card*; do [ -e "$c" ] && printf '%s(%s) ' "$c" "$(basename "$(readlink -f "/sys/class/drm/$(basename "$c")/device/driver")")"; done)"
} > "$HERE/sysinfo.env"
cat "$HERE/sysinfo.env" | sed 's/^/[matrix] /'

# ---- preconditions and the offscreen pass (the same steps as scripts/cloud-test.sh) -------------
RESULTS_TSV=$HERE/results-offscreen.tsv
mkdir -p "$LOGS/offscreen"
check_user_bus || record "user D-Bus session bus" FAIL 0 "no bus at /run/user/$(id -u)/bus; --verify-lifecycle cannot reach systemd"
check_swap
for p in "$RAVEL/bin/ravel-shell" "$TESTS/bin/ravel-shell"; do
  [ -x "$p" ] || { record "Ravel closure on this machine" FAIL 0 "$p missing"; return 1; }
done
FIXTURES_NOT_IN_CLOSURE=${FIXTURES_NOT_IN_CLOSURE:-}
if [ "${FIXTURES_SCAN:-ok}" != ok ]; then
  record "ravel-tests closure has its fixtures" "SKIP(could not scan the tests build)" 0 \
    "no fixtures were shipped, so C++ tests that need them may fail for that reason"
elif [ -n "${FIXTURES_NOT_IN_CLOSURE// /}" ]; then
  record "ravel-tests closure has its fixtures" FAIL 0 \
    "test sources named only in UTF-16 (QStringLiteral) are not Nix references: ${FIXTURES_NOT_IN_CLOSURE}; the matrix shipped them separately"
else
  record "ravel-tests closure has its fixtures" PASS 0 "no UTF-16-only store paths"
fi
if [ "${SKIP_OFFSCREEN:-0}" != 1 ]; then
  # The steps the offscreen pass will record, so the report can show any it never reached.
  {
    for t in "$TESTS"/libexec/ravel-tests/ravel-*-tests; do [ -x "$t" ] && basename "$t"; done
    echo "ravel-shell --smoke-test"
    shell_gates "$HERE/AGENTS.md" | sed 's/^/--verify-/'
    echo "--verify-resume (tests-on shell)"
  } > "$HERE/expected-offscreen.txt"
  run_cxx_tests "$TESTS" "$LOGS/offscreen"
  run_shell_gates "$RAVEL" "$TESTS" "$HERE/AGENTS.md" "$LOGS/offscreen"
  lifecycle_swap_note "$LOGS/offscreen"
fi

# ---- repeated runs of the checks that were flaky (RAV-58 bugs 3, 4, 7), with --repeat-flaky N -----
# repeat_record NAME PASSES N SECONDS FAILED-RUNS -> one line of results-repeat.tsv
REPEAT_FLAKY=${REPEAT_FLAKY:-0}
repeat_record() {
  local st=PASS
  [ "$2" = "$3" ] || st=FAIL
  printf '%s\t%s\t%s\t%s\n' "$1" "$st" "$4" "passed $2 of $3${5:+; failed runs: $5}" >> "$HERE/results-repeat.tsv"
  echo "[matrix] $st $1: passed $2 of $3${5:+ (failed runs: $5)}"
}
rm -f "$HERE/results-repeat.tsv"
if [ "$REPEAT_FLAKY" -gt 0 ]; then
  mkdir -p "$LOGS/repeat"
  for t in ravel-lifecycle-tests ravel-presentation-tests; do
    pass=0 bad="" s=$SECONDS
    for i in $(seq 1 "$REPEAT_FLAKY"); do
      if sandbox_run "$LOGS/repeat/$t-$i.log" "$TESTS/libexec/ravel-tests/$t"; then pass=$((pass + 1)); else bad="$bad $i"; fi
    done
    repeat_record "$t" "$pass" "$REPEAT_FLAKY" $((SECONDS - s)) "${bad# }"
  done
fi

# ---- the desktops as shipped ----------------------------------------------------------------------
# The Nix-built shell finds its OpenGL driver where NixOS puts one, /run/opengl-driver. Other distros
# have none, so first a Wayland smoke test per desktop exactly as a user of `nix run` there gets it;
# then /run/opengl-driver is linked the NixOS way (Nix Mesa, plus the host's NVIDIA libraries) and
# the desktop checks below run with it.
NATIVE_GL=$([ -e /run/opengl-driver ] && echo yes || echo no)
for desk in ${DESKTOPS:-}; do
  RESULTS_TSV=$HERE/results-$desk.tsv
  dl=$LOGS/$desk
  mkdir -p "$dl"
  if [ -f "$HERE/missing-$desk" ]; then
    record "smoke test (as shipped)" "SKIP($(cat "$HERE/missing-$desk"))" 0 ""
  elif desktop_start "$desk" "$dl"; then
    EXTRA_ENV="QT_QPA_PLATFORM=wayland WAYLAND_DISPLAY=$WL_SOCK QT_FORCE_STDERR_LOGGING=1 $SHELL_ENV RAVEL_NO_SESSION=1" \
      STEP_TIMEOUT=300 step "smoke test (as shipped)" "$dl/smoke-as-shipped.log" \
      sandbox_run "$dl/smoke-as-shipped.log" "$RAVEL/bin/ravel-shell" --smoke-test
    desktop_stop
  else
    record "smoke test (as shipped)" "SKIP(compositor did not start)" 0 ""
    desktop_stop
  fi
done
if [ "$NATIVE_GL" = no ] && [ -n "${GL_DRIVERS:-}" ] && [ -n "${DESKTOPS:-}" ]; then
  # shellcheck disable=SC2024 # the log is the user's file
  if sudo bash "$HERE/link-gl-drivers.sh" "$GL_DRIVERS" > "$LOGS/gl-drivers.log" 2>&1; then
    echo "GL_DRIVERS=linked by the matrix ($(sed 's/^gl-drivers: //' "$LOGS/gl-drivers.log" | paste -sd ';' | sed 's/;/; /g'))" >> "$HERE/sysinfo.env"
  else
    cat "$LOGS/gl-drivers.log"
    echo "GL_DRIVERS=none (linking the matrix's GL driver failed; see logs/gl-drivers.log)" >> "$HERE/sysinfo.env"
  fi
else
  echo "GL_DRIVERS=$([ "$NATIVE_GL" = yes ] && echo "native /run/opengl-driver (NixOS)" || echo none)" >> "$HERE/sysinfo.env"
fi

# ---- each desktop ---------------------------------------------------------------------------------
PAGE='data:text/html,%3Ctitle%3ERavel%20matrix%3C/title%3E%3Cbody%20style%3D%22background%3A%232a6%3Bcolor%3A%23fff%3Bfont%3A32px%20sans-serif%22%3E%3Ch1%3ERavel%20matrix%3C/h1%3E%3Cp%3EThe%20quick%20brown%20fox.%3C/p%3E%3C/body%3E'
CPUS="0-$(($(nproc) - 1))"
for desk in ${DESKTOPS:-}; do
  RESULTS_TSV=$HERE/results-$desk.tsv
  dl=$LOGS/$desk
  mkdir -p "$dl"
  echo "[matrix] ---- desktop: $desk"
  if [ -f "$HERE/missing-$desk" ]; then
    why=$(cat "$HERE/missing-$desk")
    for g in "compositor starts" "graphics info" "smoke test (Wayland)" "render check" \
             "pixel check (rounded corners)" "startup cold" "startup warm" "GPU-probe cache" \
             "compositor stayed up"; do
      record "$g" "SKIP($why)" 0 ""
    done
    continue
  fi
  start=$SECONDS
  if ! desktop_start "$desk" "$dl"; then
    why=${COMP_WHY:-did not start}
    record "compositor starts" "SKIP(compositor: ${why//[()]/})" $((SECONDS - start)) "log logs/$desk/compositor.log"
    for g in "graphics info" "smoke test (Wayland)" "render check" "pixel check (rounded corners)" \
             "startup cold" "startup warm" "GPU-probe cache" "compositor stayed up"; do
      record "$g" "SKIP(compositor did not start)" 0 ""
    done
    desktop_stop
    continue
  fi
  record "compositor starts" PASS $((SECONDS - start)) "$COMP_HOW"
  # If the compositor dies during a check, that check keeps its result, the rest are SKIP, and
  # "compositor stayed up" FAILs naming the check (later failures would only be the lost display).
  COMP_DEAD=""
  comp_gone() { # step-just-run -> notes the first step the compositor died in, and how
    [ -n "$COMP_DEAD" ] && return 0
    kill -0 "$COMP_PID" 2>/dev/null && return 1
    local crc=0
    wait "$COMP_PID" 2>/dev/null || crc=$?
    COMP_DEAD="$1 (exit $crc$( [ "$crc" -gt 128 ] && printf ', %s' "$(signal_name "$crc")"))"
    sudo -n dmesg 2>/dev/null | tail -n 40 > "$dl/dmesg-after-compositor-exit.log"
  }
  skip_if_gone() { # step -> records SKIP and returns 0 if the compositor is gone
    [ -n "$COMP_DEAD" ] || return 1
    record "$1" "SKIP(compositor exited during $COMP_DEAD)" 0 ""
  }
  WENV="QT_QPA_PLATFORM=wayland WAYLAND_DISPLAY=$WL_SOCK QT_FORCE_STDERR_LOGGING=1 $SHELL_ENV"

  # Graphics info: which Qt platform, EGL/GL, dma-buf path and presentation GPU the shell picks.
  gi=$dl/graphics-info.log
  s=$SECONDS
  EXTRA_ENV="$WENV" STEP_TIMEOUT=90 sandbox_run "$gi" "$RAVEL/bin/ravel-shell" --print-graphics-info
  rc=$?
  val() { grep -m1 "^$1:" "$gi" 2>/dev/null | cut -d: -f2- | sed 's/^ //'; }
  mode=$(val 'Expected presentationMode'); renderer=$(val 'GL renderer'); pgpu=$(val 'Presentation GPU')
  plat=$(val 'Qt platform'); egl=$(val 'EGL vendor'); dmabuf=$(val 'Qt EGL dma-buf import')
  {
    echo "PATH_SHORT=${mode:-?}, ${renderer:-no GL renderer}"
    echo "PATH_LONG=Qt ${plat:-?}; presentationMode ${mode:-?}; GL ${renderer:-?} (EGL ${egl:-?}); EGL dma-buf import ${dmabuf:-?}; presentation GPU ${pgpu:-?}"
    echo "MODE=$mode"
    echo "GL_RENDERER=$renderer"
    echo "PRESENTATION_GPU=$pgpu"
    echo "COMPOSITOR=$COMP_HOW"
  } > "$HERE/gpu-$desk.env"
  if [ $rc = 0 ] && [ "$plat" = wayland ]; then
    record "graphics info" PASS $((SECONDS - s)) "${mode:-?}, ${renderer:-no GL renderer}, GPU ${pgpu:-?}"
  elif [ $rc = 0 ]; then
    record "graphics info" FAIL $((SECONDS - s)) "Qt platform is '${plat:-?}', not wayland; log logs/$desk/graphics-info.log"
  else
    classify_failure "$rc" "$gi"
    record "graphics info" "$FAIL_STATUS" $((SECONDS - s)) "$FAIL_WHY; log logs/$desk/graphics-info.log"
  fi
  comp_gone "graphics info"

  skip_if_gone "smoke test (Wayland)" \
    || EXTRA_ENV="$WENV RAVEL_NO_SESSION=1" STEP_TIMEOUT=300 step "smoke test (Wayland)" "$dl/smoke-test.log" \
      sandbox_run "$dl/smoke-test.log" "$RAVEL/bin/ravel-shell" --smoke-test
  comp_gone "smoke test (Wayland)"
  skip_if_gone "render check" \
    || EXTRA_ENV="$WENV" STEP_TIMEOUT=180 step "render check" "$dl/render-check.log" \
      sandbox_run "$dl/render-check.log" "$RAVEL/bin/ravel-shell" "--render-check=$PAGE"
  comp_gone "render check"
  skip_if_gone "pixel check (rounded corners)" \
    || EXTRA_ENV="$WENV" STEP_TIMEOUT=180 step "pixel check (rounded corners)" "$dl/rounded-corners.log" \
      sandbox_run "$dl/rounded-corners.log" "$TESTS/bin/ravel-shell" "--render-check=$PAGE" --verify-rounded-corners
  comp_gone "pixel check (rounded corners)"

  # Startup: first sidebar frame and first page on screen (ms from exec), cold (fresh profile each
  # run) and warm (one profile, first run discarded). scripts/bench/shell_audit.py, 20-tab session.
  for kind in cold warm; do
    skip_if_gone "startup $kind" && continue
    local_args=(startup --bin "$RAVEL/bin/ravel-shell" --wayland-display "$WL_SOCK" --tabs 20 --runs 3 --cpus "$CPUS"
                --out "$HERE/startup-$desk-$kind.json")
    [ "$kind" = warm ] && local_args+=(--warm-cache)
    s=$SECONDS
    if timeout 600 python3 "$HERE/shell_audit.py" "${local_args[@]}" > "$dl/startup-$kind.log" 2>&1; then
      summary=$(python3 - "$HERE/startup-$desk-$kind.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))["result"]
def med(k):
    v = r.get(k) or {}
    return v.get("median") if isinstance(v, dict) else None
side, page = med("first_frame_ms"), med("first_page_on_screen_ms")
if side is None or page is None:
    print("MISSING " + ("no first sidebar frame" if side is None else "no first page frame") + " in 30 s")
else:
    n = (r.get("first_frame_ms") or {}).get("n", "?")
    print(f"OK sidebar {side:.0f} ms, page {page:.0f} ms (median of {n})")
PY
)
      case "$summary" in
        OK*) record "startup $kind" PASS $((SECONDS - s)) "${summary#OK }" ;;
        *) record "startup $kind" FAIL $((SECONDS - s)) "${summary#MISSING }; log logs/$desk/startup-$kind.log" ;;
      esac
    else
      rc=$?
      record "startup $kind" FAIL $((SECONDS - s)) "shell_audit exit $rc; log logs/$desk/startup-$kind.log"
    fi
    comp_gone "startup $kind"
  done

  # GPU-probe cache (RAV-55 speed-1): two graphics-info runs in one profile; the second should say
  # its presentation GPU came from the cache. Builds without the cache never mention it.
  if skip_if_gone "GPU-probe cache"; then :; else
  cache_sb=$(mktemp -d "${TMPDIR:-/tmp}/ravel-gpucache-XXXXXX")
  SANDBOX_DIR=$cache_sb EXTRA_ENV="$WENV RAVEL_DEBUG_GRAPHICS=1" STEP_TIMEOUT=90 \
    sandbox_run "$dl/gpu-cache-1.log" "$RAVEL/bin/ravel-shell" --print-graphics-info
  SANDBOX_DIR=$cache_sb EXTRA_ENV="$WENV RAVEL_DEBUG_GRAPHICS=1" STEP_TIMEOUT=90 \
    sandbox_run "$dl/gpu-cache-2.log" "$RAVEL/bin/ravel-shell" --print-graphics-info
  if ! grep -q -i -E 'from cache|probed|source: (cache|probe)' "$dl/gpu-cache-1.log" "$dl/gpu-cache-2.log"; then
    record "GPU-probe cache" "SKIP(not in this build: rav-55-speed-1 not merged)" 0 ""
  elif [ -z "$pgpu" ] || [ "$pgpu" = "<none>" ]; then
    record "GPU-probe cache" "SKIP(no presentation GPU to cache)" 0 "$(grep -i -m1 -E 'cache|probe' "$dl/gpu-cache-2.log")"
  elif grep -q -i -E 'from cache|source: cache' "$dl/gpu-cache-2.log" && [ -f "$cache_sb/cache/ravel/gpu.json" ]; then
    record "GPU-probe cache" PASS 0 "second start read gpu.json: $(grep -i -m1 'cache' "$dl/gpu-cache-2.log" | cut -c1-80)"
  else
    record "GPU-probe cache" FAIL 0 "second start did not use the cache; logs logs/$desk/gpu-cache-*.log"
  fi
  rm -rf "$cache_sb"
  comp_gone "GPU-probe cache"
  fi

  # --repeat-flaky N: the render check and pixel check N more times, under the first desktop that ran.
  if [ "$REPEAT_FLAKY" -gt 0 ] && [ -z "${REPEAT_DESK_DONE:-}" ] && [ -z "$COMP_DEAD" ]; then
    REPEAT_DESK_DONE=$desk
    mkdir -p "$LOGS/repeat"
    for kind in render pixel; do
      pass=0 bad="" s=$SECONDS
      for i in $(seq 1 "$REPEAT_FLAKY"); do
        extra=()
        check_shell=$RAVEL
        if [ "$kind" = pixel ]; then check_shell=$TESTS; extra=(--verify-rounded-corners); fi
        if EXTRA_ENV="$WENV" STEP_TIMEOUT=180 sandbox_run "$LOGS/repeat/$kind-check-$desk-$i.log" \
             "$check_shell/bin/ravel-shell" "--render-check=$PAGE" "${extra[@]}"; then
          pass=$((pass + 1))
        else
          bad="$bad $i"
        fi
      done
      repeat_record "$kind check ($(printf '%s' "$desk"))" "$pass" "$REPEAT_FLAKY" $((SECONDS - s)) "${bad# }"
    done
    comp_gone "repeated render checks"
  fi

  if [ -n "$COMP_DEAD" ]; then
    record "compositor stayed up" FAIL 0 "it exited during: $COMP_DEAD; log logs/$desk/compositor.log"
  else
    record "compositor stayed up" PASS 0 ""
  fi
  desktop_stop
done
echo "[matrix] done: $FAILED failed, $SKIPPED skipped"
return 0
}
main "$@"; exit $?
