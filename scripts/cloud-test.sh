#!/usr/bin/env bash
# Tier 2. For incremental iteration and review rounds use scripts/cloud-fast.sh.
# Full Ravel test pass on another machine: builds .#ravel and .#ravel-tests there from a commit of
# this repository and runs, headless and in a throwaway HOME:
#   - an engine portability check: no AVX-512 in any engine library or helper outside code picked
#     by a runtime CPUID check; and which CPU the tests ran on;
#   - every C++ test binary (ravel-*-tests, including ravel-known-bugs-tests when present);
#   - the packaged --smoke-test and every offscreen `ravel-shell --verify-*` gate listed in
#     AGENTS.md section 4 (read from the commit under test);
#   - --verify-resume, which needs the tests-on shell;
#   - --render-check=<local page> with --verify-frosted-peek;
#   - scripts/ribbon-drawing-check.sh: the welcome ribbon's shaders on software OpenGL;
#   - scripts/mini-ravel-desktop-check.sh: Mini Ravel on an invisible Sway and Niri;
#   - scripts/blended-tile-check.sh: a page drawn through software Vulkan (skipped without /dev/udmabuf);
#   - --verify-media-mpris on a throwaway private D-Bus (never the host session bus);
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
#   scripts/cloud-test.sh [--rev REV | --worktree] [--host USER@HOST] [--copy-back | --install-local] [--out FILE]
#     --rev REV      commit to test (default HEAD). Only committed files are sent.
#     --worktree     send the working tree as it is, uncommitted changes included (tracked and
#                    untracked files, not ignored ones).
#     --host U@H     any SSH machine with Nix (flakes on) instead of the cloud VM; no start/stop.
#     --key FILE     SSH key for --host; that host's key is then kept next to FILE (known_hosts),
#                    not in ~/.ssh/known_hosts (for throwaway VMs)
#     --no-lock      with --host and --key: don't wait for ~/.cache/ravel/cloud-build.lock (a
#                    machine of your own, such as the nightly's Spot VM, is not the shared
#                    builder). Refused without --host, or with the shared builder's key.
#     --copy-back    copy the built .#ravel closure (engine, SDK, shell) back to the local store,
#                    rooted at ~/.cache/ravel/gc-roots/cloud-test-last.
#     --install-local  after a full pass on the shared VM, copy with signature checks,
#                    smoke-test and update the existing RAV-399 local launcher.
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
INSTALL_LOCAL=0
OUT=""
SKIP_CARGO=0
HOST_KEY=""
NO_LOCK=0
while [ $# -gt 0 ]; do
  case "$1" in
    --rev) REV=$2; shift 2 ;;
    --worktree) WORKTREE=1; shift ;;
    --host) HOST=$2; shift 2 ;;
    --key) HOST_KEY=$2; shift 2 ;;
    --no-lock) NO_LOCK=1; shift ;;
    --copy-back) COPY_BACK=1; shift ;;
    --install-local) INSTALL_LOCAL=1; shift ;;
    --out) OUT=$2; shift 2 ;;
    --skip-cargo) SKIP_CARGO=1; shift ;;
    -h|--help) sed -n '2,/^set -uo pipefail/{ /^#/p; }' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "cloud-test: unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [ "$INSTALL_LOCAL" = 1 ] && { [ -n "$HOST$HOST_KEY" ] || ((COPY_BACK || WORKTREE || SKIP_CARGO || NO_LOCK)); }; then
  echo "cloud-test: --install-local requires a commit, shared VM, full checks and signed copy" >&2
  exit 2
fi

# --no-lock is only for a machine of one's own: never the shared builder, which every Ravel run
# shares under the lock.
if [ "$NO_LOCK" = 1 ]; then
  [ -n "$HOST" ] || { echo "cloud-test: --no-lock needs --host (the shared builder is always used under the lock)" >&2; exit 2; }
  [ -n "$HOST_KEY" ] || { echo "cloud-test: --no-lock needs --key: the throwaway machine's own SSH key" >&2; exit 2; }
fi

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
KEY=${HOST_KEY:-$CLOUD_KEY}
REPORT=""
RUNNER=""
FOLLOWER=""
cleanup() {
  [ -z "$FOLLOWER" ] || kill "$FOLLOWER" 2>/dev/null
  rm -f "$REPORT" "$RUNNER"
  cloud_vm_release
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
SSH_OPTS=(-o BatchMode=yes -o StrictHostKeyChecking=yes -o UpdateHostKeys=no -o ConnectTimeout=10 -o ServerAliveInterval=30)
[ -f "$KEY" ] && SSH_OPTS+=(-i "$KEY")
# A throwaway host's key goes next to its SSH key, not into ~/.ssh/known_hosts.
[ -n "$HOST" ] && [ -n "$HOST_KEY" ] && SSH_OPTS+=(-o UserKnownHostsFile="$(dirname "$HOST_KEY")/known_hosts")

if [ -z "$HOST" ]; then
  cloud_vm_configured || { echo "cloud-test: no cloud VM configured (set RUNIC_CLOUD_* or use --host)" >&2; exit 69; }
  # Count as a VM user before queueing for the lock, so the VM stays up while builds wait.
  cloud_vm_register "ravel-cloud-test $ROOT"
  cloud_vm_lock
  cloud_vm_start || { echo "cloud-test: VM $CLOUD_VM could not start" >&2; exit 69; }
  HOST=$CLOUD_HOST
  SSH_OPTS+=("${CLOUD_SSH_HOSTKEY_OPTS[@]}")
elif [ "$NO_LOCK" = 0 ]; then
  cloud_vm_lock
elif [ "$(readlink -f "$HOST_KEY")" = "$(readlink -f "$CLOUD_KEY")" ]; then
  echo "cloud-test: --no-lock with the shared builder's key: that is the shared builder; drop --no-lock" >&2
  exit 2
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
  [ "${send[0]}" = 0 ] && [ "${send[1]}" = 0 ] && [ "${send[2]}" = 0 ] \
    || { echo "cloud-test: sending the source failed" >&2; exit 70; }
else
  git -C "$ROOT" archive --format=tar "$SHA" | "${SSH[@]}" "tar -m -C $RUN_DIR/src -xf -"
  send=("${PIPESTATUS[@]}")
  [ "${send[0]}" = 0 ] && [ "${send[1]}" = 0 ] \
    || { echo "cloud-test: sending the source failed" >&2; exit 70; }
fi

# ---- build and test there -----------------------------------------------------------------------
# The run is started detached on the remote side (setsid), so a dropped SSH connection or a killed
# local shell doesn't abort a 30-minute engine build; this side follows its log until it ends.
REPORT=$(mktemp)
RUNNER=$(mktemp)
# The runner: the shared step library (scripts/lib/test-steps.sh, whose rules
# scripts/tests/cloud-test-steps.sh checks), then this script's body.
{ echo 'set -uo pipefail'; cat "$ROOT/scripts/lib/test-steps.sh"; } > "$RUNNER" \
  || { echo "cloud-test: cannot read scripts/lib/test-steps.sh" >&2; exit 70; }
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

echo "[cloud-test] host: $(hostname), $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ //'), $(nproc) CPUs, kernel $(uname -r)"
echo "[cloud-test] run directory: $RUN_DIR"

check_user_bus || return 3
AVX512=$(grep -c -w avx512f /proc/cpuinfo || true)
echo "[cloud-test] CPU has AVX-512: $([ "$AVX512" -gt 0 ] && echo yes || echo no)"

check_swap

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

# Every C++ test binary, the packaged smoke test, the offscreen gates and --verify-resume. The gates
# are the `ravel-shell --verify-*` lines of AGENTS.md section 4 of the commit under test, so a new
# gate is picked up without editing this script. A gate that fails only on timing checks gets one
# retry (other users share the VM; see step()).
run_cxx_tests "$TESTS" "$LOGS"
sed -n '/^## 4\./,/^## 5\./p' AGENTS.md > "$LOGS/agents-section-4.md"
mapfile -t GATES < <(shell_gates "$LOGS/agents-section-4.md")
if [ "${#GATES[@]}" -gt 0 ]; then
  record "gates listed in AGENTS.md section 4" PASS 0 "${#GATES[@]}: ${GATES[*]}"
else
  record "gates listed in AGENTS.md section 4" FAIL 0 "none found"
fi
GATE_RETRY_TIMING=1 run_shell_gates "$RAVEL" "$TESTS" "$LOGS/agents-section-4.md" "$LOGS"

RENDER_PAGE='data:text/html,%3Ctitle%3ERavel%20render%20check%3C/title%3E%3Cbody%20style%3D%22background%3A%231d4ed8%3Bcolor%3A%23fff%3Bfont%3A32px%20sans-serif%22%3E%3Ch1%3ERavel%20render%20check%3C/h1%3E%3C/body%3E'
EXTRA_ENV="$SHELL_ENV" STEP_TIMEOUT=300 \
  step "--verify-frosted-peek (render)" "$LOGS/verify-frosted-peek.log" \
  sandbox_run "$LOGS/verify-frosted-peek.log" "$TESTS/bin/ravel-shell" "--render-check=$RENDER_PAGE" --verify-frosted-peek

# The welcome's ending with its shaders (RAV-182, RAV-201): the offscreen gates draw in software and never run them.
WESTON=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#weston 2>/dev/null | head -n 1)
MESA=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#mesa 2>/dev/null | head -n 1)
if [ -n "$WESTON" ] && [ -n "$MESA" ]; then
  EXTRA_ENV="$SHELL_ENV WESTON=$WESTON MESA=$MESA" STEP_TIMEOUT=300 \
    step "ribbon-drawing-check.sh (software OpenGL)" "$LOGS/ribbon-drawing.log" \
    sandbox_run "$LOGS/ribbon-drawing.log" scripts/ribbon-drawing-check.sh "$TESTS/bin/ravel-shell"
else
  record "ribbon-drawing-check.sh (software OpenGL)" FAIL 0 "no nixpkgs#weston or nixpkgs#mesa"
fi

# Mini Ravel on a desktop with workspaces (RAV-305): the offscreen gates have none.
SWAY=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#sway-unwrapped 2>/dev/null | head -n 1)
NIRI=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#niri 2>/dev/null | head -n 1)
if [ -n "$SWAY" ] && [ -n "$NIRI" ] && [ -n "$MESA" ]; then
  EXTRA_ENV="$SHELL_ENV SWAY=$SWAY NIRI=$NIRI MESA=$MESA" STEP_TIMEOUT=600 \
    step "mini-ravel-desktop-check.sh (Sway, Niri)" "$LOGS/mini-ravel-desktop.log" \
    sandbox_run "$LOGS/mini-ravel-desktop.log" scripts/mini-ravel-desktop-check.sh "$TESTS/bin/ravel-shell"
else
  record "mini-ravel-desktop-check.sh (Sway, Niri)" FAIL 0 "no nixpkgs#sway-unwrapped, nixpkgs#niri or nixpkgs#mesa"
fi

# Pages drawn the way a graphics card draws them, on Mesa's software Vulkan (RAV-317): every other step here
# has its pages drawn by the CPU, because the engine doesn't use a software driver unless it is told to.
# Mesa's driver can only share pictures the way the engine needs through /dev/udmabuf, which Debian's cloud
# kernel leaves out (CONFIG_UDMABUF), so there this is skipped, never passed.
if [ ! -w /dev/udmabuf ]; then
  record "blended-tile-check.sh (software Vulkan)" SKIP 0 "no usable /dev/udmabuf (kernel without CONFIG_UDMABUF?); run it on a desktop"
elif [ -n "$MESA" ]; then
  EXTRA_ENV="$SHELL_ENV MESA=$MESA" STEP_TIMEOUT=300 \
    step "blended-tile-check.sh (software Vulkan)" "$LOGS/blended-tile.log" \
    sandbox_run "$LOGS/blended-tile.log" scripts/blended-tile-check.sh "$RAVEL/bin/ravel-shell"
else
  record "blended-tile-check.sh (software Vulkan)" FAIL 0 "no nixpkgs#mesa"
fi

# What setting a getter-only property tells a script (RAV-339): a page checks 35 cases. This is also the test that decides
# when pins/ladybird-patches/0002-getter-only-message.patch can go.
STEP_TIMEOUT=300 step "getter-only-message/run.sh" "$LOGS/getter-only-message.log" \
  sandbox_run "$LOGS/getter-only-message.log" tests/ladybird-regressions/getter-only-message/run.sh --ravel "$RAVEL"

# --verify-media-mpris registers org.mpris.MediaPlayer2.ravel on the session bus, so it runs
# only on a throwaway private D-Bus (and without RAVEL_DISABLE_MPRIS=1).
DBUS_RUN_SESSION=$(command -v dbus-run-session 2>/dev/null \
  || nix shell --inputs-from . nixpkgs#dbus -c sh -c 'command -v dbus-run-session' 2>/dev/null || true)
if [ -n "$DBUS_RUN_SESSION" ]; then
  EXTRA_ENV="RAVEL_DISABLE_HYPRLAND_PIP_IPC=1" STEP_TIMEOUT=600 \
    step "--verify-media-mpris (private bus)" "$LOGS/verify-media-mpris.log" \
    sandbox_run_private_dbus "$LOGS/verify-media-mpris.log" "$TESTS/bin/ravel-shell" --verify-media-mpris
else
  record "--verify-media-mpris (private bus)" FAIL 0 "dbus-run-session not found (neither on PATH nor in nixpkgs#dbus)"
fi

# Section 4's Python checks (`nix develop --command python3 scripts/<name>.py [--flag ...]`, e.g. the
# release-notes check), run in the commit's dev shell, also picked up without editing this script.
mapfile -t PY_CHECKS < <(sed -n -E 's/^nix develop --command (python3 scripts\/[A-Za-z0-9_.\/-]+\.py( --[a-z0-9-]+)*) *$/\1/p' \
  "$LOGS/agents-section-4.md" | awk '!seen[$0]++')
run_python_check() {
  local logfile=$1
  shift
  nix develop --command "$@" > "$logfile" 2>&1
}
for c in "${PY_CHECKS[@]}"; do
  n=$(printf '%s' "$c" | sed -E 's/^python3 scripts\///; s/[^A-Za-z0-9_.-]+/-/g')
  read -ra py_cmd <<< "$c"
  step "$c" "$LOGS/py-$n.log" run_python_check "$LOGS/py-$n.log" "${py_cmd[@]}"
done

# The rules' tests (timing retries, and the stale-cargo race with a real cargo from the commit's dev
# shell). The copy sent with this runner is the one that ran this table; when the commit under test
# has a different copy (a branch tested from another checkout), that one runs as well, so a branch
# that breaks the rules fails here and not after its merge.
rules_test() { # DIR LOG: run DIR/tests/cloud-test-steps.sh, which sources DIR/lib/test-steps.sh
  if [ "${SKIP_CARGO:-0}" != 1 ]; then
    nix develop --command bash "$1/tests/cloud-test-steps.sh"
  else
    bash "$1/tests/cloud-test-steps.sh"
  fi > "$2" 2>&1
}
RULES=$RUN_DIR/rules
if [ ! -f scripts/tests/cloud-test-steps.sh ]; then
  step "cloud-test rules (sent; none in commit)" "$LOGS/cloud-test-steps.log" rules_test "$RULES" "$LOGS/cloud-test-steps.log"
elif cmp -s scripts/lib/test-steps.sh "$RULES/lib/test-steps.sh" \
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
results_table
echo
lifecycle_swap_note "$LOGS"
echo "[cloud-test] $FAILED step(s) failed, $SKIPPED skipped, $RETRIED retried once for timing; logs in $LOGS on $(hostname)"
[ "$FAILED" = 0 ]
}
main "$@"; exit $?
REMOTE
"${SSH[@]}" "cat > $RUN_DIR/run.sh" < "$RUNNER" || { echo "cloud-test: sending the runner failed" >&2; exit 70; }
# The runner's rules and their tests, from this checkout (the commit under test may predate them).
tar -C "$ROOT/scripts" -cf - lib/test-steps.sh tests/cloud-test-steps.sh \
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
# Follow the log over one connection, not one per look: the other side looks every 2 seconds and sends
# complete lines (L...), a sign of life every 30 seconds (.), and at the end the rest of the log and
# the exit code (R...). The code is read before the log, so the log is complete when both are sent.
# A connection ends itself after about 10 minutes (E), so none is left behind there for long.
# shellcheck disable=SC2016 # expands on the other side
FOLLOW='i=0
while :; do
  rc=
  if [ -s run.rc ]; then rc=$(tr "\n" " " < run.rc) || exit 1; fi
  to=$(wc -l < run.log) || exit 1
  if [ -n "$rc" ]; then
    sed -n "$((n + 1)),\$s/^/L/p" run.log && printf "\nR%s\n" "$rc"
    exit
  fi
  if [ "$to" -gt "$n" ]; then
    sed -n "$((n + 1)),${to}s/^/L/p" run.log || exit 1
    n=$to
  fi
  if [ $((i % 15)) = 0 ]; then echo . || exit 1; fi
  if [ "$i" -ge 300 ]; then echo E; exit; fi
  i=$((i + 1))
  sleep 2 || exit 1
done'
shown=0
rc=""
misses=0
while [ -z "$rc" ]; do
  contact=0
  ended=0
  body=""
  held=0
  exec {log}< <(exec ssh "${SSH_OPTS[@]}" "$HOST" "cd $RUN_DIR && n=$shown && $FOLLOW" < /dev/null 2> /dev/null 9>&-)
  FOLLOWER=$!
  # A line cut off by a lost connection is not shown or counted: the next connection sends it again.
  while IFS= read -r -t 120 -u "$log" line; do
    contact=1
    case "$line" in
      L*) body+=${line#L}$'\n'; shown=$((shown + 1)); held=$((held + 1)) ;;
      R*) rc=${line#R}; rc=${rc% }; rc=${rc:-none}; ended=1; break ;;
      E) ended=1; break ;;
    esac
    # Lines that came together are shown together, up to 100 at a time.
    if [ "$held" -ge 100 ] || { [ "$held" -gt 0 ] && ! read -r -t 0 -u "$log"; }; then
      printf '%s' "$body" | tee -a "$REPORT"
      body=""
      held=0
    fi
  done
  [ -z "$body" ] || printf '%s' "$body" | tee -a "$REPORT"
  kill "$FOLLOWER" 2>/dev/null
  wait "$FOLLOWER" 2>/dev/null
  FOLLOWER=""
  exec {log}<&-
  if [ "$contact" = 1 ]; then misses=0; else misses=$((misses + 1)); fi
  [ "$ended" = 0 ] || continue
  # The first try came without a wait, so 20 waits of 15 seconds end at the 21st miss.
  if [ "$misses" -gt 20 ]; then
    echo "cloud-test: lost contact with $HOST for 5 minutes (was the VM stopped?)" >&2
    rc=71
  else
    sleep 15
  fi
done
if ! [[ "$rc" =~ ^[0-9]{1,3}$ ]] || [ "$rc" -gt 255 ]; then
  echo "cloud-test: the run on $HOST left no valid exit code ('$rc')" >&2
  rc=70
fi

if [ "$COPY_BACK" = 1 ]; then
  if [ "$rc" = 0 ]; then
    RAVEL_OUT=$("${SSH[@]}" "readlink -f $RUN_DIR/result") || exit 70
    [[ $RAVEL_OUT =~ ^/nix/store/[0-9a-z]{32}-ravel-[0-9][0-9a-zA-Z.+-]*$ ]] &&
      [ "$(grep -c '^RAVEL_OUT=' "$REPORT")" = 1 ] && grep -Fxq "RAVEL_OUT=$RAVEL_OUT" "$REPORT" &&
      grep -Fq '[cloud-test] 0 step(s) failed,' "$REPORT" || exit 70
    echo "cloud-test: copying $RAVEL_OUT back" >&2
    if NIX_SSHOPTS="${SSH_OPTS[*]}" cloud_nolock nix copy --from "ssh-ng://$HOST?ssh-key=$KEY" "$RAVEL_OUT" >&2; then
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
if [ "$INSTALL_LOCAL" = 1 ] && [ "$rc" = 0 ]; then
  # Use this run's actual result link and require the finished table. Never
  # reuse cloud-test-last or the --copy-back path for installation.
  pkg=$("${SSH[@]}" "readlink -f $RUN_DIR/result") || exit 70
  [[ $pkg =~ ^/nix/store/[0-9a-z]{32}-ravel-0\.1\.0$ ]] &&
    [ "$(grep -c '^RAVEL_OUT=' "$REPORT")" = 1 ] && grep -Fxq "RAVEL_OUT=$pkg" "$REPORT" &&
    grep -Fq '[cloud-test] 0 step(s) failed,' "$REPORT" || exit 70
  NIX_SSHOPTS="${SSH_OPTS[*]}" cloud_nolock nix copy --from "ssh-ng://$HOST?ssh-key=$KEY" "$pkg" || exit 70
  cloud_nolock bash "$ROOT/scripts/lib/cloud-install-local.sh" "$pkg" "$SHA" || exit $?
  if [ -n "$OUT" ]; then echo "Installed $SHA at $pkg" >> "$OUT" || exit 70; fi
fi
exit $rc
}

# On one line, so bash has read the exit before main runs: editing this file during a run is safe.
main "$@"; exit $?
