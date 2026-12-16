#!/usr/bin/env bash
# Full Ravel test pass on another machine: builds .#ravel and .#ravel-tests there from a commit of
# this repository and runs, headless and in a throwaway HOME:
#   - an engine portability check: no AVX-512 in any engine library or helper outside code picked
#     by a runtime CPUID check; and which CPU the tests ran on;
#   - every C++ test binary (ravel-*-tests, including ravel-known-bugs-tests when present);
#   - the packaged --smoke-test and every offscreen `ravel-shell --verify-*` gate listed in
#     AGENTS.md section 4 (read from the commit under test);
#   - --verify-resume, which needs the tests-on shell;
#   - cargo test --workspace inside `nix develop`.
# It prints one results table and exits non-zero if anything failed.
#
# The default machine is the shared cloud builder (the same VM, lock and auto-stop ref-count as
# runic-cloud-build), so a pass proves the build runs on a CPU other than the one that built it.
# Each run gets its own directory there (~/ravel-cloud-test/runs/<commit>-<time>-<pid>), and a lock
# on that machine (~/ravel-cloud-test/run.lock) keeps a run that outlived its local script from
# overlapping the next one. The newest 5 run directories (and their result GC roots) are kept.
#
# Usage:
#   scripts/cloud-test.sh [--rev REV | --worktree] [--host USER@HOST] [--copy-back] [--out FILE]
#     --rev REV      commit to test (default HEAD). Only committed files are sent.
#     --worktree     send the working tree as it is, uncommitted changes included (tracked and
#                    untracked files, not ignored ones).
#     --host U@H     any SSH machine with Nix (flakes on) instead of the cloud VM; no start/stop.
#     --copy-back    copy the built .#ravel closure (engine, SDK, shell) back to the local store,
#                    rooted at ~/.cache/ravel/gc-roots/cloud-test-last.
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
    -h|--help) sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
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
REPORT=""
RUNNER=""
cleanup() {
  rm -f "$REPORT" "$RUNNER"
  cloud_vm_release
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
SSH_OPTS=(-o BatchMode=yes -o StrictHostKeyChecking=accept-new -o ConnectTimeout=10 -o ServerAliveInterval=30)
[ -f "$KEY" ] && SSH_OPTS+=(-i "$KEY")

if [ -z "$HOST" ]; then
  cloud_vm_configured || { echo "cloud-test: no cloud VM configured (set RUNIC_CLOUD_* or use --host)" >&2; exit 69; }
  # Count as a VM user before queueing for the lock, so the VM stays up while builds wait.
  cloud_vm_register "ravel-cloud-test $ROOT"
  cloud_vm_lock
  cloud_vm_start || { echo "cloud-test: VM $CLOUD_VM could not start" >&2; exit 69; }
  HOST=$CLOUD_HOST
else
  cloud_vm_lock
fi
SSH=(cloud_nolock ssh "${SSH_OPTS[@]}" "$HOST")
ok=0
for _ in $(seq 1 30); do
  if "${SSH[@]}" true 2>/dev/null; then ok=1; break; fi
  sleep 5
done
[ "$ok" = 1 ] || { echo "cloud-test: $HOST not reachable over SSH" >&2; exit 69; }
echo "cloud-test: testing $LABEL on $HOST" >&2

# ---- send the source ----------------------------------------------------------------------------
# Every run has its own directory, so nothing here touches files a previous run may still use.
# The runner gives every source file a fresh mtime once it holds run.lock (fresh_mtimes): git archive
# stamps files with the commit time, and even "now" at send time can be older than the shared cargo
# target's last build when an earlier run is still going, so cargo would take this tree as unchanged
# and test the previous run's code. tar -m here only keeps the commit time out of the extracted tree.
REMOTE_DIR=ravel-cloud-test
RUN_DIR=$REMOTE_DIR/runs/$LABEL-$(date +%Y%m%d-%H%M%S)-$$
"${SSH[@]}" "mkdir -p $RUN_DIR/src" || { echo "cloud-test: remote setup failed" >&2; exit 70; }
if [ "$WORKTREE" = 1 ]; then
  # Tracked and untracked files, but nothing .gitignore excludes (build output, local secrets).
  git -C "$ROOT" ls-files -z -co --exclude-standard | tar -C "$ROOT" --null -T - -cf - \
    | "${SSH[@]}" "tar -m -C $RUN_DIR/src -xf -"
  send=("${PIPESTATUS[@]}")
  send=("${send[1]}" "${send[2]}")
else
  git -C "$ROOT" archive --format=tar "$SHA" | "${SSH[@]}" "tar -m -C $RUN_DIR/src -xf -"
  send=("${PIPESTATUS[@]}")
fi
[ "${send[0]}" = 0 ] && [ "${send[1]}" = 0 ] || { echo "cloud-test: sending the source failed" >&2; exit 70; }

# ---- build and test there -----------------------------------------------------------------------
# The run is started detached on the remote side (setsid), so a dropped SSH connection or a killed
# local shell doesn't abort a 30-minute engine build; this side follows its log until it ends.
REPORT=$(mktemp)
RUNNER=$(mktemp)
# The runner: the step bookkeeping (scripts/lib/cloud-test-steps.sh, tested by
# scripts/tests/cloud-test-steps.sh), then the steps themselves.
{ echo 'set -uo pipefail'; cat "$ROOT/scripts/lib/cloud-test-steps.sh"; } > "$RUNNER" \
  || { echo "cloud-test: cannot read scripts/lib/cloud-test-steps.sh" >&2; exit 70; }
cat >> "$RUNNER" <<'REMOTE'
# Runs on the test machine, from $RUN_DIR (its own directory), under ~/ravel-cloud-test/run.lock.
# Inputs from the environment: LABEL, RUN_DIR, SKIP_CARGO.
main() {
export NIX_CONFIG="experimental-features = nix-command flakes"
BASE=$HOME/ravel-cloud-test
SRC=$RUN_DIR/src
LOGS=$RUN_DIR/logs
mkdir -p "$LOGS"
cd "$SRC" || return 70
# Under run.lock: newer than anything an earlier run built in the shared cargo target (see above).
fresh_mtimes . || return 70

# Keep the newest 5 run directories (each holds its build's result GC roots); drop the layout
# from before runs had their own directories.
find "$BASE/runs" -mindepth 1 -maxdepth 1 -type d -printf '%T@ %p\n' 2>/dev/null | sort -rn \
  | awk -v me="$RUN_DIR" '$2 != me { n++; if (n > 4) print $2 }' | while IFS= read -r old; do rm -rf "$old"; done
rm -rf "$BASE/src" "$BASE/logs"
rm -f "$BASE"/result-* "$BASE/run.sh" "$BASE/run.log" "$BASE/run.rc"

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
  # shellcheck disable=SC2086 # EXTRA_ENV is a list of NAME=value words
  env -i PATH="$PATH" LANG=C.UTF-8 HOME="$sb/home" XDG_CONFIG_HOME="$sb/config" XDG_DATA_HOME="$sb/data" \
    XDG_STATE_HOME="$sb/state" XDG_CACHE_HOME="$sb/cache" XDG_RUNTIME_DIR="$sb/run" TMPDIR="$sb/tmp" \
    QT_QPA_PLATFORM=offscreen DBUS_SESSION_BUS_ADDRESS="$bus" \
    ${EXTRA_ENV:-} timeout "${STEP_TIMEOUT:-900}" "$@" > "$log" 2>&1
  local rc=$?
  rm -rf "$sb"
  return $rc
}

echo "[cloud-test] host: $(hostname), $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ //'), $(nproc) CPUs, kernel $(uname -r)"
echo "[cloud-test] run directory: $RUN_DIR"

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
  return 3
fi
AVX512=$(grep -c -w avx512f /proc/cpuinfo || true)
echo "[cloud-test] CPU has AVX-512: $([ "$AVX512" -gt 0 ] && echo yes || echo no)"

# Precondition: --verify-lifecycle 4b (a frozen tab gives memory back) asks the kernel to reclaim
# a frozen tab's memory. Anonymous memory can only go to swap or zram, so without either 4b fails.
SWAP_KB=$(awk '/^SwapTotal:/ { print $2 }' /proc/meminfo)
SWAPS=$(awk 'NR > 1 { printf "%s%s %d MB", sep, $1, $3 / 1024; sep = ", " }' /proc/swaps)
if [ "${SWAP_KB:-0}" -gt 0 ]; then
  record "host has swap or zram (lifecycle 4b)" PASS 0 "$SWAPS"
else
  record "host has swap or zram (lifecycle 4b)" FAIL 0 \
    "none, so lifecycle 4b will fail. Debian: apt-get install systemd-zram-generator; zram-size = min(ram / 4, 8192)"
fi

start=$SECONDS
if nix build -L --out-link "$RUN_DIR/result" .#ravel .#ravel-tests > "$LOGS/build.log" 2>&1; then
  RAVEL=$(readlink -f "$RUN_DIR/result")
  TESTS=$(readlink -f "$RUN_DIR/result-1")
  record "nix build .#ravel .#ravel-tests" PASS $((SECONDS - start)) "$(basename "$RAVEL")"
else
  record "nix build .#ravel .#ravel-tests" FAIL $((SECONDS - start)) "log logs/build.log"
  tail -n 40 "$LOGS/build.log"
  printf '%s\n' "${RESULTS[@]}"
  return 1
fi
echo "[cloud-test] ravel: $RAVEL"
echo "[cloud-test] tests: $TESTS"
echo "RAVEL_OUT=$RAVEL"

# Engine portability: no AVX-512 (zmm) in any ELF file of the engine, whatever CPU built it, except
# in functions that only run after a runtime CPUID check, listed here by (mangled) name:
#  - crc32fast 1.5: calculate_avx512, used only if is_x86_feature_detected!("avx512f") and
#    ("vpclmulqdq");
#  - jxl-rs (jxl_simd): the *::avx512 kernels, used only if is_x86_feature_detected!("avx512f")
#    and ("avx512bw");
#  - core::arch::x86::avx512* intrinsics that were not inlined: they are themselves
#    #[target_feature(enable = "avx512f")] and only called from the kernels above.
# If the CPU baseline breaks, AVX-512 shows up inlined in ordinary functions, which this catches.
DISPATCHED_AVX512='crc32fast11specialized9pclmulqdq16calculate_avx512|jxl.*6avx512|core_arch3x86[0-9]+avx512'
start=$SECONDS
ENGINE=$(nix eval --raw .#ladybird-engine.unwrapped.outPath 2>/dev/null)
OBJDUMP=$(nix shell --inputs-from . nixpkgs#binutils -c sh -c 'command -v objdump' 2>/dev/null)
if [ -d "$ENGINE/lib" ] && [ -n "$OBJDUMP" ]; then
  : > "$LOGS/zmm-functions.txt"
  elf=0 bad=0 static=0 dispatched=""
  while IFS= read -r -d '' f; do
    [ "$(head -c 4 "$f" | od -An -tx1 | tr -d ' \n')" = 7f454c46 ] || continue
    elf=$((elf + 1))
    if ! "$OBJDUMP" -d --no-show-raw-insn "$f" > "$LOGS/objdump.txt" 2>/dev/null; then
      bad=$((bad + 1)); continue
    fi
    lib=$(basename "$f")
    awk -v lib="$lib" '/^[0-9a-f]+ <.*>:$/ { fn = $2 } /zmm/ { n[fn]++ } END { for (f in n) print lib, n[f], f }' \
      "$LOGS/objdump.txt" | sort -k2,2rn >> "$LOGS/zmm-functions.txt"
  done < <(find "$ENGINE/bin" "$ENGINE/lib" "$ENGINE/libexec" -type f -print0 2>/dev/null)
  rm -f "$LOGS/objdump.txt"
  static=$(grep -v -E "$DISPATCHED_AVX512" "$LOGS/zmm-functions.txt" | awk '{ s += $2 } END { print s + 0 }')
  dispatched=$(awk '{ n[$1] += $2 } END { for (l in n) printf "%s %d\n", l, n[l] }' "$LOGS/zmm-functions.txt" \
    | sort -k2,2rn | sed -E 's/^(\.?ladybird-|liblagom-)//; s/\.so[.0-9]*//; s/-wrapped//' | paste -sd ',' | sed 's/,/, /g')
  if [ "$elf" = 0 ] || [ "$bad" -gt 0 ]; then
    record "engine has no AVX-512 (zmm)" FAIL $((SECONDS - start)) "$elf ELF files, $bad could not be disassembled"
  elif [ "$static" = 0 ]; then
    record "engine has no AVX-512 (zmm)" PASS $((SECONDS - start)) \
      "$elf ELF files; zmm only in CPUID-dispatched code (${dispatched:-none})"
  else
    record "engine has no AVX-512 (zmm)" FAIL $((SECONDS - start)) \
      "$static zmm outside CPUID-dispatched code; see logs/zmm-functions.txt"
  fi
else
  record "engine has no AVX-512 (zmm)" FAIL $((SECONDS - start)) "engine or objdump not found"
fi

# Every C++ test binary.
for t in "$TESTS"/libexec/ravel-tests/ravel-*-tests; do
  [ -x "$t" ] || continue
  n=$(basename "$t")
  step "$n" "$LOGS/$n.log" sandbox_run "$LOGS/$n.log" "$t"
done

# The packaged smoke test and the offscreen gates: every `ravel-shell --verify-*` line in AGENTS.md
# section 4 of the commit under test, so a new gate is picked up without editing this script. A gate
# that fails only on timing checks gets one retry (other users share the VM; see step()).
STEP_TIMEOUT=300 EXTRA_ENV="$SHELL_ENV RAVEL_NO_SESSION=1" step "ravel-shell --smoke-test" "$LOGS/smoke-test.log" \
  sandbox_run "$LOGS/smoke-test.log" "$RAVEL/bin/ravel-shell" --smoke-test
mapfile -t GATES < <(sed -n '/^## 4\./,/^## 5\./p' AGENTS.md | grep -oE 'ravel-shell --verify-[a-z0-9-]+' \
  | sed 's/.*--verify-//' | awk '!seen[$0]++' | grep -vx resume)
if [ "${#GATES[@]}" -gt 0 ]; then
  record "gates listed in AGENTS.md section 4" PASS 0 "${#GATES[@]}: ${GATES[*]}"
else
  record "gates listed in AGENTS.md section 4" FAIL 0 "none found"
fi
for g in "${GATES[@]}"; do
  RETRY_TIMING=1 EXTRA_ENV="$SHELL_ENV RAVEL_CLI_BIN=$RAVEL/bin/ravel" STEP_TIMEOUT=600 step "--verify-$g" "$LOGS/verify-$g.log" \
    sandbox_run "$LOGS/verify-$g.log" "$RAVEL/bin/ravel-shell" "--verify-$g"
done
# --verify-resume plays a fixture video that only the tests-on shell embeds.
EXTRA_ENV="$SHELL_ENV" STEP_TIMEOUT=600 step "--verify-resume (tests-on shell)" "$LOGS/verify-resume.log" \
  sandbox_run "$LOGS/verify-resume.log" "$TESTS/bin/ravel-shell" --verify-resume

# The rules' tests (timing retries, and the stale-cargo race with a real cargo from the commit's dev
# shell). The copy sent with this runner is the one that ran this table; when the commit under test
# has a different copy (a branch tested from another checkout), that one runs as well, so a branch
# that breaks the rules fails here and not after its merge.
rules_test() { # DIR LOG: run DIR/tests/cloud-test-steps.sh, which sources DIR/lib
  if [ "${SKIP_CARGO:-0}" != 1 ]; then
    nix develop --command bash "$1/tests/cloud-test-steps.sh"
  else
    bash "$1/tests/cloud-test-steps.sh"
  fi > "$2" 2>&1
}
RULES=$RUN_DIR/rules
if [ ! -f scripts/tests/cloud-test-steps.sh ] || [ ! -f scripts/lib/cloud-test-steps.sh ]; then
  step "cloud-test rules (sent; none in commit)" "$LOGS/cloud-test-steps.log" rules_test "$RULES" "$LOGS/cloud-test-steps.log"
elif cmp -s scripts/lib/cloud-test-steps.sh "$RULES/lib/cloud-test-steps.sh" \
     && cmp -s scripts/tests/cloud-test-steps.sh "$RULES/tests/cloud-test-steps.sh"; then
  step "cloud-test rules (sent = commit's)" "$LOGS/cloud-test-steps.log" rules_test "$RULES" "$LOGS/cloud-test-steps.log"
else
  step "cloud-test rules (sent copy)" "$LOGS/cloud-test-steps.log" rules_test "$RULES" "$LOGS/cloud-test-steps.log"
  step "cloud-test rules (commit's copy)" "$LOGS/cloud-test-steps-commit.log" rules_test "$SRC/scripts" "$LOGS/cloud-test-steps-commit.log"
fi

if [ "${SKIP_CARGO:-0}" != 1 ]; then
  export CARGO_TARGET_DIR=$BASE/cargo-target
  if [ -d "$CARGO_TARGET_DIR" ] && newer_than "$CARGO_TARGET_DIR" "$SRC/Cargo.toml"; then
    # Something there is newer than sources touched at the start of this run (under run.lock): a
    # clock step, or a cargo left over from an earlier run. Cargo could take this tree as unchanged.
    echo "[cloud-test] a build newer than this run's sources is in the shared cargo target (clock step or a stray cargo); rebuilding from scratch"
    rm -rf "$CARGO_TARGET_DIR"
  fi
  start=$SECONDS
  # cargo clean -p for every workspace crate first: they rebuild anyway (fresh_mtimes), and then no
  # mtime question (a clock step, a stray cargo still writing) can hand this run another tree's
  # build. Registry dependencies stay cached.
  if nix develop --command bash -c "$(declare -f clean_workspace_crates); clean_workspace_crates && cargo test --workspace" \
       > "$LOGS/cargo-test.log" 2>&1; then
    record "cargo test --workspace" PASS $((SECONDS - start)) "$(grep -E '^test result' "$LOGS/cargo-test.log" | awk '{p+=$4; f+=$6} END {print p" passed, "f" failed"}'); $(grep -m1 '^cargo clean -p:' "$LOGS/cargo-test.log" | cut -d: -f2- | sed 's/^ //')"
  else
    record "cargo test --workspace" FAIL $((SECONDS - start)) "log logs/cargo-test.log"
  fi
else
  record "cargo test --workspace" SKIP 0 "--skip-cargo"
fi

echo
echo "| Step | Result | Time | Detail |"
echo "| --- | --- | --- | --- |"
printf '%s\n' "${RESULTS[@]}"
echo
if [ "${SWAP_KB:-0}" = 0 ] && [ "$(grep -c '^FAIL' "$LOGS/verify-lifecycle.log" 2>/dev/null)" = 1 ] \
   && grep -q '^FAIL 4b\.' "$LOGS/verify-lifecycle.log"; then
  echo "[cloud-test] note: this host has no swap or zram, so --verify-lifecycle 4b (a frozen tab gives"
  echo "[cloud-test] memory back) has nowhere to reclaim into; that failure is the host, not the build."
fi
echo "[cloud-test] $FAILED step(s) failed, $SKIPPED skipped, $RETRIED retried once for timing; logs in $LOGS on $(hostname)"
[ "$FAILED" = 0 ]
}
main "$@"; exit $?
REMOTE
"${SSH[@]}" "cat > $RUN_DIR/run.sh" < "$RUNNER" || { echo "cloud-test: sending the runner failed" >&2; exit 70; }
# The runner's rules and their tests, from this checkout (the commit under test may predate them).
tar -C "$ROOT/scripts" -cf - lib/cloud-test-steps.sh tests/cloud-test-steps.sh \
  | "${SSH[@]}" "mkdir -p $RUN_DIR/rules && tar -m -C $RUN_DIR/rules -xf -" \
  || { echo "cloud-test: sending the runner's tests failed" >&2; exit 70; }
# A run from an earlier cloud-test can outlive its local script (Ctrl-C, lost contact); it holds
# run.lock on the remote side until it ends. Wait for it rather than run alongside it. flock -o: the
# run's own processes don't inherit the lock, so a helper left running can't hold it forever. The
# trade-off: if only the flock process dies (OOM killer), the lock is free while run.sh goes on.
waited=0
until "${SSH[@]}" "flock -n $REMOTE_DIR/run.lock true"; do
  [ "$waited" = 0 ] && echo "cloud-test: a previous cloud-test is still running on $HOST; waiting for it..." >&2
  waited=$((waited + 30))
  [ "$waited" -ge 5400 ] && { echo "cloud-test: the previous run on $HOST did not end within 90 minutes" >&2; exit 75; }
  sleep 30
done
"${SSH[@]}" "cd $RUN_DIR && : > run.log && { LABEL='$LABEL' RUN_DIR=\$HOME/$RUN_DIR SKIP_CARGO=$SKIP_CARGO setsid flock -o \$HOME/$REMOTE_DIR/run.lock bash -c 'bash run.sh > run.log 2>&1; echo \$? > run.rc' < /dev/null > /dev/null 2>&1 & }" \
  || { echo "cloud-test: starting the run failed" >&2; exit 70; }
shown=0
rc=""
misses=0
while [ -z "$rc" ]; do
  sleep 15
  if chunk=$("${SSH[@]}" "tail -n +$((shown + 1)) $RUN_DIR/run.log; echo '@@RC@@'; cat $RUN_DIR/run.rc 2>/dev/null || true" 2>/dev/null); then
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
    if NIX_SSHOPTS="${SSH_OPTS[*]}" cloud_nolock nix copy --no-check-sigs --from "ssh-ng://$HOST?ssh-key=$KEY" "$RAVEL_OUT" >&2; then
      mkdir -p "$HOME/.cache/ravel/gc-roots"
      nix-store --realise --add-root "$HOME/.cache/ravel/gc-roots/cloud-test-last" --indirect "$RAVEL_OUT" > /dev/null \
        && echo "cloud-test: rooted at ~/.cache/ravel/gc-roots/cloud-test-last" >&2
    else
      echo "cloud-test: warning: copy-back failed" >&2
    fi
  fi
fi
if [ -n "$OUT" ]; then
  { echo "Ravel cloud test of $LABEL on $HOST, $(date -u +%Y-%m-%dT%H:%MZ)"; grep -v '^RAVEL_OUT=' "$REPORT"; } > "$OUT"
fi
exit $rc
}

# On one line, so bash has read the exit before main runs: editing this file during a run is safe.
main "$@"; exit $?
