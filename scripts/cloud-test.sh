#!/usr/bin/env bash
# Full Ravel test pass on another machine: builds .#ravel and .#ravel-tests there from a commit of
# this repository and runs, headless and in a throwaway HOME:
#   - an engine portability check (no AVX-512 in liblagom-web.so outside code picked by a runtime
#     CPUID check), and which CPU the tests ran on;
#   - every C++ test binary (ravel-*-tests, including ravel-known-bugs-tests when present);
#   - the packaged --smoke-test and every offscreen --verify-* gate from AGENTS.md;
#   - --verify-resume, which needs the tests-on shell;
#   - cargo test --workspace inside `nix develop`.
# It prints one results table and exits non-zero if anything failed.
#
# The default machine is the shared cloud builder (the same VM, lock and auto-stop ref-count as
# runic-cloud-build), so a pass proves the build runs on a CPU other than the one that built it.
#
# Usage:
#   scripts/cloud-test.sh [--rev REV | --worktree] [--host USER@HOST] [--copy-back] [--out FILE]
#     --rev REV      commit to test (default HEAD). Only committed files are sent.
#     --worktree     send the working tree as it is, uncommitted changes included.
#     --host U@H     any SSH machine with Nix (flakes on) instead of the cloud VM; no start/stop.
#     --copy-back    copy the built .#ravel closure (engine, SDK, shell) back to the local store.
#     --out FILE     also write the results table to FILE.
#     --skip-cargo   leave out cargo test.
# Cloud VM configuration, lock and ref-count: see scripts/lib/cloud-vm.sh (RUNIC_CLOUD_* as for
# runic-cloud-build; RUNIC_CLOUD_KEEP=1 leaves the VM running).
set -uo pipefail

# Everything runs inside main(), so editing this file during a long run can't change what runs.
main() {
ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
REV=HEAD
WORKTREE=0
HOST=""
COPY_BACK=0
OUT=""
SKIP_CARGO=0
while [ $# -gt 0 ]; do
  case "$1" in
    --rev) REV=$2; shift 2 ;;
    --worktree) WORKTREE=1; shift ;;
    --host) HOST=$2; shift 2 ;;
    --copy-back) COPY_BACK=1; shift ;;
    --out) OUT=$2; shift 2 ;;
    --skip-cargo) SKIP_CARGO=1; shift ;;
    -h|--help) sed -n '2,23p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "cloud-test: unknown argument: $1" >&2; exit 2 ;;
  esac
done

cd "$ROOT" || exit 2
if [ "$WORKTREE" = 1 ]; then
  LABEL="worktree-$(git rev-parse --short HEAD)"
else
  SHA=$(git rev-parse --verify "$REV^{commit}") || { echo "cloud-test: unknown revision $REV" >&2; exit 2; }
  LABEL=$(git rev-parse --short "$SHA")
  if [ -n "$(git status --porcelain --untracked-files=no)" ] && [ "$REV" = HEAD ]; then
    echo "cloud-test: note: uncommitted changes are not sent (use --worktree to include them)" >&2
  fi
fi

# shellcheck source=scripts/lib/cloud-vm.sh
. "$ROOT/scripts/lib/cloud-vm.sh"
cloud_vm_config
KEY=$CLOUD_KEY
SSH_OPTS=(-o BatchMode=yes -o StrictHostKeyChecking=accept-new -o ConnectTimeout=10 -o ServerAliveInterval=30)
[ -f "$KEY" ] && SSH_OPTS+=(-i "$KEY")

if [ -z "$HOST" ]; then
  cloud_vm_configured || { echo "cloud-test: no cloud VM configured (set RUNIC_CLOUD_* or use --host)" >&2; exit 69; }
  # Count as a VM user before queueing for the lock, so the VM stays up while builds wait.
  cloud_vm_register "ravel-cloud-test $ROOT"
  trap cloud_vm_release EXIT
  trap 'exit 130' INT TERM HUP
  cloud_vm_lock
  cloud_vm_start || { echo "cloud-test: VM $CLOUD_VM could not start" >&2; exit 69; }
  HOST=$CLOUD_HOST
else
  cloud_vm_lock
fi
SSH=(ssh "${SSH_OPTS[@]}" "$HOST")
ok=0
for _ in $(seq 1 30); do
  if "${SSH[@]}" true 2>/dev/null; then ok=1; break; fi
  sleep 5
done
[ "$ok" = 1 ] || { echo "cloud-test: $HOST not reachable over SSH" >&2; exit 69; }
echo "cloud-test: testing $LABEL on $HOST" >&2

# ---- send the source ----------------------------------------------------------------------------
REMOTE_DIR=ravel-cloud-test
"${SSH[@]}" "mkdir -p $REMOTE_DIR && rm -rf $REMOTE_DIR/src && mkdir -p $REMOTE_DIR/src" \
  || { echo "cloud-test: remote setup failed" >&2; exit 70; }
if [ "$WORKTREE" = 1 ]; then
  tar -C "$ROOT" --exclude=./build --exclude=./target --exclude=./result --exclude=./.git -cf - . \
    | "${SSH[@]}" "tar -C $REMOTE_DIR/src -xf -"
  send=("${PIPESTATUS[@]}")
else
  git -C "$ROOT" archive --format=tar "$SHA" | "${SSH[@]}" "tar -C $REMOTE_DIR/src -xf -"
  send=("${PIPESTATUS[@]}")
fi
[ "${send[0]}" = 0 ] && [ "${send[1]}" = 0 ] || { echo "cloud-test: sending the source failed" >&2; exit 70; }

# ---- build and test there -----------------------------------------------------------------------
# The run is started detached on the remote side (setsid), so a dropped SSH connection or a killed
# local shell doesn't abort a 30-minute engine build; this side follows its log until it ends.
REPORT=$(mktemp)
RUNNER=$(mktemp)
cat > "$RUNNER" <<'REMOTE'
set -uo pipefail
export NIX_CONFIG="experimental-features = nix-command flakes"
BASE=$HOME/ravel-cloud-test
SRC=$BASE/src
LOGS=$BASE/logs/$LABEL
rm -rf "$LOGS"; mkdir -p "$LOGS"
cd "$SRC" || exit 70
RESULTS=()
FAILED=0
record() { # name status seconds detail
  RESULTS+=("$(printf '| %-34s | %-4s | %5ss | %s |' "$1" "$2" "$3" "$4")")
  [ "$2" = PASS ] || [ "$2" = SKIP ] || FAILED=$((FAILED + 1))
  echo "[cloud-test] $2 $1 ($3 s) $4"
}
# A throwaway HOME/XDG tree per run; Qt offscreen; no session bus unless the host has a user bus.
# EXTRA_ENV adds variables for one step. The shell runs (smoke test, gates) get SHELL_ENV, which turns
# off MPRIS and Hyprland PiP IPC; the C++ test binaries do not, since some of them test exactly those.
SHELL_ENV="RAVEL_DISABLE_MPRIS=1 RAVEL_DISABLE_HYPRLAND_PIP_IPC=1"
sandbox_run() { # log-file command...
  local log=$1; shift
  local sb; sb=$(mktemp -d "${TMPDIR:-/tmp}/ravel-ct-XXXXXX")
  mkdir -p "$sb"/{home,config,data,state,cache,run,tmp}; chmod 700 "$sb/run"
  local bus="disabled:"
  [ -S "$BUS" ] && bus="unix:path=$BUS"
  env -i PATH="$PATH" LANG=C.UTF-8 HOME="$sb/home" XDG_CONFIG_HOME="$sb/config" XDG_DATA_HOME="$sb/data" \
    XDG_STATE_HOME="$sb/state" XDG_CACHE_HOME="$sb/cache" XDG_RUNTIME_DIR="$sb/run" TMPDIR="$sb/tmp" \
    QT_QPA_PLATFORM=offscreen DBUS_SESSION_BUS_ADDRESS="$bus" \
    ${EXTRA_ENV:-} timeout "${STEP_TIMEOUT:-900}" "$@" > "$log" 2>&1
  local rc=$?
  rm -rf "$sb"
  return $rc
}
step() { # name log detail-on-failure command...
  local name=$1 log=$2; shift 2
  local start=$SECONDS
  "$@"
  local rc=$?
  local secs=$((SECONDS - start))
  if [ $rc = 0 ]; then
    record "$name" PASS "$secs" "$(tail -n 1 "$log" 2>/dev/null | cut -c1-90 | tr '|' '/')"
  else
    local why="exit $rc"
    [ $rc = 132 ] && why="exit 132 (SIGILL: illegal instruction)"
    [ $rc = 124 ] && why="timed out"
    record "$name" FAIL "$secs" "$why; log $log"
  fi
}

echo "[cloud-test] host: $(hostname), $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ //'), $(nproc) CPUs, kernel $(uname -r)"

# Precondition: --verify-lifecycle freezes tabs through the systemd user manager, which it reaches
# over the user's D-Bus session bus. A user manager that was already running when the bus package
# was installed has not started dbus.socket yet; a new login would, so start it the same way.
BUS=/run/user/$(id -u)/bus
if [ ! -S "$BUS" ] && systemctl --user cat dbus.socket >/dev/null 2>&1; then
  systemctl --user start dbus.socket >/dev/null 2>&1 || true
fi
if [ ! -S "$BUS" ]; then
  echo "[cloud-test] FAIL precondition: no user D-Bus session bus at $BUS, so --verify-lifecycle cannot reach systemd."
  echo "[cloud-test] fix (Debian/Ubuntu): sudo apt-get install -y dbus-user-session, then log in again"
  echo "[cloud-test] (other distros: enable the dbus user socket, e.g. systemctl --user enable --now dbus.socket)"
  exit 3
fi
AVX512=$(grep -c -w avx512f /proc/cpuinfo || true)
echo "[cloud-test] CPU has AVX-512: $([ "$AVX512" -gt 0 ] && echo yes || echo no)"
# --verify-lifecycle 4b (frozen-tab-gives-memory-back) asks the kernel to reclaim a frozen tab's
# memory; anonymous memory can only go to swap or zram, so on a host with neither it cannot pass.
SWAP_KB=$(awk '/^SwapTotal:/ { print $2 }' /proc/meminfo)
echo "[cloud-test] swap: $((SWAP_KB / 1024)) MB"

start=$SECONDS
if nix build -L --out-link "$BASE/result-$LABEL" .#ravel .#ravel-tests > "$LOGS/build.log" 2>&1; then
  RAVEL=$(readlink -f "$BASE/result-$LABEL")
  TESTS=$(readlink -f "$BASE/result-$LABEL-1")
  record "nix build .#ravel .#ravel-tests" PASS $((SECONDS - start)) "$(basename "$RAVEL")"
else
  record "nix build .#ravel .#ravel-tests" FAIL $((SECONDS - start)) "log $LOGS/build.log"
  tail -n 40 "$LOGS/build.log"
  printf '%s\n' "${RESULTS[@]}"
  exit 1
fi
echo "[cloud-test] ravel: $RAVEL"
echo "[cloud-test] tests: $TESTS"
echo "RAVEL_OUT=$RAVEL"

# Engine portability: liblagom-web.so must not use AVX-512, whatever CPU built it.
# The only zmm code allowed is in functions that are picked at run time after a CPUID check,
# listed here by symbol: crc32fast 1.5 uses calculate_avx512 only when
# is_x86_feature_detected!("avx512f") && is_x86_feature_detected!("vpclmulqdq").
DISPATCHED_AVX512='crc32fast11specialized9pclmulqdq16calculate_avx512'
start=$SECONDS
ENGINE=$(nix eval --raw .#ladybird-engine.outPath 2>/dev/null)
LIB=$(readlink -f "$ENGINE/lib/liblagom-web.so" 2>/dev/null)
if [ -n "$LIB" ] && nix shell --inputs-from . nixpkgs#binutils -c objdump -d --no-show-raw-insn "$LIB" > "$LOGS/objdump.txt" 2>/dev/null; then
  ZMM=$(grep -c zmm "$LOGS/objdump.txt")
  YMM=$(grep -c ymm "$LOGS/objdump.txt")
  # Functions with zmm code, with their count, minus the runtime-dispatched ones.
  awk '/^[0-9a-f]+ <.*>:$/ { fn = $2 } /zmm/ { n[fn]++ } END { for (f in n) print n[f], f }' \
    "$LOGS/objdump.txt" | sort -rn > "$LOGS/zmm-functions.txt"
  rm -f "$LOGS/objdump.txt"
  STATIC_ZMM=$(grep -v -E "$DISPATCHED_AVX512" "$LOGS/zmm-functions.txt" | awk '{ s += $1 } END { print s + 0 }')
  if [ "$STATIC_ZMM" = 0 ]; then
    record "engine has no AVX-512 (zmm)" PASS $((SECONDS - start)) \
      "liblagom-web.so: $ZMM zmm, all in CPUID-dispatched code; $YMM ymm"
  else
    record "engine has no AVX-512 (zmm)" FAIL $((SECONDS - start)) \
      "liblagom-web.so: $STATIC_ZMM zmm outside CPUID-dispatched code (see zmm-functions.txt)"
  fi
else
  record "engine has no AVX-512 (zmm)" FAIL $((SECONDS - start)) "could not disassemble ${LIB:-liblagom-web.so}"
fi

# Every C++ test binary.
for t in "$TESTS"/libexec/ravel-tests/ravel-*-tests; do
  [ -x "$t" ] || continue
  n=$(basename "$t")
  step "$n" "$LOGS/$n.log" sandbox_run "$LOGS/$n.log" "$t"
done

# The packaged smoke test and the offscreen gates (AGENTS.md section 4).
STEP_TIMEOUT=300 EXTRA_ENV="$SHELL_ENV RAVEL_NO_SESSION=1" step "ravel-shell --smoke-test" "$LOGS/smoke-test.log" \
  sandbox_run "$LOGS/smoke-test.log" "$RAVEL/bin/ravel-shell" --smoke-test
GATES=(settings lifecycle palette icons context-actions autofill essentials clipboard auth-read agent-bridge
       ricing-onboarding popouts tile-folders import reader space-organizer theme-sync)
for g in "${GATES[@]}"; do
  EXTRA_ENV="$SHELL_ENV RAVEL_CLI_BIN=$RAVEL/bin/ravel" STEP_TIMEOUT=600 step "--verify-$g" "$LOGS/verify-$g.log" \
    sandbox_run "$LOGS/verify-$g.log" "$RAVEL/bin/ravel-shell" "--verify-$g"
done
# --verify-resume plays a fixture video that only the tests-on shell embeds.
EXTRA_ENV="$SHELL_ENV" STEP_TIMEOUT=600 step "--verify-resume (tests-on shell)" "$LOGS/verify-resume.log" \
  sandbox_run "$LOGS/verify-resume.log" "$TESTS/bin/ravel-shell" --verify-resume

if [ "${SKIP_CARGO:-0}" != 1 ]; then
  export CARGO_TARGET_DIR=$BASE/cargo-target
  start=$SECONDS
  if nix develop --command cargo test --workspace > "$LOGS/cargo-test.log" 2>&1; then
    record "cargo test --workspace" PASS $((SECONDS - start)) "$(grep -E '^test result' "$LOGS/cargo-test.log" | awk '{p+=$4; f+=$6} END {print p" passed, "f" failed"}')"
  else
    record "cargo test --workspace" FAIL $((SECONDS - start)) "log $LOGS/cargo-test.log"
  fi
fi

echo
echo "| Step | Result | Time | Detail |"
echo "| --- | --- | --- | --- |"
printf '%s\n' "${RESULTS[@]}"
echo
if [ "${SWAP_KB:-0}" = 0 ] && grep -q '^FAIL 4b\.' "$LOGS/verify-lifecycle.log" 2>/dev/null; then
  echo "[cloud-test] note: this host has no swap or zram, so --verify-lifecycle 4b (a frozen tab gives"
  echo "[cloud-test] memory back) has nowhere to reclaim into; that failure is the host, not the build."
fi
echo "[cloud-test] $FAILED step(s) failed; logs in $LOGS on $(hostname)"
[ "$FAILED" = 0 ]
REMOTE
"${SSH[@]}" "cat > $REMOTE_DIR/run.sh" < "$RUNNER" || { echo "cloud-test: sending the runner failed" >&2; exit 70; }
rm -f "$RUNNER"
"${SSH[@]}" "cd $REMOTE_DIR && rm -f run.rc && : > run.log && { LABEL='$LABEL' SKIP_CARGO=$SKIP_CARGO setsid bash -c 'bash run.sh > run.log 2>&1; echo \$? > run.rc' < /dev/null > /dev/null 2>&1 & }" \
  || { echo "cloud-test: starting the run failed" >&2; exit 70; }
shown=0
rc=""
misses=0
while [ -z "$rc" ]; do
  sleep 15
  if chunk=$("${SSH[@]}" "tail -n +$((shown + 1)) $REMOTE_DIR/run.log; echo '@@RC@@'; cat $REMOTE_DIR/run.rc 2>/dev/null || true" 2>/dev/null); then
    misses=0
    body=${chunk%@@RC@@*}
    rc=$(printf '%s' "${chunk##*@@RC@@}" | tr -d '[:space:]')
    # Show complete lines only; a line still being written is picked up on the next poll.
    if [ -z "$rc" ] && [ -n "$body" ] && [ "${body: -1}" != $'\n' ]; then
      case "$body" in *$'\n'*) body=${body%$'\n'*}$'\n' ;; *) body="" ;; esac
    fi
    if [ -n "$body" ]; then
      printf '%s' "$body" | tee -a "$REPORT"
      shown=$((shown + $(printf '%s' "$body" | grep -c '')))
    fi
  else
    misses=$((misses + 1))
    if [ "$misses" -ge 20 ]; then
      echo "cloud-test: lost contact with $HOST for 5 minutes (was the VM stopped?)" >&2
      rc=71
    fi
  fi
done

if [ "$COPY_BACK" = 1 ]; then
  RAVEL_OUT=$(sed -n 's/^RAVEL_OUT=//p' "$REPORT" | tail -n1)
  if [ -n "$RAVEL_OUT" ]; then
    echo "cloud-test: copying $RAVEL_OUT back" >&2
    NIX_SSHOPTS="${SSH_OPTS[*]}" nix copy --no-check-sigs --from "ssh-ng://$HOST?ssh-key=$KEY" "$RAVEL_OUT" >&2 \
      || echo "cloud-test: warning: copy-back failed" >&2
  fi
fi
if [ -n "$OUT" ]; then
  { echo "Ravel cloud test of $LABEL on $HOST, $(date -u +%Y-%m-%dT%H:%MZ)"; grep -v '^RAVEL_OUT=' "$REPORT"; } > "$OUT"
fi
rm -f "$REPORT"
exit $rc
}

# On one line, so bash has read the exit before main runs: editing this file during a run is safe.
main "$@"; exit $?
