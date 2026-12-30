#!/usr/bin/env bash
# RAV-60 launcher test matrix: Ravel's launcher recipes against real launchers, in one command.
#
#   scripts/launchers/run.sh [--rows arch,fedora,ubuntu,nixpkgs] [--only REGEX] [--out DIR]
#                            [--timing-runs N] [--machine TYPE] [--max-usd N] [--hold MIN]
#                            [--quota-wait MIN]
#
# --quota-wait MIN (default 150): while the project's CPU quota is full (the cloud builder and
# other workers' VMs share it), try creating the VM again every 2 minutes for up to MIN minutes.
# --hold MIN keeps the VM up MIN minutes after the drive (for debugging the harness: the SSH key
# and address are in <out>/hold.env meanwhile, and both are gone when the VM is); it is deleted
# afterwards (or on Ctrl-C) as always, and by its --max-run-duration at the latest.
#
# 1. Builds .#ravel of this checkout (scripts/cloud-build.sh: the shared cloud builder, under
#    ~/.cache/ravel/cloud-build.lock) and the nixpkgs launchers (scripts/launchers/nix, substituted
#    from cache.nixos.org there). Nothing is built on the test VM or on this machine.
# 2. Creates one throwaway Spot VM (Ubuntu 24.04; label ravel-launchers=1 and
#    ravel-launchers-run=<id>; --max-run-duration 2 h; deleted when it stops; an SSH key made for
#    this run only, in a temporary directory). Two local SSH clients stream the Ravel and launcher
#    closures from the builder to the VM without forwarding credentials.
# 3. On the VM: one Docker image per distro (Arch, Fedora, Ubuntu) with that distro's real launcher
#    packages, and the nixpkgs launchers on the VM itself; scripts/launchers/remote/drive.py runs a
#    headless Ravel with 500 fixture tabs, a Sandboxed Space, a private window and a hostile title,
#    connects each launcher with `ravel launchers connect` and drives it (see drive.py).
# 4. Fetches the results, deletes the VM (also on Ctrl-C/TERM), checks that nothing labelled
#    ravel-launchers=1 is left (exit 4 if something is), and writes <out>/report.md with one row
#    per launcher x distro, plus what the VM cost.
# Exit status: 0 all PASS or SKIP; 1 a check failed; 2 bad arguments; 3 over --max-usd;
# 4 a VM of this run is still there after cleanup; 5 the Spot VM was preempted; 69/70 setup errors.
# Configuration: RAVEL_LAUNCHERS_PROJECT / RAVEL_LAUNCHERS_ZONE (default: the cloud builder's, see
# scripts/lib/cloud-vm.sh).
set -uo pipefail

main() {
ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
HERE=$ROOT/scripts/launchers
ROWS=arch,fedora,ubuntu,nixpkgs
ONLY=""
OUT=""
TIMING=4
MACHINE=e2-standard-4
USD_PER_HOUR=0.045 # e2-standard-4 Spot, us-west1, Dec 2026 (approximate); disk added below
MAX_USD=1
HOURS=2
HOLD=0
QUOTA_WAIT=150
while [ $# -gt 0 ]; do
  case "$1" in
    --rows) ROWS=$2; shift 2 ;;
    --only) ONLY=$2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    --timing-runs) TIMING=$2; shift 2 ;;
    --machine) MACHINE=$2; shift 2 ;;
    --usd-per-hour) USD_PER_HOUR=$2; shift 2 ;;
    --max-usd) MAX_USD=$2; shift 2 ;;
    --hold) HOLD=$2; shift 2 ;;
    --quota-wait) QUOTA_WAIT=$2; shift 2 ;;
    -h|--help) sed -n '2,31p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
    *) echo "launchers: unknown argument: $1" >&2; return 2 ;;
  esac
done
RUN_ID=$(date +%Y%m%d-%H%M%S)
OUT=${OUT:-$HOME/.cache/ravel/launcher-runs/$RUN_ID}
mkdir -p "$OUT" || return 70
if [ -e "$OUT/out" ] || [ -L "$OUT/out" ]; then
  echo "launchers: use a fresh results directory" >&2
  return 2
fi
# Worst case: the VM lives its whole --max-run-duration, plus a 50 GB disk for that long.
CAP=$(awk -v p="$USD_PER_HOUR" -v h="$HOURS" 'BEGIN { printf "%.3f", p * h + 50 * 0.10 / 730 * h }')
if awk -v c="$CAP" -v m="$MAX_USD" 'BEGIN { exit !(c > m) }'; then
  echo "launchers: the worst case (\$$CAP) is above --max-usd \$$MAX_USD; not starting" >&2
  return 3
fi

# shellcheck source=scripts/lib/cloud-vm.sh
. "$ROOT/scripts/lib/cloud-vm.sh"
cloud_vm_config
PROJECT=${RAVEL_LAUNCHERS_PROJECT:-$CLOUD_PROJECT}
ZONE=${RAVEL_LAUNCHERS_ZONE:-$CLOUD_ZONE}
cloud_vm_configured || { echo "launchers: no cloud builder configured (scripts/lib/cloud-vm.sh)" >&2; return 69; }
G() { cloud_nolock "$GCLOUD" "$@" --project="$PROJECT" --quiet; }

TMP=$(mktemp -d) || return 70
NAME="ravel-launchers-$RUN_ID"
CREATED=""
cleanup() {
  local rc=$?
  trap - EXIT INT TERM HUP
  if [ -n "$CREATED" ]; then
    echo "launchers: deleting $NAME" >&2
    G compute instances delete "$NAME" --zone="$ZONE" --delete-disks=all >/dev/null 2>&1 \
      || G compute instances delete "$NAME" --zone="$ZONE" --delete-disks=all >/dev/null 2>&1
    local minutes=$(( ($(date +%s) - CREATED + 59) / 60 ))
    local usd
    usd=$(awk -v p="$USD_PER_HOUR" -v m="$minutes" 'BEGIN { printf "%.3f", p * m / 60 + 50 * 0.10 / 730 * m / 60 }')
    echo "launchers: the Spot VM ($MACHINE) existed for $minutes min: about \$$usd" >&2
    printf 'VM_MINUTES=%s\nVM_USD=%s\nMACHINE=%s\n' "$minutes" "$usd" "$MACHINE" >> "$OUT/run.env"
    [ -f "$OUT/report.md" ] && printf '\nSpot VM: %s for %s min, about $%s.\n' "$MACHINE" "$minutes" "$usd" >> "$OUT/report.md"
  fi
  rm -rf "$TMP" "$OUT/hold.env"
  local left
  left=$(G compute instances list --filter="labels.ravel-launchers-run=$RUN_ID" --format='value(name)' 2>/dev/null)
  left+=$(G compute disks list --filter="name~^$NAME" --format='value(name)' 2>/dev/null)
  if [ -n "$left" ]; then
    echo "launchers: LEAK: still there after cleanup: $left" >&2
    rc=4
  else
    echo "launchers: leftover check: nothing of run $RUN_ID is left" >&2
  fi
  others=$(G compute instances list --filter="labels.ravel-launchers=1" --format='value(name)' 2>/dev/null)
  [ -n "$others" ] && echo "launchers: note: other ravel-launchers VMs exist: $others" >&2
  cloud_vm_release
  exit "$rc"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

# ---- 1. the builds, on the shared cloud builder ---------------------------------------------------
cd "$ROOT" || return 2
SHA=$(git rev-parse --short HEAD)
DIRTY=$([ -n "$(git status --porcelain --untracked-files=no)" ] && echo "+uncommitted" || true)
RAVEL=$(nix eval --raw .#ravel.outPath) || { echo "launchers: could not evaluate .#ravel" >&2; return 70; }
ENVP=$(cd "$HERE/nix" && nix eval --raw .#launchers-env.outPath) || { echo "launchers: could not evaluate the launcher env" >&2; return 70; }
NIXPKGS_REV=$(sed -n 's|.*nixpkgs.url = "github:NixOS/nixpkgs/\([0-9a-f]*\)".*|\1|p' "$HERE/nix/flake.nix")
{ echo "RUN_ID=$RUN_ID"; echo "COMMIT=$SHA$DIRTY"; echo "RAVEL=$RAVEL"; echo "LAUNCHERS_ENV=$ENVP"
  echo "NIXPKGS_REV=$NIXPKGS_REV"; echo "STARTED=$(date -u +%Y-%m-%dT%H:%MZ)"; } > "$OUT/run.env"
cloud_vm_register "ravel-launchers $RUN_ID"
cloud_vm_start || { echo "launchers: the cloud builder could not start" >&2; return 69; }
BOPTS=(-i "$CLOUD_KEY" -o IdentitiesOnly=yes -o BatchMode=yes -o StrictHostKeyChecking=yes -o UpdateHostKeys=no -o ConnectTimeout=10 -o ServerAliveInterval=30)
BSSH() { cloud_nolock ssh -a "${BOPTS[@]}" "${CLOUD_SSH_HOSTKEY_OPTS[@]}" "$CLOUD_HOST" "$@"; }
wait_for_builder() {
  for _ in $(seq 1 30); do BSSH true 2>/dev/null && return 0; sleep 5; done
  echo "launchers: could not verify and connect to the cloud builder" >&2
  return 69
}
wait_for_builder || return 69
# Both builds in one cloud-build.sh call, so the run queues for the shared lock once. Extra
# installables go to `nix build`, evaluated here; the launcher env is the flake in scripts/launchers/nix.
if ! BSSH "nix path-info $RAVEL $ENVP" >/dev/null 2>&1; then
  echo "launchers: building .#ravel ($SHA$DIRTY) and the nixpkgs launchers on the cloud builder (shared lock)" >&2
  RUNIC_CLOUD_NO_COPY=1 "$ROOT/scripts/cloud-build.sh" . ravel "$HERE/nix#launchers-env" > "$OUT/build.out" 2> "$OUT/build.log" \
    || { tail -n 30 "$OUT/build.log" >&2; echo "launchers: the build failed" >&2; return 70; }
fi
cloud_vm_start || return 69
wait_for_builder || return 69
if ! grep -qx "$RAVEL" "$OUT/build.out" 2>/dev/null && ! BSSH "nix path-info $RAVEL" >/dev/null 2>&1; then
  echo "launchers: the build made a different .#ravel than $RAVEL: the checkout changed while this" \
    "run waited for the lock. Leave it alone during a run, then run again." >&2; return 70
fi
BSSH "mkdir -p ravel-launchers/roots && for p in $RAVEL $ENVP; do nix-store --add-root ravel-launchers/roots/$RUN_ID-\$(basename \$p) --indirect -r \$p >/dev/null || exit 1; done" \
  || { echo "launchers: could not GC-root the builds on the builder" >&2; return 70; }

# ---- 2. the throwaway Spot VM --------------------------------------------------------------------
ssh-keygen -q -t ed25519 -N '' -C "ravel-launchers-$RUN_ID" -f "$TMP/id" || return 70
echo "launchers: creating $NAME ($MACHINE Spot, max ${HOURS}h, deleted when it stops) in $ZONE" >&2
# The project's CPU quota is shared with the cloud builder and other workers' VMs: while it is
# full, wait for room (up to --quota-wait minutes) instead of failing.
QUOTA_END=$(( $(date +%s) + QUOTA_WAIT * 60 ))
while :; do
  started=$(date +%s)
  if G compute instances create "$NAME" --zone="$ZONE" --machine-type="$MACHINE" \
    --provisioning-model=SPOT --instance-termination-action=DELETE --max-run-duration="${HOURS}h" \
    --labels="ravel-launchers=1,ravel-launchers-run=$RUN_ID" \
    --image-family=ubuntu-2404-lts-amd64 --image-project=ubuntu-os-cloud \
    --boot-disk-size=50GB --boot-disk-type=pd-balanced --no-service-account --no-scopes \
    --metadata="ssh-keys=ravel:$(cat "$TMP/id.pub"),block-project-ssh-keys=TRUE,enable-oslogin=FALSE,enable-guest-attributes=TRUE" \
    > "$OUT/create.log" 2>&1; then
    CREATED=$started  # only now is there a VM to delete and to pay for
    break
  fi
  # A create that failed late can still have made the VM: then clean it up like any other.
  if G compute instances describe "$NAME" --zone="$ZONE" >/dev/null 2>&1; then
    CREATED=$started
    tail -n 5 "$OUT/create.log" >&2
    echo "launchers: creating the VM reported an error, but the VM exists; deleting it" >&2
    return 69
  fi
  if grep -q -i "quota" "$OUT/create.log" && [ "$(date +%s)" -lt "$QUOTA_END" ]; then
    echo "launchers: the project's CPU quota is full ($(grep -o -m1 'limit name = [^ ]*' "$OUT/create.log" | cut -d' ' -f4)); trying again in 2 min" >&2
    sleep 120
    continue
  fi
  tail -n 5 "$OUT/create.log" >&2
  echo "launchers: creating the VM failed" >&2
  return 69
done
IP=$(G compute instances describe "$NAME" --zone="$ZONE" --format='value(networkInterfaces[0].accessConfigs[0].natIP)')
[[ $IP =~ ^[0-9]+([.][0-9]+){3}$ ]] || { echo "launchers: missing VM address" >&2; return 69; }
VOPTS=(-F /dev/null -i "$TMP/id" -o IdentitiesOnly=yes -o BatchMode=yes -o StrictHostKeyChecking=yes
  -o "UserKnownHostsFile=$TMP/known_hosts" -o GlobalKnownHostsFile=none -o HostKeyAlgorithms=ssh-ed25519
  -o ConnectTimeout=10 -o ServerAliveInterval=30 -o LogLevel=ERROR)
VSSH() { ssh -a "${VOPTS[@]}" "ravel@$IP" "$@"; }
ok=0
for _ in $(seq 1 60); do
  # Pin the key from the authenticated Compute API before the first connection.
  if [ ! -s "$TMP/known_hosts" ]; then
    host_key=$(G compute instances get-guest-attributes "$NAME" --zone="$ZONE" \
      --query-path=hostkeys/ --filter="key=ssh-ed25519" --format="value(value)" 2>/dev/null) || host_key=""
    if [[ $host_key =~ ^[A-Za-z0-9+/]+=*$ ]]; then
      printf '%s ssh-ed25519 %s\n' "$IP" "$host_key" > "$TMP/known_hosts" || return 69
    fi
  fi
  if [ -s "$TMP/known_hosts" ] && VSSH true 2>/dev/null; then ok=1; break; fi
  sleep 5
done
[ "$ok" = 1 ] || { echo "launchers: could not verify and connect to the VM" >&2; return 69; }

tar -C "$ROOT" -cf - scripts/launchers/remote scripts/matrix/remote/receive-closure.sh | VSSH "mkdir -p rav60 && tar -C rav60 -xf -" \
  || { echo "launchers: copying the harness failed" >&2; return 70; }
DISTROS=$(echo "$ROWS" | tr ',' '\n' | grep -v '^nixpkgs$' | tr '\n' ' ')
echo "launchers: building the distro images on the VM ($DISTROS) and copying the closures there" >&2
VSSH "sudo bash rav60/scripts/launchers/remote/setup.sh ravel '$DISTROS'" > "$OUT/setup.log" 2>&1 &
SETUP_PID=$!
# Only reads the builder's store (nothing is built), so like the matrix it doesn't queue for the lock.
{
  BSSH "set -o pipefail; nix-store -qR $RAVEL $ENVP | sed 's|^/||' | tar -C / -cf - -T -" |
    VSSH "sudo bash rav60/scripts/matrix/remote/receive-closure.sh"
} > "$OUT/ship.log" 2>&1 || { tail -n 5 "$OUT/ship.log" >&2; echo "launchers: copying the closures failed" >&2; return 70; }
wait "$SETUP_PID" || { tail -n 30 "$OUT/setup.log" >&2; echo "launchers: VM setup failed" >&2; return 70; }

# ---- 3. drive the launchers -------------------------------------------------------------------------
echo "launchers: driving the launchers (rows: $ROWS)" >&2
VSSH "rm -rf /srv/rav60/out; cd rav60/scripts/launchers/remote && setsid python3 -I drive.py --ravel $RAVEL --env $ENVP \
  --out /srv/rav60/out --rows $ROWS --only '$ONLY' --timing-runs $TIMING --nixpkgs-rev $NIXPKGS_REV \
  > /srv/rav60/drive.log 2>&1 < /dev/null; echo \$? > /srv/rav60/drive.rc" > /dev/null 2>&1 &
DRIVE_PID=$!
# Follow progress until the driver is done (its own SSH can drop; the driver keeps going).
seen=0
while :; do
  sleep 15
  n=$(VSSH "wc -l < /srv/rav60/drive.log 2>/dev/null || echo 0" 2>/dev/null || echo "$seen")
  if [ "${n:-0}" -gt "$seen" ] 2>/dev/null; then
    VSSH "sed -n '$((seen + 1)),${n}p' /srv/rav60/drive.log" 2>/dev/null | sed 's/^/  /' >&2
    seen=$n
  fi
  VSSH "test -f /srv/rav60/drive.rc" 2>/dev/null && break
  if ! VSSH true 2>/dev/null && ! G compute instances describe "$NAME" --zone="$ZONE" --format='value(name)' >/dev/null 2>&1; then
    echo "launchers: the Spot VM was preempted (Compute Engine took it back); run again" >&2
    return 5
  fi
  [ $(( $(date +%s) - CREATED )) -gt $(( HOURS * 3600 - 300 )) ] && { echo "launchers: out of VM time" >&2; break; }
done
wait "$DRIVE_PID" 2>/dev/null
VSSH "tar -C /srv/rav60 -cf - out drive.log drive.rc" |
  python3 -I "$ROOT/scripts/lib/receive_artifacts.py" launchers "$OUT" \
  || { echo "launchers: fetching the results failed" >&2; return 70; }
echo "FINISHED=$(date -u +%Y-%m-%dT%H:%MZ)" >> "$OUT/run.env"

if [ "$HOLD" -gt 0 ] 2>/dev/null; then
  printf -v hold_ssh '%q ' ssh -a "${VOPTS[@]}" "ravel@$IP"
  printf 'IP=%q\nKEY=%q\nSSH=%q\n' "$IP" "$TMP/id" "$hold_ssh" > "$OUT/hold.env"
  echo "launchers: holding the VM for $HOLD min (see $OUT/hold.env)" >&2
  # In the background, so Ctrl-C / TERM clean up at once instead of after the sleep.
  sleep $(( HOLD * 60 )) & wait $!
fi

# ---- 4. report ------------------------------------------------------------------------------------
python3 -I "$HERE/report.py" "$OUT" > "$OUT/report.md" || echo "launchers: report failed" >&2
cat "$OUT/report.md"
echo "launchers: results in $OUT" >&2
grep -q -P '\tFAIL\t' "$OUT/out/results.tsv" 2>/dev/null && return 1
[ -f "$OUT/out/results.tsv" ] || return 70
return 0
}

main "$@"; exit $?
