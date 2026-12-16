#!/usr/bin/env bash
# RAV-58 hardware test matrix: Ravel's full test pass on throwaway cloud VMs (CPUs, NVIDIA GPUs,
# distros and desktops), one VM per row of scripts/matrix/matrix.toml, then one combined table.
#
# Usage:
#   scripts/matrix/run.sh [--rows all|ID,ID] [--parallel N] [--out DIR] [--max-usd N]
#   scripts/matrix/run.sh --estimate [--rows ...]     print the cost estimate only
#   scripts/matrix/run.sh --clean                     delete every matrix VM and disk (any run, any machine)
#   scripts/matrix/run.sh --list                      list the rows
# Options:
#   --rows LIST       rows to run (default all); --row ID is the same for one row
#   --parallel N      VMs at a time, 1-3 (default 2)
#   --out DIR         run directory (default ~/.cache/ravel/matrix-runs/<run id>); a later run may add
#                     rows to an existing one (its report then covers all rows there)
#   --max-usd N       refuse to start if the worst case (every VM running its full 2 h) is above N
#                     dollars (default 25)
#   --desktops-only   leave out the offscreen pass (C++ tests and --verify-* gates); for debugging
#   --no-gl-shim      don't link /run/opengl-driver on non-NixOS distros (desktop checks run as shipped)
#   --repeat-flaky N  also run the checks that used to be flaky N times each (lifecycle and presentation
#                     C++ tests; render check and pixel check under the row's first desktop)
#   --matrix FILE     another matrix file
#
# What happens:
#   1. The Ravel build (.#ravel, .#ravel-portable and .#ravel-tests of this checkout) is found on the
#      shared cloud builder, or built there with scripts/cloud-build.sh (which takes
#      ~/.cache/ravel/cloud-build.lock). It is never built on a test VM. NixOS rows test .#ravel (what
#      NixOS and RunicOS install); the other distros test .#ravel-portable (which ships Mesa).
#   2. Each row gets a Spot VM (labels ravel-matrix=1, ravel-matrix-run=<id>; --max-run-duration 2 h;
#      deleted on termination), set up for its distro and desktops (scripts/matrix/remote/setup.sh).
#   3. The builder copies the closure straight to the VM over the internal network (SSH agent
#      forwarding of this run's throwaway key; nothing is stored on the builder but a GC root).
#   4. scripts/matrix/remote/row.sh runs the same steps as scripts/cloud-test.sh
#      (scripts/lib/test-steps.sh) plus the desktop checks, and its results and logs are fetched.
#   5. The VM is deleted. On exit, Ctrl-C or TERM every VM of the run is deleted, then anything still
#      labelled ravel-matrix=1, and the leftovers check is printed (it must be empty).
# The combined table is written to <run dir>/report.md; per-row logs are in <run dir>/rows/<row>/.
# Exit status: 0 when every row passed or was skipped; 1 when a row FAILed, CRASHed or hit an ERROR;
# 2 bad arguments; 3 over --max-usd; 4 a VM or disk of the run is still there after cleanup (LEAK).
# A run started in the background by a script ignores SIGINT: stop it with TERM (kill <pid>).
set -uo pipefail

main() {
ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
HERE=$ROOT/scripts/matrix
MATRIX=$HERE/matrix.toml
SEL=all
PARALLEL=2
OUT=""
MAX_USD=25
MODE=run
SKIP_OFFSCREEN=0
NO_GL_SHIM=0
REPEAT_FLAKY=0
while [ $# -gt 0 ]; do
  case "$1" in
    --rows|--row) SEL=$2; shift 2 ;;
    --parallel) PARALLEL=$2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    --max-usd) MAX_USD=$2; shift 2 ;;
    --matrix) MATRIX=$2; shift 2 ;;
    --desktops-only) SKIP_OFFSCREEN=1; shift ;;
    --no-gl-shim) NO_GL_SHIM=1; shift ;;
    --repeat-flaky) REPEAT_FLAKY=$2; shift 2 ;;
    --estimate) MODE=estimate; shift ;;
    --clean) MODE=clean; shift ;;
    --list) MODE=list; shift ;;
    -h|--help) sed -n '2,36p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
    *) echo "matrix: unknown argument: $1" >&2; return 2 ;;
  esac
done
case "$PARALLEL" in 1|2|3) ;; *) echo "matrix: --parallel must be 1, 2 or 3" >&2; return 2 ;; esac
case "$REPEAT_FLAKY" in ''|*[!0-9]*) echo "matrix: --repeat-flaky needs a number" >&2; return 2 ;; esac
MPY=(python3 "$HERE/lib/matrix.py")
"${MPY[@]}" rows "$MATRIX" --select "$SEL" > /dev/null || return 2

# shellcheck source=scripts/lib/cloud-vm.sh
. "$ROOT/scripts/lib/cloud-vm.sh"
cloud_vm_config
# shellcheck source=scripts/matrix/lib/gce.sh
. "$HERE/lib/gce.sh"
MATRIX_PROJECT=${RAVEL_MATRIX_PROJECT:-$CLOUD_PROJECT}
[ -n "$GCLOUD" ] && [ -n "$MATRIX_PROJECT" ] || { echo "matrix: gcloud or the project is missing" >&2; return 69; }

case "$MODE" in
  list) "${MPY[@]}" rows "$MATRIX" --select "$SEL"; return 0 ;;
  estimate) "${MPY[@]}" estimate "$MATRIX" --select "$SEL"; return 0 ;;
esac

# One matrix run (or image bake) at a time on this machine. Cleanup only ever deletes its own run's VMs
# (by the ravel-matrix-run label); only --clean deletes every matrix VM, whoever started it.
mkdir -p "$HOME/.cache/ravel"
exec 8>"$HOME/.cache/ravel/matrix.lock"
flock -n 8 || { echo "matrix: another matrix run or bake holds ~/.cache/ravel/matrix.lock" >&2; return 75; }

RUN_ID=$(date +%m%d-%H%M)-$(od -An -N2 -tx1 /dev/urandom | tr -d ' \n')
MATRIX_TMP=$(mktemp -d "${TMPDIR:-/tmp}/ravel-matrix-XXXXXX")
chmod 700 "$MATRIX_TMP"
AGENT_PID=""
ROW_PIDS=()
cleanup() {
  local rc=$?
  trap '' INT TERM HUP
  set +e
  # Each row runs in its own process group (set -m): stop everything it runs (gcloud, ssh), so its
  # EXIT trap deletes its VM now; the sweep below deletes whatever it couldn't.
  local p
  for p in "${ROW_PIDS[@]}"; do kill -TERM -- "-$p" 2>/dev/null; done
  for _ in $(seq 1 90); do
    for p in "${ROW_PIDS[@]}"; do kill -0 "$p" 2>/dev/null && break; p=""; done
    [ -z "${p:-}" ] && break
    sleep 1
  done
  local left scope=all
  if [ "$MODE" = run ]; then
    # Only this run's VMs: another run (maybe from another machine) may be going on at the same time.
    echo "matrix: cleaning up run $RUN_ID" >&2
    gce_sweep_run
    scope=run
  else
    gce_sweep_all
  fi
  left=$( [ "$scope" = all ] && gce_leftovers all || gce_leftovers)
  if [ -n "$left" ]; then
    echo "matrix: LEAK: still there after cleanup:" >&2
    printf '%s\n' "$left" >&2
    rc=4
  elif [ "$scope" = run ]; then
    echo "matrix: leftovers check: nothing of run $RUN_ID remains" >&2
    gce_leftovers_note
  else
    echo "matrix: leftovers check: nothing labelled ravel-matrix=1 remains" >&2
  fi
  if [ -n "${BUILDER:-}" ]; then
    cloud_nolock ssh "${BSSH_OPTS[@]}" "$BUILDER" "rm -f ravel-matrix/roots/$RUN_ID-*" 2>/dev/null
  fi
  [ -n "$AGENT_PID" ] && kill "$AGENT_PID" 2>/dev/null
  rm -rf "$MATRIX_TMP"
  cloud_vm_release
  exit "$rc"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

if [ "$MODE" = clean ]; then
  echo "matrix: deleting anything labelled ravel-matrix=1" >&2
  return 0
fi

OUT=${OUT:-$HOME/.cache/ravel/matrix-runs/$RUN_ID}
mkdir -p "$OUT/rows"
echo "matrix: run $RUN_ID, results in $OUT" >&2
"${MPY[@]}" estimate "$MATRIX" --select "$SEL" | tee "$OUT/estimate.txt" >&2
EST=$(sed -n 's/^ESTIMATE_USD=//p' "$OUT/estimate.txt")
CAP=$(sed -n 's/^CAP_USD=//p' "$OUT/estimate.txt")
# --max-usd is checked against the worst case (every VM alive until its 2 h limit), not the estimate.
if awk -v e="$CAP" -v m="$MAX_USD" 'BEGIN { exit !(e > m) }'; then
  echo "matrix: the worst case (\$$CAP; estimate \$$EST) is above \$$MAX_USD; not starting (see --max-usd)" >&2
  return 3
fi

# ---- the build, on the shared cloud builder --------------------------------------------------------
cd "$ROOT" || return 2
SHA=$(git rev-parse --short HEAD)
DIRTY=$([ -n "$(git status --porcelain --untracked-files=no)" ] && echo "+uncommitted" || true)
RAVEL=$(nix eval --raw .#ravel.outPath) && TESTS=$(nix eval --raw .#ravel-tests.outPath) \
  && RAVEL_PORTABLE=$(nix eval --raw .#ravel-portable.outPath) \
  || { echo "matrix: could not evaluate .#ravel / .#ravel-portable / .#ravel-tests" >&2; return 70; }
# Mesa from Ravel's nixpkgs: what NixOS links at /run/opengl-driver, linked the same way on the
# other distros (remote/link-gl-drivers.sh) after their as-shipped smoke test.
GL_DRIVERS=$(cd "$HERE/images" && nix eval --raw .#gl-drivers.outPath) \
  || { echo "matrix: could not evaluate scripts/matrix/images#gl-drivers" >&2; return 70; }
cloud_vm_configured || { echo "matrix: no cloud builder configured (scripts/lib/cloud-vm.sh)" >&2; return 69; }
# Count as a builder user for the whole run (it ships the closure to every VM), so the last
# user out doesn't stop it under us.
cloud_vm_register "ravel-matrix $RUN_ID"
cloud_vm_start || { echo "matrix: the cloud builder $CLOUD_VM could not start" >&2; return 69; }
BUILDER=$CLOUD_HOST
BSSH_OPTS=(-i "$CLOUD_KEY" -o IdentitiesOnly=yes -o BatchMode=yes -o StrictHostKeyChecking=accept-new -o ConnectTimeout=10 -o ServerAliveInterval=30)
BSSH=(cloud_nolock ssh "${BSSH_OPTS[@]}" "$BUILDER")
for _ in $(seq 1 30); do "${BSSH[@]}" true 2>/dev/null && break; sleep 5; done
if "${BSSH[@]}" "nix path-info $RAVEL $RAVEL_PORTABLE $TESTS" > /dev/null 2>&1; then
  echo "matrix: $SHA$DIRTY is already built on $CLOUD_VM; nothing to build" >&2
else
  echo "matrix: building .#ravel, .#ravel-portable and .#ravel-tests on $CLOUD_VM (scripts/cloud-build.sh, shared lock)" >&2
  RUNIC_CLOUD_NO_COPY=1 "$ROOT/scripts/cloud-build.sh" . ravel .#ravel-portable .#ravel-tests > "$OUT/build.out" 2> "$OUT/build.log" \
    || { tail -n 30 "$OUT/build.log" >&2; echo "matrix: the build failed" >&2; return 70; }
fi
if [ "$NO_GL_SHIM" = 1 ]; then
  GL_DRIVERS=""
elif ! "${BSSH[@]}" "nix path-info $GL_DRIVERS" > /dev/null 2>&1; then
  echo "matrix: fetching Mesa onto $CLOUD_VM (scripts/cloud-build.sh, shared lock)" >&2
  (cd "$HERE/images" && RUNIC_CLOUD_NO_COPY=1 "$ROOT/scripts/cloud-build.sh" . gl-drivers) >> "$OUT/build.out" 2>> "$OUT/build.log" \
    || { tail -n 30 "$OUT/build.log" >&2; echo "matrix: the Mesa build failed" >&2; return 70; }
fi
# cloud-build.sh stops the builder if it was the last user; we are registered, but re-resolve anyway.
cloud_vm_start || return 69
BUILDER=$CLOUD_HOST
BSSH=(cloud_nolock ssh "${BSSH_OPTS[@]}" "$BUILDER")
"${BSSH[@]}" "mkdir -p ravel-matrix/roots && for p in $RAVEL $RAVEL_PORTABLE $TESTS $GL_DRIVERS; do nix-store --add-root ravel-matrix/roots/$RUN_ID-\$(basename \$p) --indirect -r \$p >/dev/null || exit 1; done" \
  || { echo "matrix: could not GC-root the build on $CLOUD_VM" >&2; return 70; }
# The tests build names its fixture sources only in UTF-16 strings (QStringLiteral), so they are not in
# its Nix closure (a packaging bug the matrix reports per row as "ravel-tests closure has its
# fixtures"). Ship them anyway, so the C++ tests measure the machine, not the missing files.
# If the scan itself fails, rows record the check as SKIP (never PASS) and the C++ results say so.
FIXTURES_SCAN=ok
# RAVEL_MATRIX_FAULT=scan (for testing the matrix itself) makes the scan fail.
scan_target=$TESTS
[ "${RAVEL_MATRIX_FAULT:-}" = scan ] && scan_target=/nonexistent-ravel-tests
if ! FIXTURES=$("${BSSH[@]}" "python3 - $scan_target" < "$HERE/lib/utf16-store-refs.py" 2> "$OUT/fixtures-scan.log" | tr '\n' ' '); then
  FIXTURES_SCAN=failed FIXTURES=""
  echo "matrix: could not scan the tests build for UTF-16-only store paths ($OUT/fixtures-scan.log)" >&2
fi
[ -n "$FIXTURES" ] && echo "matrix: shipping test fixtures missing from the ravel-tests closure: $FIXTURES" >&2
{
  echo "RUN_ID=$RUN_ID"
  echo "COMMIT=$SHA$DIRTY"
  echo "RAVEL=$RAVEL"
  echo "RAVEL_PORTABLE=$RAVEL_PORTABLE"
  echo "TESTS=$TESTS"
  echo "GL_DRIVERS=$GL_DRIVERS"
  echo "NO_GL_SHIM=$NO_GL_SHIM"
  echo "REPEAT_FLAKY=$REPEAT_FLAKY"
  echo "FIXTURES_NOT_IN_CLOSURE=$FIXTURES"
  echo "FIXTURES_SCAN=$FIXTURES_SCAN"
  echo "STARTED=$(date -u +%Y-%m-%dT%H:%MZ)"
  echo "ESTIMATE_USD=$EST"
} > "$OUT/run.env"

# ---- this run's throwaway SSH key, in an agent the builder can use to reach the VMs ----------------
ssh-keygen -q -t ed25519 -N '' -C "ravel-matrix-$RUN_ID" -f "$MATRIX_TMP/id_ed25519" || return 70
eval "$(ssh-agent -s -a "$MATRIX_TMP/agent.sock")" > /dev/null || return 70
AGENT_PID=$SSH_AGENT_PID
ssh-add -q "$MATRIX_TMP/id_ed25519" 2>/dev/null || return 70
mapfile -t VSSH_OPTS < <(vm_ssh_opts)

# ---- rows ----------------------------------------------------------------------------------------
# Job control: every row gets its own process group, so cleanup can stop all of a row at once.
set -m
mapfile -t ROWS < <("${MPY[@]}" rows "$MATRIX" --select "$SEL")
mapfile -t ALL_ROWS < <("${MPY[@]}" rows "$MATRIX" --select all)
for rid in "${ROWS[@]}"; do
  # The report orders rows as matrix.toml does, so runs that add rows to one --out dir line up.
  order=0
  for i in "${!ALL_ROWS[@]}"; do [ "${ALL_ROWS[$i]}" = "$rid" ] && order=$((i + 1)); done
  while [ "$(jobs -rp | wc -l)" -ge "$PARALLEL" ]; do wait -n; done
  run_row "$rid" "$order" &
  ROW_PIDS+=($!)
  sleep 2
done
wait "${ROW_PIDS[@]}" 2>/dev/null
ROW_PIDS=()
set +m

echo "FINISHED=$(date -u +%Y-%m-%dT%H:%MZ)" >> "$OUT/run.env"
# This invocation's rows only (an --out dir may hold rows of earlier invocations too).
local metas=() bad=0 st
for rid in "${ROWS[@]}"; do
  metas+=("$OUT/rows/$rid/meta.env")
  st=$(sed -n 's/^STATUS=//p' "$OUT/rows/$rid/meta.env" 2>/dev/null | tail -n1)
  case "$st" in
    error|preempted) bad=1 ;;
    ran)
      grep -q '^ROW_RC=0$' "$OUT/rows/$rid/meta.env" || bad=1
      grep -q -P '\t(FAIL|CRASH|ERROR)' "$OUT/rows/$rid"/results-*.tsv 2>/dev/null && bad=1 ;;
  esac
done
total=$(awk -F= '$1 == "USD" { s += $2 } END { printf "%.3f", s }' "${metas[@]}" 2>/dev/null)
echo "ACTUAL_USD=$total" >> "$OUT/run.env"
# One line per invocation, so a run directory filled by several invocations keeps all of them.
echo "$RUN_ID  $SHA$DIRTY  rows=$SEL  estimate=\$$EST  actual=\$$total  $(sed -n 's/^STARTED=//p' "$OUT/run.env")" >> "$OUT/invocations.log"
"${MPY[@]}" report "$OUT" --out "$OUT/report.md" > /dev/null
echo "matrix: report $OUT/report.md; VM cost of this run \$$total (estimate \$$EST)" >&2
# Exit 1 when any row of this run FAILed, CRASHed or hit an ERROR (SKIPs alone still exit 0).
[ "$bad" = 0 ] || echo "matrix: some rows did not pass (see the report)" >&2
return $bad
}

# create_error LOG: the short reason a create failed ("ZONE_RESOURCE_POOL_EXHAUSTED", a message, ...).
create_error() {
  local code msg
  code=$(sed -n 's/^ *code: *//p' "$1" | head -n1)
  msg=$(sed -n "s/^ *message: *//p; s/^ - //p" "$1" | grep -v '^Could not fetch' | head -n1 | tr -d "'\"")
  [ -n "$code$msg" ] || msg=$(grep -m1 -i error "$1")
  printf '%s' "${code:+$code: }$msg" | cut -c1-180
}

# run_row ID ORDER: one row on its own VM (runs in a background subshell).
run_row() {
  # This job already has its own process group; no job control inside it (and no job notices).
  set +m
  local rid=$1 order=$2
  eval "$("${MPY[@]}" row-env "$MATRIX" "$rid")"
  local rdir=$OUT/rows/$rid
  mkdir -p "$rdir"
  local log=$rdir/run.log
  : > "$log"
  say() { echo "[$rid] $*" | tee -a "$log" >&2; }
  meta() { echo "$1=$2" >> "$rdir/meta.env"; }
  : > "$rdir/meta.env"
  meta ROW_ID "$ROW_ID"; meta ROW_TITLE "$ROW_TITLE"; meta ORDER "$order"; meta MACHINE "$MACHINE"
  meta GPU "$GPU"; meta DISTRO "$DISTRO"; meta DESKTOPS "$DESKTOPS"; meta RENDER_NODE "$RENDER_NODE"
  local hourly
  hourly=$(awk -v h="$USD_PER_HOUR" -v d="$DISK_GB" 'BEGIN { printf "%.4f", h + d * 0.10 / 730 + 0.0025 }') # VM + disk + IPv4
  if [ -n "$ROW_SKIP" ]; then
    meta STATUS skip; meta REASON "$ROW_SKIP"; meta USD 0
    say "SKIP: $ROW_SKIP"
    return 0
  fi
  [ "$IMAGE_PROJECT" = self ] && IMAGE_PROJECT=$MATRIX_PROJECT
  if ! gce compute images describe-from-family "$IMAGE_FAMILY" --project="$IMAGE_PROJECT" > /dev/null 2>&1; then
    meta STATUS error; meta REASON "image family $IMAGE_PROJECT/$IMAGE_FAMILY not found (bake it with scripts/matrix/bake-images.sh)"; meta USD 0
    say "image family $IMAGE_PROJECT/$IMAGE_FAMILY not found"
    return 0
  fi

  local name zone="" created=0 deleted=0
  name=$(gce_vm_name "$rid")
  local row_cleanup_done=0
  row_cleanup() {
    [ "$row_cleanup_done" = 1 ] && return
    row_cleanup_done=1
    if [ -n "$zone" ]; then
      say "deleting VM $name"
      gce_delete "$name" "$zone"
      deleted=$(date +%s)
      meta DELETED_AT "$deleted"
      local secs=$((deleted - created))
      meta VM_SECONDS "$secs"
      meta USD "$(awk -v s="$secs" -v h="$hourly" 'BEGIN { printf "%.3f", s / 3600 * h }')"
    else
      meta USD 0
    fi
  }
  trap 'row_cleanup' EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM

  local capacity_only=1 lasterr="" quota_wait=0 crc
  for z in $ZONES; do
    while :; do
      say "creating $MACHINE${GPU:+ + $GPU} in $z ($IMAGE_FAMILY)"
      created=$(date +%s)
      gce_create "$name" "$z" "$rid" "$MACHINE" "$MIN_CPU" "$GPU" "$IMAGE_PROJECT" "$IMAGE_FAMILY" "$DISK_GB" "$SSH_USER" "$rdir/create-$z.log"
      crc=$?
      # Over the project's quota (other VMs of the project count too): wait for room, up to 30 min.
      [ $crc = 77 ] && [ $quota_wait -lt 1800 ] || break
      lasterr=$(create_error "$rdir/create-$z.log")
      say "over the project's quota, waiting 60 s: $lasterr"
      sleep 60; quota_wait=$((quota_wait + 60))
    done
    case $crc in
      0) zone=$z; break ;;
      77) meta STATUS skip; meta REASON "project quota still exceeded after 30 min: $(create_error "$rdir/create-$z.log")"
          return 0 ;;
      78) meta STATUS skip; meta REASON "the project's quota for this is 0: $(create_error "$rdir/create-$z.log")"
          return 0 ;;
      75) lasterr=$(create_error "$rdir/create-$z.log"); say "no capacity in $z: $lasterr" ;;
      76) lasterr=$(create_error "$rdir/create-$z.log"); say "not allowed for this account: $lasterr"
          meta STATUS skip
          meta REASON "GPUs unavailable to this project: its billing account is free tier (\"non-TPU accelerators are not available\"); upgrading the billing account lifts it"
          return 0 ;;
      *) capacity_only=0; lasterr=$(create_error "$rdir/create-$z.log"); say "create failed in $z: $lasterr" ;;
    esac
  done
  if [ -z "$zone" ]; then
    if [ "$capacity_only" = 1 ]; then
      meta STATUS nocapacity; meta REASON "none in $(echo "$ZONES" | wc -w) zones ($ZONES)"
    else
      meta STATUS error; meta REASON "could not create the VM: $lasterr"
    fi
    return 0
  fi
  meta ZONE "$zone"; meta CREATED_AT "$created"
  local ip iip
  ip=$(gce_ip "$name" "$zone"); iip=$(gce_ip "$name" "$zone" internal)
  local host="$SSH_USER@$ip"
  say "VM $name up in $zone; waiting for SSH"
  if ! vm_wait_ssh "$host" 420; then
    meta STATUS error; meta REASON "no SSH within 7 minutes (status $(gce_status "$name" "$zone"))"
    gce compute instances get-serial-port-output "$name" --zone="$zone" > "$rdir/serial.log" 2>&1
    return 0
  fi
  local VS=(ssh "${VSSH_OPTS[@]}" "$host")
  "${VS[@]}" "mkdir -p ravel-matrix" && \
  tar -C "$ROOT" -cf - scripts/lib/test-steps.sh scripts/matrix/remote scripts/bench/shell_audit.py AGENTS.md \
    | "${VS[@]}" "tar -C ravel-matrix --strip-components=0 -xf - && cd ravel-matrix && mv scripts/lib/test-steps.sh scripts/matrix/remote/* scripts/bench/shell_audit.py . && rm -rf scripts" \
    || { meta STATUS error; meta REASON "could not send the scripts"; return 0; }

  say "setting up $DISTRO with: ${DESKTOPS:-no desktops}"
  local s=$SECONDS
  "${VS[@]}" "sudo bash ravel-matrix/setup.sh '$DISTRO' '$SSH_USER' '$DESKTOPS' \$HOME/ravel-matrix '$RENDER_NODE'" > "$rdir/setup.log" 2>&1
  local rc=$?
  if [ $rc != 0 ]; then
    meta STATUS error; meta REASON "setup failed (exit $rc): $(tail -n 3 "$rdir/setup.log" | tr '\n' ' ' | cut -c1-200)"
    say "setup failed; see setup.log"
    return 0
  fi
  if grep -q '^SETUP-REBOOT' "$rdir/setup.log"; then
    say "rebooting into the new kernel"
    "${VS[@]}" "sudo systemctl reboot" > /dev/null 2>&1
    sleep 20
    vm_wait_ssh "$host" 420 || { meta STATUS error; meta REASON "no SSH after the reboot"; return 0; }
    "${VS[@]}" "sudo bash ravel-matrix/setup.sh '$DISTRO' '$SSH_USER' '$DESKTOPS' \$HOME/ravel-matrix '$RENDER_NODE'" >> "$rdir/setup.log" 2>&1
  fi
  meta SETUP_SECONDS $((SECONDS - s))

  # NixOS rows test what NixOS and RunicOS install; every other distro the package that ships Mesa.
  local RAVEL_ROW=$RAVEL_PORTABLE
  [ "$DISTRO" = nixos ] && RAVEL_ROW=$RAVEL
  meta RAVEL_PACKAGE "$([ "$RAVEL_ROW" = "$RAVEL" ] && echo ravel || echo ravel-portable)"
  meta RAVEL "$RAVEL_ROW"

  say "copying the Ravel closure from the builder"
  s=$SECONDS
  SSH_AUTH_SOCK="$MATRIX_TMP/agent.sock" cloud_nolock ssh -A "${BSSH_OPTS[@]}" "$BUILDER" \
    "nix-store -qR $RAVEL_ROW $TESTS $GL_DRIVERS $FIXTURES | sed 's|^/||' | tar -C / -cf - -T - | ssh -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR $SSH_USER@$iip 'sudo bash ravel-matrix/receive-closure.sh'" \
    > "$rdir/ship.log" 2>&1
  rc=$?
  if [ $rc != 0 ] || ! "${VS[@]}" "test -x $RAVEL_ROW/bin/ravel-shell && test -x $TESTS/bin/ravel-shell"; then
    meta STATUS error; meta REASON "copying the closure failed: $(tail -n 2 "$rdir/ship.log" | tr '\n' ' ' | cut -c1-160)"
    return 0
  fi
  meta SHIP_SECONDS $((SECONDS - s))

  say "running the tests"
  "${VS[@]}" "cd ravel-matrix && rm -f row.rc && : > row.log && { RAVEL=$RAVEL_ROW TESTS=$TESTS GL_DRIVERS=$GL_DRIVERS FIXTURES_NOT_IN_CLOSURE='$FIXTURES' FIXTURES_SCAN=$FIXTURES_SCAN DESKTOPS='$DESKTOPS' ROW_ID=$rid SKIP_OFFSCREEN=$SKIP_OFFSCREEN REPEAT_FLAKY=$REPEAT_FLAKY setsid bash -c 'bash row.sh > row.log 2>&1; echo \$? > row.rc' < /dev/null > /dev/null 2>&1 & }" \
    || { meta STATUS error; meta REASON "could not start the tests"; return 0; }
  local shown=0 rcv="" misses=0 chunk body
  while [ -z "$rcv" ]; do
    sleep 20
    if chunk=$("${VS[@]}" "tail -n +$((shown + 1)) ravel-matrix/row.log; echo '@@RC@@'; cat ravel-matrix/row.rc 2>/dev/null || true" 2>/dev/null); then
      misses=0
      body=${chunk%@@RC@@*}
      rcv=$(printf '%s' "${chunk##*@@RC@@}" | tr -d '[:space:]')
      if [ -z "$rcv" ] && [ -n "$body" ] && [ "${body: -1}" != $'\n' ]; then
        case "$body" in *$'\n'*) body=${body%$'\n'*}$'\n' ;; *) body="" ;; esac
      fi
      if [ -n "$body" ]; then
        printf '%s' "$body" >> "$log"
        printf '%s' "$body" | grep -E '^\[matrix\] (PASS|FAIL|CRASH|SKIP|----)' | sed "s/^\[matrix\]/[$rid]/" >&2
        shown=$((shown + $(printf '%s' "$body" | grep -c '')))
      fi
    else
      misses=$((misses + 1))
      local st
      st=$(gce_status "$name" "$zone")
      if [ "$st" != RUNNING ] || [ "$misses" -ge 15 ]; then
        meta STATUS preempted; meta REASON "VM $st during the tests"
        say "lost the VM ($st)"
        return 0
      fi
    fi
  done
  "${VS[@]}" "cd ravel-matrix && tar -czf - sysinfo.env expected-offscreen.txt results-*.tsv gpu-*.env startup-*.json missing-* setup-packages.log logs row.log 2>/dev/null" \
    | tar -C "$rdir" -xzf - 2>/dev/null
  meta STATUS ran
  meta ROW_RC "$rcv"
  say "done (exit $rcv)"
  return 0
}

# On one line, so bash has read the exit before main runs: editing this file during a run is safe.
main "$@"; exit $?
