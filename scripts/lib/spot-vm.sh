# shellcheck shell=bash
# A throwaway GCP Spot VM of one's own (RAV-59), with the same rules as scripts/matrix and the RAV-57
# chaos spot-run: an ephemeral SSH key in a temporary directory (never written anywhere else, never
# committed), --provisioning-model=SPOT, --instance-termination-action=DELETE, --max-run-duration, a
# label, delete on exit, and a check for leftovers at the end. Sourced.
#
#   spot_vm_up LABEL MACHINES HOURS-OR-DURATION DISK_GB  create + wait for SSH; sets SPOT_HOST,
#                                                        SPOT_KEY (the private key), SPOT_NAME,
#                                                        SPOT_MACHINE. MACHINES is a comma list
#                                                        tried in order, each in every zone (a
#                                                        smaller one when a CPU quota is full)
#   spot_vm_provision                                    Nix (flakes, on PATH), user D-Bus session,
#                                                        8 GB zram swap
#   spot_vm_down                                         delete, check leftovers, set SPOT_MINUTES
#                                                        (empty when no VM was ever created)
#   spot_vm_cost MACHINE MINUTES DISK_GB                 estimated cost in dollars, e.g. 0.42
#   spot_duration_minutes DURATION                       135m / 2h / 2h15m -> minutes
#
# Project: RAVEL_SPOT_PROJECT, else the cloud builder's (scripts/lib/cloud-vm.sh). Zones tried in
# order: RAVEL_SPOT_ZONES (default "us-west1-b us-west1-a us-west1-c").

spot_vm_init() {
  # shellcheck source=scripts/lib/cloud-vm.sh
  . "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/cloud-vm.sh"
  cloud_vm_config
  SPOT_PROJECT=${RAVEL_SPOT_PROJECT:-$CLOUD_PROJECT}
  SPOT_ZONES=${RAVEL_SPOT_ZONES:-us-west1-b us-west1-a us-west1-c}
  SPOT_NAME="" SPOT_ZONE="" SPOT_HOST="" SPOT_KEY="" SPOT_CREATED="" SPOT_MINUTES="" SPOT_LABEL=""
  SPOT_KEYDIR=$(mktemp -d "${TMPDIR:-/tmp}/ravel-spot-XXXXXX") || return 70
  chmod 700 "$SPOT_KEYDIR"
  [ -n "$SPOT_PROJECT" ] && [ -n "$GCLOUD" ]
}

spot_g() {
  "$GCLOUD" "$@" --project="$SPOT_PROJECT" --quiet
}

# shellcheck disable=SC2034 # SPOT_MACHINE is for the caller
spot_vm_up() {
  local label=$1 machines=$2 duration=$3 disk=$4 user=builder machine zone ip ok started
  SPOT_LABEL=$label
  SPOT_NAME="$label-$(date +%Y%m%d-%H%M%S)-$$"
  ssh-keygen -q -t ed25519 -N '' -C "$user" -f "$SPOT_KEYDIR/id" || return 70
  SPOT_KEY="$SPOT_KEYDIR/id"
  SPOT_ZONE="" SPOT_MACHINE=""
  for machine in ${machines//,/ }; do
  for zone in $SPOT_ZONES; do
    echo "spot-vm: creating $SPOT_NAME ($machine, Spot, max $duration, deleted on stop) in $zone" >&2
    SPOT_ZONE=$zone
    started=$(date +%s)
    if spot_g compute instances create "$SPOT_NAME" --zone="$zone" --machine-type="$machine" \
        --provisioning-model=SPOT --instance-termination-action=DELETE --max-run-duration="$duration" \
        --labels="$label=1" --image-family=debian-12 --image-project=debian-cloud \
        --boot-disk-size="${disk}GB" --boot-disk-type=pd-balanced \
        --metadata="enable-oslogin=FALSE,enable-guest-attributes=TRUE,ssh-keys=$user:$(cat "$SPOT_KEY.pub")" >/dev/null 2>"$SPOT_KEYDIR/create.err"; then
      SPOT_MACHINE=$machine
      # Only a VM that exists has run time (and a cost); a failed create has neither.
      SPOT_CREATED=$started
      break 2
    fi
    # The cause (a quota, no Spot capacity) is the first error line, not the last.
    grep -m2 -i -E "quota|exceeded|error|unavailable" "$SPOT_KEYDIR/create.err" | sed 's/^/spot-vm:   /' >&2
    # A failed create may still have left an instance behind: delete it by name here (spot_vm_down
    # only deletes the VM that was created, and then lists anything left with the label).
    spot_g compute instances delete "$SPOT_NAME" --zone="$zone" >/dev/null 2>&1
    SPOT_ZONE=""
  done
  done
  [ -n "$SPOT_ZONE" ] || { echo "spot-vm: no zone could create the VM" >&2; return 69; }
  ip=$(spot_g compute instances describe "$SPOT_NAME" --zone="$SPOT_ZONE" \
    --format='value(networkInterfaces[0].accessConfigs[0].natIP)')
  [ -n "$ip" ] || { echo "spot-vm: the VM has no external address" >&2; return 69; }
  SPOT_HOST="$user@$ip"
  SPOT_SSH=(-o BatchMode=yes -o StrictHostKeyChecking=yes -o UserKnownHostsFile="$SPOT_KEYDIR/known_hosts"
            -o ConnectTimeout=10 -o ServerAliveInterval=30 -i "$SPOT_KEY")
  ok=0
  for _ in $(seq 1 40); do
    # Trust the authenticated Compute API, never an unauthenticated SSH probe.
    local host_key
    host_key=$(spot_g compute instances get-guest-attributes "$SPOT_NAME" --zone="$SPOT_ZONE" \
      --query-path=hostkeys/ --filter="key=ssh-ed25519" --format="value(value)" 2>/dev/null) || host_key=""
    if [[ $host_key =~ ^[A-Za-z0-9+/]+=*$ ]]; then
      printf '%s ssh-ed25519 %s\n' "$ip" "$host_key" > "$SPOT_KEYDIR/known_hosts" || return 69
    fi
    if [ -s "$SPOT_KEYDIR/known_hosts" ] && ssh "${SPOT_SSH[@]}" "$SPOT_HOST" true 2>/dev/null; then ok=1; break; fi
    sleep 5
  done
  [ "$ok" = 1 ] || { echo "spot-vm: the VM never answered SSH" >&2; return 69; }
  return 0
}

spot_vm_provision() {
  # shellcheck disable=SC2016 # expanded on the VM
  ssh "${SPOT_SSH[@]}" "$SPOT_HOST" 'set -e
    sudo DEBIAN_FRONTEND=noninteractive apt-get -qq update >/dev/null
    sudo DEBIAN_FRONTEND=noninteractive apt-get -qq install -y dbus-user-session xz-utils curl python3 >/dev/null
    # Swap for --verify-lifecycle 4b (a frozen tab gives memory back), as on the cloud builder.
    if sudo DEBIAN_FRONTEND=noninteractive apt-get -qq install -y systemd-zram-generator >/dev/null 2>&1; then
      printf "[zram0]\nzram-size = 8192\n" | sudo tee /etc/systemd/zram-generator.conf >/dev/null
      sudo systemctl daemon-reload
      sudo systemctl start systemd-zram-setup@zram0.service || true
    fi
    sudo loginctl enable-linger "$USER"
    install_dir=$(mktemp -d)
    curl -fsSL --proto "=https" -o "$install_dir/install" -- https://releases.nixos.org/nix/nix-2.28.5/install
    echo "e5d03b6c1198685fb0b6101736a19c8c98ad4da9463cf314bd2a36e0de472138  $install_dir/install" | sha256sum -c -
    sh "$install_dir/install" --daemon --yes >"$install_dir/log" 2>&1
    printf "trusted-users = root %s\nexperimental-features = nix-command flakes\nmax-jobs = auto\ncores = 0\n" "$USER" \
      | sudo tee -a /etc/nix/nix.conf >/dev/null
    sudo systemctl restart nix-daemon
    # Non-interactive SSH commands (and ssh-ng:// copies) find Nix on the default PATH.
    for b in /nix/var/nix/profiles/default/bin/*; do sudo ln -sf "$b" /usr/local/bin/; done
    sudo systemctl restart "user@$(id -u).service" || true
    for i in $(seq 1 20); do [ -S /run/user/$(id -u)/bus ] && break; sleep 1; done
    [ -S /run/user/$(id -u)/bus ] || XDG_RUNTIME_DIR=/run/user/$(id -u) systemctl --user start dbus.socket || true
    for i in $(seq 1 10); do [ -S /run/user/$(id -u)/bus ] && break; sleep 1; done
    ls /run/user/$(id -u)/bus >/dev/null
    nix --version' || { echo "spot-vm: provisioning failed" >&2; return 70; }
}

# spot_copy_to PATH...: copy local store paths to the VM (nixpkgs parts substituted there).
spot_copy_to() {
  NIX_SSHOPTS="${SPOT_SSH[*]}" nix copy --substitute-on-destination \
    --to "ssh-ng://$SPOT_HOST?ssh-key=$SPOT_KEY" "$@"
}

# shellcheck disable=SC2034 # SPOT_MINUTES and SPOT_LEFTOVERS are for the caller
spot_vm_down() {
  local left
  SPOT_MINUTES=""
  if [ -n "${SPOT_CREATED:-}" ]; then
    SPOT_MINUTES=$(( ($(date +%s) - SPOT_CREATED + 59) / 60 ))
    if [ -n "${SPOT_ZONE:-}" ]; then
      echo "spot-vm: deleting $SPOT_NAME" >&2
      spot_g compute instances delete "$SPOT_NAME" --zone="$SPOT_ZONE" >/dev/null 2>&1 \
        || spot_g compute instances delete "$SPOT_NAME" --zone="$SPOT_ZONE" >/dev/null 2>&1
    fi
    SPOT_CREATED=""
  fi
  # Even when no create succeeded: a failed one can leave an instance behind.
  if [ -n "${SPOT_LABEL:-}" ]; then
    left=$(spot_g compute instances list --filter="labels.$SPOT_LABEL=1" --format='value(name,zone.basename(),status)' 2>/dev/null)
    if [ -n "$left" ]; then
      echo "spot-vm: WARNING: instances labelled $SPOT_LABEL=1 still exist:" >&2
      echo "$left" >&2
      SPOT_LEFTOVERS=$left
    else
      echo "spot-vm: no instance labelled $SPOT_LABEL=1 is left" >&2
      SPOT_LEFTOVERS=""
    fi
    SPOT_LABEL=""
  fi
  [ -n "${SPOT_KEYDIR:-}" ] && rm -rf "$SPOT_KEYDIR"
  SPOT_KEYDIR=""
  return 0
}

# spot_duration_minutes DURATION: GCP --max-run-duration style (135m, 2h, 2h15m, 90s) -> whole minutes.
spot_duration_minutes() {
  python3 - "$1" <<'PY'
import re, sys
m = re.fullmatch(r"(?:(\d+)d)?(?:(\d+)h)?(?:(\d+)m)?(?:(\d+)s)?", sys.argv[1])
if not m or not any(m.groups()):
    sys.exit(2)
d, h, mi, s = (int(x or 0) for x in m.groups())
print((d * 86400 + h * 3600 + mi * 60 + s + 59) // 60)
PY
}

# spot_vm_cost MACHINE MINUTES DISK_GB: estimated cost of a Spot VM, from list prices.
spot_vm_cost() {
  python3 - "$1" "$2" "$3" <<'PY'
import sys
# GCP list Spot prices, us-west1, December 2026 (per vCPU-hour, per GiB-hour); balanced PD per GB-month.
rates = {"t2d": (0.0165, 0.002212), "n2d": (0.01452, 0.001946)}
shapes = {"standard": 4, "highcpu": 1, "highmem": 8}
machine, minutes, disk = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
family, shape, cpus = machine.split("-")
cpu, ram = rates.get(family, rates["t2d"])
per_hour = int(cpus) * cpu + int(cpus) * shapes.get(shape, 4) * ram + disk * 0.10 / 730
print(f"{per_hour * minutes / 60:.2f}")
PY
}
