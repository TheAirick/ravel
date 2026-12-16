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
# 3. Installs Nix and the user D-Bus session there, and copies the given, already built .#ravel
#    closure to it (nixpkgs parts are fetched there from cache.nixos.org; nothing is rebuilt).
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

# shellcheck source=scripts/lib/cloud-vm.sh
. "$ROOT/scripts/lib/cloud-vm.sh"
cloud_vm_config
PROJECT=${RAVEL_CHAOS_PROJECT:-$CLOUD_PROJECT}
ZONE=${RAVEL_CHAOS_ZONE:-$CLOUD_ZONE}
MACHINE=${RAVEL_CHAOS_MACHINE:-c2d-standard-8}
HOURS=${RAVEL_CHAOS_HOURS:-3}
DISK=${RAVEL_CHAOS_DISK_GB:-50}
[ "$HOURS" -ge 1 ] 2>/dev/null && [ "$HOURS" -le 3 ] || { echo "spot-run: RAVEL_CHAOS_HOURS must be 1..3" >&2; return 2; }
[ -n "$PROJECT" ] && [ -n "$ZONE" ] && [ -n "$GCLOUD" ] || { echo "spot-run: gcloud, project or zone missing" >&2; return 69; }
G() { "$GCLOUD" "$@" --project="$PROJECT" --quiet; }

NAME="ravel-chaos-$(date +%Y%m%d-%H%M%S)-$$"
KEYDIR=$(mktemp -d)
chmod 700 "$KEYDIR"
USERNAME=chaos
CREATED=""
T0=$(date +%s)
cleanup() {
  local rc=$?
  if [ -n "$CREATED" ]; then
    echo "spot-run: deleting $NAME" >&2
    G compute instances delete "$NAME" --zone="$ZONE" >/dev/null 2>&1 \
      || G compute instances delete "$NAME" --zone="$ZONE" >/dev/null 2>&1
  fi
  rm -rf "$KEYDIR"
  local left
  left=$(G compute instances list --filter="labels.ravel-chaos=1" --format='value(name,zone.basename(),status)' 2>/dev/null)
  if [ -n "$left" ]; then
    echo "spot-run: WARNING: instances labelled ravel-chaos=1 still exist:" >&2
    echo "$left" >&2
    # A leaked VM is a failure even when the run itself passed, so automation notices.
    [ "$rc" -eq 0 ] && rc=3
  else
    echo "spot-run: no instance labelled ravel-chaos=1 is left" >&2
  fi
  [ -n "$CREATED" ] && echo "spot-run: VM $MACHINE (Spot) existed for $(( ($(date +%s) - CREATED) / 60 )) min" >&2
  exit "$rc"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

ssh-keygen -q -t ed25519 -N '' -C "$USERNAME" -f "$KEYDIR/id" || return 70
echo "spot-run: creating $NAME ($MACHINE, Spot, max ${HOURS}h, deleted on stop) in $ZONE" >&2
if ! G compute instances create "$NAME" --zone="$ZONE" --machine-type="$MACHINE" \
    --provisioning-model=SPOT --instance-termination-action=DELETE --max-run-duration="${HOURS}h" \
    --labels=ravel-chaos=1 --image-family=debian-12 --image-project=debian-cloud \
    --boot-disk-size="${DISK}GB" --boot-disk-type=pd-balanced \
    --metadata="enable-oslogin=FALSE,ssh-keys=$USERNAME:$(cat "$KEYDIR/id.pub")" >/dev/null; then
  # A failed create may still have left an instance behind: the trap deletes it if it exists.
  CREATED=$T0
  echo "spot-run: creating the VM failed" >&2
  return 69
fi
CREATED=$T0
IP=$(G compute instances describe "$NAME" --zone="$ZONE" --format='value(networkInterfaces[0].accessConfigs[0].natIP)')
[ -n "$IP" ] || { echo "spot-run: the VM has no external address" >&2; return 69; }
HOST="$USERNAME@$IP"
SSHO=(-o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile="$KEYDIR/known_hosts" -o ConnectTimeout=10 -o ServerAliveInterval=30 -i "$KEYDIR/id")
ok=0
for _ in $(seq 1 40); do
  if ssh "${SSHO[@]}" "$HOST" true 2>/dev/null; then ok=1; break; fi
  sleep 5
done
[ "$ok" = 1 ] || { echo "spot-run: the VM never answered SSH" >&2; return 69; }

echo "spot-run: provisioning (Nix, user D-Bus session)" >&2
# shellcheck disable=SC2016 # expanded on the VM
ssh "${SSHO[@]}" "$HOST" 'set -e
  sudo DEBIAN_FRONTEND=noninteractive apt-get -qq update >/dev/null
  sudo DEBIAN_FRONTEND=noninteractive apt-get -qq install -y dbus-user-session xz-utils curl python3 >/dev/null
  sudo loginctl enable-linger "$USER"
  curl -sSfL https://nixos.org/nix/install -o /tmp/nix-install
  sh /tmp/nix-install --daemon --yes >/tmp/nix-install.log 2>&1
  echo "trusted-users = root $USER" | sudo tee -a /etc/nix/nix.conf >/dev/null
  echo "experimental-features = nix-command flakes" | sudo tee -a /etc/nix/nix.conf >/dev/null
  sudo systemctl restart nix-daemon
  # The user manager started before dbus-user-session was installed: restart it to get the bus.
  sudo systemctl restart "user@$(id -u).service" || true
  for i in $(seq 1 20); do [ -S /run/user/$(id -u)/bus ] && break; sleep 1; done
  [ -S /run/user/$(id -u)/bus ] || XDG_RUNTIME_DIR=/run/user/$(id -u) systemctl --user start dbus.socket || true
  for i in $(seq 1 10); do [ -S /run/user/$(id -u)/bus ] && break; sleep 1; done
  ls /run/user/$(id -u)/bus >/dev/null' || { echo "spot-run: provisioning failed" >&2; return 70; }

echo "spot-run: copying $RAVEL (nixpkgs parts substituted on the VM)" >&2
NIX_SSHOPTS="${SSHO[*]}" nix copy --no-check-sigs --substitute-on-destination \
  --to "ssh-ng://$HOST?ssh-key=$KEYDIR/id&remote-program=/nix/var/nix/profiles/default/bin/nix-daemon" "$RAVEL" \
  || { echo "spot-run: copying the closure failed" >&2; return 70; }

"$ROOT/scripts/chaos/run.sh" --host "$HOST" --key "$KEYDIR/id" --ravel-path "$RAVEL" "${PASS_ARGS[@]}" \
  2> >(grep -v -E 'Warning: Permanently added' >&2)
}

main "$@"; exit $?
