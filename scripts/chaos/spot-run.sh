#!/usr/bin/env bash
# Run the RAV-57 chaos harness on a throwaway GCP Spot VM, so destructive cases (memory bombs, full
# disk, killed processes, fd exhaustion, popup storms) never touch the shared cloud builder or a
# soak run on it.
#
#   scripts/chaos/spot-run.sh --ravel /nix/store/...-ravel-0.1.0 [run.sh options...]
#
# 1. Makes an ephemeral SSH key in a temporary directory (never written anywhere else).
# 2. Creates a Spot VM labelled ravel-chaos=1 (Debian 12; --max-run-duration at most 3 h;
#    --instance-termination-action=DELETE), in the cloud builder's project and zone.
# 3. Installs Nix, zram swap, and the user D-Bus session there, and copies the given, already built
#    .#ravel closure to it (nixpkgs parts are fetched there from cache.nixos.org; nothing is rebuilt).
# 4. Runs scripts/chaos/run.sh --host <vm> --ravel-path <closure> with the remaining options.
# 5. Always deletes the VM on exit (trap), then checks that no instance labelled ravel-chaos=1 is
#    left in the project (exit 3 if one is, even after a passing run), and prints how long the VM
#    existed.
#
# Configuration (environment): RAVEL_CHAOS_PROJECT / RAVEL_CHAOS_ZONE (default: the cloud builder's,
# see scripts/lib/cloud-vm.sh), RAVEL_CHAOS_MACHINE (default c2d-standard-8: 8 vCPU, 32 GB),
# RAVEL_CHAOS_HOURS (default 3, the maximum), RAVEL_CHAOS_DISK_GB (default 50).
set -uo pipefail

main() {
ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
RAVEL=""
PASS_ARGS=()
while [ $# -gt 0 ]; do
  case "$1" in
    --ravel) RAVEL=$2; shift 2 ;;
    -h|--help) sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
    *) PASS_ARGS+=("$1"); shift ;;
  esac
done
[ -n "$RAVEL" ] && [ -x "$RAVEL/bin/ravel-shell" ] || { echo "spot-run: --ravel must be a local .#ravel store path" >&2; return 2; }

MACHINE=${RAVEL_CHAOS_MACHINE:-c2d-standard-8}
HOURS=${RAVEL_CHAOS_HOURS:-3}
DISK=${RAVEL_CHAOS_DISK_GB:-50}
[ "$HOURS" -ge 1 ] 2>/dev/null && [ "$HOURS" -le 3 ] || { echo "spot-run: RAVEL_CHAOS_HOURS must be 1..3" >&2; return 2; }

[ -n "${RAVEL_CHAOS_PROJECT:-}" ] && RAVEL_SPOT_PROJECT=$RAVEL_CHAOS_PROJECT
[ -n "${RAVEL_CHAOS_ZONE:-}" ] && RAVEL_SPOT_ZONES=$RAVEL_CHAOS_ZONE

# shellcheck source=scripts/lib/spot-vm.sh
. "$ROOT/scripts/lib/spot-vm.sh"
spot_vm_init || { echo "spot-run: gcloud, project or zone missing" >&2; return 69; }
if [ -z "${RAVEL_CHAOS_ZONE:-}" ] && [ -z "${RAVEL_SPOT_ZONES:-}" ] && [ -n "${CLOUD_ZONE:-}" ]; then
  SPOT_ZONES="$CLOUD_ZONE $SPOT_ZONES"
fi

cleanup() {
  local rc=$?
  spot_vm_down
  if [ -n "${SPOT_LEFTOVERS:-}" ]; then
    # A leaked VM is a failure even when the run itself passed, so automation notices.
    [ "$rc" -eq 0 ] && rc=3
  fi
  [ -n "${SPOT_MINUTES:-}" ] && echo "spot-run: VM ${SPOT_MACHINE:-$MACHINE} (Spot) existed for ${SPOT_MINUTES} min" >&2
  exit "$rc"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

spot_vm_up ravel-chaos "$MACHINE" "${HOURS}h" "$DISK" || return $?
echo "spot-run: provisioning (Nix, zram swap, user D-Bus session)" >&2
spot_vm_provision || return $?
echo "spot-run: copying $RAVEL (nixpkgs parts substituted on the VM)" >&2
spot_copy_to "$RAVEL" || { echo "spot-run: copying the closure failed" >&2; return 70; }

"$ROOT/scripts/chaos/run.sh" --host "$SPOT_HOST" --key "$SPOT_KEY" --ravel-path "$RAVEL" "${PASS_ARGS[@]}" \
  2> >(grep -v -E 'Warning: Permanently added' >&2)
}

main "$@"; exit $?
